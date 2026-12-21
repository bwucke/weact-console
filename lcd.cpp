#include "lcd.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <stdexcept>

#include <unistd.h>

namespace {
constexpr uint16_t UsbLandscapeOrientation = 2;
constexpr char FontPath[] = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf";

void put16le(uint8_t* destination, uint16_t value)
{
    destination[0] = static_cast<uint8_t>(value & 0xFF);
    destination[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
}

bool isContinuation(uint8_t byte)
{
    return (byte & 0xC0) == 0x80;
}
}

Lcd::Screen::Screen(int columns, int rows)
    : cells(static_cast<std::size_t>(columns * rows))
{
}

Lcd::Lcd(int serialFd, const LcdOptions& options)
    : serialFd_(serialFd),
      options_(options),
      cellWidth_(std::max(4, (options.fontSize * 3 + 4) / 5)),
      cellHeight_(options.fontSize),
      columns_(Width / cellWidth_),
      rows_(Height / cellHeight_),
      maxScrollback_(options.scrollback),
      foreground_(static_cast<uint16_t>(((options.foreground >> 19) & 0x1F) << 11 |
                                        ((options.foreground >> 10) & 0x3F) << 5 |
                                        ((options.foreground >> 3) & 0x1F))),
      background_(static_cast<uint16_t>(((options.background >> 19) & 0x1F) << 11 |
                                        ((options.background >> 10) & 0x3F) << 5 |
                                        ((options.background >> 3) & 0x1F))),
      brightForeground_(foreground_),
      framebuffer_(static_cast<std::size_t>(Width * Height), background_),
      dirtyCells_(static_cast<std::size_t>(columns_ * rows_), 0),
      primary_(columns_, rows_),
      alternate_(columns_, rows_)
{
    initializeFont();
}

int Lcd::columns() const { return columns_; }
int Lcd::rows() const { return rows_; }

void Lcd::showStartupMessage()
{
    static const char message[] =
        "Shift+PgUp/PgDn - scroll\r\n"
        "Ctrl+Shift+End - unlock\r\n";
    feed(reinterpret_cast<const uint8_t*>(message), sizeof(message) - 1);
    flush();
}

Lcd::~Lcd()
{
    if (face_ != nullptr) {
        FT_Done_Face(face_);
    }

    if (ft_ != nullptr) {
        FT_Done_FreeType(ft_);
    }
}

Lcd::Screen& Lcd::activeScreen()
{
    if (alternateActive_) {
        return alternate_;
    }
    return primary_;
}

const Lcd::Screen& Lcd::activeScreen() const
{
    if (alternateActive_) {
        return alternate_;
    }
    return primary_;
}

void Lcd::sendAll(const uint8_t* data, std::size_t length)
{
    std::size_t offset = 0;
    while (offset < length) {
        ssize_t written = ::write(serialFd_, data + offset, length - offset);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            throw std::runtime_error(std::string("LCD serial write failed: ") + std::strerror(errno));
        }
        if (written == 0) {
            throw std::runtime_error("LCD serial write returned zero");
        }
        offset += static_cast<std::size_t>(written);
    }
}

void Lcd::initializeFont()
{
    if (FT_Init_FreeType(&ft_) != 0) {
        throw std::runtime_error("FT_Init_FreeType() failed");
    }
    if (FT_New_Face(ft_, FontPath, 0, &face_) != 0) {
        throw std::runtime_error(std::string("Cannot load font: ") + FontPath);
    }
    if (FT_Set_Pixel_Sizes(face_, 0, static_cast<FT_UInt>(options_.fontSize)) != 0) {
        throw std::runtime_error("FT_Set_Pixel_Sizes() failed");
    }
}

