// Simple Camera (ViceHook) - input (see input.h).
#include "input.h"
#include "game.h"
#include "probe.h"
#include <psapi.h>
#include <atomic>
#include <cmath>
#include <cstring>

namespace input {

namespace {
// ---- keyboard (fed by ViceHook's handler, script thread) ----
bool g_down[256] = {};
int g_presses[256] = {};
bool g_pressedNow[256] = {};

// ---- pad ----
typedef BOOL (*GetPadStateFn)(VhPad *);
typedef DWORD(WINAPI *XInputGetStateFn)(DWORD, void *);
GetPadStateFn g_getPad = nullptr;
XInputGetStateFn g_xinput = nullptr;
Pad g_pad;
WORD g_padPrev = 0;

// ---- mouse (low-level hook on its own thread) ----
std::atomic<long> g_mx{0}, g_my{0}, g_wheel{0};
std::atomic<bool> g_capture{false};
std::atomic<bool> g_alive{false}; // hook has seen real motion
std::atomic<long> g_setX{LONG_MIN}, g_setY{LONG_MIN};
std::atomic<unsigned long long> g_heartbeat{0}; // script loop's last tick
std::atomic<bool> g_threadRunning{false};
HHOOK g_hook = nullptr;
HHOOK g_kbHook = nullptr;
std::atomic<bool> g_fullPause{false}, g_fullPauseReleased{false};
std::atomic<int> g_pauseKey1{0}, g_pauseKey2{0};
float g_dx = 0, g_dy = 0;
int g_dw = 0;

// ---- keeping keys and the mouse from the game (see blockGame) ----
// larp reads the keyboard and mouse through raw input, which ViceHook's
// blockGameInput (a GetAsyncKeyState hook) never touches: the player walked,
// jumped and shot under the free camera. The low-level hooks swallow the
// events before raw input is made, and keep the key state for us instead.
std::atomic<unsigned> g_blockFlags{0};
std::atomic<unsigned long long> g_blockAt{0};
unsigned g_blockNext = 0;              // asked during this frame (script thread)
std::atomic<bool> g_kbHookOn{false};   // keys come from the hook, not the handler
std::atomic<bool> g_llDown[256];
std::atomic<int> g_llPress[256];
std::atomic<bool> g_keySwallowed[256]; // its down was swallowed: swallow its up too
std::atomic<bool> g_keyPassedHeld[256];// its down reached the game: let it finish
std::atomic<unsigned> g_btnSwallowed{0};

// ---- larp's pad reads (its XInputGetState import entry) ----
struct PadRead { DWORD packet; VhPad pad; };
typedef DWORD(WINAPI *XInputGetStateRaw)(DWORD, PadRead *);
XInputGetStateRaw g_larpXInput = nullptr; // what larp's entry pointed to
std::atomic<bool> g_padHookCalled{false}, g_padHookBlocked{false};

// ---- ReShade overlay (an add-on event) ----
std::atomic<bool> g_overlayOpen{false};
HMODULE g_reshade = nullptr;
HMODULE g_self = nullptr;
bool g_reshadeLinked = false;
unsigned long long g_reshadeLook = 0;

bool foreground() {
  HWND fg = GetForegroundWindow();
  DWORD pid = 0;
  if (fg) GetWindowThreadProcessId(fg, &pid);
  return fg && pid == GetCurrentProcessId();
}

// A block lapses when the script loop stops asking (pause menu, loading, a
// stalled script): the player is never left without keys.
bool blocking(unsigned what) {
  return (g_blockFlags.load() & what) && GetTickCount64() - g_blockAt.load() < 500 && !g_overlayOpen.load() &&
         foreground();
}

// Keys the game keeps even while blocked: other tools' menus and hotkeys
// (F-keys: ours, Kerosene, larp; Insert and ` for ViceHook; Home/PgUp/End for
// ReShade; the numpad for ViceMenu/Kerosene), the system's, and Alt chords.
bool passKey(int vk, DWORD flags) {
  if (vk >= VK_F1 && vk <= VK_F24) return true;
  if (vk >= VK_NUMPAD0 && vk <= VK_DIVIDE) return true;
  if (vk >= VK_BROWSER_BACK && vk <= VK_LAUNCH_APP2) return true;
  switch (vk) {
  case VK_ESCAPE: case VK_INSERT: case VK_DELETE: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
  case VK_SNAPSHOT: case VK_PAUSE: case VK_LWIN: case VK_RWIN: case VK_APPS: case VK_MENU: case VK_LMENU:
  case VK_RMENU: case VK_NUMLOCK: case VK_CAPITAL: case VK_SCROLL: case VK_OEM_3:
    return true;
  }
  return (flags & LLKHF_ALTDOWN) != 0; // Alt+Tab, Alt+Enter, Alt+F4
}

DWORD WINAPI PadHook(DWORD slot, PadRead *st) {
  DWORD r = g_larpXInput(slot, st);
  if (!g_padHookCalled.exchange(true)) game::log("input: the runner reads the pad through the patched XInputGetState");
  if (r == ERROR_SUCCESS && st && blocking(kBlockPad)) {
    WORD keep = st->pad.buttons & (0x0010 | 0x0020); // Start, Back
    bool any = st->pad.buttons != keep || st->pad.leftTrigger || st->pad.rightTrigger;
    memset(&st->pad, 0, sizeof(st->pad));
    st->pad.buttons = keep;
    if (any && !g_padHookBlocked.exchange(true)) game::log("input: pad kept from the game (first time)");
  }
  return r;
}

// Point larp.exe's import of xinput1_4!XInputGetState at PadHook. The module
// is then pinned: an import entry can't be handed back safely across ViceHook
// reloads (a newer copy would chain to an unloaded one), so each copy stays
// loaded and an old copy's hook just passes through once its loop stops.
void hookLarpPad() {
  HMODULE exe = GetModuleHandleW(nullptr);
  auto base = reinterpret_cast<BYTE *>(exe);
  auto dos = reinterpret_cast<IMAGE_DOS_HEADER *>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
  auto nt = reinterpret_cast<IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
  const IMAGE_DATA_DIRECTORY &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  if (!dir.VirtualAddress) return;
  for (auto imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR *>(base + dir.VirtualAddress); imp->Name; ++imp) {
    if (_stricmp(reinterpret_cast<const char *>(base + imp->Name), "xinput1_4.dll") != 0) continue;
    if (!imp->OriginalFirstThunk) break;
    auto names = reinterpret_cast<IMAGE_THUNK_DATA *>(base + imp->OriginalFirstThunk);
    auto slots = reinterpret_cast<IMAGE_THUNK_DATA *>(base + imp->FirstThunk);
    for (; names->u1.AddressOfData; ++names, ++slots) {
      if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
      auto byName = reinterpret_cast<IMAGE_IMPORT_BY_NAME *>(base + names->u1.AddressOfData);
      if (strcmp(reinterpret_cast<const char *>(byName->Name), "XInputGetState") != 0) continue;
      HMODULE pin = nullptr;
      if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                              reinterpret_cast<LPCSTR>(&PadHook), &pin))
        return;
      DWORD old = 0;
      if (!VirtualProtect(&slots->u1.Function, sizeof(slots->u1.Function), PAGE_READWRITE, &old)) return;
      g_larpXInput = reinterpret_cast<XInputGetStateRaw>(slots->u1.Function);
      slots->u1.Function = reinterpret_cast<ULONG_PTR>(&PadHook);
      VirtualProtect(&slots->u1.Function, sizeof(slots->u1.Function), old, &old);
      game::log("input: the runner's XInputGetState import patched (pad blocking)");
      return;
    }
  }
  game::log("input: the runner has no XInputGetState import; the pad can't be kept from the game");
}

