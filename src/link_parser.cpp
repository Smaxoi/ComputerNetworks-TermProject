// link_parser.cpp - 簡易 HTML / CSS 掃描器
//
// 不建立完整的 DOM，而是逐字掃描標籤與屬性，記錄每個連結在原文中的位置，
// 之後就能只替換連結文字，其餘內容維持原樣。
#include "link_parser.h"

#include <algorithm>
#include <cctype>

#include "common.h"

namespace {

bool isSpace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

// 解碼 HTML 屬性值中常見的字元實體
std::string decodeEntities(const std::string& text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] != '&') {
            out += text[i];
            continue;
        }
        size_t semicolon = text.find(';', i);
        if (semicolon == std::string::npos || semicolon - i > 10) {
            out += text[i];
            continue;
        }
        std::string entity = text.substr(i + 1, semicolon - i - 1);
        std::string decoded;
        if (entity == "amp") decoded = "&";
        else if (entity == "quot") decoded = "\"";
        else if (entity == "apos") decoded = "'";
        else if (entity == "lt") decoded = "<";
        else if (entity == "gt") decoded = ">";
        else if (entity.size() > 1 && entity[0] == '#') {
            try {
                long code = (entity[1] == 'x' || entity[1] == 'X') ? std::stol(entity.substr(2), nullptr, 16)
                                                                     : std::stol(entity.substr(1));
                if (code > 0 && code < 128) decoded = std::string(1, static_cast<char>(code));
            } catch (...) {
            }
        }
        if (decoded.empty()) {
            out += text[i];
        } else {
            out += decoded;
            i = semicolon;
        }
    }
    return out;
}

// 判斷某個標籤的某個屬性是否為連結；回傳 0 = 不是，1 = 資源，2 = 超連結
int classifyAttribute(const std::string& tag, const std::string& attribute) {
    if (attribute == "href") {
        if (tag == "a" || tag == "area") return 2;
        if (tag == "link") return 1;  // 樣式表、網站圖示等
        return 0;
    }
    if (attribute == "src") {
        static const char* tags[] = {"img", "script", "frame", "iframe", "embed", "source",
                                     "input", "audio", "video", "track"};
        for (const char* t : tags) {
            if (tag == t) return 1;
        }
        return 0;
    }
    if (attribute == "background") return (tag == "body" || tag == "table" || tag == "td" || tag == "th") ? 1 : 0;
    if (attribute == "data") return tag == "object" ? 1 : 0;
    if (attribute == "poster") return tag == "video" ? 1 : 0;
    return 0;
}

// 在 css[from, to) 範圍內尋找 url(...) 與 @import "..."，位置以整份文件為準
void scanCss(const std::string& text, const std::string& lower, size_t from, size_t to, std::vector<LinkRef>& out) {
    size_t i = from;
    while (i < to) {
        if (lower.compare(i, 2, "/*") == 0) {  // 跳過註解
            size_t end = lower.find("*/", i + 2);
            i = (end == std::string::npos || end >= to) ? to : end + 2;
            continue;
        }
        bool isUrl = lower.compare(i, 4, "url(") == 0;
        bool isImport = lower.compare(i, 7, "@import") == 0;
        if (!isUrl && !isImport) {
            ++i;
            continue;
        }
        size_t j = i + (isUrl ? 4 : 7);
        while (j < to && isSpace(text[j])) ++j;
        if (j >= to) break;
        size_t valueBegin, valueEnd;
        char quote = text[j];
        if (quote == '"' || quote == '\'') {
            valueBegin = j + 1;
            valueEnd = text.find(quote, valueBegin);
            if (valueEnd == std::string::npos || valueEnd > to) break;
        } else if (isUrl) {
            valueBegin = j;
            valueEnd = text.find(')', valueBegin);
            if (valueEnd == std::string::npos || valueEnd > to) break;
            while (valueEnd > valueBegin && isSpace(text[valueEnd - 1])) --valueEnd;
        } else {
            i = j;  // @import url(...) 交給下一輪的 url( 處理
            continue;
        }
        LinkRef link;
        link.begin = valueBegin;
        link.end = valueEnd;
        link.value = text.substr(valueBegin, valueEnd - valueBegin);
        link.navigation = false;
        out.push_back(link);
        i = valueEnd + 1;
    }
}

}  // namespace

