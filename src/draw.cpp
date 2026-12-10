// Simple Camera (ViceHook) - overlay drawing (see draw.h).
#include "draw.h"
#include "game.h"
#include "reshade_link.h"
#include "render.h"
#include <vector>
#include <cmath>
#include <cstring>

namespace draw {

namespace {
float g_w = 1920.f, g_h = 1080.f;
bool g_suppressed = false;
// ReShade mode: this tick's list (published at the next beginFrame). Off during a render: frames are captured
// after ReShade draws, so the banner stays on the hook's window (never captured) then.
std::vector<rs::Prim> g_list;
bool g_viaReShade = false;
}

void setSuppressed(bool on) {
  g_suppressed = on;
  if (on) rs::clear(); // nothing stale on a frozen frame
}

void beginFrame() {
  rs::tryLink();
  const bool viaReShade = rs::linked() && !render::active();
  if (g_viaReShade) rs::publish(std::move(g_list)); // the last tick's menu, markers, banners
  if (!viaReShade) rs::clear();
  g_list.clear();
  g_viaReShade = viaReShade;

  HWND fg = GetForegroundWindow();
  DWORD pid = 0;
  if (fg) GetWindowThreadProcessId(fg, &pid);
  if (!fg || pid != GetCurrentProcessId()) return;
  RECT rc;
  if (GetClientRect(fg, &rc)) {
    float w = float(rc.right - rc.left), h = float(rc.bottom - rc.top);
    if (w > 64.f && h > 64.f) { g_w = w; g_h = h; }
  }
}

float winW() { return g_w; }
float winH() { return g_h; }
float aspect() { return g_w / g_h; }
float px(float p) { return p / g_w; }
float py(float p) { return p / g_h; }

void rect(float x, float y, float w, float h, uint32_t c) {
  if (g_suppressed || (c & 0xFF) == 0) return;
  if (g_viaReShade) {
    g_list.push_back({rs::Prim::Rect, 0, x, y, w, h, c, {}});
    return;
  }
  drawRect(x, y, w, h, c);
}

// ViceHook's y is the top of the text box; the capitals' centre sits 0.74 of
// the size below it (Kerosene's CapCentre). Callers pass the centre.
void text(const char *s, float x, float cy, float size, uint32_t c, int align) {
  if (g_suppressed || !s || !*s || (c & 0xFF) == 0) return;
  if (g_viaReShade) {
    g_list.push_back({rs::Prim::Text, uint8_t(align), x, cy, 0.0f, size, c, s});
    return;
  }
  drawText(s, x, cy - size * 0.74f, size, c, align);
}

float textWidth(const char *s, float size) {
  if (g_viaReShade) return rs::textWidthPerSize(s) * size / aspect();
  // Average glyph ~0.5 of the line height in pixels.
  size_t n = 0;
  for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
    if ((*p & 0xC0) != 0x80) ++n;
  return float(n) * size * 0.52f / aspect();
}

void worldDot(const Vector3 &p, float sizePx, uint32_t c) {
  float sx, sy;
  if (!game::worldToScreen(p, &sx, &sy)) return;
  float w = px(sizePx), h = py(sizePx);
  rect(sx - w * 0.5f, sy - h * 0.5f, w, h, c);
}

void worldLine(const Vector3 &a, const Vector3 &b, uint32_t c, float dotPx) {
  float ax, ay, bx, by;
  bool va = game::worldToScreen(a, &ax, &ay);
  bool vb = game::worldToScreen(b, &bx, &by);
  if (!va && !vb) return;
  if (va && vb) {
    // Both ends on screen: dots spaced along the 2D segment.
    float dx = (bx - ax) * g_w, dy = (by - ay) * g_h;
    float len = sqrtf(dx * dx + dy * dy);
    int n = int(len / (dotPx * 1.5f));
    if (n < 1) n = 1;
    if (n > 200) n = 200;
    float w = px(dotPx), h = py(dotPx);
    for (int i = 0; i <= n; ++i) {
      float t = float(i) / float(n);
      rect(ax + (bx - ax) * t - w * 0.5f, ay + (by - ay) * t - h * 0.5f, w, h, c);
    }
    return;
  }
  // One end off screen: sample in world space so the visible part still shows.
  for (int i = 0; i <= 24; ++i) {
    float t = float(i) / 24.f;
    worldDot(game::vec(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t), dotPx, c);
  }
}

void worldText(const Vector3 &p, const char *s, float size, uint32_t c) {
  float sx, sy;
  if (!game::worldToScreen(p, &sx, &sy)) return;
  rect(sx - textWidth(s, size) * 0.5f - px(4), sy - size * 0.6f, textWidth(s, size) + px(8), size * 1.2f,
       (c & 0xFF) > 0x60 ? 0x00000070u : 0x00000030u);
  text(s, sx, sy, size, c, 1);
}

} // namespace draw