// ReShade's reshade_open_overlay event: bool (effect_runtime*, bool open, input_source).
constexpr uint32_t kReShadeOpenOverlay = 86;
bool __cdecl OnReShadeOverlay(void *, bool open, int) {
  g_overlayOpen = open;
  return false;
}

// Register with ReShade (bin\dxgi.dll in larp) as an add-on, only to hear when
// its overlay opens: then every key and click goes to ReShade, and mouse motion
// stops turning the camera.
void linkReShade() {
  if (g_reshadeLinked || GetTickCount64() < g_reshadeLook) return;
  g_reshadeLook = GetTickCount64() + 2000;
  HMODULE mods[512];
  DWORD bytes = 0;
  if (!EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &bytes)) return;
  for (DWORD i = 0; i < bytes / sizeof(HMODULE) && i < 512; ++i) {
    if (!GetProcAddress(mods[i], "ReShadeRegisterAddon") || !GetProcAddress(mods[i], "ReShadeRegisterEvent")) continue;
    auto reg = reinterpret_cast<bool (*)(void *, uint32_t)>(GetProcAddress(mods[i], "ReShadeRegisterAddon"));
    auto ev = reinterpret_cast<void (*)(uint32_t, void *)>(GetProcAddress(mods[i], "ReShadeRegisterEvent"));
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCSTR>(&OnReShadeOverlay), &g_self))
      return;
    // API version 16: what the IGCS Connector registers with on this ReShade.
    if (!reg(g_self, 16)) {
      game::log("input: ReShade refused the add-on registration; its overlay is not seen");
      g_reshadeLook = ~0ull;
      return;
    }
    ev(kReShadeOpenOverlay, reinterpret_cast<void *>(&OnReShadeOverlay));
    g_reshade = mods[i];
    g_reshadeLinked = true;
    game::log("input: linked to ReShade (overlay open/close seen)");
    return;
  }
}

