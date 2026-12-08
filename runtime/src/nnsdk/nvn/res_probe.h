#pragma once
// Probe for a dynamic resolution setting in MH Stories 2 (log.txt, "[res probe]" lines; temporary).
//
// The game draws its 3D scene at 900x540 inside 1280x720 targets in handheld mode (1350x810 inside 1920x1080 in TV
// mode): aliases of the full-size memory, so the size comes from a setting of its own somewhere. To find it, each time
// the game asks NVN for that size (a texture builder's SetSize2D, a texture made with it, a viewport or a scissor) the
// chain of return addresses into its code is logged once, as main+offset (the frame records x29/x30 the game's compiler
// keeps). Once, too, the game's writable data is searched for the numbers that make that size: the float 0.703125
// (900/1280 and 1350/1920), 0.7, and the int pairs 900,540 / 1350,810 / 1280,720 next to each other.
// Those addresses, with the "sondas" file (loader/probe.h), are where the next round looks at the game's own code.

#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>
#include <vector>

#include "nnsdk/host.h"
#include "nnsdk/runtime.h"
#include "nnsdk/nvn/nvn.h"

namespace nvn::res_probe {

// (GOD EATER 3's 1600x900 was found with this: loader/ge3_display.cpp. PROBE now: its 1280x720 handheld picture, which
// the window crop and the HUD's viewports keep with a wider screen)
inline bool scene_size(int w, int h) {
    return (w == 900 && h == 540) || (w == 1350 && h == 810) || (w == 1280 && h == 720);
}

// The game's writable data inside main (from /proc/self/maps: rw ranges in [base, base + size)), searched once.
inline void scan_main_data() {
    const uint8_t* base = nnsdk::host().main_base;
    const size_t size = nnsdk::host().main_size;
    if (!base || !size) return;
    const uintptr_t lo = reinterpret_cast<uintptr_t>(base), hi = lo + size;
    FILE* maps = fopen("/proc/self/maps", "r");
    if (!maps) return;
    int hits = 0;
    char line[512];
    while (fgets(line, sizeof line, maps) && hits < 64) {
        uintptr_t a = 0, b = 0;
        char perms[8] = {};
        if (sscanf(line, "%" SCNxPTR "-%" SCNxPTR " %7s", &a, &b, perms) != 3) continue;
        if (b <= lo || a >= hi || perms[0] != 'r' || perms[1] != 'w') continue;
        a = std::max(a, lo), b = std::min(b, hi);
        NVN_LOG("[res probe] main data main+0x%" PRIxPTR "..main+0x%" PRIxPTR "\n", a - lo, b - lo);
        const auto* words = reinterpret_cast<const uint32_t*>(a);
        const size_t n = (b - a) / 4;
        for (size_t i = 0; i + 1 < n && hits < 64; i++) {
            const uint32_t v = words[i];
            const char* what = nullptr;
            if (v == 0x3F340000u) what = "float 0.703125";
            else if (v == 0x3F333333u) what = "float 0.7";
            else if (v == 900 && words[i + 1] == 540) what = "int 900,540";
            else if (v == 1350 && words[i + 1] == 810) what = "int 1350,810";
            else if (v == 1280 && words[i + 1] == 720) what = "int 1280,720";
            else if (v == 1600 && words[i + 1] == 900) what = "int 1600,900";
            else if (v == 1920 && words[i + 1] == 1080) what = "int 1920,1080";
            else if (v == 0x3F555555u || v == 0x3F555556u) what = "float 0.8333";
            else if (v == 0x44C80000u && words[i + 1] == 0x44610000u) what = "float 1600,900";
            if (!what) continue;
            hits++;
            NVN_LOG("[res probe] %s at main+0x%" PRIxPTR "\n", what, a - lo + i * 4);
        }
    }
    fclose(maps);
    NVN_LOG("[res probe] main data searched: %d match(es)\n", hits);
}

}  // namespace nvn::res_probe
namespace nnsdk { void heap_range(uintptr_t& base, size_t& size); }
namespace nvn::res_probe {

// PROBE (GOD EATER 3's HUD at 21:9): with a 2520-wide screen the game draws every HUD element 1.3125 times its size
// (2520 / 1920). Searched at each frame capture in the game's data and heap: the float 1.3125 and its inverse, 2520.0,
// and the 1080 * 1.3125 / 1080 / 1.3125 the scale would give vertically, each place logged as main+ or heap+offset.
inline void value_scan() {
    const uint8_t* base = nnsdk::host().main_base;
    const size_t size = nnsdk::host().main_size;
    if (!base || !size) return;
    uintptr_t heap = 0;
    size_t heap_size = 0;
    nnsdk::heap_range(heap, heap_size);
    const uintptr_t lo = reinterpret_cast<uintptr_t>(base), hi = lo + size;
    FILE* maps = fopen("/proc/self/maps", "r");
    if (!maps) return;
    struct Want {
        uint32_t bits;
        const char* what;
    };
    static constexpr Want kWants[] = {{0x3FA80000u, "float 1.3125"}, {0x3F430C31u, "float 0.7619 (1/1.3125)"},
                                      {0x3F430C30u, "float 0.7619 (1/1.3125)"}, {0x451D8000u, "float 2520"},
                                      {0x44B13000u, "float 1417.5"}, {0x444DB6DBu, "float 822.86"},
                                      {0x444DB6DCu, "float 822.86"}};
    int hits = 0;
    char line[512];
    NVN_LOG("[value scan] the game's data and heap\n");
    while (fgets(line, sizeof line, maps) && hits < 200) {
        uintptr_t a = 0, b = 0;
        char perms[8] = {};
        if (sscanf(line, "%" SCNxPTR "-%" SCNxPTR " %7s", &a, &b, perms) != 3 || perms[0] != 'r') continue;
        const bool in_main = b > lo && a < hi && perms[1] == 'w';
        const bool in_heap = heap_size && b > heap && a < heap + heap_size;
        if (!in_main && !in_heap) continue;
        const uintptr_t from = in_main ? lo : heap, to = in_main ? hi : heap + heap_size;
        a = std::max(a, from), b = std::min(b, to);
        const auto* words = reinterpret_cast<const uint32_t*>(a);
        const size_t n = (b - a) / 4;
        for (size_t i = 0; i < n && hits < 200; i++) {
            const uint32_t v = words[i];
            if ((v & 0xFF000000u) != 0x3F000000u && (v & 0xFF000000u) != 0x45000000u && (v & 0xFF000000u) != 0x44000000u)
                continue;
            for (const Want& w : kWants)
                if (v == w.bits) {
                    hits++;
                    NVN_LOG("[value scan] %s at %s+0x%" PRIxPTR " (next: %08x %08x %08x %08x)\n", w.what, in_main ? "main" : "heap",
                            a - from + i * 4, i + 1 < n ? words[i + 1] : 0, i + 2 < n ? words[i + 2] : 0,
                            i + 3 < n ? words[i + 3] : 0, i + 4 < n ? words[i + 4] : 0);
                }
        }
    }
    fclose(maps);
    NVN_LOG("[value scan] done: %d place(s)\n", hits);
}

// The scene's viewport (set by the game at main+0x1387818 in 1.5.2, from the probe): its size each time it changes, to
// see when the game takes a new scene resolution (scene_resolution.cpp)
inline void scene_viewport(uintptr_t caller, int w, int h) {
    const uint8_t* base = nnsdk::host().main_base;
    if (!base || caller - reinterpret_cast<uintptr_t>(base) != 0x1387818) return;
    static std::atomic<uint64_t> last{0};
    static std::atomic<int> logged{0};
    const uint64_t now = (static_cast<uint64_t>(static_cast<uint32_t>(w)) << 32) | static_cast<uint32_t>(h);
    if (last.exchange(now) != now && logged.fetch_add(1) < 60) NVN_LOG("scene viewport now %dx%d\n", w, h);
}

// Pass census: every render pass of one frame of the game, after each change of the scene resolution (90 presented
// frames later, so the targets are remade) and once at presented frame 900: the size of its attachments, the format of
// the first color and the depth, the rectangle its draws can touch and the viewport when it begins. That says which
// passes take the new size and which don't (the main 3D pass, the final picture). At most 160 lines per census.
inline std::atomic<int> census_countdown{900};  // presented frames to go (scene_resolution counts down); <0: none
inline std::atomic<bool> census_wanted{false};    // the next frame of the game is counted
inline std::atomic<int> census_number{0};

// From the presenting thread once a frame (scene_resolution)
inline void census_tick() {
    const int left = census_countdown.load(std::memory_order_relaxed);
    if (left < 0) return;
    if (left == 0) {
        census_wanted.store(true);
        census_countdown.store(-1);
    } else {
        census_countdown.store(left - 1, std::memory_order_relaxed);
    }
}
inline void census_after_change() { census_countdown.store(90); }

// Logs where in the game's code this came from, once per distinct chain (at most 8 per kind of call).
[[gnu::noinline]] inline void hit(const char* what, int w, int h) {
    const uint8_t* base = nnsdk::host().main_base;
    const size_t size = nnsdk::host().main_size;
    if (!base) return;
    static std::once_flag scanned;
    std::call_once(scanned, scan_main_data);
    const uintptr_t lo = reinterpret_cast<uintptr_t>(base), hi = lo + size;
    uintptr_t chain[10] = {};
    int count = 0;
    auto fp = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
    for (int depth = 0; depth < 32 && count < 10; depth++) {
        if (!fp || (fp & 0xF)) break;
        const auto* record = reinterpret_cast<const uintptr_t*>(fp);
        const uintptr_t next = record[0], lr = record[1] & 0x0000FFFFFFFFFFFFull;  // (no pointer authentication bits)
        if (lr >= lo && lr < hi) chain[count++] = lr - lo;
        if (next <= fp || next - fp > (1u << 20)) break;  // (end of the chain, or not a frame record)
        fp = next;
    }
    static std::mutex m;
    static std::set<std::vector<uintptr_t>> seen;
    static std::atomic<int> logged_total{0};
    std::lock_guard<std::mutex> lock(m);
    std::vector<uintptr_t> key(chain, chain + count);
    key.insert(key.begin(), reinterpret_cast<uintptr_t>(what));
    if (logged_total.load() >= 48 || !seen.insert(key).second) return;
    int same_kind = 0;
    for (const auto& k : seen) same_kind += k[0] == reinterpret_cast<uintptr_t>(what);
    if (same_kind > 8) return;
    logged_total++;
    char text[400];
    int at = snprintf(text, sizeof text, "[res probe] %s %dx%d from", what, w, h);
    for (int k = 0; k < count && at < static_cast<int>(sizeof text) - 24; k++)
        at += snprintf(text + at, sizeof text - at, " main+0x%" PRIxPTR, chain[k]);
    if (count == 0) snprintf(text + at, sizeof text - at, " (no frame in the game's code)");
    NVN_LOG("%s\n", text);
}

}  // namespace nvn::res_probe
