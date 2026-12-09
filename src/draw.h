// Simple Camera (ViceHook) - 2D overlay drawing on ViceHook's see-through window.
//
// Coordinates are 0..1 of the game window, origin top-left; colours 0xRRGGBBAA.
// The overlay is its own window above the game, so nothing drawn here ends up
// in ReShade captures. Draw every frame: ViceHook clears the list each frame.
#pragma once
#include <cstdint>
#include "types.h"

namespace draw {

void beginFrame(); // refresh the window size
// Draw nothing (a Full Pause is about to freeze the frame: no stale overlay).
void setSuppressed(bool on);
float winW();
float winH();
float aspect();
float px(float pixels); // pixels -> width fraction
float py(float pixels); // pixels -> height fraction

inline uint32_t rgba(int r, int g, int b, int a) {
  return (uint32_t(r & 255) << 24) | (uint32_t(g & 255) << 16) | (uint32_t(b & 255) << 8) | uint32_t(a & 255);
}

void rect(float x, float y, float w, float h, uint32_t c);
// align: 0 left, 1 centre, 2 right. size = text height (fraction of window height).
// y is the vertical CENTRE of the capitals (Kerosene's CapCentre = 0.74).
void text(const char *s, float x, float y, float size, uint32_t c, int align = 0);
float textWidth(const char *s, float size); // rough estimate (fraction of window width)

// World-space helpers (projected; skipped when off screen).
void worldDot(const Vector3 &p, float sizePx, uint32_t c);
void worldLine(const Vector3 &a, const Vector3 &b, uint32_t c, float dotPx = 2.0f);
void worldText(const Vector3 &p, const char *s, float size, uint32_t c);

} // namespace draw
