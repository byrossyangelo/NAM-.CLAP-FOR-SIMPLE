// MPC Simple - VOICES for instruments: the plugin handles them, as the
// MPC's own synths do (a plugin program has no voice setting).
//   Poly    every key its own voice (as before)
//   Mono    one note at a time: a new key takes over at once, even while the
//           old one is held, its envelopes started again; let go, the key
//           still held before it sounds again (the last key wins)
//   Legato  as Mono, but a key played while another is held doesn't start the
//           envelopes again - only the pitch moves
// GLIDE (Mono / Legato): the pitch slides to each new key over that time.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>

namespace mpcs::fx {

enum class VoiceMode { Poly = 0, Mono = 1, Legato = 2 };

// The keys held, in the order played (the newest last).
struct HeldKeys {
    std::array<int, 16> k{}; int n = 0;
    void press(int key) {
        release(key);
        if (n == (int)k.size()) { std::move(k.begin() + 1, k.end(), k.begin()); --n; }
        k[(size_t)n++] = key;
    }
    // Let go of `key`; the newest key still held (-1: none).
    int release(int key) {
        for (int i = 0; i < n; ++i)
            if (k[(size_t)i] == key) { std::move(k.begin() + i + 1, k.begin() + n, k.begin() + i); --n; break; }
        return top();
    }
    int top() const { return n ? k[(size_t)(n - 1)] : -1; }
    void clear() { n = 0; }
};

// A pitch (in notes) sliding to the key played, at a constant time per move.
struct Glide {
    float cur = -1, target = 0, perFrame = 0;
    void to(float key, float seconds, float sr) {
        target = key;
        if (cur < 0 || seconds <= 0) { cur = key; perFrame = 0; return; }
        perFrame = std::fabs(target - cur) / std::max(1.0f, seconds * sr);
    }
    void jump(float key) { cur = target = key; perFrame = 0; }
    bool moving() const { return cur != target; }
    // `frames` on: the pitch now.
    float step(int frames) {
        if (cur < target) cur = std::min(target, cur + perFrame * (float)frames);
        else if (cur > target) cur = std::max(target, cur - perFrame * (float)frames);
        return cur;
    }
};

} // namespace mpcs::fx
