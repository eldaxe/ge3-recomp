// See model_detail.h. MH Stories 2 1.5.2: uModel (the base of every model; its properties are registered at
// main+0x1011680) has mLODLowDist at +0x198 and mLODMidDist at +0x19c, and its LOD type in bits 41-44 of +0x140 (a
// negative type: by distance). Each place that picks the LOD by distance does the same:
//
//     fcvtzs wA, s0                   (s0: the model's distance from the camera; truncated to whole units)
//     ldr    sB, [xC, #0x198]         (mLODLowDist)
//     scvtf  s0, wA
//     fcmp   sB, s0 / b.pl  ->  low LOD (4) when farther, else  ldr [xC, #0x19c] / fcmp / csinc  ->  middle (2) or full (1)
//
// Nine copies (uModel's draw and its shadow/cull passes, and the model classes built on it), all found by that
// pattern. Here the distance is divided by the chosen share before the comparisons instead of truncated:
//
//     fmov   sB, #share          (0.25, 0.5, 0.75, 1.5, 2: all fmov immediates)
//     fdiv   s0, s0, sB
//     ldr    sB, [xC, #0x198]
//
// s0 is only overwritten after the choice at every site, sB is reloaded right after, and wA was only the truncated
// copy. 50 %: the full model reaches half as far (cheaper); 200 %: twice as far.
//
// And main+0x10fa590, the helper that answers the LOD for a distance passed as an integer (w1). Its 16 instructions are
// rewritten without branches between the two comparisons, which frees room for the division (its "fixed LOD type"
// return keeps its value: the tbz goes straight to the ret).

// The pop-in itself is elsewhere: sFieldObjectManager (properties registered at main+0x248bc0) fades the field's objects
// in and out by distance, mAlphaFadeDistMin / Max at +0x119b0 / +0x119b4 with their squares at +0x119b8 / +0x119bc, and
// the people's, mNpcAlphaFadeDistMin / Max, at +0x119c0 / +0x119c4 (squares +0x119c8 / +0x119cc). Past Max a thing isn't
// drawn. They're set once, as the manager starts (main+0x2444e0): the objects' from two-entry tables by field mode (1080 to
// 1200, or 200 to 350), the people's as immediates (300 to 310, squares 90000 and 96100). So the same share scales them:
//
//   main+0x244524 (mov w8, #0x19b0, right after the four table loads into s0..s3) branches to a stub in the patch area
//       fmov s4, #share / fmul s5, s4, s4 / fmul s0, s2 by s4 (min, max) / fmul s1, s3 by s5 (their squares)
//       mov w8, #0x19b0 / b back
//   and the people's immediates are rewritten (the distances rounded to the 16 bits the movz/movk carry; their squares
//   exact).

#include "loader/model_detail.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "loader/nso.h"
#include "nnsdk/ini.h"

