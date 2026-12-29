#include <poll.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include "parser.hpp"
#include "shell.hpp"

namespace sush {
namespace {

using Args = std::vector<std::string>;

bool number(const std::string& s, long long& out) {
    if (s.empty()) return false;
    char* end;
    errno = 0;
    out = strtoll(s.c_str(), &end, 10);
    while (isspace((unsigned char)*end)) ++end;
    return !*end && !errno;
}

int usage(const std::string& text) {
    err("usage: " + text);
    return 2;
}

int bTrue(Shell&, Args&) { return 0; }
int bFalse(Shell&, Args&) { return 1; }

bool escapes(const std::string& s, std::string& r) {
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\\' || i + 1 >= s.size()) { r += s[i]; continue; }
        char c = s[++i];
        const char* from = "abefnrtv\\";
        const char* to = "\a\b\033\f\n\r\t\v\\";
        if (c == 'c') return false;
        if (const char* p = strchr(from, c)) r += to[p - from];
        else if (c == '0' || c == 'x') {
            int base = c == 'x' ? 16 : 8, max = c == 'x' ? 2 : 3, n = 0, v = 0;
            while (n < max && i + 1 < s.size() && isxdigit((unsigned char)s[i + 1]) && (base == 16 || (s[i + 1] >= '0' && s[i + 1] < '8'))) {
                char d = s[++i];
                v = v * base + (isdigit((unsigned char)d) ? d - '0' : (tolower(d) - 'a' + 10));
                ++n;
            }
            r += (char)v;
        } else { r += '\\'; r += c; }
    }
    return true;
}

int bEcho(Shell&, Args& a) {
    size_t i = 1;
    bool newline = true, interpret = false;
    for (; i < a.size() && a[i].size() > 1 && a[i][0] == '-' && a[i].find_first_not_of("neE", 1) == std::string::npos; ++i)
        for (char c : a[i].substr(1)) {
            if (c == 'n') newline = false;
            else interpret = c == 'e';
        }
    std::string line;
    for (size_t k = i; k < a.size(); ++k) {
        if (k > i) line += ' ';
        if (!interpret) line += a[k];
        else if (!escapes(a[k], line)) { out(line); return 0; }
    }
    if (newline) line += '\n';
    ssize_t n = line.empty() ? 0 : write(1, line.data(), line.size());
    if (n < 0) { err(std::string("echo: ") + strerror(errno)); return 1; }
    if ((size_t)n < line.size()) writeAll(1, line.substr(n));
    return 0;
}

template <class T>
std::string format(const std::string& spec, T value) {
    int n = snprintf(nullptr, 0, spec.c_str(), value);
    if (n < 0) return "";
    std::string r(n + 1, '\0');
    snprintf(&r[0], n + 1, spec.c_str(), value);
    r.resize(n);
    return r;
}

int bPrintf(Shell& sh, Args& a) {
    size_t first = 1;
    std::string var;
    if (a.size() > 2 && a[1] == "-v") { var = a[2]; first = 3; }
    if (first < a.size() && a[first] == "--") ++first;
    if (first >= a.size()) return usage("printf [-v var] format [args...]");
    const std::string fmt = a[first];
    size_t next = first + 1;
    std::string result;
    int status = 0;
    auto arg = [&]() -> std::string { return next < a.size() ? a[next++] : ""; };
    auto integer = [&]() -> long long {
        std::string s = arg();
        if (s.size() > 1 && (s[0] == '\'' || s[0] == '"')) return (unsigned char)s[1];
        char* end;
        long long v = strtoll(s.c_str(), &end, 0);
        if (*end) { err("printf: " + s + ": invalid number"); status = 1; }
        return v;
    };
    for (;;) {
        size_t before = next;
        for (size_t i = 0; i < fmt.size(); ++i) {
            if (fmt[i] == '\\' && i + 1 < fmt.size()) {
                size_t len = 2;
                if (fmt[i + 1] == 'x' || fmt[i + 1] == '0') while (len < 5 && i + len < fmt.size() && isxdigit((unsigned char)fmt[i + len])) ++len;
                escapes(fmt.substr(i, len), result);
                i += len - 1;
                continue;
            }
            if (fmt[i] != '%') { result += fmt[i]; continue; }
            if (i + 1 < fmt.size() && fmt[i + 1] == '%') { result += '%'; ++i; continue; }
            std::string spec = "%";
            ++i;
            while (i < fmt.size() && strchr("-+ #0123456789.*", fmt[i])) {
                if (fmt[i] == '*') spec += std::to_string(std::max(-4096LL, std::min(4096LL, integer())));
                else spec += fmt[i];
                ++i;
            }
            if (i >= fmt.size() || spec.size() > 12) { err("printf: invalid format"); return 1; }
            char c = fmt[i];
            if (strchr("diouxX", c)) result += format(spec + "ll" + c, integer());
            else if (strchr("eEfFgG", c)) result += format(spec + c, strtod(arg().c_str(), nullptr));
            else if (c == 's') result += format(spec + 's', arg().c_str());
            else if (c == 'c') { std::string s = arg(); if (!s.empty()) result += s[0]; }
            else if (c == 'q') result += shellQuote(arg());
            else if (c == 'b') {
                std::string r;
                bool more = escapes(arg(), r);
                result += r;
                if (!more) goto done;
            } else { err(std::string("printf: %") + c + ": invalid directive"); return 1; }
        }
        if (next >= a.size() || next == before) break;
    }
done:
    if (!var.empty()) sh.set(var, result);
    else out(result);
    return status;
}

std::string normalize(const std::string& path) {
    std::vector<std::string> parts;
    size_t i = 0;
    while (i < path.size()) {
        size_t j = path.find('/', i);
        if (j == std::string::npos) j = path.size();
        std::string p = path.substr(i, j - i);
        if (p == "..") { if (!parts.empty()) parts.pop_back(); }
        else if (!p.empty() && p != ".") parts.push_back(p);
        i = j + 1;
    }
    std::string r;
    for (auto& p : parts) r += "/" + p;
    return r.empty() ? "/" : r;
}

int changeDir(Shell& sh, const std::string& dir, bool physical = false) {
    std::string old = sh.get("PWD"), logical = normalize(dir[0] == '/' ? dir : old + "/" + dir);
    char buf[4096];
    if (physical || chdir(logical.c_str()) != 0) {
        if (chdir(dir.c_str()) != 0) {
            err("cd: " + dir + ": " + strerror(errno));
            return 1;
        }
        if (getcwd(buf, sizeof buf)) logical = buf;
    }
    sh.set("OLDPWD", old);
    sh.set("PWD", logical);
    sh.exportVar("OLDPWD");
    sh.exportVar("PWD");
    return 0;
}

int bCd(Shell& sh, Args& a) {
    size_t i = 1;
    bool physical = false;
    while (i < a.size() && (a[i] == "-L" || a[i] == "-P" || a[i] == "--")) physical = a[i++] == "-P";
    if (a.size() > i + 1) { err("cd: too many arguments"); return 1; }
    std::string dir = i < a.size() ? a[i] : sh.get("HOME");
    bool print = dir == "-";
    if (print) dir = sh.get("OLDPWD");
    if (dir.empty()) { err("cd: directory not set"); return 1; }
    std::string cdpath = sh.get("CDPATH");
    if (!cdpath.empty() && dir[0] != '/' && dir[0] != '.') {
        size_t s = 0;
        while (s <= cdpath.size()) {
            size_t e = std::min(cdpath.find(':', s), cdpath.size());
            std::string full = cdpath.substr(s, e - s) + "/" + dir;
            struct stat st;
            if (e > s && stat(full.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) { dir = full; print = true; break; }
            s = e + 1;
        }
    }
    int status = changeDir(sh, dir, physical);
    if (!status && print) out(sh.get("PWD") + "\n");
    return status;
}

int bPwd(Shell& sh, Args& a) {
    char buf[4096];
    if (a.size() > 1 && a[1] == "-P" && getcwd(buf, sizeof buf)) out(std::string(buf) + "\n");
    else out(sh.get("PWD") + "\n");
    return 0;
}

int bDirs(Shell& sh, Args&) {
    std::string line = sh.get("PWD");
    for (auto it = sh.dirStack.rbegin(); it != sh.dirStack.rend(); ++it) line += " " + *it;
    out(line + "\n");
    return 0;
}

int bPushd(Shell& sh, Args& a) {
    std::string old = sh.get("PWD");
    if (a.size() < 2) {
        if (sh.dirStack.empty()) { err("pushd: no other directory"); return 1; }
        if (changeDir(sh, sh.dirStack.back())) return 1;
        sh.dirStack.back() = old;
    } else {
        if (changeDir(sh, a[1])) return 1;
        sh.dirStack.push_back(old);
    }
    return bDirs(sh, a);
}

int bPopd(Shell& sh, Args& a) {
    if (sh.dirStack.empty()) { err("popd: directory stack empty"); return 1; }
    if (changeDir(sh, sh.dirStack.back())) return 1;
    sh.dirStack.pop_back();
    return bDirs(sh, a);
}

int bExit(Shell& sh, Args& a) {
    long long n = sh.lastStatus;
    if (a.size() > 1 && !number(a[1], n)) { err("exit: " + a[1] + ": numeric argument required"); n = 2; }
    static size_t warnedAt = 0;
    if (sh.interactive && std::any_of(sh.jobs.begin(), sh.jobs.end(), [](const Job& j) { return j.stopped(); })) {
        if (!warnedAt || sh.history.size() > warnedAt + 1) {
            warnedAt = sh.history.size();
            err("there are stopped jobs (type exit again to quit)");
            return 1;
        }
    }
    throw ExitEx{(int)(n & 255)};
}

int declare(Shell& sh, Args& a, bool readonly) {
    size_t i = 1;
    bool remove = false;
    for (; i < a.size() && a[i].size() > 1 && a[i][0] == '-'; ++i)
        if (a[i] == "-n") remove = true;
    if (i >= a.size()) {
        std::vector<std::string> lines;
        for (auto& v : sh.vars)
            if (readonly ? v.second.readonly : v.second.exported)
                lines.push_back(a[0] + " " + v.first + (v.second.isSet ? "=" + shellQuote(v.second.value) : ""));
        std::sort(lines.begin(), lines.end());
        for (auto& l : lines) out(l + "\n");
        return 0;
    }
    int status = 0;
    for (; i < a.size(); ++i) {
        size_t eq = a[i].find('=');
        std::string name = a[i].substr(0, eq);
        if (!isName(name)) { err(a[0] + ": `" + a[i] + "': not a valid identifier"); status = 1; continue; }
        if (eq != std::string::npos) sh.set(name, a[i].substr(eq + 1));
        if (readonly) {
            auto it = sh.vars.find(name);
            if (it == sh.vars.end()) it = sh.vars.emplace(name, Var{"", false, false, false}).first;
            it->second.readonly = true;
        } else if (remove) {
            auto it = sh.vars.find(name);
            if (it != sh.vars.end()) it->second.exported = false;
            unsetenv(name.c_str());
        } else sh.exportVar(name);
    }
    return status;
}
int bExport(Shell& sh, Args& a) { return declare(sh, a, false); }
int bReadonly(Shell& sh, Args& a) { return declare(sh, a, true); }

int bUnset(Shell& sh, Args& a) {
    size_t i = 1;
    bool fn = false;
    if (i < a.size() && (a[i] == "-f" || a[i] == "-v")) fn = a[i++] == "-f";
    for (; i < a.size(); ++i) {
        size_t open = a[i].find('[');
        if (fn) sh.functions.erase(a[i]);
        else if (open != std::string::npos && a[i].back() == ']')
            sh.unsetElement(a[i].substr(0, open), a[i].substr(open + 1, a[i].size() - open - 2));
        else sh.unset(a[i]);
    }
    return 0;
}

std::string describeVar(const std::string& name, const Var& v) {
    if (!v.array) return name + (v.isSet ? "=" + shellQuote(v.value) : "");
    std::string r = name + "=(";
    size_t start = r.size();
    for (auto& e : v.array->list) r += (r.size() > start ? " " : "") + ("[" + std::to_string(e.first) + "]=" + shellQuote(e.second));
    for (auto& e : v.array->dict) r += (r.size() > start ? " " : "") + ("[" + shellQuote(e.first) + "]=" + shellQuote(e.second));
    return r + ")";
}

int bDeclare(Shell& sh, Args& a) {
    bool isLocal = a[0] == "local", indexed = false, assoc = false, exported = false, readonly = false,
         global = false, print = false, functionsOnly = false;
    if (isLocal && !sh.funcDepth) { err("local: can only be used in a function"); return 1; }
    size_t i = 1;
    for (; i < a.size() && a[i].size() > 1 && a[i][0] == '-'; ++i)
        for (char c : a[i].substr(1)) {
            if (c == 'a') indexed = true;
            else if (c == 'A') assoc = true;
            else if (c == 'x') exported = true;
            else if (c == 'r') readonly = true;
            else if (c == 'g') global = true;
            else if (c == 'p') print = true;
            else if (c == 'f' || c == 'F') functionsOnly = true;
            else if (c == '-') continue;
            else { err(a[0] + ": -" + std::string(1, c) + ": option not supported"); return 2; }
        }
    if (functionsOnly) {
        if (i >= a.size())
            for (auto& f : sh.functions) out("declare -f " + f.first + "\n");
        int status = 0;
        for (; i < a.size(); ++i) {
            if (sh.functions.count(a[i])) out(a[i] + "\n");
            else status = 1;
        }
        return status;
    }
    if (i >= a.size() || print) {
        int status = 0;
        std::vector<std::string> names(a.begin() + i, a.end());
        if (names.empty())
            for (auto& v : sh.vars) names.push_back(v.first);
        std::sort(names.begin(), names.end());
        for (auto& name : names) {
            auto it = sh.vars.find(name);
            if (it == sh.vars.end()) { err(a[0] + ": " + name + ": not found"); status = 1; continue; }
            const Var& v = it->second;
            std::string flags = v.array ? (v.array->assoc ? "A" : "a") : "";
            if (v.readonly) flags += "r";
            if (v.exported) flags += "x";
            out("declare -" + (flags.empty() ? std::string("-") : flags) + " " + describeVar(name, v) + "\n");
        }
        return status;
    }
    int status = 0;
    for (; i < a.size(); ++i) {
        size_t eq = a[i].find('=');
        std::string name = a[i].substr(0, eq);
        if (!isName(name)) { err(a[0] + ": `" + a[i] + "': not a valid identifier"); status = 1; continue; }
        auto it = sh.vars.find(name);
        bool existed = it != sh.vars.end();
        if ((isLocal || sh.funcDepth) && !global && !sh.scopes.empty()) {
            auto& frame = sh.scopes.back();
            bool already = std::any_of(frame.begin(), frame.end(), [&](const auto& e) { return e.first == name; });
            if (!already) {
                if (existed && it->second.readonly) { err(a[0] + ": " + name + ": readonly variable"); status = 1; continue; }
                frame.push_back({name, {existed, existed ? it->second : Var{}}});
                sh.vars[name] = Var{"", existed && it->second.exported, false, false};
                unsetenv(name.c_str());
            }
        }
        if (indexed || assoc) sh.makeArray(name, assoc);
        if (eq != std::string::npos) sh.set(name, a[i].substr(eq + 1));
        if (exported) sh.exportVar(name);
        if (readonly) {
            auto v = sh.vars.find(name);
            if (v == sh.vars.end()) v = sh.vars.emplace(name, Var{"", false, false, false}).first;
            v->second.readonly = true;
        }
    }
    return status;
}

int bMapfile(Shell& sh, Args& a) {
    bool strip = false;
    size_t i = 1;
    if (i < a.size() && a[i] == "-t") { strip = true; ++i; }
    std::string name = i < a.size() ? a[i] : "MAPFILE";
    if (!isName(name)) { err(a[0] + ": " + name + ": not a valid identifier"); return 1; }
    auto found = std::make_shared<Array>();
    std::string line;
    char buf[4096];
    for (;;) {
        ssize_t n = read(0, buf, sizeof buf);
        if (n < 0 && errno == EINTR) { sh.checkInterrupt(); continue; }
        if (n <= 0) break;
        for (ssize_t k = 0; k < n; ++k) {
            line += buf[k];
            if (buf[k] != '\n') continue;
            if (strip) line.pop_back();
            found->list[found->list.size()] = line;
            line.clear();
        }
    }
    if (!line.empty()) found->list[found->list.size()] = line;
    sh.makeArray(name, false);
    sh.vars[name].array = found;
    return 0;
}

int bSet(Shell& sh, Args& a) {
    struct Flag { char c; const char* name; bool Options::*field; };
    static const Flag flags[] = {{'e', "errexit", &Options::errexit}, {'u', "nounset", &Options::nounset},
                                 {'x', "xtrace", &Options::xtrace}, {'f', "noglob", &Options::noglob},
                                 {'C', "noclobber", &Options::noclobber}, {'n', "noexec", &Options::noexec},
                                 {'a', "allexport", &Options::allexport}, {0, "pipefail", &Options::pipefail}};
    if (a.size() == 1) {
        std::vector<std::string> lines;
        for (auto& v : sh.vars)
            if (v.second.isSet) lines.push_back(describeVar(v.first, v.second));
        std::sort(lines.begin(), lines.end());
        for (auto& l : lines) out(l + "\n");
        return 0;
    }
    size_t i = 1;
    bool positional = false;
    for (; i < a.size() && a[i].size() > 1 && (a[i][0] == '-' || a[i][0] == '+'); ++i) {
        if (a[i] == "--") { ++i; positional = true; break; }
        bool on = a[i][0] == '-';
        for (size_t k = 1; k < a[i].size(); ++k) {
            if (a[i][k] == 'o') {
                if (i + 1 >= a.size()) {
                    for (auto& f : flags) out(std::string(f.name) + "\t" + (sh.opt.*f.field ? "on" : "off") + "\n");
                    break;
                }
                std::string name = a[++i];
                if (name == "errtrace" || name == "functrace" || name == "posix") break;
                auto f = std::find_if(std::begin(flags), std::end(flags), [&](const Flag& f) { return name == f.name; });
                if (f == std::end(flags)) { err("set: " + name + ": invalid option name"); return 2; }
                sh.opt.*f->field = on;
                break;
            }
            if (strchr("ETBhmbH", a[i][k])) continue;
            auto f = std::find_if(std::begin(flags), std::end(flags), [&](const Flag& f) { return f.c == a[i][k]; });
            if (f == std::end(flags)) { err("set: -" + std::string(1, a[i][k]) + ": invalid option"); return 2; }
            sh.opt.*f->field = on;
        }
    }
    if (positional || i < a.size()) sh.params.assign(a.begin() + i, a.end());
    return 0;
}

int bShift(Shell& sh, Args& a) {
    long long n = 1;
    if (a.size() > 1 && !number(a[1], n)) return usage("shift [n]");
    if (n < 0 || n > (long long)sh.params.size()) return 1;
    sh.params.erase(sh.params.begin(), sh.params.begin() + n);
    return 0;
}

int bReturn(Shell& sh, Args& a) {
    long long n = sh.lastStatus;
    if (a.size() > 1 && !number(a[1], n)) return usage("return [n]");
    if (!sh.funcDepth && !sh.sourceDepth) { err("return: can only return from a function or sourced script"); return 1; }
    throw ReturnEx{(int)(n & 255)};
}

int bBreak(Shell& sh, Args& a) {
    long long n = 1;
    if (a.size() > 1 && (!number(a[1], n) || n < 1)) return usage(a[0] + " [n]");
    if (!sh.loopDepth) { err(a[0] + ": only meaningful in a loop"); return 0; }
    n = std::min<long long>(n, sh.loopDepth);
    if (a[0] == "break") throw BreakEx{(int)n};
    throw ContinueEx{(int)n};
}

int bRead(Shell& sh, Args& a) {
    bool raw = false, silent = false;
    std::string prompt, array;
    long long limit = -1;
    char delim = '\n';
    long long timeout = -1;
    size_t i = 1;
    for (; i < a.size() && a[i].size() > 1 && a[i][0] == '-'; ++i) {
        if (a[i] == "-r") raw = true;
        else if (a[i] == "-s") silent = true;
        else if ((a[i] == "-a" || a[i] == "-ra") && i + 1 < a.size()) { raw = raw || a[i] == "-ra"; array = a[++i]; }
        else if (a[i] == "-p" && i + 1 < a.size()) prompt = a[++i];
        else if (a[i] == "-t" && i + 1 < a.size() && number(a[i + 1], timeout)) ++i;
        else if (a[i] == "-n" && i + 1 < a.size() && number(a[i + 1], limit)) ++i;
        else if (a[i] == "-d" && i + 1 < a.size()) { ++i; delim = a[i].empty() ? '\0' : a[i][0]; }
        else return usage("read [-rs] [-p prompt] [-n count] [-d delim] [name...]");
    }
    struct termios old {}, mode {};
    bool tty = isatty(0) && tcgetattr(0, &old) == 0;
    if (tty && !prompt.empty()) writeAll(2, prompt);
    if (tty && (silent || limit >= 0)) {
        mode = old;
        if (silent) mode.c_lflag &= ~ECHO;
        if (limit >= 0) { mode.c_lflag &= ~ICANON; mode.c_cc[VMIN] = 1; mode.c_cc[VTIME] = 0; }
        tcsetattr(0, TCSANOW, &mode);
    }
    struct Restore {
        bool on;
        struct termios& t;
        ~Restore() { if (on) tcsetattr(0, TCSANOW, &t); }
    } restore{tty, old};

    std::string line, quoted;
    bool escaped = false, eof = false;
    long long deadline = time(nullptr) + timeout;
    while (limit < 0 || (long long)line.size() < limit) {
        char c;
        if (timeout >= 0) {
            long long left = deadline - time(nullptr);
            pollfd ready{0, POLLIN, 0};
            if (poll(&ready, 1, left > 0 ? (int)std::min(left * 1000, 1000000000LL) : 0) == 0) return 142;
        }
        ssize_t n = read(0, &c, 1);
        if (n < 0 && errno == EINTR) { sh.checkInterrupt(); sh.runPendingTraps(); continue; }
        if (n <= 0) { eof = true; break; }
        if (escaped) {
            escaped = false;
            if (c != '\n') { line += c; quoted += '1'; }
        } else if (c == '\\' && !raw) escaped = true;
        else if (c == delim) break;
        else { line += c; quoted += '0'; }
    }
    if (!array.empty()) {
        std::string ifs = sh.get("IFS", " \t\n"), word;
        auto found = std::make_shared<Array>();
        bool has = false;
        auto push = [&] { found->list[found->list.size()] = word; word.clear(); has = false; };
        for (size_t k = 0; k < line.size(); ++k) {
            if (quoted[k] == '0' && ifs.find(line[k]) != std::string::npos) {
                if (has || !isspace((unsigned char)line[k])) push();
            } else { word += line[k]; has = true; }
        }
        if (has) push();
        sh.makeArray(array, false);
        sh.vars[array].array = found;
        return eof ? 1 : 0;
    }
    if (i >= a.size()) {
        sh.set("REPLY", line);
        return eof ? 1 : 0;
    }
    std::string ifs = sh.get("IFS", " \t\n");
    auto isSep = [&](size_t k) { return quoted[k] == '0' && ifs.find(line[k]) != std::string::npos; };
    auto isWhite = [&](size_t k) { return isSep(k) && isspace((unsigned char)line[k]); };
    size_t p = 0, end = line.size();
    while (p < end && isWhite(p)) ++p;
    while (end > p && isWhite(end - 1)) --end;
    for (; i < a.size(); ++i) {
        size_t start = p;
        if (i + 1 == a.size()) {
            sh.set(a[i], line.substr(start, end - start));
            break;
        }
        while (p < end && !isSep(p)) ++p;
        sh.set(a[i], line.substr(start, p - start));
        while (p < end && isWhite(p)) ++p;
        if (p < end && isSep(p)) ++p;
        while (p < end && isWhite(p)) ++p;
    }
    return eof ? 1 : 0;
}

int bShopt(Shell& sh, Args& a) {
    size_t i = 1;
    int mode = -1;
    bool quiet = false;
    for (; i < a.size() && a[i].size() > 1 && a[i][0] == '-'; ++i) {
        if (a[i] == "-s") mode = 1;
        else if (a[i] == "-u") mode = 0;
        else if (a[i] == "-q") quiet = true;
        else return usage("shopt [-squ] [nullglob|dotglob|expand_aliases]");
    }
    std::vector<std::string> names(a.begin() + i, a.end());
    if (names.empty()) names = {"dotglob", "expand_aliases", "nullglob"};
    int status = 0;
    for (auto& name : names) {
        bool* field = name == "nullglob" ? &sh.opt.nullglob : name == "dotglob" ? &sh.opt.dotglob : nullptr;
        if (!field && name != "expand_aliases") { err("shopt: " + name + ": option not supported"); status = 1; continue; }
        bool on = field ? *field : true;
        if (mode >= 0 && field) *field = mode;
        else if (mode < 0) {
            if (!quiet) out(name + "\t" + (on ? "on" : "off") + "\n");
            if (!on) status = 1;
        }
    }
    return status;
}

struct Test {
    const Args& a;
    size_t p, end;
    bool bad = false;

    static bool isBinary(const std::string& s) {
        for (const char* o : {"=", "==", "!=", "<", ">", "-eq", "-ne", "-lt", "-le", "-gt", "-ge", "-nt", "-ot", "-ef"})
            if (s == o) return true;
        return false;
    }
    long long integer(const std::string& s) {
        long long v = 0;
        if (!number(s, v)) { err("test: " + s + ": integer expression expected"); bad = true; }
        return v;
    }
    bool orExpr() {
        bool v = andExpr();
        while (p < end && a[p] == "-o") { ++p; bool r = andExpr(); v = v || r; }
        return v;
    }
    bool andExpr() {
        bool v = primary();
        while (p < end && a[p] == "-a") { ++p; bool r = primary(); v = v && r; }
        return v;
    }
    bool primary() {
        if (p >= end) { bad = true; err("test: argument expected"); return false; }
        if (p + 2 < end && isBinary(a[p + 1])) {
            const std::string &l = a[p], &op = a[p + 1], &r = a[p + 2];
            p += 3;
            if (op == "=" || op == "==") return l == r;
            if (op == "!=") return l != r;
            if (op == "<") return l < r;
            if (op == ">") return l > r;
            if (op == "-nt" || op == "-ot" || op == "-ef") {
                struct stat x, y;
                bool hx = stat(l.c_str(), &x) == 0, hy = stat(r.c_str(), &y) == 0;
                if (op == "-ef") return hx && hy && x.st_ino == y.st_ino && x.st_dev == y.st_dev;
                auto newer = [](const struct stat& m, const struct stat& n) {
                    return m.st_mtim.tv_sec != n.st_mtim.tv_sec ? m.st_mtim.tv_sec > n.st_mtim.tv_sec
                                                                : m.st_mtim.tv_nsec > n.st_mtim.tv_nsec;
                };
                return op == "-nt" ? hx && (!hy || newer(x, y)) : hy && (!hx || newer(y, x));
            }
            long long x = integer(l), y = integer(r);
            if (op == "-eq") return x == y;
            if (op == "-ne") return x != y;
            if (op == "-lt") return x < y;
            if (op == "-le") return x <= y;
            if (op == "-gt") return x > y;
            return x >= y;
        }
        if (a[p] == "!" && p + 1 < end) { ++p; return !primary(); }
        if (a[p] == "(" && p + 1 < end) {
            ++p;
            bool v = orExpr();
            if (p >= end || a[p] != ")") { bad = true; err("test: `)' expected"); }
            else ++p;
            return v;
        }
        if (a[p].size() == 2 && a[p][0] == '-' && strchr("znefdrwxsLhpSbcugktOGa", a[p][1]) && p + 1 < end) {
            std::string op = a[p], arg = a[p + 1];
            p += 2;
            if (op == "-z") return arg.empty();
            if (op == "-n") return !arg.empty();
            return fileTest(op, arg);
        }
        return !a[p++].empty();
    }
};

int bTest(Shell&, Args& a) {
    size_t end = a.size();
    if (a[0] == "[") {
        if (a.back() != "]") { err("[: missing `]'"); return 2; }
        --end;
    }
    if (end <= 1) return 1;
    Test t{a, 1, end};
    bool v = t.orExpr();
    if (!t.bad && t.p < end) { err("test: too many arguments"); return 2; }
    return t.bad ? 2 : !v;
}

int bEval(Shell& sh, Args& a) {
    std::string code;
    for (size_t i = 1; i < a.size(); ++i) code += (i > 1 ? " " : "") + a[i];
    return code.empty() ? 0 : sh.runString(code);
}

int bSource(Shell& sh, Args& a) {
    if (a.size() < 2) return usage(a[0] + " file [args...]");
    std::string path = a[1];
    if (path.find('/') == std::string::npos) {
        std::string dirs = sh.get("PATH") + ":.";
        size_t s = 0;
        while (s <= dirs.size()) {
            size_t e = std::min(dirs.find(':', s), dirs.size());
            std::string full = dirs.substr(s, e - s) + "/" + a[1];
            if (e > s && access(full.c_str(), R_OK) == 0) { path = full; break; }
            s = e + 1;
        }
    }
    auto old = sh.params;
    if (a.size() > 2) sh.params.assign(a.begin() + 2, a.end());
    int status = sh.runFile(path);
    if (a.size() > 2) sh.params = old;
    return status;
}

int bExec(Shell& sh, Args& a) {
    if (a.size() == 1) return 0;
    std::string path = sh.findInPath(a[1]);
    if (path.empty()) {
        err("exec: " + a[1] + ": not found");
        if (!sh.interactive) throw ExitEx{127};
        return 127;
    }
    std::vector<char*> args;
    for (size_t i = 1; i < a.size(); ++i) args.push_back(a[i].data());
    args.push_back(nullptr);
    if (sh.interactive) resetChildSignals();
    execv(path.c_str(), args.data());
    err("exec: " + a[1] + ": " + strerror(errno));
    if (sh.interactive) setupInteractiveSignals();
    return 126;
}

const char* keywords[] = {"if", "then", "else", "elif", "fi", "for", "while", "until", "do", "done", "case", "esac", "function", "{", "}", "!", "[[", "]]", "in", "time"};

int describe(Shell& sh, const std::string& name, bool brief, bool verbose) {
    auto alias = sh.aliases.find(name);
    if (alias != sh.aliases.end()) {
        out(brief ? "alias " + name + "=" + shellQuote(alias->second) + "\n" : name + " is aliased to `" + alias->second + "'\n");
        return 0;
    }
    for (const char* k : keywords)
        if (name == k) { out(brief ? name + "\n" : name + " is a shell keyword\n"); return 0; }
    if (sh.functions.count(name)) { out(brief ? name + "\n" : name + " is a function\n"); return 0; }
    if (builtins().count(name)) { out(brief ? name + "\n" : name + " is a shell builtin\n"); return 0; }
    std::string path = sh.findInPath(name);
    if (!path.empty()) { out(brief ? path + "\n" : name + " is " + path + "\n"); return 0; }
    if (verbose) err(name + ": not found");
    return 1;
}

int bType(Shell& sh, Args& a) {
    int status = 0;
    for (size_t i = 1; i < a.size(); ++i) status |= describe(sh, a[i], false, true);
    return status;
}

int bCommand(Shell& sh, Args& a) {
    size_t i = 1;
    char mode = 0;
    if (i < a.size() && (a[i] == "-v" || a[i] == "-V")) mode = a[i++][1];
    if (i >= a.size()) return 0;
    if (mode) {
        int status = 0;
        for (; i < a.size(); ++i) status |= describe(sh, a[i], mode == 'v', mode == 'V');
        return status;
    }
    Args rest(a.begin() + i, a.end());
    auto b = builtins().find(rest[0]);
    if (b != builtins().end()) return b->second(sh, rest);
    struct Hide {
        Shell& sh;
        std::string name;
        NodePtr body;
        ~Hide() { if (body) sh.functions[name] = body; }
    } hide{sh, rest[0], nullptr};
    auto fn = sh.functions.find(rest[0]);
    if (fn != sh.functions.end()) { hide.body = fn->second; sh.functions.erase(fn); }
    Node node(NodeType::Simple);
    for (auto& r : rest) node.words.push_back(shellQuote(r));
    return sh.runSimple(node, false);
}

int bBuiltin(Shell& sh, Args& a) {
    if (a.size() < 2) return 0;
    Args rest(a.begin() + 1, a.end());
    auto b = builtins().find(rest[0]);
    if (b == builtins().end()) { err("builtin: " + rest[0] + ": not a shell builtin"); return 1; }
    return b->second(sh, rest);
}

int bAlias(Shell& sh, Args& a) {
    auto show = [](const std::string& n, const std::string& v) { out("alias " + n + "=" + shellQuote(v) + "\n"); };
    if (a.size() == 1) {
        for (auto& kv : sh.aliases) show(kv.first, kv.second);
        return 0;
    }
    int status = 0;
    for (size_t i = 1; i < a.size(); ++i) {
        size_t eq = a[i].find('=', 1);
        if (eq != std::string::npos) sh.aliases[a[i].substr(0, eq)] = a[i].substr(eq + 1);
        else if (sh.aliases.count(a[i])) show(a[i], sh.aliases[a[i]]);
        else { err("alias: " + a[i] + ": not found"); status = 1; }
    }
    return status;
}

int bUnalias(Shell& sh, Args& a) {
    int status = 0;
    for (size_t i = 1; i < a.size(); ++i) {
        if (a[i] == "-a") sh.aliases.clear();
        else if (!sh.aliases.erase(a[i])) { err("unalias: " + a[i] + ": not found"); status = 1; }
    }
    return status;
}

int bJobs(Shell& sh, Args& a) {
    sh.reapJobs();
    bool pids = a.size() > 1 && a[1] == "-p", longer = a.size() > 1 && a[1] == "-l";
    for (size_t i = 0; i < sh.jobs.size();) {
        Job& j = sh.jobs[i];
        if (pids) out(std::to_string(j.pgid ? j.pgid : j.procs[0].pid) + "\n");
        else {
            std::string state = j.done() ? "Done   " : j.stopped() ? "Stopped" : "Running";
            out("[" + std::to_string(j.id) + "]  " + (longer ? std::to_string(j.procs[0].pid) + "  " : "") + state + "    " + j.text + "\n");
        }
        j.notified = true;
        if (j.done()) sh.jobs.erase(sh.jobs.begin() + i);
        else ++i;
    }
    return 0;
}

int bResume(Shell& sh, Args& a) {
    if (!sh.jobControl) { err(a[0] + ": no job control"); return 1; }
    sh.reapJobs();
    Job* j = sh.findJob(a.size() > 1 ? a[1] : "");
    if (!j || j->done()) { err(a[0] + ": no such job"); return 1; }
    return sh.continueJob(*j, a[0] == "fg");
}

int waitJob(Shell& sh, Job& job) {
    for (auto& p : job.procs) {
        while (!p.done) {
            int st;
            pid_t r = waitpid(p.pid, &st, 0);
            if (r < 0 && errno == EINTR) { sh.checkInterrupt(); sh.runPendingTraps(); continue; }
            p.done = true;
            p.status = r < 0 ? 127 : WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
        }
    }
    return job.status(sh.opt.pipefail);
}

int bWait(Shell& sh, Args& a) {
    sh.reapJobs();
    if (a.size() == 1) {
        for (size_t i = 0; i < sh.jobs.size();) {
            if (sh.jobs[i].stopped()) { ++i; continue; }
            waitJob(sh, sh.jobs[i]);
            sh.jobs.erase(sh.jobs.begin() + i);
        }
        return 0;
    }
    int status = 0;
    for (size_t i = 1; i < a.size(); ++i) {
        Job* j = sh.findJob(a[i]);
        if (!j) { status = 127; continue; }
        status = waitJob(sh, *j);
        sh.jobs.erase(sh.jobs.begin() + (j - sh.jobs.data()));
    }
    return status;
}

int bDisown(Shell& sh, Args& a) {
    Job* j = sh.findJob(a.size() > 1 ? a[1] : "");
    if (!j) { err("disown: no such job"); return 1; }
    sh.jobs.erase(sh.jobs.begin() + (j - sh.jobs.data()));
    return 0;
}

int bKill(Shell& sh, Args& a) {
    int sig = SIGTERM;
    size_t i = 1;
    if (i < a.size() && a[i] == "-l") {
        for (int s = 1; s < 32; ++s) out(std::to_string(s) + ") " + signalName(s) + "\n");
        return 0;
    }
    if (i + 1 < a.size() && a[i] == "-s") { sig = signalNumber(a[i + 1]); i += 2; }
    else if (i < a.size() && a[i] == "--") ++i;
    else if (i < a.size() && a[i].size() > 1 && a[i][0] == '-') sig = signalNumber(a[i++].substr(1));
    if (sig < 0) { err("kill: invalid signal"); return 1; }
    if (i < a.size() && a[i] == "--") ++i;
    if (i >= a.size()) return usage("kill [-s signal] pid|%job...");
    int status = 0;
    for (; i < a.size(); ++i) {
        long long pid;
        if (a[i][0] == '%') {
            Job* j = sh.findJob(a[i]);
            if (!j) { err("kill: " + a[i] + ": no such job"); status = 1; continue; }
            bool failed = false;
            if (sh.jobControl) failed = kill(-j->pgid, sig) != 0;
            else for (auto& p : j->procs) failed = kill(p.pid, sig) != 0 || failed;
            if (sig == SIGTERM || sig == SIGHUP) kill(sh.jobControl ? -j->pgid : j->pgid, SIGCONT);
            if (failed) status = 1;
        } else if (!number(a[i], pid)) {
            err("kill: " + a[i] + ": arguments must be process or job IDs");
            status = 1;
        } else if (kill(pid, sig) != 0) {
            err("kill: " + a[i] + ": " + strerror(errno));
            status = 1;
        }
    }
    return status;
}

int bTrap(Shell& sh, Args& a) {
    size_t i = 1;
    if (i < a.size() && a[i] == "--") ++i;
    if (i >= a.size() || a[i] == "-p") {
        for (auto& t : sh.traps) out("trap -- " + shellQuote(t.second) + " " + signalName(t.first) + "\n");
        return 0;
    }
    std::string action = a[i];
    bool reset = action == "-" || (action.find_first_not_of("0123456789") == std::string::npos && !action.empty()) || i + 1 == a.size();
    if (action == "-" || !reset) ++i;
    int status = 0;
    for (; i < a.size(); ++i) {
        int sig = signalNumber(a[i]);
        if (sig < 0 || sig == SIGKILL || sig == SIGSTOP) { err("trap: " + a[i] + ": invalid signal"); status = 1; continue; }
        if (reset) sh.traps.erase(sig);
        else sh.traps[sig] = action;
        trapSignal(sig, !reset, !reset && action.empty(), sh.interactive);
    }
    return status;
}

int bHistory(Shell& sh, Args& a) {
    if (a.size() > 1 && a[1] == "-c") { sh.history.clear(); return 0; }
    long long n = sh.history.size();
    if (a.size() > 1 && !number(a[1], n)) return usage("history [-c] [n]");
    size_t from = sh.history.size() - std::min<size_t>(sh.history.size(), std::max(0LL, n));
    for (size_t i = from; i < sh.history.size(); ++i) {
        std::string num = std::to_string(i + 1);
        out(std::string(num.size() < 5 ? 5 - num.size() : 0, ' ') + num + "  " + sh.history[i] + "\n");
    }
    return 0;
}

int bUmask(Shell&, Args& a) {
    if (a.size() < 2) {
        mode_t m = umask(0);
        umask(m);
        char buf[8];
        snprintf(buf, sizeof buf, "%04o\n", (unsigned)m);
        out(buf);
        return 0;
    }
    char* end;
    long m = strtol(a[1].c_str(), &end, 8);
    if (a[1].empty() || *end || m < 0 || m > 0777) { err("umask: " + a[1] + ": invalid mode"); return 1; }
    umask(m);
    return 0;
}

int bUlimit(Shell&, Args& a) {
    struct Limit { char opt; int res; rlim_t unit; const char* name; };
    static const Limit limits[] = {{'c', RLIMIT_CORE, 512, "core file size"}, {'d', RLIMIT_DATA, 1024, "data seg size"},
                                   {'f', RLIMIT_FSIZE, 512, "file size"}, {'n', RLIMIT_NOFILE, 1, "open files"},
                                   {'s', RLIMIT_STACK, 1024, "stack size"}, {'t', RLIMIT_CPU, 1, "cpu time"},
                                   {'u', RLIMIT_NPROC, 1, "user processes"}, {'v', RLIMIT_AS, 1024, "virtual memory"}};
    bool hard = false, soft = false, all = false;
    char which = 'f';
    size_t i = 1;
    for (; i < a.size() && a[i].size() > 1 && a[i][0] == '-'; ++i)
        for (char c : a[i].substr(1)) {
            if (c == 'H') hard = true;
            else if (c == 'S') soft = true;
            else if (c == 'a') all = true;
            else which = c;
        }
    auto show = [&](const Limit& l, bool label) {
        rlimit r;
        getrlimit(l.res, &r);
        rlim_t v = hard ? r.rlim_max : r.rlim_cur;
        std::string name = label ? std::string(l.name) + " (-" + l.opt + ")\t" : "";
        out(name + (v == RLIM_INFINITY ? "unlimited" : std::to_string(v / l.unit)) + "\n");
    };
    if (all) { for (auto& l : limits) show(l, true); return 0; }
    for (auto& l : limits) {
        if (l.opt != which) continue;
        if (i >= a.size()) { show(l, false); return 0; }
        rlimit r;
        getrlimit(l.res, &r);
        long long n = 0;
        if (a[i] != "unlimited" && !number(a[i], n)) { err("ulimit: invalid number"); return 1; }
        rlim_t v = a[i] == "unlimited" ? RLIM_INFINITY : (rlim_t)n * l.unit;
        if (soft || !hard) r.rlim_cur = v;
        if (hard || !soft) r.rlim_max = v;
        if (setrlimit(l.res, &r) != 0) { err(std::string("ulimit: ") + strerror(errno)); return 1; }
        return 0;
    }
    err("ulimit: invalid option");
    return 2;
}

int bGetopts(Shell& sh, Args& a) {
    if (a.size() < 3) return usage("getopts optstring name [args...]");
    std::string spec = a[1], name = a[2];
    Args list = a.size() > 3 ? Args(a.begin() + 3, a.end()) : sh.params;
    bool quiet = !spec.empty() && spec[0] == ':';
    static size_t offset = 1;
    static long long lastInd = 1;
    long long ind = 1;
    number(sh.get("OPTIND", "1"), ind);
    if (ind < 1) ind = 1;
    if (ind != lastInd) offset = 1;
    auto finish = [&](const std::string& value) {
        sh.set(name, value);
        sh.set("OPTIND", std::to_string(ind));
        lastInd = ind;
    };
    if (ind > (long long)list.size() || offset >= list[ind - 1].size() || list[ind - 1][0] != '-' || list[ind - 1] == "--") {
        if (ind <= (long long)list.size() && list[ind - 1] == "--") ++ind;
        offset = 1;
        finish("?");
        return 1;
    }
    const std::string word = list[ind - 1];
    char c = word[offset++];
    size_t at = c == ':' ? std::string::npos : spec.find(c);
    bool takesArg = at != std::string::npos && at + 1 < spec.size() && spec[at + 1] == ':';
    std::string result(1, c);
    sh.unset("OPTARG");
    if (at == std::string::npos) {
        result = "?";
        if (quiet) sh.set("OPTARG", std::string(1, c));
        else err(std::string("illegal option -- ") + c);
    } else if (takesArg) {
        if (offset < word.size()) sh.set("OPTARG", word.substr(offset));
        else if (ind < (long long)list.size()) sh.set("OPTARG", list[ind++]);
        else {
            result = quiet ? ":" : "?";
            if (quiet) sh.set("OPTARG", std::string(1, c));
            else err(std::string("option requires an argument -- ") + c);
        }
        offset = word.size();
    }
    if (offset >= word.size()) { ++ind; offset = 1; }
    finish(result);
    return 0;
}

int bLet(Shell& sh, Args& a) {
    long long v = 0;
    for (size_t i = 1; i < a.size(); ++i) v = sh.arith(a[i]);
    return v ? 0 : 1;
}

int bHelp(Shell&, Args&) {
    std::string text = std::string("sush ") + VERSION + "\n\nBuiltins:\n ";
    size_t col = 1;
    for (auto& b : builtins()) {
        if (col + b.first.size() > 72) { text += "\n "; col = 1; }
        text += " " + b.first;
        col += b.first.size() + 1;
    }
    text += "\n\nKeys:\n"
            "  Tab            complete commands, files and $variables\n"
            "  Right / End    accept the grey suggestion\n"
            "  Up / Down      history (filtered by what you typed)\n"
            "  Ctrl-R         search history\n"
            "  Ctrl-A/E       start / end of line\n"
            "  Ctrl-U/K/W     cut to start / to end / previous word\n"
            "  Ctrl-Y         paste the cut text\n"
            "  Ctrl-L         clear screen\n"
            "  Ctrl-C/Z/D     cancel / suspend job / exit\n";
    out(text);
    return 0;
}

}

bool fileTest(const std::string& op, const std::string& arg) {
    struct stat st;
    if (op == "-t") return isatty(atoi(arg.c_str()));
    if (op == "-L" || op == "-h") return lstat(arg.c_str(), &st) == 0 && S_ISLNK(st.st_mode);
    if (op == "-r") return access(arg.c_str(), R_OK) == 0;
    if (op == "-w") return access(arg.c_str(), W_OK) == 0;
    if (op == "-x") return access(arg.c_str(), X_OK) == 0;
    if (stat(arg.c_str(), &st) != 0) return false;
    switch (op[1]) {
    case 'e': case 'a': return true;
    case 'f': return S_ISREG(st.st_mode);
    case 'd': return S_ISDIR(st.st_mode);
    case 's': return st.st_size > 0;
    case 'p': return S_ISFIFO(st.st_mode);
    case 'S': return S_ISSOCK(st.st_mode);
    case 'b': return S_ISBLK(st.st_mode);
    case 'c': return S_ISCHR(st.st_mode);
    case 'u': return st.st_mode & S_ISUID;
    case 'g': return st.st_mode & S_ISGID;
    case 'k': return st.st_mode & S_ISVTX;
    case 'O': return st.st_uid == geteuid();
    case 'G': return st.st_gid == getegid();
    default: return false;
    }
}

const std::map<std::string, Builtin>& builtins() {
    static const std::map<std::string, Builtin> table = {
        {":", bTrue}, {"true", bTrue}, {"false", bFalse}, {"echo", bEcho}, {"printf", bPrintf},
        {"cd", bCd}, {"pwd", bPwd}, {"dirs", bDirs}, {"pushd", bPushd}, {"popd", bPopd},
        {"exit", bExit}, {"export", bExport}, {"readonly", bReadonly}, {"unset", bUnset}, {"local", bDeclare},
        {"set", bSet}, {"shopt", bShopt}, {"declare", bDeclare}, {"typeset", bDeclare}, {"mapfile", bMapfile}, {"readarray", bMapfile}, {"shift", bShift}, {"return", bReturn}, {"break", bBreak}, {"continue", bBreak},
        {"read", bRead}, {"test", bTest}, {"[", bTest}, {"eval", bEval}, {".", bSource}, {"source", bSource},
        {"exec", bExec}, {"type", bType}, {"command", bCommand}, {"builtin", bBuiltin},
        {"alias", bAlias}, {"unalias", bUnalias}, {"jobs", bJobs}, {"fg", bResume}, {"bg", bResume},
        {"wait", bWait}, {"disown", bDisown}, {"kill", bKill}, {"trap", bTrap}, {"history", bHistory},
        {"umask", bUmask}, {"ulimit", bUlimit}, {"getopts", bGetopts}, {"let", bLet}, {"help", bHelp}};
    return table;
}

}
