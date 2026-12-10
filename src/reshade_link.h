// Simple Camera - the link to ReShade (when it runs in the game): its overlay's open/close state, and the place the
// menu is drawn. ReShade draws inside the game's own frame, so the menu shows in exclusive fullscreen too (the
// hook's see-through window does not).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace rs {
// One thing to draw, in 0..1 window coordinates (see draw.h).
struct Prim {
  enum Kind : uint8_t { Rect, Text } kind;
  uint8_t align; // text: 0 left, 1 centre, 2 right
  float x, y, w, h; // rect: box; text: x, capital-centre y, size (h = text height)
  uint32_t rgba;    // 0xRRGGBBAA
  std::string text;
};

void tryLink();  // every script tick; looks for ReShade every 2 s until linked
bool linked();   // drawing goes through ReShade
void shutdown(); // DllMain detach

// The script thread publishes a whole frame's list; ReShade draws the last one every frame until the next.
void publish(std::vector<Prim> &&prims);
void clear();
// Text width in window-height units per unit of size (measured with ReShade's font; 0.52 until known).
float textWidthPerSize(const char *s);

// The game's interface plane (HUD, menus, subtitles) left out of the picture while set (ReShade only).
void setHideUi(bool hide);
bool hidingUi();
void logPlaneStats(); // script thread: a line every 10 s while hiding
} // namespace rs
