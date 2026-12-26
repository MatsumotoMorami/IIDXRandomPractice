#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <MinHook.h>
#include <d3d9.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>

#include <array>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <string>

#include "RanqClient.hpp"

namespace {
using Board = std::array<int, 8>;
using Method = void (*)(void*);
using EnterMethod = bool (*)(void*);
using QuickRetryMethod = std::uint64_t (*)(void*);
struct BuildProfile {
    const char* tag;
    DWORD timestamp;
    DWORD codeSize;
    DWORD entryPoint;
    DWORD imageSize;
    DWORD laneSetup;
    DWORD laneState;
    DWORD gameOptions;
    DWORD optionContext;
    DWORD usesRandom;
    DWORD usesRRandom;
    DWORD resultTable;
    DWORD resultEnter;
    DWORD resultLeave;
    DWORD selectTable;
    DWORD selectEnter;
    DWORD selectLeave;
    DWORD quickRetry;
    DWORD categoryManager;
    DWORD activeCategory;
    DWORD gameState;
};

constexpr BuildProfile kBuilds[] = {
    {
        "010-1027", 0x6ad9970d, 0xc3a800, 0xadfd5c, 0xc5a3000,
        0x7f3d50, 0xb0cd230, 0x856990, 0x7fe910, 0x869c70, 0x869c90,
        0xd4a648, 0x8ff9b0, 0x900eb0,
        0xd28d48, 0x8c2e20, 0x8c3210,
        0x8e5d60,
        0x854900, 0x83fe60, 0xb5b1dc0,
    },
    {
        "010-1124", 0x6af6caf8, 0xc4cc00, 0xaf15bc, 0xc5bd000,
        0x8013c0, 0xb0e62a0, 0x864000, 0x80bf80, 0x8772e0, 0x877300,
        0xd5e0f8, 0x90db60, 0x90f060,
        0xd3c808, 0x8d0f40, 0x8d1330,
        0x8f3e80,
        0x861f70, 0x84d4d0, 0xb5cae30,
    },
};
const BuildProfile* activeBuild{};
constexpr wchar_t kIni[] = L"\\IIDXRandomPractice.ini";
constexpr wchar_t kLast[] = L"\\IIDXRandomPractice.last";


HMODULE module;
std::uint8_t* game;
Method setupOriginal, leaveOriginal, selectLeaveOriginal;
EnterMethod enterOriginal, selectEnterOriginal;
QuickRetryMethod quickRetryOriginal;
std::wstring directory;
std::recursive_mutex uiMutex;
bool textureDirty = true;
bool panelVisible;
float panelLeft, panelTop, panelRight, panelBottom;
void* currentResult;
void* currentSelect;
bool captured;
bool resultCaptured;
Board currentBoard, resultBoard, queuedBoard, stageLockedBoard;
bool queued;
bool stageLocked;
bool quickRetryPending;

std::wstring draftBoard;

// Classic compact dimensions (when [Ranq] Enabled=0)
constexpr int kKeyWidth = 42;
constexpr int kEditorWidth = kKeyWidth * 10;
constexpr int kEditorHeader = 44;
constexpr int kEditorHeight = 92;

// RANQ-integrated sub-screen dimensions (reference 1280x720 sub-screen space)
constexpr int kRanqKeyWidth = 46;
constexpr int kRanqSelectWidth = kRanqKeyWidth * 10;  // 460
constexpr int kRanqSelectHeight = 222;
constexpr int kRanqKeypadTop = 160;
constexpr int kRanqKeypadBottom = 218;
constexpr int kRanqRecTop = 58;
constexpr int kRanqRecBottom = 108;
constexpr int kRanqResultWidth = 376;
constexpr int kRanqResultHeight = 68;

bool ranqEnabled = true;
bool ranqCanReadSelect = false;
ranq::Client ranqClient;

struct ActiveChartInfo {
    bool hasSong = false;
    bool isDp = false;
    int side = 0;        // 0 = 1P, 1 = 2P
    int musicId = -1;
    int difficulty = 3;  // 0..4 (SPB..SPL)
    int level = 0;
    wchar_t titleUtf16[65]{};
    char titleSjis[65]{};
    std::wstring displayTitle;
};

struct SelectPollKey {
    const void* musicPtr = nullptr;
    int musicId = -1;
    int difficulty = -1;
    int level = -1;
    int side = -1;
    bool isDp = false;
    bool hasSong = false;
    std::uint64_t ranqEpoch = 0;

