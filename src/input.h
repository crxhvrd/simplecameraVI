// Simple Camera (ViceHook) - keyboard, pad and mouse input.
//
// Keys come from ViceHook's keyboard handler: while a plugin blocks the game's
// input, GetAsyncKeyState answers "nothing pressed" to plugins too. Pad state is
// polled through getPadState (sticks, triggers, buttons; never blocked).
// Mouse movement comes from a low-level mouse hook on our own thread, because
// the game has no mouse natives (it's an Xbox build; the runner turns the mouse
// into a stick). If the hook never sees motion, look() falls back to following
// the gameplay camera's rotation changes, as Kerosene does.
#pragma once
#include <windows.h>

namespace input {

void init(); // start the mouse hook thread (it stops itself when the loop stops)
void shutdown(); // DllMain detach: leave ReShade

// Keep keys / mouse buttons, motion and wheel from the game. Ask every frame;
// the block lapses half a second after the asking stops. Swallowed in the
// low-level hooks (larp reads raw input, which blockGameInput never touches);
// F-keys, Home/End/PgUp/PgDn/Insert/Delete, `, Esc, the numpad and Alt chords
// still reach the game and other tools. Off while ReShade's overlay is open.
// kBlockPad: larp's own XInputGetState reads (its import entry is patched)
// come back with no sticks, triggers or buttons but Start/Back; Simple Camera
// reads the pad past that, through ViceHook.
enum : unsigned { kBlockKeys = 1, kBlockMouse = 2, kBlockPad = 4 };
void blockGame(unsigned what);
bool reshadeOverlayOpen();
void setReShadeOverlayOpen(bool open); // reshade_link.cpp
// Once per frame, before anything reads input.
void beginFrame();

// Keyboard handler for keyboardHandlerRegister.
void onKeyboard(DWORD key, WORD repeats, BYTE scanCode, BOOL isExtended,
                BOOL isWithAlt, BOOL wasDownBefore, BOOL isUpNow);

bool keyDown(int vk);
bool keyPressed(int vk); // went down this frame

// Pad, XInput layout. Sticks -1..1 with dead zone, triggers 0..1.
struct Pad {
  bool connected = false;
  WORD buttons = 0;
  float lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0;
};
const Pad &pad();
bool padDown(WORD bit);
bool padPressed(WORD bit);

// Game window is in front (pad and mouse are only read then).
bool gameInFront();

// Mouse delta this frame in pixels (x right, y down) and wheel notches (+ up).
// Valid only while capture is on (see setMouseCapture).
bool mouseHookAlive();
float mouseDX();
float mouseDY();
int mouseWheel();
// While on, the cursor is held at the centre of the game window so motion is
// never stopped by a screen edge.
void setMouseCapture(bool on);

// Full Pause: the game (and with it every script, Simple Camera's loop too) is
// paused. A low-level keyboard hook on the side thread watches for either key
// and asks the game to unpause; the script side finishes once it runs again.
void setFullPause(bool active, int key1, int key2);
bool fullPauseReleasedByKey(); // true once after a key released the pause

} // namespace input
