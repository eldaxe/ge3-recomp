#pragma once
// The game's screen at the aspect ratio chosen in the settings (Display → Aspect ratio), so MH Stories 2 renders the
// wider picture itself, with more of the world to the sides, instead of a 16:9 one stretched (game_window.cpp).

struct Module;

namespace game_window {

// Before the game starts. Reads the choice from ge3.ini and the phone's shape from NIER_PANTALLA (for Stretch).
// The patch takes effect from the game's start; changed while it runs, the next start. When it applies, it sets
// NIER_ANCHO_JUEGO to "handheld_width docked_width" for libnnsdk (the scene resolution tables follow it).
void configure(Module& main);

}  // namespace game_window
