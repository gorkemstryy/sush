#include <cwctype>
#include "shell.hpp"

namespace sush {
namespace {

std::u32string decode(const std::string& s) {
    std::u32string r;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = s[i];
        int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        char32_t cp = len == 1 ? c : c & (0xFF >> (len + 1));
        for (int k = 1; k < len; ++k) {
            if (i + k >= s.size() || (s[i + k] & 0xC0) != 0x80) { len = 1; cp = c; break; }
            cp = (cp << 6) | (s[i + k] & 0x3F);
        }
        r += cp;
        i += len;
    }
    return r;
}

bool matchOne(const std::u32string& p, size_t i, char32_t c, size_t& next) {
    next = i + 1;
    if (p[i] == U'?') return true;
    if (p[i] == U'\\' && i + 1 < p.size()) {
        next = i + 2;
        return p[i + 1] == c;
    }
    if (p[i] != U'[') return p[i] == c;
    size_t j = i + 1;
    bool negate = j < p.size() && (p[j] == U'!' || p[j] == U'^'), found = false;
    if (negate) ++j;
    for (bool first = true; j < p.size() && (p[j] != U']' || first); first = false) {
        if (p[j] == U'[' && j + 1 < p.size() && p[j + 1] == U':') {
            size_t end = p.find(U":]", j + 2);
            if (end != std::u32string::npos) {
                std::string name;
                for (size_t k = j + 2; k < end; ++k) name += (char)p[k];
                wctype_t type = wctype(name.c_str());
                found = found || (type && iswctype((wint_t)c, type));
                j = end + 2;
                continue;
            }
        }
        if (p[j] == U'\\' && j + 1 < p.size()) ++j;
        char32_t low = p[j++], high = low;
        if (j + 1 < p.size() && p[j] == U'-' && p[j + 1] != U']') {
            high = p[j + 1];
            j += 2;
        }
        found = found || (c >= low && c <= high);
    }
    if (j >= p.size()) return c == U'[';
    next = j + 1;
    return found != negate;
}

}

bool globMatch(const std::string& pattern, const std::string& text) {
    std::u32string p = decode(pattern), t = decode(text);
    size_t i = 0, k = 0, star = std::u32string::npos, mark = 0, next = 0;
    while (k < t.size()) {
        if (i < p.size() && p[i] == U'*') {
            star = i++;
            mark = k;
        } else if (i < p.size() && matchOne(p, i, t[k], next)) {
            i = next;
            ++k;
        } else if (star != std::u32string::npos) {
            i = star + 1;
            k = ++mark;
        } else return false;
    }
    while (i < p.size() && p[i] == U'*') ++i;
    return i == p.size();
}

bool literalPattern(const std::string& pattern, std::string& text) {
    text.clear();
    for (size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] == '*' || pattern[i] == '?' || pattern[i] == '[') return false;
        if (pattern[i] == '\\' && i + 1 < pattern.size()) ++i;
        text += pattern[i];
    }
    return true;
}

}
