// http_client.cpp - 以 Winsock 實作的簡易 HTTP/1.1 用戶端
//
// 流程：DNS 查詢 -> TCP 連線（非阻塞 + select 逾時）-> 送出 GET 請求
//       -> 讀取狀態行與標頭 -> 依 Content-Length / chunked / 連線關閉 讀取內容
#include "http_client.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <chrono>
#include <stdexcept>

#include "common.h"

namespace {

const int kConnectTimeoutMs = 10000;  // 連線逾時
const int kReceiveTimeoutMs = 20000;  // 等待資料逾時
const int kPollIntervalMs = 200;      // 每 200ms 檢查一次是否要停止
const int kMaxRedirects = 5;          // 最多跟隨幾次重新導向

// 使用者要求停止時丟出（與一般錯誤分開處理）
struct StopRequested {};

// 一般的 HTTP / 網路錯誤
struct HttpError : std::runtime_error {
    explicit HttpError(const std::string& message) : std::runtime_error(message) {}
};

// 包裝一條 TCP 連線，解構時自動關閉 socket
class TcpConnection {
public:
    explicit TcpConnection(const std::atomic<bool>& stop) : stop_(stop) {}
    ~TcpConnection() {
        if (socket_ != INVALID_SOCKET) closesocket(socket_);
    }
    TcpConnection(const TcpConnection&) = delete;
    TcpConnection& operator=(const TcpConnection&) = delete;

    // 解析主機名稱並建立連線（逐一嘗試 DNS 回傳的位址）
    void connectTo(const std::string& host, int port) {
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;
        addrinfo* addresses = nullptr;
        if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &addresses) != 0) {
            throw HttpError("無法解析主機名稱 " + host);
        }
        std::string lastError = "無法連線到 " + host;
        for (addrinfo* addr = addresses; addr != nullptr; addr = addr->ai_next) {
            SOCKET s = socket(addr->ai_family, addr->ai_socktype, addr->ai_protocol);
            if (s == INVALID_SOCKET) continue;
            u_long nonBlocking = 1;
            ioctlsocket(s, FIONBIO, &nonBlocking);  // 設為非阻塞，才能隨時檢查停止旗標

            bool connected = (connect(s, addr->ai_addr, static_cast<int>(addr->ai_addrlen)) == 0);
            if (!connected && WSAGetLastError() == WSAEWOULDBLOCK) {
                connected = waitConnect(s, lastError);
            }
            if (connected) {
                socket_ = s;
                break;
            }
            closesocket(s);
        }
        freeaddrinfo(addresses);
        if (socket_ == INVALID_SOCKET) throw HttpError(lastError);
    }

    // 送出全部資料
    void sendAll(const std::string& data) {
        size_t sent = 0;
        while (sent < data.size()) {
            waitReady(false);
            int n = send(socket_, data.data() + sent, static_cast<int>(data.size() - sent), 0);
            if (n == SOCKET_ERROR) {
                if (WSAGetLastError() == WSAEWOULDBLOCK) continue;
                throw HttpError("傳送請求失敗");
            }
            sent += static_cast<size_t>(n);
        }
    }

    // 接收資料；回傳收到的位元組數，0 表示對方已關閉連線
    int receive(char* buffer, int capacity) {
        while (true) {
            waitReady(true);
            int n = recv(socket_, buffer, capacity, 0);
            if (n >= 0) return n;
            if (WSAGetLastError() != WSAEWOULDBLOCK) throw HttpError("接收資料失敗");
        }
    }

private:
    // 等待非阻塞 connect 完成
    bool waitConnect(SOCKET s, std::string& error) {
        auto start = std::chrono::steady_clock::now();
        while (true) {
            if (stop_) {
                closesocket(s);
                throw StopRequested();
            }
            fd_set writeSet, errorSet;
            FD_ZERO(&writeSet);
            FD_ZERO(&errorSet);
            FD_SET(s, &writeSet);
            FD_SET(s, &errorSet);
            timeval tv{0, kPollIntervalMs * 1000};
            int ready = select(0, nullptr, &writeSet, &errorSet, &tv);
            if (ready > 0) {
                int socketError = 0;
                int length = sizeof(socketError);
                getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&socketError), &length);
                if (FD_ISSET(s, &errorSet) || socketError != 0) {
                    error = "連線被拒絕或無法連線";
                    return false;
                }
                return true;
            }
            if (ready == SOCKET_ERROR) return false;
            if (elapsedMs(start) > kConnectTimeoutMs) {
                error = "連線逾時";
                return false;
            }
        }
    }

    // 以 select 等待 socket 可讀 / 可寫，期間持續檢查停止旗標與逾時
    void waitReady(bool forRead) {
        auto start = std::chrono::steady_clock::now();
        while (true) {
            if (stop_) throw StopRequested();
            fd_set set;
            FD_ZERO(&set);
            FD_SET(socket_, &set);
            timeval tv{0, kPollIntervalMs * 1000};
            int ready = forRead ? select(0, &set, nullptr, nullptr, &tv) : select(0, nullptr, &set, nullptr, &tv);
            if (ready > 0) return;
            if (ready == SOCKET_ERROR) throw HttpError("socket 錯誤");
            if (elapsedMs(start) > kReceiveTimeoutMs) throw HttpError("等待伺服器回應逾時");
        }
    }

    static long long elapsedMs(std::chrono::steady_clock::time_point start) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    }

    const std::atomic<bool>& stop_;
    SOCKET socket_ = INVALID_SOCKET;
};

