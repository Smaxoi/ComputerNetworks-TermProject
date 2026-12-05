// common.h - 共用的小工具函式（字串處理、格式化輸出、編碼轉換）
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

// 轉成小寫（僅處理 ASCII）
std::string toLower(std::string text);

// 去除前後空白字元
std::string trim(const std::string& text);

// 以指定字元切割字串（保留空字串）
std::vector<std::string> split(const std::string& text, char delimiter);

// 判斷字串是否以 prefix 開頭（不分大小寫）
bool startsWithNoCase(const std::string& text, const std::string& prefix);

// 將位元組數格式化為人類可讀的單位，例如 "1.25 MB"
std::string formatBytes(uint64_t bytes);

// 將秒數格式化為 "hh:mm:ss" 或 "mm:ss"
std::string formatDuration(double seconds);

// 解析大小字串，例如 "100KB"、"2MB"、"512"（無單位視為 Bytes）
bool parseSize(const std::string& text, uint64_t& result);

// UTF-8 字串與 Windows 寬字元字串互轉
std::string wideToUtf8(const std::wstring& wide);
std::wstring utf8ToWide(const std::string& utf8);

// 由 UTF-8 字串建立檔案路徑（避免被系統 ANSI 編碼誤判）
fs::path pathFromUtf8(const std::string& utf8);
std::string pathToUtf8(const fs::path& path);

// 檢查位元組序列是否為合法 UTF-8
bool isValidUtf8(const std::string& text);

// 計算字串在終端機上的顯示寬度（中日韓字元算 2 格）
int displayWidth(const std::string& utf8);

// 依顯示寬度截斷字串（超出時以 "..." 結尾），並補空白到指定寬度
std::string fitWidth(const std::string& utf8, int width);
