// See ge3_display.h. GOD EATER 3 keeps its screen setup in a struct in its data, main+0x1e6d248 (made by the compiler,
// filled as the game starts at main+0xe95d40): at +0x20 the screen, 1920x1080, then a float, 0.8333333 (5/6), then
// 1.0, and more 1920x1080 pairs. The 3D scene's targets are the screen times that float: 1600x900 (found with the
// [res probe] of 2026-12-08: every 1600x900 texture, viewport and scissor, and the data searched for 1920,1080 and
// 0.8333 next to each other, here and in a copy the game makes later at main+0x8134034). The game only puts its own
// value over it when a start-up setting (*(main+0x47ac430)+0x34, a height in lines) is above 0, which it isn't in the
// retail game: so writing the float before the game starts sets the scene's resolution.
//
// The screen's shape (Settings → Screen → Aspect ratio, experimental), as the PC game's ultrawide fix does it: its
// struct is the same, {1920, 1080, 1.0, 1.0, 1920, 1080} on PC, and the fix (God.Eater.3.2560x1080.Fix.exe, 2022)
// writes 2560x1080 over the first pair only (+0x20 here: the screen the scene's size and the camera follow) and leaves
// the second (+0x30, the window) as it is. Here the first pair gets 1080 lines times the shape (21:9: 2520x1080, 4:3:
// 1440x1080), in steps of 8; the others stay 1920x1080 (the window textures and the HUD's own layout).
//
// Handheld (the census of 2026-12-08): the game doesn't draw at that struct's sizes but at its handheld picture, 1280x720
// for the HUD (and the window's crop) with the 3D scene at 1137x640 (8/9 of it) in the corner of the 1600x900 targets.
// Those come from a record main+0xe9b4ec..0xe9b52c writes each frame as immediates:
//     mov x10, #1137 / movk x10, #640, lsl 32       (the scene)       -> +0x8
//     mov x9, #1280 / movk x9, #720, lsl 32         (the screen)      -> +0x0, +0x10
//     mov x10, #1.0 / movk #8/9 (two floats)        (the scene's share) -> +0x18
// Each becomes a load from nnsdk_ge3_handheld (nnsdk/nvn/scene_resolution.cpp), which the runtime keeps up to date every
// frame: the 3D resolution chosen (live, up to the targets' size), the dynamic step and the screen's shape (21:9:
// 1680x720 of the 1920x1080 window). The shape goes to the runtime in NIER_GE3_FORMA.
//
// Chosen with a file in the data folder (Settings): ge3_res_1080 (1920x1080, the screen's own) or _1440 (2560x1440,
// more than the screen: sharper, much more GPU work) make the targets that big; otherwise they're the game's own
// 1600x900, and the lower ones (ge3_res_240 .. _810) are a share of them the game draws at, changed live
// (nnsdk/game_speed.cpp, ge3_scene_scale). The targets' size goes to the runtime in NIER_GE3_ESCENA. The words around
// it are checked first: another version of the game gets nothing.
#include "loader/ge3_display.h"

#include "loader/imports.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "nnsdk/ini.h"

