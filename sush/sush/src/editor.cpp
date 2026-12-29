#include "editor.hpp"
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <set>

namespace sush {
namespace {

const char* RESET = "\033[0m";
const char* SPECIAL = " \t\n'\"\\$`&|;<>()*?[]{}#!";

struct Pos { int row = 0, col = 0; };

Pos layout(const std::string& s, Pos p, int cols, int continuation) {
    for (size_t i = 0; i < s.size();) {
        unsigned char c = s[i];
        if (c == '\033') {
            ++i;
            if (i < s.size() && s[i] == '[') {
                ++i;
                while (i < s.size() && !(s[i] >= '@' && s[i] <= '~')) ++i;
                ++i;
            } else if (i < s.size() && s[i] == ']') {
                while (i < s.size() && s[i] != '\a') ++i;
                ++i;
            }
            continue;
        }
        if (c == '\n') { ++p.row; p.col = continuation; ++i; continue; }
        int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        wchar_t wc = c;
        if (len > 1) {
            wc = c & (0xFF >> (len + 1));
            for (int k = 1; k < len && i + k < s.size(); ++k) wc = (wc << 6) | (s[i + k] & 0x3F);
        }
        i += len;
        int w = c == '\t' ? 4 : wcwidth(wc);
        if (w < 0) w = 1;
        if (p.col + w > cols) { ++p.row; p.col = 0; }
        p.col += w;
    }
    return p;
}

int columns() {
    winsize ws{};
    return ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 ? ws.ws_col : 80;
}

std::string unquote(const std::string& s) {
    std::string r;
    char q = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (q) {
            if (c == q) q = 0;
            else r += c;
        } else if (c == '\'' || c == '"') q = c;
        else if (c == '\\' && i + 1 < s.size()) r += s[++i];
        else r += c;
    }
    return r;
}

std::string escapeName(const std::string& s) {
    std::string r;
    for (size_t i = 0; i < s.size(); ++i) {
        if (strchr(SPECIAL, s[i]) || (i == 0 && s[i] == '~')) r += '\\';
        r += s[i];
    }
    return r;
}

bool isDirectory(const std::string& p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

std::string encode(const std::string& s) {
    std::string r;
    for (char c : s) r += c == '\n' ? std::string("\\n") : c == '\\' ? std::string("\\\\") : std::string(1, c);
    return r;
}

std::string decode(const std::string& s) {
    std::string r;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) { ++i; r += s[i] == 'n' ? '\n' : s[i]; }
        else r += s[i];
    }
    return r;
}

}

void Editor::loadHistory() {
    historyFile = sh.get("HISTFILE", sh.get("HOME") + "/.sush_history");
    std::ifstream in(historyFile);
    std::string line;
    while (std::getline(in, line)) sh.history.push_back(decode(line));
    if (sh.history.size() > 5000) sh.history.erase(sh.history.begin(), sh.history.end() - 5000);
}

void Editor::addHistory(const std::string& line) {
    if (line.empty() || line[0] == ' ' || (!sh.history.empty() && sh.history.back() == line)) return;
    sh.history.push_back(line);
    int fd = open(historyFile.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd >= 0) {
        writeAll(fd, encode(line) + "\n");
        close(fd);
    }
}

bool Editor::isCommand(const std::string& word) {
    auto it = known.find(word);
    if (it != known.end()) return it->second;
    std::string w = unquote(word);
    if (w.rfind("~/", 0) == 0) w = sh.get("HOME") + w.substr(1);
    bool ok = sh.aliases.count(w) || sh.functions.count(w) || builtins().count(w) || !sh.findInPath(w).empty();
    for (const char* k : {"if", "then", "else", "elif", "fi", "for", "while", "until", "do", "done", "case", "esac", "function", "{", "}", "!", "[[", "time"})
        ok = ok || w == k;
    ok = ok || w.find('$') != std::string::npos || (!w.empty() && w[0] == '(');
    return known[word] = ok;
}

