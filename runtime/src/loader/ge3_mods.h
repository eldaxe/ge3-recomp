#pragma once

#include "loader/nso.h"

// GOD EATER 3 (build C0F144F5139F542E): files from mods (mods/<name>/romfs/resource/... or mods/<name>/resource/...)
// in the place of the game's. See ge3_mods.cpp.
namespace ge3_mods {
void configure(Module& main);
}
