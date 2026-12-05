// link_parser.h - 從 HTML / CSS 內容找出連結，並在儲存前改寫連結
#pragma once

#include <string>
#include <vector>

// 文件中找到的一個連結
struct LinkRef {
    size_t begin = 0;         // 連結文字在原始內容中的起點
    size_t end = 0;           // 連結文字在原始內容中的終點（不含）
    std::string value;        // 連結內容（已解碼 HTML 實體，例如 &amp; -> &）
    bool navigation = false;  // true：<a>/<area> 超連結（遞迴深度 +1）；false：網頁所需資源（圖片、CSS...）
};

// 一筆替換：把 [begin, end) 換成 replacement
struct Replacement {
    size_t begin = 0;
    size_t end = 0;
    std::string replacement;
};

// 找出 HTML 中的連結（href、src、background 等屬性，以及 <style> / style 屬性中的 CSS 連結）
std::vector<LinkRef> extractHtmlLinks(const std::string& html);

// 找出 CSS 中的連結（url(...) 與 @import）
std::vector<LinkRef> extractCssLinks(const std::string& css);

// 依照替換清單產生新的內容
std::string applyReplacements(const std::string& text, std::vector<Replacement> replacements);