std::string Editor::highlight() {
    std::string r;
    bool command = true;
    size_t i = 0, n = buf.size();
    auto paint = [&](const char* color, const std::string& s) { r += color + s + RESET; };
    while (i < n) {
        char c = buf[i];
        if (c == '\n') { r += "\n> "; command = true; ++i; }
        else if (c == ' ') { r += c; ++i; }
        else if (c == '\t') { r += "    "; ++i; }
        else if (c == '#' && (i == 0 || strchr(" \t\n;", buf[i - 1]))) {
            size_t e = std::min(buf.find('\n', i), n);
            paint("\033[90m", buf.substr(i, e - i));
            i = e;
        } else if (strchr("|&;<>()", c)) {
            paint("\033[35m", std::string(1, c));
            command = c != '<' && c != '>';
            ++i;
        } else {
            size_t e = i;
            char q = 0;
            std::string colored;
            while (e < n && (q || !strchr(" \t\n|&;<>()", buf[e]))) {
                char d = buf[e];
                if (d == '\\' && q != '\'' && e + 1 < n) { colored += buf.substr(e, 2); e += 2; continue; }
                if (!q && (d == '\'' || d == '"')) { q = d; colored += "\033[33m"; colored += d; }
                else if (q && d == q) { q = 0; colored += d; colored += RESET; }
                else if (d == '$' && q != '\'') {
                    size_t k = e + 1;
                    if (k < n && (buf[k] == '{' || buf[k] == '?')) ++k;
                    while (k < n && (isalnum((unsigned char)buf[k]) || buf[k] == '_' || buf[k] == '}')) ++k;
                    colored += "\033[36m" + buf.substr(e, k - e) + RESET + (q ? "\033[33m" : "");
                    e = k;
                    continue;
                } else colored += d;
                ++e;
            }
            std::string word = buf.substr(i, e - i);
            if (command && isAssignment(word)) r += colored;
            else if (command) {
                paint(isCommand(word) ? "\033[1;32m" : "\033[1;31m", word);
                command = word == "if" || word == "then" || word == "else" || word == "do" || word == "while" ||
                          word == "sudo" || word == "!" || word == "{";
            } else {
                struct stat st;
                if (!q && stat(unquote(word).c_str(), &st) == 0) colored = "\033[4m" + colored;
                r += colored;
            }
            r += RESET;
            i = e;
        }
    }
    return r;
}

std::string Editor::suggestion() const {
    if (buf.empty() || cur != buf.size()) return "";
    for (auto it = sh.history.rbegin(); it != sh.history.rend(); ++it)
        if (it->size() > buf.size() && it->compare(0, buf.size(), buf) == 0 && it->find('\n') == std::string::npos)
            return it->substr(buf.size());
    return "";
}

void Editor::refresh(bool final) {
    int cols = columns();
    std::string hint = final ? "" : suggestion();
    std::string o = "\033[?25l";
    if (cursorRow > 0) o += "\033[" + std::to_string(cursorRow) + "A";
    o += "\r\033[J" + prompt + highlight() + RESET;
    if (!hint.empty()) o += "\033[90m" + hint + RESET;
    Pos start = layout(prompt, {}, cols, 0);
    Pos end = layout(buf + hint, start, cols, 2);
    Pos at = layout(buf.substr(0, cur), start, cols, 2);
    if (end.col >= cols) { o += "\n"; ++end.row; end.col = 0; }
    if (at.col >= cols) { ++at.row; at.col = 0; }
    if (final) at = end;
    if (end.row > at.row) o += "\033[" + std::to_string(end.row - at.row) + "A";
    o += "\r";
    if (at.col) o += "\033[" + std::to_string(at.col) + "C";
    cursorRow = at.row;
    writeAll(1, o + "\033[?25h");
}

size_t Editor::prevChar(size_t i) const {
    if (!i) return 0;
    do --i;
    while (i && (buf[i] & 0xC0) == 0x80);
    return i;
}
size_t Editor::nextChar(size_t i) const {
    if (i >= buf.size()) return buf.size();
    do ++i;
    while (i < buf.size() && (buf[i] & 0xC0) == 0x80);
    return i;
}
static bool wordByte(unsigned char c) { return c >= 0x80 || isalnum(c) || c == '_' || c == '-' || c == '.'; }
size_t Editor::prevWord(size_t i) const {
    while (i && !wordByte(buf[i - 1])) --i;
    while (i && wordByte(buf[i - 1])) --i;
    return i;
}
size_t Editor::nextWord(size_t i) const {
    while (i < buf.size() && !wordByte(buf[i])) ++i;
    while (i < buf.size() && wordByte(buf[i])) ++i;
    return i;
}
void Editor::insert(const std::string& s) {
    buf.insert(cur, s);
    cur += s.size();
}
void Editor::cut(size_t from, size_t to) {
    if (to <= from) return;
    killed = buf.substr(from, to - from);
    buf.erase(from, to - from);
    cur = from;
}

