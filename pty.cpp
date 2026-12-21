#include "pty.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <pty.h>

namespace {

static void writeMessage(int fd, const char* message, size_t length)
{
    while (length > 0) {
        ssize_t written = write(fd, message, length);

        if (written > 0) {
            message += written;
            length -= static_cast<size_t>(written);
        } else if (written < 0 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
}

void setCloseOnExec(int fd)
{
    int flags = fcntl(fd, F_GETFD);
    if (flags >= 0) {
        fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    }
}

void setNonBlocking(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        throw std::runtime_error("Cannot set PTY master to non-blocking mode");
    }
}

std::string selectedShell(const passwd* account)
{
    if (account != nullptr && account->pw_shell != nullptr && account->pw_shell[0] == '/') {
        return account->pw_shell;
    }
    const char* configured = std::getenv("SHELL");
    if (configured != nullptr && configured[0] == '/') {
        return configured;
    }
    if (::access("/bin/bash", X_OK) == 0) {
        return "/bin/bash";
    }
    return "/bin/sh";
}
}

PtySession::PtySession(const PtyOptions& options)
{
    passwd accountStorage{};
    passwd* account = nullptr;
    if (!options.user.empty()) {
        account = getpwnam(options.user.c_str());
        if (account == nullptr) {
            throw std::runtime_error("Unknown user: " + options.user);
        }
        accountStorage = *account;
    }

    int slaveFd = -1;
    winsize windowSize{};
    windowSize.ws_col = static_cast<unsigned short>(options.columns);
    windowSize.ws_row = static_cast<unsigned short>(options.rows);

    if (openpty(&masterFd_, &slaveFd, nullptr, nullptr, &windowSize) < 0) {
        throw std::runtime_error(std::string("openpty() failed: ") + std::strerror(errno));
    }

    termios slaveSettings{};
    if (tcgetattr(slaveFd, &slaveSettings) < 0) {
        int savedError = errno;
        close(masterFd_);
        close(slaveFd);
        masterFd_ = -1;
        throw std::runtime_error(std::string("Cannot read initial PTY settings: ") + std::strerror(savedError));
    }
    slaveSettings.c_oflag |= OPOST | ONLCR;
    if (tcsetattr(slaveFd, TCSANOW, &slaveSettings) < 0) {
        int savedError = errno;
        close(masterFd_);
        close(slaveFd);
        masterFd_ = -1;
        throw std::runtime_error(std::string("Cannot set PTY output processing: ") + std::strerror(savedError));
    }

    setCloseOnExec(masterFd_);
    setCloseOnExec(slaveFd);

    if (account != nullptr) {
        if (fchown(slaveFd, accountStorage.pw_uid, accountStorage.pw_gid) < 0 ||
            fchmod(slaveFd, S_IRUSR | S_IWUSR | S_IWGRP) < 0) {
            int savedError = errno;
            close(masterFd_);
            close(slaveFd);
            masterFd_ = -1;
            throw std::runtime_error(std::string("Cannot set PTY ownership: ") + std::strerror(savedError));
        }
    }

    try {
        setNonBlocking(masterFd_);
    } catch (...) {
        close(masterFd_);
        close(slaveFd);
        masterFd_ = -1;
        throw;
    }

    childPid_ = fork();
    if (childPid_ < 0) {
        int savedError = errno;
        close(masterFd_);
        close(slaveFd);
        masterFd_ = -1;
        throw std::runtime_error(std::string("fork() failed: ") + std::strerror(savedError));
    }

    if (childPid_ == 0) {
        close(masterFd_);
        if (setsid() < 0 || ioctl(slaveFd, TIOCSCTTY, 0) < 0) {
            _exit(126);
        }
        if (dup2(slaveFd, STDIN_FILENO) < 0 || dup2(slaveFd, STDOUT_FILENO) < 0 ||
            dup2(slaveFd, STDERR_FILENO) < 0) {
            _exit(126);
        }
        if (slaveFd > STDERR_FILENO) {
            close(slaveFd);
        }

        if (account != nullptr) {
            if (initgroups(accountStorage.pw_name, accountStorage.pw_gid) < 0 ||
                setgid(accountStorage.pw_gid) < 0 || setuid(accountStorage.pw_uid) < 0) {
                const char message[] = "weact-console: privilege drop failed\r\n";
                writeMessage(STDERR_FILENO, message, sizeof(message) - 1);
                _exit(126);
            }
            setenv("HOME", accountStorage.pw_dir, 1);
            setenv("USER", accountStorage.pw_name, 1);
            setenv("LOGNAME", accountStorage.pw_name, 1);
        }

        const std::string shell = selectedShell(account == nullptr ? nullptr : &accountStorage);
        const std::string baseName = shell.substr(shell.find_last_of('/') == std::string::npos
                                                      ? 0 : shell.find_last_of('/') + 1);
        const std::string argv0 = options.runCommand ? baseName : "-" + baseName;
        const char* home = std::getenv("HOME");
        if (home != nullptr && home[0] != '\0' && chdir(home) < 0) {
            const char message[] = "weact-console: cannot enter the user's home directory\r\n";
            writeMessage(STDERR_FILENO, message, sizeof(message) - 1);
            _exit(126);
        }
        setenv("SHELL", shell.c_str(), 1);
        setenv("TERM", "xterm", 1);
        setenv("COLUMNS", std::to_string(options.columns).c_str(), 1);
        setenv("LINES", std::to_string(options.rows).c_str(), 1);
        setenv("WEACT_CONSOLE", "1", 1);

        if (options.runCommand) {
            execl(shell.c_str(), argv0.c_str(), "-c", options.command.c_str(), static_cast<char*>(nullptr));
        } else {
            execl(shell.c_str(), argv0.c_str(), "-i", static_cast<char*>(nullptr));
        }
        const char message[] = "weact-console: cannot execute user shell\r\n";
        writeMessage(STDERR_FILENO, message, sizeof(message) - 1);
        _exit(127);
    }

    close(slaveFd);
}

PtySession::~PtySession()
{
    terminate();
    if (masterFd_ >= 0) {
        close(masterFd_);
    }
}

int PtySession::fd() const { return masterFd_; }
pid_t PtySession::childPid() const { return childPid_; }

ssize_t PtySession::readSome(uint8_t* buffer, std::size_t capacity)
{
    ssize_t count = read(masterFd_, buffer, capacity);
    if (count < 0 && errno == EIO) {
        return 0;
    }
    return count;
}

ssize_t PtySession::writeSome(const uint8_t* buffer, std::size_t length)
{
    return write(masterFd_, buffer, length);
}

bool PtySession::childExited(int* status)
{
    if (childReaped_) {
        if (status != nullptr) { *status = childStatus_; }
        return true;
    }
    if (childPid_ <= 0) { return true; }
    int result = 0;
    pid_t waited = waitpid(childPid_, &result, WNOHANG);
    if (waited == childPid_ || (waited < 0 && errno == ECHILD)) {
        childReaped_ = true;
        childStatus_ = result;
        if (status != nullptr) { *status = childStatus_; }
        return true;
    }
    return false;
}

void PtySession::terminate()
{
    if (childPid_ <= 0 || childReaped_ || terminationStarted_) { return; }
    terminationStarted_ = true;
    kill(-childPid_, SIGTERM);
    for (int attempt = 0; attempt < 20; ++attempt) {
        if (childExited()) { return; }
        usleep(50000);
    }
    kill(-childPid_, SIGKILL);
    while (!childExited()) { usleep(10000); }
}