bool Lcd::initialize()
{
    const uint8_t versionCommand[] = {
        static_cast<uint8_t>(CmdSystemVersion | 0x80), CmdEnd
    };
    sendAll(versionCommand, sizeof(versionCommand));

    uint8_t response[19] = {};
    std::size_t received = 0;
    while (received < sizeof(response)) {
        ssize_t count = ::read(serialFd_, response + received, sizeof(response) - received);
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            throw std::runtime_error(std::string("LCD serial read failed: ") + std::strerror(errno));
        }
        if (count == 0) {
            break;
        }
        received += static_cast<std::size_t>(count);
    }

    if (received == sizeof(response)) {
        std::string version(reinterpret_cast<char*>(response + 1), 8);
        std::cout << "Display firmware: " << version << '\n';
    } else {
        std::cout << "Display firmware version unavailable\n";
    }

    setOrientation(UsbLandscapeOrientation);
    setBrightness(static_cast<uint8_t>(options_.brightness));
    resetTerminal();
    markAll();
    flush();
    return true;
}

void Lcd::setOrientation(uint8_t orientation)
{
    const uint8_t command[] = {CmdSetOrientation, orientation, CmdEnd};
    sendAll(command, sizeof(command));
}

void Lcd::setBrightness(uint8_t level)
{
    constexpr uint16_t durationMs = 1000;
    const uint8_t command[] = {
        CmdSetBrightness,
        level,
        static_cast<uint8_t>(durationMs & 0xFF),
        static_cast<uint8_t>((durationMs >> 8) & 0xFF),
        CmdEnd
    };
    sendAll(command, sizeof(command));
}

void Lcd::resetTerminal()
{
    primary_ = Screen(columns_, rows_);
    alternate_ = Screen(columns_, rows_);
    alternateActive_ = false;
    scrollback_.clear();
    viewOffset_ = 0;
    currentInverse_ = false;
    parseState_ = ParseState::Ground;
    csiBuffer_.clear();
    utf8Codepoint_ = 0;
    utf8Minimum_ = 0;
    utf8Remaining_ = 0;
    markAll();
}

void Lcd::feed(const std::vector<uint8_t>& bytes)
{
    feed(bytes.data(), bytes.size());
}

void Lcd::feed(const uint8_t* bytes, std::size_t length)
{
    for (std::size_t index = 0; index < length; ++index) {
        consumeByte(bytes[index]);
    }
}

void Lcd::consumeByte(uint8_t byte)
{
    switch (parseState_) {
    case ParseState::Ground:
        consumeGroundByte(byte);
        break;
    case ParseState::Escape:
        handleEscape(byte);
        break;
    case ParseState::Csi:
        if (byte >= 0x40 && byte <= 0x7E) {
            handleCsi(static_cast<char>(byte));
            csiBuffer_.clear();
            parseState_ = ParseState::Ground;
        } else if (csiBuffer_.size() < 64) {
            csiBuffer_.push_back(static_cast<char>(byte));
        } else {
            csiBuffer_.clear();
            parseState_ = ParseState::Ground;
        }
        break;
    case ParseState::Osc:
        if (byte == 0x07) {
            parseState_ = ParseState::Ground;
        } else if (byte == 0x1B) {
            parseState_ = ParseState::OscEscape;
        }
        break;
    case ParseState::OscEscape:
        if (byte == '\\') {
            parseState_ = ParseState::Ground;
        } else if (byte != 0x1B) {
            parseState_ = ParseState::Osc;
        }
        break;
    }
}

