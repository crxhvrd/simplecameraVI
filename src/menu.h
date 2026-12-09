// Simple Camera (ViceHook) - in-game menu on ViceHook's overlay (immediate mode).
#pragma once

namespace menu {

void init();
// Once per frame on the script fiber: input, page build, drawing.
void tick();
bool isOpen();
void setStatus(const char *fmt, ...); // short message under the menu / HUD
void close();
extern int g_MenuKey;                  // default F1

} // namespace menu

namespace settings {
void captureDefaults(); // before load(): the built-in values
void resetDefaults();
void load();
void save();
} // namespace settings
