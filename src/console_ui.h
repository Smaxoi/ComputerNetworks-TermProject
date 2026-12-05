// console_ui.h - 終端機畫面：即時顯示下載進度，並偵測使用者按鍵以停止下載
#pragma once

#include <atomic>
#include <string>
#include <thread>

#include "downloader.h"

// 設定終端機為 UTF-8 輸出並啟用 ANSI 控制碼
void setupConsole();

// 從終端機讀取一行 UTF-8 文字（支援中文路徑）
std::string readConsoleLine();

class ProgressScreen {
public:
    explicit ProgressScreen(Downloader& downloader) : downloader_(downloader) {}
    ~ProgressScreen() { stop(); }

    void start();  // 開始背景更新畫面（每 0.5 秒一次）
    void stop();   // 停止更新並畫出最後一次畫面

private:
    void loop();
    void render();

    Downloader& downloader_;
    std::thread thread_;
    std::atomic<bool> quit_{false};
};
