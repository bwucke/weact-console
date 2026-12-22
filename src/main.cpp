#include "keyboard.h"
#include "lcd.h"
#include "pty_session.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cctype>
#include <deque>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
#include <limits>

#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include <libudev.h>

namespace {
constexpr uint16_t UsbVendorId = 0x1A86;
constexpr uint16_t UsbProductId = 0xFE0C;
volatile std::sig_atomic_t stopRequested = 0;

void handleSignal(int)
{
    stopRequested = 1;
}

class SerialPort {
public:
    explicit SerialPort(const std::string& path) : path_(path)
    {
        fd_ = ::open(path.c_str(), O_RDWR | O_NOCTTY | O_CLOEXEC);
        if (fd_ < 0) {
            throw std::runtime_error("Cannot open display device " + path + ": " + std::strerror(errno));
        }

        try {
            configure();
        } catch (...) {
            ::close(fd_);
            fd_ = -1;
            throw;
        }
    }

    ~SerialPort()
    {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }

    SerialPort(const SerialPort&) = delete;
    SerialPort& operator=(const SerialPort&) = delete;

    int fd() const
    {
        return fd_;
    }

    enum class Presence {
        Present,
        Gone,
        Uncertain
    };

    Presence checkPresence() const
    {
        struct stat descriptorStatus{};
        struct stat pathStatus{};
        if (::fstat(fd_, &descriptorStatus) < 0) {
            return (errno == EINTR) ? Presence::Uncertain : Presence::Gone;
        }
        if (::stat(path_.c_str(), &pathStatus) < 0) {
            if (errno == EINTR) {
                return Presence::Uncertain;
            }
            return Presence::Gone;
        }
        if (!S_ISCHR(pathStatus.st_mode) || pathStatus.st_rdev != descriptorStatus.st_rdev) {
            return Presence::Gone;
        }

        termios current{};
        if (::tcgetattr(fd_, &current) == 0) {
            return Presence::Present;
        }
        if (errno == EINTR) {
            return Presence::Uncertain;
        }
        if (errno == EIO || errno == ENODEV || errno == ENXIO || errno == EBADF) {
            return Presence::Gone;
        }
        return Presence::Uncertain;
    }

private:
    std::string path_;
    int fd_ = -1;

