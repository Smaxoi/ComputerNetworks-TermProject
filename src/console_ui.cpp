// console_ui.cpp - 終端機進度畫面的實作
#include "console_ui.h"

#include <windows.h>
#include <conio.h>

#include <chrono>
#include <cstdio>
#include <iostream>

namespace {

// 取得終端機寬度（字元數）
int consoleWidth() {
    CONSOLE_SCREEN_BUFFER_INFO info;
    if (GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info)) {
        int width = info.srWindow.Right - info.srWindow.Left + 1;
        return std::max(80, std::min(width, 140)) - 1;
    }
    return 100;
}

std::string progressBar(double ratio, int width) {
    int filled = static_cast<int>(ratio * width + 0.5);
    filled = std::max(0, std::min(width, filled));
    return "[" + std::string(filled, '#') + std::string(width - filled, '-') + "]";
}

std::string padLeft(const std::string& text, int width) {
    int w = displayWidth(text);
    return w >= width ? text : std::string(width - w, ' ') + text;
}

}  // namespace

void setupConsole() {
    SetConsoleOutputCP(CP_UTF8);
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    if (GetConsoleMode(out, &mode)) {
        SetConsoleMode(out, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    }
}

std::string readConsoleLine() {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (GetConsoleMode(in, &mode)) {
        // 直接以寬字元讀取，避免中文在不同字碼頁之間轉換錯誤
        std::wstring line;
        wchar_t buffer[512];
        DWORD read = 0;
        while (ReadConsoleW(in, buffer, 512, &read, nullptr) && read > 0) {
            line.append(buffer, read);
            if (!line.empty() && line.back() == L'\n') break;
        }
        return trim(wideToUtf8(line));
    }
    std::string line;
    std::getline(std::cin, line);
    return trim(line);
}

void ProgressScreen::start() {
    quit_ = false;
    std::printf("\x1b[2J\x1b[?25l");  // 清除畫面並隱藏游標
    std::fflush(stdout);
    thread_ = std::thread(&ProgressScreen::loop, this);
}

void ProgressScreen::stop() {
    if (!thread_.joinable()) return;
    quit_ = true;
    thread_.join();
    render();
    std::printf("\x1b[?25h\n");  // 恢復游標
    std::fflush(stdout);
}

void ProgressScreen::loop() {
    auto lastRender = std::chrono::steady_clock::now() - std::chrono::seconds(1);
    while (!quit_) {
        // 偵測按鍵：Q 或 Esc 停止下載
        while (_kbhit()) {
            int key = _getch();
            if (key == 'q' || key == 'Q' || key == 27) downloader_.requestStop();
        }
        auto now = std::chrono::steady_clock::now();
        if (now - lastRender >= std::chrono::milliseconds(500)) {
            render();
            lastRender = now;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

void ProgressScreen::render() {
    const int width = consoleWidth();
    const Options& opt = downloader_.options();
    ProgressSnapshot s = downloader_.snapshot();
    const std::string divider(width, '-');

    std::string types = "全部";
    if (!opt.fileTypes.empty()) {
        types.clear();
        for (const std::string& t : opt.fileTypes) types += (types.empty() ? "" : ",") + t;
    }
    std::string sizeLimit = "不限";
    if (opt.minSize > 0 || opt.maxSize > 0) {
        sizeLimit = (opt.minSize > 0 ? "> " + formatBytes(opt.minSize) : "") +
                    (opt.minSize > 0 && opt.maxSize > 0 ? " 且 " : "") +
                    (opt.maxSize > 0 ? "<= " + formatBytes(opt.maxSize) : "");
    }

    std::string screen = "\x1b[H";  // 游標移到左上角，覆寫上一次的畫面
    auto line = [&](const std::string& text) { screen += text + "\x1b[K\n"; };

    line("\x1b[1;36m WebDL 網站離線下載器\x1b[0m          按 Q 或 Ctrl+C 可隨時停止下載");
    line(divider);
    line(" 起始網址：" + opt.startUrl);
    line(" 輸出目錄：" + opt.outputDir);
    line(" 下載設定：遞迴深度 " + std::to_string(opt.maxDepth) + " | 外部網站 " +
         (opt.includeExternal ? "下載" : "不下載") + " | 同時下載上限 " + std::to_string(opt.maxConcurrent) +
         " | 檔案類型 " + types + " | 檔案大小 " + sizeLimit);
    line(divider);

    double averageSpeed = s.elapsedSeconds > 0 ? s.receivedBytes / s.elapsedSeconds : 0;
    line("\x1b[1m 下載統計\x1b[0m");
    line("   已下載檔案 \x1b[32m" + std::to_string(s.completed) + "\x1b[0m 個 | 略過 " +
         std::to_string(s.skipped) + " 個 | 失敗 \x1b[31m" + std::to_string(s.failed) + "\x1b[0m 個 | 待處理 " +
         std::to_string(s.pending) + " 個");
    line("   已下載總容量 " + formatBytes(s.savedBytes) + " | 已下載時間 " + formatDuration(s.elapsedSeconds) +
         " | 平均速度 " + formatBytes(static_cast<uint64_t>(averageSpeed)) + "/s");
    line(divider);

    const int nameWidth = std::max(20, width - 83);
    line("\x1b[1m 下載中的物件\x1b[0m");
    line("   " + fitWidth("檔案", nameWidth) + " " + fitWidth("類型", 16) + " " + fitWidth("進度", 18) + "  " + padLeft("已下載 / 總大小", 21) +
         "  " + padLeft("速度", 11) + "  " + padLeft("剩餘時間", 8));
    if (s.active.empty()) line("   （目前沒有下載中的物件）");
    for (const ActiveDownload& d : s.active) {
        std::string progress, sizeText, speedText, etaText = "--:--";
        // 物件類型取自 Content-Type（去掉 ; charset=... 等參數）
        std::string type = trim(d.contentType.substr(0, d.contentType.find(';')));
        if (type.empty()) type = "-";
        if (type.size() > 16) type = type.substr(0, 13) + "...";  // 太長時保留開頭（例如 application/...）
        if (!d.connected) {
            progress = fitWidth("連線中...", 18);
            sizeText = "-";
            speedText = "-";
        } else {
            double ratio = d.total > 0 ? static_cast<double>(d.received) / d.total : 0;
            char percent[8];
            std::snprintf(percent, sizeof(percent), "%3d%%", static_cast<int>(ratio * 100));
            progress = d.total > 0 ? progressBar(ratio, 12) + " " + percent : fitWidth("[ 大小未知 ]", 18);
            sizeText = formatBytes(d.received) + " / " + (d.total >= 0 ? formatBytes(d.total) : "?");
            speedText = formatBytes(static_cast<uint64_t>(d.speed)) + "/s";
            if (d.total > 0 && d.speed > 0) {
                etaText = formatDuration((d.total - static_cast<double>(d.received)) / d.speed);
            }
        }
        line("   " + fitWidth(d.name, nameWidth) + " " + fitWidth(type, 16) + " " + progress + "  " +
             padLeft(sizeText, 21) + "  " +
             padLeft(speedText, 11) + "  " + padLeft(etaText, 8));
    }
    line(divider);
    line("\x1b[1m 最近紀錄\x1b[0m");
    for (const std::string& event : s.recentEvents) {
        line("   " + fitWidth(event, width - 4));
    }
    screen += "\x1b[J";  // 清除畫面下方殘留的舊內容
    std::fwrite(screen.data(), 1, screen.size(), stdout);
    std::fflush(stdout);
}
