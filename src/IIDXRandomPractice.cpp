#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <MinHook.h>
#include <d3d9.h>
#include <mutex>

#include <array>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <string>

namespace {
using Board = std::array<int, 8>;
using Method = void (*)(void*);
using EnterMethod = bool (*)(void*);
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
    DWORD resultTable;
    DWORD resultEnter;
    DWORD resultLeave;
    DWORD selectTable;
    DWORD selectEnter;
    DWORD selectLeave;
};

constexpr BuildProfile kBuilds[] = {
    {
        "010-1027", 0x6ad9970d, 0xc3a800, 0xadfd5c, 0xc5a3000,
        0x7f3d50, 0xb0cd230, 0x856990, 0x7fe910, 0x869c70,
        0xd4a648, 0x8ff9b0, 0x900eb0,
        0xd28d48, 0x8c2e20, 0x8c3210,
    },
    {
        "010-1124", 0x6af6caf8, 0xc4cc00, 0xaf15bc, 0xc5bd000,
        0x8013c0, 0xb0e62a0, 0x864000, 0x80bf80, 0x8772e0,
        0xd5e0f8, 0x90db60, 0x90f060,
        0xd3c808, 0x8d0f40, 0x8d1330,
    },
};
const BuildProfile* activeBuild{};
constexpr wchar_t kIni[] = L"\\IIDXRandomPractice.ini";
constexpr wchar_t kLast[] = L"\\IIDXRandomPractice.last";


HMODULE module;
std::uint8_t* game;
Method setupOriginal, leaveOriginal, selectLeaveOriginal;
EnterMethod enterOriginal, selectEnterOriginal;
std::wstring directory;
HWND subWindow;
std::recursive_mutex uiMutex;
RECT panelBounds{};
WNDPROC subOriginal;
bool textureDirty = true;
void* currentResult;
void* currentSelect;
bool captured;
bool resultCaptured;
Board currentBoard, resultBoard, queuedBoard;
bool queued;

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
    (void)hwnd;
    if (currentSelect && point.y >= kEditorHeader && point.y < kEditorHeight &&
        point.x >= 0 && point.x < kEditorWidth) {
        editBoard(point.x / kKeyWidth);
        textureDirty = true;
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


bool panelPoint(POINT point, POINT& local) {
    if ((!currentSelect && !currentResult) || !PtInRect(&panelBounds, point)) return false;
    const int width = currentSelect ? kEditorWidth : 240;
    const int height = currentSelect ? kEditorHeight : 48;
    local = {(point.x-panelBounds.left)*width/(panelBounds.right-panelBounds.left),
             (point.y-panelBounds.top)*height/(panelBounds.bottom-panelBounds.top)};
    return true;
}

LRESULT CALLBACK subInput(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    std::lock_guard lock(uiMutex);
    POINT point{}, local{};
    if (message == WM_LBUTTONDOWN || message == WM_LBUTTONUP) {
        point = {static_cast<short>(LOWORD(lp)),static_cast<short>(HIWORD(lp))};
        if (panelPoint(point,local)) {
            if (message == WM_LBUTTONUP) clickPanel(nullptr,local);
            return 0;
        }
    }
    if (message == WM_TOUCH) {
        const UINT count=LOWORD(wp);
        TOUCHINPUT touches[32]{};
        const auto handle=reinterpret_cast<HTOUCHINPUT>(lp);
        if(count<=32 && GetTouchInputInfo(handle,count,touches,sizeof(TOUCHINPUT))) {
            bool consumed=false;
            for(UINT i=0;i<count;++i) {
                point={TOUCH_COORD_TO_PIXEL(touches[i].x),TOUCH_COORD_TO_PIXEL(touches[i].y)};
                ScreenToClient(hwnd,&point);
                if(panelPoint(point,local)) {
                    consumed=true;
                    if(touches[i].dwFlags&TOUCHEVENTF_UP) clickPanel(nullptr,local);
                }
            }
            if(consumed) { CloseTouchInputHandle(handle); return 0; }
        }
    }
    return CallWindowProcW(subOriginal,hwnd,message,wp,lp);
}

void hidePanel() {
    currentResult=nullptr;
    currentSelect=nullptr;
    resultCaptured=false;
    panelBounds={};
    textureDirty=true;
}

void showPanel(int, int) { textureDirty=true; }

using PresentFn=HRESULT (WINAPI*)(IDirect3DDevice9*,const RECT*,const RECT*,HWND,const RGNDATA*);
using PresentExFn=HRESULT (WINAPI*)(IDirect3DDevice9Ex*,const RECT*,const RECT*,HWND,const RGNDATA*,DWORD);
using ResetFn=HRESULT (WINAPI*)(IDirect3DDevice9*,D3DPRESENT_PARAMETERS*);
using ResetExFn=HRESULT (WINAPI*)(IDirect3DDevice9Ex*,D3DPRESENT_PARAMETERS*,D3DDISPLAYMODEEX*);
using SwapPresentFn=HRESULT (WINAPI*)(IDirect3DSwapChain9*,const RECT*,const RECT*,HWND,const RGNDATA*,DWORD);
ResetFn originalReset; ResetExFn originalResetEx;
PresentFn originalPresent;
PresentExFn originalPresentEx;
SwapPresentFn originalSwapPresent;
IDirect3DTexture9* uiTexture;
IDirect3DDevice9* textureDevice;
int textureWidth{}, textureHeight{};

BOOL CALLBACK findSubWindow(HWND hwnd, LPARAM) {
    DWORD pid{};
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) return TRUE;
    wchar_t title[128]{};
    GetWindowTextW(hwnd, title, 128);
    const std::wstring name(title);
    if (name.starts_with(L"beatmania IIDX") && name.ends_with(L" sub")) {
        subWindow = hwnd;
        return FALSE;
    }
    return TRUE;
}

