#pragma once
#include <functional>
#include "shell.hpp"

namespace sush {

class Editor {
public:
    enum class Result { Line, Eof, Cancel };
    explicit Editor(Shell& sh) : sh(sh) {}
    void loadHistory();
    void addHistory(const std::string& line);
    Result read(const std::string& prompt, std::string& line, const std::function<bool(const std::string&)>& incomplete);

private:
    Shell& sh;
    std::string buf, prompt, killed, saved, prefix, historyFile;
    size_t cur = 0, histPos = 0;
    int cursorRow = 0;
    std::map<std::string, bool> known;

    int readByte(int timeoutMs = -1);
    void refresh(bool final = false);
    std::string suggestion() const;
    std::string highlight();
    bool isCommand(const std::string& word);
    void insert(const std::string& s);
    void cut(size_t from, size_t to);
    size_t prevChar(size_t i) const;
    size_t nextChar(size_t i) const;
    size_t prevWord(size_t i) const;
    size_t nextWord(size_t i) const;
    void history(int direction);
    bool vertical(int direction);
    int search();
    void complete(bool listAll);
    void escape();
};

std::string buildPrompt(Shell& sh);

}
