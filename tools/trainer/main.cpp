// MMOD-Trainer.exe: a standalone trainer. On its own it does nothing; MMOD's File > Export trainer
// copies it with a list of cheats added at the end (see mmod/core/trainer.hpp), and that copy is a
// trainer for one game: it waits for the game, then switches cheats on and off with checkboxes or
// hotkeys. A plain Win32 window and the C runtime built in, so the trainer is a single file.

#include <windows.h>
#include <commctrl.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <cstdlib>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <mmod/core/helper.hpp>
#include <mmod/core/trainer.hpp>
#include <mmod/core/value.hpp>
#include <mmod/scripting/gamepad.hpp>

#include "runtime.hpp"

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {

using mmod::trainer::Cheat;
using mmod::trainer::Runtime;

constexpr UINT_PTR kTimer = 1;
constexpr UINT kSync = WM_APP + 1;
enum : int {
    kList = 100, kLog = 101, kLicences = 102, kChangeKey = 103, kNoKey = 104, kDefaultKey = 105, kCancelKey = 106,
    kChoice = 107, kEditValue = 108, kValueOk = 109, kValueCancel = 110,
};

std::wstring wide(const std::string& text) {
    if (text.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
    return out;
}

std::string utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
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

// Writes a resource built into the trainer to `file` (once: kept if it's already there).
bool extract(const wchar_t* resource, const std::filesystem::path& file) {
    HRSRC found = FindResourceW(nullptr, resource, MAKEINTRESOURCEW(10));  // RT_RCDATA
    HGLOBAL loaded = found ? LoadResource(nullptr, found) : nullptr;
    const auto* bytes = loaded ? static_cast<const std::uint8_t*>(LockResource(loaded)) : nullptr;
    const DWORD size = found ? SizeofResource(nullptr, found) : 0;
    if (!bytes || size < 2) return false;
    std::error_code ec;
    if (std::filesystem::exists(file, ec) && std::filesystem::file_size(file, ec) == size) return true;
    std::filesystem::create_directories(file.parent_path(), ec);
    const auto partial = std::filesystem::path(file.wstring() + L".partial");
    HANDLE out = CreateFileW(partial.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) return std::filesystem::exists(file, ec);
    DWORD written = 0;
    const bool ok = WriteFile(out, bytes, size, &written, nullptr) && written == size;
    CloseHandle(out);
    if (!ok || !MoveFileExW(partial.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(partial.c_str());
        return std::filesystem::exists(file, ec);  // (in use by a game: the one there is this one)
    }
    return true;
}

// MMOD's helper, built into the trainer (for cheats that run the game's functions): written to
// %TEMP%\MMOD\Trainer\ once (named after its size and contents) and loaded from there, with the
// 32-bit one for 32-bit games in x86\ next to it (see mmod::helper32_path). Empty if this trainer
// has none.
std::filesystem::path helperFile() {
    HRSRC found = FindResourceW(nullptr, L"HELPER", MAKEINTRESOURCEW(10));  // RT_RCDATA
    HGLOBAL loaded = found ? LoadResource(nullptr, found) : nullptr;
    const auto* bytes = loaded ? static_cast<const std::uint8_t*>(LockResource(loaded)) : nullptr;
    const DWORD size = found ? SizeofResource(nullptr, found) : 0;
    if (!bytes || size < 2) return {};
    std::uint64_t hash = 14695981039346656037ull;  // FNV-1a
    for (DWORD i = 0; i < size; ++i) hash = (hash ^ bytes[i]) * 1099511628211ull;
    wchar_t temp[MAX_PATH + 1];
    const DWORD length = GetTempPathW(MAX_PATH + 1, temp);
    if (length == 0 || length > MAX_PATH) return {};
    wchar_t name[64];
    swprintf_s(name, L"MMOD-Helper-%lu-%016llx.dll", size, static_cast<unsigned long long>(hash));
    const auto file = std::filesystem::path(temp) / L"MMOD" / L"Trainer" / name;
    if (!extract(L"HELPER", file)) return {};
    extract(L"HELPER32", mmod::helper32_path(file));  // (a trainer may have only the 64-bit one)
    return file;
}
// Where the hotkeys people change are kept: %APPDATA%\MMOD\Trainers\<title> (<game>).txt, so a
// trainer keeps them when it's moved or replaced by a newer copy of itself.
std::filesystem::path hotkeyFile(const mmod::trainer::Spec& spec) {
    wchar_t appData[MAX_PATH * 2];
    const DWORD length = GetEnvironmentVariableW(L"APPDATA", appData, static_cast<DWORD>(std::size(appData)));
    if (length == 0 || length >= std::size(appData)) return {};
    std::wstring name = wide(spec.title) + L" (" + spec.process + L")";
    for (wchar_t& ch : name) {
        if (ch < 32 || std::wstring_view(L"<>:\"/\\|?*").find(ch) != std::wstring_view::npos) ch = L'_';
    }
    return std::filesystem::path(appData) / L"MMOD" / L"Trainers" / (name + L".txt");
}

struct Window;

// The small window that asks for a cheat's new hotkey. Its keys are taken before any control sees
// them (see Window::chooseHotkey), so Tab, Space and Enter can be hotkeys too.
struct KeyChooser {
    Window* owner = nullptr;
    std::size_t index = 0;
    HWND hwnd = nullptr;
    HWND keys = nullptr;
    HWND note = nullptr;
    bool done = false;
    // Controller buttons: the ones held together so far (made the hotkey once all are let go),
    // and whether every button was up since the chooser opened.
    std::uint32_t padHeld = 0;
    bool padReady = false;
};

// The small window where the player types a cheat's values (the ones its maker let them change).
struct ValueEditor {
    Window* owner = nullptr;
    std::size_t index = 0;
    HWND hwnd = nullptr;
    HWND note = nullptr;
    std::vector<std::pair<std::size_t, HWND>> edits;  // value number in the cheat, its edit box
    bool done = false;
};

struct Window {
    std::unique_ptr<Runtime> runtime;
    std::filesystem::path hotkeys;  // where changed hotkeys are saved; empty: nowhere
    HWND change = nullptr;
    HWND settingLabel = nullptr;  // "Setting:" with the selected cheat's choices, and Change value…
    HWND choice = nullptr;
    HWND editValue = nullptr;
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
        for (HWND h : {status, list, log, footer, licences, change, settingLabel, choice, editValue}) {
            SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        }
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
        const int settingHeight = px(26);
        const int listHeight =
            std::max(px(60), static_cast<int>(r.bottom) - y - logHeight - footerHeight - settingHeight - px(36));
        MoveWindow(list, x, y, w, listHeight, TRUE);
        y += listHeight + px(6);
        const int labelWidth = px(60);
        const int editWidth = px(120);
        MoveWindow(settingLabel, x, y + px(4), labelWidth, settingHeight - px(4), TRUE);
        MoveWindow(choice, x + labelWidth, y, std::max(px(80), w - labelWidth - editWidth - px(8)), px(200), TRUE);
        MoveWindow(editValue, x + w - editWidth, y, editWidth, settingHeight, TRUE);
        y += settingHeight + px(8);
        MoveWindow(log, x, y, w, logHeight, TRUE);
        y += logHeight + px(6);
        const int button = px(90);
        const int changeButton = px(120);
        MoveWindow(change, x, y, changeButton, footerHeight, TRUE);
        MoveWindow(footer, x + changeButton + px(8), y + px(4), w - changeButton - button - px(16), footerHeight - px(4), TRUE);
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
            showValue(i);  // "100", or for several values "99, 0, 0"
            showHotkey(i);
        }
    }

    // The selected cheat's choices and whether its values can be typed.
    void showSetting() {
        const int row = selected();
        SendMessageW(choice, CB_RESETCONTENT, 0, 0);
        const Cheat* c = row >= 0 ? &runtime->spec().cheats[static_cast<std::size_t>(row)] : nullptr;
        const bool choices = c && !c->choices.empty();
        bool editable = false;
        if (c) {
            for (const auto& v : c->values) editable = editable || v.editable;
        }
        if (choices) {
            for (const auto& option : c->choices) {
                SendMessageW(choice, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(wide(option.label).c_str()));
            }
            const int picked = runtime->choice(static_cast<std::size_t>(row));
            if (picked < 0) {
                // A value of the player's own: shown as text above the list of choices.
                SendMessageW(choice, CB_INSERTSTRING, 0, reinterpret_cast<LPARAM>(L"(your own value)"));
                SendMessageW(choice, CB_SETCURSEL, 0, 0);
            } else {
                SendMessageW(choice, CB_SETCURSEL, picked, 0);
            }
        }
        EnableWindow(choice, choices);
        EnableWindow(editValue, editable);
    }

    void showValue(std::size_t i) {
        const Cheat& c = runtime->spec().cheats[i];
        std::wstring value = c.kind == Cheat::Kind::Value || c.kind == Cheat::Kind::Call ? wide(runtime->valueText(i))
                             : c.kind == Cheat::Kind::Lua ? std::wstring(L"(Lua script)")
                                                          : std::wstring(L"(code change)");
        ListView_SetItemText(list, static_cast<int>(i), 1, value.data());
    }

    void choicePicked() {
        const int row = selected();
        if (row < 0) return;
        const auto index = static_cast<std::size_t>(row);
        int picked = static_cast<int>(SendMessageW(choice, CB_GETCURSEL, 0, 0));
        if (runtime->choice(index) < 0) --picked;  // "(your own value)" is first
        if (picked < 0) return;
        std::string why;
        if (!runtime->setChoice(index, static_cast<std::size_t>(picked), &why)) addLog(why);
        showValue(index);
        showSetting();
    }

    void editValues(std::size_t index);
    bool applyValues(ValueEditor& e);

    void showHotkey(std::size_t i) {
        const std::string& key = runtime->spec().cheats[i].hotkey;
        std::wstring text = key.empty() ? std::wstring(L"—") : wide(key);
        ListView_SetItemText(list, static_cast<int>(i), 2, text.data());
    }

    int selected() const { return ListView_GetNextItem(list, -1, LVNI_SELECTED); }

    // A key went down in the chooser: Esc cancels, a modifier waits for the rest, anything else
    // makes the hotkey (with the modifiers held).
    void keyDown(KeyChooser& k, int vk) {
        if (vk == VK_ESCAPE) {
            k.done = true;
            return;
        }
        if (vk == VK_LCONTROL || vk == VK_RCONTROL) vk = VK_CONTROL;
        if (vk == VK_LSHIFT || vk == VK_RSHIFT) vk = VK_SHIFT;
        if (vk == VK_LMENU || vk == VK_RMENU) vk = VK_MENU;
        std::vector<int> keys;
        for (const int m : {VK_CONTROL, VK_SHIFT, VK_MENU}) {
            if (m == vk || (GetKeyState(m) & 0x8000)) keys.push_back(m);
        }
        const bool modifier = vk == VK_CONTROL || vk == VK_SHIFT || vk == VK_MENU;
        if (!modifier) keys.push_back(vk);
        const std::string name = mmod::scripting::hotkey_name(keys);
        if (modifier) {
            SetWindowTextW(k.keys, (wide(name) + L"+…").c_str());
            return;
        }
        if (name.empty()) {
            SetWindowTextW(k.note, L"That key can't be a hotkey. Try a letter, a number, F1 to F24 or Insert.");
            return;
        }
        SetWindowTextW(k.keys, wide(name).c_str());
        if (useHotkey(k, name)) k.done = true;
    }

    // The controller, read while the chooser is open: buttons held together make the hotkey when
    // they're let go (so Back+A can be pressed one after the other).
    void padPoll(KeyChooser& k) {
        const std::uint32_t held = mmod::scripting::pad_buttons();
        if (!k.padReady) {
            k.padReady = held == 0;
            return;
        }
        if (held) {
            k.padHeld |= held;
        } else if (!k.padHeld) {
            return;
        }
        std::vector<int> keys;
        for (int bit = 0; bit < 32; ++bit) {
            if ((k.padHeld >> bit) & 1u) keys.push_back(mmod::scripting::kPadKeyBase + bit);
        }
        const std::string name = mmod::scripting::hotkey_name(keys);
        if (held) {
            SetWindowTextW(k.keys, (wide(name) + L"…").c_str());
            return;
        }
        k.padHeld = 0;
        if (name.empty()) return;
        SetWindowTextW(k.keys, wide(name).c_str());
        if (useHotkey(k, name)) k.done = true;
    }

    bool useHotkey(KeyChooser& k, const std::string& name) {
        std::string why;
        if (!runtime->setHotkey(k.index, name, &why)) {
            SetWindowTextW(k.note, wide(why).c_str());
            return false;
        }
        showHotkey(k.index);
        const std::string& now = runtime->spec().cheats[k.index].hotkey;
        addLog(runtime->spec().cheats[k.index].name + ": " + (now.empty() ? std::string("no hotkey now.") : "the hotkey is now " + now + "."));
        if (!hotkeys.empty() && !runtime->saveHotkeys(hotkeys, &why)) addLog(why);
        return true;
    }

    void chooseHotkey(std::size_t index);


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
        change = CreateWindowExW(0, WC_BUTTONW, L"Change hotkey…", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_DISABLED | BS_PUSHBUTTON,
                                 0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kChangeKey)), instance, nullptr);
        settingLabel = CreateWindowExW(0, WC_STATICW, L"Setting:", WS_CHILD | WS_VISIBLE | SS_NOPREFIX, 0, 0, 0, 0, hwnd,
                                       nullptr, instance, nullptr);
        choice = CreateWindowExW(0, WC_COMBOBOXW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | WS_DISABLED | CBS_DROPDOWNLIST,
                                 0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kChoice)), instance, nullptr);
        editValue = CreateWindowExW(0, WC_BUTTONW, L"Change value…", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_DISABLED | BS_PUSHBUTTON,
                                    0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kEditValue)), instance, nullptr);
        dpi = GetDpiForWindow(hwnd);
        makeFonts();
        runtime->setLog([this](const std::string& text) { addLog(text); });
        hotkeys = hotkeyFile(runtime->spec());
        runtime->setHelperPath(helperFile());
        if (!hotkeys.empty()) runtime->loadHotkeys(hotkeys);
        fill();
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
               "To use other keys, select a cheat and click Change hotkey. Closing the trainer switches every cheat off. "
               "Back up your saves first.");
        bool settings = false;
        for (const auto& c : runtime->spec().cheats) {
            settings = settings || !c.choices.empty();
            for (const auto& v : c.values) settings = settings || v.editable;
        }
        if (settings) {
            addLog("Some cheats have settings: select one, then pick from Setting (e.g. how fast) or click Change value. "
                   "It changes at once, also while the cheat is on.");
        }
        addLog("Some games only redraw a value on screen (a health bar, say) when they change it themselves, so a cheat "
               "can work before you see it: take a hit or use an item and the display catches up.");
        runtime->poll();
        sync();
        layout();
        SetTimer(hwnd, kTimer, 50, nullptr);
    }
};

