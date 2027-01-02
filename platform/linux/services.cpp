// Platform services (platform/platform.h) on Linux.
#include <SDL3/SDL.h>

#include <atomic>
#include <string>
#include <vector>

#include "../platform.h"
#include "recomp/host.h"

namespace platform {

namespace {

enum class Answer { Ok, Cancelled, NoDialog };

// Runs a dialog program and takes the line it prints. They exit with 1 when the user cancels.
Answer ask(const std::vector<const char*>& command, std::string& result) {
    std::vector<const char*> args = command;
    args.push_back(nullptr);
    SDL_Process* process = SDL_CreateProcess(args.data(), true);
    if (!process) return Answer::NoDialog;
    size_t size = 0;
    int code = -1;
    void* output = SDL_ReadProcess(process, &size, &code);
    std::string text(static_cast<const char*>(output), output ? size : 0);
    SDL_free(output);
    SDL_DestroyProcess(process);
    if (code == 1) return Answer::Cancelled;
    if (code != 0) return Answer::NoDialog;  // no display, for example
    if (!text.empty() && text.back() == '\n') text.pop_back();
    result = text;
    return Answer::Ok;
}

}  // namespace

// SDL has no dialog with a text field: KDE's or GNOME's own program shows it.
bool prompt_text(const std::string& title, const std::string& message, const std::string& initial,
                 std::string& result) {
    const std::string entry = "--entry-text=" + initial, text = "--text=" + message, caption = "--title=" + title;
    const std::vector<const char*> kdialog = {"kdialog", "--title", title.c_str(), "--inputbox", message.c_str(),
                                              initial.c_str()};
    const std::vector<const char*> zenity = {"zenity", "--entry", caption.c_str(), text.c_str(), entry.c_str()};
    const char* desktop = SDL_getenv("XDG_CURRENT_DESKTOP");
    const bool kde = desktop && SDL_strstr(desktop, "KDE");
    for (const auto* command : {kde ? &kdialog : &zenity, kde ? &zenity : &kdialog}) {
        const Answer answer = ask(*command, result);
        if (answer != Answer::NoDialog) return answer == Answer::Ok;
    }
    // The game cannot go on without a name: take the one it suggests.
    rt::log("prompt: neither kdialog nor zenity works, keeping \"%s\"", initial.c_str());
    result = initial;
    return true;
}

// The desktop's own dialog (XDG portal), or zenity's.
bool choose_folder(const std::string& title, std::string& path) {
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) return false;
    struct State {
        std::atomic<bool> done{false};
        std::string path;
    } state;
    const SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, title.c_str());
    const auto chosen = [](void* data, const char* const* files, int) {  // on any thread
        auto& s = *static_cast<State*>(data);
        if (!files) rt::log("folder dialog: %s", SDL_GetError());
        else if (*files) s.path = *files;
        s.done = true;
    };
    SDL_ShowFileDialogWithProperties(SDL_FILEDIALOG_OPENFOLDER, chosen, &state, props);
    while (!state.done) {
        SDL_PumpEvents();  // the portal answers through D-Bus, which SDL reads here
        SDL_Delay(10);
    }
    SDL_DestroyProperties(props);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    path = state.path;
    return !path.empty();
}

void set_app_icon(const std::string&) {}
void cloud_saves_start(const std::string&) {}
void cloud_saves_flush() {}
void metalfx_init() {}
bool metalfx_supported() { return false; }
bool metalfx_enabled() { return false; }
void set_metalfx_enabled(bool) {}
bool hardware_tessellation() { return true; }

}  // namespace platform
