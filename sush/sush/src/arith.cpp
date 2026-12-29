#include <regex.h>
#include <algorithm>
#include <cstring>
#include "shell.hpp"

namespace sush {
namespace {

using i64 = long long;
using u64 = unsigned long long;

struct Arith {
    Shell& sh;
    const std::string& s;
    int depth;
    size_t p = 0;
    bool live = true;
    int nesting = 0;

    [[noreturn]] void fail(const std::string& why = "syntax error") { throw ShellError{"arithmetic: " + why + ": \"" + s + "\""}; }
    void space() { while (p < s.size() && isspace((unsigned char)s[p])) ++p; }
    bool eat(const char* op) {
        space();
        if (s.compare(p, strlen(op), op) != 0) return false;
        p += strlen(op);
        return true;
    }
    std::string name() {
        space();
        size_t start = p;
        if (p < s.size() && (isalpha((unsigned char)s[p]) || s[p] == '_'))
            while (p < s.size() && (isalnum((unsigned char)s[p]) || s[p] == '_')) ++p;
        return s.substr(start, p - start);
    }
    struct Ref { std::string name, sub; bool indexed = false; };
    Ref ref() {
        Ref r{name(), "", false};
        if (!r.name.empty() && p < s.size() && s[p] == '[') {
            int level = 0;
            size_t q = p;
            for (; q < s.size(); ++q) {
                if (s[q] == '[') ++level;
                else if (s[q] == ']' && --level == 0) break;
            }
            if (q >= s.size()) fail();
            r.sub = s.substr(p + 1, q - p - 1);
            r.indexed = true;
            p = q + 1;
        }
        return r;
    }
    i64 value(const Ref& r) {
        std::string v;
        if (r.indexed ? !sh.element(r.name, r.sub, v) : !sh.lookup(r.name, v)) {
            if (sh.opt.nounset && live) throw ShellError{r.name + ": unbound variable"};
            return 0;
        }
        return v.empty() ? 0 : sh.arith(v, depth + 1);
    }
    void store(const Ref& r, i64 v) {
        if (!live) return;
        if (r.indexed) sh.setElement(r.name, r.sub, std::to_string(v));
        else sh.set(r.name, std::to_string(v));
    }

    i64 apply(const std::string& op, i64 a, i64 b) {
        if (op == "+") return (i64)((u64)a + (u64)b);
        if (op == "-") return (i64)((u64)a - (u64)b);
        if (op == "*") return (i64)((u64)a * (u64)b);
        if (op == "/" || op == "%") {
            if (b == 0) { if (live) fail("division by zero"); return 0; }
            if (b == -1) return op == "/" ? (i64)(0 - (u64)a) : 0;
            return op == "/" ? a / b : a % b;
        }
        if (op == "<<") return (i64)((u64)a << (b & 63));
        if (op == ">>") return a >> (b & 63);
        if (op == "&") return a & b;
        if (op == "^") return a ^ b;
        if (op == "|") return a | b;
        if (op == "<") return a < b;
        if (op == ">") return a > b;
        if (op == "<=") return a <= b;
        if (op == ">=") return a >= b;
        if (op == "==") return a == b;
        return a != b;
    }

