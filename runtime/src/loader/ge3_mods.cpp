// See ge3_mods.h. GOD EATER 3 opens a file in two places, main+0x10607c0 (read) and main+0x1061a20 (its other
// opener), both alike: the path is copied into a 256-byte buffer at sp+0x20 ('\' made '/', a leading '/' dropped), its
// language parts filled in (main+0xfc0c20, +0xfc0ac0: _xx -> _os ...), and then, only with the file system's debug
// switch on (+0x698 of it, off in the retail game), main+0x1062030 may swap it for rom:/resource/target/nx/test/<name>.
// Then its CRC-32 finds it in the archives, and a path in none of them is opened from the romfs as a loose file.
//
// Both debug checks become a call to nnsdk_mod_redirect (nnsdk/fs.cpp) with the buffer, which rewrites a path a mod
// has as "rom:/<that path>" (in no archive: opened loose, from the mod), and go on where the check skipped to:
//
//     main+0x1060834  ldrb w8, [x19, #0x698]  ->  b stub      stub: add x0, sp, #0x20
//                                                                  ldr x16, =nnsdk_mod_redirect
//                                                                  blr x16
//                                                                  b   main+0x1060878
//     main+0x1061a54  ldrb w8, [x20, #0x698]  ->  b stub      (the same, back to main+0x1061a98)
//
// Nothing there lives in caller-saved registers across the check (both continue with add x0, sp, #0x20 and the
// buffer), and x30 is already saved in both frames. Only with mods holding resource/ files: otherwise nothing changes.
#include "loader/ge3_mods.h"

#include "loader/imports.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace ge3_mods {
namespace {

constexpr uint8_t kBuild[8] = {0xC0, 0xF1, 0x44, 0xF5, 0x13, 0x9F, 0x54, 0x2E};

struct Site {
    uint32_t at, word, back;
};
constexpr Site kSites[] = {
    {0x1060834, 0x395A6268 /* ldrb w8, [x19, #0x698] */, 0x1060878},
    {0x1061a54, 0x395A6288 /* ldrb w8, [x20, #0x698] */, 0x1061a98},
};
constexpr uint32_t kCbzW8 = 0x34000008, kAddX0Sp20 = 0x910083E0;
// Below model_detail's (MH Stories 2) and game_patches' stubs
constexpr size_t kStubBack = Module::kProbeAreaSize + 12288;

uint32_t branch(const void* from, const void* to, uint32_t op = 0x14000000u) {
    const intptr_t delta = (reinterpret_cast<intptr_t>(to) - reinterpret_cast<intptr_t>(from)) / 4;
    return op | (static_cast<uint32_t>(delta) & 0x3FFFFFF);
}

}  // namespace

void configure(Module& main) {
    if (memcmp(main.build_id, kBuild, sizeof kBuild) != 0) return;
    void* redirect = nnsdk_symbol("nnsdk_mod_redirect");
    auto count = reinterpret_cast<size_t (*)()>(nnsdk_symbol("nnsdk_mod_file_count"));
    if (!redirect || !count) {
        printf("[mods] no nnsdk_mod_redirect: mods aren't read\n");
        return;
    }
    if (count() == 0) return;
    auto* text = reinterpret_cast<uint32_t*>(main.base + main.seg_off[0]);
    const size_t words = main.seg_size[0] / 4;
    for (const Site& s : kSites)
        if (s.at / 4 + 1 >= words || text[s.at / 4] != s.word || (text[s.at / 4 + 1] & 0xFF00001F) != kCbzW8 ||
            text[s.back / 4] != kAddX0Sp20) {
            printf("[mods] main+%#x isn't the expected code: mods aren't read\n", s.at);
            return;
        }
    auto* stub = reinterpret_cast<uint32_t*>(main.patch_area + Module::kPatchAreaSize - kStubBack);
    for (const Site& s : kSites) {
        uint32_t* site = &text[s.at / 4];
        stub[0] = kAddX0Sp20;                                 // add x0, sp, #0x20
        stub[1] = 0x58000000u | (5u << 5) | 16;               // ldr x16, stub+24 (the address below)
        stub[2] = 0xD63F0200;                                 // blr x16
        stub[3] = branch(&stub[3], &text[s.back / 4]);        // b back
        stub[4] = stub[5] = 0xD503201F;                       // nop, nop (the address 8-aligned)
        const uint64_t fn = reinterpret_cast<uint64_t>(redirect);
        memcpy(&stub[6], &fn, 8);
        *site = branch(site, stub);
        stub += 8;
    }
    printf("[mods] GOD EATER 3: files from mods in the place of the game's (main+0x1060834, +0x1061a54)\n");
}

}  // namespace ge3_mods
