// MH Stories 2: the 3D scene's resolution (Settings → Display → Resolution).
//
// The game has its own dynamic resolution, built into its renderer (version 1.5.2, main):
//  - 17 quality levels. A scaled target's size is its full size times a (width, height) factor pair of the current
//    level, from one of these tables (each 17 pairs, made the first time they're needed, each with its guard byte):
//      main+0x2521cd0  field and battle (the game's own ladder: width 1.0, 0.95 .. 0.2, height always 1.0)
//      main+0x2521c48  their other targets (the same kind of ladder)
//      main+0x24082a8  title / save menu scene (17 x 0.703125 x 0.75: 900x540 of 1280x720)
//      main+0x2408330  its half-size targets (17 x 0.5 x 0.46875)
//    Sizes are worked out at main+0x138ce50, which reads the table each time a target is made. Which factors count is
//    a mask at renderer+0x10a3644: bit 0 width, bit 1 height. In the field the game moves the level itself (widths
//    1280, 1216, 1152 ..: the [census] of 2026-12-04 and the 304x180 / 288x180 copies of a 320x180 target).
//  - The renderer (the object at *(main+0x2521bb0)) remakes its scaled targets at main+0x138d3c0 when the level changes
//    or when the byte at +0x10a341d is set (checked each frame at main+0x1386738, while +0x10a3418 is on).
//
// What this does, once per presented frame: every level of every table gets the same pair, worked out from that table's
// own level 0 and the chosen resolution, times our dynamic resolution step; the mask gets the height bit while ours are
// in; then the byte asks the game to remake its targets, on its own thread, the same way its level changes do. A table
// is written only once its guard says the game made it (before, the game would write its own values over ours), and is
// checked every frame (written again, and the targets remade, if the game put its own back). With the game's own
// settings (no resolution file, dynamic resolution off) the tables get the game's values back and the mask its own bits.
// Code words at those addresses are checked first: another version of the game gets nothing written.
//
// Base resolution: <datos>/resolution_240 .. resolution_720: the field at 448x240, 640x368, 768x432, 832x480, 1024x576,
// 1152x656 or 1280x720 of its 1280x720 targets (docked: the same share of 1920x1080), sizes the game's chains of smaller
// targets halve exactly (snap, below); the menu scene the same lines in its own 5:3 shape. Without one, the game's own
// (the field at full size with its own dynamic width, the menu at 900x540).
// Dynamic resolution: dynres_standard (down to 73 %), dynres_wide (down to 50 %); off without them. While ours is on,
// the game's own level makes no difference (every level holds the same pair). The regulator is MH Rise's (window.cpp,
// dynamic_resolution): down a step when the last 8 frames average over 91 % of the frame time or two pass it (at least 15
// frames after the last change, and only if the CPU side fits: lowering the resolution doesn't help a CPU-bound frame);
// up after 90 frames if the worst of them, scaled by the pixels of the step above, fits in 78 %.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>

#include "nnsdk/host.h"
#include "nnsdk/runtime.h"
#include "nnsdk/nvn/flags.h"
#include "nnsdk/nvn/nvn.h"
#include "nnsdk/nvn/res_probe.h"

