// Simple Camera - smooth camera driving between script ticks (see camdrive.h).
//
// Game code used (build 1.0.2.1, read from the SET_CAM_* native handlers 12-10, checked again at run time):
//   SET_CAM_COORD handler RVA 0x3CD6540: lock(&camLock) [RVA 0x4B40], SetCamCoord(handle, Vector3*, bool)
//     [RVA 0x5DAD4B0], unlock(&camLock) [RVA 0x4D9DAB0]; camLock = RVA 0xAAD44E0
//   SET_CAM_ROT handler RVA 0x3CD67E0 -> SetCamRot(handle, Vector3*, int order, bool) [RVA 0x5BD74D0]
//   SET_CAM_FOV handler RVA 0x3CD6640 -> SetCamFov(handle, float) [RVA 0x5DAD420]
// A thread of our own calling them under the lock ran 1393 times in 6 s without trouble (agent cam_thread, 12-10).
// The addresses are taken from the handlers' own call instructions, so the driver stays off on any build where the
// handlers look different.
#include "camdrive.h"
#include "game.h"

#include <windows.h>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>

#pragma comment(lib, "winmm.lib")

namespace camdrive {
bool g_Enabled = true;

namespace {
using LockFn = void (*)(void *);
using CoordFn = void (*)(int, const float *, bool);
using RotFn = void (*)(int, const float *, int, bool);
using FovFn = void (*)(int, float);

struct Game {
  LockFn lock = nullptr, unlock = nullptr;
  CoordFn coord = nullptr;
  RotFn rot = nullptr;
  FovFn fov = nullptr;
  void *camLock = nullptr;
  bool ok = false;
} g_game;

struct Pose {
  float pos[3] = {0, 0, 0}, rot[3] = {0, 0, 0}, fov = 50.f;
  bool hasPos = false, hasRot = false, hasFov = false;
  double t = 0.0;
};

std::mutex g_lock;
Pose g_pending, g_s0, g_s1; // pending = this tick's pushes; s0/s1 = the last two ticks
int g_samples = 0;
std::atomic<int> g_handle{-1};
std::atomic<bool> g_attached{false};
std::atomic<bool> g_run{false}, g_suspended{false};
std::thread g_thread;
bool g_checked = false;

double now() {
  static LARGE_INTEGER f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x; }();
  LARGE_INTEGER c;
  QueryPerformanceCounter(&c);
  return double(c.QuadPart) / double(f.QuadPart);
}

bool rd(uintptr_t a, void *out, size_t n) {
  SIZE_T got = 0;
  return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void *>(a), out, n, &got) && got == n;
}
// The target of the call/jmp rel32 at addr (opcode E8/E9 at addr), or 0.
uintptr_t relTarget(uintptr_t addr, uint8_t opcode) {
  uint8_t b[5];
  if (!rd(addr, b, 5) || b[0] != opcode) return 0;
  int32_t d;
  memcpy(&d, b + 1, 4);
  return addr + 5 + d;
}
// lea rdi, [rip + d] at addr (48 8D 3D d32) -> the address, or 0.
uintptr_t leaTarget(uintptr_t addr) {
  uint8_t b[7];
  if (!rd(addr, b, 7) || b[0] != 0x48 || b[1] != 0x8D || b[2] != 0x3D) return 0;
  int32_t d;
  memcpy(&d, b + 3, 4);
  return addr + 7 + d;
}

bool findGame() {
  const uintptr_t base = reinterpret_cast<uintptr_t>(getGameBase());
  if (!base) return false;
  const uintptr_t hCoord = base + 0x3CD6540, hRot = base + 0x3CD67E0, hFov = base + 0x3CD6640;
  const uintptr_t lockAddr = leaTarget(hCoord + 0x0F);
  const uintptr_t lockFn = relTarget(hCoord + 0x19, 0xE8);
  const uintptr_t coordFn = relTarget(hCoord + 0x39, 0xE8);
  const uintptr_t unlockFn = relTarget(hCoord + 0x47, 0xE9);
  const uintptr_t rotFn = relTarget(hRot + 0x3D, 0xE8);
  const uintptr_t fovFn = relTarget(hFov + 0x28, 0xE8);
  // the other two handlers must use the same lock
  const bool sameLock = leaTarget(hRot + 0x0F) == lockAddr && leaTarget(hFov + 0x0F) == lockAddr &&
                        relTarget(hRot + 0x19, 0xE8) == lockFn && relTarget(hFov + 0x19, 0xE8) == lockFn;
  if (!lockAddr || !lockFn || !coordFn || !unlockFn || !rotFn || !fovFn || !sameLock) {
    game::log("camdrive: the camera natives are not what build 1.0.2.1 has: smooth driving off");
    return false;
  }
  g_game.lock = reinterpret_cast<LockFn>(lockFn);
  g_game.unlock = reinterpret_cast<LockFn>(unlockFn);
  g_game.coord = reinterpret_cast<CoordFn>(coordFn);
  g_game.rot = reinterpret_cast<RotFn>(rotFn);
  g_game.fov = reinterpret_cast<FovFn>(fovFn);
  g_game.camLock = reinterpret_cast<void *>(lockAddr);
  g_game.ok = true;
  game::log("camdrive: smooth camera driving ready (game camera functions found)");
  return true;
}

float wrapDelta(float d) { // degrees, -180..180
  while (d > 180.f) d -= 360.f;
  while (d < -180.f) d += 360.f;
  return d;
}