void Lcd::consumeGroundByte(uint8_t byte)
{
    if (utf8Remaining_ > 0) {
        if (isContinuation(byte)) {
            utf8Codepoint_ = (utf8Codepoint_ << 6) | (byte & 0x3F);
            --utf8Remaining_;
            if (utf8Remaining_ == 0) {
                uint32_t codepoint = utf8Codepoint_;
                if (codepoint < utf8Minimum_ || codepoint > 0x10FFFF ||
                    (codepoint >= 0xD800 && codepoint <= 0xDFFF)) {
                    codepoint = '?';
                }
                consumeCodepoint(codepoint);
            }
            return;
        }
        utf8Remaining_ = 0;
        consumeCodepoint('?');
    }

    if (byte == 0x1B) {
        parseState_ = ParseState::Escape;
        return;
    }
    if (byte == '\r') {
        Screen& screen = activeScreen();
        int oldX = screen.cursorX;
        int oldY = screen.cursorY;
        screen.cursorX = 0;
        screen.wrapPending = false;
        markCell(oldX, oldY);
        markCell(screen.cursorX, screen.cursorY);
        return;
    }
    if (byte == '\n' || byte == '\v' || byte == '\f') {
        lineFeed();
        return;
    }
    if (byte == '\b') {
        Screen& screen = activeScreen();
        int oldX = screen.cursorX;
        int oldY = screen.cursorY;
        if (screen.cursorX > 0) {
            --screen.cursorX;
        }
        screen.wrapPending = false;
        markCell(oldX, oldY);
        markCell(screen.cursorX, screen.cursorY);
        return;
    }
    if (byte == '\t') {
        Screen& screen = activeScreen();
        int oldX = screen.cursorX;
        int oldY = screen.cursorY;
        int nextStop = ((screen.cursorX / 8) + 1) * 8;
        screen.cursorX = std::min(nextStop, columns_ - 1);
        screen.wrapPending = false;
        markCell(oldX, oldY);
        markCell(screen.cursorX, screen.cursorY);
        return;
    }
    if (byte < 0x20 || byte == 0x7F) {
        return;
    }

    if (byte < 0x80) {
        consumeCodepoint(byte);
        return;
    }
    if ((byte & 0xE0) == 0xC0) {
        utf8Codepoint_ = byte & 0x1F;
        utf8Minimum_ = 0x80;
        utf8Remaining_ = 1;
        return;
    }
    if ((byte & 0xF0) == 0xE0) {
        utf8Codepoint_ = byte & 0x0F;
        utf8Minimum_ = 0x800;
        utf8Remaining_ = 2;
        return;
    }
    if ((byte & 0xF8) == 0xF0) {
        utf8Codepoint_ = byte & 0x07;
        utf8Minimum_ = 0x10000;
        utf8Remaining_ = 3;
        return;
    }
    consumeCodepoint('?');
}

void Lcd::consumeCodepoint(uint32_t codepoint)
{
    putCodepoint(codepoint);
}

void Lcd::putCodepoint(uint32_t codepoint)
{
    Screen& screen = activeScreen();
    int initialX = screen.cursorX;
    int initialY = screen.cursorY;
    if (screen.wrapPending || screen.cursorX >= columns_) {
        if (screen.autoWrap) {
            markCell(screen.cursorX, screen.cursorY);
            screen.cursorX = 0;
            lineFeed();
        } else {
            screen.cursorX = columns_ - 1;
            screen.wrapPending = false;
        }
    }

    const std::size_t index = static_cast<std::size_t>(screen.cursorY * columns_ + screen.cursorX);
    screen.cells[index].codepoint = codepoint;
    screen.cells[index].inverse = currentInverse_;

    markCell(screen.cursorX, screen.cursorY);
    if (screen.cursorX == columns_ - 1) {
        screen.wrapPending = screen.autoWrap;
    } else {
        ++screen.cursorX;
    }
    markCell(initialX, initialY);
    markCell(screen.cursorX, screen.cursorY);
}

void Lcd::lineFeed()
{
    Screen& screen = activeScreen();
    markCell(screen.cursorX, screen.cursorY);
    screen.wrapPending = false;
    if (screen.cursorY < rows_ - 1) {
        ++screen.cursorY;
    } else {
        scrollScreenUp(0, rows_ - 1, 1, !alternateActive_);
    }
    markCell(screen.cursorX, screen.cursorY);
}

void Lcd::reverseIndex()
{
    Screen& screen = activeScreen();
    markCell(screen.cursorX, screen.cursorY);
    screen.wrapPending = false;
    if (screen.cursorY > 0) {
        --screen.cursorY;
    } else {
        scrollScreenDown(0, rows_ - 1, 1);
    }
    markCell(screen.cursorX, screen.cursorY);
}

