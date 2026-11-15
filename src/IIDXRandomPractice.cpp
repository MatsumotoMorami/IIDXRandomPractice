#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <MinHook.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <string>

namespace {
using Board = std::array<int, 8>;
using Method = void (*)(void*);
using EnterMethod = bool (*)(void*);
constexpr DWORD kBuildTimestamp = 0x6ad9970d;
constexpr DWORD kLaneSetup = 0x7f3d50;
constexpr DWORD kLaneState = 0xb0cd230;
constexpr DWORD kGameOptions = 0x856990;
constexpr DWORD kOptionContext = 0x7fe910;
constexpr DWORD kUsesRandom = 0x869c70;
constexpr DWORD kResultTable = 0xd4a648;
constexpr DWORD kResultEnter = 0x8ff9b0;
constexpr DWORD kResultLeave = 0x900eb0;
constexpr DWORD kSelectTable = 0xd28d48;
constexpr DWORD kSelectEnter = 0x8c2e20;
constexpr DWORD kSelectLeave = 0x8c3210;
constexpr wchar_t kIni[] = L"\\IIDXRandomPractice.ini";
constexpr wchar_t kLast[] = L"\\IIDXRandomPractice.last";
constexpr wchar_t kWindowClass[] = L"IIDXRandomPracticeResult";

HMODULE module;
std::uint8_t* game;
Method setupOriginal, leaveOriginal, selectLeaveOriginal;
EnterMethod enterOriginal, selectEnterOriginal;
std::wstring directory;
HWND panel, subWindow;
void* currentResult;
void* currentSelect;
bool captured;
bool resultCaptured;
Board currentBoard, resultBoard, queuedBoard;
bool queued;
bool touchRegistered;
std::wstring draftBoard;
constexpr int kKeyWidth = 42;
constexpr int kEditorWidth = kKeyWidth * 10;
constexpr int kEditorHeader = 44;
constexpr int kEditorHeight = 92;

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

BOOL CALLBACK findSubWindow(HWND hwnd, LPARAM) {
    DWORD pid{};
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId() || !IsWindowVisible(hwnd)) return TRUE;
    wchar_t title[128]{};
    GetWindowTextW(hwnd, title, 128);
    const std::wstring name(title);
    if (name.find(L"beatmania IIDX") == 0 && name.ends_with(L" sub")) {
        subWindow = hwnd;
        return FALSE;
    }
    return TRUE;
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
    } else if (key == 9 && parseBoard(draftBoard.c_str(), queuedBoard)) {
        queued = true;
        draftBoard.clear();
        log("Armed a board from the sub-screen keypad.");
    }
}

void clickPanel(HWND hwnd, POINT point) {
    RECT bounds{};
    if (hwnd && (!GetClientRect(hwnd, &bounds) || !PtInRect(&bounds, point))) return;
    if (currentSelect && point.y >= kEditorHeader && point.y < kEditorHeight &&
        point.x >= 0 && point.x < kEditorWidth) {
        editBoard(point.x / kKeyWidth);
        InvalidateRect(hwnd, nullptr, FALSE);
    } else if (currentResult && resultCaptured) {
        if (saveBoard(resultBoard)) {
            queuedBoard = resultBoard;
            queued = true;
            resultCaptured = false;
            InvalidateRect(hwnd, nullptr, FALSE);
            log("Saved result board and armed it for the next eligible song.");
        } else {
            log("Could not save result board.");
        }
    }
}

