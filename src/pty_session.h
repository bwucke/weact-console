#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <sys/types.h>

struct PtyOptions {
    int columns = 26;
    int rows = 8;
    std::string user;
    std::string command;
    bool runCommand = false;
    bool login = false;
};

class PtySession {
public:
    explicit PtySession(const PtyOptions& options);
    ~PtySession();

    PtySession(const PtySession&) = delete;
    PtySession& operator=(const PtySession&) = delete;

    int fd() const;
    pid_t childPid() const;
    ssize_t readSome(uint8_t* buffer, std::size_t capacity);
    ssize_t writeSome(const uint8_t* buffer, std::size_t length);
    bool childExited(int* status = nullptr);
    void terminate();

private:
    int masterFd_ = -1;
    pid_t childPid_ = -1;
    bool childReaped_ = false;
    bool terminationStarted_ = false;
    int childStatus_ = 0;
};