void drawSub(IDirect3DDevice9* device, IDirect3DSwapChain9* swap) {
    // The fullscreen sub screen is a fake swap chain whose GetPresentParameters
    // fails, so identify the sub window via EnumWindows and the back buffer via
    // GetBackBuffer instead.
    IDirect3DSurface9* back{};
    if(FAILED(swap->GetBackBuffer(0,D3DBACKBUFFER_TYPE_MONO,&back))) return;
    D3DSURFACE_DESC desc{};
    if(FAILED(back->GetDesc(&desc))) { back->Release(); return; }
    std::lock_guard lock(uiMutex);
    if(!subWindow) {
        EnumWindows(findSubWindow, 0);
        if(!subWindow) { back->Release(); return; }
        SetLastError(0);
        const auto previous=reinterpret_cast<WNDPROC>(SetWindowLongPtrW(subWindow,GWLP_WNDPROC,reinterpret_cast<LONG_PTR>(subInput)));
        if(!previous) { log("Could not attach sub-screen input.");subWindow=nullptr;back->Release();return; }
        subOriginal=previous;
        log("Attached native sub-screen renderer and input.");
    }
    if(!currentSelect && !currentResult) { back->Release(); return; }
    const int width=currentSelect?kEditorWidth:240, height=currentSelect?kEditorHeight:48;
    if(uiTexture && (textureDevice!=device || textureWidth!=width || textureHeight!=height)) {
        uiTexture->Release(); uiTexture=nullptr;
    }
    if(!uiTexture) {
        if(FAILED(device->CreateTexture(width,height,1,D3DUSAGE_DYNAMIC,D3DFMT_X8R8G8B8,D3DPOOL_DEFAULT,&uiTexture,nullptr))) {back->Release();return;}
        textureDevice=device;textureWidth=width;textureHeight=height;textureDirty=true;
    }
    if(textureDirty) {
        BITMAPINFO info{};
        info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth=width;info.bmiHeader.biHeight=-height;
        info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;
        void* pixels{};
        HDC dc=CreateCompatibleDC(nullptr);
        HBITMAP bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&pixels,nullptr,0);
        if(bitmap && pixels) {
            auto old=SelectObject(dc,bitmap);
            RECT r{0,0,width,height};
            auto brush=CreateSolidBrush(RGB(29,35,50));
            FillRect(dc,&r,brush);DeleteObject(brush);
            SelectObject(dc,GetStockObject(DEFAULT_GUI_FONT));
            SetBkMode(dc,TRANSPARENT);SetTextColor(dc,RGB(238,243,255));
            if(currentSelect) drawEditor(dc);
            else {
                wchar_t code[8]{};formatBoard(resultBoard,code);
                const auto label=std::wstring(resultCaptured?L"保存同一板子，下局复用  ":L"已保存，下局复用  ")+code;
                DrawTextW(dc,label.c_str(),-1,&r,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
            }
            GdiFlush();
            D3DLOCKED_RECT upload{};
            if(SUCCEEDED(uiTexture->LockRect(0,&upload,nullptr,D3DLOCK_DISCARD))) {
                for(int y=0;y<height;++y) std::memcpy(static_cast<char*>(upload.pBits)+y*upload.Pitch,static_cast<char*>(pixels)+y*width*4,width*4);
                uiTexture->UnlockRect(0);textureDirty=false;
            }
            SelectObject(dc,old);DeleteObject(bitmap);
        }
        DeleteDC(dc);
    }
    const float scale=static_cast<float>(desc.Width)/1280.0f;
    const float w=width*scale,h=height*scale,x=desc.Width-w-18*scale,y=desc.Height-h-26*scale;
    RECT client{};GetClientRect(subWindow,&client);
    panelBounds={static_cast<LONG>(x*client.right/desc.Width),static_cast<LONG>(y*client.bottom/desc.Height),
                 static_cast<LONG>((x+w)*client.right/desc.Width),static_cast<LONG>((y+h)*client.bottom/desc.Height)};
    IDirect3DStateBlock9* saved{};
    IDirect3DSurface9* oldTarget{};
    IDirect3DSurface9* oldDepth{};
    if(SUCCEEDED(device->CreateStateBlock(D3DSBT_ALL,&saved))) {
        saved->Capture();
        device->GetRenderTarget(0,&oldTarget);
        device->GetDepthStencilSurface(&oldDepth);
        if(SUCCEEDED(device->BeginScene())) {
            device->SetRenderTarget(0,back);device->SetDepthStencilSurface(nullptr);
            D3DVIEWPORT9 view{0,0,desc.Width,desc.Height,0,1};device->SetViewport(&view);
            device->SetVertexShader(nullptr);device->SetPixelShader(nullptr);
            device->SetRenderState(D3DRS_ZENABLE,FALSE);
            device->SetRenderState(D3DRS_ALPHABLENDENABLE,FALSE);
            device->SetRenderState(D3DRS_ALPHATESTENABLE,FALSE);
            device->SetRenderState(D3DRS_CULLMODE,D3DCULL_NONE);
            device->SetRenderState(D3DRS_SCISSORTESTENABLE,FALSE);
            device->SetRenderState(D3DRS_COLORWRITEENABLE,15);
            device->SetTexture(0,uiTexture);
            device->SetTextureStageState(0,D3DTSS_COLOROP,D3DTOP_SELECTARG1);
            device->SetTextureStageState(0,D3DTSS_COLORARG1,D3DTA_TEXTURE);
            device->SetTextureStageState(1,D3DTSS_COLOROP,D3DTOP_DISABLE);
            device->SetSamplerState(0,D3DSAMP_MINFILTER,D3DTEXF_LINEAR);
            device->SetSamplerState(0,D3DSAMP_MAGFILTER,D3DTEXF_LINEAR);
            struct Vertex{float x,y,z,rhw,u,v;};
            const Vertex quad[]={{x-.5f,y-.5f,0,1,0,0},{x+w-.5f,y-.5f,0,1,1,0},
                                 {x-.5f,y+h-.5f,0,1,0,1},{x+w-.5f,y+h-.5f,0,1,1,1}};
            device->SetFVF(D3DFVF_XYZRHW|D3DFVF_TEX1);
            device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP,2,quad,sizeof(Vertex));
            device->EndScene();
        }
        device->SetRenderTarget(0,oldTarget);device->SetDepthStencilSurface(oldDepth);
        saved->Apply();saved->Release();
    }
    if(oldDepth)oldDepth->Release();
    if(oldTarget)oldTarget->Release();
    back->Release();
}