void Lcd::scrollScreenUp(int top, int bottom, int count, bool saveToHistory)
{
    Screen& screen = activeScreen();
    top = std::clamp(top, 0, rows_ - 1);
    bottom = std::clamp(bottom, top, rows_ - 1);
    count = std::clamp(count, 1, bottom - top + 1);

    for (int step = 0; step < count; ++step) {
        if (saveToHistory && top == 0 && bottom == rows_ - 1) {
            scrollback_.push_back(std::vector<Cell>(
                screen.cells.begin(), screen.cells.begin() + columns_));
            if (viewOffset_ > 0) {
                ++viewOffset_;
            }
            while (scrollback_.size() > maxScrollback_) {
                scrollback_.pop_front();
            }
            if (viewOffset_ > scrollback_.size()) {
                viewOffset_ = scrollback_.size();
            }
        }

        for (int row = top; row < bottom; ++row) {
            std::copy_n(
                screen.cells.begin() + (row + 1) * columns_,
                columns_,
                screen.cells.begin() + row * columns_);
        }
        for (int column = 0; column < columns_; ++column) {
            screen.cells[static_cast<std::size_t>(bottom * columns_ + column)] = Cell();
        }
    }
    markAll();
}

void Lcd::scrollScreenDown(int top, int bottom, int count)
{
    Screen& screen = activeScreen();
    top = std::clamp(top, 0, rows_ - 1);
    bottom = std::clamp(bottom, top, rows_ - 1);
    count = std::clamp(count, 1, bottom - top + 1);

    for (int step = 0; step < count; ++step) {
        for (int row = bottom; row > top; --row) {
            std::copy_n(
                screen.cells.begin() + (row - 1) * columns_,
                columns_,
                screen.cells.begin() + row * columns_);
        }
        for (int column = 0; column < columns_; ++column) {
            screen.cells[static_cast<std::size_t>(top * columns_ + column)] = Cell();
        }
    }
    markAll();
}

void Lcd::eraseCell(int x, int y)
{
    if (x < 0 || x >= columns_ || y < 0 || y >= rows_) {
        return;
    }
    activeScreen().cells[static_cast<std::size_t>(y * columns_ + x)] = Cell();
    markCell(x, y);
}

void Lcd::eraseLine(int mode)
{
    Screen& screen = activeScreen();
    if (mode == 0) {
        for (int x = screen.cursorX; x < columns_; ++x) {
            eraseCell(x, screen.cursorY);
        }
    } else if (mode == 1) {
        for (int x = 0; x <= screen.cursorX && x < columns_; ++x) {
            eraseCell(x, screen.cursorY);
        }
    } else if (mode == 2) {
        for (int x = 0; x < columns_; ++x) {
            eraseCell(x, screen.cursorY);
        }
    }
}

void Lcd::eraseDisplay(int mode)
{
    Screen& screen = activeScreen();
    if (mode == 0) {
        eraseLine(0);
        for (int y = screen.cursorY + 1; y < rows_; ++y) {
            for (int x = 0; x < columns_; ++x) {
                eraseCell(x, y);
            }
        }
    } else if (mode == 1) {
        for (int y = 0; y < screen.cursorY; ++y) {
            for (int x = 0; x < columns_; ++x) {
                eraseCell(x, y);
            }
        }
        eraseLine(1);
    } else if (mode == 2) {
        std::fill(screen.cells.begin(), screen.cells.end(), Cell());
        markAll();
    } else if (mode == 3) {
        if (!alternateActive_) {
            scrollback_.clear();
            viewOffset_ = 0;
        }
        markAll();
    }
}

void Lcd::handleEscape(uint8_t byte)
{
    parseState_ = ParseState::Ground;
    switch (byte) {
    case '[':
        csiBuffer_.clear();
        parseState_ = ParseState::Csi;
        break;
    case ']':
        parseState_ = ParseState::Osc;
        break;
    case '7': {
        Screen& screen = activeScreen();
        screen.savedX = screen.cursorX;
        screen.savedY = screen.cursorY;
        break;
    }
    case '8': {
        Screen& screen = activeScreen();
        markCell(screen.cursorX, screen.cursorY);
        screen.cursorX = screen.savedX;
        screen.cursorY = screen.savedY;
        screen.wrapPending = false;
        clampCursor();
        markCell(screen.cursorX, screen.cursorY);
        break;
    }
    case 'D':
        lineFeed();
        break;
    case 'E': {
        Screen& screen = activeScreen();
        markCell(screen.cursorX, screen.cursorY);
        screen.cursorX = 0;
        lineFeed();
        break;
    }
    case 'M':
        reverseIndex();
        break;
    case 'c':
        resetTerminal();
        break;
    default:
        break;
    }
}

