// SPDX-License-Identifier: MIT
// Windows 桌面测试窗口不会抢占焦点，通过继承的 Agent 管道输出 JSON 样本。编译命令：x86_64-w64-mingw32-gcc -Os -s -municode -mwindows frame-probe.c -o SharedDesktopFrameProbe.exe -lgdi32 -luser32 -lshell32 -lwinmm
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <mmsystem.h>
#include <stdlib.h>
#include <wchar.h>

static BOOL running = TRUE;
static HWND window;
static HDC memory;
static LARGE_INTEGER frequency;
static char test_id[80];

static double now_seconds(void) {
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    return (double)counter.QuadPart / (double)frequency.QuadPart;
}

static void report(const char *json) {
    DWORD written;
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!WriteFile(output, json, (DWORD)lstrlenA(json), &written, NULL)) running = FALSE;
}

static void failure(const char *message) {
    char json[512];
    wsprintfA(json, "{\"id\":\"%s\",\"type\":\"error\",\"message\":\"%s\"}\n", test_id, message);
    report(json);
}

static void sample(const char *type, double fps, double average, unsigned int frames, double elapsed) {
    char json[512];
    int f = (int)(fps * 1000.0 + 0.5), a = (int)(average * 1000.0 + 0.5), ms = (int)(elapsed * 1000.0);
    wsprintfA(json, "{\"id\":\"%s\",\"type\":\"%s\",\"fps\":%d.%03d,\"averageFps\":%d.%03d,\"frames\":%u,\"elapsedMs\":%d}\n",
        test_id, type, f / 1000, f % 1000, a / 1000, a % 1000, frames, ms);
    report(json);
}

static void paint(HDC destination) { BitBlt(destination, 0, 0, 320, 176, memory, 0, 0, SRCCOPY); }

