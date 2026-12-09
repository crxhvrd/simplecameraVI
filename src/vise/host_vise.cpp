// Simple Camera, VISE build: the ViceHook functions Simple Camera uses,
// implemented on VISE's C ABI (external/vise/include/vise.h), so every other
// source file is shared between the two builds unchanged.
//
//   scripts   VISE calls a tick function on the game's script thread; ViceHook
//             runs scripts as fibers that call scriptWait. Each tick switches
//             into our script fiber, which runs until its next scriptWait.
//   natives   nativeInit / nativePush64 / nativeCall fill a vise_native_ctx_v1
//             and call invoke_native. Same 64-bit ids, same cell layout
//             (16-byte handles and vectors are two cells) on both hooks.
//   overlay   drawRect / drawText / showNotification: our own layered window
//             (overlay.cpp, adapted from ViceHook's).
//   keys      polled every tick into the keyboard handler (Simple Camera
//             reads keys from its own low-level hook first anyway).
//   spawning  VISE::_CREATE_VEHICLE after the model is loaded, then the car
//             is found next to the spot by its model.
//   game      the game image is found in memory by its PE header (it is not
//             a named module on every runner), for build checks and the
//             time-scale probe.
#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "main.h"
#include "nativecaller.h"
#include "overlay.h"
#include "vise.h"

void hostLog(const char *fmt, ...);

namespace {

const vise_host_api_v1 *g_host = nullptr;
vise_handle_t g_tick{};

void (*g_main)() = nullptr;
void *g_scriptFiber = nullptr;
void *g_tickFiber = nullptr;
ULONGLONG g_wakeAt = 0;

KeyboardHandler g_kb[8] = {};
bool g_keyDown[256] = {};

vise_native_ctx_v1 g_call{};
uint64_t g_hash = 0;
uint64_t g_ret[16] = {};
int g_nativeErrors = 0;

uintptr_t g_gameBase = 0;
uint32_t g_gameStamp = 0;
bool g_gameLooked = false;

// The build Simple Camera's addresses are for (profiles/1.0.2.1.json in VISE).
constexpr uint32_t kStamp = 0x6AF783D4u;     // 1794606036
constexpr uint32_t kImageSize = 184995840u;

bool foreground() {
  HWND fg = GetForegroundWindow();
  DWORD pid = 0;
  if (fg) GetWindowThreadProcessId(fg, &pid);
  return fg && pid == GetCurrentProcessId();
}

bool copyHeader(const void *at, void *out, size_t n) {
  __try {
    memcpy(out, at, n);
    return true;
  } __except (1) {
    return false;
  }
}

// Walk committed, readable memory for a PE image with the game's size and
// timestamp: mapped as a DLL under a hashed name, or by hand (MEM_PRIVATE).
void findGame() {
  if (g_gameLooked) return;
  g_gameLooked = true;
  uint8_t *p = nullptr;
  MEMORY_BASIC_INFORMATION mbi;
  while (VirtualQuery(p, &mbi, sizeof(mbi)) == sizeof(mbi)) {
    uint8_t *base = static_cast<uint8_t *>(mbi.BaseAddress);
    bool readable = mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) &&
                    (mbi.Type == MEM_IMAGE || mbi.Type == MEM_PRIVATE) && mbi.RegionSize >= 0x1000;
    if (readable && base == mbi.AllocationBase) {
      uint8_t hdr[0x400];
      if (copyHeader(base, hdr, sizeof(hdr)) && hdr[0] == 'M' && hdr[1] == 'Z') {
        LONG lfanew = *reinterpret_cast<LONG *>(hdr + 0x3C);
        if (lfanew > 0 && lfanew < 0x400 - 0x108) {
          auto nt = reinterpret_cast<IMAGE_NT_HEADERS64 *>(hdr + lfanew);
          if (nt->Signature == IMAGE_NT_SIGNATURE && nt->FileHeader.TimeDateStamp == kStamp &&
              nt->OptionalHeader.SizeOfImage == kImageSize) {
            g_gameBase = reinterpret_cast<uintptr_t>(base);
            g_gameStamp = nt->FileHeader.TimeDateStamp;
            hostLog("game image found at %p (build %u)", base, g_gameStamp);
            return;
          }
        }
      }
    }
    p = base + mbi.RegionSize;
    if (reinterpret_cast<uintptr_t>(p) >= 0x7FFFFFFF0000ull) break;
  }
  hostLog("game image not found: build checks and the time-scale probe are off");
}

