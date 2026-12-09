// Simple Camera (ViceHook) - read-only time-scale probe (see probe.cpp).
#pragma once
#include <atomic>

namespace probe {
extern std::atomic<bool> enabled;
void init();                                            // script thread, once
void tickFromThread(unsigned long long heartbeatAgeMs); // mouse-hook thread

// Game-pause watchdog. Armed while Simple Camera holds the game paused; if our
// script loop then stalls (the game stopped running scripts), the side thread
// unpauses the game itself by writing the timer's "unpause" request, the byte
// SET_GAME_PAUSED(FALSE) sets. Script side then finishes and falls back.
void armPauseWatchdog(bool on);
bool watchdogArmed();
bool pauseWatchdogFired();
void clearPauseWatchdog();

// Ask the game to unpause (writes the timer's unpause request, what
// SET_GAME_PAUSED(FALSE) writes first). Safe from any thread.
bool requestUnpause();
bool canUnpause(); // the game was found: a Full Pause can be released
// The game's own "paused" bytes (game paused / pause-request mask); false when unknown.
bool gamePausedNow();
} // namespace probe