std::vector<int> Lcd::parseCsiParameters(bool& privateMode) const
{
    privateMode = false;
    std::string text = csiBuffer_;
    if (!text.empty() && text[0] == '?') {
        privateMode = true;
        text.erase(text.begin());
    }

    std::vector<int> result;
    std::size_t start = 0;
    while (start <= text.size()) {
        std::size_t end = text.find(';', start);
        std::string part = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (part.empty()) {
            result.push_back(0);
        } else {
            try {
                result.push_back(std::stoi(part));
            } catch (...) {
                result.push_back(0);
            }
        }
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    return result;
}

int Lcd::parameter(const std::vector<int>& parameters, std::size_t index, int defaultValue)
{
    if (index >= parameters.size() || parameters[index] == 0) {
        return defaultValue;
    }
    return parameters[index];
}

void Lcd::handleCsi(char finalByte)
{
    bool privateMode = false;
    std::vector<int> params = parseCsiParameters(privateMode);
    Screen& screen = activeScreen();
    const int first = parameter(params, 0, 1);
    const int oldCursorX = screen.cursorX;
    const int oldCursorY = screen.cursorY;

    if (privateMode) {
        if (finalByte == 'h' || finalByte == 'l') {
            const bool enabled = finalByte == 'h';
            for (int value : params) {
                if (value == 25) {
                    Screen& current = activeScreen();
                    markCell(current.cursorX, current.cursorY);
                    current.cursorVisible = enabled;
                    markCell(current.cursorX, current.cursorY);
                } else if (value == 1047 || value == 1049) {
                    if (enabled) {
                        enterAlternateScreen();
                    } else {
                        leaveAlternateScreen();
                    }
                } else if (value == 7) {
                    Screen& current = activeScreen();
                    current.autoWrap = enabled;
                    current.wrapPending = false;
                }
            }
        }
        return;
    }

    switch (finalByte) {
    case 'A':
        screen.cursorY -= first;
        screen.wrapPending = false;
        clampCursor();
        break;
    case 'B':
        screen.cursorY += first;
        screen.wrapPending = false;
        clampCursor();
        break;
    case 'C':
        screen.cursorX += first;
        screen.wrapPending = false;
        clampCursor();
        break;
    case 'D':
        screen.cursorX -= first;
        screen.wrapPending = false;
        clampCursor();
        break;
    case 'E':
        screen.cursorY += first;
        screen.cursorX = 0;
        screen.wrapPending = false;
        clampCursor();
        break;
    case 'F':
        screen.cursorY -= first;
        screen.cursorX = 0;
        screen.wrapPending = false;
        clampCursor();
        break;
    case 'G':
    case '`':
        screen.cursorX = parameter(params, 0, 1) - 1;
        screen.wrapPending = false;
        clampCursor();
        break;
    case 'd':
        screen.cursorY = parameter(params, 0, 1) - 1;
        screen.wrapPending = false;
        clampCursor();
        break;
    case 'H':
    case 'f':
        screen.cursorY = parameter(params, 0, 1) - 1;
        screen.cursorX = parameter(params, 1, 1) - 1;
        screen.wrapPending = false;
        clampCursor();
        break;
    case 'J':
        eraseDisplay(params.empty() ? 0 : params[0]);
        break;
    case 'K':
        eraseLine(params.empty() ? 0 : params[0]);
        break;
    case 'm':
        if (params.empty()) {
            currentInverse_ = false;
        }
        for (int value : params) {
            if (value == 0) {
                currentInverse_ = false;
            } else if (value == 7) {
                currentInverse_ = true;
            } else if (value == 27) {
                currentInverse_ = false;
            }
        }
        break;
    case 's':
        screen.savedX = screen.cursorX;
        screen.savedY = screen.cursorY;
        break;
    case 'u':
        screen.cursorX = screen.savedX;
        screen.cursorY = screen.savedY;
        screen.wrapPending = false;
        clampCursor();
        break;
    case 'S':
        scrollScreenUp(0, rows_ - 1, first, !alternateActive_);
        break;
    case 'T':
        scrollScreenDown(0, rows_ - 1, first);
        break;
    case 'X': {
        int count = std::min(first, columns_ - screen.cursorX);
        for (int offset = 0; offset < count; ++offset) {
            eraseCell(screen.cursorX + offset, screen.cursorY);
        }
        break;
    }
    case 'P': {
        int count = std::clamp(first, 1, columns_ - screen.cursorX);
        for (int x = screen.cursorX; x < columns_ - count; ++x) {
            screen.cells[static_cast<std::size_t>(screen.cursorY * columns_ + x)] =
                screen.cells[static_cast<std::size_t>(screen.cursorY * columns_ + x + count)];
        }
        for (int x = columns_ - count; x < columns_; ++x) {
            eraseCell(x, screen.cursorY);
        }
        markAll();
        break;
    }
    case '@': {
        int count = std::clamp(first, 1, columns_ - screen.cursorX);
        for (int x = columns_ - 1; x >= screen.cursorX + count; --x) {
            screen.cells[static_cast<std::size_t>(screen.cursorY * columns_ + x)] =
                screen.cells[static_cast<std::size_t>(screen.cursorY * columns_ + x - count)];
        }
        for (int x = screen.cursorX; x < screen.cursorX + count; ++x) {
            eraseCell(x, screen.cursorY);
        }
        markAll();
        break;
    }
    case 'L':
        scrollScreenDown(screen.cursorY, rows_ - 1, first);
        break;
    case 'M':
        scrollScreenUp(screen.cursorY, rows_ - 1, first, false);
        break;
    case 'h':
    case 'l':
        break;
    default:
        break;
    }

    markCell(oldCursorX, oldCursorY);
    markCell(screen.cursorX, screen.cursorY);
}

void Lcd::enterAlternateScreen()
{
    if (!alternateActive_) {
        alternate_ = Screen(columns_, rows_);
        alternateActive_ = true;
        viewOffset_ = 0;
        markAll();
    }
}

void Lcd::leaveAlternateScreen()
{
    if (alternateActive_) {
        alternateActive_ = false;
        viewOffset_ = 0;
        markAll();
    }
}

void Lcd::clampCursor()
{
    Screen& screen = activeScreen();
    screen.cursorX = std::clamp(screen.cursorX, 0, columns_ - 1);
    screen.cursorY = std::clamp(screen.cursorY, 0, rows_ - 1);
}

void Lcd::scroll(int lines)
{
    if (alternateActive_ || lines == 0) {
        return;
    }
    if (lines > 0) {
        viewOffset_ = std::min(scrollback_.size(), viewOffset_ + static_cast<std::size_t>(lines));
    } else {
        std::size_t amount = static_cast<std::size_t>(-(static_cast<long long>(lines)));
        if (amount >= viewOffset_) {
            viewOffset_ = 0;
        } else {
            viewOffset_ -= amount;
        }
    }
    markAll();
}

void Lcd::scrollToTop()
{
    if (!alternateActive_) {
        viewOffset_ = scrollback_.size();
        markAll();
    }
}

void Lcd::scrollToBottom()
{
    viewOffset_ = 0;
    markAll();
}

bool Lcd::isDirty() const
{
    return dirty_;
}

void Lcd::setPixel(int x, int y, uint16_t color)
{
    if (x < 0 || x >= Width || y < 0 || y >= Height) {
        return;
    }
    if (options_.rotate) {
        x = Width - 1 - x;
        y = Height - 1 - y;
    }
    framebuffer_[static_cast<std::size_t>(y * Width + x)] = color;
}

void Lcd::drawGlyph(int cellX, int cellY, uint32_t codepoint, uint16_t color)
{
    if (face_ == nullptr) {
        return;
    }

    FT_UInt glyphIndex = FT_Get_Char_Index(face_, static_cast<FT_ULong>(codepoint));
    if (glyphIndex == 0) {
        codepoint = '?';
    }
    if (FT_Load_Char(face_, static_cast<FT_ULong>(codepoint), FT_LOAD_RENDER) != 0) {
        return;
    }

    FT_GlyphSlot glyph = face_->glyph;
    FT_Bitmap& bitmap = glyph->bitmap;
    const int originX = cellX * cellWidth_;
    const int baseline = cellY * cellHeight_ + std::min(cellHeight_ - 1, (cellHeight_ * 4) / 5);
    const int glyphX = originX + glyph->bitmap_left;
    const int glyphY = baseline - glyph->bitmap_top;

    for (unsigned int y = 0; y < bitmap.rows; ++y) {
        for (unsigned int x = 0; x < bitmap.width; ++x) {
            uint8_t coverage = 0;
            if (bitmap.pixel_mode == FT_PIXEL_MODE_GRAY) {
                coverage = bitmap.buffer[y * bitmap.pitch + x];
            } else if (bitmap.pixel_mode == FT_PIXEL_MODE_MONO) {
                uint8_t byte = bitmap.buffer[y * bitmap.pitch + (x >> 3)];
                coverage = (byte & (0x80 >> (x & 7))) != 0 ? 255 : 0;
            }
            if (coverage >= 96) {
                setPixel(glyphX + static_cast<int>(x), glyphY + static_cast<int>(y), color);
            }
        }
    }
}

void Lcd::drawCell(int cellX, int cellY, const Cell& cell)
{
    const int originX = cellX * cellWidth_;
    const int originY = cellY * cellHeight_;
    const uint16_t foreground = cell.inverse ? background_ : foreground_;
    const uint16_t background = cell.inverse ? foreground_ : background_;

    for (int y = 0; y < cellHeight_; ++y) {
        for (int x = 0; x < cellWidth_; ++x) {
            setPixel(originX + x, originY + y, background);
        }
    }
    drawGlyph(cellX, cellY, cell.codepoint, foreground);
}

void Lcd::render()
{
    std::fill(framebuffer_.begin(), framebuffer_.end(), background_);
    const Screen& screen = activeScreen();

    if (alternateActive_) {
        for (int y = 0; y < rows_; ++y) {
            for (int x = 0; x < columns_; ++x) {
                drawCell(x, y, screen.cells[static_cast<std::size_t>(y * columns_ + x)]);
            }
        }
    } else {
        const std::size_t totalLines = scrollback_.size() + rows_;
        std::size_t end = totalLines - std::min(viewOffset_, scrollback_.size());
        const std::size_t visibleRows = static_cast<std::size_t>(rows_);
        std::size_t start = end >= visibleRows ? end - visibleRows : 0;

        for (int y = 0; y < rows_; ++y) {
            std::size_t lineIndex = start + static_cast<std::size_t>(y);
            if (lineIndex < scrollback_.size()) {
                const std::vector<Cell>& line = scrollback_[lineIndex];
                for (int x = 0; x < columns_; ++x) {
                    drawCell(x, y, line[static_cast<std::size_t>(x)]);
                }
            } else {
                std::size_t screenLine = lineIndex - scrollback_.size();
                if (screenLine < static_cast<std::size_t>(rows_)) {
                    for (int x = 0; x < columns_; ++x) {
                        drawCell(x, y, screen.cells[screenLine * columns_ + static_cast<std::size_t>(x)]);
                    }
                }
            }
        }
    }

    if (screen.cursorVisible && viewOffset_ == 0) {
        int cursorX = std::clamp(screen.cursorX, 0, columns_ - 1);
        int cursorY = std::clamp(screen.cursorY, 0, rows_ - 1);
        const int x0 = cursorX * cellWidth_;
        const int y0 = cursorY * cellHeight_ + cellHeight_ - 2;
        for (int y = y0; y < y0 + 2; ++y) {
            for (int x = x0; x < x0 + cellWidth_; ++x) {
                setPixel(x, y, brightForeground_);
            }
        }
    }
}

void Lcd::markCell(int x, int y)
{
    if (x < 0 || x >= columns_ || y < 0 || y >= rows_) {
        return;
    }

    int displayY = y;
    if (!alternateActive_) {
        if (viewOffset_ != 0) {
            if (static_cast<std::size_t>(y) >= static_cast<std::size_t>(rows_) -
                                                   std::min(viewOffset_, static_cast<std::size_t>(rows_))) {
                return;
            }
            displayY += static_cast<int>(viewOffset_);
        }
    }

    if (displayY < 0 || displayY >= rows_) {
        return;
    }
    dirtyCells_[static_cast<std::size_t>(displayY * columns_ + x)] = 1;
    dirty_ = true;
}

void Lcd::markAll()
{
    std::fill(dirtyCells_.begin(), dirtyCells_.end(), 1);
    dirty_ = true;
}

void Lcd::sendBitmapRegion(int x0, int y0, int x1, int y1)
{
    if (x0 < 0 || y0 < 0 || x1 >= Width || y1 >= Height || x0 > x1 || y0 > y1) {
        throw std::runtime_error("Invalid LCD bitmap region");
    }

    uint8_t header[10] = {};
    header[0] = CmdSetBitmap;
    put16le(&header[1], static_cast<uint16_t>(x0));
    put16le(&header[3], static_cast<uint16_t>(y0));
    put16le(&header[5], static_cast<uint16_t>(x1));
    put16le(&header[7], static_cast<uint16_t>(y1));
    header[9] = CmdEnd;
    sendAll(header, sizeof(header));

    const std::size_t regionWidth = static_cast<std::size_t>(x1 - x0 + 1);
    const std::size_t regionHeight = static_cast<std::size_t>(y1 - y0 + 1);
    std::vector<uint8_t> bytes;
    bytes.reserve(regionWidth * regionHeight * 2);

    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            uint16_t pixel = framebuffer_[static_cast<std::size_t>(y * Width + x)];
            bytes.push_back(static_cast<uint8_t>(pixel & 0xFF));
            bytes.push_back(static_cast<uint8_t>((pixel >> 8) & 0xFF));
        }
    }

    for (std::size_t offset = 0; offset < bytes.size(); offset += TxChunkSize) {
        const std::size_t count = std::min(TxChunkSize, bytes.size() - offset);
        sendAll(bytes.data() + offset, count);
    }
}