    bool operator==(const SelectPollKey&) const = default;
};

int sideOverride = -1;  // -1 = auto from gameState, 0 = force 1P, 1 = force 2P
SelectPollKey lastSelectKey{};
ActiveChartInfo selectChart{};
ActiveChartInfo stageChart{};
ranq::ChartView selectRanqView{};
std::uint64_t lastResultEpoch = 0;

void log(const char* message) {
    OutputDebugStringA(message);
    const auto path = directory + L"\\IIDXRandomPractice.log";
    const auto file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                                  OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written{};
    WriteFile(file, message, static_cast<DWORD>(std::strlen(message)), &written, nullptr);
    WriteFile(file, "\r\n", 2, &written, nullptr);
    CloseHandle(file);
}

// A written board lists the original keys in left-to-right destination order.
// The engine's chart lookup indexes the inverse map by original key.
bool parseBoard(const wchar_t* text, Board& out) {
    if (std::wcslen(text) != 7) return false;
    Board map{};
    unsigned seen = 0;
    for (int destination = 0; destination < 7; ++destination) {
        const int source = text[destination] - L'1';
        if (source < 0 || source > 6 || (seen & (1u << source))) return false;
        seen |= 1u << source;
        map[source] = destination;
    }
    map[7] = 7;
    out = map;
    return true;
}

bool formatBoard(const Board& map, wchar_t (&text)[8]) {
    if (map[7] != 7) return false;
    unsigned seen = 0;
    for (int source = 0; source < 7; ++source) {
        const int destination = map[source];
        if (destination < 0 || destination > 6 || (seen & (1u << destination))) return false;
        seen |= 1u << destination;
        text[destination] = static_cast<wchar_t>(L'1' + source);
    }
    text[7] = L'\0';
    return true;
}

bool readSaved(Board& board) {
    const auto path = directory + kLast;
    const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    char bytes[8]{};
    DWORD count{};
    const bool ok = ReadFile(file, bytes, sizeof(bytes), &count, nullptr) && count == 7;
    CloseHandle(file);
    if (!ok) return false;
    wchar_t text[8]{};
    for (int i = 0; i < 7; ++i) text[i] = static_cast<unsigned char>(bytes[i]);
    return parseBoard(text, board);
}

bool saveBoard(const Board& board) {
    wchar_t text[8]{};
    if (!formatBoard(board, text)) return false;
    char bytes[7]{};
    for (int i = 0; i < 7; ++i) bytes[i] = static_cast<char>(text[i]);
    const auto path = directory + kLast;
    const auto temp = path + L".tmp";
    const auto file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written{};
    const bool ok = WriteFile(file, bytes, sizeof(bytes), &written, nullptr) &&
                    written == sizeof(bytes) && FlushFileBuffers(file);
    CloseHandle(file);
    if (ok && MoveFileExW(temp.c_str(), path.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DeleteFileW(temp.c_str());
    return false;
}

bool configuredBoard(Board& board) {
    wchar_t value[64]{};
    const auto path = directory + kIni;
    GetPrivateProfileStringW(L"Practice", L"Board", L"", value, 64, path.c_str());
    if (_wcsicmp(value, L"last") == 0) return readSaved(board);
    if (!*value) return false;
    if (parseBoard(value, board)) return true;
    log("Ignored invalid board. Use each digit 1 through 7 once.");
    return false;
}

void fillMusicStrings(const std::uint8_t* music, ActiveChartInfo& info) {
    std::memset(info.titleUtf16, 0, sizeof(info.titleUtf16));
    std::memset(info.titleSjis, 0, sizeof(info.titleSjis));
    info.displayTitle.clear();
    if (!music) return;
    std::memcpy(info.titleUtf16, music, 64 * sizeof(wchar_t));
    info.titleUtf16[64] = L'\0';
    std::memcpy(info.titleSjis, music + 0x100, 64);
    info.titleSjis[64] = '\0';

    const std::size_t ulen = wcsnlen(info.titleUtf16, 64);
    if (ulen > 0) {
        info.displayTitle = ranq::detail::unescapeHtmlEntities(std::wstring_view(info.titleUtf16, ulen));
    } else {
        info.displayTitle = ranq::detail::sjisToWide(info.titleSjis, 64);
    }
}

void pollSelectStateLocked() {
    if (!ranqEnabled || !currentSelect || !activeBuild || !ranqCanReadSelect) return;

    const auto* gs = game + activeBuild->gameState;
    const bool isDp = (*reinterpret_cast<const std::int32_t*>(gs + 0x04) != 0);
    const bool p1Joined = (*reinterpret_cast<const std::int32_t*>(gs + 0x10) != 0);
    const bool p2Joined = (*reinterpret_cast<const std::int32_t*>(gs + 0x14) != 0);
    int side = (!p1Joined && p2Joined) ? 1 : 0;
    if (sideOverride == 0 || sideOverride == 1) side = sideOverride;

    const std::uint8_t* music = nullptr;
    int musicId = -1;
    int diff = 3;
    int level = 0;
    bool hasSong = false;

    auto* mgr = reinterpret_cast<void* (*)()>(game + activeBuild->categoryManager)();
    if (mgr) {
        const auto* cat = static_cast<const std::uint8_t*>(
            reinterpret_cast<void* (*)(void*)>(game + activeBuild->activeCategory)(mgr));
        if (cat) {
            const std::uint8_t open = *(cat + 0x04);
            const std::int32_t barCount = *reinterpret_cast<const std::int32_t*>(cat + 0x08);
            const std::int32_t activeBar = *reinterpret_cast<const std::int32_t*>(cat + 0x14);
            const auto* listBegin = *reinterpret_cast<const std::uint8_t* const*>(cat + 0x20);
            if (open != 0 && listBegin && activeBar >= 0 && activeBar < barCount && barCount <= 32768) {
                const auto* item = listBegin + static_cast<std::size_t>(activeBar) * 16;
                const std::int32_t itemType = *reinterpret_cast<const std::int32_t*>(item);
                const auto* bar = *reinterpret_cast<const std::uint8_t* const*>(item + 8);
                // Only song rows (1) contain a music pointer. RANDOM (2) holds
                // category metadata and must clear the previous recommendation.
                if (itemType == 1 && bar) {
                    const auto* m = *reinterpret_cast<const std::uint8_t* const*>(bar);
                    const int rawDiff = *reinterpret_cast<const std::int32_t*>(bar + 0x08 + side * 4);
                    if (m && rawDiff >= 0 && rawDiff < 5) {
                        const int mid = *reinterpret_cast<const std::int32_t*>(m + 0x67c);
                        if (mid >= 0 && mid < 100000) {
                            music = m;
                            musicId = mid;
                            diff = rawDiff;
                            level = *(m + 0x3ec + (isDp ? 5 : 0) + diff);
                            hasSong = true;
                        }
                    }
                }
            }
        }
    }

    const SelectPollKey key{music, musicId, diff, level, side, isDp, hasSong, ranqClient.epoch()};
    if (key == lastSelectKey) return;
    lastSelectKey = key;

    selectChart.hasSong = hasSong;
    selectChart.isDp = isDp;
    selectChart.side = side;
    selectChart.musicId = musicId;
    selectChart.difficulty = diff;
    selectChart.level = level;
    fillMusicStrings(hasSong ? music : nullptr, selectChart);

    selectRanqView = ranqClient.queryChart(musicId, selectChart.titleUtf16, selectChart.titleSjis,
                                           diff, level, side, isDp, hasSong);
    textureDirty = true;
}

void pollResultStateLocked() {
    if (!ranqEnabled || !currentResult) return;
    const auto ep = ranqClient.epoch();
    if (ep != lastResultEpoch) {
        lastResultEpoch = ep;
        textureDirty = true;
    }
}

void editBoard(int key) {
    if (key >= 0 && key < 7) {
        const wchar_t digit = static_cast<wchar_t>(L'1' + key);
        if (draftBoard.size() < 7 && draftBoard.find(digit) == std::wstring::npos) {
            draftBoard.push_back(digit);
        }
    } else if (key == 7 && !draftBoard.empty()) {
        draftBoard.pop_back();
    } else if (key == 8) {
        draftBoard.clear();
        queued = false;
        stageLocked = false;
        quickRetryPending = false;
    } else if (key == 9 && parseBoard(draftBoard.c_str(), queuedBoard)) {
        queued = true;
        stageLocked = false;
        quickRetryPending = false;
        draftBoard.clear();
        log("Armed a board from the sub-screen keypad.");
    }
}

// ---------------------------------------------------------------------------
// Sub-screen panel: input
// ---------------------------------------------------------------------------
// The panel position is kept in normalised sub-screen coordinates (0..1) so that
// it can be hit-tested regardless of how the sub screen is presented:
//  * a real second window ("... sub", windowed or WSUB mode): mouse / touch in
//    that window's client area;
//  * spice2x's in-game overlay ("Toggle Sub Screen", fullscreen): the sub screen
//    is a fake swap chain and spice2x delivers touches to the main window using
//    main back-buffer coordinates that span the whole sub screen.

void clickPanel(POINT point) {
    if (currentSelect) {
        if (!ranqEnabled) {
            if (point.y >= kEditorHeader && point.y < kEditorHeight &&
                point.x >= 0 && point.x < kEditorWidth) {
                editBoard(point.x / kKeyWidth);
                textureDirty = true;
            }
            return;
        }
        // Side badge toggle (1P <-> 2P)
        if (point.y >= 6 && point.y <= 30 && point.x >= 346 && point.x <= 452) {
            sideOverride = (selectChart.side == 0) ? 1 : 0;
            lastSelectKey = {};
            pollSelectStateLocked();
            textureDirty = true;
            return;
        }
        // Clickable RANQ recommended board cards
        if (point.y >= kRanqRecTop && point.y < kRanqRecBottom &&
            selectRanqView.status == ranq::Status::Ready && !selectRanqView.negligible) {
            for (int i = 0; i < selectRanqView.recCount; ++i) {
                const int x0 = 8 + i * 112;
                const int x1 = x0 + 106;
                if (point.x >= x0 && point.x < x1) {
                    if (parseBoard(selectRanqView.recs[i].laneText, queuedBoard)) {
                        queued = true;
                        stageLocked = false;
                        quickRetryPending = false;
                        draftBoard.clear();
                        textureDirty = true;
                        log("Armed recommended board from IIDX RANQ.");
                    }
                    return;
                }
            }
        }
        // 10-key keypad
        if (point.y >= kRanqKeypadTop && point.y < kRanqSelectHeight &&
            point.x >= 0 && point.x < kRanqSelectWidth) {
            editBoard(point.x / kRanqKeyWidth);
            textureDirty = true;
        }
    } else if (currentResult && resultCaptured) {
        if (saveBoard(resultBoard)) {
            queuedBoard = resultBoard;
            queued = true;
            resultCaptured = false;
            textureDirty = true;
            log("Saved result board and armed it for the next eligible song.");
        } else {
            log("Could not save result board.");
        }
    }
}

struct PanelFonts {
    HFONT title{};
    HFONT body{};
    HFONT small{};
    HFONT code{};

    PanelFonts() {
        title = CreateFontW(-16, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                            DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
        body = CreateFontW(-14, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
        small = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                            DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
        code = CreateFontW(-16, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           FIXED_PITCH | FF_MODERN, L"Consolas");
    }
};

const PanelFonts& fonts() {
    static const PanelFonts f{};
    return f;
}

const wchar_t* bandLabel(ranq::Band b) {
    switch (b) {
        case ranq::Band::Best: return L"\u6700\u826f";
        case ranq::Band::Good: return L"\u826f";
        default: return L"\u666e\u901a";
    }
}

COLORREF bandColor(ranq::Band b) {
    switch (b) {
        case ranq::Band::Best: return RGB(82, 232, 164);
        case ranq::Band::Good: return RGB(116, 202, 255);
        default: return RGB(154, 166, 190);
    }
}

void fillBoxWithBorder(HDC dc, const RECT& r, COLORREF fill, COLORREF border) {
    const HBRUSH fillBr = CreateSolidBrush(fill);
    const HBRUSH borderBr = CreateSolidBrush(border);
    FillRect(dc, &r, fillBr);
    FrameRect(dc, &r, borderBr);
    DeleteObject(fillBr);
    DeleteObject(borderBr);
}

void drawClassicEditor(HDC dc) {
    RECT header{0, 0, kEditorWidth, kEditorHeader};
    wchar_t armed[8]{};
    if (queued) formatBoard(queuedBoard, armed);
    auto label = std::wstring(L"\u4e0b\u5c40\u677f\u5b50\uff1a") + (queued ? armed : L"\u672a\u6307\u5b9a");
    label += L"     \u8f93\u5165\uff1a" + draftBoard + std::wstring(7 - draftBoard.size(), L'_');
    DrawTextW(dc, label.c_str(), -1, &header, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    const wchar_t* labels[] = {L"1",L"2",L"3",L"4",L"5",L"6",L"7",L"\u9000\u683c",L"\u6e05\u9664",L"\u786e\u8ba4"};
    const auto normal = CreateSolidBrush(RGB(48, 62, 88));
    const auto disabled = CreateSolidBrush(RGB(33, 43, 61));
    for (int key = 0; key < 10; ++key) {
        RECT box{key * kKeyWidth + 2, kEditorHeader + 2, (key + 1) * kKeyWidth - 2, kEditorHeight - 4};
        const bool unavailable = (key < 7 && draftBoard.find(static_cast<wchar_t>(L'1' + key)) != std::wstring::npos) ||
                                 (key == 9 && draftBoard.size() != 7);
        FillRect(dc, &box, unavailable ? disabled : normal);
        DrawTextW(dc, labels[key], -1, &box, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    DeleteObject(normal);
    DeleteObject(disabled);
}

void drawRanqEditor(HDC dc) {
    const auto& f = fonts();
    static constexpr const wchar_t* kDiffShort[5] = {L"SPB", L"SPN", L"SPH", L"SPA", L"SPL"};
    static constexpr COLORREF kDiffBg[5] = {
        RGB(28, 74, 56), RGB(26, 66, 98), RGB(92, 72, 24), RGB(98, 34, 46), RGB(76, 36, 102)
    };
    static constexpr COLORREF kDiffBorder[5] = {
        RGB(64, 180, 128), RGB(72, 168, 236), RGB(224, 180, 68), RGB(236, 96, 112), RGB(188, 108, 244)
    };

    // Row 1: Song Title + [Diff Lv · 1P/2P] badge
    RECT titleRect{10, 6, 340, 30};
    SelectObject(dc, f.title ? f.title : GetStockObject(DEFAULT_GUI_FONT));
    SetTextColor(dc, RGB(242, 246, 255));
    const std::wstring titleText = (selectChart.hasSong && !selectChart.displayTitle.empty())
        ? selectChart.displayTitle
        : std::wstring(L"IIDX RANQ \u9009\u66f2\u63a8\u8350");
    DrawTextW(dc, titleText.c_str(), -1, &titleRect,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    RECT badgeRect{346, 6, 452, 30};
    const int d = (selectChart.difficulty >= 0 && selectChart.difficulty < 5) ? selectChart.difficulty : 3;
    fillBoxWithBorder(dc, badgeRect,
                      selectChart.hasSong ? kDiffBg[d] : RGB(38, 48, 68),
                      selectChart.hasSong ? kDiffBorder[d] : RGB(76, 92, 124));
    wchar_t badgeText[32]{};
    if (selectChart.hasSong && selectChart.isDp) {
        std::swprintf(badgeText, 32, L"DP\u2606%d", selectChart.level);
    } else if (selectChart.hasSong && selectChart.level > 0) {
        std::swprintf(badgeText, 32, L"%ls\u2606%d \u00b7 %dP",
                      kDiffShort[d], selectChart.level, selectChart.side + 1);
    } else {
        std::swprintf(badgeText, 32, L"\u5207\u6362 %dP", selectChart.side + 1);
    }
    SelectObject(dc, f.small ? f.small : GetStockObject(DEFAULT_GUI_FONT));
    SetTextColor(dc, RGB(244, 248, 255));
    DrawTextW(dc, badgeText, -1, &badgeRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    // Row 2: RANQ Option Summary / Status
    RECT statusRect{10, 32, 452, 54};
    std::wstring statusLine;
    COLORREF statusColor = RGB(164, 178, 204);
    switch (selectRanqView.status) {
        case ranq::Status::Ready:
            if (selectRanqView.negligible) {
                statusLine = L"RANQ\uff1a\u8be5\u8c31\u9762\u5404\u677f\u5b50\u4f53\u611f\u5dee\u5f02\u6781\u5c0f\uff08\u6b63\u89c4 / \u955c\u50cf / \u4e71\u5747\u53ef\uff09";
                statusColor = RGB(178, 192, 216);
            } else {
                const double bestPct = 100.0 * selectRanqView.randomBestCount / 5040.0;
                const double goodPct = 100.0 * selectRanqView.randomGoodPlusCount / 5040.0;
                wchar_t buf[160]{};
                std::swprintf(buf, 160,
                              L"\u6b63\u89c4:%ls   \u955c\u50cf:%ls   R\u4e71:\u826f+%d/12   RANDOM:\u6700\u826f%.1f%% (\u826f+%.1f%%)",
                              bandLabel(selectRanqView.regularBand),
                              bandLabel(selectRanqView.mirrorBand),
                              selectRanqView.rRandomGoodPlusCount,
                              bestPct, goodPct);
                statusLine = buf;
                statusColor = RGB(214, 226, 248);
            }
            break;
        case ranq::Status::ChartLoading:
            statusLine = L"IIDX RANQ \u4e91\u7aef\u8bfb\u53d6 5040 \u677f\u5b50\u6392\u884c\u4e2d...";
            statusColor = RGB(120, 204, 255);
            break;
        case ranq::Status::CatalogLoading:
            statusLine = L"IIDX RANQ \u6b63\u5728\u540c\u6b65\u66f2\u5e93\u7d22\u5f15...";
            statusColor = RGB(120, 204, 255);
            break;
        case ranq::Status::NotInRanq:
            statusLine = L"RANQ \u6682\u672a\u6536\u5f55\u8be5\u8c31\u9762\uff08\u5f53\u524d\u6536\u5f55 SP\u260612 \u5168 656 \u66f2\uff09";
            break;
        case ranq::Status::DoublePlay:
            statusLine = L"IIDX RANQ \u4ec5\u652f\u6301 SP \u5355\u6253 7 \u952e\u8c31\u9762";
            break;
        case ranq::Status::FetchError:
            statusLine = L"IIDX RANQ \u7f51\u7edc\u8bf7\u6c42\u8d85\u65f6\uff08\u5207\u6b4c\u540e\u81ea\u52a8\u91cd\u8bd5\uff09";
            statusColor = RGB(240, 148, 148);
            break;
        default:
            statusLine = L"\u5c55\u5f00\u9009\u66f2\u6587\u4ef6\u5939\u5e76\u505c\u7559\u5728\u66f2\u76ee\u4e0a\uff0c\u5373\u53ef\u81ea\u52a8\u663e\u793a\u63a8\u8350\u677f\u5b50";
            break;
    }
    SetTextColor(dc, statusColor);
    DrawTextW(dc, statusLine.c_str(), -1, &statusRect,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    // Row 3: 4 Clickable Recommended Board Cards
    wchar_t armedText[8]{};
    if (queued) formatBoard(queuedBoard, armedText);

    if (selectRanqView.status == ranq::Status::Ready && !selectRanqView.negligible && selectRanqView.recCount > 0) {
        for (int i = 0; i < selectRanqView.recCount; ++i) {
            const auto& rec = selectRanqView.recs[i];
            const int x0 = 8 + i * 112;
            const RECT card{x0, kRanqRecTop, x0 + 106, kRanqRecBottom};
            const bool isArmed = queued && std::wcscmp(armedText, rec.laneText) == 0;
            const COLORREF bg = isArmed ? RGB(26, 68, 54) : RGB(33, 42, 62);
            const COLORREF br = isArmed ? RGB(86, 238, 168)
                                        : (rec.band == ranq::Band::Best ? RGB(64, 136, 112) : RGB(58, 86, 124));
            fillBoxWithBorder(dc, card, bg, br);

            wchar_t meta[32]{};
            std::swprintf(meta, 32, L"#%d \u76bf%ls", rec.rank, rec.scratchKeys);
            RECT topHalf{x0 + 4, kRanqRecTop + 3, x0 + 102, kRanqRecTop + 21};
            SelectObject(dc, f.small ? f.small : GetStockObject(DEFAULT_GUI_FONT));
            SetTextColor(dc, bandColor(rec.band));
            DrawTextW(dc, meta, -1, &topHalf, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            RECT botHalf{x0 + 4, kRanqRecTop + 21, x0 + 102, kRanqRecBottom - 3};
            SelectObject(dc, f.code ? f.code : GetStockObject(DEFAULT_GUI_FONT));
            SetTextColor(dc, isArmed ? RGB(132, 255, 196) : RGB(244, 248, 255));
            DrawTextW(dc, rec.laneText, -1, &botHalf, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
    } else {
        RECT emptyBox{8, kRanqRecTop, 452, kRanqRecBottom};
        fillBoxWithBorder(dc, emptyBox, RGB(27, 34, 50), RGB(46, 58, 82));
        SelectObject(dc, f.small ? f.small : GetStockObject(DEFAULT_GUI_FONT));
        SetTextColor(dc, RGB(132, 146, 174));
        DrawTextW(dc, L"\u70b9\u51fb\u63a8\u8350\u677f\u53f7\u53ef\u4e00\u952e\u9501\u5b9a\u4e0b\u5c40\uff1b\u4e5f\u53ef\u5728\u4e0b\u65b9\u624b\u52a8\u8f93\u5165 1-7 \u6392\u5217",
                  -1, &emptyBox, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    // Divider
    RECT divLine{8, 114, 452, 115};
    const HBRUSH divBr = CreateSolidBrush(RGB(48, 60, 86));
    FillRect(dc, &divLine, divBr);
    DeleteObject(divBr);

    // Row 4: Armed Board + Keypad Draft + Live 5040 Rank Evaluation
    SelectObject(dc, f.body ? f.body : GetStockObject(DEFAULT_GUI_FONT));
    RECT armedRect{10, 118, 272, 156};
    std::wstring armedLine = std::wstring(L"\u4e0b\u5c40\uff1a") + (queued ? armedText : L"\u672a\u6307\u5b9a");
    COLORREF armedCol = queued ? RGB(132, 246, 192) : RGB(220, 228, 246);
    if (queued && selectChart.hasSong && !selectChart.isDp) {
        const auto ev = ranqClient.evaluateBoard(selectChart.musicId, selectChart.titleUtf16,
                                                 selectChart.titleSjis, selectChart.difficulty,
                                                 selectChart.side, armedText);
        if (ev.valid) {
            wchar_t rankTag[48]{};
            std::swprintf(rankTag, 48, L"  (#%d/5040 %ls)", ev.rank, bandLabel(ev.band));
            armedLine += rankTag;
            armedCol = bandColor(ev.band);
        }
    }
    SetTextColor(dc, armedCol);
    DrawTextW(dc, armedLine.c_str(), -1, &armedRect,
              DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    RECT draftRect{276, 118, 452, 156};
    std::wstring draftLine = L"\u8f93\u5165\uff1a" + draftBoard + std::wstring(7 - draftBoard.size(), L'_');
    if (draftBoard.size() == 7 && selectChart.hasSong && !selectChart.isDp) {
        const auto ev = ranqClient.evaluateBoard(selectChart.musicId, selectChart.titleUtf16,
                                                 selectChart.titleSjis, selectChart.difficulty,
                                                 selectChart.side, draftBoard.c_str());
        if (ev.valid) {
            wchar_t rankTag[32]{};
            std::swprintf(rankTag, 32, L" #%d", ev.rank);
            draftLine += rankTag;
        }
    }
    SetTextColor(dc, RGB(232, 238, 252));
    DrawTextW(dc, draftLine.c_str(), -1, &draftRect,
              DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    // Row 5: 10-Key Keypad
    const wchar_t* labels[] = {L"1",L"2",L"3",L"4",L"5",L"6",L"7",L"\u9000\u683c",L"\u6e05\u9664",L"\u786e\u8ba4"};
    const HBRUSH normal = CreateSolidBrush(RGB(46, 60, 88));
    const HBRUSH disabled = CreateSolidBrush(RGB(31, 40, 58));
    const HBRUSH confirmReady = CreateSolidBrush(RGB(34, 108, 86));
    for (int key = 0; key < 10; ++key) {
        RECT box{key * kRanqKeyWidth + 2, kRanqKeypadTop, (key + 1) * kRanqKeyWidth - 2, kRanqKeypadBottom};
        const bool unavailable = (key < 7 && draftBoard.find(static_cast<wchar_t>(L'1' + key)) != std::wstring::npos) ||
                                 (key == 9 && draftBoard.size() != 7);
        const HBRUSH br = unavailable ? disabled : (key == 9 ? confirmReady : normal);
        FillRect(dc, &box, br);
        SetTextColor(dc, unavailable ? RGB(112, 124, 148) : RGB(242, 246, 255));
        DrawTextW(dc, labels[key], -1, &box, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    DeleteObject(normal);
    DeleteObject(disabled);
    DeleteObject(confirmReady);
}

void drawRanqResult(HDC dc, int width, int height) {
    const auto& f = fonts();
    wchar_t code[8]{};
    formatBoard(resultBoard, code);

    ranq::BoardEval ev{};
    if (stageChart.hasSong && !stageChart.isDp) {
        ev = ranqClient.evaluateBoard(stageChart.musicId, stageChart.titleUtf16,
                                      stageChart.titleSjis, stageChart.difficulty,
                                      stageChart.side, code);
    }

    if (ev.valid) {
        RECT r1{10, 6, width - 10, 36};
        SelectObject(dc, f.title ? f.title : GetStockObject(DEFAULT_GUI_FONT));
        SetTextColor(dc, RGB(242, 246, 255));
        const auto label = std::wstring(resultCaptured ? L"\u4fdd\u5b58\u540c\u4e00\u677f\u5b50\uff0c\u4e0b\u5c40\u590d\u7528  " : L"\u5df2\u4fdd\u5b58\uff0c\u4e0b\u5c40\u590d\u7528  ") + code;
        DrawTextW(dc, label.c_str(), -1, &r1, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        RECT r2{10, 36, width - 10, height - 6};
        SelectObject(dc, f.body ? f.body : GetStockObject(DEFAULT_GUI_FONT));
        SetTextColor(dc, bandColor(ev.band));
        wchar_t rankLine[128]{};
        std::swprintf(rankLine, 128, L"RANQ \u6392\u884c\uff1a#%d / 5040\uff08Top %.1f%% \u00b7 %ls \u00b7 %dP\uff09",
                      ev.rank, ev.topPercent, bandLabel(ev.band), stageChart.side + 1);
        DrawTextW(dc, rankLine, -1, &r2, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else {
        RECT full{0, 0, width, height};
        SelectObject(dc, f.title ? f.title : GetStockObject(DEFAULT_GUI_FONT));
        SetTextColor(dc, RGB(242, 246, 255));
        const auto label = std::wstring(resultCaptured ? L"\u4fdd\u5b58\u540c\u4e00\u677f\u5b50\uff0c\u4e0b\u5c40\u590d\u7528  " : L"\u5df2\u4fdd\u5b58\uff0c\u4e0b\u5c40\u590d\u7528  ") + code;
        DrawTextW(dc, label.c_str(), -1, &full, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
}

int panelWidth() {
    if (currentSelect) return ranqEnabled ? kRanqSelectWidth : kEditorWidth;
    return ranqEnabled ? kRanqResultWidth : 240;
}
int panelHeight() {
    if (currentSelect) return ranqEnabled ? kRanqSelectHeight : kEditorHeight;
    return ranqEnabled ? kRanqResultHeight : 48;
}

// Normalised point (0..1 across the sub screen) -> panel-local pixel point.
bool panelPoint(float nx, float ny, POINT& local) {
    if ((!currentSelect && !currentResult) || !panelVisible) return false;
    if (nx < panelLeft || nx >= panelRight || ny < panelTop || ny >= panelBottom) return false;
    local = {static_cast<LONG>((nx - panelLeft) / (panelRight - panelLeft) * panelWidth()),
             static_cast<LONG>((ny - panelTop) / (panelBottom - panelTop) * panelHeight())};
    return true;
}

struct Subclass {
    HWND hwnd;
    WNDPROC original;
    bool sub;
};
std::array<Subclass, 4> subclasses{};
std::atomic<int> subclassCount{0};
std::atomic<bool> panelActive{false};
int mainWidth = 1920, mainHeight = 1080;
std::array<DWORD, 16> panelTouches{};
int touchLogBudget = 12;

using GetTouchInputInfoFn = BOOL (WINAPI*)(HTOUCHINPUT, UINT, PTOUCHINPUT, int);

// spice2x replaces GetTouchInputInfo in the game's import table (its touch
// emulation hands out fake HTOUCHINPUT values), so read touches through the
// game's own import rather than our module's.
GetTouchInputInfoFn gameGetTouchInputInfo() {
    static std::uintptr_t* slot = [] () -> std::uintptr_t* {
        if (!game) return nullptr;
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(game);
        const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(game + dos->e_lfanew);
        const auto& dir = pe->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
        if (!dir.VirtualAddress) return nullptr;
        for (auto* desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(game + dir.VirtualAddress);
             desc->Name; ++desc) {
            if (_stricmp(reinterpret_cast<const char*>(game + desc->Name), "user32.dll") != 0) continue;
            auto* names = reinterpret_cast<const IMAGE_THUNK_DATA64*>(
                game + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
            auto* iat = reinterpret_cast<std::uintptr_t*>(game + desc->FirstThunk);
            for (int i = 0; names[i].u1.AddressOfData; ++i) {
                if (IMAGE_SNAP_BY_ORDINAL64(names[i].u1.Ordinal)) continue;
                const auto* byName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(game + names[i].u1.AddressOfData);
                if (std::strcmp(reinterpret_cast<const char*>(byName->Name), "GetTouchInputInfo") == 0) return &iat[i];
            }
        }
        return nullptr;
    }();
    if (slot && *slot) return reinterpret_cast<GetTouchInputInfoFn>(*slot);
    return &GetTouchInputInfo;
}

bool trackedTouch(DWORD id) {
    for (auto value : panelTouches) if (value == id + 1) return true;
    return false;
}
void trackTouch(DWORD id) {
    for (auto& value : panelTouches) if (!value) { value = id + 1; return; }
}
void untrackTouch(DWORD id) {
    for (auto& value : panelTouches) if (value == id + 1) value = 0;
}

LRESULT CALLBACK windowInput(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    WNDPROC original{};
    bool sub = false;
    const int registered = subclassCount.load(std::memory_order_acquire);
    for (int i = 0; i < registered; ++i) {
        if (subclasses[i].hwnd == hwnd) {
            original = subclasses[i].original;
            sub = subclasses[i].sub;
            break;
        }
    }
    if (!original) return DefWindowProcW(hwnd, message, wp, lp);

    const bool relevant = (message == WM_TOUCH) ||
                          (sub && (message == WM_LBUTTONDOWN || message == WM_LBUTTONUP));
    if (!relevant || !panelActive.load(std::memory_order_acquire)) {
        return CallWindowProcW(original, hwnd, message, wp, lp);
    }

    {
        std::lock_guard lock(uiMutex);
        if (sub && (message == WM_LBUTTONDOWN || message == WM_LBUTTONUP)) {
            RECT client{};
            GetClientRect(hwnd, &client);
            POINT local{};
            const float nx = static_cast<short>(LOWORD(lp)) / static_cast<float>(client.right ? client.right : 1);
            const float ny = static_cast<short>(HIWORD(lp)) / static_cast<float>(client.bottom ? client.bottom : 1);
            if (panelPoint(nx, ny, local)) {
                if (message == WM_LBUTTONUP) clickPanel(local);
                return 0;
            }
        }

        if (message == WM_TOUCH) {
            const UINT count = LOWORD(wp);
            TOUCHINPUT touches[32]{};
            const auto handle = reinterpret_cast<HTOUCHINPUT>(lp);
            if (count && count <= 32 &&
                gameGetTouchInputInfo()(handle, count, touches, sizeof(TOUCHINPUT))) {
                RECT client{};
                if (sub) GetClientRect(hwnd, &client);
                UINT consumed = 0;
                for (UINT i = 0; i < count; ++i) {
                    const auto& touch = touches[i];
                    float nx{}, ny{};
                    if (sub) {
                        POINT point{TOUCH_COORD_TO_PIXEL(touch.x), TOUCH_COORD_TO_PIXEL(touch.y)};
                        ScreenToClient(hwnd, &point);
                        nx = point.x / static_cast<float>(client.right ? client.right : 1);
                        ny = point.y / static_cast<float>(client.bottom ? client.bottom : 1);
                    } else {
                        nx = touch.x / 100.0f / static_cast<float>(mainWidth);
                        ny = touch.y / 100.0f / static_cast<float>(mainHeight);
                    }
                    POINT local{};
                    const bool inside = panelPoint(nx, ny, local);
                    if ((currentSelect || currentResult) && touchLogBudget > 0 &&
                        (touch.dwFlags & (TOUCHEVENTF_DOWN | TOUCHEVENTF_UP))) {
                        --touchLogBudget;
                        char text[192]{};
                        wsprintfA(text, "Touch %s on %s window: raw=(%d,%d) norm=(%d,%d)/1000 panel=%s",
                                  (touch.dwFlags & TOUCHEVENTF_DOWN) ? "down" : "up", sub ? "sub" : "main",
                                  static_cast<int>(touch.x / 100), static_cast<int>(touch.y / 100),
                                  static_cast<int>(nx * 1000), static_cast<int>(ny * 1000),
                                  inside ? "hit" : (panelVisible ? "miss" : "hidden"));
                        log(text);
                    }
                    if (touch.dwFlags & TOUCHEVENTF_DOWN) {
                        if (inside) { trackTouch(touch.dwID); ++consumed; }
                    } else if (trackedTouch(touch.dwID)) {
                        ++consumed;
                        if (touch.dwFlags & TOUCHEVENTF_UP) {
                            untrackTouch(touch.dwID);
                            if (inside) clickPanel(local);
                        }
                    }
                }
                if (consumed == count) {
                    CloseTouchInputHandle(handle);
                    return 0;
                }
            }
        }
    }
    return CallWindowProcW(original, hwnd, message, wp, lp);
}

// Runs on our own background init thread (never inside a D3D9 Present/StretchRect
// callback!) and uses InternalGetWindowText so we never send synchronous WM_GETTEXT
// messages to the game's window thread while it may be waiting on D3D/splash locks.
BOOL CALLBACK attachWindow(HWND hwnd, LPARAM) {
    DWORD pid{};
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) return TRUE;
    wchar_t title[128]{};
    if (!InternalGetWindowText(hwnd, title, 128)) return TRUE;
    const std::wstring name(title);
    if (!name.starts_with(L"beatmania IIDX")) return TRUE;
    const bool sub = name.ends_with(L" sub");
    const int current = subclassCount.load(std::memory_order_acquire);
    for (int i = 0; i < current; ++i) if (subclasses[i].hwnd == hwnd) return TRUE;
    if (current >= static_cast<int>(subclasses.size())) return FALSE;
    auto& entry = subclasses[current];
    entry.hwnd = hwnd;
    entry.sub = sub;
    entry.original = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC));
    if (!entry.original) return TRUE;
    subclassCount.store(current + 1, std::memory_order_release);  // publish before swapping so windowInput can find original
    if (!SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(windowInput))) {
        subclassCount.store(current, std::memory_order_release);
        return TRUE;
    }
    log(sub ? "Attached sub-screen window input." : "Attached main window input (overlay sub-screen touches).");
    return TRUE;
}

void attachWindows() {
    if (subclassCount.load(std::memory_order_acquire) >= 2) return;
    EnumWindows(attachWindow, 0);
}

void hidePanel() {
    panelActive.store(false, std::memory_order_release);
    currentResult = nullptr;
    currentSelect = nullptr;
    resultCaptured = false;
    panelVisible = false;
    panelTouches = {};
    textureDirty = true;
}

void showPanel(int, int) {
    textureDirty = true;
    panelActive.store(true, std::memory_order_release);
}

// ---------------------------------------------------------------------------
// Sub-screen panel: rendering
// ---------------------------------------------------------------------------
// The panel is drawn with GDI into a lockable offscreen surface and copied onto
// the sub-screen back buffer with StretchRect, so it does not depend on the
// current scene or pipeline state of whoever owns the device.

using PresentFn = HRESULT (WINAPI*)(IDirect3DDevice9*, const RECT*, const RECT*, HWND, const RGNDATA*);
using PresentExFn = HRESULT (WINAPI*)(IDirect3DDevice9Ex*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);
using ResetFn = HRESULT (WINAPI*)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
using ResetExFn = HRESULT (WINAPI*)(IDirect3DDevice9Ex*, D3DPRESENT_PARAMETERS*, D3DDISPLAYMODEEX*);
using SwapPresentFn = HRESULT (WINAPI*)(IDirect3DSwapChain9*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD);
using CreateSwapChainFn = HRESULT (WINAPI*)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*, IDirect3DSwapChain9**);
using CreateRenderTargetFn = HRESULT (WINAPI*)(IDirect3DDevice9*, UINT, UINT, D3DFORMAT, D3DMULTISAMPLE_TYPE,
                                               DWORD, BOOL, IDirect3DSurface9**, HANDLE*);
using StretchRectFn = HRESULT (WINAPI*)(IDirect3DDevice9*, IDirect3DSurface9*, const RECT*, IDirect3DSurface9*,
                                        const RECT*, D3DTEXTUREFILTERTYPE);
ResetFn originalReset;
ResetExFn originalResetEx;
PresentFn originalPresent;
PresentExFn originalPresentEx;
SwapPresentFn originalSwapPresent;
CreateSwapChainFn originalCreateSwapChain;
CreateRenderTargetFn originalCreateRenderTarget;
StretchRectFn originalStretchRect;

IDirect3DSurface9* panelSurface;
IDirect3DDevice9* panelDevice;
int panelSurfaceWidth{}, panelSurfaceHeight{};

// spice2x emulates the fullscreen IIDX sub screen with a fake swap chain whose
// back buffers are plain render targets created right after the real
// CreateAdditionalSwapChain call fails. Remember all backing render targets.
struct PendingSubChain {
    UINT remaining;
    DWORD thread;
    UINT width, height;
    D3DFORMAT format;
} pendingSub{};
std::array<IDirect3DSurface9*, 8> fakeSubSurfaces{};
std::size_t fakeSubSurfaceCount = 0;

bool isFakeSubSurface(const IDirect3DSurface9* surface) {
    if (!surface) return false;
    for (std::size_t i = 0; i < fakeSubSurfaceCount; ++i) {
        if (fakeSubSurfaces[i] == surface) return true;
    }
    return false;
}

void rememberFakeSubSurface(IDirect3DSurface9* surface, UINT width, UINT height) {
    if (!surface || isFakeSubSurface(surface)) return;
    if (fakeSubSurfaceCount < fakeSubSurfaces.size()) {
        fakeSubSurfaces[fakeSubSurfaceCount++] = surface;
    } else {
        fakeSubSurfaces[fakeSubSurfaceCount % fakeSubSurfaces.size()] = surface;
    }
    char text[160]{};
    wsprintfA(text, "Found spice2x overlay sub-screen buffer #%u %ux%u at %p.",
              static_cast<unsigned>(fakeSubSurfaceCount), width, height, static_cast<void*>(surface));
    log(text);
}

void paintPanel(HDC dc, int width, int height) {
    RECT r{0, 0, width, height};
    if (ranqEnabled) {
        fillBoxWithBorder(dc, r, RGB(21, 27, 40), RGB(60, 76, 108));
    } else {
        const auto brush = CreateSolidBrush(RGB(29, 35, 50));
        FillRect(dc, &r, brush);
        DeleteObject(brush);
    }
    SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(238, 243, 255));
    if (currentSelect) {
        if (ranqEnabled) drawRanqEditor(dc);
        else drawClassicEditor(dc);
    } else {
        if (ranqEnabled) {
            drawRanqResult(dc, width, height);
        } else {
            wchar_t code[8]{};
            formatBoard(resultBoard, code);
            const auto label = std::wstring(resultCaptured ? L"保存同一板子，下局复用  " : L"已保存，下局复用  ") + code;
            DrawTextW(dc, label.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }
}

void logOnce(int slot, const char* text, HRESULT hr) {
    static bool done[8]{};
    if (slot < 0 || slot >= 8 || done[slot]) return;
    done[slot] = true;
    char message[192]{};
    wsprintfA(message, "%s (hr=0x%08lx)", text, static_cast<unsigned long>(hr));
    log(message);
}

void releasePanelSurface() {
    if (panelSurface) { panelSurface->Release(); panelSurface = nullptr; }
    panelDevice = nullptr;
    textureDirty = true;
}

bool updatePanelSurface(IDirect3DDevice9* device) {
    if (currentSelect) pollSelectStateLocked();
    else if (currentResult) pollResultStateLocked();

    const int width = panelWidth(), height = panelHeight();
    if (panelSurface && (panelDevice != device || panelSurfaceWidth != width || panelSurfaceHeight != height)) {
        releasePanelSurface();
    }
    if (!panelSurface) {
        const HRESULT hr = device->CreateOffscreenPlainSurface(width, height, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT,
                                                               &panelSurface, nullptr);
        if (FAILED(hr)) {
            logOnce(0, "Could not create panel surface", hr);
            panelSurface = nullptr;
            return false;
        }
        panelDevice = device;
        panelSurfaceWidth = width;
        panelSurfaceHeight = height;
        textureDirty = true;
    }
    if (!textureDirty) return true;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void* pixels{};
    const HDC dc = CreateCompatibleDC(nullptr);
    const HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    bool ok = false;
    if (bitmap && pixels) {
        const auto old = SelectObject(dc, bitmap);
        paintPanel(dc, width, height);
        GdiFlush();
        D3DLOCKED_RECT upload{};
        const HRESULT lockResult = panelSurface->LockRect(&upload, nullptr, 0);
        if (FAILED(lockResult)) logOnce(1, "Could not lock panel surface", lockResult);
        if (SUCCEEDED(lockResult)) {
            for (int y = 0; y < height; ++y) {
                std::memcpy(static_cast<char*>(upload.pBits) + y * upload.Pitch,
                            static_cast<char*>(pixels) + y * width * 4, width * 4);
            }
            panelSurface->UnlockRect();
            textureDirty = false;
            ok = true;
        }
        SelectObject(dc, old);
    }
    if (bitmap) DeleteObject(bitmap);
    DeleteDC(dc);
    return ok;
}

// Copy the panel into the bottom-right corner of a sub-screen back buffer.
void blitPanel(IDirect3DDevice9* device, IDirect3DSurface9* target) {
    if (!currentSelect && !currentResult) return;
    D3DSURFACE_DESC desc{};
    if (FAILED(target->GetDesc(&desc)) || !desc.Width || !desc.Height) return;
    if (!updatePanelSurface(device)) return;
    const float scale = static_cast<float>(desc.Width) / 1280.0f;
    const float w = panelWidth() * scale, h = panelHeight() * scale;
    const float x = desc.Width - w - 18 * scale, y = desc.Height - h - 26 * scale;
    const RECT dest{static_cast<LONG>(x), static_cast<LONG>(y), static_cast<LONG>(x + w), static_cast<LONG>(y + h)};
    const HRESULT copyResult = originalStretchRect(device, panelSurface, nullptr, target, &dest, D3DTEXF_LINEAR);
    if (FAILED(copyResult)) {
        char text[128]{};
        wsprintfA(text, "Could not copy panel onto %ux%u sub-screen format %d", desc.Width, desc.Height,
                  static_cast<int>(desc.Format));
        logOnce(2, text, copyResult);
    }
    if (SUCCEEDED(copyResult)) {
        panelLeft = dest.left / static_cast<float>(desc.Width);
        panelTop = dest.top / static_cast<float>(desc.Height);
        panelRight = dest.right / static_cast<float>(desc.Width);
        panelBottom = dest.bottom / static_cast<float>(desc.Height);
        if (!panelVisible) {
            panelVisible = true;
            static bool announced = false;
            if (!announced) {
                announced = true;
                char text[128]{};
                wsprintfA(text, "Drawing Random panel on %ux%u sub-screen (%s).", desc.Width, desc.Height,
                          isFakeSubSurface(target) ? "spice2x overlay" : "sub-screen swap chain");
                log(text);
            }
        }
    }
}

void rememberMainSize(IDirect3DDevice9* device) {
    IDirect3DSurface9* back{};
    if (SUCCEEDED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back))) {
        D3DSURFACE_DESC desc{};
        if (SUCCEEDED(back->GetDesc(&desc)) && desc.Width && desc.Height) {
            mainWidth = static_cast<int>(desc.Width);
            mainHeight = static_cast<int>(desc.Height);
        }
        back->Release();
    }
}

void drawAll(IDirect3DDevice9* device) {
    if (!panelActive.load(std::memory_order_acquire)) return;
    std::lock_guard lock(uiMutex);
    if (!currentSelect && !currentResult) return;
    rememberMainSize(device);
    // IIDX keeps the sub screen on swap chain 1 when it is a real swap chain.
    for (UINT i = 1; i < 8; ++i) {
        IDirect3DSwapChain9* swap{};
        if (FAILED(device->GetSwapChain(i, &swap))) break;
        IDirect3DSurface9* back{};
        if (SUCCEEDED(swap->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &back))) {
            blitPanel(device, back);
            back->Release();
        }
        swap->Release();
    }
}

HRESULT WINAPI present(IDirect3DDevice9* d, const RECT* a, const RECT* b, HWND w, const RGNDATA* r) {
    drawAll(d);
    return originalPresent(d, a, b, w, r);
}
HRESULT WINAPI presentEx(IDirect3DDevice9Ex* d, const RECT* a, const RECT* b, HWND w, const RGNDATA* r, DWORD flags) {
    drawAll(d);
    return originalPresentEx(d, a, b, w, r, flags);
}
HRESULT WINAPI swapPresent(IDirect3DSwapChain9* s, const RECT* a, const RECT* b, HWND w, const RGNDATA* r, DWORD flags) {
    IDirect3DDevice9* device{};
    if (SUCCEEDED(s->GetDevice(&device))) { drawAll(device); device->Release(); }
    return originalSwapPresent(s, a, b, w, r, flags);
}

HRESULT WINAPI createSwapChain(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* params, IDirect3DSwapChain9** out) {
    const HRESULT hr = originalCreateSwapChain(device, params, out);
    if (FAILED(hr) && params) {
        std::lock_guard lock(uiMutex);
        const UINT count = params->BackBufferCount ? params->BackBufferCount : 1;
        fakeSubSurfaces = {};
        fakeSubSurfaceCount = 0;
        pendingSub = {count > fakeSubSurfaces.size() ? static_cast<UINT>(fakeSubSurfaces.size()) : count,
                      GetCurrentThreadId(), params->BackBufferWidth, params->BackBufferHeight,
                      params->BackBufferFormat};
    }
    return hr;
}

HRESULT WINAPI createRenderTarget(IDirect3DDevice9* device, UINT width, UINT height, D3DFORMAT format,
                                  D3DMULTISAMPLE_TYPE samples, DWORD quality, BOOL lockable,
                                  IDirect3DSurface9** out, HANDLE* shared) {
    const HRESULT hr = originalCreateRenderTarget(device, width, height, format, samples, quality, lockable, out, shared);
    std::lock_guard lock(uiMutex);
    if (pendingSub.remaining > 0 && pendingSub.thread == GetCurrentThreadId()) {
        if (SUCCEEDED(hr) && out && *out && !lockable && width == pendingSub.width &&
            height == pendingSub.height &&
            (pendingSub.format == D3DFMT_UNKNOWN || format == pendingSub.format)) {
            --pendingSub.remaining;
            rememberFakeSubSurface(*out, width, height);
        } else {
            pendingSub.remaining = 0;
        }
    }
    return hr;
}

// With a fake sub-screen swap chain the game renders its sub-screen UI to an
// intermediate target and StretchRects it into the fake back buffer every frame;
// spice2x's overlay and capture then read that buffer. Draw the panel right
// after the game's copy so every reader sees it.
HRESULT WINAPI stretchRect(IDirect3DDevice9* device, IDirect3DSurface9* source, const RECT* sourceRect,
                           IDirect3DSurface9* dest, const RECT* destRect, D3DTEXTUREFILTERTYPE filter) {
    const HRESULT hr = originalStretchRect(device, source, sourceRect, dest, destRect, filter);
    if (SUCCEEDED(hr) && panelActive.load(std::memory_order_acquire) && dest && source != panelSurface) {
        std::lock_guard lock(uiMutex);
        if ((currentSelect || currentResult) && isFakeSubSurface(dest)) {
            rememberMainSize(device);
            blitPanel(device, dest);
        }
    }
    return hr;
}

HRESULT WINAPI reset(IDirect3DDevice9* device, D3DPRESENT_PARAMETERS* p) {
    { std::lock_guard lock(uiMutex); releasePanelSurface(); panelVisible = false; }
    return originalReset(device, p);
}
HRESULT WINAPI resetEx(IDirect3DDevice9Ex* device, D3DPRESENT_PARAMETERS* p, D3DDISPLAYMODEEX* mode) {
    { std::lock_guard lock(uiMutex); releasePanelSurface(); panelVisible = false; }
    return originalResetEx(device, p, mode);
}

bool inModule(HMODULE mod, const void* address) {
    if (!mod || !address) return false;
    const auto* base = reinterpret_cast<const std::uint8_t*>(mod);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const auto ptr = reinterpret_cast<std::uintptr_t>(address);
    const auto start = reinterpret_cast<std::uintptr_t>(base);
    return ptr >= start && ptr < start + nt->OptionalHeader.SizeOfImage;
}

bool installRenderer() {
    // Load System32\d3d9.dll directly to bypass spice2x IAT wrappers, and create
    // the temporary probe device via IDirect3D9::CreateDevice (slot 16) +
    // QueryInterface(IDirect3DDevice9Ex) rather than CreateDeviceEx (slot 20).
    // Early hooks such as spicefast intercept CreateDeviceEx and patch the first
    // device's per-instance heap vtable in place; avoiding CreateDeviceEx keeps
    // both our hooked d3d9 method targets and spicefast's game-device hook intact.
    HMODULE d3d9 = LoadLibraryExW(L"d3d9.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!d3d9) return false;
    using Direct3DCreate9ExFn = HRESULT (WINAPI*)(UINT, IDirect3D9Ex**);
    const auto createEx = reinterpret_cast<Direct3DCreate9ExFn>(
        reinterpret_cast<void*>(GetProcAddress(d3d9, "Direct3DCreate9Ex")));
    if (!createEx) return false;
    IDirect3D9Ex* api{};
    if (FAILED(createEx(D3D_SDK_VERSION, &api)) || !api) return false;
    HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 8, 8, nullptr, nullptr, module, nullptr);
    D3DPRESENT_PARAMETERS p{};
    p.Windowed = TRUE;
    p.SwapEffect = D3DSWAPEFFECT_DISCARD;
    p.hDeviceWindow = window;
    p.BackBufferWidth = 8;
    p.BackBufferHeight = 8;
    p.BackBufferFormat = D3DFMT_X8R8G8B8;
    constexpr DWORD kFlags = D3DCREATE_SOFTWARE_VERTEXPROCESSING | D3DCREATE_MULTITHREADED | D3DCREATE_NOWINDOWCHANGES;
    IDirect3DDevice9Ex* device{};
    IDirect3DDevice9* baseDevice{};
    HRESULT status = api->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window, kFlags, &p, &baseDevice);
    if (SUCCEEDED(status) && baseDevice) {
        status = baseDevice->QueryInterface(__uuidof(IDirect3DDevice9Ex), reinterpret_cast<void**>(&device));
        baseDevice->Release();
    }
    if (FAILED(status) || !device) {
        status = api->CreateDeviceEx(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, window, kFlags, &p, nullptr, &device);
    }
    bool ok = false;
    if (SUCCEEDED(status) && device) {
        IDirect3DSwapChain9* swap{};
        if (SUCCEEDED(device->GetSwapChain(0, &swap)) && swap) {
            auto** table = *reinterpret_cast<void***>(device);
            auto** chain = *reinterpret_cast<void***>(swap);
            if (!inModule(d3d9, table[13]) || !inModule(d3d9, table[17]) || !inModule(d3d9, table[121])) {
                log("Warning: D3D9 device vtable already redirected outside d3d9.dll before hook install.");
            }
            const auto hook = [](void* target, void* replacement, void** original) {
                return MH_CreateHook(target, replacement, original) == MH_OK && MH_QueueEnableHook(target) == MH_OK;
            };
            ok = hook(table[16], reinterpret_cast<void*>(reset), reinterpret_cast<void**>(&originalReset)) &&
                 hook(table[132], reinterpret_cast<void*>(resetEx), reinterpret_cast<void**>(&originalResetEx)) &&
                 hook(table[17], reinterpret_cast<void*>(present), reinterpret_cast<void**>(&originalPresent)) &&
                 hook(table[121], reinterpret_cast<void*>(presentEx), reinterpret_cast<void**>(&originalPresentEx)) &&
                 hook(chain[3], reinterpret_cast<void*>(swapPresent), reinterpret_cast<void**>(&originalSwapPresent)) &&
                 hook(table[13], reinterpret_cast<void*>(createSwapChain), reinterpret_cast<void**>(&originalCreateSwapChain)) &&
                 hook(table[28], reinterpret_cast<void*>(createRenderTarget), reinterpret_cast<void**>(&originalCreateRenderTarget)) &&
                 hook(table[34], reinterpret_cast<void*>(stretchRect), reinterpret_cast<void**>(&originalStretchRect));
            swap->Release();
        }
        device->Release();
    }
    if (window) DestroyWindow(window);
    api->Release();
    return ok;
}

void captureStageChartLocked(int selectedSide) {
    stageChart = {};
    stageChart.side = selectedSide;
    if (!activeBuild) return;
    const auto* gs = game + activeBuild->gameState;
    stageChart.isDp = (*reinterpret_cast<const std::int32_t*>(gs + 0x04) != 0);
    const auto* m = *reinterpret_cast<const std::uint8_t* const*>(gs + 0x30);
    const int d = *reinterpret_cast<const std::int32_t*>(gs + 0x08 + selectedSide * 4);
    if (m && d >= 0 && d < 5) {
        const int mid = *reinterpret_cast<const std::int32_t*>(m + 0x67c);
        if (mid >= 0 && mid < 100000) {
            stageChart.hasSong = true;
            stageChart.musicId = mid;
            stageChart.difficulty = d;
            stageChart.level = *(m + 0x3ec + (stageChart.isDp ? 5 : 0) + d);
            fillMusicStrings(m, stageChart);
            return;
        }
    }
    if (selectChart.hasSong) {
        stageChart = selectChart;
        stageChart.side = selectedSide;
    }
}

void prepareBoard(std::uint8_t* state, int selectedSide) {
    auto* activeMap = state + 0x10 + selectedSide * sizeof(Board);
    std::memcpy(currentBoard.data(), activeMap, sizeof(Board));
    wchar_t text[8]{};
    if (!formatBoard(currentBoard, text)) return;
    const bool retryingLockedStage = quickRetryPending && stageLocked;
    quickRetryPending = false;
    Board desired{};
    if (retryingLockedStage) {
        desired = stageLockedBoard;
        std::memcpy(activeMap, desired.data(), sizeof(Board));
        currentBoard = desired;
        log("Reapplied locked practice board for in-stage quick retry.");
    } else if (queued || configuredBoard(desired)) {
        if (queued) desired = queuedBoard;
        std::memcpy(activeMap, desired.data(), sizeof(Board));
        currentBoard = desired;
        queued = false;
        stageLocked = true;
        stageLockedBoard = desired;
        log("Applied local practice board to the next eligible song.");
    } else {
        stageLocked = false;
    }
    captureStageChartLocked(selectedSide);
    captured = true;
}

void setupLanes(void* self) {
    std::lock_guard lock(uiMutex);
    setupOriginal(self);
    if (!activeBuild || self != game + activeBuild->laneState) return;
    captured = false;
    auto* options = reinterpret_cast<void* (*)()>(game + activeBuild->gameOptions)();
    const int context = reinterpret_cast<int (*)()>(game + activeBuild->optionContext)();
    const auto random = reinterpret_cast<bool (*)(void*, int, int)>(game + activeBuild->usesRandom);
    const auto rRandom = reinterpret_cast<bool (*)(void*, int, int)>(game + activeBuild->usesRRandom);
    if (!options) return;
    const auto eligible = [&](int side) {
        return random(options, side, context) || rRandom(options, side, context);
    };
    const bool left = eligible(0);
    const bool right = eligible(1);
    if (left == right) {
        stageLocked = false;
        quickRetryPending = false;
        return;
    }
    prepareBoard(static_cast<std::uint8_t*>(self), left ? 0 : 1);
}

std::uint64_t onQuickRetry(void* self) {
    {
        std::lock_guard lock(uiMutex);
        if (stageLocked) quickRetryPending = true;
    }
    return quickRetryOriginal(self);
}

bool enterResult(void* self) {
    std::lock_guard lock(uiMutex);
    if (!enterOriginal(self)) return false;
    hidePanel();
    stageLocked = false;
    quickRetryPending = false;
    if (!captured) return true;
    currentResult = self;
    resultBoard = currentBoard;
    captured = false;
    resultCaptured = true;
    lastResultEpoch = ranqClient.epoch();
    showPanel(panelWidth(), panelHeight());
    return true;
}

void leaveResult(void* self) {
    std::lock_guard lock(uiMutex);
    if (currentResult == self) hidePanel();
    leaveOriginal(self);
}

bool enterSelect(void* self) {
    std::lock_guard lock(uiMutex);
    if (!selectEnterOriginal(self)) return false;
    hidePanel();
    stageLocked = false;
    quickRetryPending = false;
    draftBoard.clear();
    sideOverride = -1;
    lastSelectKey = {};
    currentSelect = self;
    pollSelectStateLocked();
    showPanel(panelWidth(), panelHeight());
    return true;
}

void leaveSelect(void* self) {
    std::lock_guard lock(uiMutex);
    if (currentSelect == self) hidePanel();
    selectLeaveOriginal(self);
}

// Other Spice plugins (for example 2dx-gsm) may already have inline-hooked the
// same game function, replacing its prologue with a jump. MinHook can chain on
// top of such a jump, so accept either the original prologue or a jump stub.
bool startsWithJump(const std::uint8_t* code) {
    if (code[0] == 0xe9 || code[0] == 0xeb) return true;                     // jmp rel32 / rel8
    if (code[0] == 0xff && code[1] == 0x25) return true;                     // jmp [rip+disp32]
    if ((code[0] == 0x48 || code[0] == 0x49) && (code[1] & 0xf8) == 0xb8) {  // mov r64, imm64
        const auto* tail = code + 10;                                        // jmp r64
        if (tail[0] == 0xff && (tail[1] & 0xf8) == 0xe0) return true;
        if (tail[0] == 0x41 && tail[1] == 0xff && (tail[2] & 0xf8) == 0xe0) return true;
    }
    return false;
}

bool prologueUsable(const std::uint8_t* code, const std::uint8_t* signature, std::size_t size,
                    const char* name, const char* tag) {
    if (std::memcmp(code, signature, size) == 0) return true;
    char message[160]{};
    const bool hooked = startsWithJump(code);
    wsprintfA(message, "%s %s prologue %02x %02x %02x %02x %02x %02x: %s", tag, name,
              code[0], code[1], code[2], code[3], code[4], code[5],
              hooked ? "already hooked by another plugin, chaining." : "unknown bytes.");
    log(message);
    return hooked;
}

bool supported() {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(game);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 64 || dos->e_lfanew > 4096) return false;
    const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(game + dos->e_lfanew);
    if (pe->Signature != IMAGE_NT_SIGNATURE ||
        pe->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        pe->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return false;
    }
    const std::uint8_t signature[] = {0x4c, 0x8b, 0xdc, 0x55, 0x53, 0x56, 0x57, 0x48, 0x8b, 0xec};
    const std::uint8_t resultLeaveSignature[] = {0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57};
    const std::uint8_t quickRetrySignature[] = {0x48, 0x8b, 0xc4, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x81, 0xec};
    const std::uint8_t catMgrSignature[] = {0x48, 0x8b, 0x05};
    const std::uint8_t activeCatSignature[] = {0x40, 0x53, 0x48, 0x83, 0xec, 0x20};
    for (const auto& candidate : kBuilds) {
        if (pe->FileHeader.TimeDateStamp == candidate.timestamp &&
            pe->OptionalHeader.SizeOfCode == candidate.codeSize &&
            pe->OptionalHeader.AddressOfEntryPoint == candidate.entryPoint &&
            pe->OptionalHeader.SizeOfImage == candidate.imageSize &&
            prologueUsable(game + candidate.laneSetup, signature, sizeof(signature),
                           "lane setup", candidate.tag) &&
            prologueUsable(game + candidate.resultLeave, resultLeaveSignature,
                           sizeof(resultLeaveSignature), "result exit", candidate.tag) &&
            prologueUsable(game + candidate.quickRetry, quickRetrySignature,
                           sizeof(quickRetrySignature), "quick retry", candidate.tag)) {
            activeBuild = &candidate;
            ranqCanReadSelect =
                prologueUsable(game + candidate.categoryManager, catMgrSignature,
                               sizeof(catMgrSignature), "category manager", candidate.tag) &&
                prologueUsable(game + candidate.activeCategory, activeCatSignature,
                               sizeof(activeCatSignature), "active category", candidate.tag);
            return true;
        }
    }
    return false;
}

DWORD WINAPI initialize(void*) {
    wchar_t path[MAX_PATH]{};
    if (!GetModuleFileNameW(module, path, MAX_PATH)) return 0;
    directory = path;
    const auto slash = directory.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return 0;
    directory.resize(slash);

    const auto iniPath = directory + kIni;
    ranqEnabled = GetPrivateProfileIntW(L"Ranq", L"Enabled", 1, iniPath.c_str()) != 0;
    const int debounceMs = static_cast<int>(GetPrivateProfileIntW(L"Ranq", L"DebounceMs", 120, iniPath.c_str()));

    game = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(L"bm2dx.dll"));
    if (!game || !supported()) {
        log("Skipped: unsupported bm2dx build.");
        return 0;
    }

    auto* slots = reinterpret_cast<std::uintptr_t*>(game + activeBuild->resultTable) + 16;
    auto* selectSlots = reinterpret_cast<std::uintptr_t*>(game + activeBuild->selectTable) + 16;
    enterOriginal = reinterpret_cast<EnterMethod>(game + activeBuild->resultEnter);
    selectEnterOriginal = reinterpret_cast<EnterMethod>(game + activeBuild->selectEnter);
    selectLeaveOriginal = reinterpret_cast<Method>(game + activeBuild->selectLeave);
    if (slots[0] != reinterpret_cast<std::uintptr_t>(enterOriginal) ||
        selectSlots[0] != reinterpret_cast<std::uintptr_t>(selectEnterOriginal) ||
        selectSlots[1] != reinterpret_cast<std::uintptr_t>(selectLeaveOriginal)) {
        log("Skipped: scene signature mismatch.");
        return 0;
    }
    auto* target = game + activeBuild->laneSetup;
    auto* resultLeave = game + activeBuild->resultLeave;
    auto* quickRetry = game + activeBuild->quickRetry;
    void* original{}, *originalLeave{}, *originalQuickRetry{};
    // IIDXRecordingEvents owns result virtual slot 17 and forwards to the native exit.
    if (MH_Initialize() != MH_OK ||
        MH_CreateHook(target, reinterpret_cast<void*>(setupLanes), &original) != MH_OK ||
        MH_CreateHook(resultLeave, reinterpret_cast<void*>(leaveResult), &originalLeave) != MH_OK ||
        MH_CreateHook(quickRetry, reinterpret_cast<void*>(onQuickRetry), &originalQuickRetry) != MH_OK) {
        log("Could not prepare the lane setup, result exit, or quick retry hook.");
        return 0;
    }
    if (!installRenderer()) {log("Could not prepare native sub-screen rendering hooks."); return 0;}
    setupOriginal = reinterpret_cast<Method>(original);
    leaveOriginal = reinterpret_cast<Method>(originalLeave);
    quickRetryOriginal = reinterpret_cast<QuickRetryMethod>(originalQuickRetry);
    DWORD protect{}, selectProtect{}, unused{};
    if (!VirtualProtect(slots, sizeof(*slots), PAGE_READWRITE, &protect)) return 0;
    if (!VirtualProtect(selectSlots, sizeof(*selectSlots) * 2, PAGE_READWRITE, &selectProtect)) {
        VirtualProtect(slots, sizeof(*slots), protect, &unused);
        return 0;
    }
    slots[0] = reinterpret_cast<std::uintptr_t>(enterResult);
    selectSlots[0] = reinterpret_cast<std::uintptr_t>(enterSelect);
    selectSlots[1] = reinterpret_cast<std::uintptr_t>(leaveSelect);
    bool hookedOk = false;
    if (MH_QueueEnableHook(target) != MH_OK || MH_QueueEnableHook(resultLeave) != MH_OK ||
        MH_QueueEnableHook(quickRetry) != MH_OK || MH_ApplyQueued() != MH_OK) {
        slots[0] = reinterpret_cast<std::uintptr_t>(enterOriginal);
        selectSlots[0] = reinterpret_cast<std::uintptr_t>(selectEnterOriginal);
        selectSlots[1] = reinterpret_cast<std::uintptr_t>(selectLeaveOriginal);
        MH_DisableHook(target);
        MH_DisableHook(resultLeave);
        MH_DisableHook(quickRetry);
        log("Could not enable the lane setup, result exit, and quickRetry hooks.");
    } else {
        hookedOk = true;
        const auto msg = std::string("Installed ") + activeBuild->tag + " native sub-screen Random board hooks.";
        log(msg.c_str());

        if (ranqEnabled) {
            ranqClient.start(
                directory, true, debounceMs,
                []() {
                    std::lock_guard lock(uiMutex);
                    textureDirty = true;
                },
                [](const char* m) { log(m); });
        }

        // Diagnostic: show the keypad immediately (before song select) so the
        // sub-screen rendering path can be checked, e.g. via Spice API capture.
        if (GetEnvironmentVariableW(L"IIDX_RANDOM_PRACTICE_DEBUG_PANEL", nullptr, 0)) {
            std::lock_guard lock(uiMutex);
            static int debugScene;
            currentSelect = &debugScene;
            showPanel(panelWidth(), panelHeight());
            log("Debug: keypad panel forced visible.");
        }
    }
    VirtualProtect(selectSlots, sizeof(*selectSlots) * 2, selectProtect, &unused);
    VirtualProtect(slots, sizeof(*slots), protect, &unused);
    if (hookedOk) {
        for (int i = 0; i < 300 && subclassCount.load(std::memory_order_acquire) < 2; ++i) {
            attachWindows();
            if (subclassCount.load(std::memory_order_acquire) >= 2) break;
            Sleep(200);
        }
    }
    return 0;
}
}

#ifndef IIDX_RANDOM_TEST
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        module = instance;
        DisableThreadLibraryCalls(instance);
        if (const auto thread = CreateThread(nullptr, 0, initialize, nullptr, 0, nullptr)) CloseHandle(thread);
    }
    return TRUE;
}
#endif
