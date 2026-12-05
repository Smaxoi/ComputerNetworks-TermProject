// downloader.cpp - 網站下載器的核心邏輯
//
// 下載順序採「逐層」（廣度優先）：同一深度的物件全部處理完，才開始下一個深度，
// 確保每個網址都以最小的深度被記錄，遞迴深度的限制才會正確。
// 多個工作執行緒同時從佇列取出物件下載，數量由 maxConcurrent 限制。
//
// 下載狀態會即時寫入輸出目錄的 .webdl_state.txt（只附加不覆寫），
// 停止後可以依此繼續（略過已成功的物件）或重新下載（先刪除已下載的物件）。
#include "downloader.h"

#include <algorithm>
#include <sstream>

#include "http_client.h"
#include "link_parser.h"

namespace {

const char* kStateFileName = ".webdl_state.txt";
const char* kStateHeader = "#WEBDL-STATE 1";
const size_t kMaxEvents = 8;

// 將檔案類型名稱正規化（jpeg 視為 jpg、htm 視為 html）
std::string normalizeType(std::string ext) {
    ext = toLower(trim(ext));
    if (!ext.empty() && ext[0] == '.') ext = ext.substr(1);
    if (ext == "jpeg") return "jpg";
    if (ext == "htm") return "html";
    return ext;
}

// 由 Content-Type 推測副檔名（網址沒有副檔名時使用）
std::string typeFromContentType(const std::string& contentType) {
    std::string type = toLower(contentType.substr(0, contentType.find(';')));
    type = trim(type);
    static const std::map<std::string, std::string> table = {
        {"text/html", "html"},       {"text/css", "css"},          {"text/plain", "txt"},
        {"image/jpeg", "jpg"},       {"image/png", "png"},         {"image/gif", "gif"},
        {"image/webp", "webp"},      {"image/svg+xml", "svg"},     {"image/x-icon", "ico"},
        {"application/pdf", "pdf"},  {"application/javascript", "js"}, {"text/javascript", "js"},
    };
    auto it = table.find(type);
    if (it != table.end()) return it->second;
    size_t slash = type.find('/');
    return slash == std::string::npos ? "" : type.substr(slash + 1);
}

// 網頁類（需要解析連結）的副檔名
bool isPageType(const std::string& ext) {
    return ext == "html" || ext == "htm" || ext == "css" || ext == "php" || ext == "asp" ||
           ext == "aspx" || ext == "jsp" || ext == "shtml";
}

const char* boolText(bool value) {
    return value ? "1" : "0";
}

}  // namespace

Downloader::Downloader(const Options& options) : options_(options) {
    rootUrl_ = parseUrl(options_.startUrl);
    outputRoot_ = pathFromUtf8(options_.outputDir);
}

Downloader::~Downloader() {
    if (stateLog_.is_open()) stateLog_.close();
}

fs::path Downloader::statePath() const {
    return outputRoot_ / kStateFileName;
}

fs::path Downloader::localFile(const std::string& relative) const {
    return outputRoot_ / pathFromUtf8(relative);
}

std::string Downloader::entryPagePath() const {
    return pathToUtf8(localFile(urlToLocalPath(rootUrl_)).make_preferred());
}

// ───────────────────────── 狀態檔（續傳用） ─────────────────────────

bool Downloader::hasSavedState(const std::string& outputDir) {
    std::error_code ec;
    return fs::exists(pathFromUtf8(outputDir) / kStateFileName, ec);
}

bool Downloader::loadSavedOptions(const std::string& outputDir, Options& options) {
    std::ifstream in(pathFromUtf8(outputDir) / kStateFileName);
    std::string line;
    if (!std::getline(in, line) || trim(line) != kStateHeader) return false;
    while (std::getline(in, line)) {
        std::vector<std::string> fields = split(line, '\t');
        if (fields.size() < 3 || fields[0] != "OPT") continue;
        const std::string& key = fields[1];
        const std::string& value = fields[2];
        try {
            if (key == "url") options.startUrl = value;
            else if (key == "depth") options.maxDepth = std::stoi(value);
            else if (key == "external") options.includeExternal = (value == "1");
            else if (key == "concurrent") options.maxConcurrent = std::stoi(value);
            else if (key == "minsize") options.minSize = std::stoull(value);
            else if (key == "maxsize") options.maxSize = std::stoull(value);
            else if (key == "types") {
                options.fileTypes.clear();
                for (const std::string& t : split(value, ',')) {
                    if (!t.empty()) options.fileTypes.insert(t);
                }
            }
        } catch (...) {
            return false;
        }
    }
    options.outputDir = outputDir;
    return !options.startUrl.empty();
}