void drawAll(IDirect3DDevice9* device) {
    // IIDX keeps the sub screen on swap chain 1. Do not trust
    // GetNumberOfSwapChains(): spice2x undercounts it in fullscreen, where the
    // sub chain is a fake swap chain. Enumerate index 1 onward directly.
    for(UINT i=1;i<8;++i) {
        IDirect3DSwapChain9* swap{};
        if(FAILED(device->GetSwapChain(i,&swap))) break;
        drawSub(device,swap);
        swap->Release();
    }
}
HRESULT WINAPI present(IDirect3DDevice9* d,const RECT* a,const RECT* b,HWND w,const RGNDATA* r) {
    drawAll(d);return originalPresent(d,a,b,w,r);
}
HRESULT WINAPI presentEx(IDirect3DDevice9Ex* d,const RECT* a,const RECT* b,HWND w,const RGNDATA* r,DWORD flags) {
    drawAll(d);return originalPresentEx(d,a,b,w,r,flags);
}
HRESULT WINAPI swapPresent(IDirect3DSwapChain9* s,const RECT* a,const RECT* b,HWND w,const RGNDATA* r,DWORD flags) {
    IDirect3DDevice9* device{};
    if(SUCCEEDED(s->GetDevice(&device))) {drawAll(device);device->Release();}
    return originalSwapPresent(s,a,b,w,r,flags);
}

