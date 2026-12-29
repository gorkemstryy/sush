#include "parser.hpp"
#include <cstring>

namespace sush {

static ParseError unterminated(const std::string& what) { return {"unterminated " + what, true}; }

size_t Parser::skipSingle(const std::string& s, size_t i) {
    size_t e = s.find('\'', i + 1);
    if (e == std::string::npos) throw unterminated("single quote");
    return e + 1;
}

size_t Parser::skipBacktick(const std::string& s, size_t i) {
    for (size_t j = i + 1; j < s.size(); ++j) {
        if (s[j] == '\\') ++j;
        else if (s[j] == '`') return j + 1;
    }
    throw unterminated("backquote");
}

size_t Parser::skipDouble(const std::string& s, size_t i) {
    for (size_t j = i + 1; j < s.size();) {
        if (s[j] == '\\') j += 2;
        else if (s[j] == '"') return j + 1;
        else if (s[j] == '`') j = skipBacktick(s, j);
        else if (s[j] == '$' && j + 1 < s.size() && (s[j + 1] == '(' || s[j + 1] == '{')) j = skipDollar(s, j);
        else ++j;
    }
    throw unterminated("double quote");
}

size_t Parser::skipArith(const std::string& s, size_t i) {
    int level = 0;
    for (size_t j = i; j < s.size(); ++j) {
        if (s[j] == '(') ++level;
        else if (s[j] == ')' && --level == 0) return j + 1;
    }
    throw unterminated("arithmetic expression");
}

size_t Parser::skipArray(const std::string& s, size_t i) {
    int level = 0;
    for (size_t j = i; j < s.size();) {
        char c = s[j];
        if (c == '\\') j += 2;
        else if (c == '\'') j = skipSingle(s, j);
        else if (c == '"') j = skipDouble(s, j);
        else if (c == '`') j = skipBacktick(s, j);
        else if (c == '$') j = skipDollar(s, j);
        else if (c == '#' && j > i && (isspace((unsigned char)s[j - 1]) || s[j - 1] == '(')) while (j < s.size() && s[j] != '\n') ++j;
        else {
            if (c == '(') ++level;
            else if (c == ')' && --level == 0) return j + 1;
            ++j;
        }
    }
    throw unterminated("array");
}

std::vector<std::string> Parser::splitWords(const std::string& s) {
    Parser p(s);
    std::vector<std::string> words;
    for (;;) {
        Token t = p.take();
        if (t.type == Tok::Eof) return words;
        if (t.type == Tok::Newline) continue;
        if (t.type == Tok::Op) throw ShellError{"syntax error in array near `" + t.text + "'"};
        words.push_back(t.text);
    }
}

size_t Parser::skipSubst(const std::string& s, size_t i) {
    Parser p(s.substr(i + 1));
    p.skipNewlines();
    if (!p.isOp(")")) p.list();
    if (!p.isOp(")")) p.fail();
    return i + 1 + p.tok.end;
}

size_t Parser::skipDollar(const std::string& s, size_t i) {
    if (i + 1 >= s.size()) return i + 1;
    char c = s[i + 1];
    if (c == '(') {
        if (i + 2 < s.size() && s[i + 2] == '(') return skipArith(s, i + 1);
        return skipSubst(s, i + 1);
    }
    if (c == '{') {
        for (size_t j = i + 2; j < s.size();) {
            if (s[j] == '}') return j + 1;
            if (s[j] == '\\') j += 2;
            else if (s[j] == '\'') j = skipSingle(s, j);
            else if (s[j] == '"') j = skipDouble(s, j);
            else if (s[j] == '`') j = skipBacktick(s, j);
            else if (s[j] == '$') j = skipDollar(s, j);
            else ++j;
        }
        throw unterminated("${");
    }
    if (c == '\'') {
        for (size_t j = i + 2; j < s.size(); ++j) {
            if (s[j] == '\\') ++j;
            else if (s[j] == '\'') return j + 1;
        }
        throw unterminated("$' quote");
    }
    if (c == '$') return i + 2;
    return i + 1;
}

void Parser::readHereDocs() {
    for (auto& doc : pending) {
        for (;;) {
            if (pos >= src.size()) throw unterminated("here-document");
            size_t nl = src.find('\n', pos);
            std::string line = src.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
            pos = nl == std::string::npos ? src.size() : nl + 1;
            if (doc->stripTabs) line.erase(0, line.find_first_not_of('\t'));
            if (line == doc->delim) break;
            doc->body += line + "\n";
        }
    }
    pending.clear();
}

void Parser::lex() {
    for (;;) {
        while (pos < src.size() && (src[pos] == ' ' || src[pos] == '\t' || src[pos] == '\r')) ++pos;
        if (src.compare(pos, 2, "\\\n") == 0) { pos += 2; continue; }
        if (pos < src.size() && src[pos] == '#') {
            while (pos < src.size() && src[pos] != '\n') ++pos;
            continue;
        }
        break;
    }
    tok = Token();
    tok.start = tok.end = pos;
    hasTok = true;
    if (pos >= src.size()) {
        if (!pending.empty()) throw unterminated("here-document");
        return;
    }
    if (src[pos] == '\n') {
        tok.type = Tok::Newline;
        tok.text = "newline";
        tok.end = ++pos;
        readHereDocs();
        return;
    }
    bool procSub = (src[pos] == '<' || src[pos] == '>') && pos + 1 < src.size() && src[pos + 1] == '(';
    static const char* ops[] = {"&>>", "<<<", "<<-", ";;&", "&&", "||", ";;", ";&", "<<", ">>", "<&", ">&",
                                "<>", ">|", "&>", "|&", "&", "|", ";", "(", ")", "<", ">"};
    if (!procSub) {
        for (const char* op : ops) {
            if (src.compare(pos, strlen(op), op) == 0) {
                tok.type = Tok::Op;
                tok.text = op;
                tok.end = pos += strlen(op);
                return;
            }
        }
    }
    size_t j = procSub ? skipSubst(src, pos + 1) : pos;
    while (j < src.size()) {
        char c = src[j];
        if (c == '(' && j > pos && src[j - 1] == '=' && assignmentEquals(src.substr(pos, j - pos)) == j - pos - 1) {
            j = skipArray(src, j);
            continue;
        }
        if (strchr(" \t\r\n;&|<>()", c)) break;
        if (c == '\\') {
            if (j + 1 >= src.size() || (src[j + 1] == '\n' && j + 2 >= src.size())) throw unterminated("line continuation");
            j += 2;
        } else if (c == '\'') j = skipSingle(src, j);
        else if (c == '"') j = skipDouble(src, j);
        else if (c == '`') j = skipBacktick(src, j);
        else if (c == '$') j = skipDollar(src, j);
        else ++j;
    }
    tok.type = Tok::Word;
    tok.text = src.substr(pos, j - pos);
    tok.end = pos = j;
    if (j < src.size() && (src[j] == '<' || src[j] == '>') && !tok.text.empty() &&
        tok.text.size() < 5 && tok.text.find_first_not_of("0123456789") == std::string::npos)
        tok.type = Tok::IoNumber;
}

Parser::Token& Parser::peek() {
    if (!hasTok) lex();
    return tok;
}

Parser::Token Parser::take() {
    Token t = peek();
    hasTok = false;
    lastEnd = t.end;
    return t;
}

void Parser::fail() {
    if (peek().type == Tok::Eof) throw ParseError{"syntax error: unexpected end of file", true};
    throw ParseError{"syntax error near unexpected token `" + tok.text + "'", false};
}

void Parser::skipNewlines() {
    while (peek().type == Tok::Newline) take();
}

void Parser::expectWord(const char* s) {
    if (!isWord(s)) fail();
    take();
}

void Parser::expectOp(const char* s) {
    if (!isOp(s)) fail();
    take();
}

bool Parser::atListEnd() {
    peek();
    if (tok.type == Tok::Eof) return true;
    if (tok.type == Tok::Op) return tok.text == ")" || tok.text == ";;" || tok.text == ";&" || tok.text == ";;&";
    if (tok.type != Tok::Word) return false;
    for (const char* w : {"then", "else", "elif", "fi", "do", "done", "esac", "}"})
        if (tok.text == w) return true;
    return false;
}

int Parser::lineAt(size_t offset) {
    offset = std::min(offset, src.size());
    if (offset < counted) { counted = 0; lines = 1; }
    for (; counted < offset; ++counted) lines += src[counted] == '\n';
    return lines;
}

NodePtr Parser::parseNext() {
    skipNewlines();
    if (peek().type == Tok::Eof) return nullptr;
    auto node = std::make_shared<Node>(NodeType::List);
    for (;;) {
        size_t start = peek().start;
        NodePtr item = andOr();
        item->text = src.substr(start, lastEnd - start);
        bool bg = isOp("&");
        node->children.push_back(item);
        node->background.push_back(bg);
        if (bg || isOp(";")) take();
        else break;
        if (peek().type == Tok::Newline || tok.type == Tok::Eof) break;
    }
    if (peek().type == Tok::Newline) take();
    else if (tok.type != Tok::Eof) fail();
    return node;
}

NodePtr Parser::list() {
    if (++depth > 200) throw ParseError{"commands nested too deeply", false};
    auto node = std::make_shared<Node>(NodeType::List);
    skipNewlines();
    while (!atListEnd()) {
        size_t start = peek().start;
        NodePtr item = andOr();
        item->text = src.substr(start, lastEnd - start);
        bool bg = isOp("&");
        node->children.push_back(item);
        node->background.push_back(bg);
        if (bg || isOp(";") || peek().type == Tok::Newline) take();
        else break;
        skipNewlines();
    }
    if (node->children.empty()) fail();
    --depth;
    return node;
}

NodePtr Parser::andOr() {
    NodePtr left = pipeline();
    while (isOp("&&") || isOp("||")) {
        auto node = std::make_shared<Node>(NodeType::AndOr);
        node->isOr = take().text == "||";
        skipNewlines();
        node->children = {left, pipeline()};
        left = node;
    }
    return left;
}

NodePtr Parser::pipeline() {
    if (isWord("time")) {
        take();
        auto node = std::make_shared<Node>(NodeType::Pipeline);
        node->timed = true;
        node->children = {pipeline()};
        return node;
    }
    bool negate = false;
    while (isWord("!")) { take(); negate = !negate; }
    size_t start = peek().start;
    NodePtr first = command();
    if (!negate && !isOp("|") && !isOp("|&")) return first;
    auto node = std::make_shared<Node>(NodeType::Pipeline);
    node->negate = negate;
    node->children.push_back(first);
    while (isOp("|") || isOp("|&")) {
        if (take().text == "|&") node->children.back()->redirects.push_back({Redir::DupOut, 2, "1", nullptr});
        skipNewlines();
        node->children.push_back(command());
    }
    node->text = src.substr(start, lastEnd - start);
    return node;
}

bool Parser::redirect(Node& n) {
    peek();
    int fd = -1;
    if (tok.type == Tok::IoNumber) fd = std::stoi(take().text);
    peek();
    static const std::pair<const char*, Redir> table[] = {
        {"<", Redir::In}, {">", Redir::Out}, {">>", Redir::Append}, {">|", Redir::Clobber},
        {"<>", Redir::ReadWrite}, {"<&", Redir::DupIn}, {">&", Redir::DupOut}, {"&>", Redir::OutErr},
        {"&>>", Redir::AppendErr}, {"<<", Redir::HereDoc}, {"<<-", Redir::HereDoc}, {"<<<", Redir::HereStr}};
    for (auto& entry : table) {
        if (tok.type != Tok::Op || tok.text != entry.first) continue;
        std::string op = take().text;
        if (peek().type != Tok::Word) fail();
        Redirect r{entry.second, fd >= 0 ? fd : (op[0] == '<' ? 0 : 1), tok.text, nullptr};
        if (r.type == Redir::HereDoc) {
            r.doc = std::make_shared<HereDoc>();
            r.doc->stripTabs = op == "<<-";
            for (size_t i = 0; i < r.target.size(); ++i) {
                char c = r.target[i];
                if (c == '\'' || c == '"') { r.doc->quoted = true; continue; }
                if (c == '\\' && i + 1 < r.target.size()) { r.doc->quoted = true; c = r.target[++i]; }
                r.doc->delim += c;
            }
            pending.push_back(r.doc);
        }
        take();
        n.redirects.push_back(r);
        return true;
    }
    if (fd >= 0) fail();
    return false;
}

NodePtr Parser::command() {
    NodePtr node = compound();
    if (!node) return simple();
    if (node->type != NodeType::FuncDef)
        while (redirect(*node)) {}
    return node;
}

NodePtr Parser::compound() {
    peek();
    if (tok.type == Tok::Op && tok.text == "(") {
        if (src.compare(tok.start, 2, "((") == 0) {
            size_t end = skipArith(src, tok.start);
            if (src[end - 2] == ')') {
                auto node = std::make_shared<Node>(NodeType::ArithCmd);
                node->name = src.substr(tok.start + 2, end - tok.start - 4);
                pos = lastEnd = end;
                hasTok = false;
                return node;
            }
        }
        take();
        auto node = std::make_shared<Node>(NodeType::Subshell);
        node->children = {list()};
        expectOp(")");
        return node;
    }
    if (tok.type != Tok::Word) return nullptr;
    if (tok.text == "{") {
        take();
        auto node = std::make_shared<Node>(NodeType::Group);
        node->children = {list()};
        expectWord("}");
        return node;
    }
    if (tok.text == "if") return ifClause();
    if (tok.text == "while") return loopClause(false);
    if (tok.text == "until") return loopClause(true);
    if (tok.text == "for") return forClause();
    if (tok.text == "case") return caseClause();
    if (tok.text == "[[") return condClause();
    if (tok.text == "function") {
        take();
        if (peek().type != Tok::Word) fail();
        auto node = std::make_shared<Node>(NodeType::FuncDef);
        node->name = take().text;
        if (isOp("(")) { take(); expectOp(")"); }
        skipNewlines();
        node->children = {command()};
        return node;
    }
    if (atListEnd()) fail();
    return nullptr;
}

NodePtr Parser::simple() {
    auto node = std::make_shared<Node>(NodeType::Simple);
    node->line = lineAt(peek().start);
    bool checkNextAlias = false;
    for (;;) {
        Token& t = peek();
        if (t.type == Tok::Word) {
            if (aliases && (node->words.empty() || checkNextAlias)) {
                checkNextAlias = false;
                auto it = aliases->find(t.text);
                bool active = false;
                for (auto& a : activeAliases)
                    if (a.first == t.text && t.start < a.second) active = true;
                if (it != aliases->end() && !active) {
                    std::string value = it->second;
                    size_t start = t.start, len = t.end - t.start;
                    for (auto& a : activeAliases)
                        if (a.second > start) a.second += value.size() - len;
                    activeAliases.push_back({it->first, start + value.size()});
                    src.replace(start, len, value);
                    pos = start;
                    hasTok = false;
                    checkNextAlias = !value.empty() && value.back() == ' ';
                    continue;
                }
            }
            if (node->words.empty() && isAssignment(t.text)) node->assigns.push_back(take().text);
            else node->words.push_back(take().text);
            if (node->words.size() == 1 && node->assigns.empty() && node->redirects.empty() && isOp("(")) {
                take();
                expectOp(")");
                skipNewlines();
                auto fn = std::make_shared<Node>(NodeType::FuncDef);
                fn->name = node->words[0];
                fn->children = {command()};
                return fn;
            }
        } else if (!redirect(*node)) {
            break;
        }
    }
    if (node->words.empty() && node->assigns.empty() && node->redirects.empty()) {
        if (activeAliases.empty()) fail();
    }
    return node;
}

NodePtr Parser::ifClause() {
    take();
    auto node = std::make_shared<Node>(NodeType::If);
    for (;;) {
        node->children.push_back(list());
        expectWord("then");
        node->children.push_back(list());
        if (!isWord("elif")) break;
        take();
    }
    if (isWord("else")) {
        take();
        node->children.push_back(list());
    }
    expectWord("fi");
    return node;
}

NodePtr Parser::doGroup() {
    const char* close = "done";
    if (isWord("{")) close = "}";
    else if (!isWord("do")) fail();
    take();
    NodePtr body = list();
    expectWord(close);
    return body;
}

NodePtr Parser::loopClause(bool until) {
    take();
    auto node = std::make_shared<Node>(NodeType::While);
    node->until = until;
    NodePtr cond = list();
    node->children = {cond, doGroup()};
    return node;
}

NodePtr Parser::forClause() {
    take();
    if (isOp("(") && src.compare(tok.start, 2, "((") == 0) {
        auto node = std::make_shared<Node>(NodeType::ArithFor);
        size_t end = skipArith(src, tok.start);
        std::string inner = src.substr(tok.start + 2, end - tok.start - 4);
        pos = lastEnd = end;
        hasTok = false;
        size_t a = inner.find(';'), b = a == std::string::npos ? a : inner.find(';', a + 1);
        if (b == std::string::npos) throw ParseError{"for ((init; cond; step)) expected", false};
        node->words = {inner.substr(0, a), inner.substr(a + 1, b - a - 1), inner.substr(b + 1)};
        if (isOp(";")) take();
        skipNewlines();
        node->children = {doGroup()};
        return node;
    }
    if (peek().type != Tok::Word || !isName(tok.text)) fail();
    auto node = std::make_shared<Node>(NodeType::For);
    node->name = take().text;
    skipNewlines();
    if (isWord("in")) {
        take();
        node->hasIn = true;
        while (peek().type == Tok::Word) node->words.push_back(take().text);
        if (!isOp(";") && peek().type != Tok::Newline) fail();
        take();
    } else if (isOp(";")) {
        take();
    }
    skipNewlines();
    node->children = {doGroup()};
    return node;
}

NodePtr Parser::caseClause() {
    take();
    auto node = std::make_shared<Node>(NodeType::Case);
    if (peek().type != Tok::Word) fail();
    node->name = take().text;
    skipNewlines();
    expectWord("in");
    skipNewlines();
    while (!isWord("esac")) {
        CaseItem item;
        if (isOp("(")) take();
        for (;;) {
            if (peek().type != Tok::Word) fail();
            item.patterns.push_back(take().text);
            if (!isOp("|")) break;
            take();
        }
        expectOp(")");
        skipNewlines();
        if (!isOp(";;") && !isOp(";&") && !isOp(";;&") && !isWord("esac")) item.body = list();
        if (isOp(";;") || isOp(";&") || isOp(";;&")) {
            std::string end = take().text;
            item.fallThrough = end == ";&";
            item.testNext = end == ";;&";
        }
        else if (!isWord("esac")) fail();
        skipNewlines();
        node->cases.push_back(item);
    }
    take();
    return node;
}

NodePtr Parser::condClause() {
    take();
    auto node = std::make_shared<Node>(NodeType::Cond);
    for (;;) {
        skipNewlines();
        if (peek().type == Tok::Eof) fail();
        if (isWord("]]")) break;
        std::string t = take().text;
        node->words.push_back(t);
        if (t == "=~") {
            while (pos < src.size() && (src[pos] == ' ' || src[pos] == '\t')) ++pos;
            size_t j = pos;
            int level = 0;
            while (j < src.size() && src[j] != '\n' && (level > 0 || (src[j] != ' ' && src[j] != '\t'))) {
                if (src[j] == '\\') j += 2;
                else if (src[j] == '\'') j = skipSingle(src, j);
                else if (src[j] == '"') j = skipDouble(src, j);
                else if (src[j] == '$') j = skipDollar(src, j);
                else {
                    if (src[j] == '(') ++level;
                    if (src[j] == ')') --level;
                    ++j;
                }
            }
            j = std::min(j, src.size());
            node->words.push_back(src.substr(pos, j - pos));
            pos = j;
        }
    }
    take();
    return node;
}

}