void Downloader::openStateLog(bool append) {
    std::error_code ec;
    fs::create_directories(outputRoot_, ec);
    if (stateLog_.is_open()) stateLog_.close();
    stateLog_.open(statePath(), append ? std::ios::app : std::ios::trunc);
    if (!append) {
        std::string types;
        for (const std::string& t : options_.fileTypes) types += (types.empty() ? "" : ",") + t;
        stateLog_ << kStateHeader << "\n";
        stateLog_ << "OPT\turl\t" << options_.startUrl << "\n";
        stateLog_ << "OPT\tdepth\t" << options_.maxDepth << "\n";
        stateLog_ << "OPT\texternal\t" << boolText(options_.includeExternal) << "\n";
        stateLog_ << "OPT\tconcurrent\t" << options_.maxConcurrent << "\n";
        stateLog_ << "OPT\ttypes\t" << types << "\n";
        stateLog_ << "OPT\tminsize\t" << options_.minSize << "\n";
        stateLog_ << "OPT\tmaxsize\t" << options_.maxSize << "\n";
        stateLog_.flush();
    }
}

// 呼叫前需持有 mutex_
void Downloader::writeStateLine(const std::string& line) {
    if (!stateLog_.is_open()) return;
    stateLog_ << line << "\n";
    stateLog_.flush();
}

// 讀取狀態檔，重建每個網址的狀態
// Q = 已加入佇列（深度）、D = 下載成功（大小）、S = 略過、F = 失敗
void Downloader::loadState() {
    std::ifstream in(statePath());
    std::string line;
    while (std::getline(in, line)) {
        std::vector<std::string> f = split(line, '\t');
        if (f.size() < 2) continue;
        try {
            if (f[0] == "Q" && f.size() >= 3) {
                int depth = std::stoi(f[1]);
                auto it = records_.find(f[2]);
                if (it == records_.end()) {
                    claimLocalPath(f[2]);
                    records_[f[2]] = Record{depth, Status::Pending, 0};
                } else if (depth < it->second.depth) {
                    it->second.depth = depth;
                }
            } else if (f[0] == "D" && f.size() >= 3) {
                records_[f[2]].status = Status::Done;
                records_[f[2]].size = std::stoull(f[1]);
            } else if (f[0] == "S") {
                records_[f[1]].status = Status::Skipped;
            } else if (f[0] == "F") {
                records_[f[1]].status = Status::Failed;
            }
        } catch (...) {
            // 忽略損毀的行（例如程式被強制結束時只寫了一半）
        }
    }
}

// 重設統計數字並依紀錄重新計算
void Downloader::clearProgress() {
    completed_ = skipped_ = failed_ = pending_ = 0;
    savedBytes_ = 0;
    for (auto& entry : records_) {
        Record& r = entry.second;
        if (r.status == Status::Running) r.status = Status::Pending;
        switch (r.status) {
            case Status::Done: ++completed_; savedBytes_ += r.size; break;
            case Status::Skipped: ++skipped_; break;
            case Status::Failed: ++failed_; break;
            default: ++pending_; break;
        }
    }
}

void Downloader::startNew() {
    std::lock_guard<std::mutex> lock(mutex_);
    records_.clear();
    localOwners_.clear();
    events_.clear();
    elapsedBefore_ = 0;
    receivedBytes_ = 0;
    openStateLog(false);
    clearProgress();
    std::string root = rootUrl_.toString();
    claimLocalPath(root);
    records_[root] = Record{0, Status::Pending, 0};
    ++pending_;
    writeStateLine("Q\t0\t" + root);
}

