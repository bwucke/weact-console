#include "keyboard.h"

#include <stdexcept>

#include <array>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <iostream>

#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace {
struct KeyCharacter {
    unsigned short code;
    char normal;
    char shifted;
};


constexpr std::array<KeyCharacter, 47> KeyCharacters = {{
    {KEY_A, 'a', 'A'}, {KEY_B, 'b', 'B'}, {KEY_C, 'c', 'C'},
    {KEY_D, 'd', 'D'}, {KEY_E, 'e', 'E'}, {KEY_F, 'f', 'F'},
    {KEY_G, 'g', 'G'}, {KEY_H, 'h', 'H'}, {KEY_I, 'i', 'I'},
    {KEY_J, 'j', 'J'}, {KEY_K, 'k', 'K'}, {KEY_L, 'l', 'L'},
    {KEY_M, 'm', 'M'}, {KEY_N, 'n', 'N'}, {KEY_O, 'o', 'O'},
    {KEY_P, 'p', 'P'}, {KEY_Q, 'q', 'Q'}, {KEY_R, 'r', 'R'},
    {KEY_S, 's', 'S'}, {KEY_T, 't', 'T'}, {KEY_U, 'u', 'U'},
    {KEY_V, 'v', 'V'}, {KEY_W, 'w', 'W'}, {KEY_X, 'x', 'X'},
    {KEY_Y, 'y', 'Y'}, {KEY_Z, 'z', 'Z'},
    {KEY_1, '1', '!'}, {KEY_2, '2', '@'}, {KEY_3, '3', '#'},
    {KEY_4, '4', '$'}, {KEY_5, '5', '%'}, {KEY_6, '6', '^'},
    {KEY_7, '7', '&'}, {KEY_8, '8', '*'}, {KEY_9, '9', '('},
    {KEY_0, '0', ')'}, {KEY_MINUS, '-', '_'}, {KEY_EQUAL, '=', '+'},
    {KEY_LEFTBRACE, '[', '{'}, {KEY_RIGHTBRACE, ']', '}'},
    {KEY_BACKSLASH, '\\', '|'}, {KEY_SEMICOLON, ';', ':'},
    {KEY_APOSTROPHE, '\'', '"'}, {KEY_GRAVE, '`', '~'},
    {KEY_COMMA, ',', '<'}, {KEY_DOT, '.', '>'}, {KEY_SLASH, '/', '?'}
}};

bool hasBit(const unsigned long* bitmap, unsigned int bit)
{
    constexpr unsigned int bitsPerWord = sizeof(unsigned long) * 8;
    return (bitmap[bit / bitsPerWord] & (1UL << (bit % bitsPerWord))) != 0;
}
}

KeyboardManager::KeyboardManager(int displayRows, bool autoDetect,
                                 const std::vector<std::string>& requestedPaths)
    : autoDetect_(autoDetect), displayRows_(displayRows)
{
    for (const std::string& path : requestedPaths) {
        char* resolved = realpath(path.c_str(), nullptr);
        if (resolved == nullptr) {
            std::cerr << "Warning: cannot resolve keyboard device " << path << ": " << std::strerror(errno) << " (are you root?)\n";
            continue;
        }
        std::free(resolved);
        requestedPaths_.insert(path);
    }

    udev_ = udev_new();
    if (udev_ == nullptr) {
        throw std::runtime_error("udev_new() failed while initializing keyboard manager");
    }

    monitor_ = udev_monitor_new_from_netlink(udev_, "udev");
    if (monitor_ == nullptr) {
        udev_unref(udev_);
        udev_ = nullptr;
        throw std::runtime_error("udev_monitor_new_from_netlink() failed");
    }

    if (udev_monitor_filter_add_match_subsystem_devtype(monitor_, "input", nullptr) < 0 ||
        udev_monitor_enable_receiving(monitor_) < 0) {
        udev_monitor_unref(monitor_);
        udev_unref(udev_);
        monitor_ = nullptr;
        udev_ = nullptr;
        throw std::runtime_error("Cannot enable udev input monitor");
    }

    try {
        enumerateExisting();
        if (permissionDeniedCount_ > 0) {
            std::cerr << "Warning: permission denied for " << permissionDeniedCount_
                      << " keyboard device(s); keyboard capture may require root. Example: "
                      << firstPermissionDeniedPath_ << '\n';
        }
        if (!autoDetect_) {
            for (const std::string& requestedPath : requestedPaths_) {
                bool found = false;
                for (const auto& entry : devices_) {
                    char* requestedResolved = realpath(requestedPath.c_str(), nullptr);
                    char* deviceResolved = realpath(entry.second.devnode.c_str(), nullptr);
                    if (requestedResolved != nullptr && deviceResolved != nullptr) {
                        found = std::strcmp(requestedResolved, deviceResolved) == 0;
                    }
                    std::free(requestedResolved);
                    std::free(deviceResolved);
                    if (found) {
                        break;
                    }
                }
                if (!found) {
                    std::cerr << "Warning: requested keyboard unavailable: " << requestedPath << " (are you root?)\n";
                }
            }
        }
    } catch (...) {
        releaseAll();
        if (monitor_ != nullptr) {
            udev_monitor_unref(monitor_);
            monitor_ = nullptr;
        }
        if (udev_ != nullptr) {
            udev_unref(udev_);
            udev_ = nullptr;
        }
        throw;
    }

    std::cout << "Keyboard devices grabbed: " << devices_.size() << '\n';
    if (devices_.empty() && autoDetect_) {
        std::cerr << "Warning: no keyboard event devices could be grabbed; waiting for hotplug.\n";
    }
}

