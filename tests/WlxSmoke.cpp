// Run with an isolated plugin, a KML containing a polygon and an invalid KML.
// The test INI should enable the profile, disable tiles and use --do-not-fetch-elevation.
#include <windows.h>
#include <cassert>
#include <cstdio>

static int summaries = 0;
static LRESULT CALLBACK CloseTestDialogs(int code, WPARAM w, LPARAM l) {
    if (code == HCBT_CREATEWND) {
        wchar_t name[80]{};
        HWND dialog = reinterpret_cast<HWND>(w);
        GetClassNameW(dialog, name, 80);
        if (wcscmp(name, L"GPXListerSummaryDialog") == 0) {
            ++summaries;
            PostMessageW(dialog, WM_CLOSE, 0, 0);
        }
        if (wcscmp(name, L"#32770") == 0) {
            std::fputs("Unexpected modal dialog\n", stderr);
            ExitProcess(3);
        }
    }
    return CallNextHookEx(nullptr, code, w, l);
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 4) return 2;
    HMODULE plugin = LoadLibraryW(argv[1]);
    assert(plugin);
    auto load = reinterpret_cast<HWND(WINAPI*)(HWND, WCHAR*, int)>(GetProcAddress(plugin, "ListLoadW"));
    auto next = reinterpret_cast<int(WINAPI*)(HWND, HWND, WCHAR*, int)>(GetProcAddress(plugin, "ListLoadNextW"));
    auto close = reinterpret_cast<void(WINAPI*)(HWND)>(GetProcAddress(plugin, "ListCloseWindow"));
    assert(load && next && close);
    auto hook = SetWindowsHookExW(WH_CBT, CloseTestDialogs, nullptr, GetCurrentThreadId());
    assert(hook);
    HWND parent = CreateWindowW(L"STATIC", L"", WS_POPUP, -4000, -4000, 1000, 700,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    assert(parent);
    HWND view = load(parent, argv[2], 0);
    assert(view);
    auto hover = [&]() {
        SendMessageW(view, WM_MOUSEMOVE, 0, MAKELPARAM(550, 645));
        return (SendMessageW(view, WM_APP + 31, 0, 0) & 4) != 0;
    };
    assert(hover());
    auto click = [&](int x, int keys) {
        SendMessageW(view, WM_LBUTTONDOWN, MK_LBUTTON | keys, MAKELPARAM(x, 645));
        SendMessageW(view, WM_LBUTTONUP, keys, MAKELPARAM(x, 645));
    };
    click(800, MK_CONTROL);
    assert(summaries == 0);
    click(200, 0);
    assert(summaries == 1);
    SendMessageW(view, WM_KEYDOWN, 'I', 0);
    assert(summaries == 2);
    click(200, MK_CONTROL);
    assert(summaries == 2);
    click(800, MK_CONTROL);
    assert(summaries == 3);
    click(800, MK_CONTROL);
    click(200, MK_CONTROL);
    assert(summaries == 4);
    assert(next(parent, view, argv[3], 0) == 0 && !hover());
    assert(next(parent, view, argv[2], 0) == 0 && hover());
    close(view);
    view = load(parent, argv[3], 0);
    assert(view && !hover());
    close(view);
    DestroyWindow(parent);
    UnhookWindowsHookEx(hook);
    FreeLibrary(plugin);
    std::puts("WLX loading, reverse range, summary, invalid KML and reload passed");
}