void driveLoop() {
  timeBeginPeriod(1);
  while (g_run.load()) {
    Sleep(4);
    const int handle = g_handle.load();
    if (handle < 0 || !g_Enabled || g_suspended.load()) continue;
    Pose a, b;
    int samples;
    {
      std::lock_guard<std::mutex> l(g_lock);
      a = g_s0;
      b = g_s1;
      samples = g_samples;
    }
    if (samples < 1) continue;
    const double t = now();
    if (t - b.t > 0.3) continue; // the script stopped pushing (menu, pause): leave the camera alone
    // carry the motion of the last tick forward, at most one tick's worth (no runaway if a tick is late)
    float k = 0.f;
    const double span = b.t - a.t;
    if (samples >= 2 && span > 0.004 && span < 0.25) k = float((t - b.t) / span);
    if (k < 0.f) k = 0.f;
    if (k > 1.f) k = 1.f;

    alignas(16) float pos[4] = {b.pos[0], b.pos[1], b.pos[2], 0.f};
    alignas(16) float rot[4] = {b.rot[0], b.rot[1], b.rot[2], 0.f};
    float fov = b.fov;
    if (k > 0.f) {
      // a jump (a cut between keyframes, a snap) is not motion: no carrying across it
      const float dx = b.pos[0] - a.pos[0], dy = b.pos[1] - a.pos[1], dz = b.pos[2] - a.pos[2];
      const bool cut = std::sqrt(dx * dx + dy * dy + dz * dz) > 60.f * float(span) + 2.f;
      if (!cut && a.hasPos) pos[0] += dx * k, pos[1] += dy * k, pos[2] += dz * k;
      if (a.hasRot) {
        float dr[3];
        bool rcut = false;
        for (int i = 0; i < 3; ++i) {
          dr[i] = wrapDelta(b.rot[i] - a.rot[i]);
          rcut |= std::fabs(dr[i]) > 60.f;
        }
        if (!rcut)
          for (int i = 0; i < 3; ++i) rot[i] += dr[i] * k;
      }
      if (a.hasFov && std::fabs(b.fov - a.fov) < 20.f) fov += (b.fov - a.fov) * k;
    }
    const float unit = game::rotIsDegrees() ? 1.f : 0.017453292f;
    alignas(16) float grot[4] = {rot[0] * unit, rot[1] * unit, rot[2] * unit, 0.f};

    g_game.lock(g_game.camLock);
    if (g_handle.load() == handle) { // not destroyed meanwhile
      if (b.hasPos && !g_attached.load()) g_game.coord(handle, pos, false);
      if (b.hasRot) g_game.rot(handle, grot, 2, false);
      if (b.hasFov) g_game.fov(handle, fov);
    }
    g_game.unlock(g_game.camLock);
  }
  timeEndPeriod(1);
}

void ensureThread() {
  if (!g_checked) {
    g_checked = true;
    findGame();
  }
  if (!g_game.ok || g_run.load()) return;
  // the thread runs our code: keep the module loaded for good (a join in DllMain could deadlock on the loader lock)
  HMODULE pin = nullptr;
  GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                     reinterpret_cast<LPCSTR>(&driveLoop), &pin);
  g_run = true;
  g_thread = std::thread(driveLoop);
  g_thread.detach();
}
} // namespace

void setCamera(int handle) {
  if (handle >= 0) ensureThread();
  // taken under the game's camera lock, so the thread never drives a camera that is being destroyed
  if (g_game.ok && handle < 0) {
    g_game.lock(g_game.camLock);
    g_handle = handle;
    g_game.unlock(g_game.camLock);
  } else {
    g_handle = handle;
  }
  std::lock_guard<std::mutex> l(g_lock);
  g_samples = 0;
  g_pending = Pose{};
}

void setAttached(bool on) { g_attached = on; }

void pushCoord(float x, float y, float z) {
  std::lock_guard<std::mutex> l(g_lock);
  g_pending.pos[0] = x, g_pending.pos[1] = y, g_pending.pos[2] = z;
  g_pending.hasPos = true;
}
void pushRot(float p, float r, float y) {
  std::lock_guard<std::mutex> l(g_lock);
  g_pending.rot[0] = p, g_pending.rot[1] = r, g_pending.rot[2] = y;
  g_pending.hasRot = true;
}
void pushFov(float f) {
  std::lock_guard<std::mutex> l(g_lock);
  g_pending.fov = f;
  g_pending.hasFov = true;
}

void endTick() {
  std::lock_guard<std::mutex> l(g_lock);
  if (!g_pending.hasPos && !g_pending.hasRot && !g_pending.hasFov) return; // nothing pushed this tick
  Pose p = g_s1;
  if (g_pending.hasPos) memcpy(p.pos, g_pending.pos, sizeof(p.pos)), p.hasPos = true;
  if (g_pending.hasRot) memcpy(p.rot, g_pending.rot, sizeof(p.rot)), p.hasRot = true;
  if (g_pending.hasFov) p.fov = g_pending.fov, p.hasFov = true;
  p.t = now();
  g_s0 = g_samples >= 1 ? g_s1 : p;
  g_s1 = p;
  if (g_samples < 2) ++g_samples;
  g_pending = Pose{};
}

void suspend(bool on) { g_suspended = on; }

void shutdown() {
  g_handle = -1;
  g_run = false; // the thread notices within 4 ms (the module is pinned, so its code stays)
}

bool active() { return g_game.ok && g_run.load() && g_Enabled; }
} // namespace camdrive
