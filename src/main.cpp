// main.cpp - 程式進入點：處理命令列模式 / 互動模式的參數輸入，以及停止後的繼續 / 重新下載選單
//
// 命令列模式：webdl.exe <URL> <輸出目錄> [選項]
// 互動模式：  直接執行 webdl.exe（不帶參數），依提示輸入
#include <windows.h>

#include <cstdio>
#include <iostream>

#include "common.h"
#include "console_ui.h"
#include "downloader.h"
#include "http_client.h"

namespace {

// 程式啟動時遇到上次未完成任務的處理方式
enum class StartMode { Ask, Resume, Restart };

Downloader* g_activeDownloader = nullptr;

// Ctrl+C：不直接結束程式，而是通知下載器停止，讓狀態可以保存
BOOL WINAPI onConsoleCtrl(DWORD type) {
    if ((type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT) && g_activeDownloader != nullptr) {
        g_activeDownloader->requestStop();
        return TRUE;
    }
    return FALSE;
}

void print(const std::string& text) {
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fflush(stdout);
}

void printUsage() {
    print(
        "用法：\n"
        "  命令列模式：webdl.exe <URL> <輸出目錄> [選項]\n"
        "  互動模式：  webdl.exe （不帶任何參數，程式會逐一提示輸入）\n"
        "\n"
        "選項：\n"
        "  -d, --depth <N>        遞迴下載深度，0 表示不遞迴（預設 0）\n"
        "  -e, --external         一併下載外部網站（非原網站）的內容（預設不下載）\n"
        "  -c, --concurrent <N>   同時下載的檔案數上限，1~16（預設 4）\n"
        "  -t, --types <清單>     只下載指定類型的檔案，以逗號分隔，例如 jpg,png（預設全部）\n"
        "      --min-size <大小>  只下載大於此大小的檔案，例如 100KB（單位 B/KB/MB/GB）\n"
        "      --max-size <大小>  只下載小於等於此大小的檔案，例如 5MB\n"
        "      --resume           輸出目錄有未完成的任務時，直接繼續下載\n"
        "      --restart          輸出目錄有未完成的任務時，刪除已下載的檔案並重新下載\n"
        "  -h, --help             顯示本說明\n"
        "\n"
        "範例：\n"
        "  webdl.exe http://hsccl.mooo.com/index.htm out -d 2 -c 4\n"
        "  webdl.exe http://hsccl.mooo.com/index.htm out -d 3 -t jpg --min-size 100KB\n"
        "\n"
        "下載期間按 Q 或 Ctrl+C 可停止，之後可選擇繼續下載或重新下載。\n");
}

bool parseInt(const std::string& text, int& value) {
    try {
        size_t used = 0;
        value = std::stoi(text, &used);
        return used == text.size();
    } catch (...) {
        return false;
    }
}

void parseTypes(const std::string& text, std::set<std::string>& types) {
    types.clear();
    for (std::string t : split(text, ',')) {
        t = toLower(trim(t));
        if (!t.empty() && t[0] == '.') t = t.substr(1);
        if (t == "jpeg") t = "jpg";
        if (t == "htm") t = "html";
        if (!t.empty() && t != "all" && t != "*") types.insert(t);
    }
}

// 檢查參數是否合理
bool validateOptions(const Options& opt, std::string& error) {
    Url url = parseUrl(opt.startUrl);
    if (!url.valid) error = "網址格式不正確：" + opt.startUrl;
    else if (url.scheme != "http") error = "僅支援 http:// 開頭的網址";
    else if (opt.outputDir.empty()) error = "請指定輸出目錄";
    else if (opt.maxDepth < 0) error = "遞迴深度不可小於 0";
    else if (opt.maxConcurrent < 1 || opt.maxConcurrent > 16) error = "同時下載數上限需介於 1~16";
    else if (opt.maxSize > 0 && opt.maxSize <= opt.minSize) error = "檔案大小上限需大於下限";
    else return true;
    return false;
}

// 解析命令列參數
bool parseCommandLine(const std::vector<std::string>& args, Options& opt, StartMode& mode, std::string& error) {
    std::vector<std::string> positional;
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& arg = args[i];
        auto needValue = [&](std::string& value) {
            if (i + 1 >= args.size()) {
                error = arg + " 需要指定數值";
                return false;
            }
            value = args[++i];
            return true;
        };
        std::string value;
        if (arg == "-h" || arg == "--help") {
            printUsage();
            std::exit(0);
        } else if (arg == "-d" || arg == "--depth") {
            if (!needValue(value)) return false;
            if (!parseInt(value, opt.maxDepth)) { error = "遞迴深度必須是整數"; return false; }
        } else if (arg == "-e" || arg == "--external") {
            opt.includeExternal = true;
        } else if (arg == "-c" || arg == "--concurrent") {
            if (!needValue(value)) return false;
            if (!parseInt(value, opt.maxConcurrent)) { error = "同時下載數必須是整數"; return false; }
        } else if (arg == "-t" || arg == "--types") {
            if (!needValue(value)) return false;
            parseTypes(value, opt.fileTypes);
        } else if (arg == "--min-size") {
            if (!needValue(value)) return false;
            if (!parseSize(value, opt.minSize)) { error = "無法解析大小：" + value; return false; }
        } else if (arg == "--max-size") {
            if (!needValue(value)) return false;
            if (!parseSize(value, opt.maxSize)) { error = "無法解析大小：" + value; return false; }
        } else if (arg == "--resume") {
            mode = StartMode::Resume;
        } else if (arg == "--restart") {
            mode = StartMode::Restart;
        } else if (!arg.empty() && arg[0] == '-') {
            error = "未知的選項：" + arg;
            return false;
        } else {
            positional.push_back(arg);
        }
    }
    if (positional.size() != 2) {
        error = "請提供 URL 與輸出目錄兩個參數";
        return false;
    }
    opt.startUrl = positional[0];
    opt.outputDir = positional[1];
    return validateOptions(opt, error);
}