// Keys: transitions since the last tick, while the game is in front.
void pollKeys() {
  bool fg = foreground();
  bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
  for (int vk = 1; vk < 256; ++vk) {
    if (vk >= 0xC3 && vk <= 0xDA) continue; // VK_GAMEPAD_*
    bool down = fg && (GetAsyncKeyState(vk) & 0x8000) != 0;
    if (down == g_keyDown[vk]) continue;
    BOOL was = g_keyDown[vk];
    g_keyDown[vk] = down;
    BYTE scan = static_cast<BYTE>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    for (KeyboardHandler h : g_kb)
      if (h) h(DWORD(vk), 1, scan, FALSE, alt, was, down ? FALSE : TRUE);
  }
}

void WINAPI scriptFiberProc(void *) {
  for (;;) {
    if (g_main) g_main();
    scriptWait(0);
  }
}

void VISE_CALL onTick(void *, double) {
  if (!g_host || !g_main) return;
  int32_t natives = 0;
  vise_str_view_t cap{"natives", 7};
  if (g_host->query_capability(g_host->ctx, cap, &natives) != VISE_OK || !natives) return;
  if (GetTickCount64() < g_wakeAt) return;

  findGame();
  pollKeys();

  bool converted = false;
  if (IsThreadAFiber()) {
    g_tickFiber = GetCurrentFiber();
  } else {
    g_tickFiber = ConvertThreadToFiber(nullptr);
    converted = g_tickFiber != nullptr;
  }
  if (!g_tickFiber) return;
  if (!g_scriptFiber) g_scriptFiber = CreateFiber(1 << 20, scriptFiberProc, nullptr);
  if (g_scriptFiber) {
    overlayBeginFrame();
    SwitchToFiber(g_scriptFiber); // runs until the script's next scriptWait
    overlayToasts();
    overlayEndFrame();
  }
  if (converted) ConvertFiberToThread();
}

} // namespace

void hostLog(const char *fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n < 0) return;
  if (n >= int(sizeof(buf))) n = int(sizeof(buf)) - 1;
  char line[540];
  int m = snprintf(line, sizeof(line), "[Simple Camera] %s", buf);
  if (g_host && g_host->log) g_host->log(g_host->ctx, VISE_LOG_INFO, vise_str_view_t{line, size_t(m)});
  else OutputDebugStringA(line);
}

// ---- Scripts --------------------------------------------------------------
VH_API void scriptRegister(HMODULE, void (*main)()) { g_main = main; }
VH_API void scriptUnregister(HMODULE) { g_main = nullptr; }
VH_API void scriptWait(DWORD ms) {
  g_wakeAt = ms ? GetTickCount64() + ms : 0;
  if (g_tickFiber && GetCurrentFiber() == g_scriptFiber) SwitchToFiber(g_tickFiber);
}

// ---- Natives --------------------------------------------------------------
VH_API void nativeInit(uint64_t id) {
  g_hash = id;
  memset(&g_call, 0, sizeof(g_call));
  g_call.size = sizeof(g_call);
}
VH_API void nativePush64(uint64_t cell) {
  if (g_call.arg_count < VISE_NATIVE_MAX_ARGS) g_call.args[g_call.arg_count++] = cell;
}
VH_API uint64_t *nativeCall() {
  memset(g_ret, 0, sizeof(g_ret));
  if (!g_host || !g_host->invoke_native) return g_ret;
  vise_status_t st = g_host->invoke_native(g_host->ctx, g_hash, &g_call);
  if (st == VISE_OK) {
    uint32_t n = g_call.return_count < VISE_NATIVE_MAX_RETURNS ? g_call.return_count : VISE_NATIVE_MAX_RETURNS;
    memcpy(g_ret, g_call.returns, n * sizeof(uint64_t));
  } else if (g_nativeErrors < 40) {
    ++g_nativeErrors;
    hostLog("native 0x%016llX failed: %s", (unsigned long long)g_hash, vise_status_name(st));
  }
  return g_ret;
}
VH_API BOOL nativeExists(uint64_t) { return TRUE; }

// ---- Keyboard and pad -----------------------------------------------------
VH_API void keyboardHandlerRegister(KeyboardHandler handler) {
  for (KeyboardHandler &h : g_kb)
    if (!h || h == handler) {
      h = handler;
      return;
    }
}
VH_API void keyboardHandlerUnregister(KeyboardHandler handler) {
  for (KeyboardHandler &h : g_kb)
    if (h == handler) h = nullptr;
}
// Simple Camera's own low-level hooks keep keys, mouse and pad from the game.
VH_API void blockGameInput(uint32_t) {}

