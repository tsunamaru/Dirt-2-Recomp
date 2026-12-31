#pragma once

namespace shim {

// Typing in the multiplayer chat. Call once the game's image is loaded.
void install_chat_input();

// Whether the chat takes text now. Any thread.
bool chat_open();

// Passes typed text (UTF-8, or "\b" for Backspace) on to the chat.
void type_into_chat(const char* text);

}  // namespace shim
