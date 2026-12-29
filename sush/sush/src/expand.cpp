#include <fcntl.h>
#include <glob.h>
#include <pwd.h>
#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <fstream>
#include <iterator>
#include "parser.hpp"
#include "shell.hpp"

namespace sush {
namespace {

constexpr char LIT = 0, QUOTED = 1, EXPANDED = 2;

struct Field {
    std::string s, m;
    bool quoted = false, emptyAt = false;
    void add(const std::string& v, char flag) { s += v; m.append(v.size(), flag); }
};
using Fields = std::vector<Field>;

struct Expander {
    Shell& sh;
    Fields fields{1};
    bool assignment = false;

    Field& cur() { return fields.back(); }
    void add(const std::string& v, char flag) { cur().add(v, flag); }

    void walk(const std::string& w, bool dq, char litFlag, bool top);
    size_t dollar(const std::string& w, size_t i, bool dq);
    void braced(const std::string& inner, bool dq);
    void addList(const std::vector<std::string>& items, bool at, bool dq);
    void addParams(bool at, bool dq) { addList(sh.params, at, dq); }
    bool param(const std::string& name, std::string& value);
    size_t tilde(const std::string& w, size_t i);
};

bool Expander::param(const std::string& name, std::string& value) {
    if (name.empty()) return false;
    if (isdigit((unsigned char)name[0])) {
        size_t n = strtoul(name.c_str(), nullptr, 10);
        if (n == 0) { value = sh.name0; return true; }
        if (n > sh.params.size()) return false;
        value = sh.params[n - 1];
        return true;
    }
    if (name == "#") value = std::to_string(sh.params.size());
    else if (name == "?") value = std::to_string(sh.lastStatus);
    else if (name == "$") value = std::to_string(sh.rootPid);
    else if (name == "!") {
        if (!sh.lastBg) return false;
        value = std::to_string(sh.lastBg);
    } else if (name == "-") {
        value.clear();
        if (sh.opt.errexit) value += 'e';
        if (sh.interactive) value += 'i';
        if (sh.opt.nounset) value += 'u';
        if (sh.opt.xtrace) value += 'x';
    } else if (name == "@" || name == "*") {
        value.clear();
        for (size_t i = 0; i < sh.params.size(); ++i) value += (i ? " " : "") + sh.params[i];
        return !sh.params.empty();
    } else return sh.lookup(name, value);
    return true;
}

void Expander::addList(const std::vector<std::string>& items, bool at, bool dq) {
    if (dq && !at) {
        std::string ifs = sh.get("IFS", " \t\n"), joined;
        for (size_t i = 0; i < items.size(); ++i) {
            if (i && !ifs.empty()) joined += ifs[0];
            joined += items[i];
        }
        add(joined, QUOTED);
        return;
    }
    if (items.empty()) {
        cur().emptyAt = true;
        return;
    }
    for (size_t i = 0; i < items.size(); ++i) {
        if (i) {
            fields.emplace_back();
            cur().quoted = dq;
        }
        add(items[i], dq ? QUOTED : EXPANDED);
    }
}

std::string ansiC(const std::string& s) {
    std::string r;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\\' || i + 1 >= s.size()) { r += s[i]; continue; }
        char c = s[++i];
        const char* from = "abefnrtv\\'\"";
        const char* to = "\a\b\033\f\n\r\t\v\\'\"";
        if (const char* p = strchr(from, c)) r += to[p - from];
        else if (c == 'x' && i + 1 < s.size()) {
            size_t n = 0;
            while (n < 2 && i + 1 + n < s.size() && isxdigit((unsigned char)s[i + 1 + n])) ++n;
            r += (char)strtol(s.substr(i + 1, n).c_str(), nullptr, 16);
            i += n;
        } else { r += '\\'; r += c; }
    }
    return r;
}

size_t Expander::dollar(const std::string& w, size_t i, bool dq) {
    char flag = dq ? QUOTED : EXPANDED;
    if (i + 1 >= w.size()) { add("$", flag); return i + 1; }
    char c = w[i + 1];
    if (c == '\'' && !dq) {
        size_t e = Parser::skipDollar(w, i);
        add(ansiC(w.substr(i + 2, e - i - 3)), QUOTED);
        cur().quoted = true;
        return e;
    }
    if (c == '(') {
        size_t e = Parser::skipDollar(w, i);
        if (i + 2 < w.size() && w[i + 2] == '(' && e >= i + 5 && w[e - 2] == ')')
            add(std::to_string(sh.arith(sh.expandString("\"" + w.substr(i + 3, e - i - 5) + "\""))), flag);
        else
            add(sh.commandSubstitution(w.substr(i + 2, e - i - 3)), flag);
        return e;
    }
    if (c == '{') {
        size_t e = Parser::skipDollar(w, i);
        braced(w.substr(i + 2, e - i - 3), dq);
        return e;
    }
    size_t e = i + 2;
    if (isalpha((unsigned char)c) || c == '_') {
        while (e < w.size() && (isalnum((unsigned char)w[e]) || w[e] == '_')) ++e;
    } else if (!isdigit((unsigned char)c) && !strchr("@*#?$!-", c)) {
        add("$", flag);
        return i + 1;
    }
    std::string name = w.substr(i + 1, e - i - 1), value;
    if (name == "@" || name == "*") addParams(name == "@", dq);
    else if (param(name, value)) add(value, flag);
    else if (sh.opt.nounset) throw ShellError{name + ": unbound variable"};
    return e;
}

bool boundary(const std::string& s, size_t i) { return i >= s.size() || (s[i] & 0xC0) != 0x80; }

bool matches(const std::string& pattern, const std::string& s) { return globMatch(pattern, s); }

std::string changeCase(const std::string& s, bool upper, bool all) {
    std::string r;
    std::mbstate_t in{}, out{};
    for (size_t i = 0; i < s.size();) {
        wchar_t wc;
        size_t n = mbrtowc(&wc, s.data() + i, s.size() - i, &in);
        if (n == 0 || n > s.size() - i) { r += s[i++]; in = {}; continue; }
        if (all || i == 0) wc = upper ? towupper(wc) : towlower(wc);
        char buf[16];
        size_t m = wcrtomb(buf, wc, &out);
        if (m <= sizeof buf) r.append(buf, m);
        else r.append(s, i, n);
        i += n;
    }
    return r;
}

std::string applyPattern(Shell& sh, std::string value, const std::string& rest) {
    char op = rest[0];
    if (op == '^' || op == ',') return changeCase(value, op == '^', rest.size() > 1 && rest[1] == op);
    if (op == '#' || op == '%') {
        bool longest = rest.size() > 1 && rest[1] == op;
        std::string pat = sh.expandPattern(rest.substr(longest ? 2 : 1));
        size_t n = value.size();
        for (size_t k = 0; k <= n; ++k) {
            size_t len = longest ? n - k : k;
            if (!boundary(value, op == '#' ? len : n - len)) continue;
            if (op == '#' && matches(pat, value.substr(0, len))) return value.substr(len);
            if (op == '%' && matches(pat, value.substr(n - len))) return value.substr(0, n - len);
        }
        return value;
    }
    bool all = rest.size() > 1 && rest[1] == '/';
    size_t from = all ? 2 : 1;
    char anchor = !all && from < rest.size() && (rest[from] == '#' || rest[from] == '%') ? rest[from++] : 0;
    size_t slash = from;
    while (slash < rest.size() && rest[slash] != '/') slash += rest[slash] == '\\' ? 2 : 1;
    slash = std::min(slash, rest.size());
    std::string pat = sh.expandPattern(rest.substr(from, slash - from));
    std::string repl = slash < rest.size() ? sh.expandString(rest.substr(slash + 1)) : "";
    std::string result, literal;
    if (anchor == '#') {
        for (size_t b = value.size() + 1; b-- > 0;)
            if (boundary(value, b) && matches(pat, value.substr(0, b))) return repl + value.substr(b);
        return value;
    }
    if (anchor == '%') {
        for (size_t a = 0; a <= value.size(); ++a)
            if (boundary(value, a) && matches(pat, value.substr(a))) return value.substr(0, a) + repl;
        return value;
    }
    if (literalPattern(pat, literal)) {
        size_t a = 0, hit;
        while (!literal.empty() && (hit = value.find(literal, a)) != std::string::npos) {
            result.append(value, a, hit - a);
            result += repl;
            a = hit + literal.size();
            if (!all) break;
        }
        return result + value.substr(a);
    }
    for (size_t a = 0; a < value.size();) {
        size_t b = value.size();
        while (b > a && !(boundary(value, b) && matches(pat, value.substr(a, b - a)))) --b;
        if (b > a) {
            result += repl;
            a = b;
            if (!all) return result + value.substr(a);
        } else {
            do result += value[a++];
            while (!boundary(value, a));
        }
    }
    return value.empty() ? value : result;
}

void Expander::braced(const std::string& in, bool dq) {
    char flag = dq ? QUOTED : EXPANDED;
    auto bad = [&] { return ShellError{"${" + in + "}: bad substitution"}; };
    if (in.empty()) throw bad();
    size_t p = 0;
    bool length = false, indirect = false;
    if (in.size() > 1 && in[0] == '#') { length = true; p = 1; }
    else if (in.size() > 1 && in[0] == '!') { indirect = true; p = 1; }
    size_t s = p;
    if (p < in.size() && (isalpha((unsigned char)in[p]) || in[p] == '_'))
        while (p < in.size() && (isalnum((unsigned char)in[p]) || in[p] == '_')) ++p;
    else if (p < in.size() && isdigit((unsigned char)in[p]))
        while (p < in.size() && isdigit((unsigned char)in[p])) ++p;
    else if (p < in.size() && strchr("@*#?$!-", in[p])) ++p;
    std::string name = in.substr(s, p - s), subscript;
    bool subscripted = false;
    if (isName(name) && p < in.size() && in[p] == '[') {
        int level = 0;
        size_t q = p;
        for (; q < in.size(); ++q) {
            if (in[q] == '[') ++level;
            else if (in[q] == ']' && --level == 0) break;
        }
        if (q >= in.size()) throw bad();
        subscript = in.substr(p + 1, q - p - 1);
        subscripted = true;
        p = q + 1;
    }
    std::string rest = in.substr(p), value;
    if (name.empty() || (length && !rest.empty())) throw bad();

    bool positional = name == "@" || name == "*";
    bool whole = subscripted && (subscript == "@" || subscript == "*");
    bool list = positional || whole, at = name == "@" || subscript == "@";
    std::vector<std::string> items;
    if (positional) items = sh.params;
    else if (whole) items = sh.arrayItems(name, indirect);
    else if (indirect) {
        std::string target;
        if (param(name, target)) name = target;
    }

    bool isSet;
    if (list) {
        for (size_t i = 0; i < items.size(); ++i) value += (i ? " " : "") + items[i];
        isSet = !items.empty();
    } else if (subscripted) isSet = sh.element(name, subscript, value);
    else isSet = param(name, value);

    auto requireSet = [&] {
        if (!isSet && sh.opt.nounset && !list) throw ShellError{name + ": unbound variable"};
    };
    auto emit = [&] {
        if (list) addList(items, at, dq);
        else add(value, flag);
    };
    if (length) {
        requireSet();
        size_t n = 0;
        for (unsigned char ch : value) n += (ch & 0xC0) != 0x80;
        add(std::to_string(list ? items.size() : n), flag);
        return;
    }
    if (rest.empty()) {
        requireSet();
        emit();
        return;
    }
    bool colon = rest[0] == ':' && rest.size() > 1 && strchr("-=?+", rest[1]);
    char op = rest[colon ? 1 : 0];
    if (strchr("-=?+", op)) {
        std::string word = rest.substr(colon ? 2 : 1);
        bool missing = !isSet || (colon && value.empty());
        if (op == '+') {
            if (!missing) walk(word, dq, flag, true);
        } else if (!missing) {
            emit();
        } else if (op == '-') {
            walk(word, dq, flag, true);
        } else if (op == '=') {
            if (!isName(name)) throw ShellError{name + ": cannot assign in this way"};
            std::string v = sh.expandString(word);
            if (subscripted) sh.setElement(name, subscript, v);
            else sh.set(name, v);
            add(v, flag);
        } else {
            std::string msg = sh.expandString(word);
            throw ShellError{name + ": " + (msg.empty() ? "parameter not set" : msg)};
        }
        return;
    }
    requireSet();
    if (strchr("#%/^,", op)) {
        if (list)
            for (auto& item : items) item = applyPattern(sh, item, rest);
        else value = applyPattern(sh, value, rest);
        emit();
    } else if (op == ':') {
        size_t second = rest.find(':', 1);
        if (positional) items.insert(items.begin(), sh.name0);
        std::vector<size_t> chars;
        for (size_t k = 0; !list && k < value.size(); ++k)
            if (boundary(value, k)) chars.push_back(k);
        long long n = list ? items.size() : chars.size();
        long long off = sh.arith(sh.expandString(rest.substr(1, second == std::string::npos ? std::string::npos : second - 1)));
        if (off < 0) off += n;
        off = std::max(0LL, std::min(off, n));
        long long len = n - off;
        if (second != std::string::npos) {
            long long l = sh.arith(sh.expandString(rest.substr(second + 1)));
            len = l < 0 ? std::max(0LL, n + l - off) : std::min(l, len);
        }
        if (list) {
            addList(std::vector<std::string>(items.begin() + off, items.begin() + off + len), at, dq);
        } else {
            chars.push_back(value.size());
            add(value.substr(chars[off], chars[off + len] - chars[off]), flag);
        }
    } else {
        throw bad();
    }
}

size_t Expander::tilde(const std::string& w, size_t i) {
    size_t e = i + 1;
    while (e < w.size() && w[e] != '/' && !(assignment && w[e] == ':')) {
        if (strchr("'\"\\$`", w[e])) return i;
        ++e;
    }
    std::string user = w.substr(i + 1, e - i - 1), home;
    if (user.empty()) {
        if (!sh.lookup("HOME", home)) return i;
    } else if (user == "+") home = sh.get("PWD");
    else if (user == "-") home = sh.get("OLDPWD");
    else if (passwd* pw = getpwnam(user.c_str())) home = pw->pw_dir;
    else return i;
    add(home, QUOTED);
    return e;
}

void Expander::walk(const std::string& w, bool dq, char litFlag, bool top) {
    size_t i = 0;
    while (i < w.size()) {
        char c = w[i];
        if (!dq && c == '~' && top && (i == 0 || (assignment && w[i - 1] == ':'))) {
            size_t e = tilde(w, i);
            if (e != i) { i = e; continue; }
        }
        if (c == '\'' && !dq) {
            size_t e = Parser::skipSingle(w, i);
            add(w.substr(i + 1, e - i - 2), QUOTED);
            cur().quoted = true;
            i = e;
        } else if (c == '"') {
            size_t e = Parser::skipDouble(w, i);
            cur().quoted = true;
            walk(w.substr(i + 1, e - i - 2), true, QUOTED, false);
            i = e;
        } else if (c == '\\') {
            if (i + 1 >= w.size()) { add("\\", QUOTED); ++i; continue; }
            char n = w[i + 1];
            if (n != '\n') {
                if (dq && !strchr("$`\"\\", n)) add("\\", QUOTED);
                add(std::string(1, n), QUOTED);
                cur().quoted = true;
            }
            i += 2;
        } else if (c == '$') {
            i = dollar(w, i, dq);
        } else if (c == '`') {
            size_t e = Parser::skipBacktick(w, i);
            std::string code;
            for (size_t j = i + 1; j + 1 < e; ++j) {
                if (w[j] == '\\' && strchr("$`\\", w[j + 1])) ++j;
                code += w[j];
            }
            add(sh.commandSubstitution(code), dq ? QUOTED : EXPANDED);
            i = e;
        } else if (!dq && (c == '<' || c == '>') && i + 1 < w.size() && w[i + 1] == '(') {
            size_t e = Parser::skipSubst(w, i + 1);
            int fd[2];
            if (pipe(fd) < 0) throw ShellError{std::string("pipe: ") + strerror(errno)};
            bool input = c == '<';
            std::string code = w.substr(i + 2, e - i - 3);
            pid_t pid = sh.spawn(-1, false);
            if (pid == 0) {
                dup2(input ? fd[1] : fd[0], input ? 1 : 0);
                close(fd[0]);
                close(fd[1]);
                int st;
                try { st = sh.runString(code); } catch (ExitEx& ex) { st = ex.status; }
                _exit(st);
            }
            sh.strays.push_back(pid);
            close(input ? fd[1] : fd[0]);
            int keep = fcntl(input ? fd[0] : fd[1], F_DUPFD, 60);
            close(input ? fd[0] : fd[1]);
            sh.procSubFds.push_back(keep);
            add("/dev/fd/" + std::to_string(keep), QUOTED);
            i = e;
        } else {
            add(std::string(1, c), dq ? QUOTED : litFlag);
            ++i;
        }
    }
}

void split(const Field& f, const std::string& ifs, Fields& result) {
    Field cur;
    bool has = false, endedBySpace = false;
    auto emit = [&] { result.push_back(cur); cur = Field(); has = false; };
    for (size_t i = 0; i < f.s.size(); ++i) {
        char c = f.s[i];
        if (f.m[i] == EXPANDED && ifs.find(c) != std::string::npos) {
            if (c == ' ' || c == '\t' || c == '\n') {
                if (has) { emit(); endedBySpace = true; }
            } else {
                if (has || !endedBySpace) emit();
                endedBySpace = false;
            }
        } else {
            cur.add(std::string(1, c), f.m[i]);
            has = true;
            endedBySpace = false;
        }
    }
    if (has || (f.quoted && !(f.emptyAt && f.s.empty()) && f.s.empty())) emit();
}

std::string escapePattern(const Field& f) {
    std::string r;
    for (size_t i = 0; i < f.s.size(); ++i) {
        if (f.m[i] == QUOTED && strchr("*?[]\\-!^", f.s[i])) r += '\\';
        r += f.s[i];
    }
    return r;
}

bool hasGlob(const Field& f) {
    for (size_t i = 0; i < f.s.size(); ++i) {
        if (f.m[i] == QUOTED) continue;
        if (f.s[i] == '*' || f.s[i] == '?') return true;
        if (f.s[i] == '[' && f.s.find(']', i + 1) != std::string::npos) return true;
    }
    return false;
}

void braceExpand(const std::string& w, std::vector<std::string>& result, int depth = 0) {
    for (size_t i = 0; i < w.size() && depth < 32;) {
        char c = w[i];
        if (c == '\\') i += 2;
        else if (c == '\'') i = Parser::skipSingle(w, i);
        else if (c == '"') i = Parser::skipDouble(w, i);
        else if (c == '`') i = Parser::skipBacktick(w, i);
        else if (c == '$') i = Parser::skipDollar(w, i);
        else if (c == '{') {
            int level = 0;
            std::vector<size_t> commas;
            size_t j = i, close = std::string::npos;
            while (j < w.size()) {
                if (w[j] == '\\') j += 2;
                else if (w[j] == '\'') j = Parser::skipSingle(w, j);
                else if (w[j] == '"') j = Parser::skipDouble(w, j);
                else if (w[j] == '$') j = Parser::skipDollar(w, j);
                else {
                    if (w[j] == '{') ++level;
                    else if (w[j] == '}' && --level == 0) { close = j; break; }
                    else if (w[j] == ',' && level == 1) commas.push_back(j);
                    ++j;
                }
            }
            if (close == std::string::npos) { ++i; continue; }
            std::vector<std::string> alts;
            std::string inner = w.substr(i + 1, close - i - 1);
            if (!commas.empty()) {
                size_t from = i + 1;
                commas.push_back(close);
                for (size_t k : commas) { alts.push_back(w.substr(from, k - from)); from = k + 1; }
            } else {
                size_t dots = inner.find("..");
                if (dots != std::string::npos) {
                    std::string a = inner.substr(0, dots), b = inner.substr(dots + 2);
                    long step = 1;
                    size_t more = b.find("..");
                    if (more != std::string::npos) {
                        step = std::max(1L, labs(strtol(b.c_str() + more + 2, nullptr, 10)));
                        b.erase(more);
                    }
                    char *ea, *eb;
                    long x = strtol(a.c_str(), &ea, 10), y = strtol(b.c_str(), &eb, 10);
                    auto padded = [](const std::string& s) { size_t k = s[0] == '-'; return s.size() > k + 1 && s[k] == '0'; };
                    if (!a.empty() && !b.empty() && !*ea && !*eb && labs(x - y) / step < 100000) {
                        size_t width = padded(a) || padded(b) ? std::max(a.size(), b.size()) : 0;
                        for (long v = x; x <= y ? v <= y : v >= y; v += x <= y ? step : -step) {
                            std::string n = std::to_string(v);
                            if (n.size() < width) n.insert(v < 0 ? 1 : 0, width - n.size(), '0');
                            alts.push_back(n);
                        }
                    } else if (a.size() == 1 && b.size() == 1 && isalpha((unsigned char)a[0]) && isalpha((unsigned char)b[0])) {
                        for (int v = a[0]; a[0] <= b[0] ? v <= b[0] : v >= b[0]; v += a[0] <= b[0] ? step : -step)
                            alts.push_back(std::string(1, (char)v));
                    }
                }
            }
            if (alts.empty()) { ++i; continue; }
            for (auto& alt : alts) braceExpand(w.substr(0, i) + alt + w.substr(close + 1), result, depth + 1);
            return;
        } else ++i;
    }
    result.push_back(w);
}

}