// 互動模式的提示輸入；空白輸入時使用預設值
std::string ask(const std::string& prompt, const std::string& defaultValue = "") {
    print(prompt + (defaultValue.empty() ? "" : "（預設 " + defaultValue + "）") + "：");
    std::string answer = readConsoleLine();
    return answer.empty() ? defaultValue : answer;
}

// 詢問「繼續下載 / 重新下載」
StartMode askResumeOrRestart() {
    while (true) {
        std::string answer = toLower(ask("輸出目錄中有先前的下載紀錄，請選擇 [C] 繼續下載 / [R] 重新下載"));
        if (answer == "c") return StartMode::Resume;
        if (answer == "r") return StartMode::Restart;
        print("請輸入 C 或 R。\n");
    }
}

// 互動模式：依序詢問各項參數
void askDownloadSettings(Options& opt) {
    while (true) {
        std::string text = ask("遞迴下載深度（0 表示不遞迴）", "0");
        if (parseInt(text, opt.maxDepth) && opt.maxDepth >= 0) break;
        print("請輸入大於等於 0 的整數。\n");
    }
    opt.includeExternal = toLower(ask("是否下載外部網站的內容？(y/n)", "n")) == "y";
    while (true) {
        std::string text = ask("同時下載的檔案數上限（1~16）", "4");
        if (parseInt(text, opt.maxConcurrent) && opt.maxConcurrent >= 1 && opt.maxConcurrent <= 16) break;
        print("請輸入 1~16 的整數。\n");
    }
    parseTypes(ask("只下載的檔案類型，以逗號分隔（例如 jpg,png）", "all"), opt.fileTypes);
    while (true) {
        std::string text = ask("檔案需大於多少（例如 100KB，0 表示不限）", "0");
        if (parseSize(text, opt.minSize)) break;
        print("格式錯誤，請輸入例如 100KB、2MB。\n");
    }
    while (true) {
        std::string text = ask("檔案需小於等於多少（例如 5MB，0 表示不限）", "0");
        if (parseSize(text, opt.maxSize)) break;
        print("格式錯誤，請輸入例如 100KB、2MB。\n");
    }
}

