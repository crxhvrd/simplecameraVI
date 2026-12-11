// Simple Camera - the link to ReShade (see reshade_link.h).
//
// Registered as a ReShade add-on (API 17, its Dear ImGui table). Events used:
//   reshade_open_overlay: ReShade's own menu opens/closes (then keys and the mouse belong to it: input.cpp)
//   reshade_overlay: every frame, menu open or not - we draw our list on ImGui's foreground draw list.
// ReShade draws that before reshade_present, where the IGCS Connector takes its captures, so the caller keeps the
// list empty while a capture is pending (draw.cpp).
//
// Hiding the game's HUD: done by SimpleCamera.addon64 (addon/hud_addon.cpp), which ReShade loads at startup so it
// sees the HUD pipelines being created (this .asi loads too late for that). We only switch it on and off.
#include "reshade_link.h"
#include "game.h"
#include "input.h"

#include <windows.h>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <mutex>

#define ImTextureID unsigned long long
#include <imgui.h>
#include <reshade.hpp>

namespace rs {
namespace {
HMODULE g_self = nullptr;
std::atomic<bool> g_linked{false};
ULONGLONG g_nextLook = 0;

std::mutex g_lock;
std::vector<Prim> g_front;
std::atomic<float> g_avgGlyph{0.52f}; // average advance per unit of font size
std::atomic<ULONGLONG> g_publishedAt{0};

// ---- the interface plane ----
std::atomic<bool> g_hideUi{false};
using HudSetHiddenFn = void (*)(int);
using HudSetShadersFn = void (*)(const uint32_t *, uint32_t);
using HudStatsFn = void (*)(uint32_t *, uint32_t *, uint32_t *, uint32_t *);
struct HudAddon {
  HudSetHiddenFn setHidden = nullptr;
  HudSetShadersFn setShaders = nullptr;
  HudStatsFn stats = nullptr;
};
HudAddon hudAddon() {
  HudAddon a;
  if (HMODULE m = GetModuleHandleA("SimpleCamera.addon64")) {
    a.setHidden = reinterpret_cast<HudSetHiddenFn>(GetProcAddress(m, "SC_HudSetHidden"));
    a.setShaders = reinterpret_cast<HudSetShadersFn>(GetProcAddress(m, "SC_HudSetShaders"));
    a.stats = reinterpret_cast<HudStatsFn>(GetProcAddress(m, "SC_HudStats"));
  }
  return a;
}

ImU32 toImCol(uint32_t rgba) {
  return IM_COL32((rgba >> 24) & 255, (rgba >> 16) & 255, (rgba >> 8) & 255, rgba & 255);
}

bool onOpenOverlay(reshade::api::effect_runtime *, bool open, reshade::api::input_source) {
  input::setReShadeOverlayOpen(open);
  return false;
}

void onOverlay(reshade::api::effect_runtime *) {
  ImGuiIO &io = ImGui::GetIO();
  const float W = io.DisplaySize.x, H = io.DisplaySize.y;
  if (W < 64.0f || H < 64.0f) return;
  ImFont *font = ImGui::GetFont();
  ImDrawList *dl = ImGui::GetForegroundDrawList(nullptr);
  if (!font || !dl) return;

  // Text is measured at the font's own size and scaled (ImFont::CalcTextSizeA through ReShade's table returned 0
  // here: every right-aligned text started at its right edge, 12-10).
  const float native = ImGui::GetFontSize();
  if (native <= 0.0f) return;
  auto widthAt = [&](const char *s, float size) {
    return ImGui::CalcTextSize(s, nullptr, false, -1.0f).x * size / native;
  };
  {
    const char *sample = "The quick brown fox jumps over the lazy dog 0123456789";
    const float w = ImGui::CalcTextSize(sample, nullptr, false, -1.0f).x;
    if (w > 0) g_avgGlyph = w / native / float(strlen(sample));
  }
  // A pixel font (ReShade's default) stays sharp at whole multiples of its size: snap when within 25%.
  auto crisp = [&](float size) {
    const float k = std::max(1.0f, std::round(size / native));
    return std::fabs(size - k * native) <= 0.25f * size ? k * native : size;
  };

  // the script stopped ticking (an engine pause): don't leave the last menu frozen on screen
  if (GetTickCount64() - g_publishedAt.load() > 750) return;
  std::lock_guard<std::mutex> l(g_lock);
  for (const Prim &p : g_front) {
    const ImU32 c = toImCol(p.rgba);
    if (p.kind == Prim::Rect) {
      dl->AddRectFilled(ImVec2(p.x * W, p.y * H), ImVec2((p.x + p.w) * W, (p.y + p.h) * H), c, 0.0f, 0);
      continue;
    }
    const float size = crisp(p.h * H);
    const char *s = p.text.c_str();
    const float tw = widthAt(s, size);
    float x = std::round(p.x * W);
    if (p.align == 1) x -= std::round(tw * 0.5f);
    else if (p.align == 2) x -= std::round(tw);
    // y is the capitals' centre: a line's capitals sit around 0.55 of its height
    const float y = std::round(p.y * H - size * 0.55f);
    const ImU32 shadow = IM_COL32(0, 0, 0, (p.rgba & 255) * 3 / 4);
    dl->AddText(font, size, ImVec2(x + 1.0f, y + 1.0f), shadow, s, nullptr, 0.0f, nullptr);
    dl->AddText(font, size, ImVec2(x, y), c, s, nullptr, 0.0f, nullptr);
  }
}
} // namespace

void tryLink() {
  if (g_linked.load() || GetTickCount64() < g_nextLook) return;
  g_nextLook = GetTickCount64() + 2000;
  if (!reshade::internal::get_reshade_module_handle(nullptr)) return; // no ReShade (yet)
  if (!g_self && !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                     reinterpret_cast<LPCSTR>(&onOverlay), &g_self))
    return;
  if (!reshade::register_addon(g_self)) {
    game::log("ui: ReShade is here but refused the add-on (API 17 / ImGui 1.91.9b needed): the menu stays on the "
              "hook's window (not visible in exclusive fullscreen)");
    g_nextLook = ~0ull;
    return;
  }
  reshade::register_event<reshade::addon_event::reshade_open_overlay>(&onOpenOverlay);
  reshade::register_event<reshade::addon_event::reshade_overlay>(&onOverlay);
  g_linked = true;
  game::log("ui: drawing the menu through ReShade (inside the game's frame: works in fullscreen)");
}