void Downloader::resume() {
    std::lock_guard<std::mutex> lock(mutex_);
    records_.clear();
    localOwners_.clear();
    loadState();
    openStateLog(true);
    clearProgress();
    std::string root = rootUrl_.toString();
    if (records_.find(root) == records_.end()) {
        claimLocalPath(root);
        records_[root] = Record{0, Status::Pending, 0};
        ++pending_;
        writeStateLine("Q\t0\t" + root);
    }
    events_.push_back("繼續上次的下載：已完成 " + std::to_string(completed_) + " 個物件，將不再重新下載");
}

void Downloader::restart() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stateLog_.is_open()) stateLog_.close();
        if (records_.empty()) loadState();  // 程式剛啟動時，從狀態檔得知之前下載了哪些檔案

        // 刪除所有已下載成功的檔案
        std::error_code ec;
        size_t removed = 0;
        for (const auto& entry : records_) {
            if (entry.second.status != Status::Done) continue;
            if (fs::remove(localFile(urlToLocalPath(parseUrl(entry.first))), ec)) ++removed;
        }
        fs::remove(statePath(), ec);

        // 由深到淺刪除變成空的資料夾
        // 同時清除中斷時殘留的 .part 暫存檔
        std::vector<fs::path> directories, partFiles;
        for (auto it = fs::recursive_directory_iterator(outputRoot_, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
            if (it->is_directory(ec)) directories.push_back(it->path());
            else if (it->path().extension() == ".part") partFiles.push_back(it->path());
        }
        for (const fs::path& part : partFiles) fs::remove(part, ec);
        std::sort(directories.begin(), directories.end(),
                  [](const fs::path& a, const fs::path& b) { return a.native().size() > b.native().size(); });
        for (const fs::path& dir : directories) {
            if (fs::is_empty(dir, ec)) fs::remove(dir, ec);
        }
        records_.clear();
        events_.clear();
        events_.push_back("重新下載：已刪除先前下載的 " + std::to_string(removed) + " 個檔案");
    }
    std::deque<std::string> saved = events_;
    startNew();
    std::lock_guard<std::mutex> lock(mutex_);
    events_ = saved;
}

// ───────────────────────── 佇列與工作執行緒 ─────────────────────────

void Downloader::requestStop() {
    stopRequested_ = true;
    std::lock_guard<std::mutex> lock(mutex_);
    wakeUp_.notify_all();
}

bool Downloader::run() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopRequested_ = false;
        // 依目前紀錄重建佇列：尚未完成與先前失敗的物件都重新排入
        queue_ = decltype(queue_)();
        for (auto& entry : records_) {
            Record& r = entry.second;
            if (r.status == Status::Failed) {
                r.status = Status::Pending;
                --failed_;
                ++pending_;
            }
            if (r.status == Status::Pending) queue_.push(QueueEntry{r.depth, orderCounter_++, entry.first});
        }
        activeWorkers_ = 0;
        currentDepth_ = queue_.empty() ? 0 : queue_.top().depth;
    }

    runStart_ = std::chrono::steady_clock::now();
    running_ = true;
    std::vector<std::thread> workers;
    for (int i = 0; i < options_.maxConcurrent; ++i) {
        workers.emplace_back(&Downloader::workerLoop, this);
    }
    for (std::thread& worker : workers) worker.join();
    running_ = false;
    elapsedBefore_ += std::chrono::duration<double>(std::chrono::steady_clock::now() - runStart_).count();

    std::lock_guard<std::mutex> lock(mutex_);
    return !stopRequested_ && queue_.empty();
}

void Downloader::workerLoop() {
    std::string url;
    int depth = 0;
    while (takeNext(url, depth)) {
        processItem(url, depth);
        std::lock_guard<std::mutex> lock(mutex_);
        --activeWorkers_;
        wakeUp_.notify_all();
    }
}

