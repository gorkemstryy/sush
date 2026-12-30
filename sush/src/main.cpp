#include <fcntl.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <clocale>
#include <cstring>
#include "editor.hpp"
#include "parser.hpp"

using namespace sush;

namespace {

bool incomplete(Shell& sh, const std::string& code) {
    try {
        Parser parser(code, &sh.aliases);
        while (parser.parseNext()) {}
    } catch (ParseError& e) {
        return e.incomplete;
    }
    return false;
}

bool readLine(std::string& line) {
    line.clear();
    char c;
    for (;;) {
        ssize_t n = read(0, &c, 1);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return !line.empty();
        if (c == '\n') return true;
        line += c;
    }
}

bool expandBang(Shell& sh, std::string& line) {
    if (sh.history.empty()) return false;
    const std::string& last = sh.history.back();
    std::string r;
    bool single = false, changed = false;
    for (size_t i = 0; i < line.size(); ++i) {
        char c = line[i];
        if (c == '\'') single = !single;
        if (!single && c == '\\' && i + 1 < line.size()) { r += c; r += line[++i]; continue; }
        if (!single && c == '!' && i + 1 < line.size() && (line[i + 1] == '!' || line[i + 1] == '$')) {
            r += line[++i] == '!' ? last : last.substr(last.find_last_of(" \t") + 1);
            changed = true;
        } else r += c;
    }
    line = r;
    return changed;
}

void startJobControl(Shell& sh) {
    int tty = isatty(0) ? 0 : open("/dev/tty", O_RDWR);
    if (tty < 0) return;
    sh.ttyFd = fcntl(tty, F_DUPFD_CLOEXEC, 100);
    if (sh.ttyFd < 0) return;
    for (int i = 0; i < 100 && tcgetpgrp(sh.ttyFd) != getpgrp(); ++i) kill(-getpgrp(), SIGTTIN);
    setupInteractiveSignals();
    setpgid(0, 0);
    sh.shellPgid = getpgrp();
    if (tcsetpgrp(sh.ttyFd, sh.shellPgid) != 0 || tcgetattr(sh.ttyFd, &sh.shellModes) != 0) return;
    sh.jobControl = true;
}
// Well Most of yall gonna think Why i choose SUSH name. Well i think SUDO and SHELL so SU / SH Then randomly i think this name is good so i just Go for it and thats it.
// The ASCII art that i have in my steam Comments  i just copy paste it >:D HECK YEAHHH so good right ?
const char* BANNER = R"(
 ____            _
/ ___| _   _ ___| |__                    
\___ \| | | / __| '_ \
 ___) | |_| \__ \ | | |
|____/ \__,_|___/_| |_|

)";

int interactiveLoop(Shell& sh) {
    Editor editor(sh);
    editor.loadHistory();
    bool tty = isatty(0) && isatty(1) && sh.jobControl && sh.get("TERM") != "dumb";
    bool warned = false;
    auto more = [&](const std::string& code) { return incomplete(sh, code); };
    if (isatty(0) && isatty(1)) out(BANNER);
    for (;;) {
        try {
            gInterrupted = 0;
            sh.notifyJobs();
            sh.runPendingTraps();
            std::string line;
            Editor::Result result = Editor::Result::Line;
            if (tty) {
                result = editor.read(buildPrompt(sh), line, more);
            } else {
                std::string part;
                bool got = readLine(line);
                while (got && incomplete(sh, line) && readLine(part)) line += "\n" + part;
                if (!got) result = Editor::Result::Eof;
            }
            if (result == Editor::Result::Cancel) { sh.lastStatus = 130; continue; }
            if (result == Editor::Result::Eof) {
                bool stopped = std::any_of(sh.jobs.begin(), sh.jobs.end(), [](const Job& j) { return j.stopped(); });
                if (stopped && !warned) { err("there are stopped jobs"); warned = true; continue; }
                return sh.lastStatus;
            }
            if (line.find_first_not_of(" \t\n") == std::string::npos) continue;
            warned = false;
            if (tty && expandBang(sh, line)) writeAll(1, line + "\n");
            editor.addHistory(line);
            sh.runString(line);
        } catch (ExitEx& e) {
            return e.status;
        } catch (InterruptEx&) {
            writeAll(2, "\n");
            sh.lastStatus = 130;
        } catch (ShellError& e) {
            err(e.msg);
            sh.lastStatus = 1;
        } catch (ReturnEx&) {
        } catch (BreakEx&) {
        } catch (ContinueEx&) {
        }
    }
}