    void configure()
    {
        termios tty{};
        if (tcgetattr(fd_, &tty) != 0) {
            throw std::runtime_error(std::string("tcgetattr() failed: ") + std::strerror(errno));
        }

        cfmakeraw(&tty);
        cfsetispeed(&tty, B115200);
        cfsetospeed(&tty, B115200);
        tty.c_cflag |= CLOCAL | CREAD;
        tty.c_cflag &= ~CSTOPB;
        tty.c_cflag &= ~PARENB;
        tty.c_cflag &= ~CSIZE;
        tty.c_cflag |= CS8;
#ifdef CRTSCTS
        tty.c_cflag |= CRTSCTS;
#endif
        tty.c_cc[VMIN] = 0;
        tty.c_cc[VTIME] = 10;

        if (tcsetattr(fd_, TCSANOW, &tty) != 0) {
            throw std::runtime_error(std::string("tcsetattr() failed: ") + std::strerror(errno));
        }
        tcflush(fd_, TCIOFLUSH);
    }
};

std::string findDisplayDevice(const std::string& requestedPath = "")
{
    struct udev* udev = udev_new();
    if (udev == nullptr) {
        throw std::runtime_error("udev_new() failed");
    }

    struct udev_enumerate* enumerate = udev_enumerate_new(udev);
    if (enumerate == nullptr) {
        udev_unref(udev);
        throw std::runtime_error("udev_enumerate_new() failed");
    }

    std::string result;
    udev_enumerate_add_match_subsystem(enumerate, "tty");
    if (udev_enumerate_scan_devices(enumerate) < 0) {
        udev_enumerate_unref(enumerate);
        udev_unref(udev);
        throw std::runtime_error("udev_enumerate_scan_devices() failed for tty devices");
    }

    struct udev_list_entry* entry = nullptr;
    udev_list_entry_foreach(entry, udev_enumerate_get_list_entry(enumerate)) {
        const char* syspath = udev_list_entry_get_name(entry);
        if (syspath == nullptr) {
            continue;
        }

        struct udev_device* tty = udev_device_new_from_syspath(udev, syspath);
        if (tty == nullptr) {
            continue;
        }

        struct udev_device* usb = udev_device_get_parent_with_subsystem_devtype(
            tty, "usb", "usb_device");
        if (usb != nullptr) {
            const char* vendorText = udev_device_get_sysattr_value(usb, "idVendor");
            const char* productText = udev_device_get_sysattr_value(usb, "idProduct");
            if (vendorText != nullptr && productText != nullptr) {
                unsigned int vendor = 0;
                unsigned int product = 0;
                std::sscanf(vendorText, "%x", &vendor);
                std::sscanf(productText, "%x", &product);
                if (vendor == UsbVendorId && product == UsbProductId) {
                    const char* devnode = udev_device_get_devnode(tty);
                    if (devnode != nullptr) {
                        std::string candidate = devnode;
                        if (requestedPath.empty() || requestedPath == candidate) {
                            result = candidate;
                        }
                    }
                }
            }
        }

        udev_device_unref(tty);
        if (!result.empty()) {
            break;
        }
    }

    udev_enumerate_unref(enumerate);
    udev_unref(udev);
    return result;
}

struct Options {
    std::string device;
    std::string user;
    std::string command;
    std::string issue;
    bool runCommand = false;
    bool login = false;
    bool rotate = false;
    int fontSize = 10;
    int brightness = 35;
    std::size_t scrollback = 512;
    uint32_t foreground = 0x00FF00;
    uint32_t background = 0x000000;
    bool keyboardAutoDetect = true;
    std::vector<std::string> keyboardPaths;
    std::set<std::string> specified;
};

void printUsage(const char* program)
{
    std::cout << "WeAct Console - a tiny Linux terminal for the WeAct FS V1 USB display\n\n"
              << "Usage: " << program << " [options]\n\n"
              << "Options:\n"
              << "  --config PATH        Read additional options from PATH (recursive includes allowed)\n"
              << "  --user USER          Run the shell/command as USER\n"
              << "  --login              Authenticate a user with PAM before starting a shell\n"
              << "  --issue TEXT         Startup message; use \\n for line breaks, empty text disables it\n"
              << "  -c COMMAND           Run COMMAND using USER's shell instead of an interactive shell\n"
              << "  --rotate              Rotate output by 180 degrees\n"
              << "  --fontsize PIXELS    Font pixel height (5..24, default: 10)\n"
              << "  --brightness LEVEL   Display brightness (0..100, default: 35)\n"
              << "  --scrollback LINES   Number of saved lines (default: 512)\n"
              << "  --fg RRGGBB          Foreground colour (default: 00FF00)\n"
              << "  --bg RRGGBB          Background colour (default: 000000)\n"
              << "  --device PATH        Explicit tty path; USB VID:PID is still verified\n"
              << "  --keyboard PATH      Grab this keyboard; repeat for more devices (PATH or =PATH)\n"

              << "  --keyboard=none      Do not capture any keyboard\n"
              << "  -h, --help           Show this help\n"
              << "  --version            Show version\n\n"
              << "Keyboard: Shift+PgUp/PgDn scrolls; Ctrl+Home/End jumps to oldest/live output.\n"
              << "Ctrl+Shift+End releases all grabbed keyboards without stopping the console.\n"
              << "Unplug the display to stop the console.\n";
}

uint32_t parseColor(const std::string& value, const std::string& option)
{
    std::string digits = value;
    if (!digits.empty() && digits[0] == '#') { digits.erase(digits.begin()); }
    if (digits.size() != 6) {
        throw std::runtime_error(option + " expects a six-digit RRGGBB colour");
    }
    char* end = nullptr;
    errno = 0;
    unsigned long parsed = std::strtoul(digits.c_str(), &end, 16);
    if (errno != 0 || end == nullptr || *end != '\0' || parsed > 0xFFFFFFUL) {
        throw std::runtime_error("Invalid colour for " + option + ": " + value);
    }
    return static_cast<uint32_t>(parsed);
}

int parseInteger(const std::string& value, const std::string& option, int minimum, int maximum)
{
    char* end = nullptr;
    errno = 0;
    long parsed = std::strtol(value.c_str(), &end, 10);
    if (errno != 0 || end == nullptr || *end != '\0' || parsed < minimum || parsed > maximum) {
        throw std::runtime_error("Invalid value for " + option + ": " + value);
    }
    return static_cast<int>(parsed);
}

std::vector<std::string> readConfigArguments(const std::string& path)
{
    errno = 0;
    std::ifstream input(path);
    if (!input.is_open()) {
        std::cerr << "Warning: cannot read config file " << path << ": "
                  << std::strerror(errno == 0 ? ENOENT : errno) << '\n';
        return {};
    }

    std::string contents;
    std::string line;
    while (std::getline(input, line)) {
        const std::size_t comment = line.find('#');
        if (comment != std::string::npos) {
            line.erase(comment);
        }
        contents += line;
        contents.push_back(' ');
    }
    if (input.bad()) {
        throw std::runtime_error("Error while reading config file: " + path);
    }

    std::vector<std::string> arguments;
    std::string current;
    bool singleQuoted = false;
    bool doubleQuoted = false;
    bool escaped = false;
    bool tokenStarted = false;

    for (char character : contents) {
        if (escaped) {
            if (character == 'n') {
                current.push_back('\\');
            }
            current.push_back(character);
            tokenStarted = true;
            escaped = false;
            continue;
        }
        if (character == '\\' && !singleQuoted) {
            escaped = true;
            tokenStarted = true;
            continue;
        }
        if (character == '\'' && !doubleQuoted) {
            singleQuoted = !singleQuoted;
            tokenStarted = true;
            continue;
        }
        if (character == '"' && !singleQuoted) {
            doubleQuoted = !doubleQuoted;
            tokenStarted = true;
            continue;
        }
        if (std::isspace(static_cast<unsigned char>(character)) && !singleQuoted && !doubleQuoted) {
            if (tokenStarted) {
                arguments.push_back(current);
                current.clear();
                tokenStarted = false;
            }
            continue;
        }
        current.push_back(character);
        tokenStarted = true;
    }

    if (escaped || singleQuoted || doubleQuoted) {
        throw std::runtime_error("Unterminated escape or quote in config file: " + path);
    }
    if (tokenStarted) {
        arguments.push_back(current);
    }
    return arguments;
}

void mergeOptions(Options& destination, const Options& source)
{
    for (const std::string& name : source.specified) {
        if (name == "device") {
            destination.device = source.device;
        } else if (name == "user") {
            destination.user = source.user;
        } else if (name == "login") {
            destination.login = source.login;
        } else if (name == "issue") {
            destination.issue = source.issue;
        } else if (name == "command") {
            destination.command = source.command;
            destination.runCommand = source.runCommand;
        } else if (name == "rotate") {
            destination.rotate = source.rotate;
        } else if (name == "fontsize") {
            destination.fontSize = source.fontSize;
        } else if (name == "brightness") {
            destination.brightness = source.brightness;
        } else if (name == "scrollback") {
            destination.scrollback = source.scrollback;
        } else if (name == "fg") {
            destination.foreground = source.foreground;
        } else if (name == "bg") {
            destination.background = source.background;
        } else if (name == "keyboard") {
            destination.keyboardAutoDetect = source.keyboardAutoDetect;
            destination.keyboardPaths = source.keyboardPaths;
        }
        destination.specified.insert(name);
    }
}

Options parseOptions(int argc, char** argv)
{
    Options options;
    bool keyboardSeenAtThisLevel = false;
    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        auto value = [&]() -> std::string {
            if (index + 1 >= argc) {
                throw std::runtime_error("Missing value for " + argument);
            }
            return argv[++index];
        };
        if (argument == "--help" || argument == "-h") {
            printUsage(argv[0]);
            std::exit(0);
        } else if (argument == "--version") {
            std::cout << "weact-console 1.3.2\n";
            std::exit(0);
        } else if (argument == "--config" || argument.rfind("--config=", 0) == 0) {
            std::string configPath = argument == "--config" ? value() : argument.substr(9);
            std::vector<std::string> configArguments = readConfigArguments(configPath);
            std::vector<char*> configArgv;
            configArgv.reserve(configArguments.size() + 1);
            configArgv.push_back(argv[0]);
            for (std::string& configArgument : configArguments) {
                configArgv.push_back(configArgument.data());
            }
            Options included = parseOptions(static_cast<int>(configArgv.size()), configArgv.data());
            mergeOptions(options, included);
        } else if (argument == "--device") {
            options.device = value();
            options.specified.insert("device");
        } else if (argument == "--user") {
            options.user = value();
            options.specified.insert("user");
        } else if (argument == "--login") {
            options.login = true;
            options.specified.insert("login");
        } else if (argument == "--issue") {
            options.issue = value();
            options.specified.insert("issue");
        } else if (argument == "-c") {
            options.command = value();
            options.runCommand = true;
            options.specified.insert("command");
        } else if (argument == "--rotate") {
            options.rotate = true;
            options.specified.insert("rotate");
        } else if (argument == "--fontsize") {
            options.fontSize = parseInteger(value(), argument, 5, 24);
            options.specified.insert("fontsize");
        } else if (argument == "--brightness") {
            options.brightness = parseInteger(value(), argument, 0, 100);
            options.specified.insert("brightness");
        } else if (argument == "--scrollback") {
            options.scrollback = static_cast<std::size_t>(parseInteger(value(), argument, 0, 100000));
            options.specified.insert("scrollback");
        } else if (argument == "--fg") {
            options.foreground = parseColor(value(), argument);
            options.specified.insert("fg");
        } else if (argument == "--bg") {
            options.background = parseColor(value(), argument);
            options.specified.insert("bg");
        } else if (argument == "--keyboard" || argument.rfind("--keyboard=", 0) == 0) {
            const std::string keyboard = argument == "--keyboard" ? value() : argument.substr(11);
            if (!keyboardSeenAtThisLevel) {
                keyboardSeenAtThisLevel = true;
                options.keyboardPaths.clear();
                options.keyboardAutoDetect = false;
            }
            if (keyboard == "none") {
                options.keyboardAutoDetect = false;
                options.keyboardPaths.clear();
            } else {
                if (keyboard.empty()) {
                    throw std::runtime_error("--keyboard requires a path or 'none'");
                }
                options.keyboardAutoDetect = false;
                options.keyboardPaths.push_back(keyboard);
            }
            options.specified.insert("keyboard");
        } else {
            throw std::runtime_error("Unknown option: " + argument);
        }
    }
    return options;
}

