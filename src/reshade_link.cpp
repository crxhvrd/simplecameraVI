// Simple Camera - the link to ReShade (see reshade_link.h).
//
// Registered as a ReShade add-on (API 17, its Dear ImGui table). Events used:
//   reshade_open_overlay: ReShade's own menu opens/closes (then keys and the mouse belong to it: input.cpp)
//   reshade_overlay: every frame, menu open or not - we draw our list on ImGui's foreground draw list.
// ReShade draws that before reshade_present, where the IGCS Connector takes its captures, so the caller keeps the
// list empty while a capture is pending (draw.cpp).
//
// Hiding the game's HUD (12-10): the game has no working HUD switch, but it draws its interface (HUD, menus,
// subtitles) on a plane of its own that larp composites onto the back buffer: one fullscreen triangle per plane
// (larp's "texel" shader, draw(3, 1, 0, 0)), the game picture first, the interface plane blended over it. Nothing
// else of the game renders into the swapchain's back buffer. While asked to hide, every fullscreen triangle drawn
// into a back buffer after the frame's first is skipped.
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
std::atomic<uint64_t> g_backBuffers[8];
std::atomic<uint32_t> g_backBufferCount{0};
std::atomic<uint32_t> g_planeDraws{0};   // fullscreen back-buffer triangles this frame
std::atomic<uint32_t> g_lastFramePlanes{0}, g_skipped{0};
thread_local reshade::api::command_list *t_cmd = nullptr;
thread_local bool t_rtIsBackBuffer = false;

void onPresent(reshade::api::command_queue *, reshade::api::swapchain *sc, const reshade::api::rect *,
               const reshade::api::rect *, uint32_t, const reshade::api::rect *) {
  g_lastFramePlanes = g_planeDraws.exchange(0);
  const uint32_t n = std::min<uint32_t>(sc->get_back_buffer_count(), 8);
  for (uint32_t i = 0; i < n; ++i) g_backBuffers[i] = sc->get_back_buffer(i).handle;
  g_backBufferCount = n;
}

void onBindRenderTargets(reshade::api::command_list *cmd, uint32_t count, const reshade::api::resource_view *rtvs,
                         reshade::api::resource_view) {
  t_cmd = cmd;
  t_rtIsBackBuffer = false;
  if (count < 1 || rtvs[0].handle == 0) return;
  const uint64_t res = cmd->get_device()->get_resource_from_view(rtvs[0]).handle;
  const uint32_t n = g_backBufferCount.load();
  for (uint32_t i = 0; i < n; ++i)
    if (g_backBuffers[i].load() == res) {
      t_rtIsBackBuffer = true;
      return;
    }
}

bool onDraw(reshade::api::command_list *cmd, uint32_t vertices, uint32_t instances, uint32_t, uint32_t) {
  if (cmd != t_cmd || !t_rtIsBackBuffer || vertices != 3 || instances != 1) return false;
  const uint32_t index = g_planeDraws.fetch_add(1);
  if (index >= 1 && g_hideUi.load()) {
    g_skipped.fetch_add(1);
    return true; // the interface plane: not composited
  }
  return false;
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
  reshade::register_event<reshade::addon_event::present>(&onPresent);
  reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(&onBindRenderTargets);
  reshade::register_event<reshade::addon_event::draw>(&onDraw);
  g_linked = true;
  game::log("ui: drawing the menu through ReShade (inside the game's frame: works in fullscreen)");
}

bool linked() { return g_linked.load(); }

void shutdown() {
  if (!g_linked.exchange(false)) return;
  reshade::unregister_event<reshade::addon_event::draw>(&onDraw);
  reshade::unregister_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(&onBindRenderTargets);
  reshade::unregister_event<reshade::addon_event::present>(&onPresent);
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
  game::log("ui: game interface plane %s (%u fullscreen back-buffer draws last frame)", hide ? "hidden" : "shown",
            g_lastFramePlanes.load());
}
bool hidingUi() { return g_hideUi.load(); }
void logPlaneStats() {
  static ULONGLONG next = 0;
  if (GetTickCount64() < next) return;
  next = GetTickCount64() + 10000;
  if (g_hideUi.load())
    game::log("ui: %u fullscreen back-buffer draws a frame, %u skipped so far", g_lastFramePlanes.load(), g_skipped.load());
}

float textWidthPerSize(const char *s) {
  size_t n = 0;
  for (const unsigned char *p = (const unsigned char *)s; *p; ++p)
    if ((*p & 0xC0) != 0x80) ++n;
  return float(n) * g_avgGlyph.load();
}
} // namespace rs