namespace nvn {
bool game_gpu_frame(uint64_t& serial, int64_t& ns);  // (commands.h)
uint64_t last_frame_run_ns();
namespace {

constexpr int kEntries = 17;
constexpr size_t kRendererPtr = 0x2521bb0;  // the renderer object's pointer
constexpr size_t kScalingOn = 0x10a3418;    // (renderer) its scaled targets are in use
constexpr size_t kRemake = 0x10a341d;       // (renderer) remake the scaled targets next frame
constexpr size_t kLevel = 0x10a342c;        // (renderer) current level
constexpr size_t kMask = 0x10a3644;         // (renderer) bit 0: width factors count, bit 1: height factors

struct Table {
    size_t at, guard;
    int main;  // the table its sizes follow (kTables index): its own pairs are its level 0 times main's ratio
    bool menu;
    const char* name;
};
constexpr Table kTables[] = {
    {0x2521cd0, 0x2521c38, 0, false, "field"},
    {0x2521c48, 0x2521c30, 0, false, "field (other targets)"},
    {0x24082a8, 0x2408188, 2, true, "menu scene"},
    {0x2408330, 0x2408190, 2, true, "menu scene (half size)"},
};

// Sizes that the game's chains of smaller targets halve exactly, as its own do. Its blur and glow passes (down to 1/32 of
// the scene: 426x240 -> 213x120 -> 106x60 -> 53x30 -> 26x15 -> 13x7) work out their texel offsets from the unrounded
// size: with 426.67 wide and 7.5 high they read past the edges of the small targets, and those clamped edges came up as
// streaks on the right and at the bottom. The game's own sizes have widths in steps of 64 (1280, 1216, 1152 ..) and
// heights in steps of 16 (720): so do these. The factors sit a quarter pixel above the size (the game truncates).
int snap(float v, int step) { return std::max(step, static_cast<int>(std::lround(v / step)) * step); }
struct Pixels {
    int w, h;
};
// The game's handheld screen width: 1280, or wider with Display → Aspect ratio (loader/game_window.cpp, which says so in
// NIER_ANCHO_JUEGO). The tables are shares of it; the heights stay out of 720.
int screen_width() {
    static const int w = [] {
        int handheld = 0, docked = 0;
        if (const char* s = getenv("NIER_ANCHO_JUEGO")) sscanf(s, "%d %d", &handheld, &docked);
        return handheld >= 64 && handheld <= 1920 ? handheld : 1280;
    }();
    return w;
}
Pixels base_pixels(int height) {  // the chosen base resolution's scene, out of screen_width() x 720
    int h = 720;
    switch (height) {
        case 240: h = 240; break;
        case 360: h = 368; break;
        case 432: h = 432; break;
        case 480: h = 480; break;
        case 576: h = 576; break;
        case 648: h = 656; break;
        default: break;
    }
    const int sw = screen_width();
    // (at 1280: 448, 640, 768, 832, 1024, 1152, 1280, as before)
    return {h == 720 ? sw : std::min(sw, snap(float(height ? height : 720) * sw / 720.0f, 64)), h};
}
constexpr int kTableCount = static_cast<int>(std::size(kTables));

// Code that must be there: the check of kRemake (main+0x1386738), the table reads (main+0x138cebc, 0x138ced8), the
// default tables (main+0x138cf08) and the mask read (main+0x138cf34)
constexpr struct {
    size_t at;
    uint32_t word;
} kCode[] = {{0x1386738, 0x528683a8}, {0x138673c, 0x72a02148}, {0x1386740, 0x38686a68}, {0x138cebc, 0xf86b788a},
             {0x138ced8, 0x8b0b0d49}, {0x138cf08, 0x90007cca}, {0x138cf0c, 0x9112e14a}, {0x138cf10, 0xf86b794a},
             {0x138cf34, 0x5286c889}, {0x138cf38, 0x72a02149}, {0x138cf3c, 0xb8696805}};

constexpr float kStandard[] = {1.0f, 0.93334f, 0.86667f, 0.80001f, 0.73334f};
constexpr float kWide[] = {1.0f, 0.9375f, 0.875f, 0.8125f, 0.75f, 0.6875f, 0.625f, 0.5625f, 0.5f};

struct TableState {
    bool saved = false;            // game[] holds the game's own values
    float game[kEntries * 2] = {};  // (width, height) per level
    bool ours = false;              // the table holds ours
    float w = 0, h = 0;             // ours
};

struct SceneResolution {
    bool checked = false, known = false;
    TableState tables[kTableCount];
    bool mask_ours = false;
    uint32_t game_mask = 0;
    bool remake = false;  // a remake is still to be asked for (no renderer yet)
    int remakes = 0;
    int level = 0, since_change = 1000;
    int64_t samples[90] = {};
    int count = 0, next = 0;
    uint64_t serial = 0;
    int logged = 0;
};
SceneResolution g_scene;

uint8_t* main_at(size_t offset) { return const_cast<uint8_t*>(nnsdk::host().main_base) + offset; }
volatile float* table(const Table& t) { return reinterpret_cast<volatile float*>(main_at(t.at)); }
bool made(const Table& t) { return (__atomic_load_n(main_at(t.guard), __ATOMIC_ACQUIRE) & 1) != 0; }

bool check(SceneResolution& s) {
    if (s.checked) return s.known;
    s.checked = true;
    if (!nnsdk::host().main_base || nnsdk::host().main_size < 0x2521d60) {
        NVN_LOG("scene resolution: main too small: off\n");
        return false;
    }
    for (const auto& c : kCode) {
        uint32_t word;
        memcpy(&word, main_at(c.at), 4);
        if (word != c.word) {
            NVN_LOG("scene resolution: main+0x%zx is %08x, not %08x: not version 1.5.2: off\n", c.at, word, c.word);
            return false;
        }
    }
    s.known = true;
    return true;
}

uint8_t* renderer() {
    uintptr_t p;
    memcpy(&p, main_at(kRendererPtr), sizeof p);
    return reinterpret_cast<uint8_t*>(p);
}

// The chosen base resolution's height (lines of 720); 0: the game's own
int base_height() {
    // (NVN_FLAG wants a literal: one per line)
    return NVN_FLAG("resolution_720") ? 720 : NVN_FLAG("resolution_648") ? 648 : NVN_FLAG("resolution_576") ? 576
         : NVN_FLAG("resolution_480") ? 480 : NVN_FLAG("resolution_432") ? 432 : NVN_FLAG("resolution_360") ? 360
         : NVN_FLAG("resolution_240") ? 240 : 0;
}

void log_table(const char* what, const Table& t, const float* v) {
    char text[480];
    int at = snprintf(text, sizeof text, "scene resolution: %s %s table (main+0x%zx):", what, t.name, t.at);
    for (int i = 0; i < kEntries && at < static_cast<int>(sizeof text) - 24; i++)
        at += snprintf(text + at, sizeof text - at, " %.4g/%.4g", v[2 * i], v[2 * i + 1]);
    NVN_LOG("%s\n", text);
}

// Asks the game to remake its scaled targets (with the tables as they are now). Before the renderer exists there's
// nothing to remake: it makes them from the tables in the first place.
void ask_remake(SceneResolution& s) {
    uint8_t* r = renderer();
    if (!r) {
        s.remake = true;
        return;
    }
    volatile uint8_t* on = r + kScalingOn;
    if (*on > 1) {  // (a bool: anything else means this isn't the object it should be)
        static bool told = false;
        if (!told) {
            NVN_LOG("scene resolution: renderer+0x%zx is %u, not a bool: no remake\n", kScalingOn, static_cast<unsigned>(*on));
            told = true;
        }
        s.remake = false;
        return;
    }
    *(r + kRemake) = 1;
    s.remake = false;
    res_probe::census_after_change();
    if (s.remakes++ < 40)
        NVN_LOG("scene resolution: remaking the scaled targets (scaling %s, level %u, mask 0x%x)\n",
                *on ? "on" : "off (the game's own: full size)", static_cast<unsigned>(*reinterpret_cast<volatile uint32_t*>(r + kLevel)),
                static_cast<unsigned>(*reinterpret_cast<volatile uint32_t*>(r + kMask)));
}

// The height bit of the mask while ours are in (the field's own ladder only scales the width); the game's bits back after
bool set_mask(SceneResolution& s, bool ours) {
    uint8_t* r = renderer();
    if (!r) return false;
    volatile uint32_t* mask = reinterpret_cast<volatile uint32_t*>(r + kMask);
    const uint32_t now = *mask;
    if (ours) {
        if (!s.mask_ours) {
            s.game_mask = now, s.mask_ours = true;
            NVN_LOG("scene resolution: the game's mask is 0x%x\n", now);
        }
        if ((now & 3) == 3 || (now & 0x80000000u)) return false;  // (both already; bit 31: no scaling at all)
        *mask = now | 3;
        return true;
    }
    if (!s.mask_ours) return false;
    s.mask_ours = false;
    if (now == (s.game_mask | 3) && now != s.game_mask) {
        *mask = s.game_mask;
        return true;
    }
    return false;
}

}  // namespace

// From the presenting thread, once a frame. period_ns: the frame's time budget.
// Probe for Display → Aspect ratio (loader/game_window.cpp): the renderer's screen sizes as the game runs, logged when
// they change. +0x109fb68 / +0x109fb70: the docked and handheld sizes the renderer starts with (main+0x1382dac), +0x109fb78
// the mode; +0xe8 / +0xf0 / +0x1070648: copies of the current one; +0x10988b0: one more, from main+0x1381e10.
void screen_probe() {
    static int seen = 0;
    if (seen >= 24) return;
    const uint8_t* r = renderer();
    if (!r) return;
    static int32_t last[16] = {};
    const size_t at[] = {0xe8, 0xec, 0xf0, 0xf4, 0x109fb68, 0x109fb6c, 0x109fb70, 0x109fb74, 0x109fb78, 0x1070648, 0x107064c,
                         0x10988b0, 0x10988b4};
    int32_t now[16] = {};
    bool changed = false;
    for (size_t k = 0; k < std::size(at); k++) {
        memcpy(&now[k], r + at[k], 4);
        changed |= now[k] != last[k];
    }
    if (!changed) return;
    memcpy(last, now, sizeof last);
    seen++;
    NVN_LOG("[screen probe] renderer +0xe8 %dx%d +0xf0 %dx%d | table docked %dx%d handheld %dx%d mode %d | +0x1070648 %dx%d "
            "+0x10988b0 %dx%d\n", now[0], now[1], now[2], now[3], now[4], now[5], now[6], now[7], now[8], now[9], now[10],
            now[11], now[12]);
}

// Our dynamic resolution step (dynres_standard / dynres_wide), moved once a frame from the game's GPU time: its factor
float regulate(SceneResolution& s, int64_t period_ns) {
    const bool wide = NVN_FLAG("dynres_wide"), standard = !wide && NVN_FLAG("dynres_standard");
    const float* rates = wide ? kWide : kStandard;
    const int levels = wide ? static_cast<int>(std::size(kWide)) : static_cast<int>(std::size(kStandard));
    if (!wide && !standard) {
        s.level = 0, s.count = s.next = 0, s.since_change = 1000;
    } else {
        s.level = std::min(s.level, levels - 1);
        int64_t gpu = 0;
        if (nvn::game_gpu_frame(s.serial, gpu) && gpu > 0) {
            const double budget = static_cast<double>(period_ns);
            gpu = std::min<int64_t>(gpu, static_cast<int64_t>(1.5 * budget));  // (a hitch isn't the scene's load)
            s.samples[s.next] = gpu;
            s.next = (s.next + 1) % 90;
            s.count = std::min(s.count + 1, 90);
            s.since_change++;
            auto last = [&](int k) { return s.samples[(s.next - 1 - k + 180) % 90]; };
            int level = s.level;
            if (s.count >= 8 && s.since_change >= 15 && level + 1 < levels) {
                double sum = 0;
                int over = 0;
                for (int k = 0; k < 8; k++) sum += last(k), over += last(k) > budget;
                const bool cpu_fits = nvn::last_frame_run_ns() < 0.85 * budget;
                if ((sum / 8 > 0.91 * budget || over >= 2) && cpu_fits) level++;
            }
            if (level == s.level && s.count >= 90 && s.since_change >= 90 && level > 0) {
                int64_t worst = 0;
                for (int k = 0; k < 90; k++) worst = std::max(worst, last(k));
                const double up = static_cast<double>(rates[level - 1]) / rates[level];
                if (worst * up * up < 0.78 * budget) level--;
            }
            if (level != s.level) {
                if (s.logged++ < 40)
                    NVN_LOG("dynamic resolution: x%.3f -> x%.3f, game GPU %.1f ms of %.1f\n", rates[s.level], rates[level],
                            gpu / 1e6, budget / 1e6);
                s.level = level;
                s.since_change = 0;
            }
        }
    }
    return (wide || standard) ? rates[s.level] : 1.0f;
}

// GOD EATER 3 (build C0F144F5139F542E): the 3D resolution through the game's own scene viewport scale, two floats (width,
// height) at *(main+0x81341d8)+0x3fd0, 1.0 in the retail game, read by every pass that sizes the scene (the camera, the
// post effects, main+0x1046748 -> CPostEffect::SetRenderSceneViewportScale). The scene's targets are made once, at the
// size loader/ge3_display.cpp sets (1600x900, or 1920x1080 / 2560x1440 for 1080p / 1440p: NIER_GE3_ESCENA); the game
// draws at a share of them. That share is the chosen lines (Settings → Display → 3D resolution, ge3_res_*, live) out of
// the targets' times our dynamic resolution step, written every frame it differs.
constexpr uint8_t kGe3Build[8] = {0xC0, 0xF1, 0x44, 0xF5, 0x13, 0x9F, 0x54, 0x2E};
constexpr size_t kGe3SceneObject = 0x81341d8, kGe3SceneScale = 0x3fd0;

bool ge3() {
    static const bool is = nnsdk::host().main_base && memcmp(nnsdk::host().main_build_id, kGe3Build, sizeof kGe3Build) == 0;
    return is;
}

int ge3_target_lines() {
    static const int lines = [] {
        int w = 0, h = 0;
        if (const char* e = getenv("NIER_GE3_ESCENA")) sscanf(e, "%d %d", &w, &h);
        return h >= 120 && h <= 2160 ? h : 900;
    }();
    return lines;
}

int ge3_chosen_lines() {
    // (NVN_FLAG wants a literal: one per line)
    return NVN_FLAG("ge3_res_240") ? 240 : NVN_FLAG("ge3_res_360") ? 360 : NVN_FLAG("ge3_res_480") ? 480
         : NVN_FLAG("ge3_res_540") ? 540 : NVN_FLAG("ge3_res_720") ? 720 : NVN_FLAG("ge3_res_810") ? 810
         : NVN_FLAG("ge3_res_900") ? 900 : NVN_FLAG("ge3_res_1080") ? 1080 : NVN_FLAG("ge3_res_1440") ? 1440 : 0;
}

// The handheld picture (loader/ge3_display.cpp: the record at main+0xe9b4ec loads these each frame): [0] the screen
// (width | 720 << 32), [1] the scene (width | lines << 32), [2] two floats (1.0, the scene's lines / 720)
}  // namespace nvn
extern "C" __attribute__((visibility("default"))) volatile uint64_t nnsdk_ge3_handheld[3] = {
    1280ull | 720ull << 32, 1137ull | 640ull << 32, 0x3F638E393F800000ull};
