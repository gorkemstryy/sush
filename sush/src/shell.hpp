#pragma once
#include <sys/types.h>
#include <termios.h>
#include <csignal>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace sush {

constexpr const char* VERSION = "1.0.0";

struct Node;
using NodePtr = std::shared_ptr<Node>;

enum class Redir { In, Out, Append, Clobber, ReadWrite, DupIn, DupOut, OutErr, AppendErr, HereDoc, HereStr };

struct HereDoc { std::string delim, body; bool quoted = false, stripTabs = false; };
struct Redirect { Redir type; int fd; std::string target; std::shared_ptr<HereDoc> doc; };

enum class NodeType { Simple, Pipeline, AndOr, List, Subshell, Group, If, While, For, ArithFor, Case, FuncDef, ArithCmd, Cond };

struct CaseItem { std::vector<std::string> patterns; NodePtr body; bool fallThrough = false, testNext = false; };

struct Node {
    NodeType type;
    std::vector<std::string> assigns, words;
    std::vector<Redirect> redirects;
    std::vector<NodePtr> children;
    std::vector<char> background;
    std::vector<CaseItem> cases;
    std::string name;
    std::string text;
    int line = 0;
    bool negate = false, isOr = false, until = false, hasIn = false, timed = false;
    explicit Node(NodeType t) : type(t) {}
};

struct ExitEx { int status; };
struct ReturnEx { int status; };
struct BreakEx { int n; };
struct ContinueEx { int n; };
struct InterruptEx {};
struct ShellError { std::string msg; };

struct Array {
    bool assoc = false;
    std::map<long long, std::string> list;
    std::map<std::string, std::string> dict;
};
struct Var { std::string value; bool exported = false, readonly = false, isSet = true; std::shared_ptr<Array> array = nullptr; };

struct Process { pid_t pid; int status = 0, sig = 0; bool done = false, stopped = false; };

struct Job {
    int id = 0;
    pid_t pgid = 0;
    std::vector<Process> procs;
    std::string text;
    bool notified = false, hasModes = false;
    struct termios modes {};
    bool done() const;
    bool stopped() const;
    int status(bool pipefail) const;
};

struct Options {
    bool errexit = false, nounset = false, xtrace = false, noglob = false,
         pipefail = false, noclobber = false, noexec = false, allexport = false,
         nullglob = false, dotglob = false;
};

struct SavedFds {
    std::vector<std::pair<int, int>> fds;
    void save(int fd);
    void restore();
    void discard();
    ~SavedFds() { restore(); }
};

class Shell {
public:
    std::unordered_map<std::string, Var> vars;
    std::map<std::string, std::string> aliases;
    std::map<std::string, NodePtr> functions;
    std::vector<std::string> params;
    std::string name0 = "sush";
    Options opt;
    int lastStatus = 0, line = 0;
    bool inErrTrap = false;
    pid_t lastBg = 0, rootPid = 0, shellPgid = 0;
    bool interactive = false, jobControl = false;
    int ttyFd = -1;
    struct termios shellModes {};
    std::vector<Job> jobs;
    std::map<int, std::string> traps;
    int loopDepth = 0, funcDepth = 0, sourceDepth = 0, noErrexit = 0;
    bool substRan = false;
    int substStatus = 0;
    std::vector<std::vector<std::pair<std::string, std::pair<bool, Var>>>> scopes;
    std::vector<std::string> dirStack, history;
    std::vector<int> procSubFds;
    std::vector<pid_t> strays;
    time_t startTime = 0;

    void init();
    bool lookup(const std::string& name, std::string& out);
    std::string get(const std::string& name, const std::string& def = "");
    void set(const std::string& name, const std::string& value);
    void exportVar(const std::string& name);
    void unset(const std::string& name);
    std::string findInPath(const std::string& name);
    bool xtraceOn() const { return opt.xtrace; }
    void assign(const std::string& word);
    Array& makeArray(const std::string& name, bool assoc);
    long long arrayIndex(const Array& a, const std::string& subscript);
    void setElement(const std::string& name, const std::string& subscript, const std::string& value, bool append = false);
    bool element(const std::string& name, const std::string& subscript, std::string& out);
    void unsetElement(const std::string& name, const std::string& subscript);
    std::vector<std::string> arrayItems(const std::string& name, bool keys);

    int runString(const std::string& code);
    int runFile(const std::string& path);
    int run(const NodePtr& node, bool inChild = false);
    int runSimple(const Node& node, bool inChild);
    int runCompound(const Node& node);
    int launch(const std::vector<NodePtr>& commands, bool background, const std::string& text);
    [[noreturn]] void childMain(const NodePtr& node);
    void popScope();
    int callFunction(const NodePtr& body, const std::vector<std::string>& argv);
    bool applyRedirects(const std::vector<Redirect>& reds, SavedFds* saved);
    int runExitTrap(int status);
    void failed(int status);
    void runPendingTraps();
    void checkInterrupt();

    std::vector<std::string> expandWords(const std::vector<std::string>& words);
    std::string expandString(const std::string& raw);
    std::string expandPattern(const std::string& raw);
    std::string expandAssign(const std::string& raw);
    std::string expandHeredoc(const std::string& body);
    long long arith(const std::string& expr, int depth = 0);
    std::string commandSubstitution(const std::string& code);
    bool evalCond(const std::vector<std::string>& tokens);

    pid_t spawn(pid_t pgid, bool foreground);
    int waitForeground(Job job);
    void addJob(Job job);
    void reapJobs();
    void notifyJobs();
    Job* findJob(const std::string& spec);
    int continueJob(Job& job, bool foreground);
};

extern volatile sig_atomic_t gInterrupted;
extern volatile sig_atomic_t gPending[NSIG];
void setupInteractiveSignals();
void resetChildSignals();
void trapSignal(int sig, bool enable, bool ignore, bool interactive);
int signalNumber(const std::string& name);
std::string signalName(int sig);

using Builtin = int (*)(Shell&, std::vector<std::string>&);
const std::map<std::string, Builtin>& builtins();
bool fileTest(const std::string& op, const std::string& arg);

bool globMatch(const std::string& pattern, const std::string& text);
bool literalPattern(const std::string& pattern, std::string& text);

void writeAll(int fd, const std::string& s);
inline void out(const std::string& s) { writeAll(1, s); }
inline void err(const std::string& s) { writeAll(2, "sush: " + s + "\n"); }
bool isName(const std::string& s);
bool isAssignment(const std::string& s);
size_t assignmentEquals(const std::string& s);
std::string shellQuote(const std::string& s);

}