unsigned buttonBit(WPARAM wp, const MSLLHOOKSTRUCT *m, bool &down) {
  down = wp == WM_LBUTTONDOWN || wp == WM_RBUTTONDOWN || wp == WM_MBUTTONDOWN || wp == WM_XBUTTONDOWN;
  switch (wp) {
  case WM_LBUTTONDOWN: case WM_LBUTTONUP: return 1;
  case WM_RBUTTONDOWN: case WM_RBUTTONUP: return 2;
  case WM_MBUTTONDOWN: case WM_MBUTTONUP: return 4;
  case WM_XBUTTONDOWN: case WM_XBUTTONUP: return HIWORD(m->mouseData) == XBUTTON2 ? 16 : 8;
  }
  return 0;
}

LRESULT CALLBACK MouseProc(int code, WPARAM wp, LPARAM lp) {
  if (code == HC_ACTION) {
    const MSLLHOOKSTRUCT *m = reinterpret_cast<const MSLLHOOKSTRUCT *>(lp);
    bool injected = (m->flags & LLMHF_INJECTED) != 0;
    bool swallow = !injected && blocking(kBlockMouse);
    bool down = false;
    if (unsigned bit = buttonBit(wp, m, down)) {
      // A click whose press was kept from the game keeps its release too.
      if (down && swallow) { g_btnSwallowed |= bit; return 1; }
      if (!down && (g_btnSwallowed.fetch_and(~bit) & bit)) return 1;
    } else if ((wp == WM_MOUSEMOVE || wp == WM_MOUSEWHEEL || wp == WM_MOUSEHWHEEL) && swallow) {
      // Counted for the camera below, then kept from the game.
      if (g_capture.load() && wp == WM_MOUSEMOVE) {
        POINT cur;
        if (GetCursorPos(&cur)) {
          long dx = m->pt.x - cur.x, dy = m->pt.y - cur.y;
          if (!(m->pt.x == g_setX.load() && m->pt.y == g_setY.load()) && (dx || dy)) {
            g_mx += dx;
            g_my += dy;
            g_alive = true;
          }
        }
      } else if (g_capture.load() && wp == WM_MOUSEWHEEL) {
        g_wheel += (short)HIWORD(m->mouseData);
      }
      return 1;
    }
  }
  if (code == HC_ACTION && g_capture.load() && !g_overlayOpen.load()) {
    const MSLLHOOKSTRUCT *m = reinterpret_cast<const MSLLHOOKSTRUCT *>(lp);
    if (wp == WM_MOUSEMOVE && !(m->flags & LLMHF_INJECTED)) {
      // The hook runs before the cursor moves: GetCursorPos is the old spot.
      POINT cur;
      if (GetCursorPos(&cur)) {
        long dx = m->pt.x - cur.x, dy = m->pt.y - cur.y;
        // Our own SetCursorPos recentring must not count as motion.
        if (!(m->pt.x == g_setX.load() && m->pt.y == g_setY.load()) && (dx || dy)) {
          g_mx += dx;
          g_my += dy;
          g_alive = true;
        }
      }
    } else if (wp == WM_MOUSEWHEEL) {
      g_wheel += (short)HIWORD(m->mouseData);
    }
  }
  return CallNextHookEx(g_hook, code, wp, lp);
}

