// MMOD-Trainer.exe: a standalone trainer. On its own it does nothing; MMOD's File > Export trainer
// copies it with a list of cheats added at the end (see mmod/core/trainer.hpp), and that copy is a
// trainer for one game: it waits for the game, then switches cheats on and off with checkboxes or
// hotkeys. A plain Win32 window and the C runtime built in, so the trainer is a single file.

#include <windows.h>
#include <commctrl.h>

#include <algorithm>
#include <memory>
#include <span>
#include <string>

#include <mmod/core/trainer.hpp>
#include <mmod/core/value.hpp>

#include "runtime.hpp"

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {

using mmod::trainer::Cheat;
using mmod::trainer::Runtime;

constexpr UINT_PTR kTimer = 1;
constexpr UINT kSync = WM_APP + 1;
enum : int { kList = 100, kLog = 101, kLicences = 102 };

std::wstring wide(const std::string& text) {
    if (text.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
    return out;
}

// The licences built into the trainer (the NOTICES resource), in a window of their own.
LRESULT CALLBACK textProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_SIZE) {
        if (HWND edit = GetWindow(hwnd, GW_CHILD)) MoveWindow(edit, 0, 0, LOWORD(lParam), HIWORD(lParam), TRUE);
        return 0;
    }
    if (message == WM_DESTROY) {
        if (auto font = reinterpret_cast<HFONT>(GetWindowLongPtrW(hwnd, GWLP_USERDATA))) DeleteObject(font);
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

void showLicences(HWND owner, HINSTANCE instance) {
    std::wstring text = L"(The licence texts are missing from this trainer.)";
    if (HRSRC res = FindResourceW(instance, L"NOTICES", MAKEINTRESOURCEW(10))) {  // RT_RCDATA
        if (HGLOBAL data = LoadResource(instance, res)) {
            const auto* bytes = static_cast<const char*>(LockResource(data));
            const std::string utf8(bytes, SizeofResource(instance, res));
            text.clear();
            for (const wchar_t ch : wide(utf8)) {
                if (ch == L'\n') text += L'\r';
                if (ch != L'\r') text += ch;
            }
        }
    }
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{sizeof wc};
        wc.lpfnWndProc = textProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(instance, L"IDI_ICON1");
        wc.lpszClassName = L"MMODTrainerText";
        RegisterClassExW(&wc);
        registered = true;
    }
    const int dpi = static_cast<int>(GetDpiForWindow(owner));
    HWND window = CreateWindowExW(0, L"MMODTrainerText", L"Licences", WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT,
                                  CW_USEDEFAULT, MulDiv(640, dpi, 96), MulDiv(520, dpi, 96), owner, nullptr, instance, nullptr);
    if (!window) return;
    HWND edit = CreateWindowExW(0, WC_EDITW, L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY, 0, 0, 0, 0,
                                window, nullptr, instance, nullptr);
    NONCLIENTMETRICSW metrics{sizeof metrics};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof metrics, &metrics, 0, static_cast<UINT>(dpi));
    HFONT font = CreateFontIndirectW(&metrics.lfMessageFont);
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(font));
    SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    SendMessageW(edit, EM_SETLIMITTEXT, 1 << 20, 0);
    SetWindowTextW(edit, text.c_str());
    RECT r;
    GetClientRect(window, &r);
    MoveWindow(edit, 0, 0, r.right, r.bottom, TRUE);
}

struct Window {
    std::unique_ptr<Runtime> runtime;
    HWND hwnd = nullptr;
    HWND title = nullptr;
    HWND status = nullptr;
    HWND list = nullptr;
    HWND log = nullptr;
    HWND footer = nullptr;
    HWND licences = nullptr;
    HFONT font = nullptr;
    HFONT titleFont = nullptr;
    HBRUSH background = nullptr;
    UINT dpi = 96;
    bool syncing = false;  // the checkboxes are being set to match the runtime

    int px(int value) const { return MulDiv(value, static_cast<int>(dpi), 96); }