std::vector<std::string> Shell::expandWords(const std::vector<std::string>& words) {
    std::vector<std::string> result, raw;
    for (auto& w : words) {
        if (w.find('{') == std::string::npos) raw.push_back(w);
        else braceExpand(w, raw);
    }
    std::string ifs = get("IFS", " \t\n");
    for (auto& w : raw) {
        Expander ex{*this};
        ex.walk(w, false, LIT, true);
        for (auto& field : ex.fields) {
            Fields parts;
            split(field, ifs, parts);
            for (auto& f : parts) {
                if (!opt.noglob && hasGlob(f)) {
                    glob_t g{};
                    if (glob(escapePattern(f).c_str(), opt.dotglob ? GLOB_PERIOD : 0, nullptr, &g) == 0) {
                        size_t before = result.size();
                        for (size_t i = 0; i < g.gl_pathc; ++i) {
                            std::string path = g.gl_pathv[i], last = path.substr(path.rfind('/') + 1);
                            if (opt.dotglob && (last == "." || last == "..")) continue;
                            result.push_back(path);
                        }
                        globfree(&g);
                        if (result.size() > before || opt.nullglob) continue;
                    } else {
                        globfree(&g);
                        if (opt.nullglob) continue;
                    }
                }
                result.push_back(f.s);
            }
        }
    }
    return result;
}