bool interactiveSetup(Options& opt, StartMode& mode) {
    print("=== WebDL 網站離線下載器（互動模式）===\n");
    while (true) {
        opt.startUrl = ask("請輸入要下載的網址（例如 http://hsccl.mooo.com/index.htm）");
        Url url = parseUrl(opt.startUrl);
        if (url.valid && url.scheme == "http") break;
        print("網址格式不正確（僅支援 http://），請重新輸入。\n");
    }
    while (opt.outputDir.empty()) {
        opt.outputDir = ask("請輸入輸出目錄", "download");
    }
    if (Downloader::hasSavedState(opt.outputDir)) {
        mode = askResumeOrRestart();
        if (mode == StartMode::Resume) return true;  // 繼續下載時沿用上次的設定
    }
    askDownloadSettings(opt);
    std::string error;
    if (!validateOptions(opt, error)) {
        print("錯誤：" + error + "\n");
        return false;
    }
    return true;
}

void printSummary(Downloader& downloader) {
    ProgressSnapshot s = downloader.snapshot();
    print("下載完成！共下載 " + std::to_string(s.completed) + " 個檔案（" + formatBytes(s.savedBytes) + "），略過 " +
          std::to_string(s.skipped) + " 個，失敗 " + std::to_string(s.failed) + " 個，耗時 " +
          formatDuration(s.elapsedSeconds) + "。\n");
    if (s.failed > 0) {
        print("有 " + std::to_string(s.failed) + " 個物件下載失敗（原因見上方最近紀錄），以相同輸出目錄再次執行並選擇 [C] 繼續下載即可重試。\n");
    }
    std::error_code ec;
    if (fs::exists(pathFromUtf8(downloader.entryPagePath()), ec)) {  // 起始網頁有成功儲存才顯示
        print("離線瀏覽請開啟：" + downloader.entryPagePath() + "\n");
    }
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
    setupConsole();
    if (!initNetwork()) {
        print("無法初始化 Winsock。\n");
        return 1;
    }

    std::vector<std::string> args;
    for (int i = 0; i < argc; ++i) args.push_back(wideToUtf8(argv[i]));

    Options options;
    StartMode mode = StartMode::Ask;
    if (args.size() == 1) {
        if (!interactiveSetup(options, mode)) return 1;
    } else {
        std::string error;
        if (!parseCommandLine(args, options, mode, error)) {
            print("錯誤：" + error + "\n\n");
            printUsage();
            return 1;
        }
        if (Downloader::hasSavedState(options.outputDir)) {
            if (mode == StartMode::Ask) mode = askResumeOrRestart();
        } else {
            mode = StartMode::Ask;  // 沒有舊任務，直接開始新的下載
        }
    }

    // 繼續下載時，沿用狀態檔中記錄的原始設定，確保前後一致
    if (mode == StartMode::Resume) {
        Options saved;
        if (Downloader::loadSavedOptions(options.outputDir, saved)) {
            options = saved;
        } else {
            print("狀態檔損毀，改為重新下載。\n");
            mode = StartMode::Restart;
        }
    }

    Downloader downloader(options);
    if (mode == StartMode::Resume) downloader.resume();
    else if (mode == StartMode::Restart) downloader.restart();
    else downloader.startNew();

    int exitCode = 0;
    while (true) {
        g_activeDownloader = &downloader;
        SetConsoleCtrlHandler(onConsoleCtrl, TRUE);
        ProgressScreen screen(downloader);
        screen.start();
        bool finished = downloader.run();
        screen.stop();
        SetConsoleCtrlHandler(onConsoleCtrl, FALSE);
        g_activeDownloader = nullptr;

        if (finished) {
            printSummary(downloader);
            break;
        }

        // 使用者停止下載：詢問接下來要做什麼
        print("\n下載已停止。\n");
        std::string choice;
        while (choice != "c" && choice != "r" && choice != "q") {
            choice = toLower(ask("請選擇 [C] 繼續下載（已完成的不再下載） / [R] 重新下載（刪除已下載的檔案） / [Q] 離開"));
        }
        if (choice == "c") continue;
        if (choice == "r") {
            downloader.restart();
            continue;
        }
        print("下載進度已保存，下次以相同輸出目錄執行即可選擇繼續下載或重新下載。\n");
        exitCode = 2;
        break;
    }
    cleanupNetwork();
    return exitCode;
}