void Editor::history(int direction) {
    if (histPos == sh.history.size()) saved = prefix = buf;
    size_t i = histPos;
    for (;;) {
        if (direction < 0) {
            if (i == 0) return;
            --i;
        } else {
            if (i >= sh.history.size()) return;
            ++i;
        }
        if (i == sh.history.size()) { buf = saved; break; }
        if (sh.history[i].compare(0, prefix.size(), prefix) == 0 && sh.history[i] != buf) { buf = sh.history[i]; break; }
    }
    histPos = i;
    cur = buf.size();
}

bool Editor::vertical(int direction) {
    size_t start = cur ? buf.rfind('\n', cur - 1) : std::string::npos;
    start = start == std::string::npos ? 0 : start + 1;
    size_t column = cur - start, target, end;
    if (direction < 0) {
        if (!start) return false;
        end = start - 1;
        target = end ? buf.rfind('\n', end - 1) : std::string::npos;
        target = target == std::string::npos ? 0 : target + 1;
    } else {
        target = buf.find('\n', cur);
        if (target == std::string::npos) return false;
        ++target;
        end = std::min(buf.find('\n', target), buf.size());
    }
    cur = std::min(target + column, end);
    while (cur > 0 && cur < buf.size() && (buf[cur] & 0xC0) == 0x80) --cur;
    return true;
}

int Editor::readByte(int timeoutMs) {
    for (;;) {
        pollfd p{0, POLLIN, 0};
        int ready = poll(&p, 1, timeoutMs);
        if (ready == 0) return -2;
        unsigned char c;
        ssize_t n = ready > 0 ? ::read(0, &c, 1) : -1;
        if (n == 1) return c;
        if (n < 0 && errno == EINTR) {
            if (gInterrupted) return 3;
            continue;
        }
        return -1;
    }
}

int Editor::search() {
    std::string query, original = buf, originalPrompt = prompt;
    size_t before = sh.history.size(), match = before;
    auto find = [&](size_t from) {
        for (size_t i = from; i > 0; --i)
            if (sh.history[i - 1].find(query) != std::string::npos) return i - 1;
        return sh.history.size();
    };
    for (;;) {
        prompt = "(search)`" + query + "': ";
        cur = buf.size();
        refresh();
        int c = readByte();
        if (c == 18) {
            size_t next = match < sh.history.size() ? find(match) : sh.history.size();
            if (next < sh.history.size()) buf = sh.history[match = next];
            continue;
        }
        if (c == 127 || c == 8 || c >= 32) {
            if (c == 127 || c == 8) {
                while (!query.empty() && (query.back() & 0xC0) == 0x80) query.pop_back();
                if (!query.empty()) query.pop_back();
            } else query += (char)c;
            match = find(sh.history.size());
            buf = match < sh.history.size() ? sh.history[match] : original;
            continue;
        }
        prompt = originalPrompt;
        if (c == 3 || c == 7) { buf = original; cur = buf.size(); return -2; }
        cur = buf.size();
        return c;
    }
}