KeyboardManager::~KeyboardManager()
{
    for (auto iterator = devices_.begin(); iterator != devices_.end();) {
        int fd = iterator->first;
        ++iterator;
        closeDevice(fd);
    }
    if (monitor_ != nullptr) {
        udev_monitor_unref(monitor_);
    }
    if (udev_ != nullptr) {
        udev_unref(udev_);
    }
}

int KeyboardManager::monitorFd() const
{
    if (!captureEnabled_ || monitor_ == nullptr) {
        return -1;
    }
    return udev_monitor_get_fd(monitor_);
}

std::vector<int> KeyboardManager::deviceFds() const
{
    std::vector<int> result;
    result.reserve(devices_.size());
    for (const auto& entry : devices_) {
        result.push_back(entry.first);
    }
    return result;
}

std::size_t KeyboardManager::deviceCount() const
{
    return devices_.size();
}

bool KeyboardManager::captureEnabled() const
{
    return captureEnabled_;
}

void KeyboardManager::releaseAll()
{
    if (!captureEnabled_) {
        return;
    }
    captureEnabled_ = false;
    while (!devices_.empty()) {
        closeDevice(devices_.begin()->first);
    }
    heldModifiers_.clear();
}

bool KeyboardManager::testBit(unsigned int bit, const unsigned long* bitmap)
{
    return hasBit(bitmap, bit);
}

bool KeyboardManager::isKeyboard(int fd)
{
    constexpr std::size_t WordCount = (KEY_MAX + sizeof(unsigned long) * 8) /
                                      (sizeof(unsigned long) * 8);
    std::array<unsigned long, WordCount> eventBits{};
    std::array<unsigned long, WordCount> keyBits{};

    if (ioctl(fd, EVIOCGBIT(0, sizeof(eventBits)), eventBits.data()) < 0 ||
        !testBit(EV_KEY, eventBits.data())) {
        return false;
    }
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keyBits)), keyBits.data()) < 0) {
        return false;
    }

    // Requiring the alphabetic key and Enter avoids grabbing mouse buttons,
    // lid switches, power buttons, and most non-keyboard input nodes.
    return testBit(KEY_A, keyBits.data()) && testBit(KEY_ENTER, keyBits.data());
}

void KeyboardManager::enumerateExisting()
{
    struct udev_enumerate* enumerate = udev_enumerate_new(udev_);
    if (enumerate == nullptr) {
        throw std::runtime_error("udev_enumerate_new() failed");
    }

    udev_enumerate_add_match_subsystem(enumerate, "input");
    udev_enumerate_add_match_sysname(enumerate, "event*");
    if (udev_enumerate_scan_devices(enumerate) < 0) {
        udev_enumerate_unref(enumerate);
        throw std::runtime_error("udev_enumerate_scan_devices() failed for input devices");
    }

    struct udev_list_entry* entry = nullptr;
    udev_list_entry_foreach(entry, udev_enumerate_get_list_entry(enumerate)) {
        const char* syspath = udev_list_entry_get_name(entry);
        if (syspath != nullptr) {
            addDeviceByPath(syspath);
        }
    }
    udev_enumerate_unref(enumerate);
}

