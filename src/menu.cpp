// Simple Camera - in-game menu (immediate mode), laid out and drawn like the GTA V Simple Camera's NativeMenu
// (Spotlight theme, same page tree; appearance adjustable under Appearance, saved in [UI]).
//
// Each frame the open page's function is called with a Page builder; the
// builder lays the rows out, applies this frame's navigation to the selected
// row, and draws. Pages are plain functions, so lists that change (keyframes,
// effect events, sequences) need no bookkeeping.
//
// Keys: F1 opens/closes (SimpleCamera.ini MenuKey). Up/Down move, Left/Right change, Enter selects,
// Backspace goes back; hold Shift for 10x steps. Pad: RB + D-pad Right opens, D-pad
// moves/changes, A selects, B goes back.
#include "autodrive.h"
#include "menu.h"
#include "phonecam.h"
#include "camera.h"
#include "draw.h"
#include "igcs_bridge.h"
#include "input.h"
#include "sequence.h"
#include "world.h"
#include "vehicleclip.h"
#include "probe.h"
#include "render.h"
#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

namespace menu {

// Appearance (ini [UI]): defaults = the GTA V Simple Camera's (Spotlight theme).
float g_MenuPosX = 0.025f, g_MenuPosY = 0.07f, g_MenuScale = 1.0f;
int g_MenuAccentR = 60, g_MenuAccentG = 200, g_MenuAccentB = 220;
int g_MenuBgR = 17, g_MenuBgG = 19, g_MenuBgB = 24;
int g_MenuTextR = 205, g_MenuTextG = 210, g_MenuTextB = 218;
int g_MenuSelR = 30, g_MenuSelG = 80, g_MenuSelB = 95;
int g_MenuSelTextR = 240, g_MenuSelTextG = 245, g_MenuSelTextB = 250;

namespace {

// ---------------------------------------------------------------------------
//  Theme / layout: the GTA V Simple Camera's look (NativeMenu, Spotlight theme + Simple Camera's tweaks: sans-serif
//  title, no value pill). Metrics are design pixels on a 1920x1080 grid, scaled by g_MenuScale.
// ---------------------------------------------------------------------------
struct Rgba { int r, g, b, a; };
uint32_t C(const Rgba &c) { return draw::rgba(c.r, c.g, c.b, c.a); }
Rgba Dim(int r, int g, int b, float k) { return {int(r * k), int(g * k), int(b * k), 255}; }

struct Theme {
  Rgba titleBg, titleText, subtitleBg, subtitleText, rowBg, rowText, rowSelBg, rowSelText, outline, accent;
  Rgba disabledText, separatorText, descBg, descText, scrollTrack, scrollThumb, checkboxBorder, checkboxFill;
  Rgba footerBg, footerText;
};

Theme MakeTheme() {
  Theme t;
  const Rgba ac{g_MenuAccentR, g_MenuAccentG, g_MenuAccentB, 255};
  const int br = g_MenuBgR, bg = g_MenuBgG, bb = g_MenuBgB;
  const int tr = g_MenuTextR, tg = g_MenuTextG, tb = g_MenuTextB;
  t.accent = t.outline = t.scrollThumb = t.checkboxFill = ac;
  t.titleBg = {br, bg, bb, 245};
  t.subtitleBg = {br, bg, bb, 245};
  t.rowBg = {br, bg, bb, 230};
  t.descBg = {br, bg, bb, 240};
  t.footerBg = {br, bg, bb, 240};
  t.titleText = t.rowText = t.subtitleText = t.descText = {tr, tg, tb, 255};
  t.separatorText = Dim(tr, tg, tb, 0.62f);
  t.disabledText = Dim(tr, tg, tb, 0.50f);
  t.footerText = Dim(tr, tg, tb, 0.78f);
  t.rowSelBg = {g_MenuSelR, g_MenuSelG, g_MenuSelB, 235};
  t.rowSelText = {g_MenuSelTextR, g_MenuSelTextG, g_MenuSelTextB, 255};
  t.scrollTrack = {0, 0, 0, 120};
  t.checkboxBorder = {90, 96, 104, 255};
  return t;
}

// design px (1920x1080 grid) -> screen fractions, scaled
float S() { return g_MenuScale < 0.3f ? 0.3f : g_MenuScale; }
float PX(float px) { return px / 1920.0f * S(); }
float PY(float px) { return px / 1080.0f * S(); }

constexpr float kWidthPx = 432.0f, kRowPx = 38.0f, kTitlePx = 54.0f, kSubtitlePx = 38.0f, kDescMinPx = 44.0f;
constexpr float kScrollbarPx = 6.0f, kFooterPx = 30.0f, kAccentBarPx = 3.0f, kOutlinePx = 1.4f;
constexpr int kMaxRows = 12;
// Text heights (fraction of the window height at scale 1), matched to the GTA fonts' look.
constexpr float kTitleSize = 0.0245f, kSubtitleSize = 0.0160f, kRowSize = 0.0170f, kDescSize = 0.0145f;

// ---------------------------------------------------------------------------
//  Navigation input (with key repeat)
// ---------------------------------------------------------------------------
struct Nav {
  bool up = false, down = false, left = false, right = false, accept = false, back = false;
  bool fast = false;
};

struct Repeat {
  double next = 0;
  bool step(bool held, bool pressed, double now) {
    if (pressed) { next = now + 0.35; return true; }
    if (held && now >= next) { next = now + 0.06; return true; }
    return false;
  }
};

Repeat g_rUp, g_rDown, g_rLeft, g_rRight;
bool g_open = false;
} // namespace
int g_MenuKey = VK_F1; // F8 is Kerosene's clean-recording key under Larp

// The pad combo that opens the menu: RB + D-pad Right, the only controller combo Simple Camera uses (12-14: LB+RB,
// L3+R3 and the others all clashed with the game's own inputs). RB held, then D-pad Right.
int g_PadCombo = 0; // kept for old ini files; unused
int padComboCount() { return 1; }
const char *padComboName(int) { return "RB + D-pad Right"; }
bool padComboPressed() { return input::padDown(0x0200) && input::padPressed(0x0008); }
namespace {
char g_status[160] = {0};
double g_statusUntil = 0;

typedef void (*PageFn)(struct Page &);
struct PageState { PageFn fn; int sel; int scroll; };
std::vector<PageState> g_stack;
PageFn g_pendingPush = nullptr;
bool g_pendingPop = false;

Nav ReadNav() {
  Nav n;
  double now = game::now();
  // No numpad: with NumLock off Numpad 0 is Insert, ViceHook's reload key.
  bool kUp = input::keyDown(VK_UP) || input::padDown(0x0001);
  bool kDown = input::keyDown(VK_DOWN) || input::padDown(0x0002);
  bool kLeft = input::keyDown(VK_LEFT) || input::padDown(0x0004);
  bool kRight = input::keyDown(VK_RIGHT) || input::padDown(0x0008);
  bool pUp = input::keyPressed(VK_UP) || input::padPressed(0x0001);
  bool pDown = input::keyPressed(VK_DOWN) || input::padPressed(0x0002);
  bool pLeft = input::keyPressed(VK_LEFT) || input::padPressed(0x0004);
  bool pRight = input::keyPressed(VK_RIGHT) || input::padPressed(0x0008);
  n.up = g_rUp.step(kUp, pUp, now);
  n.down = g_rDown.step(kDown, pDown, now);
  n.left = g_rLeft.step(kLeft, pLeft, now);
  n.right = g_rRight.step(kRight, pRight, now);
  n.accept = input::keyPressed(VK_RETURN) || input::padPressed(0x1000);
  n.back = input::keyPressed(VK_BACK) || input::padPressed(0x2000);
  n.fast = input::keyDown(VK_SHIFT);
  return n;
}

// ---------------------------------------------------------------------------
//  Page builder
// ---------------------------------------------------------------------------
enum class Kind { Button, Toggle, Value, Submenu, Separator, Label };

struct Row {
  Kind kind = Kind::Button;
  std::string label, value, tip;
  bool on = false; // Toggle
  bool selectable = true;
};

struct Page {
  Nav nav;
  int sel = 0;     // selected selectable-row index (from the stack)
  int index = 0;   // running selectable-row index
  std::vector<Row> rows;
  std::string banner = "SIMPLE CAMERA";
  std::string title; // the subtitle bar
  bool changed = false; // a value changed this frame

  bool isSel() const { return index == sel; }

  bool addRow(Kind kind, const std::string &label, const std::string &value, const char *tip, bool on = false) {
    Row r;
    r.kind = kind;
    r.label = label;
    r.value = value;
    r.tip = tip ? tip : "";
    r.on = on;
    rows.push_back(r);
    bool me = isSel();
    ++index;
    return me;
  }
  // (kept for list pages: a row that opens something)
  bool add(const std::string &label, const std::string &value, const char *tip) {
    return addRow(value == ">>" ? Kind::Submenu : Kind::Button, label, value == ">>" ? ">" : value, tip);
  }

  // A separator row: centred dim text, or a thin line when empty.
  void heading(const char *text) {
    Row r;
    r.kind = Kind::Separator;
    r.label = text ? text : "";
    r.selectable = false;
    rows.push_back(r);
  }

  // A read-only line: caption + value, dimmed.
  void info(const char *label, const std::string &value) {
    Row r;
    r.kind = Kind::Label;
    r.label = label;
    r.value = value;
    r.selectable = false;
    rows.push_back(r);
  }