void Editor::complete(bool listAll) {
    size_t start = 0;
    char quote = 0;
    for (size_t i = 0; i < cur; ++i) {
        char c = buf[i];
        if (c == '\\' && quote != '\'') { ++i; continue; }
        if (quote) { if (c == quote) quote = 0; }
        else if (c == '\'' || c == '"') quote = c;
        else if (strchr(" \t\n;|&<>()", c)) start = i + 1;
    }
    std::string raw = buf.substr(start, cur - start), before = buf.substr(0, start);
    while (!before.empty() && (before.back() == ' ' || before.back() == '\t')) before.pop_back();
    auto endsWord = [&](const std::string& w) {
        return before.size() >= w.size() && before.compare(before.size() - w.size(), w.size(), w) == 0 &&
               (before.size() == w.size() || strchr(" \t\n;|&(", before[before.size() - w.size() - 1]));
    };
    bool command = before.empty() || strchr(";|&(\n", before.back()) || endsWord("sudo") || endsWord("then") ||
                   endsWord("do") || endsWord("else") || endsWord("if") || endsWord("while");
    bool dirsOnly = endsWord("cd") || endsWord("pushd") || endsWord("rmdir");

    struct Item { std::string text, label; bool dir; };
    std::vector<Item> items;
    std::string head, stem;
    bool variable = !raw.empty() && raw[0] == '$' && raw.find('/') == std::string::npos;
    if (variable) {
        head = raw.size() > 1 && raw[1] == '{' ? "${" : "$";
        stem = raw.substr(head.size());
        for (auto& v : sh.vars)
            if (v.first.rfind(stem, 0) == 0) items.push_back({v.first + (head == "${" ? "}" : ""), v.first, false});
    } else if (command && raw.find('/') == std::string::npos) {
        stem = unquote(raw);
        std::set<std::string> names;
        for (auto& b : builtins()) names.insert(b.first);
        for (auto& f : sh.functions) names.insert(f.first);
        for (auto& a : sh.aliases) names.insert(a.first);
        std::string path = sh.get("PATH");
        size_t s = 0;
        while (s <= path.size()) {
            size_t e = std::min(path.find(':', s), path.size());
            std::string dir = path.substr(s, e - s);
            if (DIR* d = opendir(dir.c_str())) {
                while (dirent* entry = readdir(d))
                    if (strncmp(entry->d_name, stem.c_str(), stem.size()) == 0 && entry->d_name[0] != '.' &&
                        access((dir + "/" + entry->d_name).c_str(), X_OK) == 0)
                        names.insert(entry->d_name);
                closedir(d);
            }
            s = e + 1;
        }
        for (auto& name : names)
            if (name.rfind(stem, 0) == 0) items.push_back({name, name, false});
    } else {
        size_t slash = raw.rfind('/');
        head = slash == std::string::npos ? "" : raw.substr(0, slash + 1);
        stem = unquote(slash == std::string::npos ? raw : raw.substr(slash + 1));
        std::string dir = unquote(head);
        if (quote && head.find(quote) == std::string::npos) stem = unquote(raw.substr(head.size())), dir = head;
        if (quote && !stem.empty() && stem[0] == quote) stem.erase(0, 1);
        if (quote && !dir.empty() && dir[0] == quote) dir.erase(0, 1);
        if (dir.rfind("~/", 0) == 0) dir = sh.get("HOME") + dir.substr(1);
        else if (!dir.empty() && dir[0] == '$') {
            size_t k = dir.find('/');
            dir = sh.get(dir.substr(1, k - 1)) + dir.substr(k);
        }
        if (dir.empty()) dir = "./";
        if (quote && head.find(quote) == std::string::npos) head += quote;
        if (DIR* d = opendir(dir.c_str())) {
            while (dirent* entry = readdir(d)) {
                std::string name = entry->d_name;
                if (name == "." || name == ".." || name.rfind(stem, 0) != 0 || (name[0] == '.' && (stem.empty() || stem[0] != '.')))
                    continue;
                bool isDir = isDirectory(dir + name);
                if (dirsOnly && !isDir) continue;
                items.push_back({name, name + (isDir ? "/" : ""), isDir});
            }
            closedir(d);
        }
    }
    if (items.empty()) { writeAll(1, "\a"); return; }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.text < b.text; });

    std::string common = items[0].text;
    for (auto& it : items) {
        size_t k = 0;
        while (k < common.size() && k < it.text.size() && common[k] == it.text[k]) ++k;
        common.resize(k);
    }
    while (!common.empty() && items.size() > 1 && common.size() < items[0].text.size() && (items[0].text[common.size()] & 0xC0) == 0x80)
        common.pop_back();

    if (items.size() == 1 || common.size() > stem.size()) {
        std::string text = head + (variable || quote ? common : escapeName(common));
        if (items.size() == 1) {
            if (items[0].dir) text += '/';
            else {
                if (quote) text += quote;
                if (!variable) text += ' ';
            }
        }
        buf.replace(start, cur - start, text);
        cur = start + text.size();
        return;
    }
    if (!listAll) { writeAll(1, "\a"); return; }
    size_t width = 0, shown = std::min<size_t>(items.size(), 200);
    for (size_t i = 0; i < shown; ++i) width = std::max(width, items[i].label.size() + 2);
    size_t per = std::max<size_t>(1, columns() / std::max<size_t>(1, width)), rows = (shown + per - 1) / per;
    size_t keep = cur;
    cur = buf.size();
    refresh(true);
    std::string list = "\n";
    for (size_t r = 0; r < rows; ++r) {
        for (size_t c = 0; c < per && c * rows + r < shown; ++c) {
            const std::string& label = items[c * rows + r].label;
            list += label + std::string(width - label.size(), ' ');
        }
        list += "\n";
    }
    if (shown < items.size()) list += "... " + std::to_string(items.size() - shown) + " more\n";
    writeAll(1, list);
    cur = keep;
    cursorRow = 0;
}