void drawEditor(HDC dc) {
    RECT header{0, 0, kEditorWidth, kEditorHeader};
    wchar_t armed[8]{};
    if (queued) formatBoard(queuedBoard, armed);
    auto label = std::wstring(L"\u4e0b\u5c40 RANDOM\uff1a") + (queued ? armed : L"\u672a\u6307\u5b9a");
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

LRESULT CALLBACK paintPanel(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (message == WM_LBUTTONUP) {
        constexpr ULONG_PTR signatureMask = 0xffffff80;
        constexpr ULONG_PTR touchMouseSignature = 0xff515780;
        if (touchRegistered && (static_cast<ULONG_PTR>(GetMessageExtraInfo()) & signatureMask) == touchMouseSignature) {
            return 0;
        }
        clickPanel(hwnd, {static_cast<short>(LOWORD(lparam)), static_cast<short>(HIWORD(lparam))});
        return 0;
    }
    if (message == WM_TOUCH) {
        std::array<TOUCHINPUT, 16> inputs{};
        const UINT count = LOWORD(wparam);
        const auto handle = reinterpret_cast<HTOUCHINPUT>(lparam);
        if (count <= inputs.size() && GetTouchInputInfo(handle, count, inputs.data(), sizeof(TOUCHINPUT))) {
            for (UINT i = 0; i < count; ++i) {
                if (!(inputs[i].dwFlags & TOUCHEVENTF_UP)) continue;
                POINT point{TOUCH_COORD_TO_PIXEL(inputs[i].x), TOUCH_COORD_TO_PIXEL(inputs[i].y)};
                if (ScreenToClient(hwnd, &point)) clickPanel(hwnd, point);
            }
        }
        CloseTouchInputHandle(handle);
        return 0;
    }
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(hwnd, &paint);
        RECT bounds{};
        GetClientRect(hwnd, &bounds);
        const auto brush = CreateSolidBrush(RGB(29, 35, 50));
        FillRect(dc, &bounds, brush);
        DeleteObject(brush);
        SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(238, 243, 255));
        if (currentSelect) {
            drawEditor(dc);
        } else {
            wchar_t code[8]{};
            formatBoard(resultBoard, code);
            const std::wstring text = std::wstring(resultCaptured ? L"\u4fdd\u5b58\u540c\u4e00\u677f\u5b50\uff0c\u4e0b\u5c40\u590d\u7528  " : L"\u5df2\u4fdd\u5b58\uff0c\u4e0b\u5c40\u590d\u7528  ") + code;
            DrawTextW(dc, text.c_str(), -1, &bounds, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        EndPaint(hwnd, &paint);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

void hidePanel() {
    currentResult = nullptr;
    currentSelect = nullptr;
    resultCaptured = false;
    touchRegistered = false;
    if (panel) {
        DestroyWindow(panel);
        panel = nullptr;
    }
}

void showPanel(int width, int height) {
    subWindow = nullptr;
    EnumWindows(findSubWindow, 0);
    RECT bounds{};
    if (!subWindow || !GetWindowRect(subWindow, &bounds)) {
        log("The IIDX sub-screen window was not found.");
        return;
    }
    panel = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                            kWindowClass, L"", WS_POPUP, bounds.right - width - 18,
                            bounds.bottom - height - 26, width, height, subWindow, nullptr, module, nullptr);
    if (panel) {
        touchRegistered = RegisterTouchWindow(panel, 0) != FALSE;
        ShowWindow(panel, SW_SHOWNOACTIVATE);
    }
}

void prepareBoard(std::uint8_t* state, int selectedSide) {
    auto* activeMap = state + 0x10 + selectedSide * sizeof(Board);
    std::memcpy(currentBoard.data(), activeMap, sizeof(Board));
    wchar_t text[8]{};
    if (!formatBoard(currentBoard, text)) return;
    Board desired{};
    if (queued || configuredBoard(desired)) {
        if (queued) desired = queuedBoard;
        std::memcpy(activeMap, desired.data(), sizeof(Board));
        currentBoard = desired;
        queued = false;
        log("Applied local practice board to the next eligible song.");
    }
    captured = true;
}

void setupLanes(void* self) {
    setupOriginal(self);
    if (self != game + kLaneState) return;
    captured = false;
    auto* options = reinterpret_cast<void* (*)()>(game + kGameOptions)();
    const int context = reinterpret_cast<int (*)()>(game + kOptionContext)();
    const auto random = reinterpret_cast<bool (*)(void*, int, int)>(game + kUsesRandom);
    if (!options) return;
    const bool left = random(options, 0, context);
    const bool right = random(options, 1, context);
    if (left == right) return;
    prepareBoard(static_cast<std::uint8_t*>(self), left ? 0 : 1);
}

bool enterResult(void* self) {
    if (!enterOriginal(self)) return false;
    hidePanel();
    if (!captured) return true;
    currentResult = self;
    resultBoard = currentBoard;
    captured = false;
    resultCaptured = true;
    showPanel(240, 48);
    return true;
}

void leaveResult(void* self) {
    if (currentResult == self) hidePanel();
    leaveOriginal(self);
}

bool enterSelect(void* self) {
    if (!selectEnterOriginal(self)) return false;
    hidePanel();
    draftBoard.clear();
    currentSelect = self;
    showPanel(kEditorWidth, kEditorHeight);
    return true;
}

void leaveSelect(void* self) {
    if (currentSelect == self) hidePanel();
    selectLeaveOriginal(self);
}

bool supported() {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(game);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 64 || dos->e_lfanew > 4096) return false;
    const auto* pe = reinterpret_cast<const IMAGE_NT_HEADERS64*>(game + dos->e_lfanew);
    const std::uint8_t signature[] = {0x4c, 0x8b, 0xdc, 0x55, 0x53, 0x56, 0x57, 0x48, 0x8b, 0xec};
    const std::uint8_t resultLeaveSignature[] = {0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57};
    return pe->Signature == IMAGE_NT_SIGNATURE && pe->FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64 &&
           pe->FileHeader.TimeDateStamp == kBuildTimestamp &&
           pe->OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
           pe->OptionalHeader.SizeOfCode == 0xc3a800 &&
           pe->OptionalHeader.AddressOfEntryPoint == 0xadfd5c &&
           pe->OptionalHeader.SizeOfImage == 0xc5a3000 &&
           std::memcmp(game + kLaneSetup, signature, sizeof(signature)) == 0 &&
           std::memcmp(game + kResultLeave, resultLeaveSignature, sizeof(resultLeaveSignature)) == 0;
}

DWORD WINAPI initialize(void*) {
    wchar_t path[MAX_PATH]{};
    if (!GetModuleFileNameW(module, path, MAX_PATH)) return 0;
    directory = path;
    const auto slash = directory.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return 0;
    directory.resize(slash);
    game = reinterpret_cast<std::uint8_t*>(GetModuleHandleW(L"bm2dx.dll"));
    if (!game || !supported()) {
        log("Skipped: unsupported bm2dx build.");
        return 0;
    }

    auto* slots = reinterpret_cast<std::uintptr_t*>(game + kResultTable) + 16;
    auto* selectSlots = reinterpret_cast<std::uintptr_t*>(game + kSelectTable) + 16;
    enterOriginal = reinterpret_cast<EnterMethod>(game + kResultEnter);
    selectEnterOriginal = reinterpret_cast<EnterMethod>(game + kSelectEnter);
    selectLeaveOriginal = reinterpret_cast<Method>(game + kSelectLeave);
    if (slots[0] != reinterpret_cast<std::uintptr_t>(enterOriginal) ||
        selectSlots[0] != reinterpret_cast<std::uintptr_t>(selectEnterOriginal) ||
        selectSlots[1] != reinterpret_cast<std::uintptr_t>(selectLeaveOriginal)) {
        log("Skipped: scene signature mismatch.");
        return 0;
    }
    WNDCLASSW wclass{};
    wclass.hInstance = module;
    wclass.lpfnWndProc = paintPanel;
    wclass.hCursor = LoadCursor(nullptr, IDC_HAND);
    wclass.lpszClassName = kWindowClass;
    if (!RegisterClassW(&wclass)) return 0;
    auto* target = game + kLaneSetup;
    auto* resultLeave = game + kResultLeave;
    void* original{}, *originalLeave{};
    // IIDXRecordingEvents owns result virtual slot 17 and forwards to the native exit.
    if (MH_Initialize() != MH_OK ||
        MH_CreateHook(target, reinterpret_cast<void*>(setupLanes), &original) != MH_OK ||
        MH_CreateHook(resultLeave, reinterpret_cast<void*>(leaveResult), &originalLeave) != MH_OK) {
        log("Could not prepare the lane setup or result exit hook.");
        return 0;
    }
    setupOriginal = reinterpret_cast<Method>(original);
    leaveOriginal = reinterpret_cast<Method>(originalLeave);
    DWORD protect{}, selectProtect{}, unused{};
    if (!VirtualProtect(slots, sizeof(*slots), PAGE_READWRITE, &protect)) return 0;
    if (!VirtualProtect(selectSlots, sizeof(*selectSlots) * 2, PAGE_READWRITE, &selectProtect)) {
        VirtualProtect(slots, sizeof(*slots), protect, &unused);
        return 0;
    }
    slots[0] = reinterpret_cast<std::uintptr_t>(enterResult);
    selectSlots[0] = reinterpret_cast<std::uintptr_t>(enterSelect);
    selectSlots[1] = reinterpret_cast<std::uintptr_t>(leaveSelect);
    if (MH_QueueEnableHook(target) != MH_OK || MH_QueueEnableHook(resultLeave) != MH_OK ||
        MH_ApplyQueued() != MH_OK) {
        slots[0] = reinterpret_cast<std::uintptr_t>(enterOriginal);
        selectSlots[0] = reinterpret_cast<std::uintptr_t>(selectEnterOriginal);
        selectSlots[1] = reinterpret_cast<std::uintptr_t>(selectLeaveOriginal);
        MH_DisableHook(target);
        MH_DisableHook(resultLeave);
        log("Could not enable the lane setup and result exit hooks.");
    } else {
        log("Installed 010-1027 local Random board hooks.");
    }
    VirtualProtect(selectSlots, sizeof(*selectSlots) * 2, selectProtect, &unused);
    VirtualProtect(slots, sizeof(*slots), protect, &unused);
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