void releaseTexture() {
    std::lock_guard lock(uiMutex);
    if(uiTexture){uiTexture->Release();uiTexture=nullptr;}
    textureDevice=nullptr;textureDirty=true;panelBounds={};
}
HRESULT WINAPI reset(IDirect3DDevice9* device,D3DPRESENT_PARAMETERS* p) {
    releaseTexture();return originalReset(device,p);
}
HRESULT WINAPI resetEx(IDirect3DDevice9Ex* device,D3DPRESENT_PARAMETERS* p,D3DDISPLAYMODEEX* mode) {
    releaseTexture();return originalResetEx(device,p,mode);
}
bool installRenderer() {
    IDirect3D9Ex* api{};
    if(FAILED(Direct3DCreate9Ex(D3D_SDK_VERSION,&api))) return false;
    HWND window=CreateWindowExW(0,L"STATIC",L"",WS_POPUP,0,0,8,8,nullptr,nullptr,module,nullptr);
    D3DPRESENT_PARAMETERS p{};
    p.Windowed=TRUE;p.SwapEffect=D3DSWAPEFFECT_DISCARD;p.hDeviceWindow=window;
    IDirect3DDevice9Ex* device{};
    HRESULT status=api->CreateDeviceEx(0,D3DDEVTYPE_HAL,window,D3DCREATE_SOFTWARE_VERTEXPROCESSING|D3DCREATE_MULTITHREADED,&p,nullptr,&device);
    bool ok=false;
    if(SUCCEEDED(status)) {
        IDirect3DSwapChain9* swap{};
        if(SUCCEEDED(device->GetSwapChain(0,&swap))) {
            auto** table=*reinterpret_cast<void***>(device);
            auto** chain=*reinterpret_cast<void***>(swap);
            const auto hook=[](void* target,void* replacement,void** original) {
                return MH_CreateHook(target,replacement,original)==MH_OK && MH_QueueEnableHook(target)==MH_OK;
            };
            ok=hook(table[16],reinterpret_cast<void*>(reset),reinterpret_cast<void**>(&originalReset)) &&
               hook(table[132],reinterpret_cast<void*>(resetEx),reinterpret_cast<void**>(&originalResetEx)) &&
               hook(table[17],reinterpret_cast<void*>(present),reinterpret_cast<void**>(&originalPresent)) &&
               hook(table[121],reinterpret_cast<void*>(presentEx),reinterpret_cast<void**>(&originalPresentEx)) &&
               hook(chain[3],reinterpret_cast<void*>(swapPresent),reinterpret_cast<void**>(&originalSwapPresent));
            swap->Release();
        }
        device->Release();
    }
    if(window)DestroyWindow(window);
    api->Release();
    return ok;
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
    std::lock_guard lock(uiMutex);
    setupOriginal(self);
    if (!activeBuild || self != game + activeBuild->laneState) return;
    captured = false;
    auto* options = reinterpret_cast<void* (*)()>(game + activeBuild->gameOptions)();
    const int context = reinterpret_cast<int (*)()>(game + activeBuild->optionContext)();
    const auto random = reinterpret_cast<bool (*)(void*, int, int)>(game + activeBuild->usesRandom);
    if (!options) return;
    const bool left = random(options, 0, context);
    const bool right = random(options, 1, context);
    if (left == right) return;
    prepareBoard(static_cast<std::uint8_t*>(self), left ? 0 : 1);
}

bool enterResult(void* self) {
    std::lock_guard lock(uiMutex);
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
    std::lock_guard lock(uiMutex);
    if (currentResult == self) hidePanel();
    leaveOriginal(self);
}

bool enterSelect(void* self) {
    std::lock_guard lock(uiMutex);
    if (!selectEnterOriginal(self)) return false;
    hidePanel();
    draftBoard.clear();
    currentSelect = self;
    showPanel(kEditorWidth, kEditorHeight);
    return true;
}

void leaveSelect(void* self) {
    std::lock_guard lock(uiMutex);
    if (currentSelect == self) hidePanel();
    selectLeaveOriginal(self);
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
    for (const auto& candidate : kBuilds) {
        if (pe->FileHeader.TimeDateStamp == candidate.timestamp &&
            pe->OptionalHeader.SizeOfCode == candidate.codeSize &&
            pe->OptionalHeader.AddressOfEntryPoint == candidate.entryPoint &&
            pe->OptionalHeader.SizeOfImage == candidate.imageSize &&
            std::memcmp(game + candidate.laneSetup, signature, sizeof(signature)) == 0 &&
            std::memcmp(game + candidate.resultLeave, resultLeaveSignature, sizeof(resultLeaveSignature)) == 0) {
            activeBuild = &candidate;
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
    void* original{}, *originalLeave{};
    // IIDXRecordingEvents owns result virtual slot 17 and forwards to the native exit.
    if (MH_Initialize() != MH_OK ||
        MH_CreateHook(target, reinterpret_cast<void*>(setupLanes), &original) != MH_OK ||
        MH_CreateHook(resultLeave, reinterpret_cast<void*>(leaveResult), &originalLeave) != MH_OK) {
        log("Could not prepare the lane setup or result exit hook.");
        return 0;
    }
    if (!installRenderer()) {log("Could not prepare native sub-screen rendering hooks."); return 0;}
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
        const auto msg = std::string("Installed ") + activeBuild->tag + " native sub-screen Random board hooks.";
        log(msg.c_str());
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

