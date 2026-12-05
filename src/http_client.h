// http_client.h - 自行以 Winsock socket 產生 HTTP request 並解析 HTTP response
// （依題目規定，不使用任何現成的 HTTP 函式庫）
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>

#include "url.h"

// 取得回應標頭後提供給呼叫端的資訊
struct ResponseInfo {
    int statusCode = 0;
    std::string contentType;          // Content-Type（可能為空）
    int64_t contentLength = -1;       // Content-Length，-1 表示未知（例如 chunked 編碼）
    Url finalUrl;                     // 經過重新導向後的實際網址
};

// 下載過程中的回呼函式
struct FetchHandler {
    // 遇到重新導向時呼叫，回傳 false 表示不跟隨（例如導向外部網站）
    std::function<bool(const Url& next)> onRedirect;
    // 收到最終回應標頭時呼叫，回傳 false 表示不需要此物件（中止下載）
    std::function<bool(const ResponseInfo& info)> onHeaders;
    // 每收到一段內容時呼叫
    std::function<void(const char* data, size_t size)> onData;
};

enum class FetchResult {
    Ok,       // 下載完成
    Skipped,  // 呼叫端決定不下載（篩選條件不符或重新導向至範圍外）
    Stopped,  // 使用者中途停止
    Failed    // 發生錯誤（連線失敗、HTTP 錯誤碼等）
};

// 程式啟動 / 結束時初始化與釋放 Winsock
bool initNetwork();
void cleanupNetwork();

// 以 HTTP/1.1 GET 下載指定網址；stop 變成 true 時會盡快中止
// info 會填入回應資訊，error 為失敗或略過的原因
FetchResult httpGet(const Url& url, const std::atomic<bool>& stop, const FetchHandler& handler,
                    ResponseInfo& info, std::string& error);
