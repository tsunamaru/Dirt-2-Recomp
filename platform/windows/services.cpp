// Platform services (platform/platform.h) on Windows. Text is UTF-8 throughout:
// the manifest makes it the code page of the ...A functions used here.
#include <SDL3/SDL.h>
#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <uxtheme.h>

#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

#include "../platform.h"
#include "import_saves.h"
#include "recomp/host.h"
#include "resource.h"

namespace platform {

namespace {

HICON g_icon = nullptr, g_small_icon = nullptr;

// Windows' setting for apps. A high-contrast theme's colours reach dialogs by themselves.
bool dark_mode() {
    HIGHCONTRASTA contrast{};
    contrast.cbSize = sizeof contrast;
    SystemParametersInfoA(SPI_GETHIGHCONTRAST, sizeof contrast, &contrast, 0);
    return SDL_GetSystemTheme() == SDL_SYSTEM_THEME_DARK && !(contrast.dwFlags & HCF_HIGHCONTRASTON);
}

// Dialogs are light unless they see to it themselves: their procedures pass every message
// through here, and return what this does if it is not 0.
INT_PTR dark_colors(HWND dialog, UINT message, WPARAM wp) {
    constexpr COLORREF kText = RGB(255, 255, 255), kGround = RGB(32, 32, 32), kField = RGB(45, 45, 45);
    static const HBRUSH ground = CreateSolidBrush(kGround), field = CreateSolidBrush(kField);
    const bool in_field = message == WM_CTLCOLORLISTBOX || message == WM_CTLCOLOREDIT;
    switch (message) {
        case WM_INITDIALOG: {
            const BOOL dark = dark_mode();
            SetPropA(dialog, "dark", HANDLE(INT_PTR(dark)));
            if (!dark) return 0;
            DwmSetWindowAttribute(dialog, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
            for (HWND child = GetWindow(dialog, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT))
                SetWindowTheme(child, L"DarkMode_Explorer", nullptr);
            return 0;
        }
        case WM_NCDESTROY: RemovePropA(dialog, "dark"); return 0;
        case WM_CTLCOLORDLG:
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN:
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLOREDIT:
            if (!GetPropA(dialog, "dark")) return 0;
            SetTextColor(HDC(wp), kText);
            SetBkColor(HDC(wp), in_field ? kField : kGround);
            return INT_PTR(in_field ? field : ground);
        default: return 0;
    }
}

struct Prompt {
    const std::string &title, &message, &initial;
    std::string& result;
};

INT_PTR CALLBACK prompt_proc(HWND dialog, UINT message, WPARAM wp, LPARAM lp) {
    if (const INT_PTR brush = dark_colors(dialog, message, wp)) return brush;
    if (message == WM_INITDIALOG) {
        const auto& p = *reinterpret_cast<const Prompt*>(lp);
        SetWindowLongPtrA(dialog, DWLP_USER, lp);
        SetWindowTextA(dialog, p.title.c_str());
        SetDlgItemTextA(dialog, IDC_PROMPT_MESSAGE, p.message.c_str());
        SetDlgItemTextA(dialog, IDC_PROMPT_TEXT, p.initial.c_str());
        SetForegroundWindow(dialog);
        return TRUE;  // focus goes to the first control, the text field, with its text selected
    }
    if (message != WM_COMMAND || (LOWORD(wp) != IDOK && LOWORD(wp) != IDCANCEL)) return FALSE;
    if (LOWORD(wp) == IDOK) {
        char text[1024];
        GetDlgItemTextA(dialog, IDC_PROMPT_TEXT, text, sizeof text);
        reinterpret_cast<const Prompt*>(GetWindowLongPtrA(dialog, DWLP_USER))->result = text;
    }
    EndDialog(dialog, LOWORD(wp) == IDOK);
    return TRUE;
}

// The key of the game's saves, as text in its program file.
constexpr uint32_t kSaveKey = 0x01357DC8;

struct ImportOffer {
    std::string from;
    const std::vector<import_saves::Profile>& profiles;
};

// "28 October 2022, 16:32" from 20221028163213.
std::string date(uint64_t digits) {
    std::tm t{};
    t.tm_year = int(digits / 10000000000) - 1900;
    t.tm_mon = int(digits / 100000000 % 100) - 1;
    t.tm_mday = int(digits / 1000000 % 100);
    t.tm_hour = int(digits / 10000 % 100);
    t.tm_min = int(digits / 100 % 100);
    char text[64] = "";
    if (t.tm_mon >= 0 && t.tm_mon < 12) std::strftime(text, sizeof text, "%d %B %Y, %H:%M", &t);
    return text;
}

uint64_t digits_now() {
    SYSTEMTIME t;
    GetLocalTime(&t);
    return ((((t.wYear * 100ull + t.wMonth) * 100 + t.wDay) * 100 + t.wHour) * 100 + t.wMinute) * 100 + t.wSecond;
}

// Ends with the chosen profile's number, from 1, or 0.
INT_PTR CALLBACK import_proc(HWND dialog, UINT message, WPARAM wp, LPARAM lp) {
    if (const INT_PTR brush = dark_colors(dialog, message, wp)) return brush;
    if (message == WM_INITDIALOG) {
        const auto& offer = *reinterpret_cast<const ImportOffer*>(lp);
        const bool one = offer.profiles.size() == 1;
        const std::string text =
            std::string(one ? "The original DiRT 2 has a profile on this PC. Import it?"
                            : "The original DiRT 2 has profiles on this PC. Import them? The game then opens the "
                              "selected one. The others are in Options, Profile, Change profile.") +
            "\n\nThis makes a copy. Nothing changes in " + offer.from + ".";
        SetDlgItemTextA(dialog, IDC_IMPORT_MESSAGE, text.c_str());
        const HWND list = GetDlgItem(dialog, IDC_IMPORT_LIST);
        const INT tabs[] = {90, 190};
        SendMessageA(list, LB_SETTABSTOPS, ARRAYSIZE(tabs), reinterpret_cast<LPARAM>(tabs));
        for (const auto& p : offer.profiles)
            SendMessageA(list, LB_ADDSTRING, 0,
                         reinterpret_cast<LPARAM>((p.name + "\t" + p.progress + "\t" + date(p.saved)).c_str()));
        SendMessageA(list, LB_SETCURSEL, 0, 0);
        SetForegroundWindow(dialog);
        return TRUE;
    }
    if (message != WM_COMMAND || (LOWORD(wp) != IDOK && LOWORD(wp) != IDCANCEL)) return FALSE;
    EndDialog(dialog, LOWORD(wp) == IDOK ? SendDlgItemMessageA(dialog, IDC_IMPORT_LIST, LB_GETCURSEL, 0, 0) + 1 : 0);
    return TRUE;
}

INT_PTR show_dialog(int id, HWND owner, DLGPROC procedure, const void* data) {
    const INITCOMMONCONTROLSEX controls{sizeof controls, ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);  // loads the version that the manifest asks for
    return DialogBoxParamA(GetModuleHandleA(nullptr), MAKEINTRESOURCEA(id), owner, procedure, reinterpret_cast<LPARAM>(data));
}

// The game's window while it is in front, so that a dialog opens above it.
HWND dialog_owner() {
    const HWND window = GetForegroundWindow();
    DWORD process = 0;
    GetWindowThreadProcessId(window, &process);
    return process == GetCurrentProcessId() ? window : nullptr;
}

}  // namespace

void* native_window(Window w) {
    if (!w) return nullptr;
    return SDL_GetPointerProperty(SDL_GetWindowProperties(static_cast<SDL_Window*>(w)),
                                  SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
}

bool prompt_text(const std::string& title, const std::string& message, const std::string& initial,
                 std::string& result) {
    const Prompt p{title, message, initial, result};
    return show_dialog(IDD_PROMPT, dialog_owner(), prompt_proc, &p) == TRUE;
}

bool choose_folder(const std::string& title, std::string& path) {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool chosen = false;
    IFileOpenDialog* dialog = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
        wchar_t wide[256] = L"";
        MultiByteToWideChar(CP_UTF8, 0, title.c_str(), -1, wide, ARRAYSIZE(wide));
        dialog->SetTitle(wide);
        dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->Show(nullptr)) && SUCCEEDED(dialog->GetResult(&item))) {
            wchar_t* name = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &name))) {
                // Sized first: a path can be longer than MAX_PATH.
                const int size = WideCharToMultiByte(CP_UTF8, 0, name, -1, nullptr, 0, nullptr, nullptr);
                path.resize(size_t(size));
                WideCharToMultiByte(CP_UTF8, 0, name, -1, path.data(), size, nullptr, nullptr);
                path.pop_back();  // the terminator
                chosen = true;
                CoTaskMemFree(name);
            }
            item->Release();
        }
        dialog->Release();
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return chosen;
}

