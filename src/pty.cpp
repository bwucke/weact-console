#include "pty_session.h"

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
#include <sys/syscall.h>
#include <limits.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <pty.h>
#include <security/pam_appl.h>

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


void closeInheritedDescriptors()
{
#ifdef SYS_close_range
    if (syscall(SYS_close_range, 3U, UINT_MAX, 0U) == 0) {
        return;
    }
#endif
    long maximum = sysconf(_SC_OPEN_MAX);
    if (maximum < 0) {
        maximum = 1024;
    }
    for (int fd = 3; fd < maximum; ++fd) {
        close(fd);
    }
}

void setNonBlocking(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        throw std::runtime_error("Cannot set PTY master to non-blocking mode");
    }
}


int pamConversation(int count, const pam_message** messages,
                    pam_response** responses, void*)
{
    if (count <= 0) {
        return PAM_CONV_ERR;
    }
    auto* result = static_cast<pam_response*>(std::calloc(static_cast<std::size_t>(count), sizeof(pam_response)));
    if (result == nullptr) {
        return PAM_BUF_ERR;
    }
    for (int index = 0; index < count; ++index) {
        const pam_message* message = messages[index];
        if (message == nullptr) {
            std::free(result);
            return PAM_CONV_ERR;
        }
        if (message->msg_style == PAM_TEXT_INFO || message->msg_style == PAM_ERROR_MSG) {
            const char* text = message->msg == nullptr ? "" : message->msg;
            writeMessage(STDOUT_FILENO, text, std::strlen(text));
            writeMessage(STDOUT_FILENO, "\r\n", 2);
            continue;
        }
        if (message->msg_style != PAM_PROMPT_ECHO_ON && message->msg_style != PAM_PROMPT_ECHO_OFF) {
            std::free(result);
            return PAM_CONV_ERR;
        }
        if (message->msg != nullptr) {
            writeMessage(STDOUT_FILENO, message->msg, std::strlen(message->msg));
        }
        termios original{};
        bool changed = false;
        if (message->msg_style == PAM_PROMPT_ECHO_OFF) {
            if (tcgetattr(STDIN_FILENO, &original) < 0) {
                for (int j = 0; j < count; ++j) {
                    std::free(result[j].resp);
                }
                std::free(result);
                return PAM_CONV_ERR;
            }
            termios hidden = original;
            hidden.c_lflag &= static_cast<tcflag_t>(~ECHO);
            if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &hidden) < 0) {
                for (int j = 0; j < count; ++j) {
                    std::free(result[j].resp);
                }
                std::free(result);
                return PAM_CONV_ERR;
            }
            changed = true;
        }
        std::string input;
        char character = 0;
        while (true) {
            ssize_t got = read(STDIN_FILENO, &character, 1);
            if (got < 0 && errno == EINTR) {
                continue;
            }
            if (got <= 0 || character == '\n' || character == '\r') {
                break;
            }
            if (character == 0x7f || character == '\b') {
                if (!input.empty()) {
                    input.pop_back();
                }
                continue;
            }
            if (input.size() < 1024) {
                input.push_back(character);
            }
        }
        if (changed) {
            tcsetattr(STDIN_FILENO, TCSAFLUSH, &original);
            writeMessage(STDOUT_FILENO, "\r\n", 2);
        }
        result[index].resp = ::strdup(input.c_str());
        result[index].resp_retcode = 0;
        if (result[index].resp == nullptr) {
            for (int j = 0; j < count; ++j) {
                std::free(result[j].resp);
            }
            std::free(result);
            return PAM_BUF_ERR;
        }
    }
    *responses = result;
    return PAM_SUCCESS;
}

enum class PamLoginResult {
    Success,
    Retry,
    Fatal
};

