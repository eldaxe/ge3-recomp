// Turbo: MH Stories 2 itself runs faster (or slower), as the speed cheats do it, not the port. The game's main object
// (sMain, its pointer at main+0x2521340 in build C91D98A546E55D5C) keeps the frame rate the game's timing is counted in
// at +0x50: 60.0. Each step's time is the frames that passed divided by it, so 120 runs everything twice as fast, 30 at
// half speed; the cheats for 1.1.0 (pointer at main+0x241EEF8) wrote 60, 90 or 120 there. Found in this build by the
// code that does that division: ldr s0, [sMain, #0x80]; ldr s1, [sMain, #0x50]; fdiv (main+0xc5b5e4 and ~240 more).
//
// On and off with host().input->turbo (the touch controls' Turbo button and the controller hotkey, both in the loader);
// how fast is ge3.ini turbo_speed, in percent (200 when not set; 10 to 1000). Written 30 times a second while on (the
// game sets 60 again in places, as a cheat would find); 60 again once when it goes off. Nothing is written while the
// pointer or the value don't look right.
//
// Any other build (God Eater 3): the game's clock instead. GOD EATER 3 reads all its time from nn::os::GetSystemTick (no
// direct counter reads in main); its main loop (main+0xeac514) waits out each frame with it and steps the time that
// passed, capped at 0.1 s (main+0xeac640). So Turbo runs that tick percent/100 as fast (os.cpp, set_game_speed:
// continuous, never backwards; its sleeps shortened alike): its limiter lets frames out sooner (the pacing goes up by
// as much, nvn/window.cpp) and each step is longer. Full speed while a frame's step stays under 0.1 s: up to x3 at 30 fps.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#include "nnsdk/host.h"
#include "nnsdk/ini.h"
#include "nnsdk/runtime.h"

namespace nvn {
int64_t frame_period_ns();  // nvn/window.cpp: the frame pacing's period (FPS limit, Turbo)
}

namespace {

constexpr uint8_t kBuild[8] = {0xC9, 0x1D, 0x98, 0xA5, 0x46, 0xE5, 0x5D, 0x5C};
constexpr uint64_t kMainPointer = 0x2521340;  // sMain*
constexpr uint64_t kBaseFps = 0x50;           // float, 60.0
constexpr float kNormal = 60.0f;

// The game's float, if the pointer is there and the value is one of ours or the game's
float* base_fps() {
    const NnsdkHost& h = nnsdk::host();
    if (!h.main_base) return nullptr;
    uint64_t object = 0;
    memcpy(&object, h.main_base + kMainPointer, sizeof object);
    if (object < 0x10000 || (object & 3)) return nullptr;
    float* f = reinterpret_cast<float*>(object + kBaseFps);
    const float v = *f;
    if (!(v >= 5.0f && v <= 700.0f)) return nullptr;
    return f;
}

// ge3.ini turbo_speed, read again when the file changes
int turbo_percent() {
    static long long stamp_seen = -1;
    static int percent = 200;
    const long long stamp = nnsdk::ini::stamp();
    if (stamp != stamp_seen) {
        stamp_seen = stamp;
        const nnsdk::ini::Values values = nnsdk::ini::read();
        const auto it = values.find("turbo_speed");
        const int v = it == values.end() ? 200 : atoi(it->second.c_str());
        percent = v >= 10 && v <= 1000 ? v : 200;
    }
    return percent;
}

// GOD EATER 3's frame limiter (build C0F144F5139F542E). Its main loop (main+0xeac514) waits until a frame's time has
// passed since the last one, then takes that time, capped at 0.1 s, as the step (scaled by its time scale): the game
// keeps its speed down to 10 fps, and the limiter alone holds it at 30. The limiter is an object (pointer at
// main+0x492db30) made at start (main+0xe94fec): +0x0 the frame's time in microseconds (1 000 000 / fps), +0x10 the fps
// (30). So the FPS limits above 30 (Settings → Graphics: 40, 45, 60) move its frame time to the pacing's; at 30 or
// below its own 1/30 s stays (the pacing holds the rest, and the game's step is the real time). Checked every 1/30 s:
// written only while the object looks like it (fps 30, a frame time it or we set).
constexpr uint8_t kGe3Build[8] = {0xC0, 0xF1, 0x44, 0xF5, 0x13, 0x9F, 0x54, 0x2E};
constexpr uint64_t kGe3Limiter = 0x492db30;

void ge3_limiter_thread() {
    const NnsdkHost& h = nnsdk::host();
    int64_t logged = -1;
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
        uint64_t object = 0;
        memcpy(&object, h.main_base + kGe3Limiter, sizeof object);
        if (object < 0x10000 || (object & 7)) continue;  // not made yet
        auto* frame_us = reinterpret_cast<volatile uint64_t*>(object);
        const int32_t fps = *reinterpret_cast<volatile int32_t*>(object + 0x10);
        if (fps <= 0 || fps > 240) continue;
        const uint64_t own = 1'000'000u / static_cast<uint32_t>(fps);
        const uint64_t now = *frame_us;
        if (now < 4'000 || now > own) continue;  // not the limiter we know
        const int64_t period_us = nvn::frame_period_ns() / 1000;
        const uint64_t want = period_us > 0 && static_cast<uint64_t>(period_us) < own ? static_cast<uint64_t>(period_us) : own;
        if (now != want) *frame_us = want;
        if (static_cast<int64_t>(want) != logged) {
            printf("[pacing] GOD EATER 3's frame limiter: %llu us (%.1f fps; its own %d)\n",
                   static_cast<unsigned long long>(want), 1e6 / static_cast<double>(want), fps);
            logged = static_cast<int64_t>(want);
        }
    }
}

// Turbo by the game's clock (other builds, see above)
void clock_speed_thread(NnsdkInput* in) {
    printf("[turbo] by the game's clock (tick)\n");
    bool was_on = false;
    int logged = 0;
    for (;;) {
        const bool on = in->turbo.load(std::memory_order_relaxed) != 0;
        const int percent = on ? turbo_percent() : 100;
        if (on != was_on || (on && percent != logged)) {
            nnsdk::set_game_speed(static_cast<double>(percent) / 100.0);
            printf("[turbo] %s (%d %%)\n", on ? "on" : "off", percent);
            logged = percent;
            was_on = on;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }
}

void speed_thread() {
    const NnsdkHost& h = nnsdk::host();
    NnsdkInput* in = h.input;
    if (!in) return;
    if (memcmp(h.main_build_id, kGe3Build, sizeof kGe3Build) == 0) std::thread(ge3_limiter_thread).detach();
    if (memcmp(h.main_build_id, kBuild, sizeof kBuild) != 0) return clock_speed_thread(in);
    bool was_on = false;
    int logged = 0;
    for (;;) {
        const bool on = in->turbo.load(std::memory_order_relaxed) != 0;
        if (on || was_on) {
            const int percent = on ? turbo_percent() : 100;
            if (float* f = base_fps()) {
                *f = kNormal * static_cast<float>(percent) / 100.0f;
                if (on != was_on || percent != logged) {
                    printf("[turbo] %s (%d %%)\n", on ? "on" : "off", percent);
                    logged = percent;
                }
                was_on = on;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(33));
    }
}

}  // namespace

namespace nnsdk {
void start_game_speed() {
    static std::once_flag once;
    std::call_once(once, [] { std::thread(speed_thread).detach(); });
}
}  // namespace nnsdk
