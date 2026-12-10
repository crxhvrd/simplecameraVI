// Simple Camera - Auto Drive: the AI drives the player's current vehicle (to the map waypoint, or anywhere), so the
// camera can film it. Port of the GTA V Simple Camera feature.
#pragma once

namespace autodrive {
extern bool g_Enabled;
extern int g_Mode;        // 0 Go To Waypoint, 1 Drive Anywhere
extern float g_Speed;     // m/s

void tick();     // every script tick
void stop();     // the AI lets go
bool driving();  // the AI has the car now (the player must not be frozen)
const char *status();
} // namespace autodrive
