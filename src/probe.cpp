// Simple Camera (ViceHook) - time-scale probe (Settings > Debug).
//
// Read-only look at the game's world-speed state, logged from the mouse-hook
// thread (not the script fiber), so it keeps logging even when something pauses
// the game's scripts - which would stop our main loop too. Used to learn how
// the game's own photo mode stops the world. Addresses are 1.0.2.1 only
// (PE timestamp 1794606036), read from game_scarlett_master.exe:
//   SET_TIME_SCALE impl 0x3E957B0 writes the script entry 0x6DD88F4 of six
//   floats at 0x6DD88F0..0x6DD8908; effective = min of them (max while the
//   dword at 0xAB778B0 is set) -> 0x6DF5B80; the byte at 0x98F8278 makes it
//   ignore script requests. GET_FRAME_TIME returns the float at 0xABBEF4C.
#include "probe.h"
#include "game.h"
#include <atomic>
#include <cstring>

namespace probe {

std::atomic<bool> enabled{false};

namespace {
std::atomic<uintptr_t> g_base{0};
constexpr uint32_t kKnownBuild = 1794606036u;
// Timer pause requests (fn 0x2226A50 / 0x2226A60): the per-frame evaluator at
// 0x22264D0 copies them into the "game paused" byte 0xABBE2E0.
constexpr uintptr_t kPauseOn = 0x744627A, kPauseOff = 0x744627B;
std::atomic<bool> g_armed{false}, g_fired{false};
constexpr uintptr_t kScales = 0x6DD88F0, kEffective = 0x6DF5B80, kGuard = 0x98F8278, kMaxFlag = 0xAB778B0,
                    kFrameTime = 0xABBEF4C;

// The eight timer blocks the pause code (0x2226130) resets together; +4 is
// each one's frame counter (GET_FRAME_COUNT reads the first, 0xABBEF44, which
// ViceHook gates its tick on). Logged to find a clock that runs while paused.
constexpr uintptr_t kTimers[8] = {0xABBEF40, 0xA943788, 0x856C6B4, 0xA958358,
                                  0xA958380, 0x74FA558, 0xA943768, 0xA94379C};
struct Snapshot {
  uint32_t frames[8];
  float scale[6];
  float effective;
  uint8_t guard;
  uint32_t maxFlag;
  float frameTime;
};

// SEH-guarded copy (no C++ objects in this frame).
bool ReadRaw(uintptr_t addr, void *out, size_t n) {
  __try {
    memcpy(out, reinterpret_cast<const void *>(addr), n);
    return true;
  } __except (1) {
    return false;
  }
}

bool Read(Snapshot &s) {
  uintptr_t b = g_base.load();
  if (!b) return false;
  for (int i = 0; i < 8; ++i)
    if (!ReadRaw(b + kTimers[i] + 4, &s.frames[i], 4)) s.frames[i] = 0xFFFFFFFF;
  return ReadRaw(b + kScales, s.scale, sizeof(s.scale)) && ReadRaw(b + kEffective, &s.effective, 4) &&
         ReadRaw(b + kGuard, &s.guard, 1) && ReadRaw(b + kMaxFlag, &s.maxFlag, 4) &&
         ReadRaw(b + kFrameTime, &s.frameTime, 4);
}
} // namespace

void init() {
  if (getGameVersion() != kKnownBuild) {
    game::log("probe: unknown game build %u, the time-scale probe stays off", getGameVersion());
    return;
  }
  g_base = reinterpret_cast<uintptr_t>(getGameBase());
}

bool WriteByte(uintptr_t addr, uint8_t v) {
  __try {
    *reinterpret_cast<volatile uint8_t *>(addr) = v;
    return true;
  } __except (1) {
    return false;
  }
}

bool requestUnpause() {
  uintptr_t b = g_base.load();
  return b && WriteByte(b + kPauseOn, 0) && WriteByte(b + kPauseOff, 1);
}

bool canUnpause() { return g_base.load() != 0; }

bool gamePausedNow() {
  uintptr_t b = g_base.load();
  uint8_t v[2] = {0, 0};
  if (!b || !ReadRaw(b + 0xABBE2E0, v, 2)) return false;
  return v[0] != 0 || v[1] != 0;
}

void armPauseWatchdog(bool on) {
  g_armed = on;
  if (on) g_fired = false;
}
bool watchdogArmed() { return g_armed.load(); }
bool pauseWatchdogFired() { return g_fired.load(); }
void clearPauseWatchdog() { g_fired = false; }

void tickFromThread(unsigned long long heartbeatAgeMs) {
  uintptr_t b = g_base.load();
  if (g_armed.load() && !g_fired.load() && heartbeatAgeMs > 1500 && b) {
    bool ok = WriteByte(b + kPauseOn, 0) && WriteByte(b + kPauseOff, 1);
    g_fired = true;
    g_armed = false;
    game::log("pause watchdog: script loop stalled %llu ms while the game was paused; unpause requested (%s)",
              heartbeatAgeMs, ok ? "written" : "WRITE FAILED");
  }
  // While a Game Pause attempt is armed (or just failed), log fast and
  // regardless of the toggle: that window is what shows which clock runs.
  static unsigned long long fastUntil = 0;
  if (g_armed.load() || g_fired.load()) fastUntil = GetTickCount64() + 1000;
  bool fast = GetTickCount64() < fastUntil;
  if (!enabled.load() && !fast) return;
  static Snapshot last{};
  static unsigned long long lastLog = 0;
  static unsigned long long lastAgeBucket = 0;
  Snapshot s{};
  if (!Read(s)) return;
  unsigned long long now = GetTickCount64();
  bool changed = memcmp(&s.scale, &last.scale, sizeof(s.scale)) != 0 || s.effective != last.effective ||
                 s.guard != last.guard || s.maxFlag != last.maxFlag;
  bool frozenTime = s.frameTime == 0.0f;
  unsigned long long ageBucket = heartbeatAgeMs > 1000 ? 1 : 0; // script loop stalled?
  if (changed || ageBucket != lastAgeBucket || now - lastLog >= (fast ? 250ull : 2000ull)) {
    game::log("probe: frames %u %u %u %u %u %u %u %u", s.frames[0], s.frames[1], s.frames[2], s.frames[3],
              s.frames[4], s.frames[5], s.frames[6], s.frames[7]);
    game::log("probe: scales %.3f %.3f %.3f %.3f %.3f %.3f  eff %.3f  guard %u  maxmode %u  frametime %.4f%s  "
              "script loop %s (%llu ms)",
              s.scale[0], s.scale[1], s.scale[2], s.scale[3], s.scale[4], s.scale[5], s.effective, s.guard,
              s.maxFlag, s.frameTime, frozenTime ? " (0)" : "", heartbeatAgeMs > 1000 ? "STALLED" : "running",
              heartbeatAgeMs);
    last = s;
    lastLog = now;
    lastAgeBucket = ageBucket;
  }
}

} // namespace probe