void KeyboardManager::addDeviceByPath(const std::string& syspath)
{
    struct udev_device* device = udev_device_new_from_syspath(udev_, syspath.c_str());
    if (device == nullptr) {
        return;
    }
    addDevice(device);
    udev_device_unref(device);
}

bool KeyboardManager::requestedDevice(const std::string& devnode) const
{
    if (autoDetect_) {
        return true;
    }

    char* deviceResolved = realpath(devnode.c_str(), nullptr);
    if (deviceResolved == nullptr) {
        return false;
    }

    bool matches = false;
    for (const std::string& requestedPath : requestedPaths_) {
        char* requestedResolved = realpath(requestedPath.c_str(), nullptr);
        if (requestedResolved != nullptr) {
            matches = std::strcmp(requestedResolved, deviceResolved) == 0;
            std::free(requestedResolved);
        }
        if (matches) {
            break;
        }
    }
    std::free(deviceResolved);
    return matches;
}

void KeyboardManager::addDevice(struct udev_device* device)
{
    if (!captureEnabled_) {
        return;
    }
    const char* syspathValue = udev_device_get_syspath(device);
    const char* devnodeValue = udev_device_get_devnode(device);
    if (syspathValue == nullptr || devnodeValue == nullptr) {
        return;
    }
    if (requestedDevice(devnodeValue)) {
        openAndGrab(syspathValue, devnodeValue);
    }
}

bool KeyboardManager::openAndGrab(const std::string& syspath, const std::string& devnode)
{
    if (pathToFd_.find(syspath) != pathToFd_.end()) {
        return false;
    }

    int fd = ::open(devnode.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (errno == EACCES || errno == EPERM) {
            if (autoDetect_) {
                ++permissionDeniedCount_;
                if (firstPermissionDeniedPath_.empty()) {
                    firstPermissionDeniedPath_ = devnode;
                }
            } else {
                std::cerr << "Warning: cannot open keyboard " << devnode << ": "
                          << std::strerror(errno) << " (are you root?)\n";
            }
        }
        return false;
    }
    if (!isKeyboard(fd)) {
        ::close(fd);
        return false;
    }
    if (ioctl(fd, EVIOCGRAB, 1) < 0) {
        if (errno == EACCES || errno == EPERM) {
            if (autoDetect_) {
                ++permissionDeniedCount_;
                if (firstPermissionDeniedPath_.empty()) {
                    firstPermissionDeniedPath_ = devnode;
                }
            } else {
                std::cerr << "Warning: cannot grab keyboard " << devnode << ": "
                          << std::strerror(errno) << " (are you root?)\n";
            }
        } else {
            std::cerr << "Warning: cannot grab keyboard " << devnode << ": "
                      << std::strerror(errno) << '\n';
        }
        ::close(fd);
        return false;
    }

    Device device;
    device.syspath = syspath;
    device.devnode = devnode;
    devices_.emplace(fd, std::move(device));
    pathToFd_[syspath] = fd;
    std::cout << "Grabbed keyboard: " << devnode << '\n';
    return true;
}

void KeyboardManager::closeDevice(int fd)
{
    auto iterator = devices_.find(fd);
    if (iterator == devices_.end()) {
        return;
    }

    pathToFd_.erase(iterator->second.syspath);
    for (auto held = heldModifiers_.begin(); held != heldModifiers_.end();) {
        if (held->first == fd) {
            held = heldModifiers_.erase(held);
        } else {
            ++held;
        }
    }
    ioctl(fd, EVIOCGRAB, 0);
    ::close(fd); // Explicitly ungrab; the PTY child may have inherited this open file description.
    devices_.erase(iterator);

    const unsigned short modifierCodes[] = {
        KEY_LEFTSHIFT, KEY_RIGHTSHIFT, KEY_LEFTCTRL,
        KEY_RIGHTCTRL, KEY_LEFTALT, KEY_RIGHTALT
    };
    for (unsigned short code : modifierCodes) {
        bool heldSomewhere = false;
        for (const auto& entry : devices_) {
            if (entry.second.pressed.count(code) != 0) {
                heldSomewhere = true;
                break;
            }
        }
        if (heldSomewhere) {
            heldModifiers_.insert({-1, code});
        } else {
            heldModifiers_.erase({-1, code});
        }
    }
}