struct PollEntry {
    enum class Type {
        Pty,
        Keyboard,
        Udev,
        Display
    };
    Type type;
    int fd;
};
}

int main(int argc, char** argv)
{
    try {
        struct sigaction action{};
        action.sa_handler = handleSignal;
        sigemptyset(&action.sa_mask);
        action.sa_flags = 0;
        sigaction(SIGTERM, &action, nullptr);
        sigaction(SIGINT, &action, nullptr);
        sigaction(SIGHUP, &action, nullptr);

        Options options = parseOptions(argc, argv);
        if (options.login && !options.user.empty()) {
            throw std::runtime_error("--login and --user cannot be used together");
        }
        if (options.login && options.runCommand) {
            throw std::runtime_error("--login cannot be combined with -c");
        }
        std::string displayDevice = findDisplayDevice(options.device);
        if (displayDevice.empty()) {
            std::cerr << "WeAct FS V1 display (USB VID:PID 1a86:fe0c) not found. Not starting console.\n";
            return 1;
        }

        std::cout << "Using display: " << displayDevice << '\n';
        SerialPort serial(displayDevice);
        LcdOptions lcdOptions;
        lcdOptions.fontSize = options.fontSize;
        lcdOptions.brightness = options.brightness;
        lcdOptions.scrollback = options.scrollback;
        lcdOptions.foreground = options.foreground;
        lcdOptions.background = options.background;
        lcdOptions.rotate = options.rotate;
        Lcd lcd(serial.fd(), lcdOptions);
        lcd.initialize();
        std::string issue = options.issue;
        if (!options.specified.count("issue")) {
            issue = "Shift+PgUp/PgDn - scroll\nCtrl+Home/End - skip\nCtrl+Shift+End - unlock\n";
        }
        std::string renderedIssue;
        renderedIssue.reserve(issue.size() + 8);
        for (std::size_t index = 0; index < issue.size(); ++index) {
            if (issue[index] == '\\' && index + 1 < issue.size() && issue[index + 1] == 'n') {
                renderedIssue.append("\r\n");
                ++index;
            } else if (issue[index] == '\n') {
                if (index == 0 || issue[index - 1] != '\r') {
                    renderedIssue.push_back('\r');
                }
                renderedIssue.push_back('\n');
            } else {
                renderedIssue.push_back(issue[index]);
            }
        }
        lcd.showStartupMessage(renderedIssue);

        std::unique_ptr<KeyboardManager> keyboards;
        if (options.keyboardAutoDetect || !options.keyboardPaths.empty()) {
            keyboards = std::make_unique<KeyboardManager>(
                lcd.rows(), options.keyboardAutoDetect, options.keyboardPaths);
        } else {
            std::cout << "Keyboard capture disabled.\n";
        }

        PtyOptions ptyOptions;
        ptyOptions.columns = lcd.columns();
        ptyOptions.rows = lcd.rows();
        ptyOptions.user = options.user;
        ptyOptions.login = options.login;
        ptyOptions.command = options.command;
        ptyOptions.runCommand = options.runCommand;
        PtySession pty(ptyOptions);
        std::cout << "Console started: " << lcd.columns() << 'x' << lcd.rows()
                  << " characters.\n";

        std::deque<uint8_t> pendingInput;
        std::vector<uint8_t> outputBuffer(4096);
        bool ptyClosed = false;
        bool displayDisconnected = false;
        auto nextDisplayProbe = std::chrono::steady_clock::now();
        std::optional<std::chrono::steady_clock::time_point> uncertainDisplaySince;

        while (stopRequested == 0 && !ptyClosed) {
            std::vector<pollfd> pollFds;
            std::vector<PollEntry> entries;

            short ptyEvents = POLLIN | POLLERR | POLLHUP;
            if (!pendingInput.empty()) {
                ptyEvents |= POLLOUT;
            }
            pollFds.push_back({pty.fd(), ptyEvents, 0});
            entries.push_back({PollEntry::Type::Pty, pty.fd()});

            pollFds.push_back({serial.fd(), POLLERR | POLLHUP | POLLNVAL, 0});
            entries.push_back({PollEntry::Type::Display, serial.fd()});

            if (keyboards) {
                int monitorFd = keyboards->monitorFd();
                if (monitorFd >= 0) {
                    pollFds.push_back({monitorFd, POLLIN, 0});
                    entries.push_back({PollEntry::Type::Udev, monitorFd});
                }

                for (int fd : keyboards->deviceFds()) {
                    pollFds.push_back({fd, POLLIN | POLLERR | POLLHUP, 0});
                    entries.push_back({PollEntry::Type::Keyboard, fd});
                }
            }

            int pollResult = ::poll(pollFds.data(), pollFds.size(), 100);
            if (pollResult < 0) {
                if (errno == EINTR) {
                    continue;
                }
                throw std::runtime_error(std::string("poll() failed: ") + std::strerror(errno));
            }

            for (std::size_t index = 0; index < pollFds.size(); ++index) {
                if (pollFds[index].revents == 0) {
                    continue;
                }

                const PollEntry& entry = entries[index];
                if (entry.type == PollEntry::Type::Pty) {
                    if ((pollFds[index].revents & POLLIN) != 0) {
                        while (true) {
                            ssize_t count = pty.readSome(outputBuffer.data(), outputBuffer.size());
                            if (count > 0) {
                                lcd.feed(outputBuffer.data(), static_cast<std::size_t>(count));
                                continue;
                            }
                            if (count == 0) {
                                ptyClosed = true;
                                break;
                            }
                            if (errno == EINTR) {
                                continue;
                            }
                            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                                break;
                            }
                            ptyClosed = true;
                            break;
                        }
                    }

                    if (!pendingInput.empty() && (pollFds[index].revents & POLLOUT) != 0) {
                        std::vector<uint8_t> contiguous;
                        contiguous.reserve(std::min<std::size_t>(pendingInput.size(), 4096));
                        std::size_t limit = std::min<std::size_t>(pendingInput.size(), 4096);
                        auto iterator = pendingInput.begin();
                        for (std::size_t count = 0; count < limit; ++count, ++iterator) {
                            contiguous.push_back(*iterator);
                        }
                        ssize_t written = pty.writeSome(contiguous.data(), contiguous.size());
                        if (written > 0) {
                            for (ssize_t count = 0; count < written; ++count) {
                                pendingInput.pop_front();
                            }
                        } else if (written < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
                            ptyClosed = true;
                        }
                    }

                    if ((pollFds[index].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                        ptyClosed = true;
                    }
                } else if (entry.type == PollEntry::Type::Keyboard && keyboards) {
                    const auto byteCallback = [&pendingInput](const std::vector<uint8_t>& bytes) {
                        pendingInput.insert(pendingInput.end(), bytes.begin(), bytes.end());
                    };
                    const auto scrollCallback = [&lcd](int amount) {
                        lcd.scroll(amount);
                    };
                    const auto bottomCallback = [&lcd]() {
                        lcd.scrollToBottom();
                    };
                    const auto topCallback = [&lcd]() {
                        lcd.scrollToTop();
                    };
                    const auto releaseCallback = [&keyboards]() {
                        keyboards->releaseAll();
                        std::cout << "Keyboard capture released by Ctrl+Shift+End.\n";
                    };

                    if ((pollFds[index].revents & POLLIN) != 0) {
                        keyboards->handleDevice(entry.fd, byteCallback, scrollCallback,
                                                bottomCallback, topCallback, releaseCallback);
                    }
                    if (keyboards->captureEnabled() &&
                        (pollFds[index].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                        keyboards->handleDevice(entry.fd, [](const std::vector<uint8_t>&) {},
                                                [](int) {}, []() {}, []() {}, []() {});
                    }
                } else if (entry.type == PollEntry::Type::Udev && keyboards) {
                    keyboards->handleMonitor();
                } else if (entry.type == PollEntry::Type::Display) {
                    if ((pollFds[index].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                        displayDisconnected = true;
                        ptyClosed = true;
                    }
                }
                if (displayDisconnected) {
                    break;
                }
            }

            const auto now = std::chrono::steady_clock::now();
            if (!displayDisconnected && now >= nextDisplayProbe) {
                nextDisplayProbe = now + std::chrono::seconds(1);
                const SerialPort::Presence presence = serial.checkPresence();
                if (presence == SerialPort::Presence::Gone) {
                    displayDisconnected = true;
                    ptyClosed = true;
                } else if (presence == SerialPort::Presence::Uncertain) {
                    if (!uncertainDisplaySince.has_value()) {
                        uncertainDisplaySince = now;
                    } else if (now - *uncertainDisplaySince >= std::chrono::seconds(5)) {
                        displayDisconnected = true;
                        ptyClosed = true;
                    }
                } else {
                    uncertainDisplaySince.reset();
                }
            }

            int childStatus = 0;
            if (!ptyClosed && pty.childExited(&childStatus)) {
                ptyClosed = true;
            }

            if (!displayDisconnected && lcd.isDirty()) {
                lcd.flush();
            }
        }

        pty.terminate();
        if (displayDisconnected) {
            std::cout << "Display disconnected; console exited.\n";
        } else if (stopRequested != 0) {
            std::cout << "Console stopped by signal.\n";
        } else {
            std::cout << "Interactive shell exited.\n";
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "weact-console: " << error.what() << '\n';
        return 1;
    }
}