    i64 comma() {
        i64 v = assign();
        while (eat(",")) v = assign();
        return v;
    }
    i64 assign() {
        if (++nesting > 200) fail("expression too deeply nested");
        size_t back = p;
        Ref var = ref();
        if (!var.name.empty()) {
            static const char* ops[] = {"<<=", ">>=", "+=", "-=", "*=", "/=", "%=", "&=", "^=", "|=", "="};
            for (const char* op : ops) {
                space();
                if (std::string(op) == "=" && s.compare(p, 2, "==") == 0) break;
                if (!eat(op)) continue;
                i64 rhs = assign();
                std::string bare(op, strlen(op) - 1);
                if (!bare.empty()) rhs = apply(bare, value(var), rhs);
                store(var, rhs);
                --nesting;
                return rhs;
            }
        }
        p = back;
        i64 v = ternary();
        --nesting;
        return v;
    }
    i64 ternary() {
        i64 c = binary(0);
        if (!eat("?")) return c;
        bool was = live;
        live = was && c;
        i64 a = assign();
        if (!eat(":")) fail();
        live = was && !c;
        i64 b = assign();
        live = was;
        return c ? a : b;
    }
    i64 binary(int level) {
        static const std::vector<std::vector<std::string>> levels = {
            {"||"}, {"&&"}, {"|"}, {"^"}, {"&"}, {"==", "!="}, {"<=", ">=", "<", ">"}, {"<<", ">>"}, {"+", "-"}, {"*", "/", "%"}};
        if (level == (int)levels.size()) return power();
        i64 v = binary(level + 1);
        for (;;) {
            space();
            std::string found;
            for (auto& op : levels[level]) {
                if (s.compare(p, op.size(), op) != 0) continue;
                char next = p + op.size() < s.size() ? s[p + op.size()] : 0;
                if (op.size() == 1 && (next == '=' || (next == op[0] && strchr("<>&|", op[0])))) continue;
                if ((op == "<<" || op == ">>") && next == '=') continue;
                found = op;
                break;
            }
            if (found.empty()) return v;
            p += found.size();
            if (found == "&&" || found == "||") {
                bool was = live;
                live = was && (found == "&&" ? v != 0 : v == 0);
                i64 r = binary(level + 1);
                live = was;
                v = found == "&&" ? (v && r) : (v || r);
            } else v = apply(found, v, binary(level + 1));
        }
    }
    i64 power() {
        i64 base = unary();
        if (!eat("**")) return base;
        i64 exp = power();
        if (exp < 0) fail("negative exponent");
        u64 r = 1, b = base;
        for (; exp; exp >>= 1, b *= b)
            if (exp & 1) r *= b;
        return r;
    }
    i64 unary() {
        if (++nesting > 400) fail("expression too deeply nested");
        i64 v;
        if (eat("++") || eat("--")) {
            int d = s[p - 1] == '+' ? 1 : -1;
            Ref var = ref();
            if (var.name.empty()) fail();
            v = apply("+", value(var), d);
            store(var, v);
        } else if (eat("!")) v = !unary();
        else if (eat("~")) v = ~unary();
        else if (eat("-")) v = apply("-", 0, unary());
        else if (eat("+")) v = unary();
        else v = primary();
        --nesting;
        return v;
    }
    i64 primary() {
        if (eat("(")) {
            i64 v = comma();
            if (!eat(")")) fail();
            return v;
        }
        space();
        if (p < s.size() && isdigit((unsigned char)s[p])) {
            const char* start = s.c_str() + p;
            char* end;
            i64 v = (i64)strtoull(start, &end, 0);
            p += end - start;
            if (p < s.size() && s[p] == '#') {
                i64 base = strtoll(start, nullptr, 10);
                if (base < 2 || base > 36) fail("invalid base");
                const char* digits = s.c_str() + ++p;
                v = (i64)strtoull(digits, &end, (int)base);
                if (end == digits) fail("invalid number");
                p += end - digits;
            }
            if (p < s.size() && (isalnum((unsigned char)s[p]) || s[p] == '_')) fail("invalid number");
            return v;
        }
        Ref var = ref();
        if (var.name.empty()) fail();
        i64 v = value(var);
        if (eat("++")) store(var, apply("+", v, 1));
        else if (eat("--")) store(var, apply("-", v, 1));
        return v;
    }
};

struct Cond {
    Shell& sh;
    const std::vector<std::string>& t;
    size_t p = 0;