static std::string joined(const Fields& fields, bool pattern) {
    std::string r;
    for (size_t i = 0; i < fields.size(); ++i) r += (i ? " " : "") + (pattern ? escapePattern(fields[i]) : fields[i].s);
    return r;
}

std::string Shell::expandString(const std::string& raw) {
    Expander ex{*this};
    ex.walk(raw, false, LIT, true);
    return joined(ex.fields, false);
}

std::string Shell::expandAssign(const std::string& raw) {
    Expander ex{*this};
    ex.assignment = true;
    ex.walk(raw, false, LIT, true);
    return joined(ex.fields, false);
}

std::string Shell::expandPattern(const std::string& raw) {
    Expander ex{*this};
    ex.walk(raw, false, LIT, true);
    return joined(ex.fields, true);
}

std::string Shell::expandHeredoc(const std::string& body) {
    Expander ex{*this};
    for (size_t i = 0; i < body.size();) {
        if (body[i] == '\\' && i + 1 < body.size() && strchr("$`\\\n", body[i + 1])) {
            if (body[i + 1] != '\n') ex.add(std::string(1, body[i + 1]), QUOTED);
            i += 2;
        } else if (body[i] == '$') {
            i = ex.dollar(body, i, true);
        } else if (body[i] == '`') {
            size_t e = Parser::skipBacktick(body, i);
            ex.add(commandSubstitution(body.substr(i + 1, e - i - 2)), QUOTED);
            i = e;
        } else ex.add(std::string(1, body[i++]), QUOTED);
    }
    return joined(ex.fields, false);
}

