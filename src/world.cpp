// Simple Camera (ViceHook) - weather and time-lapse.
//
// How game build 1.0.2.1 takes SET_WEATHER_TYPE(hash, now, persist, overTime,
// seconds, flags, p6) was read from the game's handler by Kerosene
// (github.com/ACDevkit/Kerosene, src/weather.cpp, MIT):
//   now && persist  -> forced now and kept (previous and next weather both set
//                      to it; the weather cycle stops); flags bit 1 switches
//                      the clouds over at once too;
//   now && !persist -> a jump within the current cycle (ignored for weathers
//                      that aren't in the cycle).
// _SET_WEATHER_TYPE_FROZEN(TRUE) stops the game's weather update entirely.
// CLEAR_WEATHER_TYPE_PERSIST hands the weather back to the cycle.
#include "world.h"
#include "camera.h"
#include "draw.h"
#include <cstdio>
#include <cstring>

struct WeatherType {
  const char *id;
  const char *label;
  int group;
};
#include "weather_types.inc"

int g_WeatherMode = 0;
int g_Weather1Index = 2; // am_clear
int g_Weather2Index = 6; // am_clouds
float g_WeatherBlend = 0.5f;
int g_TimelapseMode = 0;
bool g_ShowInfoOverlay = false;

namespace world {

namespace {
const int kCount = int(sizeof(kWeatherTypes) / sizeof(kWeatherTypes[0]));
uint32_t g_gameHash = 0; // the game's own weather before we took over
bool g_ours = false;     // we are holding the weather

uint32_t joaat(const char *s) {
  uint32_t h = 0;
  for (; *s; ++s) {
    char c = *s;
    if (c >= 'A' && c <= 'Z') c = char(c + 32);
    h += uint8_t(c);
    h += h << 10;
    h ^= h >> 6;
  }
  h += h << 3;
  h ^= h >> 11;
  h += h << 15;
  return h;
}

int clampIndex(int i) { return (i < 0 || i >= kCount) ? 0 : i; }
uint32_t hashOf(int i) { return joaat(kWeatherTypes[clampIndex(i)].id); }

void force(uint32_t h) {
  // now, persistent, no transition; flags 2 = the clouds switch over too
  MISC::SET_WEATHER_TYPE(h, TRUE, TRUE, FALSE, 0.0f, 2, FALSE);
}

void release() {
  if (!g_ours) return;
  g_ours = false;
  MISC::_SET_WEATHER_TYPE_FROZEN(FALSE);
  MISC::CLEAR_OVERRIDE_WEATHER();
  MISC::CLEAR_WEATHER_TYPE_PERSIST();
  // Hand the game its own weather back the cycle's way (now, not persistent).
  if (g_gameHash) MISC::SET_WEATHER_TYPE(g_gameHash, TRUE, FALSE, FALSE, 0.0f, 0, FALSE);
  game::log("weather: back to the game's (0x%08X)", g_gameHash);
  g_gameHash = 0;
}
} // namespace

int weatherCount() { return kCount; }
const char *weatherLabel(int i) {
  const WeatherType &t = kWeatherTypes[clampIndex(i)];
  static char buf[8][64];
  static int slot = 0;
  char *b = buf[slot++ & 7];
  snprintf(b, 64, "%s%s", t.label, t.group == 1 ? " (classic)" : "");
  return b;
}

const char *weatherNameOf(uint32_t h) {
  for (int i = 0; i < kCount; ++i)
    if (joaat(kWeatherTypes[i].id) == h) return weatherLabel(i);
  return nullptr;
}

void applyWeather() {
  if (g_WeatherMode == 0) {
    release();
    return;
  }
  if (!g_ours) {
    g_gameHash = MISC::GET_NEXT_WEATHER_TYPE_HASH_NAME();
    g_ours = true;
  }
  uint32_t h1 = hashOf(g_Weather1Index);
  force(h1);
  MISC::_SET_WEATHER_TYPE_FROZEN(TRUE);
  uint32_t prev = MISC::GET_PREV_WEATHER_TYPE_HASH_NAME(), next = MISC::GET_NEXT_WEATHER_TYPE_HASH_NAME();
  game::log("weather: %s (0x%08X) -> game now 0x%08X / 0x%08X%s", kWeatherTypes[clampIndex(g_Weather1Index)].id,
            h1, prev, next, next == h1 ? "" : " (NOT TAKEN)");
}

void tick() {
  // Blend (EXP): previous = primary, next = secondary, mixed by the slider.
  // Held every frame, as Simple Camera does in GTA V.
  if (g_WeatherMode == 2 && g_ours) {
    MISC::SET_CURR_WEATHER_STATE(hashOf(g_Weather1Index), hashOf(g_Weather2Index), g_WeatherBlend, FALSE);
  }

  // Time-lapse: step the clock one game minute per interval.
  static DWORD s_last = 0;
  static bool s_was = false;
  if (g_TimelapseMode > 0) {
    if (!s_was) {
      g_TimeHour = CLOCK::GET_CLOCK_HOURS();
      g_TimeMinute = CLOCK::GET_CLOCK_MINUTES();
      s_last = GetTickCount();
      s_was = true;
    }
    static const DWORD kInterval[] = {0, 100, 25, 5};
    DWORD interval = kInterval[g_TimelapseMode > 3 ? 3 : g_TimelapseMode];
    DWORD now = GetTickCount();
    int steps = 0;
    while (now - s_last >= interval && steps < 50) {
      s_last += interval;
      ++steps;
    }
    if (steps) {
      g_TimeMinute += steps;
      while (g_TimeMinute > 59) {
        g_TimeMinute -= 60;
        g_TimeHour = (g_TimeHour + 1) % 24;
      }
      CLOCK::SET_CLOCK_TIME(g_TimeHour, g_TimeMinute, 0, FALSE);
    }
  } else {
    s_was = false;
  }
}

void drawInfoOverlay() {
  if (!g_ShowInfoOverlay) return;
  char lines[6][128];
  int n = 0;
  float px, py, pz, pitch, yaw, roll;
  if (g_FreeCamActive) {
    GetCameraState(px, py, pz, pitch, yaw, roll);
  } else {
    Vector3 p = game::coords(game::playerPed());
    px = p.x; py = p.y; pz = p.z;
    pitch = yaw = roll = 0;
  }
  snprintf(lines[n++], 128, "Pos: %.2f, %.2f, %.2f", px, py, pz);
  if (g_FreeCamActive) {
    snprintf(lines[n++], 128, "Rot: P %.1f  Y %.1f  R %.1f", pitch, yaw, roll);
    snprintf(lines[n++], 128, "FOV: %.1f   Speed: %.2f", g_CamFOV, g_CamSpeed);
  }
  snprintf(lines[n++], 128, "Time: %02d:%02d%s", CLOCK::GET_CLOCK_HOURS(), CLOCK::GET_CLOCK_MINUTES(),
           g_TimePaused ? "  (held)" : (g_TimelapseMode ? "  (time-lapse)" : ""));
  uint32_t prev = MISC::GET_PREV_WEATHER_TYPE_HASH_NAME(), next = MISC::GET_NEXT_WEATHER_TYPE_HASH_NAME();
  const char *pn = weatherNameOf(prev), *nn = weatherNameOf(next);
  char pb[16], nb[16];
  if (!pn) { snprintf(pb, sizeof(pb), "0x%08X", prev); pn = pb; }
  if (!nn) { snprintf(nb, sizeof(nb), "0x%08X", next); nn = nb; }
  if (prev == next) snprintf(lines[n++], 128, "Weather: %s", pn);
  else snprintf(lines[n++], 128, "Weather: %s -> %s", pn, nn);
  if (g_FreezeWorld) snprintf(lines[n++], 128, "World: FROZEN (%s)", g_FreezeMethod == 1 ? "full pause" : "time scale 0");
  else if (g_WorldTimeScale < 0.999f) snprintf(lines[n++], 128, "World speed: %.2fx", g_WorldTimeScale);

  float size = 0.016f, lineH = 0.024f, y = 0.02f;
  float w = 0.0f;
  for (int i = 0; i < n; ++i) {
    float lw = draw::textWidth(lines[i], size);
    if (lw > w) w = lw;
  }
  draw::rect(0.995f - w - draw::px(16), y - draw::py(4), w + draw::px(16), lineH * n + draw::py(8), 0x0B0B1290);
  for (int i = 0; i < n; ++i)
    draw::text(lines[i], 0.995f - draw::px(8), y + lineH * (i + 0.5f), size, 0xE0E0E8FF, 2);
}

} // namespace world