void Editor::escape() {
    int c = readByte(50);
    if (c == 'b') cur = prevWord(cur);
    else if (c == 'f') cur = nextWord(cur);
    else if (c == 'd') cut(cur, nextWord(cur));
    else if (c == 127) cut(prevWord(cur), cur);
    if (c != '[' && c != 'O') return;
    std::string seq;
    do {
        c = readByte(50);
        if (c < 0) return;
        seq += (char)c;
    } while (!(c >= '@' && c <= '~') && seq.size() < 16);
    if (seq == "A") { if (!vertical(-1)) history(-1); }
    else if (seq == "B") { if (!vertical(1)) history(1); }
    else if (seq == "C") {
        if (cur == buf.size()) insert(suggestion());
        else cur = nextChar(cur);
    } else if (seq == "D") cur = prevChar(cur);
    else if (seq == "H" || seq == "1~" || seq == "7~") cur = 0;
    else if (seq == "F" || seq == "4~" || seq == "8~") {
        if (cur == buf.size()) insert(suggestion());
        cur = buf.size();
    } else if (seq == "3~") buf.erase(cur, nextChar(cur) - cur);
    else if (seq == "1;5C" || seq == "1;3C") cur = nextWord(cur);
    else if (seq == "1;5D" || seq == "1;3D") cur = prevWord(cur);
    else if (seq == "200~") {
        std::string text;
        while (text.size() < 1 << 20) {
            int b = readByte();
            if (b < 0) break;
            text += (char)b;
            if (text.size() >= 6 && text.compare(text.size() - 6, 6, "\033[201~") == 0) {
                text.resize(text.size() - 6);
                break;
            }
        }
        std::string clean;
        for (char ch : text) {
            if (ch == '\r') ch = '\n';
            if ((unsigned char)ch >= 32 || ch == '\n' || ch == '\t') clean += ch;
        }
        insert(clean);
    }
}

Editor::Result Editor::read(const std::string& text, std::string& line, const std::function<bool(const std::string&)>& incomplete) {
    termios raw = sh.shellModes;
    raw.c_iflag &= ~(IXON | ICRNL | INLCR);
    raw.c_lflag &= ~(ICANON | ECHO | ISIG | IEXTEN);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(0, TCSADRAIN, &raw);
    writeAll(1, "\033[?2004h");
    struct Restore {
        Shell& sh;
        ~Restore() {
            writeAll(1, "\033[?2004l");
            tcsetattr(0, TCSADRAIN, &sh.shellModes);
        }
    } restore{sh};

    buf.clear();
    known.clear();
    prompt = text;
    cur = 0;
    cursorRow = 0;
    histPos = sh.history.size();
    bool lastTab = false;
    refresh();
    auto finish = [&](const char* tail) {
        cur = buf.size();
        refresh(true);
        writeAll(1, tail);
    };
    for (;;) {
        int c = readByte();
        if (c == 18) c = search();
        bool tab = c == 9, browsing = false;
        switch (c) {
        case -2: break;
        case -1: finish("\n"); return Result::Eof;
        case '\r':
        case '\n':
            if (incomplete(buf)) { cur = buf.size(); insert("\n"); break; }
            finish("\n");
            line = buf;
            return Result::Line;
        case 3: finish("^C\n"); return Result::Cancel;
        case 4:
            if (buf.empty()) { writeAll(1, "\n"); return Result::Eof; }
            buf.erase(cur, nextChar(cur) - cur);
            break;
        case 1: cur = 0; break;
        case 5: if (cur == buf.size()) insert(suggestion()); cur = buf.size(); break;
        case 2: cur = prevChar(cur); break;
        case 6: if (cur == buf.size()) insert(suggestion()); else cur = nextChar(cur); break;
        case 8:
        case 127: { size_t p = prevChar(cur); buf.erase(p, cur - p); cur = p; break; }
        case 9: complete(lastTab); break;
        case 11: cut(cur, buf.size()); break;
        case 21: cut(0, cur); break;
        case 23: {
            size_t p = cur;
            while (p && isspace((unsigned char)buf[p - 1])) --p;
            while (p && !isspace((unsigned char)buf[p - 1])) --p;
            cut(p, cur);
            break;
        }
        case 25: insert(killed); break;
        case 12: writeAll(1, "\033[H\033[2J"); cursorRow = 0; break;
        case 16: history(-1); browsing = true; break;
        case 14: history(1); browsing = true; break;
        case 27: {
            std::string old = buf;
            size_t pos = histPos;
            escape();
            browsing = histPos != pos || buf == old;
            break;
        }
        default:
            if (c >= 32) {
                std::string ch(1, (char)c);
                int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
                for (; more; --more) {
                    int b = readByte(100);
                    if (b < 0) break;
                    ch += (char)b;
                }
                insert(ch);
            }
        }
        if (!browsing) histPos = sh.history.size();
        lastTab = tab;
        refresh();
    }
}