// The thread holds its own reference on this module (taken in ensureThread)
// and lets go with FreeLibraryAndExitThread once the script loop stops
// ticking for a few seconds. ViceHook's hot reload loads a fresh shadow copy of
// the plugin, so the old copy simply lingers until this thread is done with it
// - no DllMain wait, no code running in an unmapped module.
LRESULT CALLBACK KeyboardProc(int code, WPARAM wp, LPARAM lp) {
  if (code == HC_ACTION && g_fullPause.load() && (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN)) {
    const KBDLLHOOKSTRUCT *k = reinterpret_cast<const KBDLLHOOKSTRUCT *>(lp);
    int vk = int(k->vkCode);
    if ((vk == g_pauseKey1.load() || vk == g_pauseKey2.load()) && foreground()) {
      g_fullPause = false;
      bool ok = probe::requestUnpause();
      g_fullPauseReleased = true;
      game::log("full pause: key 0x%02X pressed, unpause requested (%s)", vk, ok ? "written" : "FAILED");
    }
  }
  if (code == HC_ACTION) {
    const KBDLLHOOKSTRUCT *k = reinterpret_cast<const KBDLLHOOKSTRUCT *>(lp);
    int vk = int(k->vkCode);
    bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
    if (vk > 0 && vk < 256) {
      // Our own view of the keyboard (swallowed keys never reach
      // GetAsyncKeyState, so ViceHook's handler can't see them).
      if (down) {
        if (foreground()) {
          if (!g_llDown[vk].exchange(true)) ++g_llPress[vk];
        }
      } else {
        g_llDown[vk] = false;
      }
      if (down) {
        if (g_keyPassedHeld[vk].load()) {
          // held since before the block: its repeats and release stay the game's
        } else if (!(k->flags & LLKHF_INJECTED) && !passKey(vk, k->flags) && blocking(kBlockKeys)) {
          g_keySwallowed[vk] = true;
          return 1;
        } else {
          g_keyPassedHeld[vk] = true;
        }
      } else {
        g_keyPassedHeld[vk] = false;
        if (g_keySwallowed[vk].exchange(false)) return 1;
      }
    }
  }
  return CallNextHookEx(g_kbHook, code, wp, lp);
}