void KeyboardManager::removeDevice(const std::string& syspath, const std::string& devnode)
{
    auto pathIterator = pathToFd_.find(syspath);
    if (pathIterator != pathToFd_.end()) {
        closeDevice(pathIterator->second);
        return;
    }

    if (!devnode.empty()) {
        for (const auto& entry : devices_) {
            if (entry.second.devnode == devnode) {
                closeDevice(entry.first);
                return;
            }
        }
    }
}

void KeyboardManager::handleMonitor()
{
    if (!captureEnabled_ || monitor_ == nullptr) {
        return;
    }

    while (true) {
        struct udev_device* device = udev_monitor_receive_device(monitor_);
        if (device == nullptr) {
            break;
        }

        const char* action = udev_device_get_action(device);
        const char* syspath = udev_device_get_syspath(device);
        const char* devnode = udev_device_get_devnode(device);
        std::string syspathString = syspath == nullptr ? "" : syspath;
        std::string devnodeString = devnode == nullptr ? "" : devnode;

        if (action != nullptr && std::strcmp(action, "add") == 0) {
            addDevice(device);
        } else if (action != nullptr && std::strcmp(action, "remove") == 0) {
            removeDevice(syspathString, devnodeString);
        }
        udev_device_unref(device);
    }
}

bool KeyboardManager::shiftDown() const
{
    return heldModifiers_.count({-1, KEY_LEFTSHIFT}) != 0 ||
           heldModifiers_.count({-1, KEY_RIGHTSHIFT}) != 0;
}

bool KeyboardManager::controlDown() const
{
    return heldModifiers_.count({-1, KEY_LEFTCTRL}) != 0 ||
           heldModifiers_.count({-1, KEY_RIGHTCTRL}) != 0;
}

bool KeyboardManager::altDown() const
{
    return heldModifiers_.count({-1, KEY_LEFTALT}) != 0;
}

bool KeyboardManager::altGrDown() const
{
    return heldModifiers_.count({-1, KEY_RIGHTALT}) != 0;
}

bool KeyboardManager::modifierKey(unsigned short code) const
{
    return code == KEY_LEFTSHIFT || code == KEY_RIGHTSHIFT ||
           code == KEY_LEFTCTRL || code == KEY_RIGHTCTRL ||
           code == KEY_LEFTALT || code == KEY_RIGHTALT ||
           code == KEY_LEFTMETA || code == KEY_RIGHTMETA;
}

void KeyboardManager::updateModifier(int fd, unsigned short code, int value)
{
    if (value == 0) {
        heldModifiers_.erase({fd, code});
    } else if (value == 1) {
        heldModifiers_.insert({fd, code});
    }

    auto iterator = devices_.find(fd);
    if (iterator != devices_.end()) {
        if (value == 0) {
            iterator->second.pressed.erase(code);
        } else if (value == 1) {
            iterator->second.pressed.insert(code);
        }
    }

    // Modifiers are aggregated across all grabbed keyboards. Store canonical
    // (-1, keycode) markers so a second keyboard can hold the same modifier.
    if (code == KEY_LEFTSHIFT || code == KEY_RIGHTSHIFT ||
        code == KEY_LEFTCTRL || code == KEY_RIGHTCTRL ||
        code == KEY_LEFTALT || code == KEY_RIGHTALT) {
        bool heldSomewhere = false;
        for (const auto& entry : devices_) {
            if (entry.second.pressed.count(code) != 0) {
                heldSomewhere = true;
                break;
            }
        }
        if (heldSomewhere) {
            heldModifiers_.insert({-1, code});
        } else {
            heldModifiers_.erase({-1, code});
        }
    }
}

bool KeyboardManager::characterForKey(unsigned short code, char& normal, char& shifted)
{
    for (const KeyCharacter& entry : KeyCharacters) {
        if (entry.code == code) {
            normal = entry.normal;
            shifted = entry.shifted;
            return true;
        }
    }

    switch (code) {
    case KEY_SPACE: normal = ' '; shifted = ' '; return true;
    case KEY_KP0: normal = '0'; shifted = '0'; return true;
    case KEY_KP1: normal = '1'; shifted = '1'; return true;
    case KEY_KP2: normal = '2'; shifted = '2'; return true;
    case KEY_KP3: normal = '3'; shifted = '3'; return true;
    case KEY_KP4: normal = '4'; shifted = '4'; return true;
    case KEY_KP5: normal = '5'; shifted = '5'; return true;
    case KEY_KP6: normal = '6'; shifted = '6'; return true;
    case KEY_KP7: normal = '7'; shifted = '7'; return true;
    case KEY_KP8: normal = '8'; shifted = '8'; return true;
    case KEY_KP9: normal = '9'; shifted = '9'; return true;
    case KEY_KPDOT: normal = '.'; shifted = '.'; return true;
    case KEY_KPPLUS: normal = '+'; shifted = '+'; return true;
    case KEY_KPMINUS: normal = '-'; shifted = '-'; return true;
    case KEY_KPASTERISK: normal = '*'; shifted = '*'; return true;
    case KEY_KPSLASH: normal = '/'; shifted = '/'; return true;
    default: return false;
    }
}

