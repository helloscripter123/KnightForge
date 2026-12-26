// LightTouchEmulator — a small native Win32 host for qemu-ios's qemu-arm.dll.
// Boots a prepared iPhone 5 (n42ap, iOS 10.3.4 14G61) device in-process and
// presents the real guest framebuffer, touch input and hardware buttons.
//
// Plain white UI, black-outlined buttons, the LCD as a plain rectangle (no
// phone bezel), a console window with live logs, and a direct GDI frame blit.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <commdlg.h>
#include <objbase.h>
#include <gdiplus.h>
#include <io.h>
#include <fcntl.h>
#include <cstdio>
#include <cstdint>
#include <cstdarg>
#include <cmath>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <atomic>
#include <thread>
#include <chrono>
#include <mutex>
#include <condition_variable>
#include <memory>
#include <algorithm>
#include <functional>
#include <cstring>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "gdiplus.lib")

// ---------------------------------------------------------------------------
// Constants & small helpers
// ---------------------------------------------------------------------------

static const float LOGICAL_W = 540.0f;
static const float LOGICAL_H = 880.0f;
static const int   WM_APP_FRAME     = WM_APP + 1;
static const int   WM_APP_QEMU_EXIT = WM_APP + 2;
static const int   WM_APP_TASK      = WM_APP + 3;
static const int   WM_APP_REMOTE    = WM_APP + 4;
static const int   TIMER_STATUS     = 1;
static const int   IDC_CODE_EDIT    = 1001;

static const UINT kWindowStyle = WS_OVERLAPPEDWINDOW;

static std::wstring ExeDirW() {
    static std::wstring cached;
    if (!cached.empty()) return cached;
    wchar_t buf[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring p(buf, n);
    size_t pos = p.find_last_of(L"\\/");
    cached = (pos == std::wstring::npos) ? L"." : p.substr(0, pos);
    return cached;
}

static std::wstring ParentDirW(const std::wstring& p) {
    size_t pos = p.find_last_of(L"\\/");
    return pos == std::wstring::npos ? p : p.substr(0, pos);
}

static std::wstring JoinPathW(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    wchar_t last = a.back();
    if (last == L'\\' || last == L'/') return a + b;
    return a + L"\\" + b;
}

static bool FileExistsW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool DirExistsW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool EnsureDirW(const std::wstring& p) {
    if (DirExistsW(p)) return true;
    std::wstring parent = ParentDirW(p);
    if (!parent.empty() && parent != p) EnsureDirW(parent);
    return CreateDirectoryW(p.c_str(), nullptr) != 0 || GetLastError() == ERROR_ALREADY_EXISTS;
}

static std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string out(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &out[0], n, nullptr, nullptr);
    return out;
}

static std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring out(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &out[0], n);
    return out;
}

static std::string ReadFileString(const std::wstring& path) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return {};
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    std::string out;
    if (sz > 0) {
        out.resize((size_t)sz);
        size_t rd = fread(&out[0], 1, (size_t)sz, f);
        out.resize(rd);
    }
    fclose(f);
    return out;
}