DWORD WINAPI HookThread(LPVOID param) {
  HMODULE self = static_cast<HMODULE>(param);
  // The hook is registered against user32, not this module. Windows stores the
  // procedure relative to hMod and finds that module again by NAME when it
  // calls the hook; during a ViceHook reload two shadow copies both named
  // SimpleCamera.asi are loaded, the lookup picked the wrong one, and the game
  // crashed jumping to garbage (12-09, inside PeekMessageW). user32 is loaded
  // once, at one address, so the procedure address always comes out right.
  g_hook = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, GetModuleHandleW(L"user32.dll"), 0);
  g_kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardProc, GetModuleHandleW(L"user32.dll"), 0);
  if (!g_hook) game::log("input: SetWindowsHookEx failed (%lu)", GetLastError());
  for (int i = 0; i < 256; ++i) { g_llDown[i] = false; g_llPress[i] = 0; g_keySwallowed[i] = false; g_keyPassedHeld[i] = false; }
  g_btnSwallowed = 0;
  g_kbHookOn = g_kbHook != nullptr;
  for (;;) {
    DWORD r = MsgWaitForMultipleObjects(0, nullptr, FALSE, 250, QS_ALLINPUT);
    if (r == WAIT_OBJECT_0) {
      MSG msg;
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
      }
    }
    unsigned long long age = GetTickCount64() - g_heartbeat.load();
    probe::tickFromThread(age);
    // With the probe on, outlive a stalled script loop (that's what it watches).
    // Outlive a stalled script loop while something needs this thread: the
    // probe, or a Full Pause (this thread is what resumes the game).
    if (age > ((probe::enabled.load() || probe::watchdogArmed() || g_fullPause.load()) ? 3600000ull : 3000ull)) break;
  }
  if (g_hook) UnhookWindowsHookEx(g_hook);
  g_kbHookOn = false;
  if (g_kbHook) UnhookWindowsHookEx(g_kbHook);
  g_kbHook = nullptr;
  g_hook = nullptr;
  g_threadRunning = false;
  FreeLibraryAndExitThread(self, 0);
}

void ensureThread() {
  g_heartbeat = GetTickCount64();
  if (g_threadRunning.load()) return;
  HMODULE self = nullptr;
  // Without UNCHANGED_REFCOUNT: the thread owns this reference.
  if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                          reinterpret_cast<LPCSTR>(&MouseProc), &self))
    return;
  g_threadRunning = true;
  HANDLE t = CreateThread(nullptr, 0, HookThread, self, 0, nullptr);
  if (t) {
    CloseHandle(t);
  } else {
    g_threadRunning = false;
    FreeLibrary(self);
  }
}

float axis(SHORT v) {
  float f = float(v) / 32767.f;
  if (f < -1.f) f = -1.f;
  const float dz = 0.18f;
  if (fabsf(f) < dz) return 0.f;
  return (f > 0 ? f - dz : f + dz) / (1.f - dz);
}

bool isPadVk(DWORD k) { return k >= 0xC3 && k <= 0xDA; } // VK_GAMEPAD_*
} // namespace

void init() {
  if (HMODULE vh = GetModuleHandleW(L"ViceHook.dll"))
    g_getPad = reinterpret_cast<GetPadStateFn>(GetProcAddress(vh, "getPadState"));
  if (!g_getPad) {
    HMODULE x = GetModuleHandleW(L"xinput1_4.dll");
    if (!x) x = LoadLibraryW(L"xinput1_4.dll");
    if (x) g_xinput = reinterpret_cast<XInputGetStateFn>(GetProcAddress(x, "XInputGetState"));
  }
  ensureThread();
  hookLarpPad();
  game::log("input: pad via %s, mouse hook thread %s", g_getPad ? "getPadState" : (g_xinput ? "XInput" : "none"),
            g_threadRunning.load() ? "started" : "FAILED");
}

void onKeyboard(DWORD key, WORD, BYTE, BOOL, BOOL, BOOL, BOOL isUp) {
  if (key >= 256 || isPadVk(key)) return; // pad buttons come from the poll
  if (!isUp && !g_down[key]) ++g_presses[key];
  g_down[key] = !isUp;
}