  // A button; value = a right-hand badge (hotkey, status), "" for none.
  bool action(const char *label, const char *tip = nullptr, const char *value = "") {
    bool me = addRow(Kind::Button, label, value ? value : "", tip);
    return me && nav.accept;
  }

  void submenu(const char *label, PageFn fn, const char *tip = nullptr) {
    bool me = addRow(Kind::Submenu, label, ">", tip);
    if (me && (nav.accept || nav.right)) g_pendingPush = fn;
  }

  bool toggle(const char *label, bool *v, const char *tip = nullptr) {
    bool me = addRow(Kind::Toggle, label, "", tip, *v);
    if (me && (nav.accept || nav.left || nav.right)) {
      *v = !*v;
      rows.back().on = *v;
      changed = true;
      return true;
    }
    return false;
  }

  bool slider(const char *label, float *v, float lo, float hi, float step, const char *fmt,
              const char *tip = nullptr) {
    char buf[48];
    snprintf(buf, sizeof(buf), fmt, *v);
    bool me = addRow(Kind::Value, label, buf, tip);
    if (!me) return false;
    float st = step * (nav.fast ? 10.0f : 1.0f);
    float old = *v;
    if (nav.left) *v = std::max(lo, *v - st);
    if (nav.right) *v = std::min(hi, *v + st);
    if (*v != old) {
      snprintf(buf, sizeof(buf), fmt, *v);
      rows.back().value = buf;
      changed = true;
      return true;
    }
    return false;
  }

  bool islider(const char *label, int *v, int lo, int hi, int step, const char *fmt,
               const char *tip = nullptr) {
    char buf[48];
    snprintf(buf, sizeof(buf), fmt, *v);
    bool me = addRow(Kind::Value, label, buf, tip);
    if (!me) return false;
    int st = step * (nav.fast ? 10 : 1);
    int old = *v;
    if (nav.left) *v = *v - st < lo ? hi : *v - st;   // wrap (hours, minutes)
    if (nav.right) *v = *v + st > hi ? lo : *v + st;
    if (*v != old) {
      snprintf(buf, sizeof(buf), fmt, *v);
      rows.back().value = buf;
      changed = true;
      return true;
    }
    return false;
  }

