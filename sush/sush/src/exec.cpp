#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <sstream>
#include "parser.hpp"
#include "shell.hpp"

extern char** environ;

namespace sush {
namespace {
struct Bump {
    int& v;
    explicit Bump(int& v) : v(v) { ++v; }
    ~Bump() { --v; }
};
struct ProcSubGuard {
    Shell& sh;
    size_t mark;
    ~ProcSubGuard() {
        while (sh.procSubFds.size() > mark) { close(sh.procSubFds.back()); sh.procSubFds.pop_back(); }
    }
};
}

void writeAll(int fd, const std::string& s) {
    size_t done = 0;
    while (done < s.size()) {
        ssize_t n = write(fd, s.data() + done, s.size() - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return;
        }
        done += n;
    }
}

bool isName(const std::string& s) {
    if (s.empty() || !(isalpha((unsigned char)s[0]) || s[0] == '_')) return false;
    for (char c : s)
        if (!(isalnum((unsigned char)c) || c == '_')) return false;
    return true;
}

bool isAssignment(const std::string& s) { return assignmentEquals(s) != std::string::npos; }

std::string shellQuote(const std::string& s) {
    if (!s.empty() && s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-./=:,@%+") == std::string::npos)
        return s;
    std::string r = "'";
    for (char c : s) r += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return r + "'";
}

void Shell::init() {
    for (char** e = environ; *e; ++e) {
        std::string entry = *e;
        size_t eq = entry.find('=');
        if (eq != std::string::npos && isName(entry.substr(0, eq))) vars[entry.substr(0, eq)] = {entry.substr(eq + 1), true};
    }
    rootPid = getpid();
    startTime = time(nullptr);
    srand(rootPid ^ startTime);
    set("IFS", " \t\n");
    set("PPID", std::to_string(getppid()));
    set("OPTIND", "1");
    set("UID", std::to_string(getuid()));
    set("EUID", std::to_string(geteuid()));
    char host[256] = "";
    gethostname(host, sizeof host - 1);
    set("HOSTNAME", host);
    set("OSTYPE", "linux-gnu");
    set("SHLVL", std::to_string(atoi(get("SHLVL", "0").c_str()) + 1));
    exportVar("SHLVL");
    char buf[4096];
    struct stat a, b;
    std::string pwd = get("PWD");
    if (getcwd(buf, sizeof buf) && (pwd.empty() || stat(pwd.c_str(), &a) != 0 || stat(".", &b) != 0 ||
                                    a.st_ino != b.st_ino || a.st_dev != b.st_dev)) {
        set("PWD", buf);
        exportVar("PWD");
    }
    if (get("PATH").empty()) set("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin");
}

bool Shell::lookup(const std::string& name, std::string& value) {
    auto it = vars.find(name);
    if (it != vars.end() && it->second.isSet) {
        if (!it->second.array) value = it->second.value;
        else if (it->second.array->assoc) {
            auto e = it->second.array->dict.find("0");
            if (e == it->second.array->dict.end()) return false;
            value = e->second;
        } else {
            auto e = it->second.array->list.find(0);
            if (e == it->second.array->list.end()) return false;
            value = e->second;
        }
        return true;
    }
    if (name == "LINENO") value = std::to_string(line);
    else if (name == "RANDOM") value = std::to_string(rand() % 32768);
    else if (name == "SECONDS") value = std::to_string(time(nullptr) - startTime);
    else return false;
    return true;
}

std::string Shell::get(const std::string& name, const std::string& def) {
    std::string v;
    return lookup(name, v) ? v : def;
}

void Shell::set(const std::string& name, const std::string& value) {
    Var& v = vars[name];
    if (v.readonly) throw ShellError{name + ": readonly variable"};
    v.isSet = true;
    if (v.array) {
        if (v.array->assoc) v.array->dict["0"] = value;
        else v.array->list[0] = value;
        return;
    }
    v.value = value;
    if (opt.allexport) v.exported = true;
    if (v.exported) setenv(name.c_str(), value.c_str(), 1);
}

void Shell::exportVar(const std::string& name) {
    auto it = vars.find(name);
    if (it == vars.end()) it = vars.emplace(name, Var{"", false, false, false}).first;
    it->second.exported = true;
    if (it->second.isSet) setenv(name.c_str(), it->second.value.c_str(), 1);
}

void Shell::unset(const std::string& name) {
    auto it = vars.find(name);
    if (it == vars.end()) return;
    if (it->second.readonly) throw ShellError{name + ": readonly variable"};
    vars.erase(it);
    unsetenv(name.c_str());
}

std::string Shell::findInPath(const std::string& name) {
    auto executable = [](const std::string& p) {
        struct stat st;
        return stat(p.c_str(), &st) == 0 && !S_ISDIR(st.st_mode) && access(p.c_str(), X_OK) == 0;
    };
    if (name.find('/') != std::string::npos) return executable(name) ? name : "";
    std::stringstream path(get("PATH"));
    std::string dir;
    while (std::getline(path, dir, ':')) {
        std::string full = (dir.empty() ? "." : dir) + "/" + name;
        if (executable(full)) return full;
    }
    return "";
}

void SavedFds::save(int fd) { fds.push_back({fd, fcntl(fd, F_DUPFD_CLOEXEC, 10)}); }

void SavedFds::restore() {
    for (auto it = fds.rbegin(); it != fds.rend(); ++it) {
        if (it->second >= 0) {
            dup2(it->second, it->first);
            close(it->second);
        } else close(it->first);
    }
    fds.clear();
}

void SavedFds::discard() {
    for (auto& f : fds)
        if (f.second >= 0) close(f.second);
    fds.clear();
}

static int tempWith(const std::string& data) {
    char path[] = "/tmp/sush-heredoc-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) return -1;
    unlink(path);
    writeAll(fd, data);
    lseek(fd, 0, SEEK_SET);
    return fd;
}

bool Shell::applyRedirects(const std::vector<Redirect>& reds, SavedFds* saved) {
    for (auto& r : reds) {
        std::string target;
        if (r.type == Redir::HereDoc) target = r.doc->quoted ? r.doc->body : expandHeredoc(r.doc->body);
        else if (r.type == Redir::HereStr) target = expandString(r.target) + "\n";
        else {
            std::vector<std::string> words = expandWords({r.target});
            if (words.size() != 1) { err(r.target + ": ambiguous redirect"); return false; }
            target = words[0];
        }
        bool both = r.type == Redir::OutErr || r.type == Redir::AppendErr;
        if (saved) {
            saved->save(both ? 1 : r.fd);
            if (both) saved->save(2);
        }
        int fd = -1;
        if (r.type == Redir::DupIn || r.type == Redir::DupOut) {
            if (target == "-") { close(r.fd); continue; }
            if (target.find_first_not_of("0123456789") == std::string::npos && !target.empty()) {
                if (dup2(atoi(target.c_str()), r.fd) < 0) { err(target + ": bad file descriptor"); return false; }
                continue;
            }
            if (r.type == Redir::DupIn || r.fd != 1) { err(target + ": ambiguous redirect"); return false; }
            both = true;
            if (saved) saved->save(2);
        }
        int append = r.type == Redir::Append || r.type == Redir::AppendErr ? O_APPEND : O_TRUNC;
        if (r.type == Redir::HereDoc || r.type == Redir::HereStr) fd = tempWith(target);
        else if (r.type == Redir::In) fd = open(target.c_str(), O_RDONLY);
        else if (r.type == Redir::ReadWrite) fd = open(target.c_str(), O_RDWR | O_CREAT, 0666);
        else {
            struct stat st;
            if (opt.noclobber && r.type == Redir::Out && stat(target.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
                err(target + ": cannot overwrite existing file");
                return false;
            }
            fd = open(target.c_str(), O_WRONLY | O_CREAT | append, 0666);
        }
        if (fd < 0) { err(target + ": " + strerror(errno)); return false; }
        int dest = both ? 1 : r.fd;
        if (fd != dest) {
            if (dup2(fd, dest) < 0) { err(std::to_string(dest) + ": " + strerror(errno)); close(fd); return false; }
            close(fd);
        }
        if (both) dup2(1, 2);
    }
    return true;
}

void Shell::checkInterrupt() {
    if (gInterrupted) throw InterruptEx{};
}

void Shell::runPendingTraps() {
    for (int sig = 1; sig < NSIG; ++sig) {
        if (!gPending[sig]) continue;
        gPending[sig] = 0;
        auto it = traps.find(sig);
        if (it == traps.end() || it->second.empty()) continue;
        int saved = lastStatus;
        runString(std::string(it->second));
        lastStatus = saved;
    }
}

int Shell::runExitTrap(int status) {
    auto it = traps.find(0);
    if (it == traps.end()) return status;
    std::string code = it->second;
    traps.erase(it);
    lastStatus = status;
    gInterrupted = 0;
    try { runString(code); }
    catch (ExitEx& e) { return e.status; }
    catch (...) {}
    return status;
}

int Shell::runString(const std::string& code) {
    Parser parser(code, &aliases);
    int status = 0;
    try {
        while (NodePtr node = parser.parseNext()) {
            if (opt.noexec) continue;
            status = run(node);
            runPendingTraps();
        }
    } catch (ParseError& e) {
        err(e.msg);
        return lastStatus = 2;
    }
    return status;
}

int Shell::runFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        err(path + ": " + strerror(errno));
        return lastStatus = 1;
    }
    std::stringstream data;
    data << in.rdbuf();
    Bump guard(sourceDepth);
    if (sourceDepth > 200) throw ShellError{path + ": source nesting too deep"};
    try { return runString(data.str()); }
    catch (ReturnEx& r) { return lastStatus = r.status; }
}

void Shell::childMain(const NodePtr& node) {
    int status = 1;
    try { status = run(node, true); }
    catch (ExitEx& e) { status = e.status; }
    catch (ReturnEx& e) { status = e.status; }
    catch (BreakEx&) { status = 0; }
    catch (ContinueEx&) { status = 0; }
    catch (InterruptEx&) { status = 130; }
    catch (ShellError& e) { err(e.msg); }
    catch (ParseError& e) { err(e.msg); status = 2; }
    _exit(runExitTrap(status));
}

int Shell::launch(const std::vector<NodePtr>& commands, bool background, const std::string& text) {
    Job job;
    job.text = text;
    bool control = jobControl;
    int in = -1;
    for (size_t i = 0; i < commands.size(); ++i) {
        int fd[2] = {-1, -1};
        if (i + 1 < commands.size() && pipe(fd) < 0) throw ShellError{std::string("pipe: ") + strerror(errno)};
        pid_t pid = spawn(job.pgid, !background);
        if (pid == 0) {
            if (background && !control) {
                signal(SIGINT, SIG_IGN);
                signal(SIGQUIT, SIG_IGN);
                int null = open("/dev/null", O_RDONLY);
                if (null > 0) { dup2(null, 0); close(null); }
            }
            if (in >= 0) { dup2(in, 0); close(in); }
            if (fd[1] >= 0) {
                close(fd[0]);
                if (fd[1] != 1) { dup2(fd[1], 1); close(fd[1]); }
            }
            childMain(commands[i]);
        }
        if (!job.pgid) job.pgid = pid;
        job.procs.push_back({pid});
        if (in >= 0) close(in);
        if (fd[1] >= 0) close(fd[1]);
        in = fd[0];
    }
    if (!background) return waitForeground(job);
    lastBg = job.procs.back().pid;
    if (!interactive) reapJobs();
    addJob(job);
    if (interactive) writeAll(2, "[" + std::to_string(jobs.back().id) + "] " + std::to_string(lastBg) + "\n");
    return 0;
}

int Shell::run(const NodePtr& node, bool inChild) {
    checkInterrupt();
    const Node& n = *node;
    int status = 0;
    switch (n.type) {
    case NodeType::List:
        for (size_t i = 0; i < n.children.size(); ++i) {
            const NodePtr& item = n.children[i];
            if (n.background[i]) {
                bool pipe = item->type == NodeType::Pipeline && !item->negate;
                status = launch(pipe ? item->children : std::vector<NodePtr>{item}, true, item->text);
            } else status = run(item);
            lastStatus = status;
            runPendingTraps();
        }
        return status;
    case NodeType::AndOr: {
        { Bump guard(noErrexit); status = run(n.children[0]); }
        if ((status == 0) != n.isOr) status = run(n.children[1]);
        return lastStatus = status;
    }
    case NodeType::Pipeline:
        if (n.timed) {
            auto seconds = [](const timeval& t) { return t.tv_sec + t.tv_usec / 1e6; };
            rusage before{}, after{};
            timespec start{}, end{};
            getrusage(RUSAGE_CHILDREN, &before);
            clock_gettime(CLOCK_MONOTONIC, &start);
            status = run(n.children[0]);
            clock_gettime(CLOCK_MONOTONIC, &end);
            getrusage(RUSAGE_CHILDREN, &after);
            char line[128];
            snprintf(line, sizeof line, "\nreal %.3fs\nuser %.3fs\nsys  %.3fs\n",
                     end.tv_sec - start.tv_sec + (end.tv_nsec - start.tv_nsec) / 1e9,
                     seconds(after.ru_utime) - seconds(before.ru_utime), seconds(after.ru_stime) - seconds(before.ru_stime));
            writeAll(2, line);
            return lastStatus = status;
        }
        if (n.negate) {
            Bump guard(noErrexit);
            status = n.children.size() == 1 ? run(n.children[0]) : launch(n.children, false, n.text);
            return lastStatus = !status;
        }
        status = launch(n.children, false, n.text);
        break;
    case NodeType::Simple:
        if (n.line && !inErrTrap) line = n.line;
        status = runSimple(n, inChild);
        break;
    default:
        status = runCompound(n);
        if (n.type != NodeType::Subshell && n.type != NodeType::Cond && n.type != NodeType::ArithCmd)
            return lastStatus = status;
    }
    lastStatus = status;
    if (status != 0 && noErrexit == 0) failed(status);
    return status;
}

void Shell::failed(int status) {
    auto trap = traps.find(NSIG);
    if (trap != traps.end() && !inErrTrap) {
        std::string code = trap->second;
        inErrTrap = true;
        runString(code);
        inErrTrap = false;
        lastStatus = status;
    }
    if (opt.errexit) throw ExitEx{status};
}

int Shell::runCompound(const Node& n) {
    if (n.type == NodeType::FuncDef) {
        functions[n.name] = n.children[0];
        return 0;
    }
    ProcSubGuard subs{*this, procSubFds.size()};
    SavedFds saved;
    if (!applyRedirects(n.redirects, &saved)) return 1;
    int status = 0;
    auto body = [&](const NodePtr& b) {
        try {
            status = run(b);
        } catch (BreakEx& e) {
            if (e.n > 1 && loopDepth > 1) { --e.n; throw; }
            status = 0;
            return false;
        } catch (ContinueEx& e) {
            if (e.n > 1 && loopDepth > 1) { --e.n; throw; }
            status = 0;
        }
        return true;
    };
    switch (n.type) {
    case NodeType::Subshell:
        return launch({n.children[0]}, false, n.text.empty() ? "( subshell )" : n.text);
    case NodeType::Group:
        return run(n.children[0]);
    case NodeType::If: {
        size_t i = 0;
        for (; i + 1 < n.children.size(); i += 2) {
            int c;
            { Bump guard(noErrexit); c = run(n.children[i]); }
            if (c == 0) return run(n.children[i + 1]);
        }
        return i < n.children.size() ? run(n.children[i]) : 0;
    }
    case NodeType::While: {
        Bump loop(loopDepth);
        int result = 0;
        for (;;) {
            checkInterrupt();
            runPendingTraps();
            int c;
            { Bump guard(noErrexit); c = run(n.children[0]); }
            if ((c == 0) == n.until) break;
            bool more = body(n.children[1]);
            result = status;
            if (!more) break;
        }
        return result;
    }
    case NodeType::For: {
        std::vector<std::string> items = n.hasIn ? expandWords(n.words) : params;
        Bump loop(loopDepth);
        for (auto& item : items) {
            checkInterrupt();
            set(n.name, item);
            if (!body(n.children[0])) break;
        }
        return status;
    }
    case NodeType::ArithFor: {
        arith(expandString("\"" + n.words[0] + "\""));
        Bump loop(loopDepth);
        std::string cond = expandString("'" + n.words[1] + "'");
        for (;;) {
            checkInterrupt();
            if (cond.find_first_not_of(" \t\n") != std::string::npos && !arith(expandString("\"" + n.words[1] + "\""))) break;
            if (!body(n.children[0])) break;
            arith(expandString("\"" + n.words[2] + "\""));
        }
        return status;
    }
    case NodeType::Case: {
        std::string word = expandString(n.name);
        bool fall = false;
        for (auto& item : n.cases) {
            bool hit = fall;
            for (size_t i = 0; !hit && i < item.patterns.size(); ++i)
                hit = globMatch(expandPattern(item.patterns[i]), word);
            if (!hit) continue;
            if (item.body) status = run(item.body);
            if (!item.fallThrough && !item.testNext) break;
            fall = item.fallThrough;
        }
        return status;
    }
    case NodeType::ArithCmd:
        return arith(expandString("\"" + n.name + "\"")) != 0 ? 0 : 1;
    case NodeType::Cond:
        return evalCond(n.words) ? 0 : 1;
    default:
        return status;
    }
}

[[noreturn]] static void execExternal(const std::string& path, std::vector<std::string>& argv) {
    std::vector<char*> args;
    for (auto& a : argv) args.push_back(a.data());
    args.push_back(nullptr);
    execv(path.c_str(), args.data());
    if (errno == ENOEXEC) {
        std::string self = "sush", script = path;
        std::vector<char*> mine = {self.data(), script.data()};
        mine.insert(mine.end(), args.begin() + 1, args.end());
        execv("/proc/self/exe", mine.data());
    }
    int e = errno;
    err(argv[0] + ": " + strerror(e));
    _exit(e == ENOENT ? 127 : 126);
}

void Shell::popScope() {
    for (auto it = scopes.back().rbegin(); it != scopes.back().rend(); ++it) {
        const std::string& name = it->first;
        unsetenv(name.c_str());
        if (it->second.first) {
            vars[name] = it->second.second;
            if (vars[name].exported && vars[name].isSet) setenv(name.c_str(), vars[name].value.c_str(), 1);
        } else vars.erase(name);
    }
    scopes.pop_back();
}

int Shell::callFunction(const NodePtr& body, const std::vector<std::string>& argv) {
    if (funcDepth >= 1000) throw ShellError{argv[0] + ": maximum function nesting level exceeded"};
    struct Frame {
        Shell& sh;
        std::vector<std::string> old;
        Frame(Shell& s, const std::vector<std::string>& a) : sh(s), old(s.params) {
            sh.params.assign(a.begin() + 1, a.end());
            sh.scopes.emplace_back();
            ++sh.funcDepth;
        }
        ~Frame() {
            sh.popScope();
            sh.params = old;
            --sh.funcDepth;
        }
    } frame(*this, argv);
    try { return run(body); }
    catch (ReturnEx& r) { return r.status; }
}

int Shell::runSimple(const Node& n, bool inChild) {
    substRan = false;
    ProcSubGuard subs{*this, procSubFds.size()};
    std::vector<std::string> argv, arrays;
    bool declaring = !n.words.empty() && (n.words[0] == "export" || n.words[0] == "local" || n.words[0] == "readonly" ||
                                          n.words[0] == "declare" || n.words[0] == "typeset");
    if (declaring) {
        for (auto& w : n.words) {
            size_t eq = assignmentEquals(w);
            if (eq == std::string::npos) {
                for (auto& part : expandWords({w})) argv.push_back(part);
            } else if (w.compare(eq + 1, 1, "(") == 0) {
                arrays.push_back(w);
                argv.push_back(w.substr(0, w[eq - 1] == '+' ? eq - 1 : eq));
            } else argv.push_back(w.substr(0, eq + 1) + expandAssign(w.substr(eq + 1)));
        }
    } else argv = expandWords(n.words);
    if (!argv.empty()) vars["_"].value = argv.back();

    if (argv.empty()) {
        SavedFds saved;
        if (!applyRedirects(n.redirects, &saved)) return 1;
        for (auto& a : n.assigns) assign(a);
        return substRan ? substStatus : 0;
    }

    std::vector<std::pair<std::string, std::string>> assigns;
    for (auto& a : n.assigns) {
        size_t eq = assignmentEquals(a);
        bool append = a[eq - 1] == '+';
        std::string name = a.substr(0, append ? eq - 1 : eq), value = expandAssign(a.substr(eq + 1));
        assigns.push_back({name, append ? get(name) + value : value});
    }
    if (opt.xtrace) {
        std::string line = "+";
        for (auto& a : argv) line += " " + shellQuote(a);
        writeAll(2, line + "\n");
    }

    auto fn = functions.find(argv[0]);
    auto builtin = builtins().find(argv[0]);
    if (fn != functions.end() || builtin != builtins().end()) {
        SavedFds saved;
        if (!applyRedirects(n.redirects, &saved)) return 1;
        if (argv.size() == 1 && argv[0] == "exec") saved.discard();
        struct Temp {
            Shell& sh;
            bool active;
            ~Temp() { if (active) sh.popScope(); }
        } temp{*this, !assigns.empty()};
        if (temp.active) {
            scopes.emplace_back();
            for (auto& kv : assigns) {
                auto it = vars.find(kv.first);
                scopes.back().push_back({kv.first, {it != vars.end(), it != vars.end() ? it->second : Var{}}});
                set(kv.first, kv.second);
                exportVar(kv.first);
            }
        }
        if (fn != functions.end()) {
            NodePtr body = fn->second;
            return callFunction(body, argv);
        }
        int status = builtin->second(*this, argv);
        for (auto& a : arrays) {
            std::string name = a.substr(0, assignmentEquals(a));
            if (name.back() == '+') name.pop_back();
            bool readonly = vars[name].readonly || argv[0] == "readonly";
            vars[name].readonly = false;
            assign(a);
            vars[name].readonly = readonly;
        }
        return status;
    }

    std::string path = findInPath(argv[0]);
    auto exec = [&] {
        if (!applyRedirects(n.redirects, nullptr)) _exit(1);
        for (auto& kv : assigns) setenv(kv.first.c_str(), kv.second.c_str(), 1);
        if (path.empty()) {
            struct stat st;
            if (argv[0].find('/') == std::string::npos) { err(argv[0] + ": command not found"); _exit(127); }
            if (stat(argv[0].c_str(), &st) != 0) { err(argv[0] + ": " + strerror(errno)); _exit(127); }
            err(argv[0] + ": " + (S_ISDIR(st.st_mode) ? "is a directory" : "permission denied"));
            _exit(126);
        }
        execExternal(path, argv);
    };
    if (inChild && traps.find(0) == traps.end()) exec();
    Job job;
    for (auto& a : argv) job.text += (job.text.empty() ? "" : " ") + a;
    pid_t pid = spawn(0, true);
    if (pid == 0) exec();
    job.pgid = pid;
    job.procs.push_back({pid});
    return waitForeground(job);
}

}