static std::wstring DataRootW() {
    wchar_t env[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LTM_DATA_ROOT", env, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return std::wstring(env, n);
    std::wstring parent = ParentDirW(ExeDirW());
    if (DirExistsW(JoinPathW(parent, L"device")) || DirExistsW(JoinPathW(parent, L"instances"))) return parent;
    return L"D:\\KimiData";
}

static std::wstring BaseDirW() {
    wchar_t env[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LTM_BASE_DIR", env, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return std::wstring(env, n);
    return JoinPathW(DataRootW(), L"device");
}

static const wchar_t* kDeviceID = L"n42ap-14G61";

static std::wstring InstanceDirW() {
    wchar_t env[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LTM_INSTANCE_DIR", env, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return std::wstring(env, n);
    return JoinPathW(JoinPathW(DataRootW(), L"instances"), kDeviceID);
}

static std::wstring AssetsDirW() { return JoinPathW(ExeDirW(), L"assets"); }

static std::wstring LowerW(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
    return s;
}

// Uploaded to the guest by the live jailbreak (cache\Jailbreak\payload\files\bin\mkdir).
static const char* kStageDir       = "/private/var/mobile/Media/.knightforge";
static const char* kHelperDir      = "/private/var/mobile/Media/.knightforge/h";
static const char* kMkdirBootstrap = "/private/var/mobile/Media/.kf-mkdir";

// ---------------------------------------------------------------------------
// Console (cmd-like log window) + host.log beside the instance
// ---------------------------------------------------------------------------

static HANDLE g_consoleOut = nullptr;
static std::mutex g_consoleMutex;
static std::atomic<bool> g_tailStop{ false };
static std::thread g_tailThread;

static void ConWrite(const std::wstring& s) {
    if (!g_consoleOut || s.empty()) return;
    std::lock_guard<std::mutex> lk(g_consoleMutex);
    if (!g_consoleOut) return;
    DWORD written = 0;
    if (!WriteConsoleW(g_consoleOut, s.c_str(), (DWORD)s.size(), &written, nullptr)) {
        if (GetLastError() == ERROR_INVALID_HANDLE) g_consoleOut = nullptr; // console was closed
    }
}

// Closing the log console must never kill the emulator; it is only a log viewer.
static BOOL WINAPI ConsoleCtrlHandler(DWORD type) {
    switch (type) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT:
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT:
        return TRUE;
    default:
        return FALSE;
    }
}

static void ConPrint(const wchar_t* fmt, ...) {
    if (!g_consoleOut) return;
    wchar_t buf[2048];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, _countof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    ConWrite(buf);
}

static void ConsoleInit() {
    if (!GetConsoleWindow()) {
        if (!AllocConsole()) return;
    }
    SetConsoleTitleW(L"LightTouch — логи (cmd)");
    g_consoleOut = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (g_consoleOut == INVALID_HANDLE_VALUE) { g_consoleOut = nullptr; return; }
    SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);
    // Disable QuickEdit: selecting text in the console would otherwise freeze the app.
    HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
    if (hIn && hIn != INVALID_HANDLE_VALUE) {
        DWORD mode = 0;
        if (GetConsoleMode(hIn, &mode)) {
            mode &= ~ENABLE_QUICK_EDIT_MODE;
            mode |= ENABLE_EXTENDED_FLAGS;
            SetConsoleMode(hIn, mode);
        }
    }
    ConWrite(L"LightTouch — эмулятор iPhone 5 (iOS 10.3.4 14G61, QEMU ARM TCG)\r\n");
    ConWrite(L"Здесь идут живые логи iOS и хоста. Закрывать это окно не нужно.\r\n\r\n");
}

static std::wstring g_logPath;

static void HostLog(const char* fmt, ...) {
    char body[3000];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(body, sizeof(body), _TRUNCATE, fmt, ap);
    va_end(ap);

    SYSTEMTIME st;
    GetLocalTime(&st);
    if (!g_logPath.empty()) {
        FILE* f = _wfopen(g_logPath.c_str(), L"ab");
        if (f) {
            fprintf(f, "[%02d:%02d:%02d.%03d] %s\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, body);
            fclose(f);
        }
    }
    if (g_consoleOut) {
        ConPrint(L"[%02d:%02d:%02d] %s\r\n", st.wHour, st.wMinute, st.wSecond, Widen(body).c_str());
    }
}

// Tails the emulator's serial log into the console window.
static void SerialTailThread() {
    const std::wstring path = JoinPathW(InstanceDirW(), L"serial.log");
    uint64_t offset = 0;
    {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER sz{};
            if (GetFileSizeEx(h, &sz)) offset = (uint64_t)sz.QuadPart;
            CloseHandle(h);
        }
    }
    std::string pending;
    while (!g_tailStop.load()) {
        Sleep(150);
        HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        LARGE_INTEGER sz{};
        if (GetFileSizeEx(h, &sz) && sz.QuadPart >= 0) {
            uint64_t size = (uint64_t)sz.QuadPart;
            if (size < offset) { offset = 0; pending.clear(); } // log was truncated by a new boot
            if (size > offset) {
                LARGE_INTEGER pos{};
                pos.QuadPart = (LONGLONG)offset;
                SetFilePointerEx(h, pos, nullptr, FILE_BEGIN);
                char buf[65536];
                DWORD rd = 0;
                while (ReadFile(h, buf, sizeof(buf), &rd, nullptr) && rd > 0) {
                    offset += rd;
                    pending.append(buf, rd);
                }
                size_t start = 0, nl;
                while ((nl = pending.find('\n', start)) != std::string::npos) {
                    std::string line = pending.substr(start, nl - start);
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    start = nl + 1;
                    // Filter the sensor-polling spam so the log stays readable.
                    if (line.find("ApplePMGRTempSensor") != std::string::npos) continue;
                    if (line.empty()) continue;
                    ConWrite(Widen(line) + L"\r\n");
                }
                pending.erase(0, start);
                if (pending.size() > (1u << 20)) pending.clear();
            }
        }
        CloseHandle(h);
    }
}

// ---------------------------------------------------------------------------
// QEMU ABI (qemu-ios-ui.h)
// ---------------------------------------------------------------------------

typedef int  (*QemuMainFn)(int, char**);
typedef void (*FrameCbFn)(void*);
typedef void (*UiAttachFn)(FrameCbFn, void*);
typedef bool (*UiFrameFn)(const void**, int*, int*, uint64_t*);
typedef void (*UiTouchFn)(int, int, double, double);
typedef void (*UiButtonFn)(int, bool);
typedef void (*UiVoidFn)(void);
typedef void (*UiSetForegroundFn)(bool);
typedef bool (*UiReadyFn)(void);
typedef bool (*AgentRequestFn)(const char*);
typedef char* (*AgentResultFn)(void);
typedef void (*AgentFreeResultFn)(char*);
typedef int (*AgentStatusFn)(void);
typedef void (*AgentCancelFn)(const char*);
typedef char* (*AgentReportFn)(uint64_t*);

struct QemuApi {
    HMODULE dll = nullptr;
    QemuMainFn main = nullptr;
    UiAttachFn uiAttach = nullptr;
    UiFrameFn uiFrame = nullptr;
    UiTouchFn uiTouch = nullptr;
    UiButtonFn uiButton = nullptr;
    UiVoidFn uiQuit = nullptr;
    UiVoidFn uiPowerdown = nullptr;
    UiSetForegroundFn setForeground = nullptr;
    UiReadyFn ready = nullptr;
    AgentRequestFn agentRequest = nullptr;
    AgentResultFn agentResult = nullptr;
    AgentFreeResultFn agentFreeResult = nullptr;
    AgentStatusFn agentStatus = nullptr;
    AgentCancelFn agentCancel = nullptr;
};
static QemuApi g_api;

static const int TOUCH_BEGIN = 0, TOUCH_UPDATE = 1, TOUCH_END = 2;
static const int BTN_HOME = 0;

// ---------------------------------------------------------------------------
// App state
// ---------------------------------------------------------------------------

enum ViewMode { VIEW_LAUNCH = 0, VIEW_DEVICE = 1 };
enum HoverId {
    HV_NONE = 0,
    HV_CARD0 = 10,          // + i
    HV_LAUNCH = 30,
    HV_APK = 31,
    HV_CONNECT = 32,
    HV_BACK = 40,
    HV_SCREEN = 41,
    HV_HOME = 42,
    HV_EXIT = 43,
    HV_IPA = 44,
    HV_JB = 45,
};

struct ModelInfo {
    const wchar_t* name;
    const wchar_t* os;
    const wchar_t* icon;   // BMP beside LightTouchEmu.exe in assets\, 24-bit
    bool available;
};

// Only iPhone 5 exists for now; new models are appended here and in the assets folder.
static const ModelInfo kModels[] = {
    { L"iPhone 5", L"iOS 10.3.4 (14G61)", L"icon-iphone5.bmp", true },
};
static const int kModelCount = (int)(sizeof(kModels) / sizeof(kModels[0]));

static HWND g_hwnd = nullptr;
static HINSTANCE g_hinst = nullptr;
static float g_scale = 1.0f;
static ViewMode g_view = VIEW_LAUNCH;
static int g_selected = 0;
static int g_hover = HV_NONE;
static bool g_pressed = false;
static bool g_devicePrepared = false;
static std::wstring g_prepareError;
static bool g_hasQemuDll = false;

// GDI fonts
static std::map<int, HFONT> g_gdiFonts;

// VM state
static std::thread g_qemuThread;
static std::atomic<bool> g_qemuStarted{ false };
static std::atomic<bool> g_qemuExited{ false };
static std::atomic<bool> g_qemuReadyFlag{ false };
static volatile LONG g_qemuExitCode = 0;
static std::wstring g_hostError;
static bool g_vmStopped = false;

// Frame state. The UI thread writes g_frame (under g_frameMu); the remote
// stream thread snapshots it under the same mutex when a phone is paired.
static std::mutex g_frameMu;
static std::vector<uint8_t> g_frame;
static int g_frameW = 0, g_frameH = 0;
static uint64_t g_lastSerial = 0;
static uint64_t g_framesSeen = 0;
static std::atomic<bool> g_frameLit{ false };
static std::atomic<bool> g_frameMsgPending{ false };
// Boot splash hold: while iOS is still booting the host keeps showing the
// KnightForge boot logo (black + Apple + knight lockup) and only hands the
// screen over to the live framebuffer once SpringBoard's UI is on screen
// (coloured lock/home screen) or the guest agent has been up for a while.
static bool g_iosUp = false;            // UI thread only
static double g_agentAliveAt = -1.0;    // ElapsedSec() when agent first answered alive
static double g_splashLogAt = -1.0;

// Background guest task (IPA install / Cydia jailbreak), runs on its own thread
// and talks to the guest's it_agent through the qemu_ios_agent_* API.
struct GuestTask {
    std::mutex mu;
    bool busy = false;
    bool done = false;
    bool ok = false;
    bool cancelRequested = false;
    std::wstring name;
    std::wstring caption;
    std::wstring result;
    int percent = -1;
    unsigned version = 0;
};
struct TaskView {
    bool busy = false, done = false, ok = false;
    std::wstring name, caption, result;
    int percent = -1;
    unsigned version = 0;
};
static GuestTask g_task;
static std::thread g_taskThread;
static unsigned g_taskSeenVersion = 0;

static TaskView GetTaskView() {
    std::lock_guard<std::mutex> lk(g_task.mu);
    TaskView v;
    v.busy = g_task.busy; v.done = g_task.done; v.ok = g_task.ok;
    v.name = g_task.name; v.caption = g_task.caption; v.result = g_task.result;
    v.percent = g_task.percent; v.version = g_task.version;
    return v;
}

static bool TaskIsBusy() {
    std::lock_guard<std::mutex> lk(g_task.mu);
    return g_task.busy;
}

static bool TaskCancelRequested() {
    std::lock_guard<std::mutex> lk(g_task.mu);
    return g_task.cancelRequested;
}

static void TaskRequestCancel() {
    std::lock_guard<std::mutex> lk(g_task.mu);
    g_task.cancelRequested = true;
}

static void TaskSet(const std::wstring& caption, int percent = -1) {
    std::lock_guard<std::mutex> lk(g_task.mu);
    g_task.caption = caption;
    if (percent >= 0) g_task.percent = std::min(100, percent);
    ++g_task.version;
}

static void TaskFinish(bool ok, const std::wstring& result) {
    {
        std::lock_guard<std::mutex> lk(g_task.mu);
        g_task.busy = false;
        g_task.done = true;
        g_task.ok = ok;
        g_task.result = result;
        g_task.percent = ok ? 100 : -1;
        ++g_task.version;
    }
    HostLog("task finished: ok=%d result=%s", (int)ok, Narrow(result).c_str());
    if (g_hwnd) PostMessageW(g_hwnd, WM_APP_TASK, 0, 0);
}

// Shows a one-off result/notice in the device toolbar without running a task.
static void TaskNote(bool ok, const std::wstring& result) {
    if (TaskIsBusy()) return;
    {
        std::lock_guard<std::mutex> lk(g_task.mu);
        g_task.done = true;
        g_task.ok = ok;
        g_task.result = result;
        g_task.percent = -1;
        ++g_task.version;
    }
    if (g_hwnd) PostMessageW(g_hwnd, WM_APP_TASK, 0, 0);
}

// Timing / status
static std::chrono::steady_clock::time_point g_bootStart;
static std::wstring g_statusShown;

// Touch drag
static bool g_touchActive = false;
static double g_lastTouchX = -1.0, g_lastTouchY = -1.0;

// Automation / diagnostics (CLI options)
static std::wstring g_shotDir;
static int g_shotEverySec = 0;
static int g_lastShotSec = -100000;
static int g_quitAfterSec = 0;
static bool g_autoJailbreak = false; // hidden test hook: --auto-jailbreak
static bool g_autoJailbreakStarted = false;
static bool g_diagCrash = false;      // hidden test hook: --diag-crash
static bool g_diagCrashStarted = false;
static bool g_noRemote = false;       // hidden test hook: --no-remote

// Layout (logical coordinates)
struct LRect { float x = 0, y = 0, w = 0, h = 0; };
struct Layout {
    float W = LOGICAL_W, H = LOGICAL_H;
    LRect topBar;
    LRect actionBar;
    LRect screen;
    LRect backBtn;
    LRect homeBtn;
    LRect ipaBtn;
    LRect jbBtn;
    LRect taskText;
    LRect tiles[8];
    LRect launchBtn;
    LRect exitBtn;
    LRect codeEdit;
    LRect connectBtn;
    LRect pairStatus;
    LRect apkBtn;
};
static Layout g_layout;

// Phone icons (loaded once from assets\*.bmp)
static std::map<std::wstring, HBITMAP> g_icons;

static HBITMAP GetModelIcon(const wchar_t* name) {
    std::wstring key(name);
    auto it = g_icons.find(key);
    if (it != g_icons.end()) return it->second;
    std::wstring path = JoinPathW(JoinPathW(ExeDirW(), L"assets"), key);
    HBITMAP bmp = (HBITMAP)LoadImageW(nullptr, path.c_str(), IMAGE_BITMAP, 0, 0,
                                      LR_LOADFROMFILE | LR_CREATEDIBSECTION);
    g_icons[key] = bmp;
    return bmp;
}

// ---------------------------------------------------------------------------
// JSON bits (identity.json, device.lock.json)
// ---------------------------------------------------------------------------

static bool JsonFindObjectBody(const std::string& json, const std::string& key, std::string& body) {
    std::string pat = "\"" + key + "\"";
    size_t pos = 0;
    while ((pos = json.find(pat, pos)) != std::string::npos) {
        size_t i = pos + pat.size();
        while (i < json.size() && isspace((unsigned char)json[i])) i++;
        if (i >= json.size() || json[i] != ':') { pos += pat.size(); continue; }
        i++;
        while (i < json.size() && isspace((unsigned char)json[i])) i++;
        if (i >= json.size() || json[i] != '{') { pos += pat.size(); continue; }
        int depth = 0; bool inStr = false;
        for (size_t j = i; j < json.size(); ++j) {
            char c = json[j];
            if (inStr) {
                if (c == '\\') { ++j; }
                else if (c == '"') inStr = false;
            } else {
                if (c == '"') inStr = true;
                else if (c == '{') depth++;
                else if (c == '}') {
                    depth--;
                    if (depth == 0) { body = json.substr(i, j - i + 1); return true; }
                }
            }
        }
        return false;
    }
    return false;
}

static std::string JsonUnquote(const std::string& s, size_t& i) {
    std::string out;
    ++i;
    while (i < s.size() && s[i] != '"') {
        if (s[i] == '\\' && i + 1 < s.size()) {
            ++i;
            switch (s[i]) {
                case 'n': out.push_back('\n'); break;
                case 't': out.push_back('\t'); break;
                case 'r': out.push_back('\r'); break;
                default: out.push_back(s[i]); break;
            }
        } else {
            out.push_back(s[i]);
        }
        ++i;
    }
    if (i < s.size()) ++i;
    return out;
}

static std::map<std::string, std::string> JsonParseFlatStringObject(const std::string& obj) {
    std::map<std::string, std::string> out;
    size_t i = 0;
    while (i < obj.size()) {
        char c = obj[i];
        if (c == '"') {
            std::string key = JsonUnquote(obj, i);
            while (i < obj.size() && isspace((unsigned char)obj[i])) ++i;
            if (i < obj.size() && obj[i] == ':') ++i;
            while (i < obj.size() && isspace((unsigned char)obj[i])) ++i;
            if (i < obj.size() && obj[i] == '"') {
                std::string val = JsonUnquote(obj, i);
                out[key] = val;
            } else {
                while (i < obj.size() && obj[i] != ',' && obj[i] != '}') ++i;
            }
        } else {
            ++i;
        }
    }
    return out;
}

static std::string JsonGetString(const std::string& json, const std::string& key) {
    std::string pat = "\"" + key + "\"";
    size_t pos = 0;
    while ((pos = json.find(pat, pos)) != std::string::npos) {
        size_t i = pos + pat.size();
        while (i < json.size() && isspace((unsigned char)json[i])) i++;
        if (i < json.size() && json[i] == ':') {
            i++;
            while (i < json.size() && isspace((unsigned char)json[i])) i++;
            if (i < json.size() && json[i] == '"') return JsonUnquote(json, i);
        }
        pos += pat.size();
    }
    return {};
}

// ---------------------------------------------------------------------------
// Device-prepared detection
// ---------------------------------------------------------------------------

static void EvaluateDevicePrepared() {
    std::wstring base = BaseDirW();
    g_hasQemuDll = FileExistsW(JoinPathW(ExeDirW(), L"qemu-arm.dll"));
    bool lockOk = FileExistsW(JoinPathW(base, L"device.lock.json"));
    bool kbootOk = FileExistsW(JoinPathW(base, L"kboot.bin"));
    bool nandOk = DirExistsW(JoinPathW(base, L"nand"));
    g_devicePrepared = lockOk && kbootOk && nandOk;
    g_prepareError.clear();
    if (!g_devicePrepared) {
        if (!lockOk || !kbootOk || !nandOk)
            g_prepareError = L"Устройство не подготовлено: нет device.lock.json, kboot.bin или NAND в " + base;
    } else if (!g_hasQemuDll) {
        g_prepareError = L"qemu-arm.dll не найден рядом с LightTouchEmu.exe";
    }
}

// ---------------------------------------------------------------------------
// Layout / hit testing
// ---------------------------------------------------------------------------

static Layout ComputeLayout(float W, float H, bool deviceView) {
    Layout L;
    L.W = W; L.H = H;
    if (!deviceView) {
        // Model tiles: up to 3 per row, one row for now (only iPhone 5).
        const float tileW = 196.0f, tileH = 286.0f, gapX = 22.0f, gapY = 18.0f;
        const int cols = std::min(3, std::max(1, kModelCount));
        const int rows = (kModelCount + cols - 1) / cols;
        const float totalW = cols * tileW + (cols - 1) * gapX;
        const float x0 = (W - totalW) * 0.5f;
        const float y0 = std::max(H * 0.21f, 196.0f);
        for (int i = 0; i < kModelCount; ++i) {
            int col = i % cols, row = i / cols;
            L.tiles[i] = { x0 + col * (tileW + gapX), y0 + row * (tileH + gapY), tileW, tileH };
        }
        const float gridBottom = y0 + rows * tileH + std::max(0, rows - 1) * gapY;
        const float cx = W * 0.5f;
        const float btnY = std::min(gridBottom + 24.0f, H - 340.0f);
        L.launchBtn = { cx - 140.0f, btnY, 280.0f, 50.0f };
        L.exitBtn = { cx - 100.0f, btnY + 56.0f, 200.0f, 38.0f };
        // Companion phone: status line, code entry + "Подключить", "Скачать APK".
        L.pairStatus = { 20.0f, H - 196.0f, W - 40.0f, 22.0f };
        const float rowY = H - 166.0f;
        const float rowX = cx - 178.0f;
        L.codeEdit = { rowX + 104.0f, rowY, 92.0f, 38.0f };
        L.connectBtn = { rowX + 202.0f, rowY, 148.0f, 38.0f };
        L.apkBtn = { cx - 115.0f, H - 114.0f, 230.0f, 42.0f };
        return L;
    }
    L.topBar = { 0.0f, 0.0f, W, 56.0f };
    L.actionBar = { 0.0f, 56.0f, W, 50.0f };
    L.backBtn = { 14.0f, 11.0f, 132.0f, 34.0f };
    L.homeBtn = { 157.0f, 11.0f, 116.0f, 34.0f };
    L.ipaBtn = { 14.0f, 63.0f, 132.0f, 36.0f };
    L.jbBtn = { 154.0f, 63.0f, 162.0f, 36.0f };
    L.taskText = { 326.0f, 58.0f, std::max(60.0f, W - 326.0f - 10.0f), 46.0f };

    const float pad = 8.0f;
    const float top = 56.0f + 50.0f + 10.0f;
    const float availW = std::max(40.0f, W - pad * 2.0f);
    const float availH = std::max(40.0f, H - top - pad);
    const float aspect = 640.0f / 1136.0f;
    float sh = availH, sw = sh * aspect;
    if (sw > availW) { sw = availW; sh = sw / aspect; }
    float sx = (W - sw) * 0.5f;
    float sy = top + (availH - sh) * 0.5f;
    L.screen = { sx, sy, sw, sh };
    return L;
}

static bool HitBox(const LRect& r, float x, float y) {
    return x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h;
}

static int HitTest(float lx, float ly) {
    if (g_view == VIEW_LAUNCH) {
        for (int i = 0; i < kModelCount; ++i)
            if (HitBox(g_layout.tiles[i], lx, ly)) return HV_CARD0 + i;
        if (HitBox(g_layout.launchBtn, lx, ly)) return HV_LAUNCH;
        if (HitBox(g_layout.exitBtn, lx, ly)) return HV_EXIT;
        if (HitBox(g_layout.connectBtn, lx, ly)) return HV_CONNECT;
        if (HitBox(g_layout.apkBtn, lx, ly)) return HV_APK;
        return HV_NONE;
    }
    if (HitBox(g_layout.backBtn, lx, ly)) return HV_BACK;
    if (HitBox(g_layout.homeBtn, lx, ly)) return HV_HOME;
    if (HitBox(g_layout.ipaBtn, lx, ly)) return HV_IPA;
    if (HitBox(g_layout.jbBtn, lx, ly)) return HV_JB;
    if (HitBox(g_layout.screen, lx, ly)) return HV_SCREEN;
    return HV_NONE;
}

static RECT ToPx(const LRect& r, float s) {
    RECT rc;
    rc.left = (LONG)floorf(r.x * s);
    rc.top = (LONG)floorf(r.y * s);
    rc.right = (LONG)ceilf((r.x + r.w) * s);
    rc.bottom = (LONG)ceilf((r.y + r.h) * s);
    return rc;
}

static RECT ScreenRectPx() {
    RECT c{}; GetClientRect(g_hwnd, &c);
    Layout L = ComputeLayout((c.right - c.left) / g_scale, (c.bottom - c.top) / g_scale, true);
    return ToPx(L.screen, g_scale);
}

static RECT TopBarRectPx() {
    RECT c{}; GetClientRect(g_hwnd, &c);
    RECT r;
    r.left = 0; r.top = 0; r.right = c.right; r.bottom = (LONG)ceilf(58.0f * g_scale);
    return r;
}

static RECT ActionBarRectPx() {
    RECT c{}; GetClientRect(g_hwnd, &c);
    RECT r;
    r.left = 0; r.top = (LONG)floorf(55.0f * g_scale); r.right = c.right; r.bottom = (LONG)ceilf(108.0f * g_scale);
    return r;
}

// ---------------------------------------------------------------------------
// VM status text
// ---------------------------------------------------------------------------

static std::wstring FmtTime(int totalSec) {
    if (totalSec < 0) totalSec = 0;
    wchar_t buf[32];
    swprintf(buf, 32, L"%02d:%02d", totalSec / 60, totalSec % 60);
    return buf;
}

static int ElapsedSec() {
    if (g_view != VIEW_DEVICE || g_bootStart.time_since_epoch().count() == 0) return 0;
    auto now = std::chrono::steady_clock::now();
    return (int)std::chrono::duration_cast<std::chrono::seconds>(now - g_bootStart).count();
}

// True once a real (non-black) iOS frame has been shown: the device is up far
// enough for SpringBoard and the guest agent to answer.
static bool DeviceReadyForTask() {
    return g_view == VIEW_DEVICE && g_qemuStarted.load() && !g_qemuExited.load() && g_frameLit;
}

static bool RemoteIsPaired(); // defined in the companion-phone section

static std::wstring GetStatusText() {
    std::wstring t = FmtTime(ElapsedSec());
    std::wstring out;
    if (!g_hostError.empty()) out = L"Ошибка";
    else if (g_qemuExited.load()) {
        wchar_t buf[96];
        swprintf(buf, 96, L"QEMU завершился (код %ld)", (long)g_qemuExitCode);
        out = buf;
    } else if (!g_iosUp) out = L"Загрузка iOS · " + t;
    else if (g_frameLit) out = L"iOS работает · " + t;
    else if (g_framesSeen > 0) out = L"Вывод экрана · " + t;
    else if (g_qemuReadyFlag.load()) out = L"Ожидание кадра · " + t;
    else out = L"Запуск QEMU · " + t;
    if (RemoteIsPaired()) out += L" · телефон";
    return out;
}

// ---------------------------------------------------------------------------
// Guest agent client (qemu_ios_agent_*: the it_agent root command channel)
// ---------------------------------------------------------------------------

static std::string B64Encode(const uint8_t* p, size_t n) {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    o.reserve(((n + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= n) {
        uint32_t v = ((uint32_t)p[i] << 16) | ((uint32_t)p[i + 1] << 8) | (uint32_t)p[i + 2];
        o += T[(v >> 18) & 63]; o += T[(v >> 12) & 63]; o += T[(v >> 6) & 63]; o += T[v & 63];
        i += 3;
    }
    if (i < n) {
        uint32_t v = (uint32_t)p[i] << 16;
        if (i + 1 < n) v |= (uint32_t)p[i + 1] << 8;
        o += T[(v >> 18) & 63];
        o += T[(v >> 12) & 63];
        o += (i + 1 < n) ? T[(v >> 6) & 63] : '=';
        o += '=';
    }
    return o;
}

static std::vector<uint8_t> B64Decode(const std::string& s) {
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    std::vector<uint8_t> out;
    out.reserve(s.size() * 3 / 4 + 3);
    uint32_t buf = 0;
    int bits = 0;
    for (char c : s) {
        int v = val(c);
        if (v < 0) {
            if (c == '=') break;
            continue;
        }
        buf = (buf << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back((uint8_t)((buf >> bits) & 0xFF));
        }
    }
    return out;
}

struct AgentReply {
    bool transportOk = false;   // a result for this request id came back
    int status = -1;            // 0 ok, >0 child exit status, <0 -errno
    std::string out;
    std::string err;
};

static std::string ModeOct(int mode) {
    char b[16];
    snprintf(b, sizeof(b), "%04o", mode & 07777);
    return b;
}

static std::string ReplySummary(const AgentReply& r, size_t maxLen = 700) {
    if (!r.transportOk) return "error: " + (r.err.empty() ? std::string("no reply") : r.err);
    std::string out = r.out;
    if (out.size() > maxLen) out.resize(maxLen);
    for (char& c : out) {
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return "status=" + std::to_string(r.status) + (out.empty() ? std::string() : " out=" + out);
}

// One request/response round-trip. Requests are serialized: only the single
// background task thread talks to the agent.
static AgentReply AgentCall(const std::string& op, const std::string& args, const uint8_t* body, size_t bodyLen,
                            int timeoutMs) {
    AgentReply r;
    if (!g_api.agentRequest || !g_api.agentResult || !g_api.agentFreeResult) {
        r.err = "qemu_ios_agent_* not exported by qemu-arm.dll";
        return r;
    }
    static std::atomic<unsigned> seq{ 0 };
    char idb[64];
    snprintf(idb, sizeof(idb), "ltm%lx-%u", (unsigned long)GetCurrentProcessId(), seq.fetch_add(1) + 1);
    const std::string id(idb);
    std::string hdr = id + " " + op;
    if (!args.empty()) hdr += " " + args;
    hdr += "\n";
    if (hdr.size() + bodyLen > 262144) {
        r.err = "agent request over 256 KiB";
        return r;
    }
    const std::string req = hdr + B64Encode(body, bodyLen);
    if (!g_api.agentRequest(req.c_str())) {
        r.err = "agent request rejected (not ready, queue full or invalid)";
        return r;
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;) {
        if (TaskCancelRequested() || g_qemuExited.load()) {
            if (g_api.agentCancel) g_api.agentCancel(id.c_str());
            r.err = "cancelled";
            return r;
        }
        char* res = g_api.agentResult();
        if (res) {
            std::string s(res);
            g_api.agentFreeResult(res);
            size_t nl = s.find('\n');
            if (nl == std::string::npos) continue;
            std::string head = s.substr(0, nl);
            size_t sp = head.rfind(' ');
            if (sp == std::string::npos) continue;
            if (head.substr(0, sp) != id) continue; // stale result from an older request: drop it
            r.transportOk = true;
            r.status = atoi(head.c_str() + sp + 1);
            std::vector<uint8_t> dec = B64Decode(s.substr(nl + 1));
            r.out.assign(dec.begin(), dec.end());
            return r;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            if (g_api.agentCancel) g_api.agentCancel(id.c_str());
            r.err = "timeout";
            return r;
        }
        Sleep(15);
    }
}

static bool AgentWaitAlive(int timeoutMs, const std::wstring& waitCaption) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    int logged = -2;
    int ticks = 0;
    TaskSet(waitCaption, -1);
    while (std::chrono::steady_clock::now() < deadline) {
        if (TaskCancelRequested() || !g_qemuStarted.load() || g_qemuExited.load()) return false;
        int st = g_api.agentStatus ? g_api.agentStatus() : 0;
        if (st != logged) {
            logged = st;
            HostLog("guest agent status: %s", st == 1 ? "alive" : st == 2 ? "stale" : "absent");
        }
        if (st == 1) return true;
        if (++ticks % 4 == 0) TaskSet(waitCaption, -1);
        Sleep(150);
    }
    return false;
}

static AgentReply AgentSpawn(const std::vector<std::string>& argv, int timeoutMs) {
    std::string body;
    for (const auto& a : argv) {
        body += a;
        body.push_back('\0');
    }
    return AgentCall("spawn", "", (const uint8_t*)body.data(), body.size(), timeoutMs);
}

static AgentReply AgentPutSmall(const std::string& guestPath, const uint8_t* data, size_t len, int mode) {
    return AgentCall("put", guestPath + " " + ModeOct(mode), data, len, 30000);
}

static AgentReply AgentChown(const std::string& guestPath, int uid, int gid) {
    return AgentCall("chown", std::to_string(uid) + " " + std::to_string(gid) + " " + guestPath, nullptr, 0, 15000);
}

static AgentReply AgentUnlink(const std::string& guestPath) {
    return AgentCall("unlink", guestPath, nullptr, 0, 15000);
}

static AgentReply AgentGetRange(const std::string& guestPath, uint64_t offset, unsigned length) {
    return AgentCall("getrange", std::to_string(offset) + " " + std::to_string(length) + " " + guestPath, nullptr, 0,
                     15000);
}

static AgentReply AgentSync() { return AgentCall("sync", "", nullptr, 0, 15000); }

static bool GuestFileExists(const std::string& guestPath) {
    AgentReply g = AgentGetRange(guestPath, 0, 4);
    return g.transportOk && g.status == 0;
}

// Uploads a host file to a guest path: one `put` for small payloads, `putpart`
// chunks of 258047 bytes otherwise. mode is the final permission (0..0777).
static bool AgentPutFile(const std::string& guestPath, const std::wstring& localPath, int mode,
                         const std::function<void(uint64_t, uint64_t)>& onProgress = nullptr) {
    FILE* f = _wfopen(localPath.c_str(), L"rb");
    if (!f) {
        HostLog("put %s: cannot open %s", guestPath.c_str(), Narrow(localPath).c_str());
        return false;
    }
    _fseeki64(f, 0, SEEK_END);
    __int64 total = _ftelli64(f);
    _fseeki64(f, 0, SEEK_SET);
    if (total < 0) {
        fclose(f);
        return false;
    }
    auto fail = [&](const AgentReply& r) {
        HostLog("put %s failed: %s", guestPath.c_str(), ReplySummary(r).c_str());
        fclose(f);
        return false;
    };
    if (total == 0) {
        AgentReply r = AgentPutSmall(guestPath, nullptr, 0, mode);
        fclose(f);
        if (!r.transportOk || r.status != 0) return fail(r);
        if (onProgress) onProgress(0, 0);
        return true;
    }
    if (total <= 200000) {
        std::vector<uint8_t> buf((size_t)total);
        if (fread(buf.data(), 1, buf.size(), f) != buf.size()) {
            AgentReply r; r.err = "short local read";
            return fail(r);
        }
        AgentReply r = AgentPutSmall(guestPath, buf.data(), buf.size(), mode);
        fclose(f);
        if (!r.transportOk || r.status != 0) return fail(r);
        if (onProgress) onProgress((uint64_t)total, (uint64_t)total);
        return true;
    }
    const size_t kChunk = 258047; // 256 KiB - 4097 (it_agent request limit minus header room)
    std::vector<uint8_t> buf(kChunk);
    uint64_t off = 0;
    const std::string modeStr = ModeOct(mode);
    while (off < (uint64_t)total) {
        size_t want = (size_t)std::min<uint64_t>(kChunk, (uint64_t)total - off);
        if (fread(buf.data(), 1, want, f) != want) {
            AgentReply r; r.err = "short local read";
            return fail(r);
        }
        bool final = (off + want >= (uint64_t)total);
        char ab[96];
        snprintf(ab, sizeof(ab), "%llu %d %s ", (unsigned long long)off, final ? 1 : 0, modeStr.c_str());
        AgentReply r = AgentCall("putpart", std::string(ab) + guestPath, buf.data(), want, 40000);
        if (!r.transportOk || r.status != 0) return fail(r);
        off += want;
        if (onProgress) onProgress(off, (uint64_t)total);
    }
    fclose(f);
    return true;
}

static std::wstring PayloadRootW() {
    return JoinPathW(JoinPathW(JoinPathW(JoinPathW(DataRootW(), L"cache"), L"Jailbreak"), L"payload"), L"files");
}
static std::wstring ManifestPathW() {
    return JoinPathW(JoinPathW(JoinPathW(DataRootW(), L"cache"), L"Jailbreak"), L"payload\\manifest.tsv");
}
static std::wstring PayloadBinW(const wchar_t* name) {
    return JoinPathW(JoinPathW(PayloadRootW(), L"bin"), name);
}

// Uploads the no-shell helpers (mkdir/ln/chmod/rm from the Cydia bootstrap) to
// the data volume and creates the staging directory. Stock iOS 10 has no mkdir
// or ln, so the bootstrap's mkdir is placed first with a plain `put`.
static bool EnsureStaging() {
    std::wstring mkdirLocal = PayloadBinW(L"mkdir");
    if (!FileExistsW(mkdirLocal)) {
        HostLog("staging: missing %s", Narrow(mkdirLocal).c_str());
        return false;
    }
    TaskSet(L"Подготовка служебных утилит…", 1);
    if (!AgentPutFile(kMkdirBootstrap, mkdirLocal, 0755)) return false;
    AgentReply r = AgentSpawn({ kMkdirBootstrap, "-p", kHelperDir }, 20000);
    HostLog("staging: mkdir -p %s: %s", kHelperDir, ReplySummary(r).c_str());
    if (!r.transportOk || r.status != 0) return false;
    for (const wchar_t* name : { L"mkdir", L"ln", L"chmod", L"rm" }) {
        std::wstring local = PayloadBinW(name);
        if (!FileExistsW(local)) {
            HostLog("staging: missing %s", Narrow(local).c_str());
            return false;
        }
        if (!AgentPutFile(std::string(kHelperDir) + "/" + Narrow(name), local, 0755)) return false;
    }
    return true;
}

static bool HelperRun(const char* tool, const std::vector<std::string>& args, int* statusOut = nullptr) {
    std::vector<std::string> argv;
    argv.push_back(std::string(kHelperDir) + "/" + tool);
    for (const auto& a : args) argv.push_back(a);
    AgentReply r = AgentSpawn(argv, 20000);
    if (statusOut) *statusOut = r.transportOk ? r.status : -999;
    if (!r.transportOk) {
        HostLog("helper %s: transport error: %s", tool, r.err.c_str());
        return false;
    }
    if (r.status != 0) HostLog("helper %s status=%d out=%s", tool, r.status, ReplySummary(r).c_str());
    return r.status == 0;
}

// ---------------------------------------------------------------------------
// Live IPA install (ipainstaller uploaded to the guest, run through the agent)
// ---------------------------------------------------------------------------

static bool AgentApiPresent() {
    return g_api.agentRequest && g_api.agentResult && g_api.agentFreeResult && g_api.agentStatus;
}

static void IpaInstallWorker(std::wstring ipaPath) {
    if (!AgentApiPresent()) {
        HostLog("ipa: qemu_ios_agent_* API not exported by qemu-arm.dll");
        TaskFinish(false, L"В qemu-arm.dll нет API агента (it_agent)");
        return;
    }
    HostLog("ipa: waiting for guest agent");
    if (!AgentWaitAlive(180000, L"Ожидание агента iOS…")) {
        TaskFinish(false, L"Агент iOS недоступен (устройство ещё загружается?)");
        return;
    }
    AgentReply ping = AgentCall("ping", "", nullptr, 0, 15000);
    if (!ping.transportOk || ping.status != 0 || ping.out.rfind("it_agent", 0) != 0) {
        HostLog("agent ping failed: %s", ReplySummary(ping).c_str());
        TaskFinish(false, L"Гость не отвечает на ping агента");
        return;
    }
    {
        size_t nl = ping.out.find('\n');
        HostLog("agent: %s", ping.out.substr(0, nl == std::string::npos ? ping.out.size() : nl).c_str());
    }

    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(ipaPath.c_str(), GetFileExInfoStandard, &fad)) {
        TaskFinish(false, L"Файл IPA не найден");
        return;
    }
    const uint64_t ipaSize = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;

    if (!EnsureStaging()) {
        TaskFinish(false, L"Не удалось подготовить служебные файлы в госте");
        return;
    }
    TaskSet(L"Загрузка ipainstaller…", 2);
    std::wstring ipainstLocal = JoinPathW(JoinPathW(ExeDirW(), L"ipa-tools"), L"ipainstaller");
    if (!FileExistsW(ipainstLocal)) {
        TaskFinish(false, L"Не найден run\\ipa-tools\\ipainstaller");
        return;
    }
    const std::string ipainstGuest = std::string(kStageDir) + "/ipainstaller";
    if (!AgentPutFile(ipainstGuest, ipainstLocal, 0755)) {
        TaskFinish(false, L"Не удалось загрузить ipainstaller");
        return;
    }

    const std::string ipaGuest = std::string(kStageDir) + "/install.ipa";
    HostLog("ipa: uploading %s (%llu B) -> %s", Narrow(ipaPath).c_str(), (unsigned long long)ipaSize, ipaGuest.c_str());
    bool upOk = AgentPutFile(ipaGuest, ipaPath, 0644, [&](uint64_t done, uint64_t total) {
        int pct = total ? (int)(3 + done * 82 / total) : 3;
        wchar_t cap[96];
        swprintf(cap, 96, L"Загрузка IPA… %d%%", pct);
        TaskSet(cap, pct);
    });
    if (!upOk) {
        AgentUnlink(ipaGuest);
        TaskFinish(false, L"Ошибка загрузки IPA в гостя (мало места на диске?)");
        return;
    }
    AgentReply ch = AgentChown(ipaGuest, 501, 501);
    if (!ch.transportOk || ch.status != 0) HostLog("ipa: chown uploaded ipa: %s", ReplySummary(ch).c_str());
    AgentSync();

    TaskSet(L"Установка IPA (ipainstaller)…", 88);
    HostLog("ipa: running %s %s (this may take a while)", ipainstGuest.c_str(), ipaGuest.c_str());
    AgentReply r = AgentSpawn({ ipainstGuest, ipaGuest }, 80000);
    HostLog("ipainstaller: %s", ReplySummary(r, 1500).c_str());
    AgentUnlink(ipaGuest);
    AgentSync();
    // Remove the staging copies/helpers from the user's Media folder.
    HelperRun("rm", { "-rf", kStageDir, kMkdirBootstrap });

    if (r.transportOk && r.status == 0) {
        TaskFinish(true, L"IPA установлена · иконка появится на экране «Домой»");
    } else if (r.transportOk && r.status > 0) {
        TaskFinish(false, L"ipainstaller завершился с кодом " + std::to_wstring(r.status) + L" (подробности в логе)");
    } else if (r.transportOk && r.status == -110) {
        TaskFinish(false, L"ipainstaller не уложился в 60 с; проверьте лог");
    } else {
        TaskFinish(false, L"Нет ответа от ipainstaller (подробности в логе)");
    }
}

// ---------------------------------------------------------------------------
// Live jailbreak: remount rw,suid + Cydia bootstrap (payload manifest) + afc2
// ---------------------------------------------------------------------------

struct ManifestRow {
    char kind = 0;   // D, F, L
    int mode = 0;
    int owner = 0;   // 0 root, 1 mobile
    std::string rel;
    std::string target; // L only
};

static bool LoadManifest(std::vector<ManifestRow>& rows, std::string& err) {
    std::string text = ReadFileString(ManifestPathW());
    if (text.empty()) {
        err = "manifest.tsv not found under cache\\Jailbreak\\payload";
        return false;
    }
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find('\n', pos);
        if (nl == std::string::npos) nl = text.size();
        std::string line = text.substr(pos, nl - pos);
        pos = nl + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        std::vector<std::string> f;
        size_t s = 0;
        while (true) {
            size_t t = line.find('\t', s);
            if (t == std::string::npos) { f.push_back(line.substr(s)); break; }
            f.push_back(line.substr(s, t - s));
            s = t + 1;
        }
        ManifestRow r;
        if (f.size() >= 4 && f[0] == "D") {
            r.kind = 'D'; r.mode = (int)strtol(f[1].c_str(), nullptr, 8); r.owner = atoi(f[2].c_str()); r.rel = f[3];
        } else if (f.size() >= 5 && f[0] == "F") {
            r.kind = 'F'; r.mode = (int)strtol(f[1].c_str(), nullptr, 8); r.owner = atoi(f[2].c_str()); r.rel = f[3];
        } else if (f.size() >= 3 && f[0] == "L") {
            r.kind = 'L'; r.target = f[1]; r.rel = f[2];
        } else {
            continue;
        }
        rows.push_back(r);
    }
    if (rows.empty()) {
        err = "manifest.tsv is empty";
        return false;
    }
    return true;
}

static bool RootIsRwSuid(std::string& rootLine) {
    AgentReply m = AgentSpawn({ "/sbin/mount" }, 15000);
    if (!m.transportOk || m.status != 0) return false;
    size_t pos = 0;
    while (pos < m.out.size()) {
        size_t nl = m.out.find('\n', pos);
        if (nl == std::string::npos) nl = m.out.size();
        std::string line = m.out.substr(pos, nl - pos);
        pos = nl + 1;
        if (line.find(" on / (") != std::string::npos) {
            rootLine = line;
            return line.find("read-only") == std::string::npos && line.find("nosuid") == std::string::npos;
        }
    }
    return false;
}

static bool RemountRootRwSuid() {
    struct Try { const char* what; std::vector<std::string> argv; };
    static const std::vector<Try> tries = {
        { "mount -u -o rw,suid /", { "/sbin/mount", "-u", "-o", "rw,suid", "/" } },
        { "mount -uw /", { "/sbin/mount", "-uw", "/" } },
        { "mount -u -o rw /", { "/sbin/mount", "-u", "-o", "rw", "/" } },
        { "mount -u -o suid /", { "/sbin/mount", "-u", "-o", "suid", "/" } },
        { "mount -u -w -o suid /", { "/sbin/mount", "-u", "-w", "-o", "suid", "/" } },
        { "mount -u -o rw,suid /dev/disk0s1", { "/sbin/mount", "-u", "-o", "rw,suid", "/dev/disk0s1" } },
    };
    for (const Try& t : tries) {
        if (TaskCancelRequested()) return false;
        AgentReply r = AgentSpawn(t.argv, 15000);
        HostLog("remount: %s -> %s", t.what, ReplySummary(r).c_str());
        std::string line;
        if (RootIsRwSuid(line)) {
            HostLog("remount: root is now: %s", line.c_str());
            return true;
        }
        if (!line.empty()) HostLog("remount: root still: %s", line.c_str());
    }
    return false;
}

static bool UploadAfc2Assets() {
    struct Asset { const wchar_t* local; const char* guest; int mode; };
    static const Asset assets[] = {
        { L"afc2d", "/usr/libexec/afc2d", 0755 },
        { L"com.apple.afc2.plist", "/System/Library/LaunchDaemons/com.apple.afc2.plist", 0644 },
        { L"Services.plist", "/System/Library/Lockdown/Services.plist", 0644 },
    };
    const std::wstring dir = JoinPathW(AssetsDirW(), L"afc2");
    bool ok = true;
    for (const Asset& a : assets) {
        std::wstring local = JoinPathW(dir, a.local);
        if (!FileExistsW(local)) {
            HostLog("afc2: asset missing: %s", Narrow(local).c_str());
            ok = false;
            continue;
        }
        if (!AgentPutFile(a.guest, local, a.mode)) ok = false;
    }
    return ok;
}

static void JailbreakWorker() {
    if (!AgentApiPresent()) {
        HostLog("jailbreak: qemu_ios_agent_* API not exported by qemu-arm.dll");
        TaskFinish(false, L"В qemu-arm.dll нет API агента (it_agent)");
        return;
    }
    HostLog("jailbreak: waiting for guest agent");
    if (!AgentWaitAlive(180000, L"Ожидание агента iOS…")) {
        TaskFinish(false, L"Агент iOS недоступен (устройство ещё загружается?)");
        return;
    }
    AgentReply ping = AgentCall("ping", "", nullptr, 0, 15000);
    if (!ping.transportOk || ping.status != 0 || ping.out.rfind("it_agent", 0) != 0) {
        HostLog("agent ping failed: %s", ReplySummary(ping).c_str());
        TaskFinish(false, L"Гость не отвечает на ping агента");
        return;
    }
    {
        size_t nl = ping.out.find('\n');
        HostLog("agent: %s", ping.out.substr(0, nl == std::string::npos ? ping.out.size() : nl).c_str());
    }

    bool already = GuestFileExists("/usr/libexec/cydia/startup");
    TaskSet(L"Перемонтирование корня (rw,suid)…", 1);
    bool rwOk = RemountRootRwSuid();
    if (!rwOk && !already) {
        TaskFinish(false, L"Не удалось перемонтировать / в rw,suid (подробности в логе)");
        return;
    }
    if (!rwOk) HostLog("jailbreak: warning: root is not confirmed rw,suid; Cydia is already present, continuing");

    std::vector<ManifestRow> rows;
    std::string manifestErr;
    size_t nD = 0, nF = 0, nL = 0;
    if (!already) {
        if (!LoadManifest(rows, manifestErr)) {
            HostLog("jailbreak: %s", manifestErr.c_str());
            TaskFinish(false, L"Не найден манифест Cydia (cache\\Jailbreak\\payload)");
            return;
        }
        for (const auto& r : rows) {
            if (r.kind == 'D') { if (r.rel != ".") ++nD; }
            else if (r.kind == 'F') ++nF;
            else if (r.kind == 'L') ++nL;
        }
        if (!EnsureStaging()) {
            TaskFinish(false, L"Не удалось подготовить служебные утилиты в госте");
            return;
        }
    }

    const std::string mkdirHelper = std::string(kHelperDir) + "/mkdir";
    const std::string lnHelper = std::string(kHelperDir) + "/ln";
    const std::string chmodHelper = std::string(kHelperDir) + "/chmod";
    const std::string rmHelper = std::string(kHelperDir) + "/rm";

    if (!already) {
        const uint64_t totalUnits = (uint64_t)nD + (uint64_t)nF * 5 + (uint64_t)nL + 16;
        uint64_t doneUnits = 0;
        auto pct = [&]() { return (int)(2 + doneUnits * 88 / std::max<uint64_t>(1, totalUnits)); };

        // 1) Directories (shallowest first in the manifest) with their archive modes.
        size_t di = 0;
        for (const auto& r : rows) {
            if (r.kind != 'D' || r.rel == ".") continue;
            if (TaskCancelRequested()) { TaskFinish(false, L"Отменено"); return; }
            ++di;
            const std::string path = "/" + r.rel;
            int st = 0;
            bool ok = HelperRun("mkdir", { "-m", ModeOct(r.mode), path }, &st);
            if (!ok && st != 0) {
                // Existing stock directories (and the data volume's) are kept as they are.
                if (r.rel.rfind("private/var/", 0) != 0) HostLog("jailbreak: mkdir %s: status=%d (kept if it exists)", path.c_str(), st);
            }
            doneUnits += 1;
            if (di % 8 == 0 || di == nD) {
                wchar_t cap[96];
                swprintf(cap, 96, L"Каталоги %zu/%zu", di, nD);
                TaskSet(cap, pct());
            }
        }
        HostLog("jailbreak: directories done (%zu)", nD);

        // 2) Files, placed directly with their final mode (put/putpart).
        size_t fi = 0;
        for (const auto& r : rows) {
            if (r.kind != 'F') continue;
            if (TaskCancelRequested()) { TaskFinish(false, L"Отменено"); return; }
            ++fi;
            const std::string path = "/" + r.rel;
            std::wstring local = PayloadRootW();
            {
                std::wstring relW = Widen(r.rel);
                std::replace(relW.begin(), relW.end(), L'/', L'\\');
                local = JoinPathW(local, relW);
            }
            if (!FileExistsW(local)) {
                HostLog("jailbreak: payload file missing: %s", Narrow(local).c_str());
                TaskFinish(false, L"Повреждён payload Cydia: нет " + local);
                return;
            }
            // tar -k keeps existing regular files, with one deliberate exception:
            // com.apple.springboard.plist. Stock rootfs symlinks (libncurses.5.dylib)
            // are replaced cleanly by `put` because getrange uses O_NOFOLLOW and
            // never mistakes them for existing files. The live SpringBoard prefs
            // must get SBShowNonDefaultSystemApps=true, otherwise uicache's Cydia
            // icon stays hidden; the bootstrap seed (76 B) is written and the
            // stale cfprefsd cache is dropped below before SpringBoard restarts.
            const bool springBoardPrefs = (r.rel == "private/var/mobile/Library/Preferences/com.apple.springboard.plist");
            if (!springBoardPrefs && r.rel != "usr/lib/libncurses.5.dylib" && GuestFileExists(path)) {
                HostLog("jailbreak: keeping existing %s", path.c_str());
                doneUnits += 5;
                continue;
            }
            if (springBoardPrefs && GuestFileExists(path)) {
                HostLog("jailbreak: replacing live SpringBoard prefs with the bootstrap seed (SBShowNonDefaultSystemApps=true)");
            }
            int putMode = r.mode & 0777;
            if (!AgentPutFile(path, local, putMode)) {
                TaskFinish(false, L"Ошибка загрузки " + Widen(r.rel));
                return;
            }
            if (r.owner == 1) {
                AgentReply c = AgentChown(path, 501, 501);
                if (!c.transportOk || c.status != 0) HostLog("jailbreak: chown mobile %s: %s", path.c_str(), ReplySummary(c).c_str());
            }
            if (r.mode & 07000) {
                // set-user-ID / set-group-ID bits are above `put`'s 0777 limit: apply with chmod.
                if (!HelperRun("chmod", { ModeOct(r.mode), path })) {
                    HostLog("jailbreak: warning: chmod %s on %s failed", ModeOct(r.mode).c_str(), path.c_str());
                }
            }
            doneUnits += 5;
            wchar_t cap[96];
            swprintf(cap, 96, L"Файлы %zu/%zu", fi, nF);
            TaskSet(cap, pct());
        }
        HostLog("jailbreak: files done (%zu)", nF);

        // 3) afc2: patched+signed afc2d, its launchd job and the lockdown services list.
        TaskSet(L"Установка afc2d…", pct());
        if (!UploadAfc2Assets()) HostLog("jailbreak: warning: some afc2 assets were not installed");
        else HostLog("afc2: afc2d + com.apple.afc2.plist + Lockdown/Services.plist installed");
        HostLog("afc2: note: stock iOS 10.3.4 lockdownd keeps its service table inside the binary (no afc2 entry, no external Services.plist); "
                "the afc2 lockdown service is therefore only advertised once lockdownd is patched, the files above are in place for that");
        doneUnits += 16;

        // 4) Symlinks (tar's are relative or absolute; ln -s keeps them verbatim).
        size_t li = 0;
        for (const auto& r : rows) {
            if (r.kind != 'L') continue;
            if (TaskCancelRequested()) { TaskFinish(false, L"Отменено"); return; }
            ++li;
            const std::string dest = "/" + r.rel;
            int st = 0;
            bool ok = HelperRun("ln", { "-s", r.target, dest }, &st);
            if (!ok && !already) {
                // Existing stock symlinks (/var, /tmp, /etc, /Library/Preferences, libncurses...) stay as they are.
                HostLog("jailbreak: ln %s -> %s skipped/failed (status %d)", dest.c_str(), r.target.c_str(), st);
            }
            doneUnits += 1;
            if (li % 8 == 0 || li == nL) {
                wchar_t cap[96];
                swprintf(cap, 96, L"Симлинки %zu/%zu", li, nL);
                TaskSet(cap, pct());
            }
        }
        HostLog("jailbreak: symlinks done (%zu)", nL);
        AgentSync();

        // Drop any cached com.apple.springboard prefs so the bootstrap seed on
        // disk is what SpringBoard (via a fresh cfprefsd) reads after respring.
        AgentReply kc = AgentSpawn({ "/usr/bin/killall", "-9", "cfprefsd" }, 15000);
        HostLog("killall cfprefsd (pre-startup): %s", ReplySummary(kc).c_str());
    } else {
        HostLog("jailbreak: Cydia already present; skipping file placement");
    }

    // 5) Cydia's Startup job: firmware package, uicache, icon cache (safe to re-run).
    TaskSet(L"Запуск Cydia Startup…", 93);
    AgentReply su = AgentSpawn({ "/bin/bash", "/usr/libexec/cydia/startup" }, 75000);
    HostLog("cydia startup: %s", ReplySummary(su, 1200).c_str());
    const bool startupOk = su.transportOk && su.status == 0;

    // 6) Respring so SpringBoard picks up Cydia.app (sbreload, else killall SpringBoard).
    TaskSet(L"Перезапуск SpringBoard…", 97);
    AgentReply kc2 = AgentSpawn({ "/usr/bin/killall", "-9", "cfprefsd" }, 15000);
    HostLog("killall cfprefsd (pre-respring): %s", ReplySummary(kc2).c_str());
    AgentReply sr = AgentSpawn({ "/usr/bin/sbreload" }, 25000);
    HostLog("sbreload: %s", ReplySummary(sr).c_str());
    if (!sr.transportOk || sr.status != 0) {
        AgentReply kr = AgentSpawn({ "/usr/bin/killall", "-9", "SpringBoard" }, 15000);
        HostLog("killall SpringBoard: %s", ReplySummary(kr).c_str());
    }
    AgentSync();

    // 7) Clean the staging area off the user's Media folder.
    TaskSet(L"Очистка временных файлов…", 98);
    HelperRun("rm", { "-rf", kStageDir, kMkdirBootstrap });

    // 8) Warm up Cydia. A cold Cydia launch builds its caches and metadata on
    // the (slow) emulated CPU and can exceed SpringBoard's 20 s launch watchdog
    // (0x8badf00d), after which SpringBoard returns to the Home Screen while the
    // caches stay on disk. A second launch then opens normally in a few
    // seconds. So do the cold launch here, let the watchdog settle, and launch
    // again so Cydia ends up on screen; the user's first tap is already warm.
    AgentReply cwFm{};
    if (!TaskCancelRequested()) {
        TaskSet(L"Первый запуск Cydia (прогрев кэша)…", 99);
        AgentReply cw1 = AgentCall("launch", "com.saurik.Cydia", nullptr, 0, 15000);
        HostLog("cydia warmup #1 (cold, may be ended by the 20 s launch watchdog): %s", ReplySummary(cw1, 300).c_str());
        Sleep(24000);  // cold launch is killed by the watchdog at ~20 s; caches are already written
        if (!TaskCancelRequested()) {
            AgentReply cw2 = AgentCall("launch", "com.saurik.Cydia", nullptr, 0, 15000);
            HostLog("cydia warmup #2 (warm): %s", ReplySummary(cw2, 300).c_str());
            Sleep(2500);
            cwFm = AgentCall("frontmost", "", nullptr, 0, 10000);
            HostLog("cydia warmup frontmost: %s", ReplySummary(cwFm, 300).c_str());
        }
    }
    const bool cydiaFront = cwFm.transportOk && cwFm.out.find("com.saurik.Cydia") != std::string::npos;

    if (already) {
        TaskFinish(true, cydiaFront ? L"Cydia уже установлена · Cydia открыта"
                                   : startupOk ? L"Cydia уже установлена · Startup выполнен, SpringBoard перезапущен"
                                               : L"Cydia уже установлена · SpringBoard перезапущен");
    } else if (cydiaFront) {
        TaskFinish(true, L"Cydia установлена и открыта");
    } else if (startupOk) {
        TaskFinish(true, L"Cydia установлена · SpringBoard перезапущен");
    } else {
        TaskFinish(true, L"Cydia установлена · Startup завершится при следующей загрузке (см. лог)");
    }
}

// Hidden diagnostic hook (--diag-crash): launch Cydia through SpringBoard and
// dump the guest's CrashReporter logs to diag_crash.txt + host.log.
static void DiagCrashWorker() {
    const std::wstring reportPath = JoinPathW(InstanceDirW(), L"diag_crash.txt");
    std::string report;
    auto flush = [&]() {
        FILE* f = _wfopen(reportPath.c_str(), L"wb");
        if (f) { fwrite(report.data(), 1, report.size(), f); fclose(f); }
    };
    auto run = [&](const char* what, const std::string& cmd, int timeoutMs) {
        AgentReply r = AgentSpawn({ "/bin/sh", "-c", cmd }, timeoutMs);
        HostLog("diag %s: %s", what, ReplySummary(r, 500).c_str());
        report += "===== ";
        report += what;
        report += " (transport=";
        report += r.transportOk ? "ok" : "fail";
        report += ", status=" + std::to_string(r.status) + ") =====\n";
        report += r.out;
        if (!r.out.empty() && r.out.back() != '\n') report += "\n";
        if (!r.err.empty()) report += "[err] " + r.err + "\n";
    };

    TaskSet(L"Cydia diagnostics:", -1);
    HostLog("diag: waiting for guest agent");
    AgentWaitAlive(180000, L"Waiting for guest agent:");
    Sleep(20000);  // let the data volume finish mounting before reading logs
    AgentReply ping = AgentCall("ping", "", nullptr, 0, 15000);
    HostLog("diag ping: %s", ReplySummary(ping).c_str());

    run("crash-before",
        "ls -lat /var/mobile/Library/Logs/CrashReporter 2>&1; echo ---; "
        "ls -lat /var/mobile/Library/Logs 2>&1; echo ---; ls -lat /var/log 2>&1; echo ---; "
        "ls -lat /tmp 2>&1", 30000);
    // Dump recent crash logs that already exist (the user's launch attempt).
    run("existing-logs",
        "for f in /var/mobile/Library/Logs/CrashReporter/*Cydia* /var/mobile/Library/Logs/CrashReporter/*cydia* "
        "/var/mobile/Library/Logs/CrashReporter/*SpringBoard* /Library/Logs/CrashReporter/*Cydia* "
        "/Library/Logs/CrashReporter/*SpringBoard*; do [ -f \"$f\" ] && echo \"### $f\" && cat \"$f\"; done 2>&1",
        45000);
    flush();

    // The cloned snapshot boots to the lock screen. Press Home to leave it.
    for (int wake = 0; wake < 4; ++wake) {
        AgentReply fm = AgentCall("frontmost", "", nullptr, 0, 8000);
        HostLog("diag pre-launch frontmost[%d]: %s", wake, ReplySummary(fm, 200).c_str());
        if (fm.transportOk && fm.out.find("Lock Screen") == std::string::npos &&
            fm.out.find("com.apple.springboard") == std::string::npos) {
            break;
        }
        if (g_api.uiButton) {
            HostLog("diag: pressing Home to leave the lock screen");
            g_api.uiButton(BTN_HOME, true);
            Sleep(150);
            g_api.uiButton(BTN_HOME, false);
            Sleep(3500);
        } else {
            break;
        }
    }

    // SpringBoard may still be starting: retry the launch until it accepts it.
    bool launched = false;
    for (int attempt = 0; attempt < 24 && !TaskCancelRequested() && !g_qemuExited.load(); ++attempt) {
        AgentReply fm0 = AgentCall("frontmost", "", nullptr, 0, 8000);
        if (fm0.transportOk && fm0.out.find("Lock Screen") != std::string::npos && g_api.uiButton) {
            HostLog("diag: still locked, pressing Home");
            g_api.uiButton(BTN_HOME, true);
            Sleep(150);
            g_api.uiButton(BTN_HOME, false);
            Sleep(1500);
            fm0 = AgentCall("frontmost", "", nullptr, 0, 8000);
        }
        AgentReply l = AgentCall("launch", "com.saurik.Cydia", nullptr, 0, 15000);
        HostLog("diag launch[%d]: frontmost=%s launch=%s", attempt, ReplySummary(fm0, 200).c_str(),
                ReplySummary(l).c_str());
        report += "launch[" + std::to_string(attempt) + "]: frontmost=" + ReplySummary(fm0, 200) +
                  " launch=" + ReplySummary(l) + "\n";
        flush();
        if (l.transportOk && l.status == 0) { launched = true; break; }
        Sleep(5000);
    }
    report += std::string("launched=") + (launched ? "yes" : "no") + "\n";
    for (int i = 0; i < 10; ++i) {
        Sleep(2500);
        AgentReply fm = AgentCall("frontmost", "", nullptr, 0, 10000);
        HostLog("diag frontmost[%d]: %s", i, ReplySummary(fm, 300).c_str());
        report += "frontmost[" + std::to_string(i) + "]: " + ReplySummary(fm, 300) + "\n";
        flush();
    }
    Sleep(4000);
    run("ps-after-launch", "ps ax 2>&1 | grep -i -E 'Cydia|SpringBoard' | grep -v grep", 15000);
    run("asl-cydia",
        "ls -la /var/log/asl 2>&1; echo ---; "
        "/bin/grep -a -i -E 'cydia|saurik' /var/log/asl/* 2>&1 | sed -n '1,160p'", 30000);
    run("cydia-state",
        "ls -la /var/lib/dpkg /var/lib/dpkg/lock* /var/lib/cydia /var/mobile/Library/Caches/com.saurik.Cydia "
        "/var/mobile/Library/Preferences/com.saurik.Cydia.plist /tmp 2>&1; echo ---; ps ax 2>&1", 25000);
    run("cydia-logs",
        "for f in /var/mobile/Library/Logs/Cydia* /var/mobile/Library/Logs/Cydia/* "
        "/var/mobile/Library/Caches/com.saurik.Cydia/* /var/log/apt/*; do [ -f \"$f\" ] && echo \"### $f\" && cat \"$f\"; done 2>&1",
        30000);
    run("crash-after",
        "ls -lat /var/mobile/Library/Logs/CrashReporter 2>&1; echo ---; "
        "for f in /var/mobile/Library/Logs/CrashReporter/*Cydia* /var/mobile/Library/Logs/CrashReporter/*cydia* "
        "/var/mobile/Library/Logs/CrashReporter/*SpringBoard*; do [ -f \"$f\" ] && echo \"### $f\" && cat \"$f\"; done 2>&1",
        60000);
    flush();
    HostLog("diag: report written to %s (%zu bytes)", Narrow(reportPath).c_str(), report.size());

    // Stay alive as a tiny command server so follow-ups need no reboot.
    // agent_cmd.txt format: "<seq>\n<command>\n". Output goes to agent_out.txt.
    const std::wstring cmdPath = JoinPathW(InstanceDirW(), L"agent_cmd.txt");
    const std::wstring outPath = JoinPathW(InstanceDirW(), L"agent_out.txt");
    std::string lastRaw;
    HostLog("diag: command loop ready (write %s)", Narrow(cmdPath).c_str());
    for (int idle = 0; idle < 7200 && !g_qemuExited.load(); ++idle) {
        Sleep(250);
        FILE* f = _wfopen(cmdPath.c_str(), L"rb");
        if (!f) continue;
        std::string raw;
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) raw.append(buf, n);
        fclose(f);
        while (!raw.empty() && (raw.back() == '\n' || raw.back() == '\r' || raw.back() == ' ')) raw.pop_back();
        if (raw.empty() || raw == lastRaw) continue;
        lastRaw = raw;
        const size_t nl = raw.find('\n');
        const std::string cmd = nl == std::string::npos ? raw : raw.substr(nl + 1);
        HostLog("diag cmd: %s", cmd.substr(0, 160).c_str());
        auto writeOut = [&](const std::string& s) {
            FILE* o = _wfopen(outPath.c_str(), L"wb");
            if (o) { fwrite(s.data(), 1, s.size(), o); fclose(o); }
        };
        const std::string hdr = "CMD: " + cmd + "\nDONE\n";
        if (cmd == "__QUIT__") {
            writeOut(hdr + "STATUS: 0\n");
            break;
        }
        std::string out;
        if (cmd.rfind("@launch ", 0) == 0) {
            AgentReply r = AgentCall("launch", cmd.substr(8), nullptr, 0, 20000);
            out = "STATUS: " + std::to_string(r.status) + "\nOUT: " + r.out + "\nERR: " + r.err + "\n";
        } else if (cmd == "@frontmost") {
            AgentReply r = AgentCall("frontmost", "", nullptr, 0, 12000);
            out = "STATUS: " + std::to_string(r.status) + "\nOUT: " + r.out + "\nERR: " + r.err + "\n";
        } else if (cmd == "@lockstatus") {
            AgentReply r = AgentCall("lockstatus", "", nullptr, 0, 12000);
            out = "STATUS: " + std::to_string(r.status) + "\nOUT: " + r.out + "\nERR: " + r.err + "\n";
        } else if (cmd == "@home") {
            if (g_api.uiButton) {
                g_api.uiButton(BTN_HOME, true);
                Sleep(150);
                g_api.uiButton(BTN_HOME, false);
            }
            out = "STATUS: 0\nOUT: home\n";
        } else if (cmd == "@ping") {
            AgentReply r = AgentCall("ping", "", nullptr, 0, 10000);
            out = "STATUS: " + std::to_string(r.status) + "\nOUT: " + r.out + "\nERR: " + r.err + "\n";
        } else {
            AgentReply r = AgentSpawn({ "/bin/sh", "-c", cmd }, 40000);
            out = "STATUS: " + std::to_string(r.status) + "\n---OUT---\n" + r.out + "\n---ERR---\n" + r.err + "\n";
        }
        writeOut(hdr + out);
        std::string brief = out.substr(0, 180);
        for (char& c : brief) if (c == '\n' || c == '\r') c = ' ';
        HostLog("diag cmd done: %s", brief.c_str());
    }
    HostLog("diag: command loop ended");
    TaskFinish(true, L"Cydia diagnostics done");
    if (g_hwnd) PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
}