  bool list(const char *label, int *v, const char *const *names, int n, const char *tip = nullptr) {
    int cur = (*v >= 0 && *v < n) ? *v : 0;
    bool me = addRow(Kind::Value, label, names[cur], tip);
    if (!me) return false;
    int old = *v;
    if (nav.left) *v = (cur + n - 1) % n;
    if (nav.right || nav.accept) *v = (cur + 1) % n;
    if (*v != old) {
      rows.back().value = names[*v];
      changed = true;
      return true;
    }
    return false;
  }
};

// ---------------------------------------------------------------------------
//  Drawing (NativeMenu::draw, on our draw layer)
// ---------------------------------------------------------------------------
void Outline(float x, float y, float w, float h, uint32_t c, float px) {
  const float tx = PX(px), ty = PY(px);
  draw::rect(x, y, w, ty, c);
  draw::rect(x, y + h - ty, w, ty, c);
  draw::rect(x, y, tx, h, c);
  draw::rect(x + w - tx, y, tx, h, c);
}

std::vector<std::string> Wrap(const std::string &text, float size, float maxW) {
  std::vector<std::string> lines;
  std::string line, word;
  auto flushWord = [&] {
    if (word.empty()) return;
    std::string tryLine = line.empty() ? word : line + " " + word;
    if (!line.empty() && draw::textWidth(tryLine.c_str(), size) > maxW) {
      lines.push_back(line);
      line = word;
    } else {
      line = tryLine;
    }
    word.clear();
  };
  for (char ch : text) {
    if (ch == ' ') flushWord();
    else word += ch;
  }
  flushWord();
  if (!line.empty()) lines.push_back(line);
  return lines;
}

std::string g_footer;

void DrawPage(Page &p, PageState &st) {
  const Theme th = MakeTheme();
  const float s = S();
  const int total = (int)p.rows.size();

  // the selection as a row index, and the window of rows shown
  int selRow = -1;
  for (int i = 0, k = 0; i < total; ++i) {
    if (!p.rows[i].selectable) continue;
    if (k == st.sel) { selRow = i; break; }
    ++k;
  }
  if (selRow >= 0) {
    if (selRow < st.scroll) st.scroll = selRow;
    if (selRow >= st.scroll + kMaxRows) st.scroll = selRow - kMaxRows + 1;
    // pull a separator into view with the first row under it
    if (st.scroll > 0 && selRow == st.scroll && !p.rows[st.scroll - 1].selectable) --st.scroll;
  }
  if (st.scroll > std::max(0, total - kMaxRows)) st.scroll = std::max(0, total - kMaxRows);
  const int shown = std::min(kMaxRows, total - st.scroll);

  const float x = g_MenuPosX, w = PX(kWidthPx);
  const float padX = PX(12.0f);
  const float leftEdge = x + padX, rightEdge = x + w - padX;
  float y = g_MenuPosY;

  // title banner
  const float titleH = PY(kTitlePx);
  draw::rect(x, y, w, titleH, C(th.titleBg));
  draw::text(p.banner.c_str(), x + w * 0.5f, y + titleH * 0.5f, kTitleSize * s, C(th.titleText), 1);
  y += titleH;

  // subtitle bar + "x / y" counter
  const float subH = PY(kSubtitlePx);
  draw::rect(x, y, w, subH, C(th.subtitleBg));
  draw::text(p.title.c_str(), leftEdge, y + subH * 0.5f, kSubtitleSize * s, C(th.subtitleText), 0);
  char counter[32];
  snprintf(counter, sizeof(counter), "%d / %d", p.index ? st.sel + 1 : 0, p.index);
  draw::text(counter, rightEdge, y + subH * 0.5f, kSubtitleSize * s, C(th.subtitleText), 2);
  y += subH;

  // rows
  const float rowH = PY(kRowPx);
  const bool scrollbar = total > kMaxRows;
  const float sbW = scrollbar ? PX(kScrollbarPx) : 0.0f;
  const float valueRight = rightEdge - sbW - PX(2.0f);
  const float listTop = y;
  for (int i = 0; i < shown; ++i) {
    const int ri = st.scroll + i;
    const Row &r = p.rows[ri];
    const bool sel = ri == selRow;
    const float cy = y + rowH * 0.5f;
    draw::rect(x, y, w, rowH, C(sel ? th.rowSelBg : th.rowBg));
    if (r.kind == Kind::Separator) {
      if (!r.label.empty())
        draw::text(r.label.c_str(), x + w * 0.5f, cy, kRowSize * 0.9f * s, C(th.separatorText), 1);
      else
        draw::rect(leftEdge, cy, w - 2 * padX, PY(1.0f), C(th.separatorText));
      y += rowH;
      continue;
    }
    if (sel) {
      Outline(x, y, w, rowH, C(th.outline), kOutlinePx);
      draw::rect(x, y, PX(kAccentBarPx), rowH, C(th.accent));
    }
    const uint32_t fg = r.kind == Kind::Label ? C(th.separatorText) : C(sel ? th.rowSelText : th.rowText);
    draw::text(r.label.c_str(), leftEdge, cy, kRowSize * s, fg, 0);

    if (r.kind == Kind::Toggle) {
      const float box = kRowPx * 0.46f;
      const float bw = PX(box), bh = PY(box);
      const float bx = valueRight - bw, by = y + (rowH - bh) * 0.5f;
      draw::rect(bx, by, bw, bh, C(th.checkboxBorder));
      draw::rect(bx + PX(2), by + PY(2), bw - 2 * PX(2), bh - 2 * PY(2),
                 C(r.on ? th.checkboxFill : (sel ? th.rowSelBg : th.rowBg)));
    } else if (!r.value.empty()) {
      std::string v = (r.kind == Kind::Value && sel) ? "< " + r.value + " >" : r.value;
      draw::text(v.c_str(), valueRight, cy, kRowSize * s, fg, 2);
    }
    y += rowH;
  }

  // scrollbar
  if (scrollbar) {
    const float listH = rowH * kMaxRows;
    const float sbX = x + w - sbW;
    draw::rect(sbX, listTop, sbW, listH, C(th.scrollTrack));
    const float thumbH = listH * float(kMaxRows) / float(total);
    const float maxOff = float(total - kMaxRows);
    const float t = maxOff > 0 ? float(st.scroll) / maxOff : 0.0f;
    draw::rect(sbX, listTop + t * (listH - thumbH), sbW, thumbH, C(th.scrollThumb));
  }

  // description panel: the selected row's help, or a fresh status message
  float bottom = y;
  std::string desc = selRow >= 0 ? p.rows[selRow].tip : std::string();
  if (g_status[0] && game::now() < g_statusUntil) desc = g_status;
  if (!desc.empty()) {
    const float size = kDescSize * s;
    std::vector<std::string> lines = Wrap(desc, size, rightEdge - leftEdge);
    const float lineH = size * 1.45f, padY = PY(9.0f);
    float dH = 2 * padY + lineH * float(std::max<size_t>(1, lines.size()));
    if (dH < PY(kDescMinPx)) dH = PY(kDescMinPx);
    const float dy = y + PY(4.0f);
    draw::rect(x, dy, w, dH, C(th.descBg));
    float ly = dy + padY + lineH * 0.5f;
    for (const std::string &l : lines) {
      draw::text(l.c_str(), leftEdge, ly, size, C(th.descText), 0);
      ly += lineH;
    }
    bottom = dy + dH;
  }

  // footer: the active mode
  if (!g_footer.empty()) {
    const float fy = bottom + PY(4.0f), fH = PY(kFooterPx);
    draw::rect(x, fy, w, fH, C(th.footerBg));
    draw::text(g_footer.c_str(), leftEdge, fy + fH * 0.5f, kSubtitleSize * 0.92f * s, C(th.footerText), 0);
  }
}

// ---------------------------------------------------------------------------
//  Helpers for pages
// ---------------------------------------------------------------------------
std::string Fmt(const char *fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  return buf;
}

void EnterFreeCamera() {
  if (Sequence_IsInMode()) Sequence_ExitMode();
  if (g_FreeCamActive) DestroyFreeCamera();
  g_CameraMode = 0;
  InitFreeCamera();
  if (!g_FreeCamActive) g_CameraMode = -1;
}

void EnterSequence() {
  // Sequence mode reuses the free camera (and its current shot) if it's up.
  g_CameraMode = 1;
  Sequence_EnterMode();
  if (!g_FreeCamActive) { Sequence_ExitMode(); g_CameraMode = -1; }
}

void ExitCameras() {
  if (Sequence_IsInMode()) Sequence_ExitMode();
  if (g_FreeCamActive) DestroyFreeCamera();
  g_CameraMode = -1;
}

// ---------------------------------------------------------------------------
//  Pages: the GTA V Simple Camera's menu tree. The root switches the camera mode and shows that mode's rows;
//  leaf pages hold the settings. Sequence pages wear the "CAMERA SEQUENCE" banner.
// ---------------------------------------------------------------------------
void PageRoot(Page &p);
void PageMovement(Page &p);
void PageDrone(Page &p);
void PageFollow(Page &p);
void PageLens(Page &p);
void PageEffects(Page &p);
void PageMisc(Page &p);
void PageWorld(Page &p);
void PageTime(Page &p);
void PageAutoDrive(Page &p);
void PagePhone(Page &p);

void PageAppearance(Page &p);
void PageApLayout(Page &p);
void PageApColors(Page &p);
void PageApMarkers(Page &p);
void PagePoses(Page &p);
void PageKeyframe(Page &p);
void PageEvents(Page &p);
void PageEvent(Page &p);
void PagePlayback(Page &p);
void PageSeqFollow(Page &p);
void PageMoveAll(Page &p);
void PageVehicles(Page &p);
void PageVehicle(Page &p);
void PageSequences(Page &p);
void PageRender(Page &p);

int g_editPose = -1;
int g_editEvent = -1;
int g_editClip = -1;
const char *const kSeqBanner = "CAMERA SEQUENCE";

const char *KeyName(int vk) {
  static char buf[8][16];
  static int slot = 0;
  char *b = buf[slot++ & 7];
  if (vk >= VK_F1 && vk <= VK_F24) snprintf(b, 16, "F%d", vk - VK_F1 + 1);
  else if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) snprintf(b, 16, "%c", vk);
  else snprintf(b, 16, "0x%02X", vk);
  return b;
}

int CurrentMode() {
  if (Sequence_IsInMode()) return 2;
  if (g_FreeCamActive) return 1;
  return 0;
}
const char *ModeName(int m) { return m == 1 ? "Free Camera" : m == 2 ? "Camera Sequence" : "Off"; }

void ApplyMode(int m) {
  if (m == 1) EnterFreeCamera();
  else if (m == 2) EnterSequence();
  else ExitCameras();
  setStatus("%s", m == 0 ? "Camera off" : ModeName(m));
}

// ---- root ------------------------------------------------------------------
void PageRoot(Page &p) {
  const int mode = CurrentMode();
  p.title = ModeName(mode);
  static const char *modes[] = {"Off", "Free Camera", "Camera Sequence"};
  int m = mode;
  if (p.list("Camera Mode", &m, modes, 3, "Switch the active camera mode.")) ApplyMode(m);

  if (mode == 1) {
    p.heading("");
    p.submenu("Movement", PageMovement, "Speed, sensitivity, locks, drone and follow.");
    p.submenu("Lens", PageLens, "Field of view and roll.");
    p.submenu("Camera Effects", PageEffects, "Procedural handheld shake.");
    p.submenu("Misc", PageMisc, "Player linkage and quick actions.");
    p.submenu("Phone Camera", PagePhone, "Use your phone as a handheld camera (Chrome + AR) and record takes.");
      p.submenu("World & Scene", PageWorld, "Time, weather, auto drive, HUD, player visibility.");
    p.submenu("Appearance", PageAppearance, "Menu position, size and colours.");
    p.heading("");
    if (p.action("Save Settings", "Writes SimpleCamera.ini next to the .asi.")) {
      settings::save();
      setStatus("Settings saved");
    }
  } else if (mode == 2) {
    CameraSequence *s = Sequence_Active();
    const float dur = Sequence_TotalDuration();
    p.heading("");
    if (p.action("Capture Pose", "Adds a keyframe from the camera at the playhead (or 2 s after the last one).",
                 KeyName(g_SeqHotkeyAdd)))
      setStatus("Keyframe %d added", Sequence_CapturePoseAtCurrentTime());
    if (p.action(Sequence_IsPlaying() ? "Pause" : "Play", "Play / pause the sequence.", KeyName(g_SeqHotkeyPlay)))
      Sequence_TogglePlay();
    if (p.action("Stop", "Stop and go back to the start.", KeyName(g_SeqHotkeyStop))) {
      Sequence_Stop();
      setStatus("Stopped");
    }
    float t = Sequence_CurrentTime();
    if (p.slider("Scrub Time (s)", &t, 0.0f, std::max(dur, 0.1f), 0.05f, "%.2f",
                 "Move the playhead (Shift = 0.5 s steps)."))
      Sequence_SetCurrentTime(t);
    const int n = s ? (int)s->poses.size() : 0;
    if (n > 0) {
      static int s_kf = 1;
      if (s_kf > n) s_kf = n;
      if (p.islider("Go to Keyframe", &s_kf, 1, n, 1, "%d", "Jump the playhead to a keyframe."))
        Sequence_SetCurrentTime(s->poses[s_kf - 1].t);
    }
    p.heading("");
    p.submenu("Pose Keyframes", PagePoses, "Add, edit, re-time and move the camera keyframes.");
    p.submenu("Effect Events", PageEvents, "Shake changes that fire (or ramp) at set times.");
    p.submenu("Playback Settings", PagePlayback, "Loop, speed, close loop, markers.");
    p.submenu("Entity Lock (Follow)", PageSeqFollow, "Anchor the camera path to a moving ped or vehicle.");
    p.submenu("Vehicle Clip", PageVehicles, "Record cars you drive and replay them on this timeline.");
    p.submenu("Phone Camera", PagePhone, "Use your phone as a handheld camera (Chrome + AR); takes become sequences.");
      p.submenu("Sequences", PageSequences, "New, save, switch, delete.");
    p.submenu("Render to Images", PageRender, "Play the sequence in slow motion and save every frame through ReShade.");
    p.submenu("World & Scene", PageWorld, "Time, weather, auto drive, HUD, player visibility.");
    p.submenu("Appearance", PageAppearance, "Menu position, size and colours.");
  } else {
    p.heading("");
    p.submenu("World & Scene", PageWorld, "Time, weather, auto drive, HUD, player visibility.");
    p.submenu("Appearance", PageAppearance, "Menu position, size and colours.");
  }
}

// ---- free camera -------------------------------------------------------------
void PageMovement(Page &p) {
  p.title = "Movement";
  p.slider("Camera Speed", &g_CamSpeed, 0.1f, 20.0f, 0.1f, "%.1f", "Fly speed. The mouse wheel changes it while flying.");
  p.slider("Look Sensitivity", &g_CamSensitivity, 0.1f, 5.0f, 0.1f, "%.1f");
  p.toggle("Invert Mouse Y", &g_InvertMouseY);
  p.slider("Zoom Speed", &g_ZoomSpeed, 0.1f, 5.0f, 0.1f, "%.1f", "+/- (or D-pad up/down) while flying.");
  p.slider("Roll Speed", &g_RollSpeed, 0.1f, 5.0f, 0.1f, "%.1f", "Q / E (pad LB / RB).");
  p.toggle("Lock Altitude", &g_LockHeight, "Move only horizontally (WASD keeps the altitude).");
  p.toggle("Acrobatic Rotation", &g_RotationEngine, "Quaternion rotation: loops and barrel rolls through the zenith.");
  p.submenu("Drone Settings", PageDrone, "Momentum: the camera accelerates, drifts and banks into turns.");
  p.submenu("Follow Target", PageFollow, "Ride along with the player or the player's vehicle.");
}

void PageDrone(Page &p) {
  p.title = "Drone Settings";
  p.toggle("Drone Mode", &g_DroneMode, "Momentum: the camera accelerates, drifts and banks into turns.");
  p.slider("Drag", &g_DroneDrag, 0.1f, 15.0f, 0.1f, "%.1f");
  p.slider("Acceleration", &g_DroneAcceleration, 1.0f, 60.0f, 0.5f, "%.1f");
  p.slider("Gravity", &g_DroneGravity, 0.0f, 20.0f, 0.5f, "%.1f");
  p.slider("Banking", &g_DroneBanking, 0.0f, 60.0f, 1.0f, "%.0f");
  p.slider("Rotation Smoothing", &g_DroneRotSmoothing, 0.5f, 30.0f, 0.5f, "%.1f", "Higher = snappier.");
  p.slider("FOV Smoothing", &g_DroneFovSmoothing, 0.0f, 20.0f, 0.5f, "%.1f");
}

void PageFollow(Page &p) {
  p.title = "Follow Target";
  static const char *modes[] = {"None", "Player", "Player's Vehicle"};
  p.list("Follow Mode", &g_FollowMode, modes, 3,
         "The camera moves with this target. Keyframes captured while following ride along with it.");
  p.toggle("Rigid Mode", &g_FollowRigidMode, "Bolted on: the camera also orbits and turns with the target, like a hood cam.");
  Entity t = FollowTarget();
  p.info("Target", g_FollowMode == 0 ? "-" : (game::exists(t) ? "found" : "none"));
}

void PageLens(Page &p) {
  p.title = "Lens";
  p.slider("Field of View", &g_CamFOV, 5.0f, 130.0f, 1.0f, "%.0f", "+/- (or D-pad up/down) while flying.");
  p.slider("Lens Roll", &g_CamRoll, -180.0f, 180.0f, 1.0f, "%.0f", "Q / E while flying.");
}

void PageEffects(Page &p) {
  p.title = "Camera Effects";
  p.toggle("Enabled", &g_ShakeEnabled);
  static const char *presets[] = {"Off", "Subtle", "Handheld", "Vehicle", "Earthquake", "Custom"};
  int pr = g_ShakePreset;
  if (p.list("Preset", &pr, presets, 6)) {
    if (pr <= 4) {
      ApplyShakePreset(pr);
      if (pr > 0) g_ShakeEnabled = true;
    } else {
      g_ShakePreset = 5;
    }
  }
  bool custom = false;
  custom |= p.slider("Base Amplitude", &g_ShakeAmp, 0.0f, 3.0f, 0.05f, "%.2f");
  custom |= p.slider("Base Frequency (Hz)", &g_ShakeFreq, 0.1f, 20.0f, 0.1f, "%.1f");
  custom |= p.slider("Speed -> Amplitude", &g_ShakeSpeedAmpCoupling, 0.0f, 2.0f, 0.05f, "%.2f");
  custom |= p.slider("Speed -> Frequency", &g_ShakeSpeedFreqCoupling, 0.0f, 2.0f, 0.05f, "%.2f");
  custom |= p.slider("Rotation Weight", &g_ShakeRotWeight, 0.0f, 2.0f, 0.05f, "%.2f");
  custom |= p.slider("Position Weight", &g_ShakePosWeight, 0.0f, 2.0f, 0.05f, "%.2f");
  if (custom) g_ShakePreset = 5;
  p.toggle("Stop When Still", &g_ShakeStopWhenStill, "Fade the shake out while the camera isn't moving.");
  if (p.action("Randomize Pattern")) RandomizeShakePattern();
}

void PageMisc(Page &p) {
  p.title = "Misc";
  p.toggle("Save Position on Exit", &g_RememberCamPosition, "Reopen the free camera where you left it.");
  p.toggle("Lock Camera Position", &g_LockCamera, "Freeze the camera where it is (input ignored).");
  p.toggle("Allow Player to Move", &g_EnablePlayerMovement, "Let the game keep keyboard input and the player move.");
  if (p.action("Snap Camera to Player")) SnapCameraToPlayer();
  if (p.action("Level Horizon (reset roll)")) LevelCameraHorizon();
  if (p.action("Move Player to Camera", "Teleport your character to the camera.")) MovePlayerToCamera();
  p.heading("Controller");
  p.info("Open Menu (pad)", padComboName());
  p.heading("IGCS");
  p.info("IGCS Connector", IGCS_IsConnected() ? (IGCS_IsSessionActive() ? "session active" : "connected") : "not found");
  static const char *igcsWorld[] = {"Freeze World", "Slow to 1%", "Leave As Is"};
  p.list("IGCS Session World", &g_IgcsSessionWorld, igcsWorld, 3,
         "What the world does during an IGCS screenshot / DOF session. Freeze stops it completely; the camera stays live.");
  p.heading("Overlay");
  p.toggle("Camera HUD Line", &g_ShowCamHud, "Status line at the bottom while flying (overlay; not captured).");
  p.info("Mouse", input::mouseHookAlive() ? "low-level hook" : "gameplay camera fallback");
  p.heading("Debug");
  bool pr = probe::enabled.load();
  if (p.toggle("Log World-Speed State", &pr,
               "Writes the game's time-scale entries, flags and frame time to SimpleCamera.log twice a second.")) {
    probe::enabled = pr;
    game::log("probe: %s", pr ? "on" : "off");
  }
}

// ---- world -------------------------------------------------------------------
void PageWorld(Page &p) {
  p.title = "World & Scene";
  p.submenu("Time & Weather", PageTime, "Clock, time-lapse, weather, freeze and slow motion.");
  p.submenu("Auto Drive", PageAutoDrive, "The AI drives your vehicle (to the waypoint or anywhere) while you film.");
  static const char *hudModes[] = {"Off", "While Camera Up", "Always"};
  p.list("Hide Game HUD", &g_HideGameHud, hudModes, 3,
         "Hide the game's HUD (minimap, prompts, notifications). Renders always hide it.");
  p.toggle("Hide Player Character", &g_HidePlayer, "Hide your character while a camera is active.");
  p.toggle("Stream Around Camera", &g_StreamAroundCamera, "Load the world (LODs, textures) around the camera instead of the player.");
  p.toggle("Show Info Overlay", &g_ShowInfoOverlay, "Position, rotation, FOV, time and weather, top right (overlay; not captured).");
  p.heading("");
  if (p.action("Save Settings to INI", "Writes SimpleCamera.ini next to the .asi.")) {
    settings::save();
    setStatus("Settings saved");
  }
  if (p.action("Reload Settings")) {
    settings::load();
    setStatus("Settings reloaded");
  }
  static double s_armReset = 0;
  bool armed = game::now() < s_armReset;
  if (p.action(armed ? "Reset to Defaults (press again)" : "Reset to Defaults",
               "Every setting back to its built-in value (Save Settings to keep it).")) {
    if (armed) {
      settings::resetDefaults();
      s_armReset = 0;
      setStatus("Settings reset to defaults");
    } else {
      s_armReset = game::now() + 3.0;
    }
  }
}

void PageTime(Page &p) {
  p.title = "Time & Weather";
  if (p.toggle("Pause Time of Day", &g_TimePaused, "Freeze the clock at the time below.") && g_TimePaused) {
    g_TimeHour = CLOCK::GET_CLOCK_HOURS();
    g_TimeMinute = CLOCK::GET_CLOCK_MINUTES();
  }
  bool timeChanged = false;
  timeChanged |= p.islider("Hour", &g_TimeHour, 0, 23, 1, "%02d");
  timeChanged |= p.islider("Minute", &g_TimeMinute, 0, 59, 1, "%02d");
  if (timeChanged) CLOCK::SET_CLOCK_TIME(g_TimeHour, g_TimeMinute, 0, FALSE);
  static const char *lapse[] = {"Off", "Slow", "Medium", "Fast"};
  p.list("Time-lapse Speed", &g_TimelapseMode, lapse, 4, "Runs the clock fast: one game minute every 100 / 25 / 5 ms.");
  p.info("Game Clock", Fmt("%02d:%02d", CLOCK::GET_CLOCK_HOURS(), CLOCK::GET_CLOCK_MINUTES()));
  p.heading("Weather");
  static const char *modes[] = {"Game Decides", "Set Weather", "Blend Two (EXP)"};
  if (p.list("Weather Mode", &g_WeatherMode, modes, 3,
             "Set Weather forces one weather and stops the weather cycle. Game Decides hands it back."))
    world::applyWeather();
  static std::vector<const char *> names;
  if (names.empty())
    for (int i = 0; i < world::weatherCount(); ++i) names.push_back(_strdup(world::weatherLabel(i)));
  if (p.list("Primary Weather", &g_Weather1Index, names.data(), (int)names.size()) && g_WeatherMode != 0)
    world::applyWeather();
  if (g_WeatherMode == 2) {
    p.list("Secondary Weather", &g_Weather2Index, names.data(), (int)names.size());
    p.slider("Weather Blend", &g_WeatherBlend, 0.0f, 1.0f, 0.05f, "%.2f",
             "0 = all primary, 1 = all secondary. EXP: SET_CURR_WEATHER_STATE is unverified.");
  }
  uint32_t prev = MISC::GET_PREV_WEATHER_TYPE_HASH_NAME(), next = MISC::GET_NEXT_WEATHER_TYPE_HASH_NAME();
  const char *pn = world::weatherNameOf(prev), *nn = world::weatherNameOf(next);
  p.info("Game Weather", prev == next ? Fmt("%s", pn ? pn : Fmt("0x%08X", prev).c_str())
                                       : Fmt("%s -> %s", pn ? pn : Fmt("0x%08X", prev).c_str(),
                                             nn ? nn : Fmt("0x%08X", next).c_str()));
  p.heading("World Speed");
  p.toggle("Freeze World", &g_FreezeWorld,
           "Freeze the world (method below). F toggles it while a camera is up (SimpleCamera.ini FreezeKey).");
  static const char *methods[] = {"Time Scale 0 (camera flies)", "Full Pause (camera holds)"};
  p.list("Freeze Method", &g_FreezeMethod, methods, 2,
         "Time Scale 0: the camera keeps flying; some things still crawl. Full Pause: the game's own pause: everything "
         "stops, but so do all scripts, so the camera holds its shot. F or the menu key resumes.");
  p.slider("Slow Motion", &g_WorldTimeScale, 0.05f, 1.0f, 0.05f, "%.2fx",
           "World speed; the camera keeps flying at full speed. Freeze World overrides it.");
}

void PageAutoDrive(Page &p) {
  p.title = "Auto Drive";
  bool on = autodrive::g_Enabled;
  if (p.toggle("Enabled", &on, "The AI drives your current vehicle, so the camera can film it."))
    on ? void(autodrive::g_Enabled = true) : autodrive::stop();
  static const char *dests[] = {"Go To Waypoint", "Drive Anywhere"};
  p.list("Destination", &autodrive::g_Mode, dests, 2, "Drive to your map waypoint, or wander the roads.");
  p.slider("Speed (m/s)", &autodrive::g_Speed, 1.0f, 60.0f, 1.0f, "%.0f", "Target speed for the AI.");
  p.info("Status", autodrive::g_Enabled ? autodrive::status() : "Off");
}

// ---- keeping the D-pad, A, B and the arrow keys from the game while the menu is open ---------------------------
// The runner reads the pad itself (Vodka: GameInput over SDL / HID / XInput), so the XInputGetState patch in
// input.cpp never sees it (12-14: never called under Vodka). The game's own control layer is: every frame the menu
// is open, PAD::DISABLE_CONTROL_ACTION(type, joaat(name), TRUE) for the actions the D-pad and arrows drive (names
// from the game's data, data.rpf; unknown hashes are ignored by the game). Types 0 (player) and 2 (frontend).
uint32_t joaat(const char *s) {
  uint32_t h = 0;
  for (; *s; ++s) {
    h += uint8_t(tolower(uint8_t(*s)));
    h += h << 10;
    h ^= h >> 6;
  }
  h += h << 3;
  h ^= h >> 11;
  h += h << 15;
  return h;
}
void blockMenuNavInGame() {
  static const char *const kActions[] = {
      "INPUT_PHONE", "INPUT_CELLPHONE_UP", "INPUT_SELECT_RADAR_MODE", "INPUT_REVEAL_HUD", "INPUT_HINTS",
      "INPUT_HINTS_AND_PROMPT_PICKER", "INPUT_OPEN_WHEEL_MENU", "INPUT_SELECT_NEXT_WHEEL",
      "INPUT_HUD_QUICK_SELECT_NEXT_ITEM", "INPUT_HUD_QUICK_SELECT_PREV_ITEM", "INPUT_HUD_QUICK_SELECT_NEXT_WHEEL",
      "INPUT_HUD_QUICK_SELECT_AUDIO_SELECTION_NEXT", "INPUT_HUD_QUICK_SELECT_AUDIO_SELECTION_PREV",
      "INPUT_HUD_QUICK_SELECT_AUDIO_TRACK_REVERSE", "INPUT_HUD_QUICK_SELECT_AUDIO_TRACK_SKIP",
      "INPUT_HUD_QUICK_SELECT_AUDIO_VOLUME_CYCLE", "INPUT_HUD_QUICK_SELECT_QUICK_USE_PRIMARY",
      "INPUT_HUD_QUICK_SELECT_QUICK_USE_SECONDARY", "INPUT_HUD_QUICK_SELECT_QUICK_USE_RDOWN",
      "INPUT_HUD_QUICK_SELECT_QUICK_USE_RRIGHT", "INPUT_HUD_QUICK_SELECT_TOGGLE_STATS_ALT",
      "INPUT_VEH_OPEN_VEHICLE_MENU", "INPUT_SWITCH_CHARACTER", "INPUT_SHOW_SWITCH_CHARACTER", "INPUT_FEED_INTERACT",
      "INPUT_FRONTEND_NAV_UP", "INPUT_FRONTEND_NAV_DOWN", "INPUT_FRONTEND_NAV_LEFT", "INPUT_FRONTEND_NAV_RIGHT",
      "INPUT_GAME_MENU_UP", "INPUT_GAME_MENU_DOWN", "INPUT_GAME_MENU_LEFT", "INPUT_GAME_MENU_RIGHT",
      "INPUT_MAP_MENU_LEFT", "INPUT_MAP_MENU_RIGHT", "INPUT_NAV_DIRECTION_NEXT", "INPUT_NAV_DIRECTION_PREVIOUS",
      // A (the menu's select) and B (its back), 12-14
      "INPUT_JUMP", "INPUT_SPRINT", "INPUT_CONTEXT_A", "INPUT_INTERACT_LOCKON_A", "INPUT_FRONTEND_ACCEPT",
      "INPUT_GAME_MENU_ACCEPT", "INPUT_DUCK", "INPUT_MELEE_ATTACK", "INPUT_CONTEXT_B", "INPUT_FRONTEND_CANCEL",
      "INPUT_GAME_MENU_CANCEL",
  };
  static uint32_t hashes[sizeof(kActions) / sizeof(kActions[0])] = {};
  static bool made = false, logged = false;
  if (!made) {
    for (size_t i = 0; i < sizeof(kActions) / sizeof(kActions[0]); ++i) hashes[i] = joaat(kActions[i]);
    made = true;
  }
  for (uint32_t h : hashes)
    for (int type : {0, 2}) vh::invoke<void>(0xF863094301664992ull, type, int(h), 1); // PAD::DISABLE_CONTROL_ACTION
  if (!logged) {
    logged = true;
    game::log("menu: keeping %d D-pad / arrow / A / B actions from the game while open (DISABLE_CONTROL_ACTION, types 0+2)",
              int(sizeof(hashes) / sizeof(hashes[0])));
  }
}

// ---- phone camera --------------------------------------------------------------
void PagePhone(Page &p) {
  p.title = "Phone Camera";
  p.toggle("Enabled", &phone::g_Enabled, "Serve the phone page on this PC (localhost only unless Wi-Fi is allowed).");
  p.info("Status", phone::status());
  p.info("PC (once per cable)", Fmt("adb reverse tcp:%d tcp:%d", phone::g_Port, phone::g_Port));
  p.info("Phone (Chrome)", Fmt("localhost:%d", phone::g_Port));
  p.heading("Shot");
  if (p.action(phone::recording() ? "Stop Recording" : "Record Take",
               "Records the phone's motion as a new sequence (Phone take N), ready to play and render."))
    phone::toggleRecord();
  if (p.action("Recenter", "The camera keeps its view; the way the phone points now becomes straight ahead."))
    phone::recalibrate();
  static const char *moves[] = {"Phone (walk around)", "Rotation Only (WASD / pad move)"};
  p.list("Movement", &phone::g_MoveMode, moves, 2,
         "Phone: walking with the phone moves the camera. Rotation Only: the phone just aims; move with WASD or the pad "
         "(for sitting at the desk, or when AR tracking is poor). The phone's Walk / Aim button switches it too.");
  p.slider("Movement Scale", &phone::g_Scale, 0.1f, 50.0f, 0.1f, "%.1fx",
           "In-game metres per metre you move the phone (the phone's Scale buttons set it too).");
  p.slider("Smoothing", &phone::g_Smoothing, 0.0f, 0.5f, 0.01f, "%.2f s", "Softens hand jitter. 0 = raw phone motion.");
  p.toggle("Level Horizon", &phone::g_LockRoll, "Ignore the phone's roll: the horizon stays level.");
  p.toggle("Zoom From Phone", &phone::g_UsePhoneFov, "The phone's FOV slider sets the field of view.");
  p.heading("Setup");
  static const char *turns[] = {"None", "+90", "180", "-90"};
  p.list("Roll Correction", &phone::g_RollTurn, turns, 4,
         "Only if the picture comes out rotated: turns the phone's roll by this much.");
  p.slider("Record Rate", &phone::g_RecordRate, 5.0f, 60.0f, 5.0f, "%.0f / s", "Keyframes per second in a recorded take.");
  p.slider("Stream Buffer", &phone::g_Latency, 0.0f, 150.0f, 5.0f, "%.0f ms",
           "Minimum hold-back of the phone's stream. It grows by itself on a shaky connection (up to 250 ms); "
           "lower = less lag on a good one.");
  p.toggle("Allow Wi-Fi Connections", &phone::g_Network,
           "Also accept the phone over the local network (Chrome flag route instead of adb). Windows may ask about the firewall.");
  p.heading("");
  if (p.action("Save Settings", "Writes SimpleCamera.ini ([Phone]).")) {
    settings::save();
    setStatus("Settings saved");
  }
}

// ---- appearance --------------------------------------------------------------
void PageAppearance(Page &p) {
  p.title = "Appearance";
  p.submenu("Menu Layout", PageApLayout, "Where the menu sits and how big it is.");
  p.submenu("Menu Colours", PageApColors, "Accent, panel, text and selected-row colours.");
  p.submenu("Sequence Markers", PageApMarkers, "Keyframe markers and the path line.");
  p.heading("");
  if (p.action("Save Appearance to INI", "Writes SimpleCamera.ini ([UI]).")) {
    settings::save();
    setStatus("Appearance saved");
  }
}

void PageApLayout(Page &p) {
  p.title = "Menu Layout";
  p.slider("Menu Position X", &g_MenuPosX, 0.0f, 0.8f, 0.005f, "%.3f");
  p.slider("Menu Position Y", &g_MenuPosY, 0.0f, 0.6f, 0.005f, "%.3f");
  p.slider("Menu Scale", &g_MenuScale, 0.5f, 2.0f, 0.05f, "%.2f");
}

void PageApColors(Page &p) {
  p.title = "Menu Colours";
  auto rgb = [&](const char *head, const char *name, int *r, int *g, int *b) {
    p.heading(head);
    p.islider(Fmt("%s Red", name).c_str(), r, 0, 255, 5, "%d");
    p.islider(Fmt("%s Green", name).c_str(), g, 0, 255, 5, "%d");
    p.islider(Fmt("%s Blue", name).c_str(), b, 0, 255, 5, "%d");
  };
  rgb("Accent (bars, outline, checkboxes)", "Accent", &g_MenuAccentR, &g_MenuAccentG, &g_MenuAccentB);
  rgb("Background (panel)", "Bg", &g_MenuBgR, &g_MenuBgG, &g_MenuBgB);
  rgb("Text", "Text", &g_MenuTextR, &g_MenuTextG, &g_MenuTextB);
  rgb("Selected Row", "Selected Bg", &g_MenuSelR, &g_MenuSelG, &g_MenuSelB);
  rgb("Selected Text", "Selected Text", &g_MenuSelTextR, &g_MenuSelTextG, &g_MenuSelTextB);
}

void PageApMarkers(Page &p) {
  p.title = "Sequence Markers";
  p.toggle("Show Markers & Path", &g_SequenceShowMarkers, "Overlay only: never captured.");
  static const char *steps[] = {"Off", "0.5 s", "1 s", "2 s", "5 s"};
  p.list("Path Timestamps", &g_SeqTimeLabelMode, steps, 5);
}

// ---- camera sequence ---------------------------------------------------------
const char *const kEaseNames[] = {"Linear", "Ease In-Out", "Ease In", "Ease Out", "Hold"};
const char *const kPathNames[] = {"Linear", "Spline"};

void PagePoses(Page &p) {
  p.banner = kSeqBanner;
  p.title = "Pose Keyframes";
  Sequence_SetEditingPose(-1);
  CameraSequence *s = Sequence_Active();
  if (p.action("+ Capture Pose at camera", "Adds a keyframe from the camera at the playhead.", KeyName(g_SeqHotkeyAdd)))
    setStatus("Keyframe %d added", Sequence_CapturePoseAtCurrentTime());
  if (!s || s->poses.empty()) {
    p.info("No keyframes", std::string(KeyName(g_SeqHotkeyAdd)) + " adds one");
    return;
  }
  float dur = Sequence_TotalDuration(), want = dur;
  if (p.slider("Total Duration (s)", &want, 0.5f, 600.0f, 0.5f, "%.1f", "Re-times every keyframe to this length.") &&
      dur > 0.01f)
    Sequence_ScaleTimes(want / dur);
  p.submenu("Move All Keyframes...", PageMoveAll, "Shift the whole path.");
  if (p.action("Distribute Times Evenly", "Constant pacing between the first and last keyframe."))
    setStatus("%d keyframes re-timed", Sequence_DistributeTimes());
  p.heading("Keyframes");
  static int s_prevSel = -1;
  const int firstRow = p.index; // selectable index of keyframe 1
  for (int i = 0; i < (int)s->poses.size(); ++i) {
    const PoseKeyframe &k = s->poses[i];
    std::string label = Fmt("KF %d   %.2fs   %s%s", i + 1, k.t, kEaseNames[k.ease < 5 ? k.ease : 0],
                            k.entity.valid() ? "  [L]" : "");
    bool me = p.add(label, ">>", "Open the keyframe editor. Landing here previews the keyframe.");
    if (me && (p.nav.accept || p.nav.right)) {
      g_editPose = i;
      g_pendingPush = PageKeyframe;
    }
  }
  // browse preview: landing the selection on a keyframe scrubs the playhead there
  const int kf = p.sel - firstRow;
  if (!Sequence_IsPlaying() && kf >= 0 && kf < (int)s->poses.size() && p.sel != s_prevSel)
    Sequence_SetCurrentTime(s->poses[kf].t);
  s_prevSel = p.sel;
}

void PageKeyframe(Page &p) {
  p.banner = kSeqBanner;
  CameraSequence *s = Sequence_Active();
  if (!s || g_editPose < 0 || g_editPose >= (int)s->poses.size()) {
    Sequence_SetEditingPose(-1);
    g_pendingPop = true;
    return;
  }
  Sequence_SetEditingPose(g_editPose);
  PoseKeyframe &k = s->poses[g_editPose];
  p.title = Fmt("KEYFRAME %d / %d", g_editPose + 1, (int)s->poses.size());
  if (p.slider("Time", &k.t, 0.0f, 600.0f, 0.05f, "%.2f s", "Sorted when you leave the field.")) {
    float tt = k.t;
    Sequence_SortByTime();
    for (int i = 0; i < (int)s->poses.size(); ++i)
      if (s->poses[i].t == tt) { g_editPose = i; break; }
  }
  PoseKeyframe &kk = s->poses[g_editPose];
  int ease = kk.ease;
  if (p.list("Ease (into this KF)", &ease, kEaseNames, 5)) kk.ease = (EaseType)ease;
  int path = kk.path;
  if (p.list("Path (into this KF)", &path, kPathNames, 2)) kk.path = (PathType)path;
  p.slider("FOV", &kk.fov, 5.0f, 130.0f, 0.5f, "%.1f");
  p.slider("Roll", &kk.roll, -180.0f, 180.0f, 0.5f, "%.1f");
  if (game::exists(kk.entity)) {
    p.info("Position", Fmt("%.1f  %.1f  %.1f", kk.posX, kk.posY, kk.posZ));
    p.info("Pitch / Yaw", Fmt("%.1f  /  %.1f", kk.pitch, kk.yaw));
    p.info("Entity Lock", "live (bake or clear it to edit position)");
  } else {
    bool moved = false;
    moved |= p.slider("Pos X / East", &kk.posX, -20000.0f, 20000.0f, 0.05f, "%.2f", "Shift = 0.5 m steps.");
    moved |= p.slider("Pos Y / North", &kk.posY, -20000.0f, 20000.0f, 0.05f, "%.2f");
    moved |= p.slider("Pos Z / Up", &kk.posZ, -500.0f, 3000.0f, 0.05f, "%.2f");
    moved |= p.slider("Pitch", &kk.pitch, -89.0f, 89.0f, 0.5f, "%.1f");
    moved |= p.slider("Yaw", &kk.yaw, -180.0f, 180.0f, 0.5f, "%.1f");
    if (moved && kk.yaw > 180.0f) kk.yaw -= 360.0f;
    if (moved && kk.yaw < -180.0f) kk.yaw += 360.0f;
    if (moved && !Sequence_IsPlaying()) Sequence_SetCurrentTime(kk.t); // preview the edit
    p.info("Entity Lock", kk.entity.valid() ? "lost (entity gone)" : "none");
  }
  p.heading("");
  if (p.action("Go To (scrub here)")) Sequence_SetCurrentTime(kk.t);
  if (p.action("Recapture From Camera", "Overwrite this keyframe with the current camera (and follow lock).")) {
    float px, py, pz, pitch, yaw, roll;
    GetCameraState(px, py, pz, pitch, yaw, roll);
    kk.posX = px; kk.posY = py; kk.posZ = pz;
    kk.pitch = pitch; kk.yaw = yaw; kk.roll = roll;
    kk.fov = g_CamFOV;
    Sequence_CaptureLockForPose(kk);
    setStatus("Keyframe %d recaptured", g_editPose + 1);
  }
  if (p.action("Duplicate")) {
    int ni = Sequence_DuplicatePose(g_editPose);
    if (ni >= 0) g_editPose = ni;
  }
  if (p.action("Delete", "Removes this keyframe.")) {
    Sequence_DeletePose(g_editPose);
    Sequence_SetEditingPose(-1);
    g_editPose = -1;
    g_pendingPop = true;
  }
}

void PageEvents(Page &p) {
  p.banner = kSeqBanner;
  p.title = "Effect Events";
  CameraSequence *s = Sequence_Active();
  if (!s) return;
  if (p.action("+ Add event at current time", "Adds 'Shake On' at the playhead; edit it to change the kind.")) {
    Sequence_AddEvent(EFX_SHAKE_ENABLED, Sequence_CurrentTime(), 1.0f, false);
    for (int i = 0; i < (int)s->events.size(); ++i)
      if (s->events[i].t == Sequence_CurrentTime() && s->events[i].kind == EFX_SHAKE_ENABLED) g_editEvent = i;
    g_pendingPush = PageEvent;
  }
  for (int i = 0; i < (int)s->events.size(); ++i) {
    const EffectEvent &e = s->events[i];
    std::string label = Fmt("%.2fs  %s%s = %.2f", e.t, e.ramp ? "~" : "", EffectName(e.kind), e.value);
    bool me = p.add(label, ">>", "Edit this event.");
    if (me && (p.nav.accept || p.nav.right)) {
      g_editEvent = i;
      g_pendingPush = PageEvent;
    }
  }
}

void PageEvent(Page &p) {
  p.banner = kSeqBanner;
  CameraSequence *s = Sequence_Active();
  if (!s || g_editEvent < 0 || g_editEvent >= (int)s->events.size()) {
    g_pendingPop = true;
    return;
  }
  EffectEvent &e = s->events[g_editEvent];
  p.title = "Effect Event";
  if (p.slider("Time", &e.t, 0.0f, 600.0f, 0.05f, "%.2f s")) {
    EffectEvent copy = e;
    Sequence_SortByTime();
    for (int i = 0; i < (int)s->events.size(); ++i)
      if (s->events[i].t == copy.t && s->events[i].kind == copy.kind) { g_editEvent = i; break; }
  }
  EffectEvent &ee = s->events[g_editEvent];
  static const char *kinds[EFX_COUNT];
  for (int i = 0; i < EFX_COUNT; ++i) kinds[i] = EffectName((EffectKind)i);
  int kind = ee.kind < EFX_COUNT ? ee.kind : 0;
  if (p.list("Kind", &kind, kinds, EFX_COUNT)) ee.kind = (EffectKind)kind;
  float hi = 2.0f, step = 0.05f;
  if (ee.kind == EFX_SHAKE_PRESET) { hi = 4.0f; step = 1.0f; }
  else if (ee.kind == EFX_SHAKE_FREQ) { hi = 20.0f; step = 0.1f; }
  else if (ee.kind == EFX_SHAKE_AMP) { hi = 3.0f; }
  else if (ee.kind == EFX_SHAKE_ENABLED || ee.kind == EFX_SHAKE_STOP_STILL) { hi = 1.0f; step = 1.0f; }
  p.slider("Value", &ee.value, 0.0f, hi, step, "%.2f");
  p.toggle("Ramp", &ee.ramp, "Lerp from the previous event of the same kind instead of snapping.");
  if (p.action("Delete")) {
    Sequence_DeleteEvent(g_editEvent);
    g_editEvent = -1;
    g_pendingPop = true;
  }
}

void PagePlayback(Page &p) {
  p.banner = kSeqBanner;
  p.title = "Playback";
  CameraSequence *s = Sequence_Active();
  if (!s) {
    p.info("No active sequence", "");
    return;
  }
  p.toggle("Loop", &s->loop);
  p.slider("Playback Speed", &s->playbackSpeed, 0.05f, 4.0f, 0.05f, "%.2fx");
  LoopGap gap;
  if (Sequence_GetLoopGap(&gap))
    p.info("Loop gap", Fmt("%.2f m  %.1f deg%s", gap.posDist, std::max(gap.yawDelta, gap.pitchDelta),
                           Sequence_IsLoopClosed() ? "  (closed)" : ""));
  if (p.action("Close Loop", "Make the last keyframe meet the first so looping is seamless.")) {
    int i = Sequence_CloseLoop();
    setStatus(i >= 0 ? "Loop closed" : "Nothing to close");
  }
  if (p.action("Teleport Camera to Start", "Jump the camera to the first keyframe.")) {
    if (!Sequence_TeleportToStart()) setStatus("No keyframes yet");
  }
  p.heading("Re-time");
  if (p.action("Scale Times x0.5 (faster)")) Sequence_ScaleTimes(0.5f);
  if (p.action("Scale Times x0.9")) Sequence_ScaleTimes(0.9f);
  if (p.action("Scale Times x1.1")) Sequence_ScaleTimes(1.1f);
  if (p.action("Scale Times x2 (slower)")) Sequence_ScaleTimes(2.0f);
  p.heading("Markers");
  p.toggle("Show Markers", &g_SequenceShowMarkers, "Keyframe markers and the path line (overlay; never captured).");
  static const char *steps[] = {"Off", "0.5 s", "1 s", "2 s", "5 s"};
  p.list("Path Timestamps", &g_SeqTimeLabelMode, steps, 5);
}

void PageSeqFollow(Page &p) {
  p.banner = kSeqBanner;
  p.title = "Follow & Entity Lock";
  p.heading("Status");
  p.info("Locked keyframes", Fmt("%d", Sequence_LockedPoseCount()));
  Entity t = FollowTarget();
  p.info("Target", g_FollowMode == 0 ? "none"
                                     : (game::exists(t) ? (g_FollowMode == 1 ? "the player" : "the player's vehicle")
                                                        : "not found"));
  p.heading("Step 1 - Pick a Target");
  static const char *modes[] = {"None", "Player", "Player's Vehicle"};
  p.list("Follow Mode", &g_FollowMode, modes, 3, "The target keyframes are locked to (and the live camera follows).");
  p.heading("Step 2 - Lock Keyframes to It");
  if (p.action("Lock All Keyframes to Target", "Every keyframe rides the current target.")) {
    if (!game::exists(t)) setStatus("Pick a target first");
    else setStatus("%d keyframes locked", Sequence_ApplyLockToAll(t));
  }
  if (p.action("Clear All Keyframe Locks")) setStatus("%d locks cleared", Sequence_ClearAllLocks());
  if (p.action("Bake Locked Poses to World", "Each locked keyframe keeps where it is NOW and stops riding the entity."))
    setStatus("%d keyframes baked", Sequence_BakeLocks());
  p.heading("Live Camera Follow (free-fly)");
  p.toggle("Rigid Mode", &g_FollowRigidMode, "Bolted on: the camera also orbits and turns with the target, like a hood cam.");
}

void PageMoveAll(Page &p) {
  p.banner = kSeqBanner;
  p.title = "Move All Keyframes";
  // Sliders hold the total applied so far; each change moves every keyframe by the difference.
  static float s_mx = 0, s_my = 0, s_mz = 0;
  float ox = s_mx, oy = s_my, oz = s_mz;
  if (p.slider("Move X / East (m)", &s_mx, -10000.0f, 10000.0f, 0.1f, "%+.1f", "Shift = 1 m steps.")) Sequence_TranslateAll(s_mx - ox, 0, 0);
  if (p.slider("Move Y / North (m)", &s_my, -10000.0f, 10000.0f, 0.1f, "%+.1f")) Sequence_TranslateAll(0, s_my - oy, 0);
  if (p.slider("Move Z / Up (m)", &s_mz, -1000.0f, 1000.0f, 0.1f, "%+.1f")) Sequence_TranslateAll(0, 0, s_mz - oz);
  if (p.action("Move Start to Camera", "Shift the whole sequence so keyframe 1 sits at the camera.")) {
    CameraSequence *s = Sequence_Active();
    if (!s || s->poses.empty()) setStatus("No keyframes to move");
    else {
      float px, py, pz, pitch, yaw, roll;
      GetCameraState(px, py, pz, pitch, yaw, roll);
      const PoseKeyframe &k0 = s->poses.front();
      Sequence_TranslateAll(px - k0.posX, py - k0.posY, pz - k0.posZ);
      setStatus("Sequence moved to the camera");
    }
  }
}

void PageVehicles(Page &p) {
  p.banner = kSeqBanner;
  p.title = "Vehicle Clip";
  if (p.action("Record Vehicle",
               "Drive the car you're in; its path replays on the timeline. The menu key (or the pad menu combo) stops. Earlier "
               "clips replay around you while you drive.",
               "REC")) {
    if (VehicleClip_StartRecording()) g_open = false;
  }
  static const char *rates[] = {"Every Frame", "15 Hz", "30 Hz", "60 Hz"};
  static const int rateHz[] = {0, 15, 30, 60};
  int ri = 2;
  for (int i = 0; i < 4; ++i)
    if (rateHz[i] == g_VehicleClipSampleHz) ri = i;
  if (p.list("Sample Rate", &ri, rates, 4, "How often a take is sampled. Playback interpolates between samples."))
    g_VehicleClipSampleHz = rateHz[ri];
  p.info("Timeline", Fmt("%.1f s with vehicles", VehicleClip_Duration()));
  int n = VehicleClip_Count();
  if (n == 0) {
    p.info("No clips yet", "get in a car, then Record Vehicle");
    return;
  }
  p.heading("Vehicles");
  for (int i = 0; i < n; ++i) {
    char label[48];
    VehicleClip_GetLabel(i, label, sizeof(label));
    VehicleClipSettings st;
    VehicleClip_GetSettings(i, &st);
    std::string row = Fmt("%s   %.1f s%s", label, VehicleClip_Length(i), st.enabled ? "" : "  (muted)");
    bool me = p.add(row, ">>", "Edit this clip.");
    if (me && (p.nav.accept || p.nav.right)) {
      g_editClip = i;
      g_pendingPush = PageVehicle;
    }
  }
  static double s_armClear = 0;
  bool armed = game::now() < s_armClear;
  if (p.action(armed ? "Delete All Clips (press again)" : "Delete All Clips")) {
    if (armed) { VehicleClip_Clear(); s_armClear = 0; setStatus("All vehicle clips deleted"); }
    else s_armClear = game::now() + 3.0;
  }
}

void PageVehicle(Page &p) {
  p.banner = kSeqBanner;
  VehicleClipSettings st;
  if (!VehicleClip_GetSettings(g_editClip, &st)) {
    g_pendingPop = true;
    return;
  }
  char label[48];
  VehicleClip_GetLabel(g_editClip, label, sizeof(label));
  p.title = label;
  bool ch = false;
  ch |= p.toggle("Enabled", &st.enabled, "Muted clips don't replay.");
  static const char *modes[] = {"Physics", "Exact, no collision", "Exact, collides"};
  ch |= p.list("Replay Mode", &st.mode, modes, 3,
               "Physics: driven by velocity, wheels roll and suspension works (close to the path). "
               "Exact, no collision: on the path every frame, nothing touches it (ghost). "
               "Exact, collides: on the path every frame, shoves what it drives through.");
  ch |= p.slider("Time Offset", &st.offset, -60.0f, 300.0f, 0.1f, "%.1f s", "When this car starts on the timeline.");
  ch |= p.slider("Speed", &st.speed, 0.1f, 4.0f, 0.05f, "%.2fx");
  static const char *lights[] = {"Game", "On", "Off"};
  ch |= p.list("Lights", &st.lights, lights, 3);
  ch |= p.toggle("Engine Running", &st.engineOn);
  if (ch) VehicleClip_SetSettings(g_editClip, &st);
  p.info("Samples", Fmt("%d over %.1f s", VehicleClip_SampleCount(g_editClip), VehicleClip_Length(g_editClip)));
  p.info("Car", VehicleClip_ActorState(g_editClip));
  if (p.action("Delete This Clip")) {
    VehicleClip_DeleteClip(g_editClip);
    g_editClip = -1;
    g_pendingPop = true;
    setStatus("Vehicle clip deleted");
  }
}

void PageSequences(Page &p) {
  p.banner = kSeqBanner;
  p.title = "Sequences";
  if (p.action("Teleport to Sequence", "Jump the camera to the active sequence's first keyframe.")) {
    if (!Sequence_TeleportToStart()) setStatus("No keyframes yet");
  }
  if (p.action("New Sequence")) {
    char name[32];
    snprintf(name, sizeof(name), "Sequence %d", Sequence_Count() + 1);
    Sequence_New(name);
    setStatus("Created %s", name);
  }
  static double s_armDelete = 0;
  bool armed = game::now() < s_armDelete;
  if (p.action(armed ? "Delete Active (press again)" : "Delete Active", "Deletes the active sequence and its file.")) {
    if (armed) {
      Sequence_DeleteActive();
      s_armDelete = 0;
      setStatus("Deleted");
    } else {
      s_armDelete = game::now() + 3.0;
    }
  }
  if (p.action("Save Sequence", "Writes SimpleCamera_Sequences\\<name>.json next to the .asi.")) {
    Sequence_SaveAll();
    setStatus("Saved");
  }
  if (p.action("Reload from Disk", "Re-read SimpleCamera_Sequences (unsaved changes to the active one are lost).")) {
    Sequence_LoadAll();
    setStatus("Sequences reloaded from disk");
  }
  p.heading("Select Active");
  for (int i = 0; i < Sequence_Count(); ++i) {
    CameraSequence *s = Sequence_At(i);
    std::string label = Fmt("%s%s", s->name.c_str(), i == Sequence_ActiveIndex() ? "  (active)" : "");
    if (p.action(label.c_str(), "Make this the active sequence (the current one is saved first).",
                 Fmt("%d KF", (int)s->poses.size()).c_str()))
      Sequence_SetActive(i);
  }
}

// Render to Images: settings and Start. The render itself runs from the main loop (render::runIfRequested), with
// the menu closed.
void PageRender(Page &p) {
  p.banner = kSeqBanner;
  p.title = "Render to Images";
  using namespace render;
  CameraSequence *s = Sequence_Active();
  float dur = Sequence_TotalDuration();
  float speed = (s && s->playbackSpeed > 0.0001f) ? s->playbackSpeed : 1.0f;
  float st = g_RangeStart < 0 ? 0 : (g_RangeStart > dur ? dur : g_RangeStart);
  float en = (g_RangeEnd > 0.0001f && g_RangeEnd <= dur && g_RangeEnd > st) ? g_RangeEnd : dur;
  if (g_RangeEnd > 0.0001f && g_RangeEnd <= st) st = 0;
  int frames = int((en - st) / speed * g_Fps + 0.5f);
  p.info("Capture add-on", addonPresent() ? "running" : "NOT FOUND");
  p.info("Output", Fmt("%d frames (%.1f s at %.2fx)", frames, en - st, speed));
  static const float kFps[] = {24, 25, 30, 48, 50, 60, 120, 240};
  static const char *kFpsNames[] = {"24", "25", "30", "48", "50", "60", "120", "240"};
  int fi = 2;
  for (int i = 0; i < 8; ++i)
    if (fabsf(kFps[i] - g_Fps) < 0.5f) fi = i;
  if (p.list("Output FPS", &fi, kFpsNames, 8, "Frame rate the images are meant to be played at.")) g_Fps = kFps[fi];
  char endFmt[32];
  snprintf(endFmt, sizeof(endFmt), g_RangeEnd > 0.0001f ? "%%.1f" : "to end");
  p.slider("Start Time (s)", &g_RangeStart, 0.0f, std::max(dur, 0.0f), 0.1f, "%.1f", "Render from here (re-render a section).");
  p.slider("End Time (s)", &g_RangeEnd, 0.0f, std::max(dur, 0.0f), 0.1f, endFmt, "0 = to the end of the sequence.");
  p.islider("Flush Frames", &g_FlushFrames, 0, 20, 1, "%d", "Frames to let the image settle (TAA, DoF) before each grab.");
  static const int kBlur[] = {1, 2, 4, 8, 16, 32, 64, 128};
  static const char *kBlurNames[] = {"Off", "2", "4", "8", "16", "32", "64", "128"};
  int bi = 0;
  for (int i = 0; i < 8; ++i)
    if (kBlur[i] == g_BlurSamples) bi = i;
  if (p.list("Motion Blur", &bi, kBlurNames, 8,
             "Live frames averaged per image: blurs the whole moving scene. Render time grows with samples."))
    g_BlurSamples = kBlur[bi];
  if (g_BlurSamples > 1)
    p.slider("Highlight Boost", &g_HighlightBoost, 0.0f, 0.95f, 0.05f, "%.2f", "Brighter streaks from lights in the blur.");
  static const char *kFormats[] = {"PNG (lossless)", "JPEG"};
  p.list("Format", &g_Format, kFormats, 2);
  if (g_Format == 1) p.islider("JPEG Quality", &g_JpegQuality, 10, 100, 5, "%d");
  p.heading("");
  if (p.action("Start Render", "Backspace or pad B cancels. Frames are what ReShade shows (enable IgcsDOF etc. first).")) {
    if (!s || s->poses.size() < 2) setStatus("Render needs at least 2 keyframes");
    else if (!addonPresent()) setStatus("The capture add-on isn't running in ReShade");
    else {
      settings::save();
      request();
    }
  }
  p.info("Saved to", "mods\\SimpleCamera_Captures\\render_NNNN");
}

} // namespace