PamLoginResult authenticateWithPam(passwd& account, pam_handle_t*& handle)
{
    const pam_conv conversation = {pamConversation, nullptr};
    int status = pam_start("weact-console", nullptr, &conversation, &handle);
    if (status != PAM_SUCCESS || handle == nullptr) {
        handle = nullptr;
        return PamLoginResult::Fatal;
    }

    status = pam_set_item(handle, PAM_TTY, "weact-console");
    if (status != PAM_SUCCESS) {
        pam_end(handle, status);
        handle = nullptr;
        return PamLoginResult::Fatal;
    }

    status = pam_authenticate(handle, 0);
    if (status != PAM_SUCCESS) {
        pam_end(handle, status);
        handle = nullptr;
        if (status == PAM_AUTH_ERR || status == PAM_USER_UNKNOWN) {
            return PamLoginResult::Retry;
        }
        return PamLoginResult::Fatal;
    }

    status = pam_acct_mgmt(handle, 0);
    if (status != PAM_SUCCESS) {
        pam_end(handle, status);
        handle = nullptr;
        return PamLoginResult::Fatal;
    }

    const char* username = nullptr;
    if (pam_get_item(handle, PAM_USER, reinterpret_cast<const void**>(&username)) != PAM_SUCCESS ||
        username == nullptr) {
        pam_end(handle, PAM_SYSTEM_ERR);
        handle = nullptr;
        return PamLoginResult::Fatal;
    }

    passwd* found = getpwnam(username);
    if (found == nullptr) {
        pam_end(handle, PAM_USER_UNKNOWN);
        handle = nullptr;
        return PamLoginResult::Fatal;
    }
    account = *found;

    status = pam_setcred(handle, PAM_ESTABLISH_CRED);
    if (status != PAM_SUCCESS) {
        pam_end(handle, status);
        handle = nullptr;
        return PamLoginResult::Fatal;
    }

    status = pam_open_session(handle, 0);
    if (status != PAM_SUCCESS) {
        pam_setcred(handle, PAM_DELETE_CRED);
        pam_end(handle, status);
        handle = nullptr;
        return PamLoginResult::Fatal;
    }

    return PamLoginResult::Success;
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
        closeInheritedDescriptors();

        pam_handle_t* pamHandle = nullptr;
        if (options.login) {
            if (geteuid() != 0) {
                const char message[] = "weact-console: --login requires root privileges\r\n";
                writeMessage(STDERR_FILENO, message, sizeof(message) - 1);
                _exit(1);
            }

            while (true) {
                const PamLoginResult result = authenticateWithPam(accountStorage, pamHandle);
                if (result == PamLoginResult::Success) {
                    break;
                }
                if (result == PamLoginResult::Fatal) {
                    const char message[] = "weact-console: PAM login unavailable\r\n";
                    writeMessage(STDERR_FILENO, message, sizeof(message) - 1);
                    _exit(1);
                }
                const char message[] = "Login incorrect.\r\n";
                writeMessage(STDOUT_FILENO, message, sizeof(message) - 1);
            }
            account = &accountStorage;
        }

        if (account != nullptr && !options.login) {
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

        if (options.login) {
            pid_t shellPid = fork();
            if (shellPid < 0) {
                _exit(127);
            }
            if (shellPid == 0) {
                if (initgroups(accountStorage.pw_name, accountStorage.pw_gid) < 0 ||
                    setgid(accountStorage.pw_gid) < 0 || setuid(accountStorage.pw_uid) < 0) {
                    _exit(126);
                }
                setenv("HOME", accountStorage.pw_dir, 1);
                setenv("USER", accountStorage.pw_name, 1);
                setenv("LOGNAME", accountStorage.pw_name, 1);
                if (options.runCommand) {
                    execl(shell.c_str(), argv0.c_str(), "-c", options.command.c_str(), static_cast<char*>(nullptr));
                } else {
                    execl(shell.c_str(), argv0.c_str(), "-i", static_cast<char*>(nullptr));
                }
                _exit(127);
            }
            int shellStatus = 0;
            while (waitpid(shellPid, &shellStatus, 0) < 0 && errno == EINTR) {}
            pam_close_session(pamHandle, 0);
            pam_setcred(pamHandle, PAM_DELETE_CRED);
            pam_end(pamHandle, PAM_SUCCESS);
            _exit(WIFEXITED(shellStatus) ? WEXITSTATUS(shellStatus) : 128 + WTERMSIG(shellStatus));
        }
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