// 1 while the scene scale is ours: the game's own stores to it (its own dynamic resolution, loader/ge3_display.cpp
// guard_scene_scale) are skipped then, so it stays what we set. It's ours from the first frame we see the scale on,
// unless <data>/ge3_game_dynres (ge3.ini) gives it back to the game's dynamic resolution while nothing is chosen.
extern "C" __attribute__((visibility("default"))) volatile uint32_t nnsdk_ge3_scale_ours = 0;
namespace nvn {

int ge3_target_width() {
    static const int width = [] {
        int w = 0, h = 0;
        if (const char* e = getenv("NIER_GE3_ESCENA")) sscanf(e, "%d %d", &w, &h);
        return w >= 160 && w <= 4096 ? w : 1600;
    }();
    return width;
}

double ge3_shape() {
    static const double shape = [] {
        const char* e = getenv("NIER_GE3_FORMA");
        const double v = e ? atof(e) : 0.0;
        return v > 0.5 && v < 4.0 ? v : 16.0 / 9.0;
    }();
    return shape;
}

bool ge3_hud_wide() {
    static const bool wide = [] {
        const char* e = getenv("NIER_GE3_HUD");
        return e && strcmp(e, "wide") == 0;
    }();
    return wide;
}

// GOD EATER 3 in handheld mode with another shape and the HUD stretched: the window's crop the game asks for (1280x720,
// its screen) as wide as the shape, where the runtime stretches its picture to (executor.cpp, ge3_window_wide)
void ge3_crop(int& w, int& h) {
    if (!ge3() || nnsdk::tv_mode() || ge3_hud_wide() || w != 1280 || h != 720) return;
    const double shape = ge3_shape();
    if (std::fabs(shape - 16.0 / 9.0) < 0.01) return;
    w = std::clamp(static_cast<int>(std::lround(720 * shape / 8)) * 8, 640, 1920);
}

// Handheld: the screen as wide as the shape at 720 lines (in steps of 8, no wider than the 1920 window), the scene at the
// chosen lines (the game's own: 640) times the dynamic step, no bigger than the targets
// The handheld record: the screen (1280x720, or W x 720 with the wide HUD) and the game's own scene, 640 lines as wide
// as the shape (1137 at 16:9), which it keeps. A chosen 3D resolution isn't the record's: the game sizes its passes and
// the scene's copy to the screen from that first scene times its scene scale, so the size goes there (the record
// changing too made the copy read another size than the passes drew: the scene repeated in tiles). Returns that
// scale: the chosen lines (the game's 640 without one) times the dynamic step, over 640, no bigger than the targets.
float ge3_handheld(int chosen, float rate) {
    const int screen_w = std::clamp(static_cast<int>(std::lround(720 * ge3_shape() / 8)) * 8, 640, 1920);
    // (rounded down, as the game's own 1137 for 640 lines of 1280x720)
    const int base_w = std::min(static_cast<int>(640 * static_cast<double>(screen_w) / 720.0), ge3_target_width());
    const int lines = static_cast<int>(std::lround((chosen > 0 ? chosen : 640) * rate));
    float scale = std::max(static_cast<float>(lines) / 640.0f, 0.15f);
    scale = std::min({scale, static_cast<float>(ge3_target_lines()) / 640.0f,
                      static_cast<float>(ge3_target_width()) / static_cast<float>(base_w)});
    const float share = 640.0f / 720.0f;
    uint32_t share_bits;
    memcpy(&share_bits, &share, 4);
    // (Stretched HUD: the game's screen stays 1280x720 and only the scene is as wide as the shape; ge3_hud_wide)
    const uint64_t screen = static_cast<uint64_t>(ge3_hud_wide() ? screen_w : 1280) | 720ull << 32;
    const uint64_t scene = static_cast<uint64_t>(base_w) | 640ull << 32;
    const uint64_t floats = 0x3F800000ull | static_cast<uint64_t>(share_bits) << 32;
    static float logged_scale = -1;
    static int logged = 0;
    if ((nnsdk_ge3_handheld[1] != scene || nnsdk_ge3_handheld[0] != screen || scale != logged_scale) && logged++ < 60)
        NVN_LOG("[resolution] handheld: the scene at %dx%d (x%.3f of the game's %dx640), the picture %dx720\n",
                static_cast<int>(base_w * scale), static_cast<int>(640 * scale), scale, base_w,
                static_cast<int>(screen & 0xFFFFFFFF));
    logged_scale = scale;
    nnsdk_ge3_handheld[0] = screen;
    nnsdk_ge3_handheld[1] = scene;
    nnsdk_ge3_handheld[2] = floats;
    return scale;
}

void ge3_scene(SceneResolution& s, int64_t period_ns) {
    uint64_t object = 0;
    memcpy(&object, main_at(kGe3SceneObject), sizeof object);
    if (object < 0x10000 || (object & 7)) return;
    auto* scale = reinterpret_cast<volatile float*>(object + kGe3SceneScale);
    const float now_w = scale[0], now_h = scale[1];
    // (0: the object made again while its own store of 1.0 was skipped by the guard; ours goes there)
    const bool unset = now_w == 0.0f && now_h == 0.0f;
    if (!unset && !(now_w > 0.05f && now_w <= 4.0f && now_h > 0.05f && now_h <= 4.0f)) return;  // not what we know
    const int target = ge3_target_lines(), chosen = ge3_chosen_lines();
    const float rate = regulate(s, period_ns);
    // The game's own dynamic resolution is off: the scale is always ours (1.0 with nothing chosen, our dynamic
    // resolution's steps with Dynamic resolution on). It moved the scale by itself (0.95, 0.75 x 0.95 in handheld),
    // and every way of sharing it with ours (writing ours each frame, only while a size was chosen) left frames whose
    // passes read different sizes: flicker. ge3_game_dynres gives it back to the game while nothing is chosen.
    const bool game_dynres = NVN_FLAG("ge3_game_dynres");
    static float ours = -1.0f;  // what we last wrote (-1: the game's)
    static int game_logged = 0;
    // The game has its own dynamic resolution: it moves this scale itself (0.95, 0.75 x 0.95 in handheld) as its GPU
    // time goes. With ours written over it every frame the two took turns, and the passes of a frame read different
    // sizes: the picture flickered at any chosen 3D resolution. Its stores are skipped while the scale is ours
    // (nnsdk_ge3_scale_ours, loader/ge3_display.cpp guard_scene_scale); a change seen here anyway is one it missed.
    if (ours >= 0 && !unset && (now_w != ours || now_h != ours) && game_logged < 30) {
        game_logged++;
        NVN_LOG("[resolution] the game set its scene scale to %.3f x %.3f (ours %.3f): a store the guard missed\n", now_w,
                now_h, ours);
    }
    struct OwnedFlag {  // nnsdk_ge3_scale_ours follows `ours` on every return
        const float& v;
        ~OwnedFlag() { nnsdk_ge3_scale_ours = v >= 0 ? 1u : 0u; }
    } owned_flag{ours};
    if (!nnsdk::tv_mode()) {
        // Handheld: the game's passes size the scene from its first handheld record (640 lines, as wide as the shape)
        // times this scale, 1.0 in the game. A chosen 3D resolution (or our dynamic resolution) is that scale; the
        // record keeps the game's own scene (see ge3_handheld). With everything at the game's own it's left alone.
        float want_scale = ge3_handheld(chosen, rate);
        // 21:9 by the screen's width (a screen of fewer than 1080 lines, 1920x824: loader/ge3_display.cpp): at a scale of
        // exactly 1.0 the game lights the scene as if its targets were the 16:9 ones (the lit picture in 3x2 tiles,
        // the depth whole), at any other it scales them right (240p was fine). So there the scale is always ours, and
        // its 1.0 is a hair under.
        static const bool fit_width = [] {
            int w = 0, h = 0;
            const char* e = getenv("NIER_GE3_BUFFER");
            return e && sscanf(e, "%d %d", &w, &h) == 2 && h > 0 && h < 1080;
        }();
        if (fit_width && want_scale >= 1.0f) want_scale = 0.9995f;
        const bool needed = chosen > 0 || rate != 1.0f || fit_width || !game_dynres;
        static float game_seen = -1.0f;
        static int game_seen_logged = 0;
        if (ours < 0 && now_w != game_seen) {
            game_seen = now_w;
            if (game_seen_logged++ < 30)
                NVN_LOG("[resolution] handheld: the game's own scene scale %.3f x %.3f\n", now_w, now_h);
        }
        if (needed) {
            if (now_w != want_scale || now_h != want_scale) scale[0] = want_scale, scale[1] = want_scale;
            ours = want_scale;
        } else if (ours >= 0) {
            scale[0] = 1.0f, scale[1] = 1.0f;  // (the game's own again)
            ours = -1.0f;
        }
        return;
    }
    const float base = chosen > 0 && chosen < target ? static_cast<float>(chosen) / static_cast<float>(target) : 1.0f;
    if (base == 1.0f && rate == 1.0f && game_dynres) {
        if (ours >= 0) {
            scale[0] = 1.0f, scale[1] = 1.0f;
            ours = -1.0f;
        }
        return;
    }
    const float want = std::max(0.1f, base * rate);
    if (now_w != want || now_h != want) {
        scale[0] = want;
        scale[1] = want;
    }
    ours = want;
    static float logged = -1;
    static int lines_logged = 0;
    if (want != logged && lines_logged < 60) {
        NVN_LOG("[resolution] the scene at %d lines (x%.3f of the %d-line targets)\n", static_cast<int>(target * want + 0.5f),
                want, target);
        logged = want;
        lines_logged++;
    }
}

void scene_resolution(int64_t period_ns) {
    SceneResolution& s = g_scene;
    if (ge3()) {
        ge3_scene(s, period_ns);
        return;
    }
    res_probe::census_tick();
    if (!check(s)) return;
    if (getenv("NIER_ANCHO_JUEGO") || NVN_FLAG("registro")) screen_probe();
    const float rate = regulate(s, period_ns);
    const int height = base_height();
    const bool games_own = height == 0 && rate == 1.0f;

    if (s.remake) ask_remake(s);
    bool changed = false;
    for (int k = 0; k < kTableCount; k++) {
        const Table& t = kTables[k];
        TableState& ts = s.tables[k];
        if (!made(t)) continue;
        volatile float* v = table(t);
        if (!ts.saved) {
            for (int i = 0; i < kEntries * 2; i++) ts.game[i] = v[i];
            ts.saved = true;
            log_table("the game's", t, ts.game);
        }
        if (games_own && screen_width() != 1280) {
            // A wider screen (Display → Aspect ratio): the game's own levels, each snapped as ours are. Its steps of 0.05
            // are 64 pixels of 1280, but not of 1664 (0.85 of it is 1414 wide, halved down its glow chains to 707, 353..:
            // the vertical seam, and the picture "adjusting" as the game moves its level while walking)
            const TableState& main_state = s.tables[t.main];
            if (!main_state.saved) continue;
            if (ts.ours && ts.w < 0) continue;  // (done: w < 0 marks these)
            const int sw = screen_width();
            for (int i = 0; i < kEntries; i++) {
                const float mw = main_state.game[2 * i], mh = main_state.game[2 * i + 1];
                const float ratio_w = mw > 0 ? ts.game[2 * i] / mw : 1.0f, ratio_h = mh > 0 ? ts.game[2 * i + 1] / mh : 1.0f;
                const int w_px = std::min(sw, snap(mw * sw, 64)), h_px = std::min(720, snap(mh * 720, 16));
                v[2 * i] = std::min(1.0f, (w_px + 0.25f) / sw * ratio_w);
                v[2 * i + 1] = std::min(1.0f, (h_px + 0.25f) / 720.0f * ratio_h);
            }
            ts.ours = true, ts.w = -1, ts.h = -1;
            changed = true;
            NVN_LOG("scene resolution: %s: the game's own levels, snapped to %d pixels wide\n", t.name, sw);
            continue;
        }
        if (games_own) {
            if (!ts.ours) continue;
            for (int i = 0; i < kEntries * 2; i++) v[i] = ts.game[i];
            ts.ours = false;
            changed = true;
            NVN_LOG("scene resolution: %s: the game's own values again\n", t.name);
            continue;
        }
        // The scene's size out of 1280x720 (the menu's: its own share of it), snapped; this table's level 0 over its main
        // table's level 0 carries it to this table's targets (the menu's half-size table is for 1920x1080 ones).
        const Pixels base = base_pixels(height);
        float px = base.w * rate, py = base.h * rate;
        const TableState& main_state = s.tables[t.main];
        if (!main_state.saved) continue;  // (its main table isn't made yet)
        if (t.menu) {  // the same lines (the game's 540 for its own), in the menu scene's own shape (900x540: 5:3)
            const float game_w = main_state.game[0] * screen_width(), game_h = main_state.game[1] * 720;
            py = (height ? base.h : game_h) * rate;
            px = game_h > 0 ? py * game_w / game_h : px;
        }
        const int w_px = std::min(screen_width(), snap(px, 64)), h_px = std::min(720, snap(py, 16));
        const float ratio_w = main_state.game[0] > 0 ? ts.game[0] / main_state.game[0] : 1.0f;
        const float ratio_h = main_state.game[1] > 0 ? ts.game[1] / main_state.game[1] : 1.0f;
        const float w = std::min(1.0f, (w_px + 0.25f) / screen_width() * ratio_w);
        const float h = std::min(1.0f, (h_px + 0.25f) / 720.0f * ratio_h);
        bool same = ts.ours && ts.w == w && ts.h == h;
        if (same)
            for (int i = 0; i < kEntries && same; i++) same = v[2 * i] == w && v[2 * i + 1] == h;
        if (same) continue;
        if (ts.ours && ts.w == w && ts.h == h) {
            static int told = 0;
            if (told++ < 8) NVN_LOG("scene resolution: %s: the game put its own values back: ours again\n", t.name);
        }
        for (int i = 0; i < kEntries; i++) {
            v[2 * i] = w;
            v[2 * i + 1] = h;
        }
        ts.ours = true, ts.w = w, ts.h = h;
        changed = true;
        static int changes = 0;
        if (changes++ < 80)
            NVN_LOG("scene resolution: %s: %.5f x %.5f (%dx%d of its main table's %dx720)\n", t.name, w, h, w_px, h_px,
                    screen_width());
    }
    changed |= set_mask(s, !games_own || screen_width() != 1280);
    if (changed) ask_remake(s);
}

}  // namespace nvn
