// See game_window.h. MH Stories 2 1.5.2 sets its screen size once, as its renderer starts: the caller (main+0x8d9114)
// passes the docked size (1920x1080) and the handheld one (1280x720) as literal numbers, and the renderer
// (main+0x1382d84..) has its own defaults when none are passed; kept in the renderer at +0x109fb68
// (docked) and +0x109fb70 (handheld); the one for the current mode goes to +0xf0, and the scene targets, the menu
// scene (its 0.703 x 0.75 share) and the dynamic resolution tables (shares of it) all follow that size. There's no
// 16:9 constant behind the camera: its shape is the screen's. So a wider width there gives a wider picture.
//
// The height stays and the width grows to the shape, but no further than 1920 (the game's window textures, the ones
// it presents, are 1920x1080 in both modes: a docked shape wider than 1920/1080 takes off lines instead), and in
// steps of 64 (the game's own target widths are, and its chains of smaller targets halve them exactly).

#include "loader/game_window.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

#include "loader/nso.h"
#include "nnsdk/ini.h"

namespace game_window {
namespace {

// (movz wN / xN, #imm16)
constexpr uint32_t movz_w(unsigned reg, unsigned value) { return 0x52800000u | (value << 5) | reg; }
constexpr uint32_t movz_x(unsigned reg, unsigned value) { return 0xD2800000u | (value << 5) | reg; }

struct Site {
    uint32_t offset;
    uint32_t original;
    bool x;       // movz x (else w)
    unsigned reg;
    bool docked;  // the docked width (else the handheld one)
};

// The widths only: the heights stay. main+0x1337fdc is the fallback of another object when the renderer isn't
// there yet (its +0xe8 size).
constexpr Site kSites[] = {
    // The sizes the game hands its renderer as it creates it (main+0x8d9114: {1920, 1080, 1280, 720} on the stack, the
    // renderer's +0x109fb68 table): what the scene really follows ([screen probe] of 2026-12-05: with only the sites
    // below patched, the table still said 1280x720)
    {0x8d9114, movz_x(8, 1920), true, 8, true},
    {0x8d9118, movz_x(9, 1280), true, 9, false},
    {0x1382d84, movz_w(20, 1280), false, 20, false},
    {0x1382dac, movz_x(9, 1920), true, 9, true},
    {0x1382dc4, movz_w(10, 1280), false, 10, false},
    {0x1337fdc, movz_w(8, 1280), false, 8, false},
};
// The heights next to them, checked only (another version of the game: nothing is touched)
constexpr std::pair<uint32_t, uint32_t> kChecks[] = {
    {0x8d911c, 0xF2C05A09 /* movk x9, #0x2d0, lsl #32 */}, {0x8d9120, 0xF2C08708 /* movk x8, #0x438, lsl #32 */},
    {0x1382d88, movz_w(28, 720)}, {0x1382db0, 0xF2C08709 /* movk x9, #0x438, lsl #32 */},
    {0x1382dcc, movz_w(10, 720)}, {0x1337fe4, movz_w(8, 720)},
};

double chosen_shape() {
    if (nnsdk::ini::on("aspect_4_3")) return 4.0 / 3.0;
    if (nnsdk::ini::on("aspect_16_10")) return 16.0 / 10.0;
    if (nnsdk::ini::on("aspect_21_9")) return 21.0 / 9.0;
    if (nnsdk::ini::on("aspect_stretch")) {
        int w = 0, h = 0;
        if (const char* s = getenv("NIER_PANTALLA")) sscanf(s, "%d %d", &w, &h);
        if (w > 0 && h > 0) return double(std::max(w, h)) / std::min(w, h);  // (the game starts in landscape)
    }
    return 0;
}

// The width for `lines` of height at `shape`, in steps of 64, no wider than 1920; and the lines that leaves
std::pair<int, int> fit(double shape, int lines) {
    int w = int(std::lround(lines * shape / 64.0)) * 64;
    w = std::clamp(w, 64, 1920);
    return {w, lines};
}

}  // namespace

void configure(Module& main) {
    const double shape = chosen_shape();
    if (shape <= 0 || std::fabs(shape / (16.0 / 9.0) - 1.0) < 0.005) return;
    auto* text = reinterpret_cast<uint32_t*>(main.addr(main.seg_off[0]));
    for (const Site& s : kSites)
        if (s.offset + 4 > main.seg_size[0] || text[s.offset / 4] != s.original) {
            printf("[display] not the known screen size code (main+%#x): the game stays 16:9 and its picture is widened\n",
                   s.offset);
            return;
        }
    for (const auto& c : kChecks)
        if (c.first + 4 > main.seg_size[0] || text[c.first / 4] != c.second) {
            printf("[display] not the known screen size code (main+%#x): the game stays 16:9 and its picture is widened\n",
                   c.first);
            return;
        }
    const int handheld = fit(shape, 720).first;
    // Docked: 1080 lines when they fit in 1920, else the lines 1920 leaves (the height can't change here: kept, so a
    // shape that wide is narrower docked; MH Stories 2 is mostly played handheld on a phone)
    const int docked = std::min(1920, fit(shape, 1080).first);
    for (const Site& s : kSites) {
        const unsigned w = unsigned(s.docked ? docked : handheld);
        text[s.offset / 4] = s.x ? movz_x(s.reg, w) : movz_w(s.reg, w);
    }
    char value[32];
    snprintf(value, sizeof value, "%d %d", handheld, docked);
    setenv("NIER_ANCHO_JUEGO", value, 1);
    printf("[display] the game's screen at %.3f: %dx720 handheld, %dx1080 docked\n", shape, handheld, docked);
}

}  // namespace game_window