void set_app_icon(const std::string& path) {
    const auto load = [&](int metric) {
        const int size = GetSystemMetrics(metric);
        return static_cast<HICON>(LoadImageA(nullptr, path.c_str(), IMAGE_ICON, size, size, LR_LOADFROMFILE));
    };
    g_icon = load(SM_CXICON);
    g_small_icon = load(SM_CXSMICON);
}

void apply_app_icon(Window w) {
    const HWND window = HWND(native_window(w));
    if (g_icon) SendMessageA(window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(g_icon));
    if (g_small_icon) SendMessageA(window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(g_small_icon));
}

void offer_save_import(const std::string& save_dir) {
    namespace fs = std::filesystem;
    const char* ask = std::getenv("DIRT2_IMPORT_SAVES");
    const std::string key(reinterpret_cast<const char*>(rt::host_ptr(kSaveKey)), 64);
    if ((ask && *ask == '0') || !import_saves::find(save_dir, key).empty()) return;
    wchar_t* documents = nullptr;
    const HRESULT known = SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &documents);
    const fs::path original = SUCCEEDED(known) ? fs::path(documents) / "My Games" / "DiRT2" / "savegame" : fs::path();
    CoTaskMemFree(documents);
    const auto profiles = import_saves::find(original, key);
    if (profiles.empty()) return;

    const ImportOffer offer{original.string(), profiles};
    const INT_PTR answer = show_dialog(IDD_IMPORT, nullptr, import_proc, &offer);
    rt::log("save import: %zu profile(s) in %s, answer %d", profiles.size(), offer.from.c_str(), int(answer));
    if (answer <= 0) return;
    const auto& chosen = profiles[size_t(answer) - 1];
    try {
        // The game would open the first, the last one saved.
        if (answer == 1) import_saves::copy(original, save_dir, key);
        else import_saves::copy(original, save_dir, key, chosen.folder, digits_now());
    } catch (const fs::filesystem_error& e) {
        rt::log("save import: %s", e.what());
        const std::string failed = std::string("The import failed, and the game starts without it.\n\n") + e.what();
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "DiRT 2", failed.c_str(), nullptr);
    }
}

void cloud_saves_start(const std::string&) {}
void cloud_saves_flush() {}
void metalfx_init() {}
bool metalfx_supported() { return false; }
bool metalfx_enabled() { return false; }
void set_metalfx_enabled(bool) {}
bool hardware_tessellation() { return true; }

}  // namespace platform
