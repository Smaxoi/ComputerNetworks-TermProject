// url.cpp - URL 處理的實作
#include "url.h"

#include <cctype>
#include <vector>

#include "common.h"

namespace {

// 將路徑或查詢字串中不能直接放進 HTTP 請求行的字元做百分比編碼（已存在的 %XX 保持不變）
std::string encodeForRequest(const std::string& text) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        if (c <= 0x20 || c >= 0x7F || c == '"' || c == '<' || c == '>') {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 0x0F];
        } else {
            out += static_cast<char>(c);
        }
    }
    return out;
}

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// 百分比解碼；若解碼結果不是合法 UTF-8（例如 Big5），就保留原字串
std::string percentDecode(const std::string& text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size() && hexValue(text[i + 1]) >= 0 && hexValue(text[i + 2]) >= 0) {
            out += static_cast<char>(hexValue(text[i + 1]) * 16 + hexValue(text[i + 2]));
            i += 2;
        } else {
            out += text[i];
        }
    }
    if (!isValidUtf8(out) || out.find('\0') != std::string::npos) return text;
    return out;
}

// 移除路徑中的 "." 與 ".." 片段（RFC 3986 5.2.4 的簡化版）
std::string removeDotSegments(const std::string& path) {
    std::vector<std::string> parts = split(path.substr(1), '/');  // path 以 '/' 開頭
    std::vector<std::string> stack;
    bool trailingSlash = false;
    for (size_t i = 0; i < parts.size(); ++i) {
        const std::string& part = parts[i];
        bool isLast = (i + 1 == parts.size());
        if (part == ".") {
            trailingSlash = isLast;
        } else if (part == "..") {
            if (!stack.empty()) stack.pop_back();
            trailingSlash = isLast;
        } else {
            stack.push_back(part);
            trailingSlash = false;
        }
    }
    std::string result;
    for (const std::string& part : stack) result += "/" + part;
    if (result.empty() || trailingSlash) result += "/";
    return result;
}

// Windows 檔名不允許的字元換成 '_'，並避開保留裝置名稱（CON、NUL...）
std::string sanitizeSegment(const std::string& segment) {
    std::string out;
    for (unsigned char c : segment) {
        if (c < 0x20 || c == '<' || c == '>' || c == ':' || c == '"' || c == '/' ||
            c == '\\' || c == '|' || c == '?' || c == '*') {
            out += '_';
        } else {
            out += static_cast<char>(c);
        }
    }
    if (out.empty()) out = "_";
    if (out.back() == '.' || out.back() == ' ') out.back() = '_';

    std::string stem = toLower(out.substr(0, out.find('.')));
    static const char* reserved[] = {"con", "prn", "aux", "nul", "com1", "com2", "com3", "com4",
                                     "com5", "com6", "com7", "com8", "com9", "lpt1", "lpt2", "lpt3"};
    for (const char* name : reserved) {
        if (stem == name) return "_" + out;
    }
    // 避免單一路徑片段過長（保留在 UTF-8 字元邊界）
    if (out.size() > 100) {
        size_t cut = 100;
        while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;
        out = out.substr(0, cut);
    }
    return out;
}

// 動態網頁的副檔名：存到本機時要補上 .html 才能用瀏覽器開啟
bool isDynamicExtension(const std::string& ext) {
    return ext == "php" || ext == "asp" || ext == "aspx" || ext == "jsp" || ext == "cgi" || ext == "pl";
}

}  // namespace

std::string Url::hostWithPort() const {
    int defaultPort = (scheme == "https") ? 443 : 80;
    return port == defaultPort ? host : host + ":" + std::to_string(port);
}

std::string Url::requestTarget() const {
    std::string target = encodeForRequest(path.empty() ? "/" : path);
    if (!query.empty()) target += "?" + encodeForRequest(query);
    return target;
}

std::string Url::toString() const {
    return scheme + "://" + hostWithPort() + path + (query.empty() ? "" : "?" + query);
}

Url parseUrl(const std::string& input) {
    Url url;
    std::string text = trim(input);
    size_t hashPos = text.find('#');
    if (hashPos != std::string::npos) text = text.substr(0, hashPos);

    size_t schemeEnd = text.find("://");
    if (schemeEnd == std::string::npos) {
        text = "http://" + text;  // 使用者省略 http:// 時自動補上
        schemeEnd = 4;
    }
    url.scheme = toLower(text.substr(0, schemeEnd));
    std::string rest = text.substr(schemeEnd + 3);

    size_t authorityEnd = rest.find_first_of("/?");
    std::string authority = rest.substr(0, authorityEnd);
    std::string pathAndQuery = (authorityEnd == std::string::npos) ? "" : rest.substr(authorityEnd);

    size_t at = authority.rfind('@');  // 去除帳號密碼部分
    if (at != std::string::npos) authority = authority.substr(at + 1);

    url.port = (url.scheme == "https") ? 443 : 80;
    size_t colon = authority.rfind(':');
    if (colon != std::string::npos && authority.find(']') == std::string::npos) {
        std::string portText = authority.substr(colon + 1);
        authority = authority.substr(0, colon);
        if (!portText.empty()) {
            try {
                url.port = std::stoi(portText);
            } catch (...) {
                return url;  // valid = false
            }
        }
    }
    url.host = toLower(authority);

    size_t queryPos = pathAndQuery.find('?');
    if (queryPos != std::string::npos) {
        url.query = pathAndQuery.substr(queryPos + 1);
        pathAndQuery = pathAndQuery.substr(0, queryPos);
    }
    url.path = pathAndQuery.empty() ? "/" : removeDotSegments(pathAndQuery);
    url.valid = !url.host.empty() && (url.scheme == "http" || url.scheme == "https") &&
                url.port > 0 && url.port < 65536;
    return url;
}

