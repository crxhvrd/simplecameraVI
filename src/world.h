// Simple Camera (ViceHook) - weather and time-lapse (World menu).
#pragma once
#include <cstdint>

// Weather. Mode 0 = the game decides, 1 = one weather (held), 2 = blend of two (EXP).
extern int g_WeatherMode;
extern int g_Weather1Index;
extern int g_Weather2Index;
extern float g_WeatherBlend; // 0 = all primary, 1 = all secondary
// Time-lapse: 0 off, 1 slow, 2 medium, 3 fast (one game minute per 100/25/5 ms).
extern int g_TimelapseMode;
extern bool g_ShowInfoOverlay;

namespace world {
int weatherCount();
const char *weatherLabel(int index);
const char *weatherNameOf(uint32_t hash); // label for a game hash, or null
void applyWeather();                      // after a menu change
void tick();                              // every frame
void drawInfoOverlay();
} // namespace world
