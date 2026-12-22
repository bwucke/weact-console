#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

#include <ft2build.h>
#include FT_FREETYPE_H

struct LcdOptions {
    int fontSize = 10;
    int brightness = 35;
    std::size_t scrollback = 512;
    uint32_t foreground = 0x00FF00;
    uint32_t background = 0x000000;
    bool rotate = false;
};

class Lcd {
public:
    static constexpr int Width = 160;
    static constexpr int Height = 80;

    explicit Lcd(int serialFd, const LcdOptions& options);
    ~Lcd();

    Lcd(const Lcd&) = delete;
    Lcd& operator=(const Lcd&) = delete;

    bool initialize();
    int columns() const;
    int rows() const;
    void showStartupMessage(const std::string& message);
    void feed(const uint8_t* bytes, std::size_t length);
    void feed(const std::vector<uint8_t>& bytes);
    void scroll(int lines);
    void scrollToTop();
    void scrollToBottom();
    bool isDirty() const;
    void flush();

private:
    struct Cell {
        uint32_t codepoint = ' ';
        bool inverse = false;
    };

    struct Screen {
        std::vector<Cell> cells;
        int cursorX = 0;
        int cursorY = 0;
        int savedX = 0;
        int savedY = 0;
        bool cursorVisible = true;
        bool wrapPending = false;
        bool autoWrap = true;

        Screen(int columns, int rows);
    };

    enum class ParseState {
        Ground,
        Escape,
        Csi,
        Osc,
        OscEscape
    };

    int serialFd_;
    LcdOptions options_;
    int cellWidth_ = 6;
    int cellHeight_ = 10;
    int columns_ = 26;
    int rows_ = 8;
    std::size_t maxScrollback_ = 512;
    uint16_t foreground_ = 0x07E0;
    uint16_t background_ = 0x0000;
    uint16_t brightForeground_ = 0x07FF;
    std::vector<uint16_t> framebuffer_;
    std::vector<uint8_t> dirtyCells_;
    std::deque<std::vector<Cell>> scrollback_;
    Screen primary_;
    Screen alternate_;
    bool alternateActive_ = false;
    std::size_t viewOffset_ = 0;
    bool dirty_ = true;

    ParseState parseState_ = ParseState::Ground;
    std::string csiBuffer_;
    bool currentInverse_ = false;

    uint32_t utf8Codepoint_ = 0;
    uint32_t utf8Minimum_ = 0;
    int utf8Remaining_ = 0;

    FT_Library ft_ = nullptr;
    FT_Face face_ = nullptr;

    static constexpr uint8_t CmdSetOrientation = 0x02;
    static constexpr uint8_t CmdSetBrightness = 0x03;
    static constexpr uint8_t CmdSetBitmap = 0x05;
    static constexpr uint8_t CmdSystemVersion = 0x42;
    static constexpr uint8_t CmdEnd = 0x0A;
    static constexpr std::size_t TxChunkSize = Width * 4;

    Screen& activeScreen();
    const Screen& activeScreen() const;

    void sendAll(const uint8_t* data, std::size_t length);
    void initializeFont();
    void setOrientation(uint8_t orientation);
    void setBrightness(uint8_t level);

    void consumeByte(uint8_t byte);
    void consumeGroundByte(uint8_t byte);
    void consumeCodepoint(uint32_t codepoint);
    void putCodepoint(uint32_t codepoint);
    void lineFeed();
    void reverseIndex();
    void scrollScreenUp(int top, int bottom, int count, bool saveToHistory);
    void scrollScreenDown(int top, int bottom, int count);
    void eraseLine(int mode);
    void eraseDisplay(int mode);
    void eraseCell(int x, int y);
    void handleEscape(uint8_t byte);
    void handleCsi(char finalByte);
    void enterAlternateScreen();
    void leaveAlternateScreen();
    void resetTerminal();
    void clampCursor();

    std::vector<int> parseCsiParameters(bool& privateMode) const;
    static int parameter(const std::vector<int>& parameters, std::size_t index, int defaultValue);

    void render();
    void drawCell(int cellX, int cellY, const Cell& cell);
    void drawGlyph(int cellX, int cellY, uint32_t codepoint, uint16_t color);
    void setPixel(int x, int y, uint16_t color);
    void markCell(int x, int y);
    void markAll();
    void sendBitmapRegion(int x0, int y0, int x1, int y1);
};
