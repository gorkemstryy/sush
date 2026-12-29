#include <cerrno>
#include "parser.hpp"
#include "shell.hpp"

namespace sush {

size_t assignmentEquals(const std::string& w) {
    size_t i = 0;
    if (w.empty() || !(isalpha((unsigned char)w[0]) || w[0] == '_')) return std::string::npos;
    while (i < w.size() && (isalnum((unsigned char)w[i]) || w[i] == '_')) ++i;
    if (i < w.size() && w[i] == '[') {
        int level = 0;
        for (; i < w.size(); ++i) {
            if (w[i] == '[') ++level;
            else if (w[i] == ']' && --level == 0) break;
        }
        if (i >= w.size()) return std::string::npos;
        ++i;
    }
    if (i < w.size() && w[i] == '+') ++i;
    return i < w.size() && w[i] == '=' ? i : std::string::npos;
}

Array& Shell::makeArray(const std::string& name, bool assoc) {
    Var& v = vars[name];
    if (v.readonly) throw ShellError{name + ": readonly variable"};
    if (!v.array) {
        v.array = std::make_shared<Array>();
        v.array->assoc = assoc;
        if (v.isSet && !v.value.empty()) {
            if (assoc) v.array->dict["0"] = v.value;
            else v.array->list[0] = v.value;
        }
        if (v.exported) unsetenv(name.c_str());
        v.exported = false;
        v.value.clear();
    }
    v.isSet = true;
    return *v.array;
}

long long Shell::arrayIndex(const Array& a, const std::string& subscript) {
    long long i = arith(expandString(subscript));
    if (i < 0 && !a.list.empty()) i += a.list.rbegin()->first + 1;
    if (i < 0) throw ShellError{subscript + ": bad array subscript"};
    return i;
}

void Shell::setElement(const std::string& name, const std::string& subscript, const std::string& value, bool append) {
    Array& a = makeArray(name, false);
    std::string& slot = a.assoc ? a.dict[expandString(subscript)] : a.list[arrayIndex(a, subscript)];
    slot = append ? slot + value : value;
}

bool Shell::element(const std::string& name, const std::string& subscript, std::string& out) {
    auto it = vars.find(name);
    if (it == vars.end() || !it->second.isSet) return false;
    if (!it->second.array) {
        if (arith(expandString(subscript)) != 0) return false;
        out = it->second.value;
        return true;
    }
    Array& a = *it->second.array;
    if (a.assoc) {
        auto e = a.dict.find(expandString(subscript));
        if (e == a.dict.end()) return false;
        out = e->second;
    } else {
        auto e = a.list.find(arrayIndex(a, subscript));
        if (e == a.list.end()) return false;
        out = e->second;
    }
    return true;
}

void Shell::unsetElement(const std::string& name, const std::string& subscript) {
    auto it = vars.find(name);
    if (it == vars.end() || !it->second.array) return;
    if (it->second.readonly) throw ShellError{name + ": readonly variable"};
    Array& a = *it->second.array;
    if (a.assoc) a.dict.erase(expandString(subscript));
    else a.list.erase(arrayIndex(a, subscript));
}

std::vector<std::string> Shell::arrayItems(const std::string& name, bool keys) {
    std::vector<std::string> r;
    auto it = vars.find(name);
    if (it == vars.end() || !it->second.isSet) return r;
    if (!it->second.array) return {keys ? "0" : it->second.value};
    Array& a = *it->second.array;
    for (auto& e : a.list) r.push_back(keys ? std::to_string(e.first) : e.second);
    for (auto& e : a.dict) r.push_back(keys ? e.first : e.second);
    return r;
}

void Shell::assign(const std::string& word) {
    size_t eq = assignmentEquals(word);
    std::string name = word.substr(0, eq), rhs = word.substr(eq + 1), subscript;
    bool append = name.back() == '+';
    if (append) name.pop_back();
    bool indexed = name.back() == ']';
    if (indexed) {
        size_t open = name.find('[');
        subscript = name.substr(open + 1, name.size() - open - 2);
        name.erase(open);
    }
    if (!indexed && rhs.size() >= 2 && rhs.front() == '(' && rhs.back() == ')') {
        auto found = vars.find(name);
        std::shared_ptr<Array> old = found != vars.end() ? found->second.array : nullptr;
        auto fresh = std::make_shared<Array>();
        fresh->assoc = old && old->assoc;
        if (append && old) *fresh = *old;
        else if (append && found != vars.end() && found->second.isSet) fresh->list[0] = found->second.value;
        long long next = fresh->list.empty() ? 0 : fresh->list.rbegin()->first + 1;
        for (auto& item : Parser::splitWords(rhs.substr(1, rhs.size() - 2))) {
            size_t close = item[0] == '[' ? item.find("]=") : std::string::npos;
            if (close != std::string::npos) {
                std::string key = item.substr(1, close - 1), value = expandAssign(item.substr(close + 2));
                if (fresh->assoc) fresh->dict[expandString(key)] = value;
                else {
                    next = arrayIndex(*fresh, key);
                    fresh->list[next++] = value;
                }
            } else {
                if (fresh->assoc) throw ShellError{name + ": associative arrays need [key]=value"};
                for (auto& v : expandWords({item})) fresh->list[next++] = v;
            }
        }
        makeArray(name, fresh->assoc);
        vars[name].array = fresh;
        if (xtraceOn()) writeAll(2, "+ " + word + "\n");
        return;
    }
    std::string value = expandAssign(rhs);
    if (xtraceOn()) writeAll(2, "+ " + name + (indexed ? "[" + subscript + "]" : "") + (append ? "+=" : "=") + shellQuote(value) + "\n");
    if (indexed) setElement(name, subscript, value, append);
    else set(name, append ? get(name) + value : value);
}

}