static bool StartTask(const std::wstring& name, std::function<void()> fn) {
    if (TaskIsBusy()) return false;
    if (g_taskThread.joinable()) g_taskThread.join();
    {
        std::lock_guard<std::mutex> lk(g_task.mu);
        g_task.busy = true;
        g_task.done = false;
        g_task.ok = false;
        g_task.cancelRequested = false;
        g_task.name = name;
        g_task.caption = L"Запуск…";
        g_task.result.clear();
        g_task.percent = -1;
        ++g_task.version;
    }
    g_taskSeenVersion = 0;
    g_taskThread = std::thread([fn]() {
        try {
            fn();
        } catch (...) {
            TaskFinish(false, L"Внутренняя ошибка задачи");
        }
        bool stillBusy = false;
        {
            std::lock_guard<std::mutex> lk(g_task.mu);
            stillBusy = g_task.busy;
        }
        if (stillBusy) TaskFinish(false, L"Задача прервана");
    });
    if (g_hwnd) PostMessageW(g_hwnd, WM_APP_TASK, 0, 0);
    return true;
}

// Cancels a running guest task and waits for its worker thread (UI thread only).
static void StopTask() {
    TaskRequestCancel();
    if (g_taskThread.joinable()) {
        if (g_taskThread.get_id() == std::this_thread::get_id()) return;
        g_taskThread.join();
    }
}