// 從佇列取出下一個要下載的網址；沒有工作且其他執行緒都閒置時回傳 false
bool Downloader::takeNext(std::string& url, int& depth) {
    std::unique_lock<std::mutex> lock(mutex_);
    while (true) {
        if (stopRequested_) return false;

        // 丟棄過時的佇列項目（已經處理過，或後來以更小的深度重新排入）
        while (!queue_.empty()) {
            const QueueEntry& top = queue_.top();
            auto it = records_.find(top.url);
            if (it != records_.end() && it->second.status == Status::Pending && it->second.depth == top.depth) break;
            queue_.pop();
        }
        if (queue_.empty()) {
            if (activeWorkers_ == 0) {
                wakeUp_.notify_all();
                return false;  // 全部完成
            }
        } else if (queue_.top().depth == currentDepth_ || activeWorkers_ == 0) {
            // 同一層可以平行下載；要進入下一層時，必須等這一層全部完成
            QueueEntry entry = queue_.top();
            queue_.pop();
            currentDepth_ = entry.depth;
            records_[entry.url].status = Status::Running;
            ++activeWorkers_;
            url = entry.url;
            depth = entry.depth;
            return true;
        }
        wakeUp_.wait(lock);
    }
}

// 記錄本機檔案由哪個網址負責；不同網址對應到同一個檔案時（例如 / 與 /index.html）只下載一次
// 回傳 false 表示該檔案已被其他網址佔用。呼叫前需持有 mutex_
bool Downloader::claimLocalPath(const std::string& url) {
    std::string local = toLower(urlToLocalPath(parseUrl(url)));  // Windows 檔名不分大小寫
    auto result = localOwners_.emplace(local, url);
    return result.second || result.first->second == url;
}

void Downloader::enqueue(const std::string& url, int depth) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = records_.find(url);
    if (it == records_.end()) {
        if (!claimLocalPath(url)) return;
        records_[url] = Record{depth, Status::Pending, 0};
        ++pending_;
    } else if (it->second.status == Status::Pending && depth < it->second.depth) {
        it->second.depth = depth;  // 找到更短的路徑，以較小的深度重新排入
    } else {
        return;
    }
    queue_.push(QueueEntry{depth, orderCounter_++, url});
    writeStateLine("Q\t" + std::to_string(depth) + "\t" + url);
    wakeUp_.notify_all();
}

void Downloader::setStatus(const std::string& url, Status status, uint64_t size) {
    std::lock_guard<std::mutex> lock(mutex_);
    Record& r = records_[url];
    r.status = status;
    r.size = size;
    if (status == Status::Pending) {
        queue_.push(QueueEntry{r.depth, orderCounter_++, url});  // 被停止的物件放回佇列
        return;
    }
    --pending_;
    if (status == Status::Done) {
        ++completed_;
        savedBytes_ += size;
        writeStateLine("D\t" + std::to_string(size) + "\t" + url);
    } else if (status == Status::Skipped) {
        ++skipped_;
        writeStateLine("S\t" + url);
    } else if (status == Status::Failed) {
        ++failed_;
        writeStateLine("F\t" + url);
    }
}

void Downloader::addEvent(const std::string& text) {
    std::lock_guard<std::mutex> lock(mutex_);
    events_.push_back(text);
    while (events_.size() > kMaxEvents) events_.pop_front();
}

// ───────────────────────── 篩選條件 ─────────────────────────

bool Downloader::isSameSite(const Url& url) const {
    return url.host == rootUrl_.host;
}

// 下載前先以網址的副檔名粗略判斷（網頁一律要抓，才能找到其中的連結）
bool Downloader::typeMayMatch(const Url& url, bool navigation) const {
    if (options_.fileTypes.empty() || navigation) return true;
    std::string ext = urlExtension(url);
    if (ext.empty() || isPageType(ext)) return true;
    return options_.fileTypes.count(normalizeType(ext)) > 0;
}

// 收到回應後的精確判斷：副檔名，沒有副檔名時看 Content-Type
bool Downloader::typeMatches(const Url& url, const std::string& contentType) const {
    if (options_.fileTypes.empty()) return true;
    std::string ext = urlExtension(url);
    if (ext.empty() || ext == "php" || ext == "asp" || ext == "aspx" || ext == "jsp") {
        ext = typeFromContentType(contentType);
    }
    return options_.fileTypes.count(normalizeType(ext)) > 0;
}

