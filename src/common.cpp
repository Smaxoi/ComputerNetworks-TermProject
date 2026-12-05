// common.cpp - 共用小工具函式的實作
#include "common.h"

#include <windows.h>

#include <cctype>
#include <cstdio>

std::string toLower(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

std::string trim(const std::string& text) {
    const char* spaces = " \t\r\n\f\v";
    size_t first = text.find_first_not_of(spaces);
    if (first == std::string::npos) return "";
    size_t last = text.find_last_not_of(spaces);
    return text.substr(first, last - first + 1);
}

std::vector<std::string> split(const std::string& text, char delimiter) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (true) {
        size_t pos = text.find(delimiter, start);
        if (pos == std::string::npos) {
            parts.push_back(text.substr(start));
            break;
        }
        parts.push_back(text.substr(start, pos - start));
        start = pos + 1;
    }
    return parts;
}

bool startsWithNoCase(const std::string& text, const std::string& prefix) {
    if (text.size() < prefix.size()) return false;
    return toLower(text.substr(0, prefix.size())) == toLower(prefix);
}

std::string formatBytes(uint64_t bytes) {
    const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1024.0 && unit < 4) {
        value /= 1024.0;
        ++unit;
    }
    char buffer[32];
    if (unit == 0) {
        std::snprintf(buffer, sizeof(buffer), "%llu B", static_cast<unsigned long long>(bytes));
    } else {
        std::snprintf(buffer, sizeof(buffer), "%.2f %s", value, units[unit]);
    }
    return buffer;
}

std::string formatDuration(double seconds) {
    if (seconds < 0) seconds = 0;
    long long total = static_cast<long long>(seconds + 0.5);
    long long h = total / 3600, m = (total % 3600) / 60, s = total % 60;
    char buffer[32];
    if (h > 0) {
        std::snprintf(buffer, sizeof(buffer), "%lld:%02lld:%02lld", h, m, s);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%02lld:%02lld", m, s);
    }
    return buffer;
}

bool parseSize(const std::string& text, uint64_t& result) {
    std::string value = toLower(trim(text));
    size_t pos = 0;
    while (pos < value.size() && (std::isdigit(static_cast<unsigned char>(value[pos])) || value[pos] == '.')) {
        ++pos;
    }
    if (pos == 0) return false;
    double number = 0;
    try {
        number = std::stod(value.substr(0, pos));
    } catch (...) {
        return false;
    }
    std::string unit = trim(value.substr(pos));
    double multiplier = 1;
    if (unit.empty() || unit == "b") multiplier = 1;
    else if (unit == "k" || unit == "kb") multiplier = 1024.0;
    else if (unit == "m" || unit == "mb") multiplier = 1024.0 * 1024.0;
    else if (unit == "g" || unit == "gb") multiplier = 1024.0 * 1024.0 * 1024.0;
    else return false;
    result = static_cast<uint64_t>(number * multiplier);
    return true;
}

std::string wideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return "";
    int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), &result[0], size, nullptr, nullptr);
    return result;
}

std::wstring utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return L"";
    int size = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), &result[0], size);
    return result;
}

fs::path pathFromUtf8(const std::string& utf8) {
    return fs::path(utf8ToWide(utf8));
}

std::string pathToUtf8(const fs::path& path) {
    return wideToUtf8(path.wstring());
}

// 解碼一個 UTF-8 字元，回傳其 Unicode 碼位與佔用的位元組數；不合法時 length = 0
static uint32_t decodeUtf8Char(const std::string& text, size_t pos, size_t& length) {
    unsigned char c = static_cast<unsigned char>(text[pos]);
    uint32_t codePoint = 0;
    size_t need = 0;
    if (c < 0x80) { length = 1; return c; }
    else if ((c & 0xE0) == 0xC0) { codePoint = c & 0x1F; need = 1; }
    else if ((c & 0xF0) == 0xE0) { codePoint = c & 0x0F; need = 2; }
    else if ((c & 0xF8) == 0xF0) { codePoint = c & 0x07; need = 3; }
    else { length = 0; return 0; }
    if (pos + need >= text.size()) { length = 0; return 0; }  // 位元組不足
    for (size_t i = 1; i <= need; ++i) {
        unsigned char next = static_cast<unsigned char>(text[pos + i]);
        if ((next & 0xC0) != 0x80) { length = 0; return 0; }
        codePoint = (codePoint << 6) | (next & 0x3F);
    }
    length = need + 1;
    return codePoint;
}

bool isValidUtf8(const std::string& text) {
    size_t pos = 0;
    while (pos < text.size()) {
        size_t length = 0;
        decodeUtf8Char(text, pos, length);
        if (length == 0) return false;
        pos += length;
    }
    return true;
}

// 判斷碼位是否為全形（在終端機上佔 2 格）的字元
static bool isWideChar(uint32_t cp) {
    return (cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF) ||
           (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) ||
           (cp >= 0xFE30 && cp <= 0xFE4F) || (cp >= 0xFF00 && cp <= 0xFF60) ||
           (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x20000 && cp <= 0x3FFFD);
}

int displayWidth(const std::string& utf8) {
    int width = 0;
    size_t pos = 0;
    while (pos < utf8.size()) {
        size_t length = 0;
        uint32_t cp = decodeUtf8Char(utf8, pos, length);
        if (length == 0) { length = 1; cp = '?'; }
        width += isWideChar(cp) ? 2 : 1;
        pos += length;
    }
    return width;
}

std::string fitWidth(const std::string& utf8, int width) {
    if (displayWidth(utf8) <= width) {
        return utf8 + std::string(width - displayWidth(utf8), ' ');
    }
    // 保留結尾部分（檔名通常在路徑最後面，較有辨識度）
    std::string result;
    int used = 3;  // "..." 的寬度
    std::vector<std::string> chars;
    size_t pos = 0;
    while (pos < utf8.size()) {
        size_t length = 0;
        decodeUtf8Char(utf8, pos, length);
        if (length == 0) length = 1;
        chars.push_back(utf8.substr(pos, length));
        pos += length;
    }
    std::string tail;
    for (size_t i = chars.size(); i-- > 0;) {
        int w = displayWidth(chars[i]);
        if (used + w > width) break;
        used += w;
        tail = chars[i] + tail;
    }
    result = "..." + tail;
    return result + std::string(width - displayWidth(result), ' ');
}
