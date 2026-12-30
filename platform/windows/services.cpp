// Platform services (platform/platform.h) on Windows. Text is UTF-8 throughout:
// the manifest makes it the code page of the ...A functions used here.
#include <SDL3/SDL.h>
#include <windows.h>
#include <shobjidl.h>

#include <string>

#include "../platform.h"
#include "recomp/host.h"
#include "resource.h"

namespace platform {

namespace {

HICON g_icon = nullptr, g_small_icon = nullptr;

struct Prompt {
    const std::string &title, &message, &initial;
    std::string& result;
};

INT_PTR CALLBACK prompt_proc(HWND dialog, UINT message, WPARAM wp, LPARAM lp) {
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
    return DialogBoxParamA(GetModuleHandleA(nullptr), MAKEINTRESOURCEA(IDD_PROMPT), dialog_owner(), prompt_proc,
                           reinterpret_cast<LPARAM>(&p)) == TRUE;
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

void cloud_saves_start(const std::string&) {}
void cloud_saves_flush() {}
void metalfx_init() {}
bool metalfx_supported() { return false; }
bool metalfx_enabled() { return false; }
void set_metalfx_enabled(bool) {}
bool hardware_tessellation() { return true; }

}  // namespace platform