    bool is(const char* s) const { return p < t.size() && t[p] == s; }
    [[noreturn]] void fail() { throw ShellError{"[[: syntax error in conditional expression"}; }
    bool orExpr(bool live) {
        bool v = andExpr(live);
        while (is("||")) { ++p; bool r = andExpr(live && !v); v = v || r; }
        return v;
    }
    bool andExpr(bool live) {
        bool v = notExpr(live);
        while (is("&&")) { ++p; bool r = notExpr(live && v); v = v && r; }
        return v;
    }
    bool notExpr(bool live) {
        if (is("!")) { ++p; return !notExpr(live); }
        return primary(live);
    }
    bool primary(bool live) {
        if (p >= t.size()) fail();
        if (is("(")) {
            ++p;
            bool v = orExpr(live);
            if (!is(")")) fail();
            ++p;
            return v;
        }
        if (t[p].size() == 2 && t[p][0] == '-' && strchr("abcdefghknprstuvwxzLSOG", t[p][1]) && p + 1 < t.size()) {
            std::string op = t[p++], arg = t[p++];
            if (!live) return false;
            std::string v = sh.expandString(arg);
            if (op == "-z") return v.empty();
            if (op == "-n") return !v.empty();
            if (op == "-v") {
                std::string unused;
                size_t open = v.find('[');
                if (open != std::string::npos && v.back() == ']')
                    return sh.element(v.substr(0, open), v.substr(open + 1, v.size() - open - 2), unused);
                return sh.lookup(v, unused);
            }
            return fileTest(op, v);
        }
        std::string lhs = t[p++];
        static const char* ops[] = {"==", "=", "!=", "=~", "<", ">", "-eq", "-ne", "-lt", "-le", "-gt", "-ge", "-nt", "-ot", "-ef"};
        bool binary = false;
        for (const char* o : ops) binary = binary || is(o);
        if (!binary) return live && !sh.expandString(lhs).empty();
        std::string op = t[p++];
        if (p >= t.size()) fail();
        std::string rhs = t[p++];
        if (!live) return false;
        std::string a = sh.expandString(lhs);
        if (op == "==" || op == "=" || op == "!=")
            return globMatch(sh.expandPattern(rhs), a) != (op == "!=");
        if (op == "=~") {
            regex_t re;
            std::string pattern = sh.expandString(rhs);
            if (regcomp(&re, pattern.c_str(), REG_EXTENDED) != 0) throw ShellError{"[[: invalid regular expression"};
            std::vector<regmatch_t> m(re.re_nsub + 1);
            bool ok = regexec(&re, a.c_str(), m.size(), m.data(), 0) == 0;
            regfree(&re);
            auto found = std::make_shared<Array>();
            for (size_t i = 0; ok && i < m.size(); ++i)
                found->list[i] = m[i].rm_so < 0 ? "" : a.substr(m[i].rm_so, m[i].rm_eo - m[i].rm_so);
            sh.vars["BASH_REMATCH"] = Var{"", false, false, true, found};
            return ok;
        }
        std::string b = sh.expandString(rhs);
        if (op == "<") return a < b;
        if (op == ">") return a > b;
        if (op == "-nt" || op == "-ot" || op == "-ef") {
            std::vector<std::string> args = {"[", a, op, b, "]"};
            return builtins().at("[")(sh, args) == 0;
        }
        i64 x = sh.arith(a), y = sh.arith(b);
        if (op == "-eq") return x == y;
        if (op == "-ne") return x != y;
        if (op == "-lt") return x < y;
        if (op == "-le") return x <= y;
        if (op == "-gt") return x > y;
        return x >= y;
    }
};

}

long long Shell::arith(const std::string& expr, int depth) {
    if (depth > 32) throw ShellError{"arithmetic: recursion limit reached"};
    Arith a{*this, expr, depth};
    a.space();
    if (a.p >= expr.size()) return 0;
    i64 v = a.comma();
    a.space();
    if (a.p < expr.size()) a.fail();
    return v;
}

bool Shell::evalCond(const std::vector<std::string>& tokens) {
    Cond c{*this, tokens};
    bool v = c.orExpr(true);
    if (c.p != tokens.size()) c.fail();
    return v;
}

}