std::vector<uint8_t> KeyboardManager::keySequence(unsigned short code)
{
    switch (code) {
    case KEY_UP: return {0x1B, '[', 'A'};
    case KEY_DOWN: return {0x1B, '[', 'B'};
    case KEY_RIGHT: return {0x1B, '[', 'C'};
    case KEY_LEFT: return {0x1B, '[', 'D'};
    case KEY_HOME: return {0x1B, '[', 'H'};
    case KEY_END: return {0x1B, '[', 'F'};
    case KEY_INSERT: return {0x1B, '[', '2', '~'};
    case KEY_DELETE: return {0x1B, '[', '3', '~'};
    case KEY_PAGEUP: return {0x1B, '[', '5', '~'};
    case KEY_PAGEDOWN: return {0x1B, '[', '6', '~'};
    case KEY_F1: return {0x1B, 'O', 'P'};
    case KEY_F2: return {0x1B, 'O', 'Q'};
    case KEY_F3: return {0x1B, 'O', 'R'};
    case KEY_F4: return {0x1B, 'O', 'S'};
    case KEY_F5: return {0x1B, '[', '1', '5', '~'};
    case KEY_F6: return {0x1B, '[', '1', '7', '~'};
    case KEY_F7: return {0x1B, '[', '1', '8', '~'};
    case KEY_F8: return {0x1B, '[', '1', '9', '~'};
    case KEY_F9: return {0x1B, '[', '2', '0', '~'};
    case KEY_F10: return {0x1B, '[', '2', '1', '~'};
    case KEY_F11: return {0x1B, '[', '2', '3', '~'};
    case KEY_F12: return {0x1B, '[', '2', '4', '~'};
    default: return {};
    }
}