LRESULT CALLBACK chooserProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* k = reinterpret_cast<KeyChooser*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_COMMAND:
        if (!k) break;
        if (LOWORD(wParam) == kNoKey) {
            if (k->owner->useHotkey(*k, {})) k->done = true;
        } else if (LOWORD(wParam) == kDefaultKey) {
            if (k->owner->useHotkey(*k, k->owner->runtime->defaultHotkey(k->index))) k->done = true;
        } else if (LOWORD(wParam) == kCancelKey) {
            k->done = true;
        }
        return 0;
    case WM_CTLCOLORSTATIC:
        SetBkMode(reinterpret_cast<HDC>(wParam), TRANSPARENT);
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
    case WM_CLOSE:
        if (k) k->done = true;
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

void Window::chooseHotkey(std::size_t index) {
    const HINSTANCE instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{sizeof wc};
        wc.lpfnWndProc = chooserProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
        wc.hIcon = LoadIconW(instance, L"IDI_ICON1");
        wc.lpszClassName = L"MMODTrainerKeys";
        RegisterClassExW(&wc);
        registered = true;
    }
    const auto& cheat = runtime->spec().cheats[index];
    KeyChooser k;
    k.owner = this;
    k.index = index;
    RECT ownerRect;
    GetWindowRect(hwnd, &ownerRect);
    RECT size{0, 0, px(400), px(170)};
    AdjustWindowRectExForDpi(&size, WS_POPUP | WS_CAPTION | WS_SYSMENU, FALSE, 0, dpi);
    const int width = size.right - size.left;
    const int height = size.bottom - size.top;
    k.hwnd = CreateWindowExW(0, L"MMODTrainerKeys", L"Change hotkey", WS_POPUP | WS_CAPTION | WS_SYSMENU,
                             (ownerRect.left + ownerRect.right - width) / 2, (ownerRect.top + ownerRect.bottom - height) / 2,
                             width, height, hwnd, nullptr, instance, nullptr);
    if (!k.hwnd) return;
    SetWindowLongPtrW(k.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&k));
    auto label = [&](const std::wstring& text, int y, int h) {
        HWND l = CreateWindowExW(0, WC_STATICW, text.c_str(), WS_CHILD | WS_VISIBLE | SS_NOPREFIX, px(12), y, px(376), h,
                                 k.hwnd, nullptr, instance, nullptr);
        SendMessageW(l, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        return l;
    };
    label(L"Press the new hotkey for " + wide(cheat.name) + L": a key, or buttons on a controller held together "
          L"(Esc cancels).", px(10), px(36));
    k.keys = label(cheat.hotkey.empty() ? std::wstring(L"(no hotkey yet)") : wide(cheat.hotkey), px(48), px(28));
    SendMessageW(k.keys, WM_SETFONT, reinterpret_cast<WPARAM>(titleFont), TRUE);
    k.note = label(L"", px(80), px(36));
    const std::string& original = runtime->defaultHotkey(index);
    const std::wstring defaultText = L"Default (" + (original.empty() ? std::wstring(L"none") : wide(original)) + L")";
    const struct { const wchar_t* text; int id; int x; int w; } buttons[] = {
        {L"No hotkey", kNoKey, 12, 100}, {defaultText.c_str(), kDefaultKey, 120, 160}, {L"Cancel", kCancelKey, 288, 100}};
    for (const auto& b : buttons) {
        HWND button = CreateWindowExW(0, WC_BUTTONW, b.text, WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, px(b.x), px(126), px(b.w),
                                      px(30), k.hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(b.id)), instance, nullptr);
        SendMessageW(button, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }

    EnableWindow(hwnd, FALSE);
    ShowWindow(k.hwnd, SW_SHOW);
    SetFocus(k.hwnd);
    constexpr UINT_PTR kPadTimer = 1;
    SetTimer(k.hwnd, kPadTimer, 30, nullptr);
    // Keys go to the chooser itself, whichever of its controls has the focus, so Space, Enter and
    // Tab are caught as hotkeys instead of pressing a button.
    MSG msg{};
    bool quit = false;
    while (!k.done) {
        if (GetMessageW(&msg, nullptr, 0, 0) <= 0) {
            quit = true;
            break;
        }
        const bool mine = msg.hwnd == k.hwnd || IsChild(k.hwnd, msg.hwnd);
        if (msg.hwnd == k.hwnd && msg.message == WM_TIMER && msg.wParam == kPadTimer) {
            padPoll(k);
            continue;
        }
        if (mine && (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN)) {
            if (!(msg.lParam & (1 << 30))) keyDown(k, static_cast<int>(msg.wParam));  // not the key repeating
            continue;
        }
        if (mine && (msg.message == WM_KEYUP || msg.message == WM_SYSKEYUP || msg.message == WM_CHAR ||
                     msg.message == WM_SYSCHAR)) {
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    KillTimer(k.hwnd, kPadTimer);
    EnableWindow(hwnd, TRUE);  // before the chooser goes, so Windows gives the focus back here
    DestroyWindow(k.hwnd);
    SetForegroundWindow(hwnd);
    SetFocus(list);
    if (quit) PostQuitMessage(static_cast<int>(msg.wParam));
}

LRESULT CALLBACK editorProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* e = reinterpret_cast<ValueEditor*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_COMMAND:
        if (!e) break;
        if (LOWORD(wParam) == kValueOk || LOWORD(wParam) == IDOK) {
            if (e->owner->applyValues(*e)) e->done = true;
        } else if (LOWORD(wParam) == kValueCancel || LOWORD(wParam) == IDCANCEL) {
            e->done = true;
        }
        return 0;
    case WM_CTLCOLORSTATIC:
        SetBkMode(reinterpret_cast<HDC>(wParam), TRANSPARENT);
        return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
    case WM_CLOSE:
        if (e) e->done = true;
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

bool Window::applyValues(ValueEditor& e) {
    // Each one checked before any is used, so a typo doesn't leave half of them changed.
    const Cheat& c = runtime->spec().cheats[e.index];
    std::vector<std::pair<std::size_t, std::string>> typed;
    for (const auto& [k, edit] : e.edits) {
        std::wstring text(static_cast<std::size_t>(GetWindowTextLengthW(edit)) + 1, L'\0');
        text.resize(static_cast<std::size_t>(GetWindowTextW(edit, text.data(), static_cast<int>(text.size()))));
        std::string value = utf8(text);
        if (c.values[k].type == mmod::ValueType::Bool) {
            value = SendMessageW(edit, BM_GETCHECK, 0, 0) == BST_CHECKED ? "true" : "false";
        }
        try {
            const auto parsed = mmod::parse_value(c.values[k].type, value);
            if (parsed.has_wildcards() || parsed.bytes.size() != c.values[k].bytes.size()) throw std::invalid_argument("x");
        } catch (const std::exception&) {
            const std::string name = c.values[k].label.empty() ? "the value" : c.values[k].label;
            SetWindowTextW(e.note, (L"Enter a number for " + wide(name) + L".").c_str());
            SetFocus(edit);
            return false;
        }
        typed.emplace_back(k, value);
    }
    for (const auto& [k, value] : typed) {
        std::string why;
        if (!runtime->setValue(e.index, k, value, &why)) {
            SetWindowTextW(e.note, wide(why).c_str());
            return false;
        }
    }
    showValue(e.index);
    showSetting();
    return true;
}

void Window::editValues(std::size_t index) {
    const HINSTANCE instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{sizeof wc};
        wc.lpfnWndProc = editorProc;
        wc.hInstance = instance;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
        wc.hIcon = LoadIconW(instance, L"IDI_ICON1");
        wc.lpszClassName = L"MMODTrainerValues";
        RegisterClassExW(&wc);
        registered = true;
    }
    const Cheat& cheat = runtime->spec().cheats[index];
    ValueEditor e;
    e.owner = this;
    e.index = index;
    std::vector<std::size_t> editable;
    for (std::size_t k = 0; k < cheat.values.size(); ++k) {
        if (cheat.values[k].editable) editable.push_back(k);
    }
    if (editable.empty()) return;
    const int rowHeight = 32;
    const int height96 = 40 + static_cast<int>(editable.size()) * rowHeight + 36 + 48;
    RECT ownerRect;
    GetWindowRect(hwnd, &ownerRect);
    RECT size{0, 0, px(400), px(height96)};
    AdjustWindowRectExForDpi(&size, WS_POPUP | WS_CAPTION | WS_SYSMENU, FALSE, 0, dpi);
    const int width = size.right - size.left;
    const int height = size.bottom - size.top;
    e.hwnd = CreateWindowExW(0, L"MMODTrainerValues", L"Change value", WS_POPUP | WS_CAPTION | WS_SYSMENU,
                             (ownerRect.left + ownerRect.right - width) / 2, (ownerRect.top + ownerRect.bottom - height) / 2,
                             width, height, hwnd, nullptr, instance, nullptr);
    if (!e.hwnd) return;
    SetWindowLongPtrW(e.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&e));
    auto make = [&](const wchar_t* cls, const std::wstring& text, DWORD style, int x, int y, int w, int h, int id, DWORD ex = 0) {
        HWND c = CreateWindowExW(ex, cls, text.c_str(), WS_CHILD | WS_VISIBLE | style, px(x), px(y), px(w), px(h), e.hwnd,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        return c;
    };
    make(WC_STATICW, L"New value for " + wide(cheat.name) + L":", SS_NOPREFIX, 12, 10, 376, 24, 0);
    int y = 40;
    for (const std::size_t k : editable) {
        const auto& v = cheat.values[k];
        const std::wstring name = v.label.empty() ? std::wstring(L"Value") : wide(v.label);
        make(WC_STATICW, name, SS_NOPREFIX | SS_ENDELLIPSIS, 12, y + 4, 220, 22, 0);
        const auto* b = reinterpret_cast<const std::byte*>(v.bytes.data());
        const std::wstring now = wide(mmod::format_value(v.type, std::span<const std::byte>(b, v.bytes.size())));
        if (v.type == mmod::ValueType::Bool) {  // true/false: a tick box
            HWND box = make(WC_BUTTONW, L"True", WS_TABSTOP | BS_AUTOCHECKBOX, 240, y, 148, 26, 0);
            SendMessageW(box, BM_SETCHECK, now == L"true" ? BST_CHECKED : BST_UNCHECKED, 0);
            e.edits.emplace_back(k, box);
        } else {
            e.edits.emplace_back(k, make(WC_EDITW, now, WS_TABSTOP | ES_AUTOHSCROLL, 240, y, 148, 26, 0, WS_EX_CLIENTEDGE));
        }
        y += rowHeight;
    }
    e.note = make(WC_STATICW, L"", SS_NOPREFIX, 12, y + 4, 376, 28, 0);
    y += 36;
    make(WC_BUTTONW, L"OK", WS_TABSTOP | BS_DEFPUSHBUTTON, 180, y, 100, 30, kValueOk);
    make(WC_BUTTONW, L"Cancel", WS_TABSTOP | BS_PUSHBUTTON, 288, y, 100, 30, kValueCancel);

    EnableWindow(hwnd, FALSE);
    ShowWindow(e.hwnd, SW_SHOW);
    SetFocus(e.edits.front().second);
    SendMessageW(e.edits.front().second, EM_SETSEL, 0, -1);
    MSG msg{};
    bool quit = false;
    while (!e.done) {
        if (GetMessageW(&msg, nullptr, 0, 0) <= 0) {
            quit = true;
            break;
        }
        if (!IsDialogMessageW(e.hwnd, &msg)) {  // Tab between the boxes, Enter for OK, Esc to cancel
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    EnableWindow(hwnd, TRUE);
    DestroyWindow(e.hwnd);
    SetForegroundWindow(hwnd);
    SetFocus(list);
    if (quit) PostQuitMessage(static_cast<int>(msg.wParam));
}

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
            info->ptMinTrackSize = {w->px(380), w->px(360)};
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
            // Off while any of the trainer's windows is in front (the hotkey chooser, the licences).
            DWORD foreground = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &foreground);
            w->runtime->setHotkeysEnabled(foreground != GetCurrentProcessId());
            if (w->runtime->poll()) w->sync();
        }
        return 0;
    case WM_NOTIFY: {
        const auto* header = reinterpret_cast<const NMHDR*>(lParam);
        if (header->idFrom == kList && header->code == LVN_ITEMCHANGED) {
            const auto* change = reinterpret_cast<const NMLISTVIEW*>(lParam);
            EnableWindow(w->change, w->selected() >= 0);
            if (change->uChanged & LVIF_STATE && (change->uOldState ^ change->uNewState) & LVIS_SELECTED) w->showSetting();
        }
        if (header->idFrom == kList && header->code == LVN_KEYDOWN &&
            reinterpret_cast<const NMLVKEYDOWN*>(lParam)->wVKey == VK_F2 && w->selected() >= 0) {
            PostMessageW(hwnd, WM_COMMAND, kChangeKey, 0);
            return 0;
        }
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
        if (LOWORD(wParam) == kChangeKey) {
            if (const int row = w->selected(); row >= 0) w->chooseHotkey(static_cast<std::size_t>(row));
            return 0;
        }
        if (LOWORD(wParam) == kChoice && HIWORD(wParam) == CBN_SELCHANGE) {
            w->choicePicked();
            return 0;
        }
        if (LOWORD(wParam) == kEditValue) {
            if (const int row = w->selected(); row >= 0) w->editValues(static_cast<std::size_t>(row));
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
                                MulDiv(520, static_cast<int>(dpi), 96), MulDiv(500, static_cast<int>(dpi), 96), nullptr,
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