static std::string gitBranch(std::string dir) {
    for (int i = 0; i < 40 && !dir.empty(); ++i) {
        std::string git = dir + "/.git";
        struct stat st;
        if (stat(git.c_str(), &st) == 0) {
            if (S_ISREG(st.st_mode)) {
                std::ifstream f(git);
                std::string line;
                if (!std::getline(f, line) || line.rfind("gitdir: ", 0) != 0) return "";
                git = line.substr(8);
                if (git[0] != '/') git = dir + "/" + git;
            }
            std::ifstream head(git + "/HEAD");
            std::string line;
            if (!std::getline(head, line)) return "";
            if (line.rfind("ref: refs/heads/", 0) == 0) return line.substr(16);
            return line.substr(0, 7);
        }
        size_t slash = dir.rfind('/');
        if (slash == std::string::npos || dir == "/") break;
        dir.erase(std::max<size_t>(slash, 1));
    }
    return "";
}

std::string buildPrompt(Shell& sh) {
    std::string cwd = sh.get("PWD"), home = sh.get("HOME"), shortDir = cwd;
    if (home.size() > 1 && (cwd == home || cwd.rfind(home + "/", 0) == 0)) shortDir = "~" + cwd.substr(home.size());
    char host[256] = "";
    gethostname(host, sizeof host - 1);
    std::string user = sh.get("USER");
    if (user.empty())
        if (passwd* pw = getpwuid(getuid())) user = pw->pw_name;

    std::string ps1;
    if (sh.lookup("PS1", ps1)) {
        std::string r;
        for (size_t i = 0; i < ps1.size(); ++i) {
            if (ps1[i] != '\\' || i + 1 >= ps1.size()) { r += ps1[i]; continue; }
            char c = ps1[++i];
            if (c == 'u') r += user;
            else if (c == 'h') r += std::string(host).substr(0, std::string(host).find('.'));
            else if (c == 'w') r += shortDir;
            else if (c == 'W') r += cwd == home ? "~" : cwd == "/" ? "/" : cwd.substr(cwd.rfind('/') + 1);
            else if (c == '$') r += getuid() ? "\\$" : "#";
            else if (c == 'n') r += '\n';
            else if (c == 'e') r += '\033';
            else if (c == '0' && ps1.compare(i, 3, "033") == 0) { r += '\033'; i += 2; }
            else if (c == '[' || c == ']') continue;
            else { r += '\\'; r += c; }
        }
        int status = sh.lastStatus;
        try { r = sh.expandHeredoc(r); } catch (ShellError&) {}
        sh.lastStatus = status;
        return r;
    }
    std::string r;
    if (getuid() == 0 || !sh.get("SSH_CONNECTION").empty()) r += "\033[1;32m" + user + "@" + host + "\033[0m ";
    r += "\033[1;34m" + shortDir + "\033[0m";
    std::string branch = gitBranch(cwd);
    if (!branch.empty()) r += " \033[33m(" + branch + ")\033[0m";
    if (!sh.jobs.empty()) r += " \033[36m[" + std::to_string(sh.jobs.size()) + "]\033[0m";
    r += sh.lastStatus ? " \033[1;31m" + std::to_string(sh.lastStatus) + " " : " \033[1;32m";
    r += getuid() ? "❯" : "#";
    return r + "\033[0m ";
}

}