namespace model_detail {
namespace {

constexpr uint32_t kLdrLow = 0xBD400000u | (0x198u / 4) << 10;  // ldr sB, [xC, #0x198] (B and C or'ed in)

constexpr uint32_t kSites[] = {0xec79e4, 0x1014db8, 0x101543c, 0x10a5008, 0x10b4370,
                               0x10b4c10, 0x10b52e0, 0x10f9e04, 0x11fd210};

constexpr uint32_t kHelper = 0x10fa590;
constexpr uint32_t kHelperOriginal[16] = {
    0xF9415008,  // ldr x8, [x0, #0x2a0]
    0xF940A109,  // ldr x9, [x8, #0x140]
    0x9369B120,  // sbfx x0, x9, #41, #4
    0x37F80040,  // tbnz w0, #31, +8
    0xD65F03C0,  // ret
    0x1E220020,  // scvtf s0, w1
    0xBD419901,  // ldr s1, [x8, #0x198]
    0x1E202020,  // fcmp s1, s0
    0x54000065,  // b.pl +12
    0x321E03E0,  // orr w0, wzr, #4
    0xD65F03C0,  // ret
    0xBD419D01,  // ldr s1, [x8, #0x19c]
    0x321F03E8,  // orr w8, wzr, #2
    0x1E202020,  // fcmp s1, s0
    0x1A9F4500,  // csinc w0, w8, wzr, mi
    0xD65F03C0,  // ret
};

// The 8 bits of fmov's immediate for value, if it has one (±n/16 · 2^r, n 16..31, r -3..4).
bool fmov_imm8(float value, uint32_t* imm8) {
    for (uint32_t i = 0; i < 256; i++) {
        const uint32_t a = i >> 7 & 1, b = i >> 6 & 1, cd = i >> 4 & 3, efgh = i & 15;
        const uint32_t exponent = (b ? 0u : 0x80u) | (b ? 0x7Cu : 0u) | cd;
        const uint32_t bits = a << 31 | exponent << 23 | efgh << 19;
        float f;
        memcpy(&f, &bits, sizeof f);
        if (f == value) {
            *imm8 = i;
            return true;
        }
    }
    return false;
}

constexpr uint32_t fmov_s(unsigned rd, uint32_t imm8) { return 0x1E201000u | imm8 << 13 | rd; }
constexpr uint32_t fmul_s(unsigned rd, unsigned rn, unsigned rm) { return 0x1E200800u | rm << 16 | rn << 5 | rd; }
constexpr uint32_t with_imm16(uint32_t op, uint32_t imm) { return (op & ~(0xFFFFu << 5)) | (imm & 0xFFFF) << 5; }

uint32_t float_bits(float f) {
    uint32_t b;
    memcpy(&b, &f, sizeof b);
    return b;
}

// sFieldObjectManager's fade distances (see the top)
constexpr uint32_t kFadeSite = 0x244524;            // mov w8, #0x19b0
constexpr uint32_t kFadeSiteWord = 0x52833608;
constexpr uint32_t kNpcPair = 0x244538, kNpcPairHigh = 0x244554;  // movz x9, #0x4396, lsl 16 / movk x9, #0x439b, lsl 48
constexpr uint32_t kNpcSquares[4] = {0x244568, 0x24456c, 0x244578, 0x24457c};  // movz/movk x9: 90000 | 96100 << 32
constexpr uint32_t kNpcWords[6] = {0xD2A872C9, 0xF2E87369, 0xD2990009, 0xF2A8F5E9, 0xF2D64009, 0xF2E8F769};
// The stub's place: below the 4 KB run.cpp's game_patches keeps before the probe area (Disco Elysium's)
constexpr size_t kStubBack = Module::kProbeAreaSize + 8192;

uint32_t branch(const void* from, const void* to) {
    const intptr_t delta = (reinterpret_cast<intptr_t>(to) - reinterpret_cast<intptr_t>(from)) / 4;
    return 0x14000000u | (static_cast<uint32_t>(delta) & 0x3FFFFFF);
}

bool scale_fades(Module& main, uint32_t* text, size_t words, float share, uint32_t imm8) {
    const uint32_t addrs[6] = {kNpcPair, kNpcPairHigh, kNpcSquares[0], kNpcSquares[1], kNpcSquares[2], kNpcSquares[3]};
    if (kFadeSite / 4 >= words || text[kFadeSite / 4] != kFadeSiteWord) return false;
    for (int i = 0; i < 6; i++) {
        if (addrs[i] / 4 >= words || text[addrs[i] / 4] != kNpcWords[i]) return false;
    }
    uint32_t* stub = reinterpret_cast<uint32_t*>(main.patch_area + Module::kPatchAreaSize - kStubBack);
    uint32_t* site = &text[kFadeSite / 4];
    stub[0] = fmov_s(4, imm8);      // fmov s4, #share
    stub[1] = fmul_s(5, 4, 4);      // fmul s5, s4, s4
    stub[2] = fmul_s(0, 0, 4);      // fmul s0, s0, s4   (min)
    stub[3] = fmul_s(2, 2, 4);      // fmul s2, s2, s4   (max)
    stub[4] = fmul_s(1, 1, 5);      // fmul s1, s1, s5   (min squared)
    stub[5] = fmul_s(3, 3, 5);      // fmul s3, s3, s5   (max squared)
    stub[6] = kFadeSiteWord;        // mov  w8, #0x19b0
    stub[7] = branch(&stub[7], site + 1);
    *site = branch(site, stub);
    // The people's: 300 and 310 scaled, to the 16 high bits each movz/movk carries (the low ones are zero), and the
    // squares of those exact values
    auto rounded = [](float f) {
        const uint32_t b = float_bits(f);
        const uint32_t hi = (b + 0x8000u) >> 16;
        return hi;
    };
    const uint32_t min_hi = rounded(300.0f * share), max_hi = rounded(310.0f * share);
    float min_v, max_v;
    const uint32_t min_b = min_hi << 16, max_b = max_hi << 16;
    memcpy(&min_v, &min_b, sizeof min_v);
    memcpy(&max_v, &max_b, sizeof max_v);
    const uint32_t sq_lo = float_bits(min_v * min_v), sq_hi = float_bits(max_v * max_v);
    text[kNpcPair / 4] = with_imm16(kNpcWords[0], min_hi);
    text[kNpcPairHigh / 4] = with_imm16(kNpcWords[1], max_hi);
    text[kNpcSquares[0] / 4] = with_imm16(kNpcWords[2], sq_lo & 0xFFFF);
    text[kNpcSquares[1] / 4] = with_imm16(kNpcWords[3], sq_lo >> 16);
    text[kNpcSquares[2] / 4] = with_imm16(kNpcWords[4], sq_hi & 0xFFFF);
    text[kNpcSquares[3] / 4] = with_imm16(kNpcWords[5], sq_hi >> 16);
    printf("[detail] field objects fade at %.0f %% (1080-1200 -> %.0f-%.0f), people at %.0f-%.0f\n", share * 100,
           1080 * share, 1200 * share, min_v, max_v);
    return true;
}
constexpr uint32_t fdiv_s(unsigned rd, unsigned rn, unsigned rm) { return 0x1E201800u | rm << 16 | rn << 5 | rd; }

// The share of the game's distances (Settings → Graphics → Render distance, as the MH Rise port's)
float chosen_share() {
    if (nnsdk::ini::on("lod_25")) return 0.25f;
    if (nnsdk::ini::on("lod_50")) return 0.5f;
    if (nnsdk::ini::on("lod_75")) return 0.75f;
    if (nnsdk::ini::on("lod_150")) return 1.5f;
    if (nnsdk::ini::on("lod_200")) return 2.0f;
    return 1.0f;
}

}  // namespace

void configure(Module& main) {
    const float share = chosen_share();
    if (share == 1.0f) return;
    uint32_t imm8 = 0;
    if (!fmov_imm8(share, &imm8)) return;
    auto* text = reinterpret_cast<uint32_t*>(main.addr(main.seg_off[0]));
    const size_t words = main.seg_size[0] / 4;

    // The fade distances (what decides where things appear), on their own: checked and patched apart from the LODs
    if (!scale_fades(main, text, words, share, imm8))
        printf("[detail] main+%#x isn't the known field fade setup: fade distances unchanged\n", kFadeSite);

    // All of them checked first: another version of the game, nothing touched
    for (uint32_t site : kSites) {
        const size_t i = site / 4;
        if (i + 3 > words) return (void)printf("[detail] main+%#x out of the code: model distances unchanged\n", site);
        const uint32_t cvt = text[i], ldr = text[i + 1], back = text[i + 2];
        const uint32_t a = cvt & 31;
        if ((cvt & ~31u) != 0x1E380000u || (ldr & 0xFFFFFC00u) != kLdrLow || back != (0x1E220000u | a << 5)) {
            printf("[detail] main+%#x isn't the known LOD choice: model distances unchanged\n", site);
            return;
        }
    }
    if (kHelper / 4 + 16 > words || memcmp(&text[kHelper / 4], kHelperOriginal, sizeof kHelperOriginal) != 0) {
        printf("[detail] main+%#x isn't the known LOD helper: model distances unchanged\n", kHelper);
        return;
    }

    for (uint32_t site : kSites) {
        const size_t i = site / 4;
        const uint32_t ldr = text[i + 1];
        const unsigned b = ldr & 31;
        text[i] = fmov_s(b, imm8);       // fmov sB, #share
        text[i + 1] = fdiv_s(0, 0, b);   // fdiv s0, s0, sB
        text[i + 2] = ldr;               // ldr  sB, [xC, #0x198]
    }
    uint32_t* h = &text[kHelper / 4];
    // h[0..2] stay: ldr x8, ldr x9, sbfx x0 (the fixed type, returned as it is)
    h[3] = 0xB6000000u | (44u - 32u) << 19 | (15u - 3u) << 5 | 9u;  // tbz x9, #44, h[15] (the type isn't negative)
    h[4] = fmov_s(1, imm8);                                       // fmov s1, #share
    h[5] = 0x1E220020u;                                           // scvtf s0, w1
    h[6] = fdiv_s(0, 0, 1);                                       // fdiv s0, s0, s1
    h[7] = 0xBD419901u;                                           // ldr s1, [x8, #0x198]   (low)
    h[8] = 0xBD419D02u;                                           // ldr s2, [x8, #0x19c]   (middle)
    h[9] = 0x321F03E9u;                                           // orr w9, wzr, #2
    h[10] = 0x1E202040u;                                          // fcmp s2, s0
    h[11] = 0x1A800400u | 31u << 16 | 4u << 12 | 9u << 5 | 9u;    // csinc w9, w9, wzr, mi  (2 farther, else 1)
    h[12] = 0x321E03EAu;                                          // orr w10, wzr, #4
    h[13] = 0x1E202020u;                                          // fcmp s1, s0
    h[14] = 0x1A800000u | 9u << 16 | 4u << 12 | 10u << 5 | 0u;    // csel w0, w10, w9, mi  (4 farther than low)
    h[15] = 0xD65F03C0u;                                          // ret
    printf("[detail] render distance %.0f %% (model LOD distances; the distance is divided by %.2f at %zu sites and "
           "main+%#x)\n", share * 100, share, sizeof kSites / sizeof kSites[0], kHelper);
}

}  // namespace model_detail
