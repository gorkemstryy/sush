#pragma once
#include "shell.hpp"

namespace sush {

struct ParseError { std::string msg; bool incomplete; };

class Parser {
public:
    explicit Parser(std::string source, const std::map<std::string, std::string>* aliases = nullptr)
        : src(std::move(source)), aliases(aliases) {}
    NodePtr parseNext();

    static size_t skipSingle(const std::string& s, size_t i);
    static size_t skipDouble(const std::string& s, size_t i);
    static size_t skipBacktick(const std::string& s, size_t i);
    static size_t skipDollar(const std::string& s, size_t i);
    static size_t skipSubst(const std::string& s, size_t i);
    static size_t skipArith(const std::string& s, size_t i);
    static size_t skipArray(const std::string& s, size_t i);
    static std::vector<std::string> splitWords(const std::string& s);

private:
    enum class Tok { Word, IoNumber, Op, Newline, Eof };
    struct Token { Tok type = Tok::Eof; std::string text; size_t start = 0, end = 0; };

    std::string src;
    const std::map<std::string, std::string>* aliases;
    size_t pos = 0, lastEnd = 0;
    Token tok;
    bool hasTok = false;
    std::vector<std::shared_ptr<HereDoc>> pending;
    std::vector<std::pair<std::string, size_t>> activeAliases;
    int depth = 0;
    size_t counted = 0;
    int lines = 1;
    int lineAt(size_t offset);

    Token& peek();
    Token take();
    void lex();
    void readHereDocs();
    bool isOp(const char* s) { return peek().type == Tok::Op && tok.text == s; }
    bool isWord(const char* s) { return peek().type == Tok::Word && tok.text == s; }
    bool atListEnd();
    void skipNewlines();
    void expectWord(const char* s);
    void expectOp(const char* s);
    [[noreturn]] void fail();

    NodePtr list();
    NodePtr andOr();
    NodePtr pipeline();
    NodePtr command();
    NodePtr compound();
    NodePtr simple();
    NodePtr ifClause();
    NodePtr loopClause(bool until);
    NodePtr forClause();
    NodePtr caseClause();
    NodePtr condClause();
    NodePtr doGroup();
    bool redirect(Node& n);
};

}