void Lcd::flush()
{
    if (!dirty_) {
        return;
    }

    render();
    const bool fullRefresh = std::all_of(
        dirtyCells_.begin(), dirtyCells_.end(), [](uint8_t dirty) { return dirty != 0; });
    if (fullRefresh) {
        sendBitmapRegion(0, 0, Width - 1, Height - 1);
    } else {
        for (int y = 0; y < rows_; ++y) {
            int firstColumn = columns_;
            int lastColumn = -1;
            for (int x = 0; x < columns_; ++x) {
                if (dirtyCells_[static_cast<std::size_t>(y * columns_ + x)] != 0) {
                    firstColumn = std::min(firstColumn, x);
                    lastColumn = std::max(lastColumn, x);
                }
            }
            if (lastColumn >= firstColumn) {
                int pixelX1 = (lastColumn + 1) * cellWidth_ - 1;
                if (firstColumn == 0 && lastColumn == columns_ - 1) {
                    // A full-width row refresh also clears any unused right-hand margin.
                    pixelX1 = Width - 1;
                }
                int pixelX0 = firstColumn * cellWidth_;
                int pixelY0 = y * cellHeight_;
                int pixelY1 = (y + 1) * cellHeight_ - 1;
                if (options_.rotate) {
                    const int rotatedX0 = Width - 1 - pixelX1;
                    const int rotatedX1 = Width - 1 - pixelX0;
                    const int rotatedY0 = Height - 1 - pixelY1;
                    const int rotatedY1 = Height - 1 - pixelY0;
                    pixelX0 = rotatedX0;
                    pixelX1 = rotatedX1;
                    pixelY0 = rotatedY0;
                    pixelY1 = rotatedY1;
                }
                sendBitmapRegion(pixelX0, pixelY0, pixelX1, pixelY1);
            }
        }
    }

    std::fill(dirtyCells_.begin(), dirtyCells_.end(), 0);
    dirty_ = false;
}
