// Simple Camera - in-game menu (immediate mode), laid out and drawn like the GTA V Simple Camera's NativeMenu.
#pragma once

namespace menu {

void init();
// Once per frame on the script fiber: input, page build, drawing.
void tick();
bool isOpen();
void setStatus(const char *fmt, ...); // short message under the menu / HUD
void close();
extern int g_MenuKey;                  // default F1
extern int g_PadCombo;                 // unused (old ini files)
bool padComboPressed();                // RB held + D-pad Right pressed: opens / closes the menu
const char *padComboName(int i = -1);  // "RB + D-pad Right"
int padComboCount();

// Appearance (ini [UI]): the GTA V Simple Camera's Spotlight theme by default.
extern float g_MenuPosX, g_MenuPosY, g_MenuScale;
extern int g_MenuAccentR, g_MenuAccentG, g_MenuAccentB;
extern int g_MenuBgR, g_MenuBgG, g_MenuBgB;
extern int g_MenuTextR, g_MenuTextG, g_MenuTextB;
extern int g_MenuSelR, g_MenuSelG, g_MenuSelB;
extern int g_MenuSelTextR, g_MenuSelTextG, g_MenuSelTextB;

} // namespace menu

namespace settings {
void captureDefaults(); // before load(): the built-in values
void resetDefaults();
void load();
void save();
} // namespace settings