bool linked() { return g_linked.load(); }

void shutdown() {
  if (!g_linked.exchange(false)) return;
  reshade::unregister_event<reshade::addon_event::reshade_overlay>(&onOverlay);
  reshade::unregister_event<reshade::addon_event::reshade_open_overlay>(&onOpenOverlay);
  reshade::unregister_addon(g_self);
}

void publish(std::vector<Prim> &&prims) {
  std::lock_guard<std::mutex> l(g_lock);
  g_front.swap(prims);
  g_publishedAt = GetTickCount64();
}
void clear() {
  std::lock_guard<std::mutex> l(g_lock);
  g_front.clear();
}
void setHideUi(bool hide) {
  if (g_hideUi.exchange(hide) == hide) return;
  const HudAddon a = hudAddon();
  if (!a.setHidden) {
    if (hide)
      game::log("ui: can't hide the HUD: SimpleCamera.addon64 isn't loaded (put it next to ReShade, then restart)");
    return;
  }
  a.setHidden(hide ? 1 : 0);
  uint32_t all = 0, hud = 0, draws = 0, skipped = 0;
  if (a.stats) a.stats(&all, &hud, &draws, &skipped);
  game::log("ui: game HUD %s (%u pipelines known, %u of them HUD, %u HUD draws last frame)", hide ? "hidden" : "shown",
            all, hud, draws);
}
bool hidingUi() { return g_hideUi.load(); }
void logPlaneStats() {
  static ULONGLONG next = 0;
  if (!g_hideUi.load() || GetTickCount64() < next) return;
  next = GetTickCount64() + 10000;
  const HudAddon a = hudAddon();
  if (!a.stats) return;
  uint32_t all = 0, hud = 0, draws = 0, skipped = 0;
  a.stats(&all, &hud, &draws, &skipped);
  game::log("ui: HUD hidden: %u pipelines known, %u HUD, %u HUD draws a frame, %u skipped so far", all, hud, draws,
            skipped);
}

float textWidthPerSize(const char *s) {
  size_t n = 0;
  for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
    if ((*p & 0xC0) != 0x80) ++n;
  return float(n) * g_avgGlyph.load();
}
} // namespace rs