bool Downloader::sizeMatches(uint64_t size) const {
    if (options_.minSize > 0 && size <= options_.minSize) return false;
    if (options_.maxSize > 0 && size > options_.maxSize) return false;
    return true;
}

// ───────────────────────── 下載單一物件 ─────────────────────────

int Downloader::addTask(const std::string& name, const std::string& url) {
    std::lock_guard<std::mutex> lock(taskMutex_);
    int id = nextTaskId_++;
    TaskState& task = tasks_[id];
    task.view.name = name;
    task.view.url = url;
    task.firstByteTime = std::chrono::steady_clock::now();
    return id;
}

void Downloader::removeTask(int id) {
    std::lock_guard<std::mutex> lock(taskMutex_);
    tasks_.erase(id);
}

void Downloader::processItem(const std::string& urlText, int depth) {
    const Url url = parseUrl(urlText);
    const std::string localPath = urlToLocalPath(url);
    const fs::path finalPath = localFile(localPath);
    fs::path partPath = finalPath;
    partPath += ".part";  // 下載中先寫到暫存檔，完成後才改名

    const int taskId = addTask(localPath, urlText);
    bool isDocument = false;  // HTML / CSS 需要解析連結，內容先放在記憶體
    bool isCss = false;
    bool wanted = true;       // 是否符合篩選條件（需要存檔）
    std::string body;
    std::ofstream file;
    std::string skipReason;

    FetchHandler handler;
    handler.onRedirect = [&](const Url& next) {
        return next.scheme == "http" && (options_.includeExternal || isSameSite(next));
    };
    handler.onHeaders = [&](const ResponseInfo& info) {
        std::string type = toLower(info.contentType);
        std::string ext = urlExtension(info.finalUrl);
        isCss = type.find("text/css") != std::string::npos || (type.empty() && ext == "css");
        isDocument = isCss || type.find("text/html") != std::string::npos ||
                     (type.empty() && (ext == "html" || ext == "htm"));
        wanted = typeMatches(info.finalUrl, info.contentType) &&
                 (info.contentLength < 0 || sizeMatches(static_cast<uint64_t>(info.contentLength)));
        {
            std::lock_guard<std::mutex> lock(taskMutex_);
            TaskState& task = tasks_[taskId];
            task.view.connected = true;
            task.view.total = info.contentLength;
            task.view.contentType = info.contentType;
            task.firstByteTime = std::chrono::steady_clock::now();
        }
        if (!isDocument && !wanted) {
            skipReason = "不符合檔案類型/大小條件";
            return false;  // 一般檔案不符合條件就不必下載內容
        }
        if (!isDocument) {
            std::error_code ec;
            fs::create_directories(finalPath.parent_path(), ec);
            file.open(partPath, std::ios::binary | std::ios::trunc);
            if (!file) throw std::runtime_error("無法建立檔案 " + pathToUtf8(partPath));
        }
        return true;
    };
    handler.onData = [&](const char* data, size_t size) {
        if (isDocument) {
            body.append(data, size);
        } else {
            file.write(data, static_cast<std::streamsize>(size));
            if (!file) throw std::runtime_error("寫入檔案失敗");
        }
        receivedBytes_ += size;
        std::lock_guard<std::mutex> lock(taskMutex_);
        tasks_[taskId].view.received += size;
    };

    ResponseInfo info;
    std::string error;
    FetchResult result = httpGet(url, stopRequested_, handler, info, error);
    if (file.is_open()) file.close();
    std::error_code ec;

    if (result == FetchResult::Ok) {
        if (isDocument) {
            // 找出連結、加入佇列並改寫成本機路徑
            std::string content = processDocument(body, isCss, info.finalUrl, depth, localPath);
            wanted = wanted && sizeMatches(body.size());
            if (wanted) {
                fs::create_directories(finalPath.parent_path(), ec);
                std::ofstream out(finalPath, std::ios::binary | std::ios::trunc);
                out.write(content.data(), static_cast<std::streamsize>(content.size()));
                if (!out) {
                    result = FetchResult::Failed;
                    error = "寫入檔案失敗";
                }
            } else {
                skipReason = "僅解析連結，不符合篩選條件故不儲存";
            }
        } else {
            uint64_t size = fs::file_size(partPath, ec);
            if (!sizeMatches(size)) {  // 事先不知道大小（chunked）時，下載完再檢查
                fs::remove(partPath, ec);
                wanted = false;
                skipReason = "不符合檔案大小條件";
            } else {
                fs::remove(finalPath, ec);
                fs::rename(partPath, finalPath, ec);
                if (ec) {
                    result = FetchResult::Failed;
                    error = "無法儲存檔案";
                }
            }
        }
    } else {
        fs::remove(partPath, ec);
    }

    removeTask(taskId);
    switch (result) {
        case FetchResult::Ok:
            if (wanted) {
                uint64_t size = fs::file_size(finalPath, ec);
                setStatus(urlText, Status::Done, size);
                addEvent("[完成] " + localPath + " (" + formatBytes(size) + ")");
            } else {
                setStatus(urlText, Status::Skipped);
                addEvent("[略過] " + localPath + " - " + skipReason);
            }
            break;
        case FetchResult::Skipped:
            setStatus(urlText, Status::Skipped);
            addEvent("[略過] " + localPath + " - " + (skipReason.empty() ? error : skipReason));
            break;
        case FetchResult::Stopped:
            setStatus(urlText, Status::Pending);  // 下次繼續時重新下載
            break;
        case FetchResult::Failed:
            setStatus(urlText, Status::Failed);
            addEvent("[失敗] " + urlText + " - " + error);
            break;
    }
}

