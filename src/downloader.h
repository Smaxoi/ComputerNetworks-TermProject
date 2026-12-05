// downloader.h - 網站下載器：管理下載佇列、多執行緒下載、篩選條件、進度與續傳狀態
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <fstream>
#include <map>
#include <mutex>
#include <queue>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "common.h"
#include "url.h"

// 使用者可設定的參數
struct Options {
    std::string startUrl;              // 起始網址
    std::string outputDir;             // 輸出目錄（UTF-8）
    int maxDepth = 0;                  // 遞迴深度，0 表示不遞迴
    bool includeExternal = false;      // 是否下載外部網站的內容
    int maxConcurrent = 4;             // 同時下載的檔案數上限
    std::set<std::string> fileTypes;   // 要下載的檔案類型（副檔名），空集合表示全部
    uint64_t minSize = 0;              // 檔案需「大於」此大小，0 表示不限制
    uint64_t maxSize = 0;              // 檔案需「小於等於」此大小，0 表示不限制
};

// 正在下載的物件（提供給畫面顯示）
struct ActiveDownload {
    std::string name;          // 本機檔名
    std::string url;           // 網址
    std::string contentType;   // 內容類型
    bool connected = false;    // 是否已收到回應標頭
    uint64_t received = 0;     // 已接收位元組數
    int64_t total = -1;        // 總大小（-1 表示未知）
    double speed = 0;          // 下載速度（Bytes/秒）
};

// 一次畫面更新所需的所有資訊
struct ProgressSnapshot {
    size_t completed = 0;      // 下載成功的檔案數
    size_t skipped = 0;        // 因篩選條件而略過的物件數
    size_t failed = 0;         // 下載失敗的物件數
    size_t pending = 0;        // 還在佇列中等待的物件數
    uint64_t savedBytes = 0;   // 已儲存檔案的總容量
    uint64_t receivedBytes = 0;// 本次執行從網路接收的總位元組數
    double elapsedSeconds = 0; // 已下載時間
    std::vector<ActiveDownload> active;
    std::deque<std::string> recentEvents;  // 最近完成 / 失敗 / 略過的紀錄
};

class Downloader {
public:
    explicit Downloader(const Options& options);
    ~Downloader();

    // 輸出目錄中是否有尚未完成的下載任務紀錄
    static bool hasSavedState(const std::string& outputDir);
    // 讀取上次任務的設定
    static bool loadSavedOptions(const std::string& outputDir, Options& options);

    void startNew();   // 開始一個新任務
    void resume();     // 繼續上次的任務（已成功的物件不再下載）
    void restart();    // 刪除已下載的物件後從頭開始

    // 執行下載直到全部完成（回傳 true）或使用者停止（回傳 false）
    bool run();
    // 要求停止下載（可由其他執行緒呼叫）
    void requestStop();

    ProgressSnapshot snapshot();
    const Options& options() const { return options_; }
    std::string entryPagePath() const;  // 起始網頁存在本機的路徑

private:
    enum class Status { Pending, Running, Done, Skipped, Failed };
    struct Record {
        int depth = 0;
        Status status = Status::Pending;
        uint64_t size = 0;
    };
    struct QueueEntry {
        int depth;
        uint64_t order;
        std::string url;
        bool operator>(const QueueEntry& other) const {
            return depth != other.depth ? depth > other.depth : order > other.order;
        }
    };
    struct TaskState {
        ActiveDownload view;
        std::chrono::steady_clock::time_point firstByteTime;
    };

    void workerLoop();
    bool takeNext(std::string& url, int& depth);
    void processItem(const std::string& url, int depth);
    std::string processDocument(const std::string& body, bool isCss, const Url& baseUrl, int depth,
                                const std::string& localPath);

    void enqueue(const std::string& url, int depth);
    bool claimLocalPath(const std::string& url);
    void setStatus(const std::string& url, Status status, uint64_t size = 0);
    void addEvent(const std::string& text);

    bool isSameSite(const Url& url) const;
    bool typeMayMatch(const Url& url, bool navigation) const;
    bool typeMatches(const Url& url, const std::string& contentType) const;
    bool sizeMatches(uint64_t size) const;

    void openStateLog(bool append);
    void writeStateLine(const std::string& line);
    void loadState();
    void clearProgress();
    fs::path statePath() const;
    fs::path localFile(const std::string& relative) const;

    int addTask(const std::string& name, const std::string& url);
    void removeTask(int id);

    Options options_;
    Url rootUrl_;
    fs::path outputRoot_;

    std::mutex mutex_;  // 保護下列佇列、紀錄、統計與狀態檔
    std::condition_variable wakeUp_;
    std::unordered_map<std::string, Record> records_;
    std::unordered_map<std::string, std::string> localOwners_;  // 本機檔案路徑 -> 負責的網址
    std::priority_queue<QueueEntry, std::vector<QueueEntry>, std::greater<QueueEntry>> queue_;
    uint64_t orderCounter_ = 0;
    int activeWorkers_ = 0;
    int currentDepth_ = 0;
    size_t completed_ = 0, skipped_ = 0, failed_ = 0, pending_ = 0;
    uint64_t savedBytes_ = 0;
    std::deque<std::string> events_;
    std::ofstream stateLog_;

    std::mutex taskMutex_;  // 保護正在下載的物件清單
    std::map<int, TaskState> tasks_;
    int nextTaskId_ = 0;

    std::atomic<bool> stopRequested_{false};
    std::atomic<uint64_t> receivedBytes_{0};
    double elapsedBefore_ = 0;
    std::chrono::steady_clock::time_point runStart_;
    std::atomic<bool> running_{false};
};