void KeyboardManager::translateKey(unsigned short code, int value, bool shift,
                                   bool control, bool alt, bool altGr,
                                   const BytesCallback& bytesCallback,
                                   const ScrollCallback& scrollCallback,
                                   const BottomCallback& bottomCallback,
                                   const TopCallback& topCallback,
                                   const ReleaseCallback& releaseCallback)
{
    if (value == 0) {
        return;
    }

    if (code == KEY_CAPSLOCK && value == 1) {
        capsLock_ = !capsLock_;
        return;
    }
    if (code == KEY_PAGEUP && shift) {
        if (value == 1) {
            scrollCallback(displayRows_ - 1);
        }
        return;
    }
    if (code == KEY_PAGEDOWN && shift) {
        if (value == 1) {
            scrollCallback(-(displayRows_ - 1));
        }
        return;
    }
    if (code == KEY_HOME && control) {
        if (value == 1) {
            topCallback();
        }
        return;
    }
    if (code == KEY_END && control && shift) {
        if (value == 1) {
            releaseCallback();
        }
        return;
    }
    if (code == KEY_END && control) {
        if (value == 1) {
            bottomCallback();
        }
        return;
    }

    if (code == KEY_ENTER || code == KEY_KPENTER) {
        bytesCallback({ '\r' });
        return;
    }
    if (code == KEY_BACKSPACE) {
        bytesCallback({ 0x7F });
        return;
    }
    if (code == KEY_TAB) {
        if (shift) {
            bytesCallback({ 0x1B, '[', 'Z' });
        } else {
            bytesCallback({ '\t' });
        }
        return;
    }
    if (code == KEY_ESC) {
        bytesCallback({ 0x1B });
        return;
    }

    if (control) {
        char normal = 0;
        char shifted = 0;
        if (characterForKey(code, normal, shifted) && normal >= 'a' && normal <= 'z') {
            bytesCallback({ static_cast<uint8_t>(normal - 'a' + 1) });
            return;
        }
        if (code == KEY_2) { bytesCallback({ 0x00 }); return; }
        if (code == KEY_3) { bytesCallback({ 0x1B }); return; }
        if (code == KEY_4) { bytesCallback({ 0x1C }); return; }
        if (code == KEY_5) { bytesCallback({ 0x1D }); return; }
        if (code == KEY_6) { bytesCallback({ 0x1E }); return; }
        if (code == KEY_7) { bytesCallback({ 0x1F }); return; }
        if (code == KEY_8) { bytesCallback({ 0x7F }); return; }
    }

    if (code == KEY_UP || code == KEY_DOWN || code == KEY_LEFT || code == KEY_RIGHT ||
        code == KEY_HOME || code == KEY_END || code == KEY_INSERT || code == KEY_DELETE ||
        code == KEY_PAGEUP || code == KEY_PAGEDOWN ||
        (code >= KEY_F1 && code <= KEY_F12)) {
        std::vector<uint8_t> sequence = keySequence(code);
        if (!sequence.empty()) {
            if (alt) {
                sequence.insert(sequence.begin(), 0x1B);
            }
            bytesCallback(sequence);
        }
        return;
    }

    char normal = 0;
    char shifted = 0;
    if (altGr) {
        // Polish programmer layout: Right Alt (AltGr) plus a letter.
        static const std::pair<char, uint32_t> polish[] = {
            {'a', 0x0105}, {'c', 0x0107}, {'e', 0x0119},
            {'l', 0x0142}, {'n', 0x0144}, {'o', 0x00F3},
            {'s', 0x015B}, {'x', 0x017A}, {'z', 0x017C}
        };
        char altNormal = 0;
        char altShifted = 0;
        if (characterForKey(code, altNormal, altShifted)) {
            for (const auto& mapping : polish) {
                if (mapping.first == altNormal) {
                    uint32_t cp = mapping.second;
                    if (shift) {
                        cp = (altNormal == 'o') ? 0x00D3 : cp - 1;
                    }
                    std::vector<uint8_t> encoded;
                    if (cp <= 0x7F) {
                        encoded.push_back(static_cast<uint8_t>(cp));
                    } else if (cp <= 0x7FF) {
                        encoded.push_back(static_cast<uint8_t>(0xC0 | (cp >> 6)));
                        encoded.push_back(static_cast<uint8_t>(0x80 | (cp & 0x3F)));
                    } else {
                        encoded.push_back(static_cast<uint8_t>(0xE0 | (cp >> 12)));
                        encoded.push_back(static_cast<uint8_t>(0x80 | ((cp >> 6) & 0x3F)));
                        encoded.push_back(static_cast<uint8_t>(0x80 | (cp & 0x3F)));
                    }
                    bytesCallback(encoded);
                    return;
                }
            }
        }
    }

    if (characterForKey(code, normal, shifted)) {
        char character = normal;
        if (normal >= 'a' && normal <= 'z') {
            bool upper = shift != capsLock_;
            character = upper ? shifted : normal;
        } else if (shift) {
            character = shifted;
        }
        std::vector<uint8_t> output;
        if (alt) {
            output.push_back(0x1B);
        }
        output.push_back(static_cast<uint8_t>(character));
        bytesCallback(output);
    }
}

void KeyboardManager::handleDevice(int fd, const BytesCallback& bytesCallback,
                                   const ScrollCallback& scrollCallback,
                                   const BottomCallback& bottomCallback,
                                   const TopCallback& topCallback,
                                   const ReleaseCallback& releaseCallback)
{
    auto deviceIterator = devices_.find(fd);
    if (deviceIterator == devices_.end()) {
        return;
    }

    bool shouldRemove = false;
    while (true) {
        input_event event{};
        ssize_t count = ::read(fd, &event, sizeof(event));
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            shouldRemove = true;
            break;
        }
        if (count == 0) {
            shouldRemove = true;
            break;
        }
        if (count != static_cast<ssize_t>(sizeof(event))) {
            continue;
        }
        if (event.type != EV_KEY) {
            continue;
        }

        unsigned short code = event.code;
        if (modifierKey(code)) {
            updateModifier(fd, code, event.value);
            continue;
        }
        if (event.value != 0) {
            translateKey(code, event.value, shiftDown(), controlDown(), altDown(), altGrDown(),
                         bytesCallback, scrollCallback, bottomCallback, topCallback, releaseCallback);
            if (!captureEnabled_) {
                break;
            }
        }
    }

    if (shouldRemove && captureEnabled_) {
        closeDevice(fd);
    }
}