namespace ge3_display {
namespace {

constexpr uint8_t kBuild[8] = {0xC0, 0xF1, 0x44, 0xF5, 0x13, 0x9F, 0x54, 0x2E};
constexpr size_t kScreen = 0x1e6d268;  // {1920, 1080, scale, 1.0}
constexpr uint32_t kExpected[4] = {1920, 1080, 0x3F555555u, 0x3F800000u};

struct Choice {
    const char* file;
    float scale;
};
constexpr Choice kChoices[] = {
    {"ge3_res_1080", 1.0f},
    {"ge3_res_1440", 4.0f / 3.0f},
};

// The pairs, as offsets from kScreen

double chosen_shape() {
    // 21:9, 16:10 and 4:3 (the game drawn at that shape) are off: with the scene scale left at the game's own 1.0 (the
    // flicker fix) the game lights the wide scene as if its targets were the 16:9 ones, the picture in 3x2 tiles, and
    // its HUD is drawn too big. Stretch to screen (Eden's way, executor.cpp) is what the settings offer instead; an
    // aspect_* line left in ge3.ini by an older build is ignored. ge3_wide_shapes_dev turns them back on, for testing.
    if (!nnsdk::ini::on("ge3_wide_shapes_dev")) return 0;
    if (nnsdk::ini::on("aspect_4_3")) return 4.0 / 3.0;
    if (nnsdk::ini::on("aspect_16_10")) return 16.0 / 10.0;
    if (nnsdk::ini::on("aspect_21_9")) return 21.0 / 9.0;
    // (Stretch to screen isn't a shape for the game: the runtime stretches its 16:9 picture over the screen, as Eden)
    return 0;
}

void set_shape(Module& main) {
    const double shape = chosen_shape();
    if (shape <= 0 || std::fabs(shape - 16.0 / 9.0) < 0.01) return;
    if (kScreen + 0x18 > main.size) return;
    auto* first = reinterpret_cast<uint32_t*>(main.base + kScreen);
    const auto* window = reinterpret_cast<const uint32_t*>(main.base + kScreen + 0x10);
    if (first[0] != 1920 || first[1] != 1080 || window[0] != 1920 || window[1] != 1080) {
        printf("[aspect] main+%#zx isn't 1920x1080 .. 1920x1080 (%ux%u, %ux%u): the shape isn't touched\n", kScreen,
               first[0], first[1], window[0], window[1]);
        return;
    }
    const int w = std::clamp(static_cast<int>(std::lround(1080 * shape / 8)) * 8, 640, 3840);
    first[0] = static_cast<uint32_t>(w);
    printf("[aspect] GOD EATER 3: the screen at %dx1080 (%.3f:1, the window stays 1920x1080; experimental)\n", w, shape);
}

// The handheld record's immediates (see the top), each through a stub that loads its value from nnsdk_ge3_handheld
struct HandheldSite {
    uint32_t at, back;       // the first instruction, where the stub goes back to
    uint32_t words[4];       // what must be there (0: not checked)
    uint32_t nops[2];        // instructions after it that go (0: none)
    unsigned reg, index;     // the register and the table's entry
    uint32_t keep;           // an instruction between them to run in the stub (0: none)
};
constexpr HandheldSite kHandheld[] = {
    {0xe9b4ec, 0xe9b4f0, {0xD2808E2A, 0, 0, 0}, {0xe9b510, 0}, 10, 1, 0},
    {0xe9b4fc, 0xe9b504, {0xD280A009, 0xF2C05A09, 0, 0}, {0, 0}, 9, 0, 0},
    {0xe9b520, 0xe9b530, {0xD2A7F00A, 0x4EA1D801, 0xF2D1C72A, 0xF2E7EC6A}, {0, 0}, 10, 2, 0x4EA1D801},
};
// With a screen wider (or narrower) than 16:9 the rest of the handheld picture's 1280x720 goes the same way (from the
// [res probe] of the 21:9 runs: the window showed 1680x720 but the picture was still composed in 1280x720, the HUD with
// it): the UI's screen at main+0x1383fb4 (two pairs, +0x114 / +0x11c of its object), the two loops at main+0x9fd130 and
// main+0x9fd4f8 that lay out by it (x26) and the 1280x720 target made at main+0xf0b718 (w1, w2). Each loads the
// table's screen (entry 0).
constexpr HandheldSite kWide[] = {
    {0x1383fb4, 0x1383fc0, {0xD280A009, 0x9104526A, 0xF2C05A09, 0}, {0, 0}, 9, 0, 0x9104526A /* add x10, x19, #0x114 */},
    {0x9fd130, 0x9fd134, {0xD280A01A, 0, 0, 0}, {0x9fd14c, 0}, 26, 0, 0},
    {0x9fd4f8, 0x9fd4fc, {0xD280A01A, 0, 0, 0}, {0x9fd504, 0}, 26, 0, 0},
    {0xf0b718, 0xf0b720, {0x5280A001, 0x52805A02, 0, 0}, {0, 0}, 1, 0, 0xD360FC22 /* lsr x2, x1, #32 */},
};
constexpr uint32_t kWideNopWords[][2] = {{0x9fd14c, 0xF2C05A1A}, {0x9fd504, 0xF2C05A1A}};
constexpr size_t kStubBack = Module::kProbeAreaSize + 16384;

uint32_t branch(const void* from, const void* to) {
    const intptr_t delta = (reinterpret_cast<intptr_t>(to) - reinterpret_cast<intptr_t>(from)) / 4;
    return 0x14000000u | (static_cast<uint32_t>(delta) & 0x3FFFFFF);
}

void handheld(Module& main, double shape) {
    auto* table = reinterpret_cast<uint64_t*>(nnsdk_symbol("nnsdk_ge3_handheld"));
    if (!table) {
        printf("[resolution] no nnsdk_ge3_handheld: the handheld picture isn't touched\n");
        return;
    }
    auto* text = reinterpret_cast<uint32_t*>(main.base + main.seg_off[0]);
    const size_t words = main.seg_size[0] / 4;
    for (const HandheldSite& h : kHandheld) {
        for (int k = 0; k < 4; k++)
            if (h.words[k] && (h.at / 4 + k >= words || text[h.at / 4 + k] != h.words[k])) {
                printf("[resolution] main+%#x isn't the handheld record: not touched\n", h.at + 4 * k);
                return;
            }
    }
    if (text[0xe9b510 / 4] != 0xF2C0500A) {
        printf("[resolution] main+0xe9b510 isn't the handheld record: not touched\n");
        return;
    }
    char forma[32];
    snprintf(forma, sizeof forma, "%.6f", shape > 0 ? shape : 16.0 / 9.0);
    setenv("NIER_GE3_FORMA", forma, 1);
    // The table's first values, before the game reads them: the game sets the window's crop from the first record
    // (main+0x1050c7c, once), so the screen has to have its shape from the start (the runtime keeps it after).
    // HUD at a shape other than 16:9 (Settings → Screen → HUD): Stretched (the default) keeps the game's handheld screen
    // at 1280x720, so its HUD and menus are laid out as on the Switch, and only the 3D scene is wider; the runtime then
    // stretches that 1280x720 picture over the W x 720 the window shows (nnsdk/nvn/executor.cpp, ge3_window_wide), so
    // the scene comes back to its shape and the HUD is stretched sideways. Wide (ge3_hud_wide, experimental) gives the
    // game the W x 720 screen itself: the HUD reaches the edges but the game draws it 1.31 times too big at 21:9.
    const bool wide_hud = nnsdk::ini::on("ge3_hud_wide");
    setenv("NIER_GE3_HUD", wide_hud ? "wide" : "stretch", 1);
    if (shape > 0) {
        const int w = std::clamp(static_cast<int>(std::lround(720 * shape / 8)) * 8, 640, 1920);
        const int scene_w = static_cast<int>(640.0 * w / 720.0);
        table[0] = static_cast<uint64_t>(wide_hud ? w : 1280) | 720ull << 32;
        table[1] = static_cast<uint64_t>(scene_w) | 640ull << 32;
    }
    auto* stub = reinterpret_cast<uint32_t*>(main.patch_area + Module::kPatchAreaSize - kStubBack);
    for (const HandheldSite& h : kHandheld) {
        uint32_t* site = &text[h.at / 4];
        int n = 0;
        stub[n] = 0x58000000u | ((6u - n) << 5) | h.reg;  // ldr xR, stub+24 (the entry's address)
        n++;
        stub[n++] = 0xF9400000u | (h.reg << 5) | h.reg;   // ldr xR, [xR]
        if (h.keep) stub[n++] = h.keep;
        stub[n] = branch(&stub[n], &text[h.back / 4]);
        n++;
        while (n < 6) stub[n++] = 0xD503201F;  // nop
        const uint64_t entry = reinterpret_cast<uint64_t>(&table[h.index]);
        memcpy(&stub[6], &entry, 8);
        *site = branch(site, stub);
        for (uint32_t nop : h.nops)
            if (nop) text[nop / 4] = 0xD503201F;
        stub += 8;
    }
    printf("[resolution] GOD EATER 3: the handheld picture and scene from the runtime (main+0xe9b4ec, 0xe9b4fc, 0xe9b520)\n");
    if (shape <= 0 || std::fabs(shape - 16.0 / 9.0) < 0.01) return;
    if (!wide_hud) {
        printf("[aspect] GOD EATER 3: the HUD at the game's 1280x720, stretched to the screen's shape\n");
        return;
    }
    for (const HandheldSite& h : kWide)
        for (int k = 0; k < 4; k++)
            if (h.words[k] && (h.at / 4 + k >= words || text[h.at / 4 + k] != h.words[k])) {
                printf("[aspect] main+%#x isn't the handheld UI's 1280x720: the HUD stays 16:9\n", h.at + 4 * k);
                return;
            }
    for (const auto& w : kWideNopWords)
        if (text[w[0] / 4] != w[1]) {
            printf("[aspect] main+%#x isn't the handheld UI's 1280x720: the HUD stays 16:9\n", w[0]);
            return;
        }
    for (const HandheldSite& h : kWide) {
        uint32_t* site = &text[h.at / 4];
        int n = 0;
        stub[n] = 0x58000000u | ((6u - n) << 5) | h.reg;
        n++;
        stub[n++] = 0xF9400000u | (h.reg << 5) | h.reg;
        if (h.keep) stub[n++] = h.keep;
        stub[n] = branch(&stub[n], &text[h.back / 4]);
        n++;
        while (n < 6) stub[n++] = 0xD503201F;
        const uint64_t entry = reinterpret_cast<uint64_t>(&table[h.index]);
        memcpy(&stub[6], &entry, 8);
        *site = branch(site, stub);
        for (uint32_t nop : h.nops)
            if (nop) text[nop / 4] = 0xD503201F;
        stub += 8;
    }
    printf("[aspect] GOD EATER 3: the handheld UI at the screen's shape too (main+0x1383fb4, 0x9fd130, 0x9fd4f8, 0xf0b718)\n");
}

// The game's own dynamic resolution writes the scene scale (the two floats at +0x3fd0 of the object at main+0x81341d8,
// nnsdk/nvn/scene_resolution.cpp) as its GPU time goes: with the runtime writing its own there too, the two took
// turns, so the passes of a frame read different sizes and the picture flickered. The game's is off: every float store
// to +0x3fd0 / +0x3fd4 (str s / str d, from any base register but sp) goes through a stub that skips it while
// nnsdk_ge3_scale_ours is set (from the first frame on: the runtime's 3D resolution and dynamic resolution own the
// scale), and does it as before until then (the object's first 1.0) or with ge3_game_dynres. The stub keeps every
// register: x16 is saved on the stack around the check.
constexpr size_t kGuardBack = Module::kProbeAreaSize + 20480;  // 4 KB below the handheld stubs (kStubBack)

void guard_scene_scale(Module& main) {
    auto* flag = reinterpret_cast<volatile uint32_t*>(nnsdk_symbol("nnsdk_ge3_scale_ours"));
    if (!flag) {
        printf("[resolution] no nnsdk_ge3_scale_ours: the game's own scene-scale stores stay\n");
        return;
    }
    auto* text = reinterpret_cast<uint32_t*>(main.base + main.seg_off[0]);
    const size_t words = main.seg_size[0] / 4;
    auto* stub = reinterpret_cast<uint32_t*>(main.patch_area + Module::kPatchAreaSize - kGuardBack);
    const uint32_t* const stub_end = stub + 4096 / 4;
    constexpr int kStubWords = 12;
    int guarded = 0, seen_int = 0;
    for (size_t i = 0; i < words; i++) {
        const uint32_t w = text[i];
        const uint32_t rn = (w >> 5) & 31, imm12 = (w >> 10) & 0xFFF;
        size_t offset = 0;
        if ((w & 0xFFC00000u) == 0xBD000000u) offset = imm12 * 4;        // str s, [xN, #imm]
        else if ((w & 0xFFC00000u) == 0xFD000000u) offset = imm12 * 8;   // str d, [xN, #imm]
        else if ((w & 0xFFC00000u) == 0xB9000000u || (w & 0xFFC00000u) == 0xF9000000u) {
            const size_t o = imm12 * ((w & 0x40000000u) ? 8 : 4);        // str w / str x: logged, not guarded
            if ((o == 0x3fd0 || o == 0x3fd4) && seen_int++ < 8)
                printf("[resolution] integer store to +%#zx at main+%#zx (%08x): not guarded\n", o,
                       static_cast<size_t>(main.seg_off[0] + i * 4), w);
            continue;
        } else {
            continue;
        }
        if (rn == 31 || (offset != 0x3fd0 && offset != 0x3fd4)) continue;
        if (stub + kStubWords > stub_end) {
            printf("[resolution] scene-scale guard: no room for more stubs\n");
            break;
        }
        uint32_t* site = &text[i];
        const uint32_t* back = site + 1;
        const intptr_t reach = reinterpret_cast<intptr_t>(site) - reinterpret_cast<intptr_t>(stub);
        if (reach >= (128 << 20) || reach <= -(128 << 20)) {  // (out of a branch's reach: left as it is)
            printf("[resolution] scene-scale store at main+%#zx: too far from the stubs, not guarded\n",
                   static_cast<size_t>(main.seg_off[0] + i * 4));
            continue;
        }
        stub[0] = 0xF81F0FF0u;                                   // str x16, [sp, #-16]!
        stub[1] = 0x58000000u | (9u << 5) | 16;                  // ldr x16, stub+40 (the flag's address)
        stub[2] = 0xB9400210u;                                   // ldr w16, [x16]
        stub[3] = 0x35000000u | (4u << 5) | 16;                  // cbnz w16, stub+28 (ours: skip the store)
        stub[4] = 0xF84107F0u;                                   // ldr x16, [sp], #16
        stub[5] = w;                                             // the game's store
        stub[6] = branch(&stub[6], back);
        stub[7] = 0xF84107F0u;                                   // ldr x16, [sp], #16
        stub[8] = branch(&stub[8], back);
        stub[9] = 0xD503201Fu;                                   // nop
        const uint64_t at = reinterpret_cast<uint64_t>(flag);
        memcpy(&stub[10], &at, 8);
        *site = branch(site, stub);
        if (guarded < 16)
            printf("[resolution] scene-scale store at main+%#zx (%08x, +%#zx) guarded\n",
                   static_cast<size_t>(main.seg_off[0] + i * 4), w, offset);
        guarded++;
        stub += kStubWords;
    }
    printf("[resolution] GOD EATER 3: %d float store(s) to the scene scale guarded (the game's own dynamic resolution "
           "is off: the runtime's 3D resolution and dynamic resolution set it)\n", guarded);
}

}  // namespace

void configure(Module& main) {
    if (memcmp(main.build_id, kBuild, sizeof kBuild) != 0) return;
    set_shape(main);
    handheld(main, chosen_shape());
    guard_scene_scale(main);
    const Choice* chosen = nullptr;
    for (const Choice& c : kChoices)
        if (nnsdk::ini::on(c.file)) chosen = &c;
    if (kScreen + 16 > main.size) return;
    auto* at = reinterpret_cast<uint32_t*>(main.base + kScreen);
    char size[32];
    if (!chosen) {
        snprintf(size, sizeof size, "%d %d", static_cast<int>(at[0] * 5 / 6), static_cast<int>(at[1] * 5 / 6));
        setenv("NIER_GE3_ESCENA", size, 1);
        printf("[resolution] GOD EATER 3: the targets at the game's own %s (x0.8333)\n", size);
        return;
    }
    if (memcmp(&at[2], &kExpected[2], 8) != 0) {
        printf("[resolution] main+%#zx isn't {.., .., 0.8333, 1.0} (%u %u %08x %08x): not touched\n", kScreen, at[0],
               at[1], at[2], at[3]);
        snprintf(size, sizeof size, "%d %d", static_cast<int>(at[0] * 5 / 6), static_cast<int>(at[1] * 5 / 6));
        setenv("NIER_GE3_ESCENA", size, 1);
        return;
    }
    memcpy(&at[2], &chosen->scale, 4);
    snprintf(size, sizeof size, "%d %d", static_cast<int>(at[0] * chosen->scale + 0.01f),
             static_cast<int>(at[1] * chosen->scale + 0.01f));
    setenv("NIER_GE3_ESCENA", size, 1);
    printf("[resolution] GOD EATER 3: the scene at %dx%d (x%.4f of %ux%u, %s)\n",
           static_cast<int>(at[0] * chosen->scale + 0.01f), static_cast<int>(at[1] * chosen->scale + 0.01f), chosen->scale,
           at[0], at[1], chosen->file);
}

}  // namespace ge3_display