static LRESULT CALLBACK procedure(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_CLOSE) { running = FALSE; return 0; }
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        if (memory) paint(dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, PWSTR arguments, int show) {
    (void)previous; (void)arguments; (void)show;
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    int expected_width = 0, expected_height = 0, seconds = 15;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (lstrcmpW(argv[i], L"--id") == 0) {
            int length = lstrlenW(argv[i + 1]);
            if (length < 1 || length > 64) { LocalFree(argv); return 2; }
            for (int j = 0; j < length; j++) {
                WCHAR c = argv[i + 1][j];
                if (!((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'-')) { LocalFree(argv); return 2; }
                test_id[j] = (char)c;
            }
        } else if (lstrcmpW(argv[i], L"--width") == 0) expected_width = _wtoi(argv[i + 1]);
        else if (lstrcmpW(argv[i], L"--height") == 0) expected_height = _wtoi(argv[i + 1]);
        else if (lstrcmpW(argv[i], L"--seconds") == 0) seconds = _wtoi(argv[i + 1]);
    }
    LocalFree(argv);
    if (!test_id[0] || seconds < 1 || seconds > 60) return 2;
    QueryPerformanceFrequency(&frequency);
    // Windows 启用显示缩放时，标记位置仍须使用物理像素坐标。
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    typedef BOOL (WINAPI *DpiContextFn)(HANDLE);
    DpiContextFn set_context = (DpiContextFn)(void *)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
    if (!set_context || !set_context((HANDLE)-4)) SetProcessDPIAware();
    int width = GetSystemMetrics(SM_CXVIRTUALSCREEN), height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    int origin_x = GetSystemMetrics(SM_XVIRTUALSCREEN), origin_y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    if (expected_width != width || expected_height != height) {
        width = GetSystemMetrics(SM_CXSCREEN); height = GetSystemMetrics(SM_CYSCREEN);
        origin_x = origin_y = 0;
    }
    if (width != expected_width || height != expected_height || width < 400 || height < 260) {
        char reason[256];
        wsprintfA(reason,"Capture %dx%d; primary %dx%d; virtual %dx%d at %d,%d.",expected_width,expected_height,
            GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN),GetSystemMetrics(SM_CXVIRTUALSCREEN),GetSystemMetrics(SM_CYVIRTUALSCREEN),GetSystemMetrics(SM_XVIRTUALSCREEN),GetSystemMetrics(SM_YVIRTUALSCREEN));
        failure(reason); return 3;
    }
    // 即使虚拟桌面的原点为负，也要把标记放在主显示器内。
    int left = (origin_x < 0 ? -origin_x : 0) + 32;
    left = ((left + 31) / 32) * 32;
    int top = (origin_y < 0 ? -origin_y : 0) + 64;
    top = ((top + 31) / 32) * 32;
    if (left + 320 > width || top + 176 > height) { left = 32; top = 64; }
    WNDCLASSW cls = {0};
    cls.lpfnWndProc = procedure; cls.hInstance = instance; cls.lpszClassName = L"SharedDesktopFrameProbe";
    cls.hCursor = LoadCursorW(NULL, IDC_ARROW);
    if (!RegisterClassW(&cls)) { failure("Cannot register the test window."); return 4; }
    window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, cls.lpszClassName,
        L"Shared Desktop FPS Test", WS_POPUP, origin_x + left, origin_y + top, 320, 176, NULL, NULL, instance, NULL);
    if (!window) { failure("Cannot create a window in the interactive desktop."); return 4; }
    HDC screen = GetDC(window);
    memory = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, 320, 176);
    if (!memory || !bitmap) { failure("Cannot allocate the test framebuffer."); return 5; }
    HGDIOBJ previous_bitmap = SelectObject(memory, bitmap);
    SelectObject(memory, GetStockObject(DEFAULT_GUI_FONT));
    SetBkMode(memory, TRANSPARENT); SetTextColor(memory, RGB(255,255,255));
    HBRUSH background = CreateSolidBrush(RGB(22,53,44)), accent = CreateSolidBrush(RGB(115,214,172));
    int refresh = GetDeviceCaps(screen, VREFRESH);
    double target = (refresh > 1 ? refresh : 60);
    if (target > 120) target = 120;
    char json[512];
    wsprintfA(json, "{\"id\":\"%s\",\"type\":\"ready\",\"marker\":{\"x\":%d,\"y\":%d,\"size\":32},\"screenRefreshHz\":%d}\n", test_id, left + 32, top + 64, refresh > 1 ? refresh : 0);
    report(json);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    timeBeginPeriod(1);
    double started = now_seconds(), sampled_at = started, fps = 0;
    unsigned int frames = 0, sample_frames = 0;
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    while (running) {
        MSG message;
        while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); }
        if (!running) break;
        DWORD available = 0;
        if (PeekNamedPipe(input, NULL, 0, NULL, &available, NULL) && available) { running = FALSE; break; }
        double now = now_seconds();
        if (now - started >= seconds) break;
        RECT all = {0,0,320,176}; FillRect(memory, &all, background);
        RECT bar = {88 + (int)(frames % 200),64,100 + (int)(frames % 200),128}; FillRect(memory, &bar, accent);
        unsigned int gray = (frames & 255) ^ ((frames & 255) >> 1);
        for (int bit = 0; bit < 16; bit++) {
            BOOL white = ((gray >> (bit % 8)) & 1) ^ (bit >= 8);
            RECT cell = {32 + (bit % 4) * 8,64 + (bit / 4) * 8,40 + (bit % 4) * 8,72 + (bit / 4) * 8};
            FillRect(memory, &cell, (HBRUSH)GetStockObject(white ? WHITE_BRUSH : BLACK_BRUSH));
        }
        TextOutA(memory,16,12,"DESKTOP FRAME TEST / WINDOWS",28);
        char label[128]; int scaled = (int)(fps * 10.0 + 0.5);
        wsprintfA(label,"Generated: %d.%d FPS",scaled / 10,scaled % 10);
        TextOutA(memory,16,34,label,lstrlenA(label));
        wsprintfA(label,"Auto close: %ds | No input injected",seconds);
        TextOutA(memory,16,146,label,lstrlenA(label));
        paint(screen); GdiFlush(); frames++;
        now = now_seconds();
        if (now - sampled_at >= 1.0) {
            fps = (frames - sample_frames) / (now - sampled_at);
            sample("sample",fps,frames / (now - started),frames,now - started);
            sampled_at = now; sample_frames = frames;
        }
        double deadline = started + ((int)((now_seconds() - started) * target) + 1) / target;
        while (running && now_seconds() < deadline) Sleep(1);
    }
    double elapsed = now_seconds() - started;
    if (elapsed > 0) sample("complete",frames / elapsed,frames / elapsed,frames,elapsed);
    timeEndPeriod(1);
    ReleaseDC(window, screen); SelectObject(memory, previous_bitmap); DeleteObject(bitmap); DeleteDC(memory); memory = NULL;
    DeleteObject(background); DeleteObject(accent); DestroyWindow(window);
    return 0;
}