// 解析 HTML/CSS：把符合條件的連結加入佇列並改寫為本機相對路徑，其餘改為絕對網址
std::string Downloader::processDocument(const std::string& body, bool isCss, const Url& baseUrl, int depth,
                                        const std::string& localPath) {
    std::vector<LinkRef> links = isCss ? extractCssLinks(body) : extractHtmlLinks(body);
    std::vector<Replacement> replacements;

    for (const LinkRef& link : links) {
        std::string raw = trim(link.value);
        if (raw.empty() || raw[0] == '#') continue;  // 同頁錨點不處理

        std::string fragment;
        size_t hash = raw.find('#');
        if (hash != std::string::npos) fragment = raw.substr(hash);

        Url target = resolveUrl(baseUrl, raw);
        if (!target.valid) continue;  // mailto:、javascript:、data: 等保持原樣

        int childDepth = depth + (link.navigation ? 1 : 0);
        bool download = target.scheme == "http" &&
                        (options_.includeExternal || isSameSite(target)) &&
                        childDepth <= options_.maxDepth &&
                        typeMayMatch(target, link.navigation);

        Replacement r;
        r.begin = link.begin;
        r.end = link.end;
        if (download) {
            enqueue(target.toString(), childDepth);
            r.replacement = makeRelativeLink(localPath, urlToLocalPath(target)) + fragment;
        } else {
            r.replacement = target.toString() + fragment;  // 不下載的連結改成絕對網址，連線時仍可開啟
        }
        replacements.push_back(r);
    }
    return applyReplacements(body, replacements);
}

// ───────────────────────── 進度資訊 ─────────────────────────

ProgressSnapshot Downloader::snapshot() {
    ProgressSnapshot s;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        s.completed = completed_;
        s.skipped = skipped_;
        s.failed = failed_;
        s.pending = pending_;
        s.savedBytes = savedBytes_;
        s.recentEvents = events_;
    }
    s.receivedBytes = receivedBytes_;
    s.elapsedSeconds = elapsedBefore_;
    if (running_) {
        s.elapsedSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - runStart_).count();
    }
    auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(taskMutex_);
    for (auto& entry : tasks_) {
        ActiveDownload view = entry.second.view;
        double seconds = std::chrono::duration<double>(now - entry.second.firstByteTime).count();
        view.speed = (view.connected && seconds > 0.05) ? view.received / seconds : 0;
        s.active.push_back(view);
    }
    return s;
}