// ---- Spawning -------------------------------------------------------------
VH_API BOOL spawnVehicle(uint64_t modelKey, Vector3 pos, float heading, Vehicle *out) {
  constexpr uint64_t kRequestModel = 0x9DB903CF05D701C5ull, kHasModelLoaded = 0x622A2E49ED7C4747ull,
                     kNoLongerNeeded = 0xD742B065B5269106ull, kGetClosestVehicle = 0xC9BAE7E4AD0BA2FCull,
                     kGetEntityModel = 0x6DEF2C9A2589560Cull,
                     kViseCreateVehicle = 0x5649534543525631ull; // "VISE::_CREATE_VEHICLE"
  if (!out) return FALSE;
  *out = Vehicle{};
  // The model, loaded (up to 5 s).
  ULONGLONG until = GetTickCount64() + 5000;
  vh::invoke<void>(kRequestModel, modelKey, FALSE);
  while (!vh::invoke<bool>(kHasModelLoaded, modelKey)) {
    if (GetTickCount64() > until) {
      hostLog("spawnVehicle: model 0x%016llX did not load", (unsigned long long)modelKey);
      return FALSE;
    }
    scriptWait(0);
    vh::invoke<void>(kRequestModel, modelKey, FALSE);
  }
  // The request (1 taken, 0 queue busy: again next tick, -1 refused).
  until = GetTickCount64() + 3000;
  for (;;) {
    int r = vh::invoke<int>(kViseCreateVehicle, modelKey, pos, heading);
    if (r == 1) break;
    if (r < 0 || GetTickCount64() > until) {
      hostLog("spawnVehicle: VISE::_CREATE_VEHICLE refused (%d)", r);
      vh::invoke<void>(kNoLongerNeeded, modelKey);
      return FALSE;
    }
    scriptWait(0);
  }
  // The car appears on a later tick, with no handle: find it by its model.
  until = GetTickCount64() + 5000;
  while (GetTickCount64() < until) {
    scriptWait(0);
    for (int flags : {70, 0}) {
      Entity v = vh::invoke<Entity>(kGetClosestVehicle, pos, 6.0f, 0u, flags);
      if (v.valid() && vh::invoke<uint64_t>(kGetEntityModel, v) == modelKey) {
        *out = v;
        vh::invoke<void>(kNoLongerNeeded, modelKey);
        return TRUE;
      }
    }
  }
  hostLog("spawnVehicle: the car never showed up next to the spot");
  vh::invoke<void>(kNoLongerNeeded, modelKey);
  return FALSE;
}

// ---- Game -----------------------------------------------------------------
VH_API uint32_t getGameVersion() {
  findGame();
  return g_gameStamp;
}
VH_API uint32_t getHookVersion() { return (VISE_ABI_MAJOR << 16) | (VISE_ABI_MINOR << 8); }
VH_API void *getGameBase() {
  findGame();
  return reinterpret_cast<void *>(g_gameBase);
}

// ---- VISE plugin entry points -------------------------------------------
VISE_PLUGIN_ENTRY(const vise_host_api_v1 *host, vise_plugin_info_v1 *info) {
  if (!vise_host_compatible(host)) return VISE_ERR_ABI_MISMATCH;
  if (!info || !host->register_tick || !host->unregister_tick || !host->invoke_native || !host->query_capability)
    return VISE_ERR_NOT_SUPPORTED;
  if (g_host) return VISE_ERR_ALREADY_REGISTERED;
  vise_status_t st = host->register_tick(host->ctx, onTick, nullptr, &g_tick);
  if (st != VISE_OK) return st;
  g_host = host;
  info->size = sizeof(*info);
  info->abi_major = VISE_ABI_MAJOR;
  info->abi_minor = VISE_ABI_MINOR;
  info->name = vise_str_view_t{"Simple Camera", 13};
  info->version = vise_str_view_t{"0.1.0", 5};
  info->author = vise_str_view_t{"crxhvrd", 7};
  // Our threads (overlay, input hooks) and the script fiber live in this
  // module: it stays loaded for the life of the process.
  HMODULE self = nullptr;
  GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                     reinterpret_cast<LPCSTR>(&onTick), &self);
  overlayStart();
  hostLog("loaded on VISE (ABI %u.%u)", host->abi_major, host->abi_minor);
  return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1 *host) {
  if (!g_host || host != g_host) return;
  host->unregister_tick(host->ctx, g_tick);
  g_host = nullptr;
}