static void OnIpaChosen(const std::wstring& path) {
    if (g_view != VIEW_DEVICE) return;
    if (!DeviceReadyForTask()) {
        HostLog("ipa: device is not ready");
        TaskNote(false, L"Устройство ещё не готово");
        return;
    }
    std::wstring lower = LowerW(path);
    if (lower.size() < 4 || lower.substr(lower.size() - 4) != L".ipa") {
        HostLog("ipa: not an .ipa file: %s", Narrow(path).c_str());
        TaskNote(false, L"Выбранный файл не является .ipa");
        return;
    }
    if (TaskIsBusy()) {
        HostLog("ipa: another task is already running");
        return;
    }
    if (StartTask(L"Установка IPA", [path]() { IpaInstallWorker(path); })) {
        HostLog("ipa: started for %s", Narrow(path).c_str());
    }
}

static void ChooseIpaAndInstall() {
    if (g_view != VIEW_DEVICE) return;
    if (TaskIsBusy()) {
        HostLog("ipa: another task is already running");
        return;
    }
    if (!DeviceReadyForTask()) {
        HostLog("ipa: device is not ready");
        TaskNote(false, L"Устройство ещё не готово");
        return;
    }
    // The modal file dialog runs its own message loop: drop the button capture first.
    g_pressed = false;
    if (GetCapture() == g_hwnd) ReleaseCapture();
    std::vector<wchar_t> buf(32768, 0);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = L"Приложения iPhone (*.ipa)\0*.ipa\0Все файлы (*.*)\0*.*\0";
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = (DWORD)buf.size();
    ofn.lpstrTitle = L"Выберите .ipa для установки";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) OnIpaChosen(std::wstring(buf.data()));
}

static void ConfirmAndStartJailbreak() {
    if (g_view != VIEW_DEVICE) return;
    if (!DeviceReadyForTask()) {
        HostLog("jailbreak: device is not ready");
        TaskNote(false, L"Устройство ещё не готово");
        return;
    }
    if (TaskIsBusy()) {
        HostLog("jailbreak: another task is already running");
        return;
    }
    // The message box runs its own message loop: drop the button capture first.
    g_pressed = false;
    if (GetCapture() == g_hwnd) ReleaseCapture();
    if (MessageBoxW(g_hwnd,
                    L"Установить Cydia и afc2 в образ устройства?\n\nБудут добавлены системные файлы внутри эмулятора (перемонтирование корня в rw,suid, установка Cydia, перезапуск SpringBoard).",
                    L"KnightForge — джейлбрейк", MB_ICONQUESTION | MB_YESNO) != IDYES) {
        return;
    }
    if (StartTask(L"Джейлбрейк Cydia", []() { JailbreakWorker(); })) HostLog("jailbreak: started");
}

// ---------------------------------------------------------------------------
// Companion phone (KnightForge Remote APK): LAN discovery, code pairing and
// live screen streaming.
//
//   phone -> UDP broadcast :47610  "KF1 DISCOVER <code>\n"   (every ~1.2 s)
//   PC -> phone unicast UDP        "KF1 HOST 47611\n"
//   phone -> PC TCP :47611         "KF1 HELLO <code> <name>\n"
//   PC -> phone TCP                "KF1 OK\n" | "KF1 ERR\n" | "KF1 BUSY\n"
//   PC -> phone TCP                4-byte BE length (1 + payload), 1-byte type,
//                                    payload; type 1 = JPEG frame, type 2 = heartbeat
//   phone -> PC TCP                "KF1 T <phase> <x> <y>\n" | "KF1 HOME\n"
// ---------------------------------------------------------------------------

static const int kRemoteUdpPort = 47610;
static const int kRemoteTcpPort = 47611;
static const WPARAM kRemoteMsgTouchBase = 100; // + phase (0/1/2), lParam = x<<16 | y
static const WPARAM kRemoteMsgHome = 200;

struct RemotePhone {
    SOCKET sock = INVALID_SOCKET;
    std::string code, name, ip;
    std::chrono::steady_clock::time_point since = std::chrono::steady_clock::now();
    int decision = 0; // 0 = waiting, 1 = accepted, -1 = rejected
};

static std::atomic<bool> g_remoteStop{ false };
static std::atomic<int> g_remoteConnCount{ 0 };
static bool g_remoteInit = false;
static std::thread g_remoteNetThread;
static std::thread g_remoteSendThread;
static SOCKET g_remoteListen = INVALID_SOCKET;
static SOCKET g_remoteUdp = INVALID_SOCKET;
static std::mutex g_remoteMu;
static std::condition_variable g_remoteCv;
static std::vector<std::shared_ptr<RemotePhone>> g_remotePending;
static std::shared_ptr<RemotePhone> g_remoteActive; // paired phone currently streaming
static bool g_remoteAccepting = false;
static std::string g_remoteWantedCode;              // code entered on the PC, waiting for that phone
static std::wstring g_remoteStatus = L"Телефон не подключён · запустите APK и введите код с экрана";
static unsigned g_remoteVersion = 0;
static bool g_remoteStreaming = false;              // device view is active
static HWND g_codeEdit = nullptr;
static WNDPROC g_codeEditOldProc = nullptr;
static HFONT g_codeEditFont = nullptr;
static int g_codeEditFontPx = -1;

struct RemoteView {
    bool paired = false;
    bool waiting = false;
    std::wstring status;
    std::wstring device;
    unsigned version = 0;
};

static RemoteView GetRemoteView() {
    std::lock_guard<std::mutex> lk(g_remoteMu);
    RemoteView v;
    v.paired = g_remoteActive != nullptr;
    v.waiting = v.paired || !g_remoteWantedCode.empty();
    v.status = g_remoteStatus;
    if (g_remoteActive) v.device = Widen(g_remoteActive->name);
    v.version = g_remoteVersion;
    return v;
}

// Must be called with g_remoteMu held.
static void RemoteNotifyLocked(const std::wstring& status) {
    if (g_remoteStatus != status) {
        g_remoteStatus = status;
        ++g_remoteVersion;
    }
    if (g_hwnd) PostMessageW(g_hwnd, WM_APP_REMOTE, 0, 0);
}

static bool RemoteIsPaired() {
    std::lock_guard<std::mutex> lk(g_remoteMu);
    return g_remoteActive != nullptr;
}

static bool RemoteSendAll(SOCKET s, const char* data, size_t n) {
    size_t off = 0;
    while (off < n) {
        int chunk = (int)std::min<size_t>(n - off, 1u << 20);
        int r = send(s, data + off, chunk, 0);
        if (r <= 0) return false;
        off += (size_t)r;
    }
    return true;
}

static std::wstring PrettyPairCode(const std::string& code) {
    std::wstring w = Widen(code);
    if (w.size() == 6) return w.substr(0, 3) + L" " + w.substr(3);
    return w;
}

static void RemoteDropPhone(const std::shared_ptr<RemotePhone>& p) {
    if (p && p->sock != INVALID_SOCKET) shutdown(p->sock, SD_BOTH);
}

static void RemoteConnThread(SOCKET s, std::string ip) {
    struct ConnGuard { ~ConnGuard() { g_remoteConnCount.fetch_sub(1); } } connGuard;

    DWORD tmo = 500;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tmo, sizeof(tmo));
    DWORD sndTmo = 2500;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&sndTmo, sizeof(sndTmo));

    // 1) Handshake line: "KF1 HELLO <code> <name>".
    std::string acc, hello;
    bool gotHello = false;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(8000);
    while (!g_remoteStop.load() && std::chrono::steady_clock::now() < deadline) {
        size_t nl = acc.find('\n');
        if (nl != std::string::npos) {
            hello = acc.substr(0, nl);
            if (!hello.empty() && hello.back() == '\r') hello.pop_back();
            gotHello = true;
            break;
        }
        if (acc.size() > 4096) break;
        char buf[512];
        int n = recv(s, buf, sizeof(buf), 0);
        if (n == 0) break;
        if (n < 0) {
            int e = WSAGetLastError();
            if (e == WSAETIMEDOUT || e == WSAEWOULDBLOCK) continue;
            break;
        }
        acc.append(buf, (size_t)n);
    }
    auto reject = [&](const char* reply) {
        if (reply) RemoteSendAll(s, reply, strlen(reply));
        closesocket(s);
    };
    if (!gotHello) { closesocket(s); return; }
    if (hello.rfind("KF1 HELLO ", 0) != 0) { reject("KF1 ERR\n"); return; }
    std::string rest = hello.substr(10);
    size_t sp = rest.find(' ');
    std::string code = rest.substr(0, sp);
    std::string name = (sp == std::string::npos) ? "Android" : rest.substr(sp + 1);
    bool codeOk = (code.size() == 6) && std::all_of(code.begin(), code.end(), [](char c) { return c >= '0' && c <= '9'; });
    if (!codeOk) { reject("KF1 ERR\n"); return; }
    // Keep the device name printable and short (it is shown in the PC UI/log).
    std::string clean;
    for (char c : name) {
        if (c >= 32 && c < 127) clean.push_back(c);
        if (clean.size() >= 40) break;
    }
    if (clean.empty()) clean = "Android";
    name = clean;
    HostLog("remote: HELLO from %s (%s) code=%s", ip.c_str(), name.c_str(), code.c_str());

    auto self = std::make_shared<RemotePhone>();
    self->sock = s; self->code = code; self->name = name; self->ip = ip;

    {
        std::unique_lock<std::mutex> lk(g_remoteMu);
        if (g_remoteStop.load()) { lk.unlock(); closesocket(s); return; }
        if (g_remoteActive || g_remoteAccepting) {
            lk.unlock();
            reject("KF1 BUSY\n");
            return;
        }
        if (!g_remoteWantedCode.empty() && g_remoteWantedCode == code) {
            // The PC user already entered this code: accept right away.
            self->decision = 1;
            g_remoteAccepting = true;
            g_remoteWantedCode.clear();
            RemoteNotifyLocked(L"Подключение телефона " + Widen(name) + L"…");
        } else {
            auto now = std::chrono::steady_clock::now();
            for (auto it = g_remotePending.begin(); it != g_remotePending.end();) {
                if ((*it)->decision != 0 || now - (*it)->since > std::chrono::seconds(12)) {
                    if ((*it)->decision == 0) (*it)->decision = -1;
                    it = g_remotePending.erase(it);
                } else {
                    ++it;
                }
            }
            g_remotePending.push_back(self);
            RemoteNotifyLocked(L"Телефон в сети: " + Widen(name) + L" (" + Widen(ip) +
                               L"). Введите код с экрана.");
        }
        // Wait for the PC user to accept this phone, the phone hanging up, or shutdown.
        for (;;) {
            if (g_remoteCv.wait_for(lk, std::chrono::milliseconds(250),
                                    [&] { return self->decision != 0 || g_remoteStop.load(); })) {
                break;
            }
            fd_set rf;
            FD_ZERO(&rf);
            FD_SET(s, &rf);
            timeval tv{ 0, 0 };
            if (select(0, &rf, nullptr, nullptr, &tv) > 0) {
                char peek = 0;
                int pr = recv(s, &peek, 1, MSG_PEEK);
                if (pr <= 0) { self->decision = -1; break; }
            }
        }
    }
    // Leave the pending list; notify the phone before the stream starts so
    // "KF1 OK\n" is guaranteed to be the first bytes it reads.
    {
        std::lock_guard<std::mutex> lk(g_remoteMu);
        g_remotePending.erase(std::remove(g_remotePending.begin(), g_remotePending.end(), self), g_remotePending.end());
    }
    if (self->decision != 1 || g_remoteStop.load()) {
        {
            std::lock_guard<std::mutex> lk(g_remoteMu);
            if (g_remotePending.empty() && g_remoteWantedCode.empty() && !g_remoteActive && !g_remoteAccepting)
                RemoteNotifyLocked(L"Телефон не подключён · запустите APK и введите код с экрана");
        }
        reject(self->decision == -1 && g_remoteStop.load() ? nullptr : "KF1 ERR\n");
        return;
    }
    if (!RemoteSendAll(s, "KF1 OK\n", 7)) {
        std::lock_guard<std::mutex> lk(g_remoteMu);
        g_remoteAccepting = false;
        RemoteNotifyLocked(L"Не удалось подтвердить подключение телефона");
        g_remoteCv.notify_all();
        closesocket(s);
        return;
    }
    {
        std::lock_guard<std::mutex> lk(g_remoteMu);
        g_remoteAccepting = false;
        if (g_remoteStop.load()) {
            g_remoteCv.notify_all();
            // fall through to close below
        } else {
            g_remoteActive = self;
            RemoteNotifyLocked(L"Телефон подключён: " + Widen(name) + L" (" + Widen(ip) + L")");
        }
        g_remoteCv.notify_all();
    }
    if (g_remoteStop.load()) { closesocket(s); return; }
    HostLog("remote: paired with %s (%s)", name.c_str(), ip.c_str());

    // 2) Input lines from the phone.
    std::string rbuf;
    while (!g_remoteStop.load()) {
        size_t nl = rbuf.find('\n');
        if (nl != std::string::npos) {
            std::string ln = rbuf.substr(0, nl);
            rbuf.erase(0, nl + 1);
            if (!ln.empty() && ln.back() == '\r') ln.pop_back();
            if (ln.rfind("KF1 T ", 0) == 0) {
                int phase = -1;
                double x = 0.0, y = 0.0;
                if (sscanf(ln.c_str() + 6, "%d %lf %lf", &phase, &x, &y) == 3 && phase >= 0 && phase <= 2) {
                    int xq = (int)lround(std::max(0.0, std::min(1.0, x)) * 65535.0);
                    int yq = (int)lround(std::max(0.0, std::min(1.0, y)) * 65535.0);
                    if (g_hwnd) PostMessageW(g_hwnd, WM_APP_REMOTE, kRemoteMsgTouchBase + (WPARAM)phase,
                                             (LPARAM)(((xq & 0xFFFF) << 16) | (yq & 0xFFFF)));
                }
            } else if (ln.rfind("KF1 HOME", 0) == 0) {
                if (g_hwnd) PostMessageW(g_hwnd, WM_APP_REMOTE, kRemoteMsgHome, 0);
            }
            continue;
        }
        if (rbuf.size() > 65536) rbuf.clear();
        char buf[1024];
        int n = recv(s, buf, sizeof(buf), 0);
        if (n == 0) break;
        if (n < 0) {
            int e = WSAGetLastError();
            if (e == WSAETIMEDOUT || e == WSAEWOULDBLOCK) {
                std::lock_guard<std::mutex> lk(g_remoteMu);
                if (g_remoteActive != self) break;
                continue;
            }
            break;
        }
        rbuf.append(buf, (size_t)n);
    }
    {
        std::lock_guard<std::mutex> lk(g_remoteMu);
        if (g_remoteActive == self) {
            g_remoteActive.reset();
            RemoteNotifyLocked(L"Телефон отключён · запустите APK и введите код с экрана");
            g_remoteCv.notify_all();
        }
    }
    closesocket(s);
    HostLog("remote: connection closed (%s)", ip.c_str());
}

static void RemoteNetThread() {
    while (!g_remoteStop.load()) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(g_remoteUdp, &rd);
        FD_SET(g_remoteListen, &rd);
        timeval tv{ 0, 150 * 1000 };
        int n = select(0, &rd, nullptr, nullptr, &tv);
        if (n <= 0) continue;
        if (FD_ISSET(g_remoteUdp, &rd)) {
            char buf[512];
            sockaddr_storage from{};
            int fl = sizeof(from);
            int r = recvfrom(g_remoteUdp, buf, (int)sizeof(buf) - 1, 0, (sockaddr*)&from, &fl);
            if (r > 0) {
                std::string msg(buf, (size_t)r);
                if (msg.rfind("KF1 DISCOVER", 0) == 0) {
                    const char* reply = "KF1 HOST 47611\n";
                    sendto(g_remoteUdp, reply, (int)strlen(reply), 0, (sockaddr*)&from, fl);
                }
            }
        }
        if (FD_ISSET(g_remoteListen, &rd)) {
            sockaddr_storage from{};
            int fl = sizeof(from);
            SOCKET c = accept(g_remoteListen, (sockaddr*)&from, &fl);
            if (c != INVALID_SOCKET) {
                char ip[64] = "?";
                if (from.ss_family == AF_INET)
                    inet_ntop(AF_INET, &((sockaddr_in*)&from)->sin_addr, ip, sizeof(ip));
                g_remoteConnCount.fetch_add(1);
                try {
                    std::thread(RemoteConnThread, c, std::string(ip)).detach();
                } catch (...) {
                    g_remoteConnCount.fetch_sub(1);
                    closesocket(c);
                }
            }
        }
    }
}

static int GetEncoderClsid(const WCHAR* format, CLSID* clsid) {
    UINT num = 0, size = 0;
    Gdiplus::GetImageEncodersSize(&num, &size);
    if (size == 0 || num == 0) return -1;
    std::vector<uint8_t> buf(size);
    auto* info = (Gdiplus::ImageCodecInfo*)buf.data();
    if (Gdiplus::GetImageEncoders(num, size, info) != Gdiplus::Ok) return -1;
    for (UINT i = 0; i < num; ++i) {
        if (wcscmp(info[i].MimeType, format) == 0) {
            *clsid = info[i].Clsid;
            return (int)i;
        }
    }
    return -1;
}

// Encodes a 640x1136 BGRA top-down frame into a baseline JPEG for the phone.
// GDI+ reads the BGRA bytes in place as 32bppRGB (B,G,R,x): no extra bitmap
// allocation and no per-pixel 24-bit conversion copy on every streamed frame.
static bool EncodeFrameJpeg(const std::vector<uint8_t>& frame, int w, int h, std::string& out) {
    out.clear();
    if (w <= 0 || h <= 0 || frame.size() < (size_t)w * (size_t)h * 4) return false;
    static CLSID jpegClsid{};
    static bool haveClsid = false;
    if (!haveClsid) {
        haveClsid = GetEncoderClsid(L"image/jpeg", &jpegClsid) >= 0;
        if (!haveClsid) return false;
    }
    Gdiplus::Bitmap bmp(w, h, w * 4, PixelFormat32bppRGB, const_cast<BYTE*>(frame.data()));
    if (bmp.GetLastStatus() != Gdiplus::Ok) return false;

    IStream* stream = nullptr;
    if (CreateStreamOnHGlobal(nullptr, TRUE, &stream) != S_OK || !stream) return false;
    ULONG quality = 60;
    Gdiplus::EncoderParameters params{};
    params.Count = 1;
    params.Parameter[0].Guid = Gdiplus::EncoderQuality;
    params.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
    params.Parameter[0].NumberOfValues = 1;
    params.Parameter[0].Value = &quality;
    Gdiplus::Status st = bmp.Save(stream, &jpegClsid, &params);
    if (st == Gdiplus::Ok) {
        STATSTG stat{};
        if (SUCCEEDED(stream->Stat(&stat, STATFLAG_NONAME)) && stat.cbSize.QuadPart > 0) {
            HGLOBAL hg = nullptr;
            if (SUCCEEDED(GetHGlobalFromStream(stream, &hg)) && hg) {
                void* p = GlobalLock(hg);
                if (p) {
                    out.assign((const char*)p, (size_t)stat.cbSize.QuadPart);
                    GlobalUnlock(hg);
                }
            }
        }
    }
    stream->Release();
    return !out.empty();
}