int stdinScript(Shell& sh) {
    std::string code, line;
    int status = 0;
    while (readLine(line)) {
        code += line + "\n";
        if (incomplete(sh, code)) continue;
        status = sh.runString(code);
        code.clear();
        if (status == 2) return status;
    }
    if (!code.empty()) status = sh.runString(code);
    return status;
}

const char* HELP =
    "usage: sush [options] [script [args...]]\n"
    "  -c command [name [args...]]   run a command string\n"
    "  -i            force interactive mode\n"
    "  -l, --login   act as a login shell\n"
    "  -e -u -x -f -n  same as the `set` options\n"
    "  --norc        do not read ~/.sushrc\n"
    "  --version, --help\n";

}

int main(int argc, char** argv) {
    setlocale(LC_CTYPE, "");
    if (std::string(setlocale(LC_CTYPE, nullptr)) == "C") setlocale(LC_CTYPE, "C.UTF-8");

    Shell sh;
    sh.init();
    bool forceInteractive = false, noRc = false, login = argv[0][0] == '-', command = false, fromStdin = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; ++i) {
        std::string a = argv[i];
        if (a == "--") { ++i; break; }
        if (a == "--version") { out(std::string("sush ") + VERSION + "\n"); return 0; }
        if (a == "--help") { out(HELP); return 0; }
        if (a == "--norc") { noRc = true; continue; }
        if (a == "--login") { login = true; continue; }
        for (size_t k = 1; k < a.size(); ++k) {
            switch (a[k]) {
            case 'c': command = true; break;
            case 's': fromStdin = true; break;
            case 'i': forceInteractive = true; break;
            case 'l': login = true; break;
            case 'e': sh.opt.errexit = true; break;
            case 'u': sh.opt.nounset = true; break;
            case 'x': sh.opt.xtrace = true; break;
            case 'f': sh.opt.noglob = true; break;
            case 'n': sh.opt.noexec = true; break;
            default: err("invalid option: " + a); writeAll(2, HELP); return 2;
            }
        }
    }

    std::string code, script;
    if (command) {
        if (i >= argc) { err("-c: option requires an argument"); return 2; }
        code = argv[i++];
        if (i < argc) sh.name0 = argv[i++];
    } else if (!fromStdin && i < argc) {
        script = argv[i++];
        sh.name0 = script;
    }
    for (; i < argc; ++i) sh.params.push_back(argv[i]);

    sh.interactive = forceInteractive || (!command && script.empty() && isatty(0) && isatty(2));
    if (sh.interactive) startJobControl(sh);
    if (access("/proc/self/exe", F_OK) == 0) {
        char self[4096];
        ssize_t n = readlink("/proc/self/exe", self, sizeof self);
        if (n > 0) { sh.set("SUSH", std::string(self, n)); if (login) { sh.set("SHELL", std::string(self, n)); sh.exportVar("SHELL"); } }
    }

    int status = 0;
    try {
        std::string home = sh.get("HOME");
        if (login)
            for (const std::string& f : {std::string("/etc/profile"), home + "/.profile"})
                if (access(f.c_str(), R_OK) == 0) sh.runFile(f);
        if (sh.interactive && !noRc && access((home + "/.sushrc").c_str(), R_OK) == 0) sh.runFile(home + "/.sushrc");

        if (command) status = sh.runString(code);
        else if (!script.empty()) {
            if (access(script.c_str(), R_OK) != 0) { err(script + ": " + strerror(errno)); return 127; }
            status = sh.runFile(script);
        } else if (sh.interactive) status = interactiveLoop(sh);
        else status = stdinScript(sh);
    } catch (ExitEx& e) {
        status = e.status;
    } catch (InterruptEx&) {
        status = 130;
    } catch (ShellError& e) {
        err(e.msg);
        status = 1;
    } catch (ReturnEx& e) {
        status = e.status;
    } catch (BreakEx&) {
    } catch (ContinueEx&) {
    }
    return sh.runExitTrap(status);
}