    void makeFonts() {
        HFONT oldFont = font;
        HFONT oldTitle = titleFont;
        NONCLIENTMETRICSW metrics{sizeof metrics};
        SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof metrics, &metrics, 0, dpi);
        font = CreateFontIndirectW(&metrics.lfMessageFont);
        LOGFONTW big = metrics.lfMessageFont;
        big.lfHeight = big.lfHeight * 3 / 2;
        big.lfWeight = FW_SEMIBOLD;
        titleFont = CreateFontIndirectW(&big);
        for (HWND h : {status, list, log, footer, licences}) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        SendMessageW(title, WM_SETFONT, reinterpret_cast<WPARAM>(titleFont), TRUE);
        ListView_SetColumnWidth(list, 1, px(110));
        ListView_SetColumnWidth(list, 2, px(110));
        if (oldFont) DeleteObject(oldFont);  // only once nothing uses them
        if (oldTitle) DeleteObject(oldTitle);
    }

    void layout() {
        RECT r;
        GetClientRect(hwnd, &r);
        const int w = r.right - px(24);
        const int x = px(12);
        int y = px(10);
        MoveWindow(title, x, y, w, px(30), TRUE);
        y += px(34);
        MoveWindow(status, x, y, w, px(36), TRUE);
        y += px(40);
        const int logHeight = px(90);
        const int footerHeight = px(26);
        const int listHeight = std::max(px(60), static_cast<int>(r.bottom) - y - logHeight - footerHeight - px(28));
        MoveWindow(list, x, y, w, listHeight, TRUE);
        y += listHeight + px(8);
        MoveWindow(log, x, y, w, logHeight, TRUE);
        y += logHeight + px(6);
        const int button = px(90);
        MoveWindow(footer, x, y + px(4), w - button - px(8), footerHeight - px(4), TRUE);
        MoveWindow(licences, x + w - button, y, button, footerHeight, TRUE);
        ListView_SetColumnWidth(list, 0, std::max(px(80), w - px(224) - GetSystemMetricsForDpi(SM_CXVSCROLL, dpi)));
    }

    void addLog(const std::string& text) {
        const std::wstring line = wide(text) + L"\r\n";
        if (GetWindowTextLengthW(log) > 200000) SetWindowTextW(log, L"");
        const int end = GetWindowTextLengthW(log);
        SendMessageW(log, EM_SETSEL, end, end);
        SendMessageW(log, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(line.c_str()));
    }

    void sync() {
        SetWindowTextW(status, wide(runtime->status()).c_str());
        syncing = true;
        for (std::size_t i = 0; i < runtime->spec().cheats.size(); ++i) {
            ListView_SetCheckState(list, static_cast<int>(i), runtime->isOn(i));
        }
        syncing = false;
    }

    void fill() {
        const auto& cheats = runtime->spec().cheats;
        for (std::size_t i = 0; i < cheats.size(); ++i) {
            const Cheat& c = cheats[i];
            std::wstring name = wide(c.name);
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = static_cast<int>(i);
            item.pszText = name.data();
            ListView_InsertItem(list, &item);
            std::wstring value;
            if (c.kind == Cheat::Kind::Value) {
                const auto* b = reinterpret_cast<const std::byte*>(c.bytes.data());
                value = wide(mmod::format_value(c.type, std::span<const std::byte>(b, c.bytes.size())));
            } else {
                value = c.kind == Cheat::Kind::Lua ? L"(Lua script)" : L"(code change)";
            }
            ListView_SetItemText(list, static_cast<int>(i), 1, value.data());
            std::wstring key = c.hotkey.empty() ? std::wstring(L"—") : wide(c.hotkey);
            ListView_SetItemText(list, static_cast<int>(i), 2, key.data());
        }
    }

    void create(HINSTANCE instance) {
        title = CreateWindowExW(0, WC_STATICW, wide(runtime->spec().title).c_str(), WS_CHILD | WS_VISIBLE | SS_NOPREFIX,
                                0, 0, 0, 0, hwnd, nullptr, instance, nullptr);
        status = CreateWindowExW(0, WC_STATICW, L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX, 0, 0, 0, 0, hwnd, nullptr,
                                 instance, nullptr);
        list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS, 0, 0,
                               0, 0, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kList)), instance, nullptr);
        ListView_SetExtendedListViewStyle(list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        const wchar_t* headers[] = {L"Cheat", L"Value", L"Hotkey"};
        for (int c = 0; c < 3; ++c) {
            LVCOLUMNW column{};
            column.mask = LVCF_TEXT | LVCF_WIDTH;
            column.cx = 100;
            column.pszText = const_cast<wchar_t*>(headers[c]);
            ListView_InsertColumn(list, c, &column);
        }
        log = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDITW, L"",
                              WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, 0, 0, 0,
                              0, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kLog)), instance, nullptr);
        SendMessageW(log, EM_SETLIMITTEXT, 1 << 20, 0);
        footer = CreateWindowExW(0, WC_STATICW,
                                 L"Made with MMOD, for single-player and offline games.",
                                 WS_CHILD | WS_VISIBLE | SS_NOPREFIX | SS_ENDELLIPSIS, 0, 0, 0, 0, hwnd, nullptr, instance, nullptr);
        licences = CreateWindowExW(0, WC_BUTTONW, L"Licences", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 0, 0,
                                   hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kLicences)), instance, nullptr);
        dpi = GetDpiForWindow(hwnd);
        makeFonts();
        fill();
        runtime->setLog([this](const std::string& text) { addLog(text); });
        // A sound for each hotkey press: high for on, low for off, the Windows error sound if it
        // didn't work. Beep() waits, so it runs off the window's thread.
        runtime->setHotkeyUsed([](std::size_t, bool on, bool ok) {
            if (!ok) {
                MessageBeep(MB_ICONWARNING);
                return;
            }
            CloseHandle(CreateThread(nullptr, 0, [](void* high) -> DWORD {
                Beep(high ? 880 : 440, 90);
                return 0;
            }, on ? reinterpret_cast<void*>(1) : nullptr, 0, nullptr));
        });
        addLog("Tick a cheat to switch it on, or press its hotkey in the game (hotkeys pause while this window is in front). "
               "Closing the trainer switches every cheat off. Back up your saves first.");
        runtime->poll();
        sync();
        layout();
        SetTimer(hwnd, kTimer, 50, nullptr);
    }
};

LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* w = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_NCCREATE: {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        w = static_cast<Window*>(create->lpCreateParams);
        w->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(w));
        break;
    }
    case WM_CREATE:
        w->create(reinterpret_cast<CREATESTRUCTW*>(lParam)->hInstance);
        return 0;
    case WM_SIZE:
        if (w && w->list) w->layout();
        return 0;
    case WM_DPICHANGED: {
        w->dpi = HIWORD(wParam);
        w->makeFonts();
        const auto* r = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        w->layout();  // also when the size stayed the same
        return 0;
    }
    case WM_GETMINMAXINFO:
        if (w) {
            auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
            info->ptMinTrackSize = {w->px(380), w->px(320)};
        }
        return 0;
    case WM_CTLCOLORSTATIC:
        if (reinterpret_cast<HWND>(lParam) != w->log) {
            SetBkMode(reinterpret_cast<HDC>(wParam), TRANSPARENT);
            return reinterpret_cast<LRESULT>(w->background);
        }
        break;
    case WM_TIMER:
        if (wParam == kTimer) {
            w->runtime->setHotkeysEnabled(GetForegroundWindow() != hwnd);
            if (w->runtime->poll()) w->sync();
        }
        return 0;
    case WM_NOTIFY: {
        const auto* header = reinterpret_cast<const NMHDR*>(lParam);
        if (header->idFrom == kList && header->code == LVN_ITEMCHANGED && !w->syncing) {
            const auto* change = reinterpret_cast<const NMLISTVIEW*>(lParam);
            const UINT before = change->uOldState & LVIS_STATEIMAGEMASK;
            const UINT after = change->uNewState & LVIS_STATEIMAGEMASK;
            if ((change->uChanged & LVIF_STATE) && before && after && before != after && change->iItem >= 0) {
                const bool on = ListView_GetCheckState(w->list, change->iItem) != 0;
                std::string why;
                if (!w->runtime->set(static_cast<std::size_t>(change->iItem), on, &why)) w->addLog(why);
                PostMessageW(hwnd, kSync, 0, 0);  // not from inside the list's own notification
            }
        }
        break;
    }
    case kSync:
        w->sync();
        return 0;
    case WM_COMMAND:
        if (LOWORD(wParam) == kLicences) {
            showLicences(hwnd, reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE)));
            return 0;
        }
        break;
    case WM_CLOSE:
        KillTimer(hwnd, kTimer);
        w->runtime->allOff();
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    INITCOMMONCONTROLSEX controls{sizeof controls, ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);

    wchar_t self[MAX_PATH * 4];
    GetModuleFileNameW(nullptr, self, static_cast<DWORD>(std::size(self)));
    std::string error;
    auto spec = mmod::trainer::embedded_spec(self, &error);
    if (!spec) {
        const std::wstring text = error.empty()
                                      ? std::wstring(L"This is MMOD's trainer program. To make a trainer for a game, open "
                                                     L"your project in MMOD and use File > Export trainer.")
                                      : wide(error);
        MessageBoxW(nullptr, text.c_str(), L"MMOD Trainer", error.empty() ? MB_ICONINFORMATION : MB_ICONERROR);
        return error.empty() ? 0 : 1;
    }

    Window window;
    window.runtime = std::make_unique<Runtime>(std::move(*spec));
    window.background = GetSysColorBrush(COLOR_WINDOW);

    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = windowProc;
    wc.hInstance = instance;
    wc.hIcon = LoadIconW(instance, L"IDI_ICON1");
    wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = window.background;
    wc.lpszClassName = L"MMODTrainer";
    RegisterClassExW(&wc);

    const UINT dpi = GetDpiForSystem();
    const std::wstring title = wide(window.runtime->spec().title);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, title.c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                MulDiv(520, static_cast<int>(dpi), 96), MulDiv(460, static_cast<int>(dpi), 96), nullptr,
                                nullptr, instance, &window);
    if (!hwnd) return 1;
    ShowWindow(hwnd, show);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    window.runtime.reset();
    if (window.font) DeleteObject(window.font);
    if (window.titleFont) DeleteObject(window.titleFont);
    return 0;
}
