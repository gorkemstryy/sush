#include <sys/wait.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include "shell.hpp"

namespace sush {

volatile sig_atomic_t gInterrupted = 0;
volatile sig_atomic_t gPending[NSIG];

static void onInterrupt(int) { gInterrupted = 1; }
static void onTrap(int sig) { gPending[sig] = 1; }

static void handle(int sig, void (*fn)(int)) {
    struct sigaction sa {};
    sa.sa_handler = fn;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(sig, &sa, nullptr);
}

void setupInteractiveSignals() {
    handle(SIGINT, onInterrupt);
    for (int s : {SIGQUIT, SIGTERM, SIGTSTP, SIGTTIN, SIGTTOU}) handle(s, SIG_IGN);
}

void resetChildSignals() {
    for (int s : {SIGINT, SIGQUIT, SIGTERM, SIGTSTP, SIGTTIN, SIGTTOU}) handle(s, SIG_DFL);
}

void trapSignal(int sig, bool enable, bool ignore, bool interactive) {
    if (sig <= 0 || sig >= NSIG) return;
    if (enable) handle(sig, ignore ? SIG_IGN : onTrap);
    else if (interactive && sig == SIGINT) handle(sig, onInterrupt);
    else if (interactive && (sig == SIGQUIT || sig == SIGTERM || sig == SIGTSTP || sig == SIGTTIN || sig == SIGTTOU))
        handle(sig, SIG_IGN);
    else handle(sig, SIG_DFL);
}

static const std::pair<const char*, int> signalTable[] = {
    {"EXIT", 0}, {"HUP", SIGHUP}, {"INT", SIGINT}, {"QUIT", SIGQUIT}, {"ILL", SIGILL}, {"TRAP", SIGTRAP},
    {"ABRT", SIGABRT}, {"BUS", SIGBUS}, {"FPE", SIGFPE}, {"KILL", SIGKILL}, {"USR1", SIGUSR1},
    {"SEGV", SIGSEGV}, {"USR2", SIGUSR2}, {"PIPE", SIGPIPE}, {"ALRM", SIGALRM}, {"TERM", SIGTERM},
    {"CHLD", SIGCHLD}, {"CONT", SIGCONT}, {"STOP", SIGSTOP}, {"TSTP", SIGTSTP}, {"TTIN", SIGTTIN},
    {"TTOU", SIGTTOU}, {"WINCH", SIGWINCH}, {"ERR", NSIG}};

int signalNumber(const std::string& name) {
    if (!name.empty() && name.find_first_not_of("0123456789") == std::string::npos) {
        int n = atoi(name.c_str());
        return n < NSIG ? n : -1;
    }
    std::string up;
    for (char c : name) up += c >= 'a' && c <= 'z' ? char(c - 32) : c;
    if (up.rfind("SIG", 0) == 0) up.erase(0, 3);
    for (auto& s : signalTable)
        if (up == s.first) return s.second;
    return -1;
}

std::string signalName(int sig) {
    for (auto& s : signalTable)
        if (s.second == sig) return s.first;
    return std::to_string(sig);
}

bool Job::done() const {
    return std::all_of(procs.begin(), procs.end(), [](const Process& p) { return p.done; });
}

bool Job::stopped() const {
    return !done() && std::all_of(procs.begin(), procs.end(), [](const Process& p) { return p.done || p.stopped; });
}

int Job::status(bool pipefail) const {
    if (procs.empty()) return 0;
    if (pipefail)
        for (auto it = procs.rbegin(); it != procs.rend(); ++it)
            if (it->status) return it->status;
    return pipefail ? 0 : procs.back().status;
}

static void record(Process& p, int st) {
    if (WIFSTOPPED(st)) {
        p.stopped = true;
        p.status = 128 + WSTOPSIG(st);
    } else if (WIFCONTINUED(st)) {
        p.stopped = false;
    } else {
        p.done = true;
        p.stopped = false;
        p.sig = WIFSIGNALED(st) ? WTERMSIG(st) : 0;
        p.status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    }
}

pid_t Shell::spawn(pid_t pgid, bool foreground) {
    bool control = jobControl && pgid >= 0;
    pid_t pid = fork();
    if (pid < 0) throw ShellError{std::string("fork: ") + strerror(errno)};
    if (pid == 0) {
        if (control) {
            pid_t group = pgid ? pgid : getpid();
            setpgid(0, group);
            if (foreground) tcsetpgrp(ttyFd, group);
        }
        if (interactive) resetChildSignals();
        for (auto it = traps.begin(); it != traps.end();) {
            if (it->first == 0 || !it->second.empty()) {
                if (it->first) signal(it->first, SIG_DFL);
                it = traps.erase(it);
            } else ++it;
        }
        for (int s = 0; s < NSIG; ++s) gPending[s] = 0;
        gInterrupted = 0;
        interactive = jobControl = false;
        jobs.clear();
    } else if (control) {
        setpgid(pid, pgid ? pgid : pid);
    }
    return pid;
}

int Shell::waitForeground(Job job) {
    for (auto& p : job.procs) {
        while (!p.done) {
            int st = 0;
            pid_t r = waitpid(p.pid, &st, jobControl ? WUNTRACED : 0);
            if (r < 0) {
                if (errno == EINTR) continue;
                p.done = true;
                p.status = 127;
                break;
            }
            record(p, st);
            if (p.stopped) break;
        }
    }
    int status = job.status(opt.pipefail);
    auto pipeStatus = std::make_shared<Array>();
    for (size_t i = 0; i < job.procs.size(); ++i) pipeStatus->list[i] = std::to_string(job.procs[i].status);
    Var& variable = vars["PIPESTATUS"];
    if (!variable.readonly) variable = Var{"", false, false, true, pipeStatus};
    if (!jobControl) return status;
    tcsetpgrp(ttyFd, shellPgid);
    if (job.stopped()) {
        job.hasModes = tcgetattr(ttyFd, &job.modes) == 0;
        tcsetattr(ttyFd, TCSADRAIN, &shellModes);
        job.notified = true;
        status = 128 + SIGTSTP;
        addJob(job);
        Job* j = findJob("%" + std::to_string(job.id ? job.id : jobs.back().id));
        if (j) writeAll(2, "\n[" + std::to_string(j->id) + "]+  Stopped    " + j->text + "\n");
        return status;
    }
    tcsetattr(ttyFd, TCSADRAIN, &shellModes);
    int sig = job.procs.back().sig;
    if (sig == SIGINT) {
        lastStatus = status;
        throw InterruptEx{};
    }
    if (sig && sig != SIGPIPE) writeAll(2, std::string(strsignal(sig)) + "\n");
    return status;
}

void Shell::addJob(Job job) {
    if (!job.id) {
        for (auto& j : jobs) job.id = std::max(job.id, j.id);
        ++job.id;
    }
    jobs.push_back(job);
    if (!interactive && jobs.size() > 512) jobs.erase(jobs.begin());
}

void Shell::reapJobs() {
    strays.erase(std::remove_if(strays.begin(), strays.end(), [](pid_t p) { return waitpid(p, nullptr, WNOHANG) != 0; }),
                 strays.end());
    for (auto& job : jobs) {
        for (auto& p : job.procs) {
            int st;
            while (!p.done && waitpid(p.pid, &st, WNOHANG | WUNTRACED | WCONTINUED) == p.pid) {
                bool was = p.stopped;
                record(p, st);
                if (p.done || p.stopped != was) job.notified = false;
            }
        }
    }
}

void Shell::notifyJobs() {
    reapJobs();
    for (size_t i = 0; i < jobs.size();) {
        Job& j = jobs[i];
        std::string tag = "[" + std::to_string(j.id) + "]   ";
        if (j.done()) {
            int st = j.status(opt.pipefail);
            writeAll(2, tag + (st ? "Exit " + std::to_string(st) : "Done") + "    " + j.text + "\n");
            jobs.erase(jobs.begin() + i);
            continue;
        }
        if (j.stopped() && !j.notified) writeAll(2, tag + "Stopped    " + j.text + "\n");
        j.notified = true;
        ++i;
    }
}

Job* Shell::findJob(const std::string& spec) {
    if (jobs.empty()) return nullptr;
    if (spec.empty() || spec == "%" || spec == "%%" || spec == "%+") return &jobs.back();
    if (spec == "%-") return &jobs[jobs.size() > 1 ? jobs.size() - 2 : 0];
    bool percent = spec[0] == '%';
    std::string key = percent ? spec.substr(1) : spec;
    bool number = key.find_first_not_of("0123456789") == std::string::npos;
    for (auto& j : jobs) {
        if (percent && number && j.id == atoi(key.c_str())) return &j;
        if (percent && !number && j.text.rfind(key, 0) == 0) return &j;
        if (!percent && number)
            for (auto& p : j.procs)
                if (p.pid == atoi(key.c_str())) return &j;
    }
    return nullptr;
}

int Shell::continueJob(Job& target, bool foreground) {
    for (auto& p : target.procs) p.stopped = false;
    target.notified = false;
    if (!foreground) {
        writeAll(1, "[" + std::to_string(target.id) + "]+ " + target.text + " &\n");
        kill(-target.pgid, SIGCONT);
        return 0;
    }
    Job job = target;
    jobs.erase(jobs.begin() + (&target - jobs.data()));
    writeAll(1, job.text + "\n");
    tcsetpgrp(ttyFd, job.pgid);
    if (job.hasModes) tcsetattr(ttyFd, TCSADRAIN, &job.modes);
    kill(-job.pgid, SIGCONT);
    return waitForeground(job);
}

}