static void RemoteSendThread() {
    uint64_t lastSerial = 0;
    const RemotePhone* lastPhone = nullptr;
    auto lastAttempt = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    auto lastPacket = std::chrono::steady_clock::now() - std::chrono::seconds(10);
    while (!g_remoteStop.load()) {
        std::shared_ptr<RemotePhone> phone;
        bool streaming = false;
        {
            std::unique_lock<std::mutex> lk(g_remoteMu);
            if (!g_remoteActive) {
                // Idle: sleep until a phone is paired (or shutdown).
                g_remoteCv.wait_for(lk, std::chrono::milliseconds(100), [] {
                    return g_remoteStop.load() || g_remoteActive != nullptr;
                });
            } else {
                // Paired: pace the stream instead of spinning on the predicate.
                lk.unlock();
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                lk.lock();
            }
            phone = g_remoteActive;
            streaming = g_remoteStreaming;
        }
        if (!phone) { lastSerial = 0; lastPhone = nullptr; continue; }
        if (phone.get() != lastPhone) { lastPhone = phone.get(); lastSerial = 0; }
        auto now = std::chrono::steady_clock::now();
        bool sent = false;

        if (streaming && now - lastAttempt >= std::chrono::milliseconds(90)) {
            std::vector<uint8_t> frame;
            int w = 0, h = 0;
            uint64_t serial = 0;
            {
                std::lock_guard<std::mutex> lk(g_frameMu);
                if (g_frameLit.load() && g_frameW > 0 && g_frameH > 0 && g_lastSerial != lastSerial) {
                    frame = g_frame;
                    w = g_frameW; h = g_frameH; serial = g_lastSerial;
                }
            }
            if (!frame.empty()) {
                lastAttempt = now;
                std::string jpg;
                if (EncodeFrameJpeg(frame, w, h, jpg)) {
                    uint32_t len = (uint32_t)jpg.size() + 1; // payload + type byte
                    char hdr[5];
                    hdr[0] = (char)((len >> 24) & 0xFF);
                    hdr[1] = (char)((len >> 16) & 0xFF);
                    hdr[2] = (char)((len >> 8) & 0xFF);
                    hdr[3] = (char)(len & 0xFF);
                    hdr[4] = 1; // JPEG frame
                    if (RemoteSendAll(phone->sock, hdr, 5) && RemoteSendAll(phone->sock, jpg.data(), jpg.size())) {
                        lastSerial = serial;
                        lastPacket = std::chrono::steady_clock::now();
                        sent = true;
                    } else {
                        HostLog("remote: frame send failed, dropping phone");
                        RemoteDropPhone(phone);
                    }
                }
            }
        }
        if (!sent && now - lastPacket >= std::chrono::milliseconds(1800)) {
            char hb[5] = { 0, 0, 0, 2, 2 }; // len=2 (type byte + 1 payload byte), type=heartbeat
            if (RemoteSendAll(phone->sock, hb, 5)) {
                char pad = 0;
                if (!RemoteSendAll(phone->sock, &pad, 1)) { RemoteDropPhone(phone); }
                else lastPacket = std::chrono::steady_clock::now();
            } else {
                HostLog("remote: heartbeat failed, dropping phone");
                RemoteDropPhone(phone);
            }
        }
    }
}

static void RemoteSetStreaming(bool on) {
    {
        std::lock_guard<std::mutex> lk(g_remoteMu);
        g_remoteStreaming = on;
    }
    g_remoteCv.notify_all();
}

static void RemotePresetCode(const std::string& code) {
    if (code.size() != 6) return;
    std::lock_guard<std::mutex> lk(g_remoteMu);
    g_remoteWantedCode = code;
    g_remoteStatus = L"Ожидание телефона с кодом " + PrettyPairCode(code) + L"…";
    ++g_remoteVersion;
}

static std::string RemoteCodeToCarry() {
    std::lock_guard<std::mutex> lk(g_remoteMu);
    if (g_remoteActive) return g_remoteActive->code;
    return g_remoteWantedCode;
}

static bool RemoteStart() {
    if (g_remoteInit) return true;
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        HostLog("remote: WSAStartup failed");
        return false;
    }
    g_remoteListen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    g_remoteUdp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_remoteListen == INVALID_SOCKET || g_remoteUdp == INVALID_SOCKET) {
        HostLog("remote: socket() failed: %d", WSAGetLastError());
        if (g_remoteListen != INVALID_SOCKET) closesocket(g_remoteListen);
        if (g_remoteUdp != INVALID_SOCKET) closesocket(g_remoteUdp);
        g_remoteListen = g_remoteUdp = INVALID_SOCKET;
        WSACleanup();
        return false;
    }
    BOOL yes = TRUE;
    // No SO_REUSEADDR on Windows: it would let a second instance hijack the
    // ports of a running one. Binding must fail instead so only one host serves.
    setsockopt(g_remoteUdp, SOL_SOCKET, SO_BROADCAST, (const char*)&yes, sizeof(yes));

    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((u_short)kRemoteTcpPort);
    if (bind(g_remoteListen, (sockaddr*)&a, sizeof(a)) != 0 || listen(g_remoteListen, 8) != 0) {
        HostLog("remote: TCP bind/listen on :%d failed: %d", kRemoteTcpPort, WSAGetLastError());
        closesocket(g_remoteListen); closesocket(g_remoteUdp);
        g_remoteListen = g_remoteUdp = INVALID_SOCKET;
        WSACleanup();
        return false;
    }
    sockaddr_in u{};
    u.sin_family = AF_INET;
    u.sin_addr.s_addr = htonl(INADDR_ANY);
    u.sin_port = htons((u_short)kRemoteUdpPort);
    if (bind(g_remoteUdp, (sockaddr*)&u, sizeof(u)) != 0) {
        HostLog("remote: UDP bind on :%d failed: %d", kRemoteUdpPort, WSAGetLastError());
        closesocket(g_remoteListen); closesocket(g_remoteUdp);
        g_remoteListen = g_remoteUdp = INVALID_SOCKET;
        WSACleanup();
        return false;
    }
    u_long nb = 1;
    ioctlsocket(g_remoteListen, FIONBIO, &nb);

    g_remoteInit = true;
    g_remoteStop.store(false);
    g_remoteSendThread = std::thread(RemoteSendThread);
    g_remoteNetThread = std::thread(RemoteNetThread);
    HostLog("remote: companion server listening on TCP %d, UDP discovery %d", kRemoteTcpPort, kRemoteUdpPort);
    return true;
}

static void RemoteStop() {
    if (!g_remoteInit) return;
    g_remoteStop.store(true);
    {
        std::lock_guard<std::mutex> lk(g_remoteMu);
        for (auto& p : g_remotePending) {
            if (p->decision == 0) p->decision = -1;
        }
        if (g_remoteActive) shutdown(g_remoteActive->sock, SD_BOTH);
    }
    g_remoteCv.notify_all();
    if (g_remoteNetThread.joinable()) g_remoteNetThread.join();
    if (g_remoteSendThread.joinable()) g_remoteSendThread.join();
    for (int i = 0; i < 80 && g_remoteConnCount.load() > 0; ++i) Sleep(25);
    if (g_remoteUdp != INVALID_SOCKET) { closesocket(g_remoteUdp); g_remoteUdp = INVALID_SOCKET; }
    if (g_remoteListen != INVALID_SOCKET) { closesocket(g_remoteListen); g_remoteListen = INVALID_SOCKET; }
    WSACleanup();
    g_remoteInit = false;
}

// "Подключить" in the launcher: accept the pending phone whose code matches,
// or wait for a phone with the entered code to show up.
static void RemoteConnectClicked() {
    if (g_codeEdit) {
        wchar_t buf[32] = {};
        GetWindowTextW(g_codeEdit, buf, 32);
        std::string digits;
        for (const wchar_t* p = buf; *p && digits.size() < 6; ++p) {
            if (*p >= L'0' && *p <= L'9') digits.push_back((char)*p);
        }
        if (digits.size() != 6) {
            std::lock_guard<std::mutex> lk(g_remoteMu);
            RemoteNotifyLocked(L"Введите 6 цифр кода с экрана телефона");
            return;
        }
        HostLog("remote: PC entered code %s", digits.c_str());
        std::lock_guard<std::mutex> lk(g_remoteMu);
        std::shared_ptr<RemotePhone> match;
        if (!g_remoteActive && !g_remoteAccepting) {
            for (auto& p : g_remotePending) {
                if (p->decision == 0 && p->code == digits) { match = p; break; }
            }
        }
        if (match) {
            for (auto& p : g_remotePending) {
                if (p != match && p->decision == 0) p->decision = -1;
            }
            match->decision = 1;
            g_remoteAccepting = true;
            g_remoteWantedCode.clear();
            RemoteNotifyLocked(L"Подключение телефона…");
        } else if (g_remoteActive || g_remoteAccepting) {
            RemoteNotifyLocked(L"Телефон уже подключён · закройте приложение на телефоне, чтобы переподключить");
        } else {
            for (auto& p : g_remotePending) {
                if (p->decision == 0) p->decision = -1;
            }
            g_remoteWantedCode = digits;
            RemoteNotifyLocked(L"Ожидание телефона с кодом " + PrettyPairCode(digits) + L"…");
        }
        g_remoteCv.notify_all();
    }
}

static void RemoteShowApkSaveDialog() {
    const std::wstring src = JoinPathW(AssetsDirW(), L"KnightForgeRemote.apk");
    if (!FileExistsW(src)) {
        HostLog("apk: asset missing: %s", Narrow(src).c_str());
        MessageBoxW(g_hwnd, L"Файл KnightForgeRemote.apk не найден рядом с программой (run\\assets).",
                    L"KnightForge Remote", MB_ICONERROR | MB_OK);
        return;
    }
    // The Save dialog runs its own message loop: drop the button capture first.
    g_pressed = false;
    if (GetCapture() == g_hwnd) ReleaseCapture();
    std::vector<wchar_t> buf(32768, 0);
    wcscpy_s(buf.data(), buf.size(), L"KnightForgeRemote.apk");
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = L"Android-приложение (*.apk)\0*.apk\0Все файлы (*.*)\0*.*\0";
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = (DWORD)buf.size();
    ofn.lpstrTitle = L"Сохранить APK для Android-телефона";
    ofn.lpstrDefExt = L"apk";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&ofn)) return;
    std::wstring dst = buf.data();
    if (CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
        HostLog("apk: saved to %s", Narrow(dst).c_str());
        std::wstring msg = L"APK сохранён:\n" + dst +
            L"\n\nСкопируйте файл на Android-телефон в той же Wi-Fi сети, установите его "
            L"(разрешите установку из неизвестных источников) и откройте приложение — "
            L"на экране появится код для подключения к эмулятору.";
        MessageBoxW(g_hwnd, msg.c_str(), L"KnightForge Remote", MB_ICONINFORMATION | MB_OK);
    } else {
        HostLog("apk: copy failed to %s (err %lu)", Narrow(dst).c_str(), GetLastError());
        MessageBoxW(g_hwnd, L"Не удалось сохранить APK в выбранную папку.", L"KnightForge Remote",
                    MB_ICONERROR | MB_OK);
    }
}

static LRESULT CALLBACK CodeEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_KEYDOWN && wParam == VK_RETURN) {
        RemoteConnectClicked();
        return 0;
    }
    return CallWindowProcW(g_codeEditOldProc, hwnd, msg, wParam, lParam);
}

