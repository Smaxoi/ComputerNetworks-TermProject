// url.h - URL 解析、相對網址合併，以及「網址 -> 本機檔案路徑」的對應
#pragma once

#include <string>

struct Url {
    std::string scheme;     // "http" 或 "https"（小寫）
    std::string host;       // 主機名稱（小寫）
    int port = 80;          // 連接埠
    std::string path = "/"; // 路徑，一定以 '/' 開頭
    std::string query;      // '?' 之後的查詢字串（不含 '?'）
    bool valid = false;     // 是否為可處理的 http/https 網址

    std::string hostWithPort() const;   // 例如 "example.com" 或 "example.com:8080"
    std::string requestTarget() const;  // HTTP 請求行使用的路徑，例如 "/a/b.htm?x=1"
    std::string toString() const;       // 完整網址（不含 #fragment）
};

// 解析絕對網址（若沒有 scheme 會自動補上 http://）
Url parseUrl(const std::string& text);

// 以 base 為基準解析 href/src 中的（相對）網址；非 http(s) 連結回傳 valid = false
Url resolveUrl(const Url& base, const std::string& reference);

// 取得網址路徑最後一段的副檔名（小寫，不含點），沒有則回傳空字串
std::string urlExtension(const Url& url);

// 將網址對應成輸出目錄下的相對檔案路徑（以 '/' 分隔，UTF-8）
// 例如 http://a.com/img/x.png -> "a.com/img/x.png"；http://a.com/ -> "a.com/index.html"
std::string urlToLocalPath(const Url& url);

// 計算從 fromFile 所在目錄指向 toFile 的相對連結（已做百分比編碼，可直接寫入 HTML）
std::string makeRelativeLink(const std::string& fromFile, const std::string& toFile);