// ---------------------------------------------------------------------------
//  Public
// ---------------------------------------------------------------------------
void init() {
  g_stack.clear();
  g_stack.push_back({PageRoot, 0, 0});
}

bool isOpen() { return g_open; }

void close() {
  g_open = false;
  g_MenuOpen = false;
  Sequence_SetEditingPose(-1);
}

void setStatus(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(g_status, sizeof(g_status), fmt, ap);
  va_end(ap);
  g_statusUntil = game::now() + 3.0;
  if (!g_open) showNotification(g_status);
}

void tick() {
  // Toggle: the menu key, or the pad combo (Misc → Controller).
  if ((input::keyPressed(g_MenuKey) || padComboPressed()) && game::now() >= g_IgnoreKeysUntil) {
    g_open = !g_open;
    if (!g_open) Sequence_SetEditingPose(-1);
  }
  g_MenuOpen = g_open;
  if (!g_open) return;
  blockGameInput(VH_BLOCK_KEYBOARD | VH_BLOCK_PAD_NAV);
  input::blockGame(input::kBlockKeys);
  blockMenuNavInGame();
  if (g_stack.empty()) init();

  PageState &st = g_stack.back();
  Page page;
  page.nav = ReadNav();
  page.sel = st.sel;
  g_pendingPush = nullptr;
  g_pendingPop = false;
  st.fn(page);

  // Clamp / move the selection over selectable rows.
  int count = page.index;
  if (count > 0) {
    if (page.nav.up) st.sel = (st.sel + count - 1) % count;
    if (page.nav.down) st.sel = (st.sel + 1) % count;
    if (st.sel >= count) st.sel = count - 1;
  } else {
    st.sel = 0;
  }
  g_footer = std::string("Mode: ") + ModeName(CurrentMode());
  DrawPage(page, st);

  if (page.nav.back || g_pendingPop) {
    if (g_stack.size() > 1) g_stack.pop_back();
    else if (page.nav.back) g_open = false;
    Sequence_SetEditingPose(-1);
  } else if (g_pendingPush) {
    g_stack.push_back({g_pendingPush, 0, 0});
  }
  g_MenuOpen = g_open;
}

} // namespace menu