// 在 TCP 連線上提供「讀一行」、「讀固定長度」等功能的緩衝讀取器
class ResponseReader {
public:
    explicit ResponseReader(TcpConnection& connection) : connection_(connection) {}

    // 讀取一行（以 CRLF 或 LF 結尾），回傳不含換行字元的內容
    std::string readLine() {
        while (true) {
            size_t end = buffer_.find('\n', position_);
            if (end != std::string::npos) {
                std::string line = buffer_.substr(position_, end - position_);
                position_ = end + 1;
                if (!line.empty() && line.back() == '\r') line.pop_back();
                return line;
            }
            if (buffer_.size() - position_ > 64 * 1024) throw HttpError("回應標頭過長");
            if (!fill()) throw HttpError("連線在回應完成前被關閉");
        }
    }

    // 讀取剛好 length 個位元組並交給 sink
    template <typename Sink>
    void readExact(uint64_t length, Sink&& sink) {
        while (length > 0) {
            if (position_ >= buffer_.size() && !fill()) throw HttpError("內容不完整，連線被提前關閉");
            size_t available = buffer_.size() - position_;
            size_t take = static_cast<size_t>(std::min<uint64_t>(available, length));
            sink(buffer_.data() + position_, take);
            position_ += take;
            length -= take;
        }
    }

    // 一直讀到伺服器關閉連線為止（沒有 Content-Length 時使用）
    template <typename Sink>
    void readUntilClose(Sink&& sink) {
        while (true) {
            if (position_ < buffer_.size()) {
                sink(buffer_.data() + position_, buffer_.size() - position_);
                position_ = buffer_.size();
            }
            if (!fill()) return;
        }
    }

private:
    // 從 socket 再讀一批資料進緩衝區；連線關閉時回傳 false
    bool fill() {
        if (position_ > 0 && position_ == buffer_.size()) {
            buffer_.clear();
            position_ = 0;
        }
        char chunk[16384];
        int n = connection_.receive(chunk, sizeof(chunk));
        if (n == 0) return false;
        buffer_.append(chunk, static_cast<size_t>(n));
        return true;
    }

    TcpConnection& connection_;
    std::string buffer_;
    size_t position_ = 0;
};

// 回應的狀態行與標頭
struct ResponseHead {
    int statusCode = 0;
    std::string reason;
    std::map<std::string, std::string> headers;  // 標頭名稱一律轉小寫

    std::string header(const std::string& name) const {
        auto it = headers.find(name);
        return it == headers.end() ? "" : it->second;
    }
};

// 組出 HTTP GET 請求訊息
std::string buildRequest(const Url& url) {
    std::string request;
    request += "GET " + url.requestTarget() + " HTTP/1.1\r\n";
    request += "Host: " + url.hostWithPort() + "\r\n";
    request += "User-Agent: WebDL/1.0 (Computer Networks Term Project)\r\n";
    request += "Accept: */*\r\n";
    request += "Accept-Encoding: identity\r\n";  // 要求不壓縮，直接取得原始內容
    request += "Connection: close\r\n";          // 一個連線只處理一個請求
    request += "\r\n";
    return request;
}