std::string Shell::commandSubstitution(const std::string& code) {
    size_t start = code.find_first_not_of(" \t\n");
    if (start != std::string::npos && code[start] == '<' && start + 1 < code.size() && code[start + 1] != '<' &&
        code[start + 1] != '(') {
        std::vector<std::string> words = Parser::splitWords(code.substr(start + 1));
        if (words.size() == 1) {
            std::ifstream in(expandString(words[0]), std::ios::binary);
            substRan = true;
            substStatus = in ? 0 : 1;
            if (!in) { err(expandString(words[0]) + ": " + strerror(errno)); return ""; }
            std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            while (!data.empty() && data.back() == '\n') data.pop_back();
            return data;
        }
    }
    int fd[2];
    if (pipe(fd) < 0) throw ShellError{std::string("pipe: ") + strerror(errno)};
    pid_t pid = spawn(-1, false);
    if (pid == 0) {
        close(fd[0]);
        if (fd[1] != 1) { dup2(fd[1], 1); close(fd[1]); }
        int st;
        try { st = runString(code); } catch (ExitEx& e) { st = e.status; } catch (...) { st = 1; }
        _exit(runExitTrap(st));
    }
    close(fd[1]);
    std::string data;
    char buf[4096];
    for (;;) {
        ssize_t n = read(fd[0], buf, sizeof buf);
        if (n > 0) data.append(buf, n);
        else if (n == 0 || errno != EINTR) break;
    }
    close(fd[0]);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    substStatus = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    substRan = true;
    checkInterrupt();
    data.erase(std::remove(data.begin(), data.end(), '\0'), data.end());
    while (!data.empty() && data.back() == '\n') data.pop_back();
    return data;
}

}