std::vector<LinkRef> extractHtmlLinks(const std::string& html) {
    std::vector<LinkRef> links;
    const std::string lower = toLower(html);  // 用來做不分大小寫的搜尋，長度與原文相同
    const size_t n = html.size();
    size_t i = 0;

    while (i < n) {
        if (html[i] != '<') {
            ++i;
            continue;
        }
        if (html.compare(i, 4, "<!--") == 0) {  // 跳過 HTML 註解
            size_t end = html.find("-->", i + 4);
            i = (end == std::string::npos) ? n : end + 3;
            continue;
        }
        size_t j = i + 1;
        bool closingTag = (j < n && html[j] == '/');
        if (closingTag) ++j;
        if (j >= n || !std::isalpha(static_cast<unsigned char>(html[j]))) {
            ++i;  // 不是標籤（例如 <!DOCTYPE> 或單獨的 '<'）
            continue;
        }

        // 讀取標籤名稱
        size_t nameBegin = j;
        while (j < n && (std::isalnum(static_cast<unsigned char>(html[j])) || html[j] == '-' || html[j] == ':')) ++j;
        std::string tag = lower.substr(nameBegin, j - nameBegin);

        // 逐一讀取屬性：name、name=value、name="value"、name='value'
        while (j < n) {
            while (j < n && (isSpace(html[j]) || html[j] == '/')) ++j;
            if (j >= n || html[j] == '>') break;
            size_t attrBegin = j;
            while (j < n && !isSpace(html[j]) && html[j] != '=' && html[j] != '>' && html[j] != '/') ++j;
            if (j == attrBegin) {
                ++j;
                continue;
            }
            std::string attribute = lower.substr(attrBegin, j - attrBegin);
            while (j < n && isSpace(html[j])) ++j;
            if (j >= n || html[j] != '=') continue;  // 沒有值的屬性
            ++j;
            while (j < n && isSpace(html[j])) ++j;
            if (j >= n) break;

            size_t valueBegin, valueEnd;
            if (html[j] == '"' || html[j] == '\'') {
                char quote = html[j];
                valueBegin = j + 1;
                valueEnd = html.find(quote, valueBegin);
                if (valueEnd == std::string::npos) valueEnd = n;
                j = (valueEnd < n) ? valueEnd + 1 : n;
            } else {
                valueBegin = j;
                while (j < n && !isSpace(html[j]) && html[j] != '>') ++j;
                valueEnd = j;
            }
            if (closingTag) continue;

            int kind = classifyAttribute(tag, attribute);
            if (kind != 0) {
                LinkRef link;
                link.begin = valueBegin;
                link.end = valueEnd;
                link.value = decodeEntities(html.substr(valueBegin, valueEnd - valueBegin));
                link.navigation = (kind == 2);
                links.push_back(link);
            } else if (attribute == "style") {
                scanCss(html, lower, valueBegin, valueEnd, links);  // 行內樣式中的 url(...)
            }
        }
        size_t tagEnd = (j < n) ? j + 1 : n;

        // <style> 內容視為 CSS；<script> 內容直接略過
        if (!closingTag && (tag == "style" || tag == "script")) {
            size_t close = lower.find("</" + tag, tagEnd);
            if (close == std::string::npos) close = n;
            if (tag == "style") scanCss(html, lower, tagEnd, close, links);
            i = close;
            continue;
        }
        i = tagEnd;
    }
    return links;
}

std::vector<LinkRef> extractCssLinks(const std::string& css) {
    std::vector<LinkRef> links;
    scanCss(css, toLower(css), 0, css.size(), links);
    return links;
}

std::string applyReplacements(const std::string& text, std::vector<Replacement> replacements) {
    std::sort(replacements.begin(), replacements.end(),
              [](const Replacement& a, const Replacement& b) { return a.begin < b.begin; });
    std::string out;
    size_t position = 0;
    for (const Replacement& r : replacements) {
        if (r.begin < position || r.end > text.size()) continue;  // 重疊或超出範圍的忽略
        out.append(text, position, r.begin - position);
        out += r.replacement;
        position = r.end;
    }
    out.append(text, position, std::string::npos);
    return out;
}