void beginFrame() {
  ensureThread(); // heartbeat; restarts the hook thread after a long pause
  linkReShade();
  // Hand last frame's block requests to the hooks (renewed every frame).
  g_blockFlags = g_blockNext;
  g_blockAt = GetTickCount64();
  g_blockNext = 0;
  // Keys: from the keyboard hook when it runs, else ViceHook's handler. Never
  // both: one press seen a frame apart by each would count twice (a toggle
  // opening and closing again).
  bool fromHook = g_kbHookOn.load();
  for (int i = 0; i < 256; ++i) {
    int hookPresses = g_llPress[i].exchange(0);
    g_pressedNow[i] = fromHook ? hookPresses > 0 : g_presses[i] > 0;
    g_presses[i] = 0;
  }

  // Pad
  g_padPrev = g_pad.buttons;
  g_pad = Pad{};
  VhPad raw{};
  BOOL ok = FALSE;
  if (g_getPad) ok = g_getPad(&raw);
  else if (g_xinput) {
    struct { DWORD packet; VhPad pad; } st{};
    ok = g_xinput(0, &st) == 0;
    raw = st.pad;
  }
  if (ok && foreground()) {
    g_pad.connected = true;
    g_pad.buttons = raw.buttons;
    g_pad.lx = axis(raw.thumbLX);
    g_pad.ly = axis(raw.thumbLY);
    g_pad.rx = axis(raw.thumbRX);
    g_pad.ry = axis(raw.thumbRY);
    g_pad.lt = raw.leftTrigger / 255.f;
    g_pad.rt = raw.rightTrigger / 255.f;
  }

  // Mouse
  g_dx = float(g_mx.exchange(0));
  g_dy = float(g_my.exchange(0));
  g_dw = int(g_wheel.exchange(0));
  if (g_capture.load() && foreground()) {
    HWND fg = GetForegroundWindow();
    RECT rc;
    if (GetClientRect(fg, &rc)) {
      POINT c{(rc.right - rc.left) / 2, (rc.bottom - rc.top) / 2};
      ClientToScreen(fg, &c);
      g_setX = c.x;
      g_setY = c.y;
      SetCursorPos(c.x, c.y);
    }
  }
}

bool keyDown(int vk) {
  if (vk <= 0 || vk >= 256) return false;
  return g_kbHookOn.load() ? (g_llDown[vk].load() && foreground()) : g_down[vk];
}
bool keyPressed(int vk) { return vk > 0 && vk < 256 && g_pressedNow[vk]; }

const Pad &pad() { return g_pad; }
bool padDown(WORD bit) { return (g_pad.buttons & bit) != 0; }
bool padPressed(WORD bit) { return (g_pad.buttons & bit) && !(g_padPrev & bit); }
bool gameInFront() { return foreground(); }

bool mouseHookAlive() { return g_alive.load(); }
bool reshadeOverlayOpen() { return g_overlayOpen.load(); }
void blockGame(unsigned what) { g_blockNext |= what; }

void shutdown() {
  // Under the loader lock (DllMain): only ReShade's own bookkeeping.
  if (g_reshadeLinked && g_reshade) {
    if (auto unev = reinterpret_cast<void (*)(uint32_t, void *)>(GetProcAddress(g_reshade, "ReShadeUnregisterEvent")))
      unev(kReShadeOpenOverlay, reinterpret_cast<void *>(&OnReShadeOverlay));
    if (auto unreg = reinterpret_cast<void (*)(void *)>(GetProcAddress(g_reshade, "ReShadeUnregisterAddon")))
      unreg(g_self);
  }
  g_reshadeLinked = false;
}

void setFullPause(bool active, int key1, int key2) {
  g_pauseKey1 = key1;
  g_pauseKey2 = key2;
  if (active) g_fullPauseReleased = false;
  g_fullPause = active;
}
bool fullPauseReleasedByKey() { return g_fullPauseReleased.exchange(false); }
float mouseDX() { return g_dx; }
float mouseDY() { return g_dy; }
int mouseWheel() { return g_dw / WHEEL_DELTA; }
void setMouseCapture(bool on) {
  if (!on) { g_setX = LONG_MIN; g_setY = LONG_MIN; }
  g_capture = on;
}

} // namespace input
