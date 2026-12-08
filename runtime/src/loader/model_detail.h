#pragma once
// Settings → Graphics → Render distance: how far from the camera MH Stories 2's models keep their full detail
// before they switch to their middle and low LODs (model_detail.cpp). MT Framework has no other distance limit on its
// models (they're streamed with the area and culled by the camera's view), so this is its render distance.

struct Module;

namespace model_detail {

// Before the game starts. Reads lod_25 / lod_50 / lod_75 / lod_150 / lod_200 from ge3.ini (or the old empty files);
// none: the game's own distances (100 %). Changed while it runs: the next start.
void configure(Module& main);

}  // namespace model_detail