// Keeps the small code-entry EDIT child window aligned with the launcher layout.
static void SyncCodeEdit() {
    if (!g_codeEdit) return;
    if (g_view != VIEW_LAUNCH) {
        if (IsWindowVisible(g_codeEdit)) ShowWindow(g_codeEdit, SW_HIDE);
        return;
    }
    RECT rc = ToPx(g_layout.codeEdit, g_scale);
    int px = std::max(10, (int)lroundf(17.0f * g_scale));
    if (px != g_codeEditFontPx) {
        if (g_codeEditFont) DeleteObject(g_codeEditFont);
        g_codeEditFont = CreateFontW(-px, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                     OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                     DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        g_codeEditFontPx = px;
        if (g_codeEditFont) SendMessageW(g_codeEdit, WM_SETFONT, (WPARAM)g_codeEditFont, TRUE);
    }
    SetWindowPos(g_codeEdit, HWND_TOP, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top,
                 SWP_NOACTIVATE | (IsWindowVisible(g_codeEdit) ? 0 : SWP_SHOWWINDOW));
}

// ---------------------------------------------------------------------------
// GDI drawing (plain white, black outlines, double-buffered DIB blit)
// ---------------------------------------------------------------------------

static HFONT GetGdiFont(int logicalPx, bool bold) {
    int px = std::max(8, (int)lroundf(logicalPx * g_scale));
    int key = (px << 1) | (bold ? 1 : 0);
    auto it = g_gdiFonts.find(key);
    if (it != g_gdiFonts.end()) return it->second;
    HFONT f = CreateFontW(-px, 0, 0, 0, bold ? FW_SEMIBOLD : FW_NORMAL, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                          DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_gdiFonts[key] = f;
    return f;
}

static void DrawTextIn(HDC dc, const RECT& rc, const std::wstring& s, int logicalPx, bool bold,
                       COLORREF color, UINT flags) {
    HFONT old = (HFONT)SelectObject(dc, GetGdiFont(logicalPx, bold));
    int oldMode = SetBkMode(dc, TRANSPARENT);
    COLORREF oldCol = SetTextColor(dc, color);
    RECT r = rc;
    DrawTextW(dc, s.c_str(), (int)s.size(), &r, flags);
    SetTextColor(dc, oldCol);
    SetBkMode(dc, oldMode);
    SelectObject(dc, old);
}

// ---------------------------------------------------------------------------
// Boot splash: the KnightForge wallpaper (rendered with the iPhone's SF UI
// fonts) plus a live status caption in SF UI Text loaded from the real font.
// ---------------------------------------------------------------------------

static void DrawRoundBox(HDC dc, const RECT& r, int radiusPx, COLORREF fillCol);

static std::map<int, HFONT> g_sfFonts;
static bool g_sfInitDone = false;
static bool g_sfUsable = false;
static bool g_sfAdded = false;
static std::wstring g_sfFontPath;

static void EnsureSplashFont() {
    if (g_sfInitDone) return;
    g_sfInitDone = true;
    g_sfFontPath = JoinPathW(JoinPathW(AssetsDirW(), L"fonts"), L"SFUIText.ttf");
    if (!FileExistsW(g_sfFontPath)) {
        HostLog("splash font: missing %s (Segoe UI fallback)", Narrow(g_sfFontPath).c_str());
        return;
    }
    int added = AddFontResourceExW(g_sfFontPath.c_str(), FR_PRIVATE, nullptr);
    g_sfAdded = added > 0;
    HostLog("splash font: SF UI Text AddFontResourceEx=%d", added);
    if (!g_sfAdded) return;
    HDC dc = GetDC(nullptr);
    HFONT f = CreateFontW(-20, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                          DEFAULT_PITCH | FF_DONTCARE, L"System Font");
    if (dc && f) {
        HFONT old = (HFONT)SelectObject(dc, f);
        wchar_t face[128] = {};
        GetTextFaceW(dc, 128, face);
        SelectObject(dc, old);
        g_sfUsable = _wcsicmp(face, L"System Font") == 0;
        HostLog("splash font: selected GDI face '%s' (SF usable=%d)", Narrow(face).c_str(), (int)g_sfUsable);
    }
    if (f) DeleteObject(f);
    if (dc) ReleaseDC(nullptr, dc);
}

static HFONT GetSfFont(int logicalPx) {
    EnsureSplashFont();
    int px = std::max(8, (int)lroundf(logicalPx * g_scale));
    auto it = g_sfFonts.find(px);
    if (it != g_sfFonts.end()) return it->second;
    HFONT f = CreateFontW(-px, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                          DEFAULT_PITCH | FF_DONTCARE, g_sfUsable ? L"System Font" : L"Segoe UI");
    g_sfFonts[px] = f;
    return f;
}

static void DrawSfText(HDC dc, const RECT& rc, const std::wstring& s, int logicalPx, COLORREF color, UINT flags) {
    HFONT old = (HFONT)SelectObject(dc, GetSfFont(logicalPx));
    int oldMode = SetBkMode(dc, TRANSPARENT);
    COLORREF oldCol = SetTextColor(dc, color);
    RECT r = rc;
    DrawTextW(dc, s.c_str(), (int)s.size(), &r, flags | DT_NOPREFIX);
    SetTextColor(dc, oldCol);
    SetBkMode(dc, oldMode);
    SelectObject(dc, old);
}

// Wrapped SF text vertically centred in box (DT_VCENTER does not work with DT_WORDBREAK).
static void DrawSfTextBlock(HDC dc, const RECT& box, const std::wstring& s, int logicalPx, COLORREF color) {
    HFONT old = (HFONT)SelectObject(dc, GetSfFont(logicalPx));
    int oldMode = SetBkMode(dc, TRANSPARENT);
    COLORREF oldCol = SetTextColor(dc, color);
    RECT calc = box;
    DrawTextW(dc, s.c_str(), (int)s.size(), &calc,
              DT_CENTER | DT_WORDBREAK | DT_EDITCONTROL | DT_CALCRECT | DT_NOPREFIX);
    int h = calc.bottom - calc.top;
    int top = box.top + ((box.bottom - box.top) - h) / 2;
    RECT r{ box.left, top, box.right, top + h + 2 };
    DrawTextW(dc, s.c_str(), (int)s.size(), &r, DT_CENTER | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX);
    SetTextColor(dc, oldCol);
    SetBkMode(dc, oldMode);
    SelectObject(dc, old);
}

static HBITMAP g_splashBmp = nullptr;
static bool g_splashTried = false;

static HBITMAP GetSplashBmp() {
    if (!g_splashTried) {
        g_splashTried = true;
        std::wstring path = JoinPathW(AssetsDirW(), L"knightforge-splash.bmp");
        g_splashBmp = (HBITMAP)LoadImageW(nullptr, path.c_str(), IMAGE_BITMAP, 0, 0,
                                          LR_LOADFROMFILE | LR_CREATEDIBSECTION);
        HostLog("splash: %s %s", Narrow(path).c_str(), g_splashBmp ? "loaded" : "not found (black fallback)");
    }
    return g_splashBmp;
}

static void CleanupSplashResources() {
    for (auto& kv : g_sfFonts) if (kv.second) DeleteObject(kv.second);
    g_sfFonts.clear();
    if (g_sfAdded && !g_sfFontPath.empty()) RemoveFontResourceExW(g_sfFontPath.c_str(), FR_PRIVATE, nullptr);
    g_sfAdded = false;
    if (g_splashBmp) { DeleteObject(g_splashBmp); g_splashBmp = nullptr; }
}

// Paints the KnightForge splash (black, white Apple logo, knight + wordmark; or
// a pure black fallback) into the screen rectangle and overlays the live boot
// status / error in SF UI Text.
static void DrawBootSplash(HDC dc, const LRect& Ls, const RECT& scr) {
    const int sw = scr.right - scr.left, sh = scr.bottom - scr.top;
    HBITMAP bmp = GetSplashBmp();
    bool drewBmp = false;
    if (bmp && sw > 0 && sh > 0) {
        BITMAP bm{};
        if (GetObjectW(bmp, sizeof(bm), &bm) && bm.bmWidth > 0 && bm.bmHeight > 0) {
            HDC mem = CreateCompatibleDC(dc);
            if (mem) {
                HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
                int oldMode = SetStretchBltMode(dc, HALFTONE);
                POINT org{};
                SetBrushOrgEx(dc, 0, 0, &org);
                StretchBlt(dc, scr.left, scr.top, sw, sh, mem, 0, 0, bm.bmWidth, bm.bmHeight, SRCCOPY);
                SetStretchBltMode(dc, oldMode);
                SelectObject(mem, old);
                DeleteDC(mem);
                drewBmp = true;
            }
        }
    }
    if (!drewBmp) {
        RECT r = scr;
        FillRect(dc, &r, (HBRUSH)GetStockObject(BLACK_BRUSH));
    }

    if (!g_hostError.empty() || g_qemuExited.load()) {
        std::wstring msg;
        if (!g_hostError.empty()) {
            msg = L"Ошибка: " + g_hostError;
        } else {
            wchar_t buf[96];
            swprintf(buf, 96, L"QEMU завершился (код %ld)", (long)g_qemuExitCode);
            msg = buf;
        }
        LRect boxL{ Ls.x + Ls.w * 0.07f, Ls.y + Ls.h * 0.34f, Ls.w * 0.86f, Ls.h * 0.22f };
        RECT box = ToPx(boxL, g_scale);
        DrawRoundBox(dc, box, (int)lroundf(14.0f * g_scale), RGB(8, 8, 10));
        RECT inner = box;
        InflateRect(&inner, -(int)lroundf(14.0f * g_scale), -(int)lroundf(12.0f * g_scale));
        DrawSfTextBlock(dc, inner, msg, 13, RGB(255, 245, 240));
        return;
    }

    // Live boot caption under the KnightForge lockup (the bitmap carries the
    // black background, white Apple logo and white knight + "KnightForge").
    const std::wstring status = L"Загрузка iOS… " + FmtTime(ElapsedSec());
    LRect stL{ Ls.x + Ls.w * 0.05f, Ls.y + Ls.h * 0.86f - 14.0f, Ls.w * 0.90f, 28.0f };
    RECT st = ToPx(stL, g_scale);
    DrawSfText(dc, st, status, 15, RGB(190, 190, 192), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

static void DrawRoundBox(HDC dc, const RECT& r, int radiusPx, COLORREF fillCol) {
    HBRUSH br = CreateSolidBrush(fillCol);
    HPEN pen = CreatePen(PS_SOLID, 2, RGB(0, 0, 0));
    HBRUSH oldBrush = (HBRUSH)SelectObject(dc, br);
    HPEN oldPen = (HPEN)SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radiusPx * 2, radiusPx * 2);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(pen);
    DeleteObject(br);
}

static void DrawButton(HDC dc, const LRect& lr, const std::wstring& label, bool hover, bool pressed,
                       bool enabled = true, int fontPx = 15) {
    RECT r = ToPx(lr, g_scale);
    COLORREF fillCol = !enabled ? RGB(255, 255, 255)
                      : pressed ? RGB(212, 212, 212)
                      : hover ? RGB(238, 238, 238) : RGB(255, 255, 255);
    int radius = (int)lroundf(std::min(12.0f, lr.h * 0.5f) * g_scale);
    DrawRoundBox(dc, r, std::max(3, radius), fillCol);
    DrawTextIn(dc, r, label, fontPx, true, enabled ? RGB(0, 0, 0) : RGB(130, 130, 130),
               DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

static void DrawModelTile(HDC dc, int index, const LRect& lr) {
    const ModelInfo& m = kModels[index];
    const bool selected = (index == g_selected);
    const bool hover = (g_hover == HV_CARD0 + index);
    RECT r = ToPx(lr, g_scale);
    COLORREF fill = !m.available ? RGB(250, 250, 250)
                  : hover ? RGB(240, 240, 240) : RGB(255, 255, 255);
    int radius = (int)lroundf(18.0f * g_scale);
    DrawRoundBox(dc, r, radius, fill);

    if (selected) {
        // Extra inner outline so the chosen model is obvious even without colour.
        RECT in = r;
        InflateRect(&in, -(int)lroundf(4.0f * g_scale), -(int)lroundf(4.0f * g_scale));
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(0, 0, 0));
        HPEN oldPen = (HPEN)SelectObject(dc, pen);
        HBRUSH oldBrush = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
        RoundRect(dc, in.left, in.top, in.right, in.bottom, radius * 2 - 8, radius * 2 - 8);
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(pen);
    }

    // Phone icon, top-centered.
    HBITMAP icon = GetModelIcon(m.icon);
    const float iconH = 176.0f;
    const float iconTop = lr.y + 14.0f;
    if (icon) {
        BITMAP bm{};
        GetObjectW(icon, sizeof(bm), &bm);
        const float aspect = bm.bmHeight > 0 ? (float)bm.bmWidth / (float)bm.bmHeight : 0.4765f;
        const float iconW = iconH * aspect;
        RECT dst;
        dst.left = (LONG)lroundf((lr.x + (lr.w - iconW) * 0.5f) * g_scale);
        dst.top = (LONG)lroundf(iconTop * g_scale);
        dst.right = (LONG)lroundf((lr.x + (lr.w + iconW) * 0.5f) * g_scale);
        dst.bottom = (LONG)lroundf((iconTop + iconH) * g_scale);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP old = (HBITMAP)SelectObject(mem, icon);
        int oldMode = SetStretchBltMode(dc, HALFTONE);
        POINT org{};
        SetBrushOrgEx(dc, 0, 0, &org);
        StretchBlt(dc, dst.left, dst.top, dst.right - dst.left, dst.bottom - dst.top,
                   mem, 0, 0, bm.bmWidth, bm.bmHeight, SRCCOPY);
        SetStretchBltMode(dc, oldMode);
        SelectObject(mem, old);
        DeleteDC(mem);
    }

    RECT nameR = ToPx({ lr.x, lr.y + 204.0f, lr.w, 26.0f }, g_scale);
    DrawTextIn(dc, nameR, m.name, 16, true, m.available ? RGB(0, 0, 0) : RGB(120, 120, 120),
               DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    RECT osR = ToPx({ lr.x + 6.0f, lr.y + 230.0f, lr.w - 12.0f, 22.0f }, g_scale);
    DrawTextIn(dc, osR, m.os, 12, false, m.available ? RGB(60, 60, 60) : RGB(140, 140, 140),
               DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    RECT statusR = ToPx({ lr.x + 6.0f, lr.y + 252.0f, lr.w - 12.0f, 20.0f }, g_scale);
    DrawTextIn(dc, statusR, m.available ? L"готово" : L"скоро", 11, false,
               m.available ? RGB(0, 0, 0) : RGB(130, 130, 130),
               DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

static void DrawFrameDib(HDC dc, const RECT& dst) {
    if (g_frame.empty() || g_frameW <= 0 || g_frameH <= 0) return;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = g_frameW;
    bi.bmiHeader.biHeight = -g_frameH; // top-down, same order as QEMU's framebuffer
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    const int dw = dst.right - dst.left, dh = dst.bottom - dst.top;
    if (dw <= 0 || dh <= 0) return;
    if (dw == g_frameW && dh == g_frameH) {
        int oldMode = SetStretchBltMode(dc, COLORONCOLOR);
        StretchDIBits(dc, dst.left, dst.top, dw, dh, 0, 0, g_frameW, g_frameH,
                      g_frame.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
        SetStretchBltMode(dc, oldMode);
    } else {
        int oldMode = SetStretchBltMode(dc, HALFTONE);
        POINT org{};
        SetBrushOrgEx(dc, 0, 0, &org);
        StretchDIBits(dc, dst.left, dst.top, dw, dh, 0, 0, g_frameW, g_frameH,
                      g_frame.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
        SetStretchBltMode(dc, oldMode);
    }
}

static void DrawLaunch(HDC dc) {
    const Layout& L = g_layout;
    const int cw = (int)lroundf(L.W * g_scale), ch = (int)lroundf(L.H * g_scale);
    RECT full{ 0, 0, cw, ch };
    FillRect(dc, &full, (HBRUSH)GetStockObject(WHITE_BRUSH));

    const float titleTop = std::max(44.0f, L.H * 0.075f);
    RECT tr{ 0, (LONG)lroundf(titleTop * g_scale), cw, (LONG)lroundf((titleTop + 44.0f) * g_scale) };
    DrawTextIn(dc, tr, L"LightTouch — эмулятор iPhone", 26, true, RGB(0, 0, 0),
               DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    tr = { 0, (LONG)lroundf((titleTop + 42.0f) * g_scale), cw, (LONG)lroundf((titleTop + 72.0f) * g_scale) };
    DrawTextIn(dc, tr, L"Выберите модель и нажмите «Запустить»", 13, false, RGB(60, 60, 60),
               DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    // Model tiles with phone icons (only iPhone 5 for now).
    for (int i = 0; i < kModelCount; ++i) DrawModelTile(dc, i, L.tiles[i]);

    const int sel = std::max(0, std::min(g_selected, kModelCount - 1));
    const bool canLaunch = kModels[sel].available && g_devicePrepared && g_hasQemuDll;
    DrawButton(dc, L.launchBtn, L"Запустить", g_hover == HV_LAUNCH, g_pressed && g_hover == HV_LAUNCH,
               canLaunch, 17);
    DrawButton(dc, L.exitBtn, L"Выход", g_hover == HV_EXIT, g_pressed && g_hover == HV_EXIT, true, 14);

    std::wstring info;
    if (canLaunch) info = L"Устройство готово: NAND, kboot.bin и qemu-arm.dll на месте.";
    else if (!g_prepareError.empty()) info = g_prepareError;
    else if (!kModels[sel].available) info = L"Эта модель пока недоступна.";
    else info = L"Устройство не подготовлено.";
    const float infoTop = L.exitBtn.y + L.exitBtn.h + 10.0f;
    const float statusTop = L.pairStatus.y;
    if (statusTop > infoTop + 8.0f) {
        tr = { (LONG)lroundf(20.0f * g_scale), (LONG)lroundf(infoTop * g_scale),
               cw - (LONG)lroundf(40.0f * g_scale), (LONG)lroundf((statusTop - 4.0f) * g_scale) };
        DrawTextIn(dc, tr, info, 12, false, RGB(70, 70, 70), DT_CENTER | DT_WORDBREAK | DT_EDITCONTROL);
    }

    // Companion phone controls: status, code entry, "Подключить", "Скачать APK".
    const RemoteView rv = GetRemoteView();
    tr = ToPx(L.pairStatus, g_scale);
    DrawTextIn(dc, tr, rv.status, 12, rv.paired, rv.paired ? RGB(0, 0, 0) : RGB(85, 85, 85),
               DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    RECT lbl = ToPx({ L.codeEdit.x - 104.0f, L.codeEdit.y, 98.0f, L.codeEdit.h }, g_scale);
    DrawTextIn(dc, lbl, L"Код телефона:", 12, false, RGB(0, 0, 0),
               DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    DrawButton(dc, L.connectBtn, L"Подключить", g_hover == HV_CONNECT, g_pressed && g_hover == HV_CONNECT, true, 14);
    DrawButton(dc, L.apkBtn, L"Скачать APK", g_hover == HV_APK, g_pressed && g_hover == HV_APK, true, 15);

    tr = { (LONG)lroundf(16.0f * g_scale), ch - (LONG)lroundf(56.0f * g_scale),
           cw - (LONG)lroundf(32.0f * g_scale), ch - (LONG)lroundf(12.0f * g_scale) };
    DrawTextIn(dc, tr, L"Мышь — касание экрана · H — кнопка «Домой» · F12 — скриншот", 12, false,
               RGB(80, 80, 80), DT_CENTER | DT_WORDBREAK | DT_EDITCONTROL);
}

static void DrawDevice(HDC dc) {
    const Layout& L = g_layout;
    const int cw = (int)lroundf(L.W * g_scale), ch = (int)lroundf(L.H * g_scale);
    RECT full{ 0, 0, cw, ch };
    FillRect(dc, &full, (HBRUSH)GetStockObject(WHITE_BRUSH));

    // Top bar: buttons with black outline + status on the right.
    DrawButton(dc, L.backBtn, L"‹ Модели", g_hover == HV_BACK, g_pressed && g_hover == HV_BACK, true, 13);
    DrawButton(dc, L.homeBtn, L"Домой", g_hover == HV_HOME, g_pressed && g_hover == HV_HOME, true, 13);

    const std::wstring status = GetStatusText();
    RECT sr = ToPx(L.topBar, g_scale);
    RECT textRc{ sr.left + (LONG)lroundf(284.0f * g_scale), sr.top, sr.right - (LONG)lroundf(12.0f * g_scale), sr.bottom };
    DrawTextIn(dc, textRc, status, 13, false, RGB(0, 0, 0),
               DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    RECT sep{ 0, sr.bottom - std::max(1, (int)lroundf(g_scale)), cw, sr.bottom };
    FillRect(dc, &sep, (HBRUSH)GetStockObject(BLACK_BRUSH));

    // Action bar: live guest tasks (install an .ipa, jailbreak with Cydia + afc2).
    const TaskView tv = GetTaskView();
    const bool ready = DeviceReadyForTask();
    const bool canAct = ready && !tv.busy;
    DrawButton(dc, L.ipaBtn, L"Установить IPA", g_hover == HV_IPA, g_pressed && g_hover == HV_IPA, canAct, 13);
    DrawButton(dc, L.jbBtn, L"Джейлбрейк (Cydia)", g_hover == HV_JB, g_pressed && g_hover == HV_JB, canAct, 13);

    std::wstring taskMsg;
    COLORREF taskCol = RGB(0, 0, 0);
    bool showBar = false;
    if (tv.busy) {
        taskMsg = tv.caption;
        if (tv.percent >= 0) {
            taskMsg += L"  " + std::to_wstring(tv.percent) + L"%";
            showBar = true;
        }
    } else if (tv.done && !tv.result.empty()) {
        taskMsg = tv.result;
        taskCol = tv.ok ? RGB(0, 0, 0) : RGB(165, 0, 0);
    }
    if (!taskMsg.empty()) {
        RECT tr = ToPx(L.taskText, g_scale);
        RECT txt = tr;
        if (showBar) txt.bottom = tr.bottom - (LONG)lroundf(9.0f * g_scale);
        DrawTextIn(dc, txt, taskMsg, 11, false, taskCol,
                   DT_LEFT | DT_TOP | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX);
        if (showBar) {
            RECT outer{ tr.left, tr.bottom - (LONG)lroundf(6.0f * g_scale),
                        tr.right, tr.bottom - (LONG)lroundf(2.0f * g_scale) };
            HPEN pen = CreatePen(PS_SOLID, 1, RGB(0, 0, 0));
            HPEN oldPen = (HPEN)SelectObject(dc, pen);
            HBRUSH oldBrush = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
            Rectangle(dc, outer.left, outer.top, outer.right, outer.bottom);
            SelectObject(dc, oldBrush);
            SelectObject(dc, oldPen);
            DeleteObject(pen);
            int pct = std::max(0, std::min(100, tv.percent));
            RECT fill{ outer.left + 1, outer.top + 1,
                       outer.left + 1 + (LONG)((outer.right - outer.left - 2) * pct / 100),
                       outer.bottom - 1 };
            if (fill.right > fill.left) FillRect(dc, &fill, (HBRUSH)GetStockObject(BLACK_BRUSH));
        }
    }
    RECT ab = ToPx(L.actionBar, g_scale);
    RECT sep2{ ab.left, ab.bottom - std::max(1, (int)lroundf(g_scale)), ab.right, ab.bottom };
    FillRect(dc, &sep2, (HBRUSH)GetStockObject(BLACK_BRUSH));

    // The LCD as a plain rectangle: the live iOS frame once the system is up,
    // otherwise the KnightForge boot logo (black + Apple + knight lockup) with
    // the live boot caption in SF UI Text.
    RECT scr = ToPx(L.screen, g_scale);
    if (g_iosUp && g_frameLit && !g_frame.empty() && g_frameW > 0 && g_frameH > 0) {
        DrawFrameDib(dc, scr);
    } else {
        DrawBootSplash(dc, L.screen, scr);
    }
    // Thin black outline around the screen rectangle.
    HPEN pen = CreatePen(PS_SOLID, 2, RGB(0, 0, 0));
    HPEN oldPen = (HPEN)SelectObject(dc, pen);
    HBRUSH oldBrush = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, scr.left - 1, scr.top - 1, scr.right + 1, scr.bottom + 1);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
}

// Persistent double buffer: every WM_PAINT renders the full window off-screen
// and presents it with a single BitBlt, so partial frame invalidations never
// flash the white background or a black screen rectangle.
static HDC g_backDc = nullptr;
static HBITMAP g_backBmp = nullptr;
static HGDIOBJ g_backOld = nullptr;
static int g_backW = 0, g_backH = 0;

static bool EnsureBackbuffer(HDC refDc, int w, int h) {
    if (!g_backDc) g_backDc = CreateCompatibleDC(refDc);
    if (!g_backDc) return false;
    if (g_backBmp && (g_backW != w || g_backH != h)) {
        SelectObject(g_backDc, g_backOld);
        DeleteObject(g_backBmp);
        g_backBmp = nullptr;
        g_backOld = nullptr;
        g_backW = g_backH = 0;
    }
    if (!g_backBmp) {
        g_backBmp = CreateCompatibleBitmap(refDc, w, h);
        if (!g_backBmp) return false;
        g_backOld = SelectObject(g_backDc, g_backBmp);
        g_backW = w;
        g_backH = h;
    }
    return true;
}

static void FreeBackbuffer() {
    if (g_backDc) {
        if (g_backBmp) {
            SelectObject(g_backDc, g_backOld);
            DeleteObject(g_backBmp);
        }
        DeleteDC(g_backDc);
    }
    g_backDc = nullptr;
    g_backBmp = nullptr;
    g_backOld = nullptr;
    g_backW = g_backH = 0;
}

static void OnPaint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    const int cw = rc.right - rc.left, ch = rc.bottom - rc.top;
    if (cw > 0 && ch > 0) {
        g_layout = ComputeLayout(cw / g_scale, ch / g_scale, g_view == VIEW_DEVICE);
        if (EnsureBackbuffer(hdc, cw, ch)) {
            const RECT scr = (g_view == VIEW_DEVICE) ? ToPx(g_layout.screen, g_scale) : RECT{};
            const RECT need = ps.rcPaint;
            // Fast path: a live iOS frame only invalidates the LCD rectangle.
            // Repaint just that rectangle over the persistent backbuffer instead
            // of redrawing the whole window chrome on every guest frame.
            const bool screenOnly = g_view == VIEW_DEVICE && g_iosUp && g_frameLit &&
                need.right > need.left && need.bottom > need.top &&
                need.left >= scr.left - 2 && need.top >= scr.top - 2 &&
                need.right <= scr.right + 2 && need.bottom <= scr.bottom + 2;
            if (screenOnly) {
                DrawFrameDib(g_backDc, scr);
                BitBlt(hdc, need.left, need.top, need.right - need.left, need.bottom - need.top,
                       g_backDc, need.left, need.top, SRCCOPY);
            } else {
                if (g_view == VIEW_LAUNCH) DrawLaunch(g_backDc);
                else DrawDevice(g_backDc);
                SyncCodeEdit();
                BitBlt(hdc, 0, 0, cw, ch, g_backDc, 0, 0, SRCCOPY);
            }
        } else {
            if (g_view == VIEW_LAUNCH) DrawLaunch(hdc);
            else DrawDevice(hdc);
            SyncCodeEdit();
        }
    }
    EndPaint(hwnd, &ps);
}

// ---------------------------------------------------------------------------
// Frame polling (UI thread)
// ---------------------------------------------------------------------------

static bool PollFrame() {
    if (!g_api.uiFrame) return false;
    if (!g_qemuStarted.load() || g_qemuExited.load()) return false;
    const void* pixels = nullptr;
    int w = 0, h = 0;
    uint64_t seq = g_lastSerial;
    if (!g_api.uiFrame(&pixels, &w, &h, &seq)) return false;
    if (!pixels || w <= 0 || h <= 0 || seq == g_lastSerial) return false;
    const size_t bytes = (size_t)w * (size_t)h * 4;
    bool becameLit = false;
    {
        std::lock_guard<std::mutex> lk(g_frameMu);
        g_lastSerial = seq;
        g_frameW = w; g_frameH = h;
        g_frame.resize(bytes);
        memcpy(g_frame.data(), pixels, bytes);
        ++g_framesSeen;
        if (!g_frameLit) {
            const uint8_t* p = g_frame.data();
            for (size_t i = 0; i + 2 < bytes; i += 4 * 97) {
                if (p[i] > 20 || p[i + 1] > 20 || p[i + 2] > 20) { becameLit = true; break; }
            }
            if (!becameLit) {
                for (size_t i = 0; i + 2 < bytes; i += 4) {
                    if (p[i] > 28 || p[i + 1] > 28 || p[i + 2] > 28) { becameLit = true; break; }
                }
            }
            if (becameLit) g_frameLit.store(true);
        }
    }
    return true;
}

// Fraction of "coloured" pixels in the current frame: the iOS boot screen
// (white Apple logo on black) is monochrome, while SpringBoard's lock/home
// screen has a coloured wallpaper.
static bool FrameColoredFraction(float& frac) {
    frac = 0.0f;
    if (g_frameW <= 0 || g_frameH <= 0 || g_frame.size() < (size_t)g_frameW * (size_t)g_frameH * 4) return false;
    const uint8_t* base = g_frame.data();
    size_t n = 0, colored = 0;
    for (int y = 0; y < g_frameH; y += 4) {
        const uint8_t* row = base + (size_t)y * (size_t)g_frameW * 4;
        for (int x = 0; x < g_frameW; x += 4) {
            int b = row[(size_t)x * 4 + 0], g = row[(size_t)x * 4 + 1], r = row[(size_t)x * 4 + 2];
            int mx = std::max(r, std::max(g, b)), mn = std::min(r, std::min(g, b));
            if (mx > 48 && mx - mn > 28) ++colored;
            ++n;
        }
    }
    frac = n ? (float)colored / (float)n : 0.0f;
    return n > 0;
}

// Decides when the KnightForge boot logo gives way to the live framebuffer.
// Called on the UI thread from the status timer (after PollFrame).
static void UpdateBootSplashHold() {
    if (g_iosUp || !g_frameLit) return;
    const double t = ElapsedSec();
    if (g_frameLit && g_agentAliveAt < 0.0 && g_api.agentStatus && g_api.agentStatus() == 1) {
        g_agentAliveAt = t;
        HostLog("splash: guest agent alive at %s (still holding the boot logo)", Narrow(FmtTime((int)t)).c_str());
    }
    float colored = 0.0f;
    FrameColoredFraction(colored);
    // SpringBoard's first real frame (lock/home screen wallpaper) is clearly
    // coloured, while every pre-boot/pre-SpringBoard frame (black, Apple logo,
    // progress bar) is monochrome. The guest agent comes up early (~10 s), long
    // before SpringBoard draws anything, so it is no hand-over criterion; the
    // boot timeout is only a last-resort safety net.
    bool handOver = (t >= 6.0 && colored >= 0.08f);
    const char* why = "coloured SpringBoard frame";
    if (!handOver && t >= 420.0) {
        handOver = true;
        why = "boot timeout";
    }
    if (handOver) {
        g_iosUp = true;
        HostLog("splash: handing screen over to live iOS at %s (%s, colored=%.1f%%), serial %llu",
                Narrow(FmtTime((int)t)).c_str(), why, colored * 100.0f, (unsigned long long)g_lastSerial);
        return;
    }
    if (g_splashLogAt < 0.0 || t - g_splashLogAt >= 10.0) {
        g_splashLogAt = t;
        HostLog("splash: holding KnightForge boot logo at %s (colored=%.1f%%, agentAliveAt=%.0f)",
                Narrow(FmtTime((int)t)).c_str(), colored * 100.0f, g_agentAliveAt);
    }
}

// Polls a new guest frame and invalidates what changed: the screen rectangle
// for live frames, or the whole window once when the boot splash hands over to
// the real iOS display. While the splash is held nothing is invalidated here
// (the 250 ms status timer repaints the screen rectangle when the caption ticks).
static void PollAndPresent(HWND hwnd) {
    const bool wasLit = g_frameLit;
    const bool wasUp = g_iosUp;
    if (!PollFrame()) {
        // No new frame this tick, but the splash hand-over is still evaluated.
        if (g_frameLit && !g_iosUp) UpdateBootSplashHold();
        if (!wasUp && g_iosUp) InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }
    if (!g_frameLit) return;
    if (!wasLit) {
        HostLog("frame: iOS display lit (serial %llu, %dx%d) — showing the KnightForge boot logo until SpringBoard is up",
                (unsigned long long)g_lastSerial, g_frameW, g_frameH);
    }
    if (!g_iosUp) UpdateBootSplashHold();
    if (!wasUp && g_iosUp) {
        InvalidateRect(hwnd, nullptr, FALSE);
    } else if (g_iosUp) {
        RECT sr = ScreenRectPx();
        InvalidateRect(hwnd, &sr, FALSE);
    }
}

static bool SaveFrameBmp(const std::wstring& path) {
    if (g_frame.empty() || g_frameW <= 0 || g_frameH <= 0) return false;
    const int w = g_frameW, h = g_frameH;
    const int rowBytes = (w * 3 + 3) & ~3;
    const uint32_t pixelBytes = (uint32_t)rowBytes * (uint32_t)h;
    BITMAPFILEHEADER bf{};
    bf.bfType = 0x4D42;
    bf.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bf.bfSize = bf.bfOffBits + pixelBytes;
    BITMAPINFOHEADER bi{};
    bi.biSize = sizeof(BITMAPINFOHEADER);
    bi.biWidth = w;
    bi.biHeight = h;
    bi.biPlanes = 1;
    bi.biBitCount = 24;
    bi.biCompression = BI_RGB;
    bi.biSizeImage = pixelBytes;
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return false;
    fwrite(&bf, sizeof(bf), 1, f);
    fwrite(&bi, sizeof(bi), 1, f);
    std::vector<uint8_t> row((size_t)rowBytes, 0);
    for (int y = h - 1; y >= 0; --y) {
        const uint8_t* src = g_frame.data() + (size_t)y * (size_t)w * 4;
        for (int x = 0; x < w; ++x) {
            row[(size_t)x * 3 + 0] = src[(size_t)x * 4 + 0];
            row[(size_t)x * 3 + 1] = src[(size_t)x * 4 + 1];
            row[(size_t)x * 3 + 2] = src[(size_t)x * 4 + 2];
        }
        fwrite(row.data(), 1, (size_t)rowBytes, f);
    }
    fclose(f);
    return true;
}

static void SaveShot(int elapsed, const wchar_t* prefix) {
    if (g_shotDir.empty()) return;
    EnsureDirW(g_shotDir);
    wchar_t name[96];
    swprintf(name, 96, L"%ls-%05d.bmp", prefix, elapsed);
    std::wstring path = JoinPathW(g_shotDir, name);
    if (SaveFrameBmp(path)) HostLog("saved frame %s (%dx%d, serial %llu)", Narrow(path).c_str(), g_frameW, g_frameH,
                                   (unsigned long long)g_lastSerial);
    else HostLog("failed to save frame %s (frame=%dx%d)", Narrow(path).c_str(), g_frameW, g_frameH);
}

// ---------------------------------------------------------------------------
// QEMU boot (worker thread)
// ---------------------------------------------------------------------------

static std::atomic<uint64_t> g_lastFramePostMs{ 0 };

static void FrameCallback(void*) {
    // Coalesce frame notifications: at most one WM_APP_FRAME is queued; the UI
    // thread always copies the newest framebuffer serial when it handles it.
    if (g_frameMsgPending.exchange(true)) return;
    // The desktop view and the phone stream do not need every guest frame:
    // throttling the UI copy/paint to ~30 fps leaves more host CPU for TCG.
    const uint64_t now = GetTickCount64();
    const uint64_t prev = g_lastFramePostMs.load(std::memory_order_relaxed);
    if (now - prev < 33) {
        g_frameMsgPending.store(false);
        return;
    }
    g_lastFramePostMs.store(now, std::memory_order_relaxed);
    if (!g_hwnd || !PostMessageW(g_hwnd, WM_APP_FRAME, 0, 0)) g_frameMsgPending.store(false);
}

#ifndef FSCTL_SET_SPARSE
#define FSCTL_SET_SPARSE 0x000900C4
#endif
#ifndef FSCTL_QUERY_ALLOCATED_RANGES
#define FSCTL_QUERY_ALLOCATED_RANGES 0x000940CF
#endif

struct AllocRange { LONGLONG offset; LONGLONG length; };

// Copy a sparse source file keeping its holes as holes (CopyFileW expands them).
static bool CloneFilePreservingSparseW(const std::wstring& src, const std::wstring& dst) {
    DWORD srcAttr = GetFileAttributesW(src.c_str());
    if (srcAttr == INVALID_FILE_ATTRIBUTES) return false;
    const bool sparse = (srcAttr & FILE_ATTRIBUTE_SPARSE_FILE) != 0;
    if (!sparse) {
        if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) return false;
        SetFileAttributesW(dst.c_str(), FILE_ATTRIBUTE_NORMAL);
        return true;
    }

    HANDLE in = CreateFileW(src.c_str(), GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (in == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(in, &size)) { CloseHandle(in); return false; }

    HANDLE out = CreateFileW(dst.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) { CloseHandle(in); return false; }

    bool ok = true;
    DWORD got = 0;
    if (!DeviceIoControl(out, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &got, nullptr)) ok = false;
    if (ok) {
        LARGE_INTEGER zero{};
        if (!SetFilePointerEx(out, zero, nullptr, FILE_BEGIN)) ok = false;
    }
    if (ok && size.QuadPart > 0) {
        if (!SetFilePointerEx(out, size, nullptr, FILE_BEGIN) || !SetEndOfFile(out)) ok = false;
    }

    std::vector<AllocRange> ranges;
    if (ok) {
        LONGLONG pos = 0;
        std::vector<AllocRange> buf(512);
        while (pos < size.QuadPart) {
            AllocRange req{ pos, size.QuadPart - pos };
            DWORD bytes = 0;
            BOOL q = DeviceIoControl(in, FSCTL_QUERY_ALLOCATED_RANGES, &req, sizeof(req),
                                     buf.data(), (DWORD)(buf.size() * sizeof(AllocRange)), &bytes, nullptr);
            DWORD err = q ? 0 : GetLastError();
            if (!q && err != ERROR_MORE_DATA && err != ERROR_HANDLE_EOF) { ok = false; break; }
            size_t n = bytes / sizeof(AllocRange);
            for (size_t i = 0; i < n; ++i) {
                if (buf[i].length <= 0) continue;
                ranges.push_back(buf[i]);
                LONGLONG end = buf[i].offset + buf[i].length;
                if (end > pos) pos = end;
            }
            if (!q && err == ERROR_HANDLE_EOF) break;
            if (n == 0) break;
        }
    }

    if (ok) {
        const size_t kChunk = 1u << 20;
        std::vector<uint8_t> buffer(kChunk);
        for (const AllocRange& r : ranges) {
            LONGLONG off = r.offset, remaining = r.length;
            LARGE_INTEGER li{};
            while (remaining > 0 && ok) {
                DWORD want = (DWORD)std::min<LONGLONG>(remaining, (LONGLONG)kChunk);
                li.QuadPart = off;
                if (!SetFilePointerEx(in, li, nullptr, FILE_BEGIN)) { ok = false; break; }
                DWORD rd = 0;
                if (!ReadFile(in, buffer.data(), want, &rd, nullptr) || rd == 0) { ok = false; break; }
                if (!SetFilePointerEx(out, li, nullptr, FILE_BEGIN)) { ok = false; break; }
                DWORD wr = 0;
                if (!WriteFile(out, buffer.data(), rd, &wr, nullptr) || wr != rd) { ok = false; break; }
                off += rd;
                remaining -= rd;
            }
            if (!ok) break;
        }
    }

    if (ok) {
        FILETIME ct, at, wt;
        if (GetFileTime(in, &ct, &at, &wt)) SetFileTime(out, &ct, &at, &wt);
        FlushFileBuffers(out);
    }
    CloseHandle(out);
    CloseHandle(in);
    if (ok) {
        HostLog("sparse clone ok: %s (%lld B, %zu allocated ranges)", Narrow(dst).c_str(), (long long)size.QuadPart,
                ranges.size());
        return true;
    }
    HostLog("sparse clone failed for %s, falling back to CopyFileW", Narrow(src).c_str());
    DeleteFileW(dst.c_str());
    if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) return false;
    SetFileAttributesW(dst.c_str(), FILE_ATTRIBUTE_NORMAL);
    return true;
}

static bool CopyDirectoryContents(const std::wstring& src, const std::wstring& dst) {
    if (!EnsureDirW(dst)) return false;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(JoinPathW(src, L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        std::wstring s = JoinPathW(src, fd.cFileName);
        std::wstring d = JoinPathW(dst, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!CopyDirectoryContents(s, d)) ok = false;
        } else {
            if (!CloneFilePreservingSparseW(s, d)) {
                HostLog("clone failed %s -> %s (err %lu)", Narrow(s).c_str(), Narrow(d).c_str(), GetLastError());
                ok = false;
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return ok;
}

static bool RemoveDirectoryRecursive(const std::wstring& dir) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(JoinPathW(dir, L"*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            std::wstring p = JoinPathW(dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                RemoveDirectoryRecursive(p);
            } else {
                SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(p.c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return RemoveDirectoryW(dir.c_str()) != 0;
}

static std::wstring EscapeCommas(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size() + 8);
    for (wchar_t c : s) {
        if (c == L',') out += L",,";
        else out += c;
    }
    return out;
}

static void SetHostError(const std::wstring& msg) {
    g_hostError = msg;
    HostLog("HOST ERROR: %s", Narrow(msg).c_str());
}

// ---------------------------------------------------------------------------
// Kernel patch: allow rw root remount (jailbreak)
// ---------------------------------------------------------------------------
// Release (SECURE_KERNEL) iOS kernels refuse to remount "/" read-write. In
// mount(2) (syscall 167, kernel vm 0x80102f9f) the check at 0x801030e4 is
//
//   801030e4: tst.w r10, #0x1        ; MNT_RDONLY
//   801030e8: bne   0x80103162       ; readonly -> orr MNT_UPDATE, continue
//   801030ea: mov.w r8, #1           ; rw request -> EPERM
//
// so `mount -u -o rw,suid /` always fails with EPERM on a stock kernel.
// kboot.bin carries a 0x1000-byte boot header followed by the kernel Mach-O;
// a kernel virtual address Va maps to kboot offset (Va - 0x80000000). A
// per-instance copy of kboot gets these instructions flipped:
//
//   mount(2), 0x801030e8:  bne 0x80103162 -> b.w 0x80103162
//       (skips the SECURE_KERNEL EPERM for rw remounts of /)
//   0x80102098: orr r1, r0, #8 -> orr r1, r0, #0   \
//   0x801020b4: orr r0, r0, #8 -> orr r0, r0, #0   /  mount_common:
//       SECURE_KERNEL && !CONFIG_MNT_SUID forces MNT_NOSUID on every mount
//       (mp->mnt_flag |= MNT_NOSUID), which makes setuid binaries (Cydia,
//       dpkg helpers) useless even when the remount itself succeeds.
//
//   AMFI (iPhone 10.3.4, AppleMobileFileIntegrity-225.60.1, prelinked kext at
//   VA 0x807e7000 = kboot offset 0x7e7000):
//   0x7ea7e0 (VA 0x807ea7e0): the library-validation helper called by AMFI's
//       vnode mmap hook before an executable mapping is allowed. It returns 1
//       when the mapping passes and 0 otherwise (the hook then returns EPERM,
//       which dyld reports as "code signing blocked mmap()"). Cydia's bootstrap
//       binaries carry legacy ad-hoc SHA-1 signatures with no Team ID, so the
//       stock check rejects libreadline/libncurses when /bin/bash starts.
//       Force it to "return 1" (movs r0,#1; bx lr) so ad-hoc dylibs map.
//
//   Seatbelt sandbox (prelinked kext, load address 0x80fb6000, __text at
//   0x80fb6c10): sb_evaluate() is the profile interpreter entry (it refers to
//   the kext's "bad opcode" reporting string). Cydia.app is ldid-signed with
//   the platform-application entitlement, but the stock release kernel still
//   evaluates the app sandbox for it, denying mkdir/open of
//   /var/mobile/Library/Cydia/metadata.cb0 with EPERM/ENOENT; Cydia then dies
//   in Cytore.hpp Open() (_assert(1:file_ != -1)). Patch the sb_evaluate
//   prologue at kboot offset 0xfc006c to report "allowed" immediately, the
//   same patch LightTouchMac's SandboxPatch applies to a jailbroken device:
//   movs r1,#0; str r1,[r0]; movs r1,#0; strb r1,[r0,#4]; bx lr.
//
// After these patches `mount -u -o rw,suid /` yields a rw,suid root, AMFI
// lets Cydia's ad-hoc signed binaries load, and the Seatbelt sandbox allows
// Cydia to write its metadata and run its tools. device\kboot.bin is never
// modified.
struct KbootPatch {
    uint64_t offset;
    const char* what;
    uint8_t orig[12];
    uint8_t patched[12];
    size_t len;
};
static const KbootPatch kKbootPatches[] = {
    { 0x1030e8, "mount(2) EPERM check: bne -> b.w",
      { 0x3b, 0xd1 }, { 0x3b, 0xe0 }, 2 },
    { 0x102098, "MNT_NOSUID enforcement #1: orr r1, r0, #8 -> #0",
      { 0x40, 0xf0, 0x08, 0x01 }, { 0x40, 0xf0, 0x00, 0x01 }, 4 },
    { 0x1020b4, "MNT_NOSUID enforcement #2: orr r0, r0, #8 -> #0",
      { 0x40, 0xf0, 0x08, 0x00 }, { 0x40, 0xf0, 0x00, 0x00 }, 4 },
    { 0x7ea7e0, "AMFI mmap library validation: return true (allow ad-hoc dylibs)",
      { 0xf0, 0xb5, 0x03, 0xaf }, { 0x01, 0x20, 0x70, 0x47 }, 4 },
    { 0xfc006c, "Seatbelt sb_evaluate: allow all sandbox checks (Cydia metadata/apt writes)",
      { 0xf0, 0xb5, 0x03, 0xaf, 0x2d, 0xe9, 0x00, 0x0d, 0x83, 0xb0 },
      { 0x00, 0x21, 0x01, 0x60, 0x41, 0x60, 0x81, 0x60, 0x70, 0x47 }, 10 },
};

static std::string HexBytes(const uint8_t* p, size_t n) {
    static const char* hex = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) {
        if (i) s += ' ';
        s += hex[p[i] >> 4];
        s += hex[p[i] & 0xF];
    }
    return s;
}

static std::wstring PatchKbootForRootRw(const std::wstring& baseDir, const std::wstring& instanceDir) {
    const std::wstring src = JoinPathW(baseDir, L"kboot.bin");
    const std::wstring dst = JoinPathW(instanceDir, L"kboot-patched.bin");
    if (!FileExistsW(src)) return src;

    // Reuse an up-to-date patched copy: same size + timestamp as the source and
    // every patch already present (an older copy with fewer patches is rebuilt).
    WIN32_FILE_ATTRIBUTE_DATA sa{}, da{};
    if (GetFileAttributesExW(src.c_str(), GetFileExInfoStandard, &sa) &&
        GetFileAttributesExW(dst.c_str(), GetFileExInfoStandard, &da) &&
        sa.nFileSizeHigh == da.nFileSizeHigh && sa.nFileSizeLow == da.nFileSizeLow &&
        sa.ftLastWriteTime.dwLowDateTime == da.ftLastWriteTime.dwLowDateTime &&
        sa.ftLastWriteTime.dwHighDateTime == da.ftLastWriteTime.dwHighDateTime) {
        FILE* f = _wfopen(dst.c_str(), L"rb");
        bool ok = (f != nullptr);
        for (const KbootPatch& p : kKbootPatches) {
            uint8_t b[12] = {};
            if (!ok || _fseeki64(f, (long long)p.offset, SEEK_SET) != 0 ||
                fread(b, 1, p.len, f) != p.len || memcmp(b, p.patched, p.len) != 0) {
                ok = false;
                break;
            }
        }
        if (f) fclose(f);
        if (ok) {
            HostLog("kboot: using cached patched copy (root rw+suid remount + AMFI mmap bypass + Seatbelt sandbox bypass enabled)");
            return dst;
        }
    }

    const std::wstring tmp = JoinPathW(instanceDir, L".kboot-patched.tmp");
    if (!CopyFileW(src.c_str(), tmp.c_str(), FALSE)) {
        HostLog("kboot: cannot copy %s for patching (err %lu), booting stock kboot",
                Narrow(src).c_str(), GetLastError());
        return src;
    }
    FILE* f = _wfopen(tmp.c_str(), L"r+b");
    if (!f) {
        HostLog("kboot: cannot open patched copy for writing (err %lu), booting stock kboot", GetLastError());
        DeleteFileW(tmp.c_str());
        return src;
    }
    bool ok = true;
    for (const KbootPatch& p : kKbootPatches) {
        uint8_t b[12] = {};
        if (_fseeki64(f, (long long)p.offset, SEEK_SET) != 0 || fread(b, 1, p.len, f) != p.len) {
            HostLog("kboot: cannot read 0x%llx in the patched copy", (unsigned long long)p.offset);
            ok = false;
            break;
        }
        if (memcmp(b, p.patched, p.len) == 0) {
            HostLog("kboot: patch already present at 0x%llx (%s)", (unsigned long long)p.offset, p.what);
            continue;
        }
        if (memcmp(b, p.orig, p.len) != 0) {
            HostLog("kboot: unexpected kernel bytes at 0x%llx: found %s, expected %s or %s (%s), booting stock kboot",
                    (unsigned long long)p.offset, HexBytes(b, p.len).c_str(),
                    HexBytes(p.orig, p.len).c_str(), HexBytes(p.patched, p.len).c_str(), p.what);
            ok = false;
            break;
        }
        if (_fseeki64(f, (long long)p.offset, SEEK_SET) != 0 || fwrite(p.patched, 1, p.len, f) != p.len) {
            HostLog("kboot: cannot write patch at 0x%llx", (unsigned long long)p.offset);
            ok = false;
            break;
        }
        HostLog("kboot: patched 0x%llx: %s -> %s (%s)", (unsigned long long)p.offset,
                HexBytes(p.orig, p.len).c_str(), HexBytes(p.patched, p.len).c_str(), p.what);
    }
    if (ok) fflush(f);
    fclose(f);
    if (!ok) {
        DeleteFileW(tmp.c_str());
        return src;
    }
    // Keep the base timestamp so the cache check above stays valid.
    {
        HANDLE h = CreateFileW(tmp.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            SetFileTime(h, &sa.ftCreationTime, &sa.ftLastAccessTime, &sa.ftLastWriteTime);
            CloseHandle(h);
        }
    }
    if (!MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        HostLog("kboot: cannot install patched copy (err %lu), booting stock kboot", GetLastError());
        DeleteFileW(tmp.c_str());
        return src;
    }
    HostLog("kboot: patched copy ready (%zu patches, root rw+suid remount + AMFI mmap bypass + Seatbelt sandbox bypass enabled): %s",
            sizeof(kKbootPatches) / sizeof(kKbootPatches[0]), Narrow(dst).c_str());
    return dst;
}

static void QemuThreadProc() {
    // Let the UI thread enter VIEW_DEVICE and initialise g_bootStart first.
    std::this_thread::sleep_for(std::chrono::milliseconds(60));

    const std::wstring exeDir = ExeDirW();
    const std::wstring baseDir = BaseDirW();
    const std::wstring instanceDir = InstanceDirW();
    const std::wstring liveNand = JoinPathW(instanceDir, L"nand");
    const std::wstring overlay = instanceDir;
    const std::wstring serialLog = JoinPathW(instanceDir, L"serial.log");
    const std::wstring qemuLog = JoinPathW(instanceDir, L"qemu.log");

    EnsureDirW(instanceDir);

    // Redirect stdout/stderr to qemu.log before touching QEMU.
    {
        int fd = _wopen(qemuLog.c_str(), _O_CREAT | _O_TRUNC | _O_WRONLY, _S_IREAD | _S_IWRITE);
        if (fd >= 0) {
            _dup2(fd, 1);
            _dup2(fd, 2);
            if (fd > 2) _close(fd);
        }
        setvbuf(stdout, nullptr, _IONBF, 0);
        setvbuf(stderr, nullptr, _IONBF, 0);
    }
    HostLog("--- QEMU thread start ---");

    // --- 1. Prepare the live overlay (image store -> per-instance clone of nand/)
    if (!DirExistsW(liveNand)) {
        HostLog("cloning base nand -> %s", Narrow(liveNand).c_str());
        std::wstring tmp = JoinPathW(instanceDir, L".nand-clone.tmp");
        RemoveDirectoryRecursive(tmp);
        if (!CopyDirectoryContents(JoinPathW(baseDir, L"nand"), tmp)) {
            if (!FileExistsW(JoinPathW(baseDir, L"nand\\geometry.json")) &&
                !FileExistsW(JoinPathW(baseDir, L"nand\\bus0-ce0.pages"))) {
                SetHostError(L"Не удалось скопировать NAND из " + JoinPathW(baseDir, L"nand"));
                return;
            }
        }
        if (!MoveFileExW(tmp.c_str(), liveNand.c_str(), 0)) {
            HostLog("MoveFileExW(nand clone) failed: %lu", GetLastError());
            RemoveDirectoryRecursive(tmp);
            if (!DirExistsW(liveNand)) {
                SetHostError(L"Не удалось переместить NAND в " + liveNand);
                return;
            }
        }
    }
    HostLog("overlay ready at %s", Narrow(overlay).c_str());

    // Pin the overlay to the base identity (informational)
    {
        std::string identRaw = ReadFileString(JoinPathW(baseDir, L"identity.json"));
        std::wstring stampPath = JoinPathW(instanceDir, L".base-identity");
        std::string prev = ReadFileString(stampPath);
        if (prev.empty()) {
            FILE* f = _wfopen(stampPath.c_str(), L"wb");
            if (f) { fwrite(identRaw.data(), 1, identRaw.size(), f); fclose(f); }
        } else if (prev != identRaw) {
            HostLog("warning: base identity.json differs from the one this overlay was created for");
        }
    }

    // --- 2. Read identity + lock
    std::string ident = ReadFileString(JoinPathW(baseDir, L"identity.json"));
    std::string lockText = ReadFileString(JoinPathW(baseDir, L"device.lock.json"));
    if (ident.empty() || lockText.empty()) {
        SetHostError(L"Не найдены identity.json или device.lock.json в " + baseDir);
        return;
    }
    std::string wifiMac = JsonGetString(ident, "wifi-mac");
    std::string imei = JsonGetString(ident, "imei");
    std::map<std::string, std::string> machineOpts;
    {
        std::string machineBody;
        if (JsonFindObjectBody(lockText, "machine", machineBody)) {
            machineOpts = JsonParseFlatStringObject(machineBody);
        }
        auto it = machineOpts.find("imei");
        if (it != machineOpts.end()) {
            if (!it->second.empty()) imei = it->second;
            machineOpts.erase(it);
        }
    }
    HostLog("wifi-mac=%s imei=%s machineOpts=%zu", wifiMac.c_str(), imei.c_str(), machineOpts.size());

    // --- 3. Load qemu-arm.dll and its dependencies
    std::wstring msysBin = L"D:\\msys64\\clang64\\bin";
    {
        wchar_t curPath[32768] = {};
        DWORD n = GetEnvironmentVariableW(L"PATH", curPath, 32768);
        std::wstring path = n < 32768 ? std::wstring(curPath, n) : L"";
        auto lower = path;
        std::transform(lower.begin(), lower.end(), lower.begin(), ::towlower);
        if (lower.find(L"\\msys64\\clang64\\bin") == std::wstring::npos) {
            std::wstring np = msysBin + L";" + exeDir + (path.empty() ? L"" : L";" + path);
            SetEnvironmentVariableW(L"PATH", np.c_str());
        } else {
            SetEnvironmentVariableW(L"PATH", (path + L";" + exeDir).c_str());
        }
    }
    SetDllDirectoryW(msysBin.c_str());
    SetCurrentDirectoryW(exeDir.c_str());

    std::wstring dllPath = JoinPathW(exeDir, L"qemu-arm.dll");
    if (!FileExistsW(dllPath)) {
        SetHostError(L"qemu-arm.dll не найден: " + dllPath);
        return;
    }
    HostLog("loading %s", Narrow(dllPath).c_str());
    HMODULE dll = LoadLibraryExW(dllPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!dll) {
        DWORD err = GetLastError();
        wchar_t buf[256];
        swprintf(buf, 256, L"LoadLibrary(qemu-arm.dll) не удался, код ошибки %lu", err);
        HostLog("LoadLibraryExW failed: %lu", err);
        SetHostError(buf);
        return;
    }
    g_api.dll = dll;
    auto sym = [&](const char* name) -> FARPROC { return GetProcAddress(dll, name); };
    g_api.main = (QemuMainFn)sym("qemu_ios_main");
    g_api.uiAttach = (UiAttachFn)sym("qemu_ios_ui_attach");
    g_api.uiFrame = (UiFrameFn)sym("qemu_ios_ui_frame");
    g_api.uiTouch = (UiTouchFn)sym("qemu_ios_ui_touch");
    g_api.uiButton = (UiButtonFn)sym("qemu_ios_ui_button");
    g_api.uiQuit = (UiVoidFn)sym("qemu_ios_ui_quit");
    g_api.uiPowerdown = (UiVoidFn)sym("qemu_ios_ui_powerdown");
    g_api.setForeground = (UiSetForegroundFn)sym("qemu_ios_set_foreground");
    g_api.ready = (UiReadyFn)sym("qemu_ios_ui_ready");
    if (!g_api.main || !g_api.uiAttach || !g_api.uiFrame || !g_api.uiTouch || !g_api.uiButton) {
        SetHostError(L"В qemu-arm.dll не найдены нужные символы qemu_ios_*");
        return;
    }
    // Guest command channel (it_agent): used by the live IPA install / jailbreak.
    g_api.agentRequest = (AgentRequestFn)sym("qemu_ios_agent_request");
    g_api.agentResult = (AgentResultFn)sym("qemu_ios_agent_result");
    g_api.agentFreeResult = (AgentFreeResultFn)sym("qemu_ios_agent_free_result");
    g_api.agentStatus = (AgentStatusFn)sym("qemu_ios_agent_status");
    g_api.agentCancel = (AgentCancelFn)sym("qemu_ios_agent_cancel");
    HostLog("guest agent api: request=%d result=%d free=%d status=%d cancel=%d",
            g_api.agentRequest != nullptr, g_api.agentResult != nullptr, g_api.agentFreeResult != nullptr,
            g_api.agentStatus != nullptr, g_api.agentCancel != nullptr);

    // --- 4. Build argv (BootRecipe.iPhone5 + PreparedDeviceBoot.configuration)
    std::vector<std::wstring> args;
    auto add = [&](const std::wstring& s) { args.push_back(s); };

    std::wstring kbootPath = PatchKbootForRootRw(baseDir, instanceDir);
    std::wstring machine = L"iPhone-5";
    machine += L",kboot=" + EscapeCommas(kbootPath);
    machine += L",nand=" + EscapeCommas(liveNand);
    machine += L",baseband=on";
    machine += L",gl-renderer=angle";
    for (const auto& kv : machineOpts) {
        machine += L"," + Widen(kv.first) + L"=" + EscapeCommas(Widen(kv.second));
    }

    add(L"LightTouchEmulator");
    add(L"-M"); add(machine);
    add(L"-accel"); add(L"tcg,thread=multi");
    add(L"-display"); add(L"none");
    add(L"-no-shutdown");
    add(L"-monitor"); add(L"none");
    add(L"-audio"); add(L"driver=none");
    add(L"-serial"); add(L"file:" + serialLog);
    if (!wifiMac.empty()) {
        add(L"-device"); add(L"usb-bcm-hsic,bus=usb-bus.0,port=4,mac=" + Widen(wifiMac));
    } else {
        add(L"-device"); add(L"usb-bcm-hsic,bus=usb-bus.0,port=4");
    }
    add(L"-netdev"); add(L"user,id=wifi0,lan=off");
    add(L"-netdev"); add(L"user,id=cell0,lan=off");
    if (!imei.empty()) { add(L"-global"); add(L"ios-baseband.imei=" + Widen(imei)); }
    add(L"-global"); add(L"ios-baseband.sim-file=" + JoinPathW(overlay, L"sim"));

    std::vector<std::string> utf8;
    utf8.reserve(args.size());
    for (const auto& a : args) utf8.push_back(Narrow(a));
    std::vector<char*> cargv;
    cargv.reserve(utf8.size() + 1);
    for (auto& a : utf8) cargv.push_back(&a[0]);
    cargv.push_back(nullptr);

    {
        std::wstring cmdline;
        for (const auto& a : args) { if (!cmdline.empty()) cmdline += L" "; cmdline += a; }
        HostLog("argv: %s", Narrow(cmdline).c_str());
    }

    // --- 5. Environment
    _putenv_s("IT_TVOUT_READY", "1");

    // --- 6. Attach UI and run QEMU on this thread
    g_api.uiAttach(FrameCallback, nullptr);
    if (g_api.setForeground) g_api.setForeground(true);
    g_qemuStarted.store(true);
    HostLog("calling qemu_ios_main(argc=%zu)", utf8.size());
    int rc = g_api.main((int)utf8.size(), cargv.data());
    HostLog("qemu_ios_main returned %d", rc);
    g_qemuExitCode = rc;
    g_qemuExited.store(true);
    if (g_hwnd) PostMessageW(g_hwnd, WM_APP_QEMU_EXIT, (WPARAM)rc, 0);
}

static void StartDevice() {
    if (g_view == VIEW_DEVICE) return;
    EvaluateDevicePrepared();
    if (!g_devicePrepared || !g_hasQemuDll) return;

    g_hostError.clear();
    g_qemuStarted.store(false);
    g_qemuExited.store(false);
    g_qemuReadyFlag.store(false);
    g_qemuExitCode = 0;
    g_vmStopped = false;
    {
        std::lock_guard<std::mutex> lk(g_frameMu);
        g_frame.clear(); g_frameW = g_frameH = 0;
    }
    g_lastSerial = 0; g_framesSeen = 0; g_frameLit = false;
    g_iosUp = false;
    g_agentAliveAt = -1.0;
    g_splashLogAt = -1.0;
    g_autoJailbreakStarted = false;
    g_frameMsgPending.store(false);
    g_lastFramePostMs.store(0, std::memory_order_relaxed);
    g_statusShown.clear();
    g_touchActive = false;
    g_hover = HV_NONE;
    g_view = VIEW_DEVICE;
    RemoteSetStreaming(true);
    g_bootStart = std::chrono::steady_clock::now();
    g_qemuReadyFlag.store(g_api.ready ? g_api.ready() : false);
    g_qemuThread = std::thread(QemuThreadProc);
    SetTimer(g_hwnd, TIMER_STATUS, 250, nullptr);
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

static void StopVm(unsigned waitMs) {
    if (g_vmStopped) return;
    g_vmStopped = true;
    HostLog("stopping VM (started=%d exited=%d)", (int)g_qemuStarted.load(), (int)g_qemuExited.load());
    if (g_qemuThread.joinable()) {
        if (g_api.uiQuit && g_qemuStarted.load() && !g_qemuExited.load()) g_api.uiQuit();
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
        while (!g_qemuExited.load() && std::chrono::steady_clock::now() < deadline) {
            Sleep(20);
        }
        if (!g_qemuExited.load()) {
            HostLog("qemu did not quit in %u ms, terminating its thread", waitMs);
            TerminateThread((HANDLE)g_qemuThread.native_handle(), 1);
        }
        g_qemuThread.join();
    }
    HostLog("VM stopped");
}

static void SpawnFreshLauncher(const std::string& pairCode) {
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --launcher";
    // Carry the companion pairing code over so the phone reconnects on its own.
    if (pairCode.size() == 6) cmd += L" --pair-code=" + Widen(pairCode);
    STARTUPINFOW si{}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring cwd = ExeDirW();
    if (CreateProcessW(exe, &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, cwd.c_str(), &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        HostLog("spawned fresh launcher pid=%lu", pi.dwProcessId);
    } else {
        HostLog("CreateProcessW(relaunch) failed: %lu", GetLastError());
    }
}

static void BackToModels() {
    HostLog("BackToModels requested");
    KillTimer(g_hwnd, TIMER_STATUS);
    RemoteSetStreaming(false);
    StopTask();
    StopVm(8000);
    const std::string carryCode = RemoteCodeToCarry();
    // Release the companion sockets first so the fresh launcher can bind the
    // same ports; the phone reconnects to it using the carried code.
    RemoteStop();
    // QEMU cannot be started twice in one process: hand over to a fresh launcher.
    SpawnFreshLauncher(carryCode);
    PostQuitMessage(0);
}

static void RequestQuit() {
    if (g_view == VIEW_DEVICE) {
        KillTimer(g_hwnd, TIMER_STATUS);
        RemoteSetStreaming(false);
        StopTask();
        StopVm(6000);
    }
    DestroyWindow(g_hwnd);
}

// ---------------------------------------------------------------------------
// Input (UI thread)
// ---------------------------------------------------------------------------

static bool CanSendInput() {
    return g_view == VIEW_DEVICE && g_qemuStarted.load() && !g_qemuExited.load() && g_qemuReadyFlag.load();
}

static void SendTouch(int phase, double nx, double ny) {
    if (!CanSendInput() || !g_api.uiTouch) return;
    nx = std::max(0.0, std::min(1.0, nx));
    ny = std::max(0.0, std::min(1.0, ny));
    g_api.uiTouch(0, phase, nx, ny);
}

static void PressHome() {
    if (!CanSendInput() || !g_api.uiButton) return;
    HostLog("home button press");
    g_api.uiButton(BTN_HOME, true);
    g_api.uiButton(BTN_HOME, false);
}

static void ScreenNormalized(float lx, float ly, double& nx, double& ny) {
    nx = (lx - g_layout.screen.x) / g_layout.screen.w;
    ny = (ly - g_layout.screen.y) / g_layout.screen.h;
}

static void OnMouseMove(HWND hwnd, float px, float py) {
    float lx = px / g_scale, ly = py / g_scale;
    if (g_touchActive) {
        double nx, ny; ScreenNormalized(lx, ly, nx, ny);
        nx = std::max(0.0, std::min(1.0, nx)); ny = std::max(0.0, std::min(1.0, ny));
        if (fabs(nx - g_lastTouchX) > 0.0005 || fabs(ny - g_lastTouchY) > 0.0005) {
            g_lastTouchX = nx; g_lastTouchY = ny;
            SendTouch(TOUCH_UPDATE, nx, ny);
        }
        return;
    }
    int hv = HitTest(lx, ly);
    if (hv != g_hover) {
        g_hover = hv;
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

static void OnLButtonDown(HWND hwnd, float px, float py) {
    float lx = px / g_scale, ly = py / g_scale;
    int hv = HitTest(lx, ly);
    g_hover = hv;
    if (g_view == VIEW_LAUNCH) {
        if (hv >= HV_CARD0 && hv < HV_CARD0 + kModelCount) {
            g_selected = hv - HV_CARD0;
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (hv == HV_LAUNCH) {
            const ModelInfo& m = kModels[std::max(0, std::min(g_selected, kModelCount - 1))];
            if (m.available && g_devicePrepared && g_hasQemuDll) StartDevice();
        } else if (hv == HV_CONNECT) {
            RemoteConnectClicked();
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (hv == HV_APK) {
            RemoteShowApkSaveDialog();
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (hv == HV_EXIT) {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        } else {
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return;
    }
    if (hv == HV_BACK) { BackToModels(); return; }
    if (hv == HV_HOME) { PressHome(); return; }
    if (hv == HV_IPA) { ChooseIpaAndInstall(); return; }
    if (hv == HV_JB) { ConfirmAndStartJailbreak(); return; }
    if (hv == HV_SCREEN) {
        double nx, ny; ScreenNormalized(lx, ly, nx, ny);
        g_touchActive = true;
        g_lastTouchX = nx; g_lastTouchY = ny;
        SetCapture(hwnd);
        SendTouch(TOUCH_BEGIN, nx, ny);
        return;
    }
    InvalidateRect(hwnd, nullptr, FALSE);
}

static void OnLButtonUp(HWND hwnd, float px, float py) {
    if (g_touchActive) {
        double nx, ny; ScreenNormalized(px / g_scale, py / g_scale, nx, ny);
        g_touchActive = false;
        if (GetCapture() == hwnd) ReleaseCapture();
        SendTouch(TOUCH_END, nx, ny);
        InvalidateRect(hwnd, nullptr, FALSE);
    } else if (g_hover != HV_NONE) {
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

// ---------------------------------------------------------------------------
// Window procedure
// ---------------------------------------------------------------------------

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE:
        g_hwnd = hwnd;
        DragAcceptFiles(hwnd, TRUE);
        g_codeEdit = CreateWindowExW(0, L"EDIT", L"",
                                     WS_CHILD | WS_VISIBLE | WS_BORDER | ES_CENTER | ES_NUMBER | ES_AUTOHSCROLL,
                                     0, 0, 10, 10, hwnd, (HMENU)(INT_PTR)IDC_CODE_EDIT, g_hinst, nullptr);
        if (g_codeEdit) {
            SendMessageW(g_codeEdit, EM_SETLIMITTEXT, 6, 0);
            g_codeEditOldProc = (WNDPROC)SetWindowLongPtrW(g_codeEdit, GWLP_WNDPROC, (LONG_PTR)CodeEditProc);
        }
        return 0;

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        OnPaint(hwnd);
        return 0;

    case WM_DROPFILES: {
        // Dropping an .ipa onto the device window installs it like the toolbar button.
        HDROP drop = (HDROP)wParam;
        std::wstring path;
        UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        if (count > 0) {
            UINT len = DragQueryFileW(drop, 0, nullptr, 0);
            if (len > 0) {
                std::vector<wchar_t> buf((size_t)len + 1, 0);
                if (DragQueryFileW(drop, 0, buf.data(), (UINT)buf.size())) path = buf.data();
            }
        }
        DragFinish(drop);
        if (path.empty()) return 0;
        if (g_view != VIEW_DEVICE) {
            HostLog("drop ignored outside the device view: %s", Narrow(path).c_str());
            return 0;
        }
        OnIpaChosen(path);
        return 0;
    }

    case WM_CAPTURECHANGED:
        if ((HWND)lParam != hwnd) g_pressed = false;
        return 0;

    case WM_SIZE:
        if (g_hwnd) InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_GETMINMAXINFO: {
        MINMAXINFO* mmi = (MINMAXINFO*)lParam;
        mmi->ptMinTrackSize.x = (LONG)(500 * g_scale);
        mmi->ptMinTrackSize.y = (LONG)(760 * g_scale);
        return 0;
    }

    case WM_APP_FRAME:
        g_frameMsgPending.store(false);
        if (g_view == VIEW_DEVICE) PollAndPresent(hwnd);
        return 0;

    case WM_APP_REMOTE:
        // Companion phone events are posted from the network threads.
        if (wParam >= kRemoteMsgTouchBase && wParam <= kRemoteMsgTouchBase + 2) {
            if (g_view == VIEW_DEVICE && CanSendInput()) {
                int phase = (int)(wParam - kRemoteMsgTouchBase);
                int xq = (int)((lParam >> 16) & 0xFFFF);
                int yq = (int)(lParam & 0xFFFF);
                SendTouch(phase, xq / 65535.0, yq / 65535.0);
            }
        } else if (wParam == kRemoteMsgHome) {
            if (g_view == VIEW_DEVICE) PressHome();
        } else {
            // Pairing/connection status changed: repaint the launcher labels or
            // the device top bar ("· телефон" indicator).
            if (g_view == VIEW_LAUNCH) {
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                g_statusShown.clear();
                RECT tr = TopBarRectPx();
                InvalidateRect(hwnd, &tr, FALSE);
            }
        }
        return 0;

    case WM_APP_TASK:
        if (g_view == VIEW_DEVICE) {
            RECT ar = ActionBarRectPx();
            InvalidateRect(hwnd, &ar, FALSE);
        }
        return 0;

    case WM_APP_QEMU_EXIT:
        HostLog("UI: qemu exited, code=%ld", (long)wParam);
        g_statusShown.clear();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_TIMER:
        if (wParam == TIMER_STATUS && g_view == VIEW_DEVICE) {
            if (g_api.ready) g_qemuReadyFlag.store(g_api.ready() && !g_qemuExited.load());
            PollAndPresent(hwnd);
            if (g_autoJailbreak && g_iosUp && g_qemuStarted.load() && !g_qemuExited.load() &&
                !TaskIsBusy() && !g_autoJailbreakStarted && AgentApiPresent()) {
                // Diagnostic hook (--auto-jailbreak): the worker waits for the agent.
                g_autoJailbreakStarted = true;
                if (StartTask(L"Джейлбрейк Cydia", []() { JailbreakWorker(); })) {
                    HostLog("jailbreak: started (auto)");
                }
            }
            if (g_diagCrash && g_qemuStarted.load() && !g_qemuExited.load() &&
                !TaskIsBusy() && !g_diagCrashStarted && AgentApiPresent()) {
                g_diagCrashStarted = true;
                if (StartTask(L"Cydia diagnostics", []() { DiagCrashWorker(); })) {
                    HostLog("diag: started (auto)");
                }
            }

            std::wstring status = GetStatusText();
            if (status != g_statusShown) {
                g_statusShown = status;
                RECT tr = TopBarRectPx();
                InvalidateRect(hwnd, &tr, FALSE);
                if (!g_iosUp || g_qemuExited.load()) {
                    RECT sr = ScreenRectPx();
                    InvalidateRect(hwnd, &sr, FALSE);
                }
            }

            // Background task progress/result changes (caption, percent, done).
            const TaskView tv = GetTaskView();
            if (tv.version != g_taskSeenVersion) {
                g_taskSeenVersion = tv.version;
                RECT ar = ActionBarRectPx();
                InvalidateRect(hwnd, &ar, FALSE);
            }

            // Diagnostics automation: periodic real-frame dumps and timed exit.
            int el2 = ElapsedSec();
            if (g_shotEverySec > 0 && !g_frame.empty() && el2 >= g_lastShotSec + g_shotEverySec) {
                g_lastShotSec = el2;
                SaveShot(el2, L"frame");
            }
            if (g_quitAfterSec > 0 && el2 >= g_quitAfterSec) {
                HostLog("auto-quit after %d s", el2);
                g_quitAfterSec = 0;
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
            }
        }
        return 0;

    case WM_MOUSEMOVE:
        OnMouseMove(hwnd, (float)GET_X_LPARAM(lParam), (float)GET_Y_LPARAM(lParam));
        return 0;

    case WM_LBUTTONDOWN:
        g_pressed = true;
        SetCapture(hwnd);
        OnLButtonDown(hwnd, (float)GET_X_LPARAM(lParam), (float)GET_Y_LPARAM(lParam));
        return 0;

    case WM_LBUTTONUP:
        g_pressed = false;
        if (GetCapture() == hwnd) ReleaseCapture();
        OnLButtonUp(hwnd, (float)GET_X_LPARAM(lParam), (float)GET_Y_LPARAM(lParam));
        return 0;

    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) {
            POINT pt; GetCursorPos(&pt); ScreenToClient(hwnd, &pt);
            float lx = pt.x / g_scale, ly = pt.y / g_scale;
            int hv = g_touchActive ? g_hover : HitTest(lx, ly);
            bool hand = (g_view == VIEW_DEVICE)
                            ? (hv == HV_SCREEN || hv == HV_HOME || hv == HV_BACK || hv == HV_IPA || hv == HV_JB)
                            : (hv == HV_LAUNCH || hv == HV_EXIT || hv == HV_CONNECT || hv == HV_APK ||
                               (hv >= HV_CARD0 && hv < HV_CARD0 + kModelCount));
            SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;

    case WM_KEYDOWN:
        if (wParam == 'H' && g_view == VIEW_DEVICE) {
            PressHome();
            return 0;
        }
        if (wParam == VK_F12) {
            SaveShot(ElapsedSec(), L"manual");
            return 0;
        }
        break;

    case WM_CLOSE:
        RequestQuit();
        return 0;

    case WM_DPICHANGED: {
        UINT ndpi = HIWORD(wParam);
        if (ndpi > 0) g_scale = ndpi / 96.0f;
        RECT* pr = (RECT*)lParam;
        if (pr) SetWindowPos(hwnd, nullptr, pr->left, pr->top, pr->right - pr->left, pr->bottom - pr->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(hwnd, nullptr, TRUE);
        return 0;
    }

    case WM_DESTROY:
        KillTimer(hwnd, TIMER_STATUS);
        StopTask();
        StopVm(3000);
        g_hwnd = nullptr;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------

static bool HasArg(const wchar_t* flag) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool found = false;
    if (argv) {
        for (int i = 0; i < argc; ++i) {
            if (_wcsicmp(argv[i], flag) == 0) { found = true; break; }
        }
        LocalFree(argv);
    }
    return found;
}

static bool ArgValueW(const wchar_t* flag, std::wstring& out) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool found = false;
    if (argv) {
        std::wstring prefix = std::wstring(flag) + L"=";
        for (int i = 1; i < argc && !found; ++i) {
            if (_wcsicmp(argv[i], flag) == 0 && i + 1 < argc) {
                out = argv[i + 1];
                found = true;
            } else if (_wcsnicmp(argv[i], prefix.c_str(), prefix.size()) == 0) {
                out = argv[i] + prefix.size();
                found = true;
            }
        }
        LocalFree(argv);
    }
    return found;
}

static int ArgIntW(const wchar_t* flag, int def) {
    std::wstring v;
    if (!ArgValueW(flag, v) || v.empty()) return def;
    return _wtoi(v.c_str());
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int nCmdShow) {
    g_hinst = hInst;

    if (!HasArg(L"--no-console")) ConsoleInit();

    // GDI+ is used by the companion stream to JPEG-encode frames for the phone.
    Gdiplus::GdiplusStartupInput gdipInput;
    ULONG_PTR gdipToken = 0;
    Gdiplus::GdiplusStartup(&gdipToken, &gdipInput, nullptr);

    // Per-monitor DPI awareness (Windows 10 1607+)
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    UINT dpi = GetDpiForSystem();
    g_scale = dpi > 0 ? (float)dpi / 96.0f : 1.0f;

    EnsureDirW(DataRootW());
    EnsureDirW(InstanceDirW());
    g_logPath = JoinPathW(InstanceDirW(), L"host.log");

    ArgValueW(L"--shot-dir", g_shotDir);
    g_shotEverySec = ArgIntW(L"--shot-every", 0);
    g_quitAfterSec = ArgIntW(L"--quit-after", 0);
    g_autoJailbreak = HasArg(L"--auto-jailbreak");
    g_diagCrash = HasArg(L"--diag-crash");
    g_noRemote = HasArg(L"--no-remote");
    {
        // Inherited from a relaunched launcher: keep the phone paired.
        std::wstring pairArg;
        if (ArgValueW(L"--pair-code", pairArg)) {
            std::string digits;
            for (wchar_t c : pairArg) if (c >= L'0' && c <= L'9' && digits.size() < 6) digits.push_back((char)c);
            if (digits.size() == 6) RemotePresetCode(digits);
        }
    }

    EvaluateDevicePrepared();
    HostLog("LightTouch host started (console=%d, scale=%.2f, dpi=%u)", (int)(g_consoleOut != nullptr), g_scale, dpi);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"LightTouchEmulatorWnd";
    RegisterClassExW(&wc);

    RECT rc = { 0, 0, (LONG)(LOGICAL_W * g_scale), (LONG)(LOGICAL_H * g_scale) };
    AdjustWindowRectExForDpi(&rc, kWindowStyle, FALSE, 0, dpi);
    int winW = rc.right - rc.left, winH = rc.bottom - rc.top;

    int screenW = GetSystemMetrics(SM_CXSCREEN), screenH = GetSystemMetrics(SM_CYSCREEN);
    if (winW > screenW - 40 || winH > screenH - 80) {
        float fit = std::min((float)(screenW - 40) / winW, (float)(screenH - 80) / winH);
        winW = (int)(winW * fit); winH = (int)(winH * fit);
    }
    int x = (screenW - winW) / 2, y = (screenH - winH) / 2;

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"LightTouch — эмулятор iPhone", kWindowStyle,
                                x, y, winW, winH, nullptr, nullptr, hInst, nullptr);
    if (!hwnd) {
        HostLog("CreateWindowExW failed: %lu", GetLastError());
        return 1;
    }
    g_hwnd = hwnd;

    ShowWindow(hwnd, g_diagCrash ? SW_HIDE : nCmdShow);
    UpdateWindow(hwnd);

    // Companion phone service (discovery + pairing + live screen) is always on.
    if (!g_noRemote) RemoteStart();

    if (!HasArg(L"--no-console")) {
        g_tailStop.store(false);
        g_tailThread = std::thread(SerialTailThread);
    }

    bool forceLauncher = HasArg(L"--launcher");
    if (HasArg(L"--autostart") && !forceLauncher) {
        EvaluateDevicePrepared();
        if (g_devicePrepared && g_hasQemuDll) StartDevice();
        else HostLog("--autostart ignored: device not prepared or qemu-arm.dll missing");
    } else if (g_codeEdit) {
        SetFocus(g_codeEdit); // let the user type the phone code right away
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_tailStop.store(true);
    if (g_tailThread.joinable()) g_tailThread.join();
    StopTask();
    StopVm(1000);
    RemoteStop();
    CleanupSplashResources();
    FreeBackbuffer();
    for (auto& kv : g_gdiFonts) if (kv.second) DeleteObject(kv.second);
    g_gdiFonts.clear();
    for (auto& kv : g_icons) if (kv.second) DeleteObject(kv.second);
    g_icons.clear();
    if (g_codeEditFont) { DeleteObject(g_codeEditFont); g_codeEditFont = nullptr; }
    if (gdipToken) Gdiplus::GdiplusShutdown(gdipToken);
    if (g_consoleOut) { CloseHandle(g_consoleOut); g_consoleOut = nullptr; }
    return 0;
}
