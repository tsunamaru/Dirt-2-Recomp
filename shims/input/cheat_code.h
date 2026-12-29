// The unlock code on player 1's pad: up up down down left right left right B A
// (circle and cross on a PlayStation controller). Buttons are XInput bits.
#pragma once

#include <cstddef>
#include <cstdint>
#include <iterator>

namespace shim {

class CheatCode {
public:
    static constexpr uint16_t kUp = 0x0001, kDown = 0x0002, kLeft = 0x0004, kRight = 0x0008, kA = 0x1000, kB = 0x2000;

    // Takes the pad's buttons at every poll and returns those the game may see. After the
    // eight directions the closing B and A are kept from it, as they are menu commands;
    // each stays hidden until it is released.
    uint16_t feed(uint16_t buttons, uint64_t now_ms) {
        const uint16_t pressed = uint16_t(buttons & ~held_);
        held_ = buttons;
        hidden_ &= buttons;
        if (next_ && now_ms - last_ms_ > kMaxGapMs) next_ = 0;
        if (pressed) {
            last_ms_ = now_ms;
            if (pressed == kCode[next_]) {
                if (next_ >= kDirections) hidden_ |= pressed;
                if (++next_ == std::size(kCode)) {
                    next_ = 0;
                    entered_ = true;
                }
            } else {
                // A third "up" still leaves two of them; any other "up" is a first one.
                next_ = pressed != kUp ? 0 : next_ == 2 ? 2 : 1;
            }
        }
        return uint16_t(buttons & ~hidden_);
    }

    // True once for each complete code.
    bool take_entered() {
        const bool was = entered_;
        entered_ = false;
        return was;
    }

    // Buttons to ignore on other devices too: the hidden ones and the one expected next.
    uint16_t reserved() const { return uint16_t(hidden_ | (next_ >= kDirections ? kCode[next_] : 0)); }

private:
    static constexpr uint16_t kCode[] = {kUp, kUp, kDown, kDown, kLeft, kRight, kLeft, kRight, kB, kA};
    static constexpr size_t kDirections = 8;
    static constexpr uint64_t kMaxGapMs = 1500;  // between two presses

    size_t next_ = 0;  // index of the press that comes next
    uint64_t last_ms_ = 0;
    uint16_t held_ = 0, hidden_ = 0;
    bool entered_ = false;
};

}  // namespace shim
