// The unlock code's button sequence: no SDL, display or game needed.
// c++ -std=c++20 -I. tests/input/test_cheat_code.cpp -o /tmp/test_cheat_code
#include "shims/input/cheat_code.h"

#undef NDEBUG
#include <cassert>
#include <initializer_list>
#include <iostream>

using shim::CheatCode;

namespace {
constexpr uint16_t U = CheatCode::kUp, D = CheatCode::kDown, L = CheatCode::kLeft,  //-V707 the buttons' own names
                   R = CheatCode::kRight, A = CheatCode::kA, B = CheatCode::kB, X = 0x4000;

// A pad polled every 16 ms.
struct Pad {
    CheatCode code;
    uint64_t now = 1'000'000;
    bool entered = false;

    uint16_t poll(uint16_t buttons) {
        now += 16;
        const uint16_t shown = code.feed(buttons, now);
        entered |= code.take_entered();
        return shown;
    }
    // Presses and releases a button; returns what the game saw of the press.
    uint16_t press(uint16_t button) {  //-V1071 most presses only lead up to the one checked
        uint16_t shown = 0;
        for (int i = 0; i < 5; ++i) shown |= poll(button);
        for (int i = 0; i < 5; ++i) assert(poll(0) == 0);
        return shown;
    }
    void directions() {
        for (uint16_t b : {U, U, D, D, L, R, L, R}) assert(press(b) == b);  // the game sees these
    }
};
}  // namespace

int main() {
    {  // the whole code: B and A stay hidden, it counts once and can be entered again
        Pad p;
        for (int round = 0; round < 2; ++round) {
            p.directions();
            assert(!p.entered && p.code.reserved() == B);
            assert(p.press(B) == 0 && !p.entered && p.code.reserved() == A);
            assert(p.press(A) == 0 && p.entered && p.code.reserved() == 0);
            p.entered = false;
            assert(p.press(A) == A && p.press(B) == B && !p.entered);
        }
    }
    {  // a hidden button stays hidden until released, also next to others
        Pad p;
        p.directions();
        assert(p.poll(B) == 0 && p.code.reserved() == (B | A));
        assert(p.poll(B | A) == 0 && p.entered && p.code.reserved() == (B | A));
        assert(p.poll(B | A | X) == X && p.poll(A) == 0 && p.poll(0) == 0 && p.poll(A) == A);
    }
    {  // extra ups before it don't matter
        Pad p;
        p.press(U);
        p.directions();
        p.press(B), p.press(A);
        assert(p.entered);
    }
    {  // a wrong button starts over and reaches the game
        Pad p;
        p.directions();
        assert(p.press(A) == A && p.press(B) == B && p.press(A) == A && !p.entered);
        p.press(U), p.press(U), p.press(D), p.press(X), p.press(D), p.press(L), p.press(R), p.press(L), p.press(R);
        assert(p.press(B) == B && p.press(A) == A && !p.entered);
    }
    {  // so do two buttons at once
        Pad p;
        p.press(U), p.press(U), p.press(D | L), p.press(D), p.press(L), p.press(R), p.press(L), p.press(R);
        assert(p.press(B) == B && p.press(A) == A && !p.entered);
    }
    {  // too long a pause gives the buttons back
        Pad p;
        p.directions();
        p.now += 2000;
        assert(p.poll(0) == 0 && p.code.reserved() == 0);
        assert(p.press(B) == B && p.press(A) == A && !p.entered);
    }
    std::cout << "cheat code: ok\n";
}
