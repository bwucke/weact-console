#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <libudev.h>

class KeyboardManager {
public:
    using BytesCallback = std::function<void(const std::vector<uint8_t>&)>;
    using ScrollCallback = std::function<void(int)>;
    using BottomCallback = std::function<void()>;
    using TopCallback = std::function<void()>;
    using ReleaseCallback = std::function<void()>;

    explicit KeyboardManager(int displayRows = 8, bool autoDetect = true,
                             const std::vector<std::string>& requestedPaths = {});
    ~KeyboardManager();

    KeyboardManager(const KeyboardManager&) = delete;
    KeyboardManager& operator=(const KeyboardManager&) = delete;

    int monitorFd() const;
    std::vector<int> deviceFds() const;
    std::size_t deviceCount() const;
    bool captureEnabled() const;

    void handleMonitor();
    void handleDevice(int fd, const BytesCallback& bytesCallback,
                      const ScrollCallback& scrollCallback,
                      const BottomCallback& bottomCallback,
                      const TopCallback& topCallback,
                      const ReleaseCallback& releaseCallback);
    void releaseAll();

private:
    struct Device {
        std::string syspath;
        std::string devnode;
        std::set<unsigned short> pressed;
    };

    struct udev* udev_ = nullptr;
    struct udev_monitor* monitor_ = nullptr;
    std::map<int, Device> devices_;
    std::map<std::string, int> pathToFd_;
    std::set<std::pair<int, unsigned short>> heldModifiers_;
    std::set<std::string> requestedPaths_;
    bool autoDetect_ = true;
    bool captureEnabled_ = true;
    bool capsLock_ = false;
    int displayRows_ = 8;
    std::size_t permissionDeniedCount_ = 0;
    std::string firstPermissionDeniedPath_;

    void enumerateExisting();
    void addDevice(struct udev_device* device);
    void addDeviceByPath(const std::string& syspath);
    void removeDevice(const std::string& syspath, const std::string& devnode);
    bool openAndGrab(const std::string& syspath, const std::string& devnode);
    void closeDevice(int fd);
    bool requestedDevice(const std::string& devnode) const;

    bool shiftDown() const;
    bool controlDown() const;
    bool altDown() const;
    bool altGrDown() const;
    bool modifierKey(unsigned short code) const;
    void updateModifier(int fd, unsigned short code, int value);
    void translateKey(unsigned short code, int value, bool shift, bool control, bool alt, bool altGr,
                      const BytesCallback& bytesCallback,
                      const ScrollCallback& scrollCallback,
                      const BottomCallback& bottomCallback,
                      const TopCallback& topCallback,
                      const ReleaseCallback& releaseCallback);
    static bool isKeyboard(int fd);
    static bool testBit(unsigned int bit, const unsigned long* bitmap);
    static std::vector<uint8_t> keySequence(unsigned short code);
    static bool characterForKey(unsigned short code, char& normal, char& shifted);
};