// 讀取並解析狀態行與標頭（略過 1xx 暫時性回應）
ResponseHead readHead(ResponseReader& reader) {
    while (true) {
        ResponseHead head;
        std::string statusLine = reader.readLine();
        // 狀態行格式：HTTP/1.1 200 OK
        if (statusLine.compare(0, 5, "HTTP/") != 0) throw HttpError("不是合法的 HTTP 回應");
        size_t space1 = statusLine.find(' ');
        if (space1 == std::string::npos) throw HttpError("狀態行格式錯誤");
        size_t space2 = statusLine.find(' ', space1 + 1);
        try {
            head.statusCode = std::stoi(statusLine.substr(space1 + 1, space2 - space1 - 1));
        } catch (...) {
            throw HttpError("狀態碼格式錯誤");
        }
        head.reason = (space2 == std::string::npos) ? "" : statusLine.substr(space2 + 1);

        // 標頭格式：Name: value，直到空行為止
        while (true) {
            std::string line = reader.readLine();
            if (line.empty()) break;
            size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            std::string name = toLower(trim(line.substr(0, colon)));
            std::string value = trim(line.substr(colon + 1));
            if (head.headers.count(name)) {
                head.headers[name] += ", " + value;
            } else {
                head.headers[name] = value;
            }
        }
        if (head.statusCode >= 100 && head.statusCode < 200) continue;  // 例如 100 Continue
        return head;
    }
}

// 依照標頭決定內容的傳輸方式並讀取
template <typename Sink>
void readBody(ResponseReader& reader, const ResponseHead& head, Sink&& sink) {
    if (head.statusCode == 204 || head.statusCode == 304) return;  // 沒有內容

    if (toLower(head.header("transfer-encoding")).find("chunked") != std::string::npos) {
        // chunked 編碼：每段以「16 進位長度\r\n 內容\r\n」傳送，長度 0 代表結束
        while (true) {
            std::string sizeLine = trim(reader.readLine());
            size_t semicolon = sizeLine.find(';');  // 忽略 chunk extension
            if (semicolon != std::string::npos) sizeLine = sizeLine.substr(0, semicolon);
            uint64_t chunkSize = 0;
            try {
                chunkSize = std::stoull(sizeLine, nullptr, 16);
            } catch (...) {
                throw HttpError("chunk 長度格式錯誤");
            }
            if (chunkSize == 0) {
                while (!reader.readLine().empty()) {}  // 讀掉 trailer 標頭
                return;
            }
            reader.readExact(chunkSize, sink);
            reader.readLine();  // 每段內容後面的 CRLF
        }
    }

    std::string lengthText = head.header("content-length");
    if (!lengthText.empty()) {
        uint64_t length = 0;
        try {
            length = std::stoull(lengthText);
        } catch (...) {
            throw HttpError("Content-Length 格式錯誤");
        }
        reader.readExact(length, sink);
        return;
    }
    reader.readUntilClose(sink);  // 沒有長度資訊：讀到連線關閉為止
}

}  // namespace

bool initNetwork() {
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
}

void cleanupNetwork() {
    WSACleanup();
}

FetchResult httpGet(const Url& url, const std::atomic<bool>& stop, const FetchHandler& handler,
                    ResponseInfo& info, std::string& error) {
    try {
        Url current = url;
        for (int redirect = 0; redirect <= kMaxRedirects; ++redirect) {
            if (current.scheme != "http") throw HttpError("不支援 " + current.scheme + " 協定");

            TcpConnection connection(stop);
            connection.connectTo(current.host, current.port);
            connection.sendAll(buildRequest(current));

            ResponseReader reader(connection);
            ResponseHead head = readHead(reader);

            // 3xx 重新導向：依 Location 標頭改抓新網址
            bool isRedirect = head.statusCode == 301 || head.statusCode == 302 || head.statusCode == 303 ||
                              head.statusCode == 307 || head.statusCode == 308;
            if (isRedirect && !head.header("location").empty()) {
                Url next = resolveUrl(current, head.header("location"));
                if (!next.valid || (handler.onRedirect && !handler.onRedirect(next))) {
                    error = "重新導向至不下載的網址 " + next.toString();
                    return FetchResult::Skipped;
                }
                current = next;
                continue;
            }
            if (head.statusCode < 200 || head.statusCode >= 300) {
                throw HttpError("HTTP " + std::to_string(head.statusCode) + " " + head.reason);
            }

            info.statusCode = head.statusCode;
            info.contentType = head.header("content-type");
            info.finalUrl = current;
            info.contentLength = -1;
            bool chunked = toLower(head.header("transfer-encoding")).find("chunked") != std::string::npos;
            if (!chunked && !head.header("content-length").empty()) {
                try {
                    info.contentLength = static_cast<int64_t>(std::stoull(head.header("content-length")));
                } catch (...) {
                    info.contentLength = -1;
                }
            }
            if (handler.onHeaders && !handler.onHeaders(info)) {
                return FetchResult::Skipped;
            }
            readBody(reader, head, [&](const char* data, size_t size) { handler.onData(data, size); });
            return FetchResult::Ok;
        }
        throw HttpError("重新導向次數過多");
    } catch (const StopRequested&) {
        return FetchResult::Stopped;
    } catch (const std::exception& e) {
        error = e.what();
        return FetchResult::Failed;
    }
}