Url resolveUrl(const Url& base, const std::string& reference) {
    std::string ref = trim(reference);
    size_t hashPos = ref.find('#');
    if (hashPos != std::string::npos) ref = ref.substr(0, hashPos);
    if (ref.empty()) return base;

    // 檢查是否帶有 scheme，例如 "http:"、"mailto:"、"javascript:"
    size_t colon = ref.find(':');
    size_t firstSpecial = ref.find_first_of("/?");
    if (colon != std::string::npos && (firstSpecial == std::string::npos || colon < firstSpecial)) {
        bool schemeChars = std::isalpha(static_cast<unsigned char>(ref[0])) != 0;
        for (size_t i = 0; i < colon && schemeChars; ++i) {
            char c = ref[i];
            schemeChars = std::isalnum(static_cast<unsigned char>(c)) || c == '+' || c == '-' || c == '.';
        }
        if (schemeChars) {
            std::string scheme = toLower(ref.substr(0, colon));
            if (scheme == "http" || scheme == "https") return parseUrl(ref);
            Url other;  // 其他協定（mailto、javascript、data...）不處理
            other.scheme = scheme;
            return other;
        }
    }
    if (ref.compare(0, 2, "//") == 0) return parseUrl(base.scheme + ":" + ref);

    Url result = base;
    std::string refPath = ref, refQuery;
    bool hasQuery = false;
    size_t queryPos = ref.find('?');
    if (queryPos != std::string::npos) {
        refPath = ref.substr(0, queryPos);
        refQuery = ref.substr(queryPos + 1);
        hasQuery = true;
    }
    if (refPath.empty()) {
        result.query = hasQuery ? refQuery : base.query;
        return result;
    }
    if (refPath[0] == '/') {
        result.path = removeDotSegments(refPath);
    } else {
        std::string baseDir = base.path.substr(0, base.path.rfind('/') + 1);
        result.path = removeDotSegments(baseDir + refPath);
    }
    result.query = refQuery;
    return result;
}

std::string urlExtension(const Url& url) {
    std::string last = url.path.substr(url.path.rfind('/') + 1);
    size_t dot = last.rfind('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 == last.size()) return "";
    return toLower(last.substr(dot + 1));
}

std::string urlToLocalPath(const Url& url) {
    // 第一層目錄為主機名稱（非預設埠時加上 _埠號）
    std::string result = sanitizeSegment(url.host);
    int defaultPort = (url.scheme == "https") ? 443 : 80;
    if (url.port != defaultPort) result += "_" + std::to_string(url.port);

    std::vector<std::string> segments = split(url.path.substr(1), '/');
    std::string fileName = segments.back();
    segments.pop_back();
    for (const std::string& segment : segments) {
        result += "/" + sanitizeSegment(percentDecode(segment));
    }

    if (fileName.empty()) fileName = "index.html";  // 目錄網址存成 index.html
    fileName = percentDecode(fileName);

    // 拆出主檔名與副檔名，將查詢字串放在副檔名之前，例如 pic.jpg?v=2 -> pic@v=2.jpg
    std::string stem = fileName, ext;
    size_t dot = fileName.rfind('.');
    if (dot != std::string::npos && dot > 0 && fileName.size() - dot - 1 <= 5) {
        stem = fileName.substr(0, dot);
        ext = toLower(fileName.substr(dot + 1));
    }
    if (!url.query.empty()) stem += "@" + percentDecode(url.query);
    if (ext.empty() || isDynamicExtension(ext)) {
        if (!ext.empty()) stem += "." + ext;
        ext = "html";  // 沒有副檔名或動態網頁，以 .html 儲存
    }
    result += "/" + sanitizeSegment(stem) + "." + ext;
    return result;
}

std::string makeRelativeLink(const std::string& fromFile, const std::string& toFile) {
    std::vector<std::string> fromParts = split(fromFile, '/');
    std::vector<std::string> toParts = split(toFile, '/');
    fromParts.pop_back();  // 只需要來源檔案所在的目錄

    size_t common = 0;
    while (common < fromParts.size() && common + 1 < toParts.size() && fromParts[common] == toParts[common]) {
        ++common;
    }
    std::string relative;
    for (size_t i = common; i < fromParts.size(); ++i) relative += "../";
    for (size_t i = common; i < toParts.size(); ++i) {
        relative += toParts[i];
        if (i + 1 < toParts.size()) relative += "/";
    }

    // 百分比編碼：瀏覽器開啟本機檔案時會先解碼，再到磁碟上尋找檔案
    static const char* hex = "0123456789ABCDEF";
    std::string encoded;
    for (unsigned char c : relative) {
        if (std::isalnum(c) || std::string("/-._~!$'()*+,;=@").find(static_cast<char>(c)) != std::string::npos) {
            encoded += static_cast<char>(c);
        } else {
            encoded += '%';
            encoded += hex[c >> 4];
            encoded += hex[c & 0x0F];
        }
    }
    return encoded;
}
