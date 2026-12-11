// Simple Camera - HUD add-on (SimpleCamera.addon64, goes next to ReShade).
//
// The game has no working HUD switch, but its interface (HUD, menus, subtitles) reaches the screen through draws
// whose pixel shaders are known (found with the RenoDX devkit, 12-11: 0xEFE4FFFA and 0x72F3CBB3, CRC32 of the
// bytecode, as the devkit names them). Skipping those draws hides the HUD.
//
// This is a separate ReShade add-on because ReShade loads add-ons at startup, before those pipelines are created.
// SimpleCamera.asi loads later (through the script hook) and never sees them being made. So this add-on hashes the
// pixel shader of every pipeline as it is created, and the camera mod switches the skipping on and off through the
// exports below.
#include <windows.h>
#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

#include <reshade.hpp>

extern "C" __declspec(dllexport) const char *NAME = "Simple Camera HUD";
extern "C" __declspec(dllexport) const char *DESCRIPTION =
    "Lets Simple Camera hide the game's HUD (skips the draws that put the interface on screen).";

namespace {
std::shared_mutex g_lock;
std::unordered_map<uint64_t, uint32_t> g_psHash; // pipeline -> CRC32 of its pixel shader
std::vector<uint32_t> g_hudShaders = {0xEFE4FFFAu, 0x72F3CBB3u};
std::atomic<bool> g_hide{false};
std::atomic<uint32_t> g_frameDraws{0}, g_lastFrameDraws{0}, g_skipped{0}, g_hudPipes{0};

// Per command list (ReShade private data): 1 = the bound pipeline draws the HUD.
constexpr uint8_t kGuid[16] = {0x5C, 0x43, 0x41, 0x4D, 0x48, 0x55, 0x44, 0x41, 0x44, 0x44, 0x4F, 0x4E, 0x01, 0x02, 0x03, 0x08};

uint32_t crc32(const uint8_t *p, size_t n) {
  static uint32_t table[256];
  static std::once_flag once;
  std::call_once(once, [] {
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t c = i;
      for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      table[i] = c;
    }
  });
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; ++i) c = table[(c ^ p[i]) & 255] ^ (c >> 8);
  return c ^ 0xFFFFFFFFu;
}

bool isHudShader(uint32_t h) { // caller holds g_lock
  for (uint32_t s : g_hudShaders)
    if (s == h) return true;
  return false;
}

void onInitPipeline(reshade::api::device *, reshade::api::pipeline_layout, uint32_t count,
                    const reshade::api::pipeline_subobject *subs, reshade::api::pipeline pipe) {
  for (uint32_t i = 0; i < count; ++i) {
    if (subs[i].type != reshade::api::pipeline_subobject_type::pixel_shader || subs[i].count == 0) continue;
    const auto *desc = static_cast<const reshade::api::shader_desc *>(subs[i].data);
    if (!desc || !desc->code || desc->code_size == 0) continue;
    const uint32_t h = crc32(static_cast<const uint8_t *>(desc->code), desc->code_size);
    std::unique_lock<std::shared_mutex> l(g_lock);
    g_psHash[pipe.handle] = h;
    if (isHudShader(h)) g_hudPipes.fetch_add(1);
    return;
  }
}

void onDestroyPipeline(reshade::api::device *, reshade::api::pipeline pipe) {
  std::unique_lock<std::shared_mutex> l(g_lock);
  g_psHash.erase(pipe.handle);
}

void onBindPipeline(reshade::api::command_list *cmd, reshade::api::pipeline_stage stages, reshade::api::pipeline pipe) {
  if ((static_cast<uint32_t>(stages) & static_cast<uint32_t>(reshade::api::pipeline_stage::pixel_shader)) == 0) return;
  uint64_t hud = 0;
  {
    std::shared_lock<std::shared_mutex> l(g_lock);
    const auto it = g_psHash.find(pipe.handle);
    if (it != g_psHash.end() && isHudShader(it->second)) hud = 1;
  }
  cmd->set_private_data(kGuid, hud);
}

bool skipIfHud(reshade::api::command_list *cmd) {
  uint64_t hud = 0;
  cmd->get_private_data(kGuid, &hud);
  if (!hud) return false;
  g_frameDraws.fetch_add(1);
  if (!g_hide.load()) return false;
  g_skipped.fetch_add(1);
  return true;
}
bool onDraw(reshade::api::command_list *cmd, uint32_t, uint32_t, uint32_t, uint32_t) { return skipIfHud(cmd); }
bool onDrawIndexed(reshade::api::command_list *cmd, uint32_t, uint32_t, uint32_t, int32_t, uint32_t) {
  return skipIfHud(cmd);
}
bool onDrawIndirect(reshade::api::command_list *cmd, reshade::api::indirect_command type, reshade::api::resource,
                    uint64_t, uint32_t, uint32_t) {
  if (type == reshade::api::indirect_command::dispatch) return false;
  return skipIfHud(cmd);
}

void onPresent(reshade::api::command_queue *, reshade::api::swapchain *, const reshade::api::rect *,
               const reshade::api::rect *, uint32_t, const reshade::api::rect *) {
  g_lastFrameDraws = g_frameDraws.exchange(0);
}
} // namespace

// ---- for SimpleCamera.asi (GetProcAddress) ----
extern "C" __declspec(dllexport) void SC_HudSetHidden(int hide) { g_hide = hide != 0; }

// Replaces the list of HUD pixel shaders (n == 0 keeps it). Pipelines made earlier are matched too.
extern "C" __declspec(dllexport) void SC_HudSetShaders(const uint32_t *hashes, uint32_t n) {
  if (!hashes || n == 0) return;
  std::unique_lock<std::shared_mutex> l(g_lock);
  g_hudShaders.assign(hashes, hashes + n);
  uint32_t pipes = 0;
  for (const auto &kv : g_psHash)
    if (isHudShader(kv.second)) ++pipes;
  g_hudPipes = pipes;
}

// pipelines known (all), HUD pipelines, HUD draws last frame, HUD draws skipped so far
extern "C" __declspec(dllexport) void SC_HudStats(uint32_t *pipelines, uint32_t *hudPipelines, uint32_t *drawsLastFrame,
                                                  uint32_t *skipped) {
  {
    std::shared_lock<std::shared_mutex> l(g_lock);
    if (pipelines) *pipelines = static_cast<uint32_t>(g_psHash.size());
  }
  if (hudPipelines) *hudPipelines = g_hudPipes.load();
  if (drawsLastFrame) *drawsLastFrame = g_lastFrameDraws.load();
  if (skipped) *skipped = g_skipped.load();
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
  switch (reason) {
    case DLL_PROCESS_ATTACH:
      if (!reshade::register_addon(module)) return FALSE;
      reshade::register_event<reshade::addon_event::init_pipeline>(&onInitPipeline);
      reshade::register_event<reshade::addon_event::destroy_pipeline>(&onDestroyPipeline);
      reshade::register_event<reshade::addon_event::bind_pipeline>(&onBindPipeline);
      reshade::register_event<reshade::addon_event::draw>(&onDraw);
      reshade::register_event<reshade::addon_event::draw_indexed>(&onDrawIndexed);
      reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(&onDrawIndirect);
      reshade::register_event<reshade::addon_event::present>(&onPresent);
      break;
    case DLL_PROCESS_DETACH:
      reshade::unregister_addon(module);
      break;
  }
  return TRUE;
}
