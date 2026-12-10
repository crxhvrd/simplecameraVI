// Simple Camera (ViceHook) - in-game menu (immediate mode) on ViceHook's overlay.
//
// Each frame the open page's function is called with a Page builder; the
// builder lays the rows out, applies this frame's navigation to the selected
// row, and draws. Pages are plain functions, so lists that change (keyframes,
// effect events, sequences) need no bookkeeping.
//
// Keys: F1 opens/closes (SimpleCamera.ini MenuKey). Up/Down move, Left/Right change, Enter selects,
// Backspace goes back; hold Shift for 10x steps. Pad: LB+RB opens, D-pad
// moves/changes, A selects, B goes back.
#include "autodrive.h"
#include "menu.h"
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

namespace {

// ---------------------------------------------------------------------------
//  Theme / layout
// ---------------------------------------------------------------------------
const uint32_t kBg = 0x0E0E16E0;
const uint32_t kHeader = 0x16121FF0;
const uint32_t kAccent = 0xA66BFFFF;
const uint32_t kSel = 0xA66BFF60;
const uint32_t kText = 0xEDEAF5FF;
const uint32_t kDim = 0x9C98AAFF;
const uint32_t kValue = 0xCFC4FFFF;
const float kX = 0.018f, kY = 0.07f, kW = 0.255f;
const float kRowH = 0.029f, kTextSize = 0.0175f, kHeaderH = 0.048f;
const int kMaxRows = 17;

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
struct Row {
  std::string label, value, tip;
  bool selectable = true;
  bool header = false;
};

struct Page {
  Nav nav;
  int sel = 0;     // selected selectable-row index (from the stack)
  int index = 0;   // running selectable-row index
  std::vector<Row> rows;
  std::string title;
  bool changed = false; // a value changed this frame

  bool isSel() const { return index == sel; }

  // Every row helper ends here.
  bool add(const std::string &label, const std::string &value, const char *tip) {
    Row r;
    r.label = label;
    r.value = value;
    r.tip = tip ? tip : "";
    rows.push_back(r);
    bool me = isSel();
    ++index;
    return me;
  }

  void heading(const char *text) {
    Row r;
    r.label = text;
    r.selectable = false;
    r.header = true;
    rows.push_back(r);
  }

  void info(const char *label, const std::string &value) {
    Row r;
    r.label = label;
    r.value = value;
    r.selectable = false;
    rows.push_back(r);
  }

  bool action(const char *label, const char *tip = nullptr, const char *value = ">") {
    bool me = add(label, value ? value : "", tip);
    return me && nav.accept;
  }

  void submenu(const char *label, PageFn fn, const char *tip = nullptr) {
    bool me = add(label, ">>", tip);
    if (me && (nav.accept || nav.right)) g_pendingPush = fn;
  }

  bool toggle(const char *label, bool *v, const char *tip = nullptr) {
    bool me = add(label, *v ? "[ON]" : "[off]", tip);
    if (me && (nav.accept || nav.left || nav.right)) {
      *v = !*v;
      changed = true;
      return true;
    }
    return false;
  }

  bool slider(const char *label, float *v, float lo, float hi, float step, const char *fmt,
              const char *tip = nullptr) {
    char buf[48];
    snprintf(buf, sizeof(buf), fmt, *v);
    char shown[64];
    snprintf(shown, sizeof(shown), "< %s >", buf);
    bool me = add(label, shown, tip);
    if (!me) return false;
    float st = step * (nav.fast ? 10.0f : 1.0f);
    float old = *v;
    if (nav.left) *v = std::max(lo, *v - st);
    if (nav.right) *v = std::min(hi, *v + st);
    if (*v != old) { changed = true; return true; }
    return false;
  }

  bool islider(const char *label, int *v, int lo, int hi, int step, const char *fmt,
               const char *tip = nullptr) {
    char buf[48];
    snprintf(buf, sizeof(buf), fmt, *v);
    char shown[64];
    snprintf(shown, sizeof(shown), "< %s >", buf);
    bool me = add(label, shown, tip);
    if (!me) return false;
    int st = step * (nav.fast ? 10 : 1);
    int old = *v;
    if (nav.left) *v = *v - st < lo ? hi : *v - st;   // wrap (hours, minutes)
    if (nav.right) *v = *v + st > hi ? lo : *v + st;
    if (*v != old) { changed = true; return true; }
    return false;
  }

  bool list(const char *label, int *v, const char *const *names, int n, const char *tip = nullptr) {
    int cur = (*v >= 0 && *v < n) ? *v : 0;
    char shown[96];
    snprintf(shown, sizeof(shown), "< %s >", names[cur]);
    bool me = add(label, shown, tip);
    if (!me) return false;
    int old = *v;
    if (nav.left) *v = (cur + n - 1) % n;
    if (nav.right || nav.accept) *v = (cur + 1) % n;
    if (*v != old) { changed = true; return true; }
    return false;
  }
};

// ---------------------------------------------------------------------------
//  Drawing
// ---------------------------------------------------------------------------
void DrawPage(Page &p, PageState &st) {
  int total = (int)p.rows.size();
  // Map the selection to a row index for scrolling.
  int selRow = 0;
  for (int i = 0, k = 0; i < total; ++i) {
    if (!p.rows[i].selectable) continue;
    if (k == st.sel) { selRow = i; break; }
    ++k;
  }
  if (selRow < st.scroll) st.scroll = selRow;
  if (selRow >= st.scroll + kMaxRows) st.scroll = selRow - kMaxRows + 1;
  if (st.scroll > std::max(0, total - kMaxRows)) st.scroll = std::max(0, total - kMaxRows);
  // Pull a heading into view with the first row under it.
  if (st.scroll > 0 && selRow == st.scroll && !p.rows[st.scroll - 1].selectable) --st.scroll;
  int shown = std::min(kMaxRows, total - st.scroll);

  float y = kY;
  draw::rect(kX, y, kW, kHeaderH, kHeader);
  draw::rect(kX, y + kHeaderH - draw::py(2), kW, draw::py(2), kAccent);
  draw::text("Simple Camera", kX + draw::px(12), y + kHeaderH * 0.38f, 0.020f, kAccent, 0);
  draw::text(p.title.c_str(), kX + draw::px(12), y + kHeaderH * 0.74f, 0.0135f, kDim, 0);
  char pos[32];
  int selectable = p.index;
  snprintf(pos, sizeof(pos), "%d/%d", selectable ? st.sel + 1 : 0, selectable);
  draw::text(pos, kX + kW - draw::px(12), y + kHeaderH * 0.74f, 0.0135f, kDim, 2);
  y += kHeaderH;

  draw::rect(kX, y, kW, kRowH * shown, kBg);
  for (int i = 0; i < shown; ++i) {
    const Row &r = p.rows[st.scroll + i];
    float cy = y + kRowH * 0.5f;
    bool sel = (st.scroll + i) == selRow && r.selectable;
    if (sel) {
      draw::rect(kX, y, kW, kRowH, kSel);
      draw::rect(kX, y, draw::px(3), kRowH, kAccent);
    }
    if (r.header) {
      draw::text(r.label.c_str(), kX + draw::px(12), cy, 0.0135f, kAccent, 0);
    } else {
      draw::text(r.label.c_str(), kX + draw::px(14), cy, kTextSize, r.selectable ? kText : kDim, 0);
      if (!r.value.empty())
        draw::text(r.value.c_str(), kX + kW - draw::px(12), cy, kTextSize, sel ? kText : kValue, 2);
    }
    y += kRowH;
  }
  if (total > shown) {
    float trackH = kRowH * shown;
    float barH = trackH * shown / total;
    float barY = kY + kHeaderH + trackH * st.scroll / total;
    draw::rect(kX + kW - draw::px(3), barY, draw::px(3), barH, 0xA66BFF90);
  }

  // Tip / status footer
  std::string tip;
  if (selRow < total) tip = p.rows[selRow].tip;
  if (g_status[0] && game::now() < g_statusUntil) tip = g_status;
  if (!tip.empty()) {
    // crude wrap at ~58 chars per line
    std::vector<std::string> lines;
    std::string cur;
    size_t start = 0;
    while (start < tip.size()) {
      size_t end = std::min(tip.size(), start + 58);
      if (end < tip.size()) {
        size_t sp = tip.rfind(' ', end);
        if (sp != std::string::npos && sp > start) end = sp;
      }
      lines.push_back(tip.substr(start, end - start));
      start = end;
      while (start < tip.size() && tip[start] == ' ') ++start;
    }
    float h = 0.022f * lines.size() + 0.012f;
    draw::rect(kX, y + draw::py(4), kW, h, kBg);
    for (size_t i = 0; i < lines.size(); ++i)
      draw::text(lines[i].c_str(), kX + draw::px(12), y + draw::py(4) + 0.006f + 0.011f + 0.022f * i,
                 0.0145f, kDim, 0);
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
//  Pages
// ---------------------------------------------------------------------------
void PageMain(Page &p);
void PageCamera(Page &p);
void PageDrone(Page &p);
void PageFollow(Page &p);
void PageShake(Page &p);
void PageSequence(Page &p);
void PageKeyframes(Page &p);
void PageKeyframe(Page &p);
void PageEvents(Page &p);
void PageEvent(Page &p);
void PageSequences(Page &p);
void PageSeqTools(Page &p);
void PageRender(Page &p);
void PageWorld(Page &p);
void PageSettings(Page &p);
void PageVehicles(Page &p);
void PageVehicle(Page &p);

int g_editPose = -1;
int g_editEvent = -1;
int g_editClip = -1;

const char *KeyName(int vk) {
  static char buf[8][16];
  static int slot = 0;
  char *b = buf[slot++ & 7];
  if (vk >= VK_F1 && vk <= VK_F24) snprintf(b, 16, "F%d", vk - VK_F1 + 1);
  else if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) snprintf(b, 16, "%c", vk);
  else snprintf(b, 16, "0x%02X", vk);
  return b;
}

void PageMain(Page &p) {
  p.title = "Main";
  bool fc = g_CameraMode == 0 && g_FreeCamActive;
  if (p.toggle("Free Camera", &fc, "Fly a detached camera. WASD move, Space/Ctrl up/down, mouse look, Q/E roll, +/- FOV, wheel speed, Shift fast, Alt slow."))
    fc ? EnterFreeCamera() : ExitCameras();
  bool sq = g_CameraMode == 1 && Sequence_IsInMode();
  if (p.toggle("Camera Sequence", &sq, "Author keyframed camera moves. K add keyframe, P play/pause, O stop, N next keyframe."))
    sq ? EnterSequence() : ExitCameras();
  p.heading("Setup");
  p.submenu("Camera", PageCamera, "Speed, sensitivity, FOV, rotation engine, drone, locks.");
  p.submenu("Follow", PageFollow, "Ride along with the player or the player's vehicle.");
  p.submenu("Shake", PageShake, "Procedural handheld / vehicle shake.");
  p.submenu("Sequence", PageSequence, "Keyframes, playback, effects, saved sequences.");
  p.submenu("World", PageWorld, "Time of day, slow motion, player visibility, streaming.");
  p.submenu("Settings", PageSettings, "Save settings, HUD, IGCS status.");
}

void PageCamera(Page &p) {
  p.title = "Camera";
  p.slider("Speed", &g_CamSpeed, 0.1f, 20.0f, 0.1f, "%.1f", "Fly speed. The mouse wheel changes it while flying.");
  p.slider("Look Sensitivity", &g_CamSensitivity, 0.1f, 5.0f, 0.1f, "%.1f");
  p.toggle("Invert Mouse Y", &g_InvertMouseY);
  p.slider("FOV", &g_CamFOV, 5.0f, 130.0f, 1.0f, "%.0f", "+/- (or D-pad up/down) while flying.");
  p.slider("Roll Speed", &g_RollSpeed, 0.1f, 5.0f, 0.1f, "%.1f", "Q / E (pad LB / RB).");
  p.slider("Zoom Speed", &g_ZoomSpeed, 0.1f, 5.0f, 0.1f, "%.1f");
  static const char *engines[] = {"Euler", "Quaternion"};
  int eng = g_RotationEngine ? 1 : 0;
  if (p.list("Rotation Engine", &eng, engines, 2, "Quaternion = acrobatic: loops and barrel rolls through the zenith."))
    g_RotationEngine = eng == 1;
  p.toggle("Drone Mode", &g_DroneMode, "Momentum: the camera accelerates, drifts and banks into turns.");
  p.submenu("Drone Tuning", PageDrone);
  p.toggle("Lock Height", &g_LockHeight, "Move only horizontally (WASD keeps the altitude).");
  p.toggle("Lock Camera", &g_LockCamera, "Freeze the camera where it is (input ignored).");
  p.toggle("Allow Player Movement", &g_EnablePlayerMovement, "Let the game keep keyboard input and the player move.");
  p.toggle("Remember Position", &g_RememberCamPosition, "Reopen the free camera where you left it.");
  p.heading("Actions");
  if (p.action("Level Horizon", "Zero the roll.")) LevelCameraHorizon();
  if (p.action("Snap Camera to Player")) SnapCameraToPlayer();
  if (p.action("Move Player to Camera", "Teleport your character to the camera.")) MovePlayerToCamera();
}

void PageDrone(Page &p) {
  p.title = "Drone Tuning";
  p.slider("Acceleration", &g_DroneAcceleration, 1.0f, 60.0f, 0.5f, "%.1f");
  p.slider("Drag", &g_DroneDrag, 0.1f, 15.0f, 0.1f, "%.1f");
  p.slider("Gravity", &g_DroneGravity, 0.0f, 20.0f, 0.5f, "%.1f");
  p.slider("Banking", &g_DroneBanking, 0.0f, 60.0f, 1.0f, "%.0f");
  p.slider("Rotation Smoothing", &g_DroneRotSmoothing, 0.5f, 30.0f, 0.5f, "%.1f", "Higher = snappier.");
  p.slider("FOV Smoothing", &g_DroneFovSmoothing, 0.0f, 20.0f, 0.5f, "%.1f");
}

void PageFollow(Page &p) {
  p.title = "Follow";
  static const char *modes[] = {"None", "Player", "Player's Vehicle"};
  p.list("Follow", &g_FollowMode, modes, 3, "The camera moves with this target. Keyframes captured while following ride along with it.");
  p.toggle("Rigid (turn with target)", &g_FollowRigidMode, "Bolted on: the camera also orbits and turns with the target, like a hood cam.");
  Entity t = FollowTarget();
  p.info("Target", g_FollowMode == 0 ? "-" : (game::exists(t) ? "found" : "none"));
}

void PageShake(Page &p) {
  p.title = "Shake";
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
  custom |= p.slider("Amplitude", &g_ShakeAmp, 0.0f, 3.0f, 0.05f, "%.2f");
  custom |= p.slider("Frequency (Hz)", &g_ShakeFreq, 0.1f, 20.0f, 0.1f, "%.1f");
  custom |= p.slider("Speed -> Amplitude", &g_ShakeSpeedAmpCoupling, 0.0f, 2.0f, 0.05f, "%.2f");
  custom |= p.slider("Speed -> Frequency", &g_ShakeSpeedFreqCoupling, 0.0f, 2.0f, 0.05f, "%.2f");
  custom |= p.slider("Rotation Weight", &g_ShakeRotWeight, 0.0f, 2.0f, 0.05f, "%.2f");
  custom |= p.slider("Position Weight", &g_ShakePosWeight, 0.0f, 2.0f, 0.05f, "%.2f");
  if (custom) g_ShakePreset = 5;
  p.toggle("Stop When Still", &g_ShakeStopWhenStill, "Fade the shake out while the camera isn't moving.");
  if (p.action("Randomize Pattern")) RandomizeShakePattern();
}

const char *const kEaseNames[] = {"Linear", "Ease In-Out", "Ease In", "Ease Out", "Hold"};
const char *const kPathNames[] = {"Linear", "Spline"};

void PageSequence(Page &p) {
  p.title = "Sequence";
  if (!Sequence_IsInMode()) {
    if (p.action("Enter Camera Sequence Mode")) EnterSequence();
    return;
  }
  CameraSequence *s = Sequence_Active();
  float dur = Sequence_TotalDuration();
  p.info("Sequence", s ? Fmt("%s  (%d KF, %.1fs)", s->name.c_str(), (int)s->poses.size(), dur) : "-");
  if (p.action("Add Keyframe", "Captures the camera at the playhead (or 2 s after the last keyframe).", KeyName(g_SeqHotkeyAdd))) {
    int i = Sequence_CapturePoseAtCurrentTime();
    setStatus("Keyframe %d added", i);
  }
  if (p.action(Sequence_IsPlaying() ? "Pause" : "Play", nullptr, KeyName(g_SeqHotkeyPlay))) Sequence_TogglePlay();
  if (p.action("Stop", "Back to the start.", KeyName(g_SeqHotkeyStop))) Sequence_Stop();
  if (p.action("Next Keyframe", nullptr, KeyName(g_SeqHotkeyNext))) Sequence_JumpToNextPose();
  if (p.action("Previous Keyframe")) Sequence_JumpToPrevPose();
  float t = Sequence_CurrentTime();
  char fmt[32];
  snprintf(fmt, sizeof(fmt), "%%.2f / %.2f s", dur);
  if (p.slider("Playhead", &t, 0.0f, std::max(dur, 0.0f), 0.05f, fmt, "Scrub the timeline (Shift = 0.5 s steps)."))
    Sequence_SetCurrentTime(t);
  if (s) {
    p.toggle("Loop", &s->loop);
    p.slider("Playback Speed", &s->playbackSpeed, 0.05f, 4.0f, 0.05f, "%.2fx");
  }
  if (p.action("Teleport Camera to Start", "Jump the camera to the first keyframe.")) {
    if (!Sequence_TeleportToStart()) setStatus("No keyframes yet");
  }
  p.heading("Edit");
  p.submenu("Keyframes", PageKeyframes);
  p.submenu("Effect Events", PageEvents, "Shake changes that fire (or ramp) at set times.");
  p.submenu("Timing & Locks", PageSeqTools, "Close loop, re-time, scale, lock to follow target.");
  p.submenu("Vehicle Clips", PageVehicles, "Record cars you drive and replay them on this timeline.");
  p.submenu("Saved Sequences", PageSequences, "New, save, switch, delete.");
  p.submenu("Render to Images", PageRender, "Play the sequence in slow motion and save every frame through ReShade.");
  p.toggle("Show Markers & Path", &g_SequenceShowMarkers, "Overlay only: never captured by ReShade.");
  static const char *steps[] = {"Off", "0.5 s", "1 s", "2 s", "5 s"};
  p.list("Path Timestamps", &g_SeqTimeLabelMode, steps, 5);
}

void PageKeyframes(Page &p) {
  p.title = "Keyframes";
  Sequence_SetEditingPose(-1);
  CameraSequence *s = Sequence_Active();
  if (!s || s->poses.empty()) {
    p.info("No keyframes", std::string(KeyName(g_SeqHotkeyAdd)) + " adds one");
    return;
  }
  for (int i = 0; i < (int)s->poses.size(); ++i) {
    const PoseKeyframe &k = s->poses[i];
    std::string label = Fmt("KF %d   %.2fs   %s%s", i, k.t, kEaseNames[k.ease < 5 ? k.ease : 0],
                            k.entity.valid() ? "  [L]" : "");
    bool me = p.add(label, ">>", "Open the keyframe editor.");
    if (me && (p.nav.accept || p.nav.right)) {
      g_editPose = i;
      g_pendingPush = PageKeyframe;
    }
  }
}

void PageKeyframe(Page &p) {
  CameraSequence *s = Sequence_Active();
  if (!s || g_editPose < 0 || g_editPose >= (int)s->poses.size()) {
    Sequence_SetEditingPose(-1);
    g_pendingPop = true;
    return;
  }
  Sequence_SetEditingPose(g_editPose);
  PoseKeyframe &k = s->poses[g_editPose];
  p.title = Fmt("Keyframe %d", g_editPose);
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
    // A live lock places the keyframe from the entity each frame; editing the
    // stored coordinates would not move it. Bake or clear the lock first.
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
  p.heading("Actions");
  if (p.action("Go To (scrub here)")) Sequence_SetCurrentTime(kk.t);
  if (p.action("Recapture From Camera", "Overwrite this keyframe with the current camera (and follow lock).")) {
    float px, py, pz, pitch, yaw, roll;
    GetCameraState(px, py, pz, pitch, yaw, roll);
    kk.posX = px; kk.posY = py; kk.posZ = pz;
    kk.pitch = pitch; kk.yaw = yaw; kk.roll = roll;
    kk.fov = g_CamFOV;
    Sequence_CaptureLockForPose(kk);
    setStatus("Keyframe %d recaptured", g_editPose);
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
  p.title = "Effect Events";
  CameraSequence *s = Sequence_Active();
  if (!s) return;
  if (p.action("Add Event at Playhead", "Adds 'Shake On' at the playhead; edit it to change the kind.")) {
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

// Render to Images: settings and Start. The render itself runs from the main
// loop (render::runIfRequested), with the menu closed.
void PageRender(Page &p) {
  p.title = "Render to Images";
  using namespace render;
  CameraSequence *s = Sequence_Active();
  float dur = Sequence_TotalDuration();
  float speed = (s && s->playbackSpeed > 0.0001f) ? s->playbackSpeed : 1.0f;
  float st = g_RangeStart < 0 ? 0 : (g_RangeStart > dur ? dur : g_RangeStart);
  float en = (g_RangeEnd > 0.0001f && g_RangeEnd <= dur && g_RangeEnd > st) ? g_RangeEnd : dur;
  if (g_RangeEnd > 0.0001f && g_RangeEnd <= st) st = 0;
  int frames = int((en - st) / speed * g_Fps + 0.5f);
  p.info("Capture add-on", addonPresent() ? "running" : "NOT FOUND (needs our IgcsConnector.addon64 in ReShade)");
  p.info("Output", Fmt("%d frames (%.1f s of sequence at %.2fx)", frames, en - st, speed));

  static const float kFps[] = {24, 25, 30, 48, 50, 60, 120, 240};
  static const char *kFpsNames[] = {"24", "25", "30", "48", "50", "60", "120", "240"};
  int fi = 2;
  for (int i = 0; i < 8; ++i)
    if (fabsf(kFps[i] - g_Fps) < 0.5f) fi = i;
  if (p.list("Output FPS", &fi, kFpsNames, 8, "Frame rate the images are meant to be played at.")) g_Fps = kFps[fi];

  char endFmt[32];
  snprintf(endFmt, sizeof(endFmt), g_RangeEnd > 0.0001f ? "%%.1f s" : "to end");
  p.slider("Start Time", &g_RangeStart, 0.0f, std::max(dur, 0.0f), 0.1f, "%.1f s", "Render from here (re-render a section).");
  p.slider("End Time", &g_RangeEnd, 0.0f, std::max(dur, 0.0f), 0.1f, endFmt, "0 = to the end of the sequence.");

  static const int kBlur[] = {1, 2, 4, 8, 16, 32, 64, 128};
  static const char *kBlurNames[] = {"Off", "2", "4", "8", "16", "32", "64", "128"};
  int bi = 0;
  for (int i = 0; i < 8; ++i)
    if (kBlur[i] == g_BlurSamples) bi = i;
  if (p.list("Motion Blur Samples", &bi, kBlurNames, 8,
             "Live frames averaged per image: blurs the whole moving scene. Render time grows with samples."))
    g_BlurSamples = kBlur[bi];
  if (g_BlurSamples > 1)
    p.slider("Highlight Boost", &g_HighlightBoost, 0.0f, 0.95f, 0.05f, "%.2f", "Brighter streaks from lights in the blur.");
  p.islider("Settle Frames", &g_FlushFrames, 0, 20, 1, "%d", "Frames to let the image settle (TAA, DoF) before each grab.");
  static const char *kFormats[] = {"PNG (lossless)", "JPEG"};
  p.list("Format", &g_Format, kFormats, 2);
  if (g_Format == 1) p.islider("JPEG Quality", &g_JpegQuality, 10, 100, 5, "%d");

  p.heading("");
  if (p.action("Start Render", "Backspace or pad B cancels. Enable IgcsDOF etc. in ReShade first: frames are what ReShade shows.")) {
    if (!s || s->poses.size() < 2) setStatus("Render needs at least 2 keyframes");
    else if (!addonPresent()) setStatus("The capture add-on isn't running in ReShade");
    else {
      settings::save();
      request();
    }
  }
  p.info("Saved to", "mods\\SimpleCamera_Captures\\render_NNNN");
}

void PageSeqTools(Page &p) {
  p.title = "Timing & Locks";
  LoopGap gap;
  if (Sequence_GetLoopGap(&gap))
    p.info("Loop gap", Fmt("%.2f m  %.1f deg%s", gap.posDist, std::max(gap.yawDelta, gap.pitchDelta),
                           Sequence_IsLoopClosed() ? "  (closed)" : ""));
  if (p.action("Close Loop", "Make the last keyframe meet the first so looping is seamless.")) {
    int i = Sequence_CloseLoop();
    setStatus(i >= 0 ? "Loop closed" : "Nothing to close");
  }
  if (p.action("Distribute Times Evenly", "Constant pacing between the first and last keyframe.")) {
    setStatus("%d keyframes re-timed", Sequence_DistributeTimes());
  }
  if (p.action("Scale Times x0.5 (faster)")) Sequence_ScaleTimes(0.5f);
  if (p.action("Scale Times x0.9")) Sequence_ScaleTimes(0.9f);
  if (p.action("Scale Times x1.1")) Sequence_ScaleTimes(1.1f);
  if (p.action("Scale Times x2 (slower)")) Sequence_ScaleTimes(2.0f);
  p.heading("Entity Lock");
  p.info("Locked keyframes", Fmt("%d", Sequence_LockedPoseCount()));
  if (p.action("Lock All to Follow Target", "Every keyframe rides the current follow target (Follow menu).")) {
    Entity t = FollowTarget();
    if (!game::exists(t)) setStatus("Set Follow to Player or Player's Vehicle first");
    else setStatus("%d keyframes locked", Sequence_ApplyLockToAll(t));
  }
  if (p.action("Bake Locked Poses to World", "Each locked keyframe keeps where it is NOW and stops riding the entity.")) {
    setStatus("%d keyframes baked", Sequence_BakeLocks());
  }
  if (p.action("Clear All Locks")) setStatus("%d locks cleared", Sequence_ClearAllLocks());
  p.heading("Move All Keyframes");
  // Sliders hold the total applied so far; each change moves every keyframe
  // by the difference (locked keyframes keep riding their entity).
  static float s_mx = 0, s_my = 0, s_mz = 0;
  float ox = s_mx, oy = s_my, oz = s_mz;
  if (p.slider("Move X / East (m)", &s_mx, -10000.0f, 10000.0f, 0.1f, "%+.1f", "Shift = 1 m steps.")) Sequence_TranslateAll(s_mx - ox, 0, 0);
  if (p.slider("Move Y / North (m)", &s_my, -10000.0f, 10000.0f, 0.1f, "%+.1f")) Sequence_TranslateAll(0, s_my - oy, 0);
  if (p.slider("Move Z / Up (m)", &s_mz, -1000.0f, 1000.0f, 0.1f, "%+.1f")) Sequence_TranslateAll(0, 0, s_mz - oz);
  if (p.action("Move Start to Camera", "Shift the whole sequence so keyframe 0 sits at the camera.")) {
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

void PageSequences(Page &p) {
  p.title = "Saved Sequences";
  if (p.action("New Sequence")) {
    char name[32];
    snprintf(name, sizeof(name), "Sequence %d", Sequence_Count() + 1);
    Sequence_New(name);
    setStatus("Created %s", name);
  }
  if (p.action("Save Active", "Writes SimpleCamera_Sequences\\<name>.json next to the .asi.")) {
    Sequence_SaveAll();
    setStatus("Saved");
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
  if (p.action("Reload from Disk", "Re-read SimpleCamera_Sequences (unsaved changes to the active one are lost).")) {
    Sequence_LoadAll();
    setStatus("Sequences reloaded from disk");
  }
  p.heading("Switch To");
  for (int i = 0; i < Sequence_Count(); ++i) {
    CameraSequence *s = Sequence_At(i);
    std::string label = Fmt("%s%s", s->name.c_str(), i == Sequence_ActiveIndex() ? "  (active)" : "");
    if (p.action(label.c_str(), "Make this the active sequence (the current one is saved first).",
                 Fmt("%d KF", (int)s->poses.size()).c_str()))
      Sequence_SetActive(i);
  }
}

void PageAutoDrive(Page &p) {
  p.title = "Auto Drive";
  bool on = autodrive::g_Enabled;
  if (p.toggle("Enabled", &on, "The AI drives your current vehicle, so the camera can film it."))
    on ? void(autodrive::g_Enabled = true) : autodrive::stop();
  static const char *dests[] = {"Go To Waypoint", "Drive Anywhere"};
  p.list("Destination", &autodrive::g_Mode, dests, 2, "Drive to your map waypoint, or wander the roads.");
  p.slider("Speed (m/s)", &autodrive::g_Speed, 1.0f, 60.0f, 1.0f, "%.0f", "Target speed for the AI.");
  p.action("Status", nullptr, autodrive::g_Enabled ? autodrive::status() : "Off");
}

void PageWorld(Page &p) {
  p.title = "World";
  p.toggle("Hide Player", &g_HidePlayer, "Hide your character while a camera is active.");
  p.submenu("Auto Drive", PageAutoDrive, "The AI drives your vehicle (to the waypoint or anywhere) while you film.");
  static const char *hudModes[] = {"Off", "While Camera Up", "Always"};
  p.list("Hide Game HUD", &g_HideGameHud, hudModes, 3,
         "Hide the game's HUD (minimap, prompts, notifications). Renders always hide it.");
  p.toggle("Stream Around Camera", &g_StreamAroundCamera, "Load the world (LODs, textures) around the camera instead of the player.");
  p.toggle("Freeze World", &g_FreezeWorld,
           "Freeze the world (method below). F toggles it while a camera is up (SimpleCamera.ini FreezeKey).");
  static const char *methods[] = {"Time Scale 0 (camera flies)", "Full Pause (camera holds)"};
  p.list("Freeze Method", &g_FreezeMethod, methods, 2,
         "Time Scale 0: the camera keeps flying; some things still crawl. Full Pause: the game's own pause, as photo mode: "
         "everything stops, effects too, but the game stops all scripts with it, so the camera holds its shot (screenshots "
         "work). F or the menu key resumes.");
  p.slider("Slow Motion", &g_WorldTimeScale, 0.05f, 1.0f, 0.05f, "%.2fx",
           "World speed; the camera keeps flying at full speed. Freeze World overrides it.");
  p.toggle("Info Overlay", &g_ShowInfoOverlay, "Position, rotation, FOV, time and weather, top right (overlay; not captured).");
  p.heading("Time");
  if (p.toggle("Hold Time of Day", &g_TimePaused, "Freeze the clock at the time below.") && g_TimePaused) {
    g_TimeHour = CLOCK::GET_CLOCK_HOURS();
    g_TimeMinute = CLOCK::GET_CLOCK_MINUTES();
  }
  bool timeChanged = false;
  timeChanged |= p.islider("Hour", &g_TimeHour, 0, 23, 1, "%02d");
  timeChanged |= p.islider("Minute", &g_TimeMinute, 0, 59, 1, "%02d");
  if (timeChanged) CLOCK::SET_CLOCK_TIME(g_TimeHour, g_TimeMinute, 0, FALSE);
  static const char *lapse[] = {"Off", "Slow", "Medium", "Fast"};
  p.list("Time-lapse", &g_TimelapseMode, lapse, 4, "Runs the clock fast: one game minute every 100 / 25 / 5 ms.");
  p.info("Game Clock", Fmt("%02d:%02d", CLOCK::GET_CLOCK_HOURS(), CLOCK::GET_CLOCK_MINUTES()));
  p.heading("Weather");
  static const char *modes[] = {"Game Decides", "Set Weather", "Blend Two (EXP)"};
  if (p.list("Weather", &g_WeatherMode, modes, 3, "Set Weather forces one weather and stops the weather cycle. Game Decides hands it back."))
    world::applyWeather();
  static std::vector<const char *> names;
  if (names.empty())
    for (int i = 0; i < world::weatherCount(); ++i) names.push_back(_strdup(world::weatherLabel(i)));
  if (p.list("Primary Weather", &g_Weather1Index, names.data(), (int)names.size()) && g_WeatherMode != 0)
    world::applyWeather();
  if (g_WeatherMode == 2) {
    p.list("Secondary Weather", &g_Weather2Index, names.data(), (int)names.size());
    p.slider("Blend", &g_WeatherBlend, 0.0f, 1.0f, 0.05f, "%.2f",
             "0 = all primary, 1 = all secondary. EXP: SET_CURR_WEATHER_STATE is unverified.");
  }
  uint32_t prev = MISC::GET_PREV_WEATHER_TYPE_HASH_NAME(), next = MISC::GET_NEXT_WEATHER_TYPE_HASH_NAME();
  const char *pn = world::weatherNameOf(prev), *nn = world::weatherNameOf(next);
  p.info("Game Weather", prev == next ? Fmt("%s", pn ? pn : Fmt("0x%08X", prev).c_str())
                                       : Fmt("%s -> %s", pn ? pn : Fmt("0x%08X", prev).c_str(),
                                             nn ? nn : Fmt("0x%08X", next).c_str()));
}

void PageVehicles(Page &p) {
  p.title = "Vehicle Clips";
  if (p.action("Record Vehicle", "Drive the car you're in; its path replays on the timeline. The menu key (or pad LB+RB) stops. Earlier clips replay around you while you drive.", "REC")) {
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
  p.heading("Clips");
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

void PageSettings(Page &p) {
  p.title = "Settings";
  p.toggle("Camera HUD Line", &g_ShowCamHud, "Status line at the bottom while flying (overlay; not captured).");
  p.info("IGCS Connector", IGCS_IsConnected() ? (IGCS_IsSessionActive() ? "session active" : "connected") : "not found");
  static const char *igcsWorld[] = {"Freeze World", "Slow to 1%", "Leave As Is"};
  p.list("IGCS Session World", &g_IgcsSessionWorld, igcsWorld, 3,
         "What the world does during an IGCS screenshot / DOF session. Freeze stops it completely; the camera stays live.");
  p.info("Mouse", input::mouseHookAlive() ? "low-level hook" : "gameplay camera fallback");
  if (p.action("Save Settings", "Writes SimpleCamera.ini next to the .asi.")) {
    settings::save();
    setStatus("Settings saved");
  }
  if (p.action("Reload Settings")) {
    settings::load();
    setStatus("Settings reloaded");
  }
  p.heading("Debug");
  bool pr = probe::enabled.load();
  if (p.toggle("Log World-Speed State", &pr,
               "Writes the game's time-scale entries, flags and frame time to SimpleCamera.log twice a second "
               "(from a side thread, so it keeps logging if the game pauses its scripts). For finding how photo mode "
               "stops the world.")) {
    probe::enabled = pr;
    game::log("probe: %s", pr ? "on" : "off");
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

} // namespace

// ---------------------------------------------------------------------------
//  Public
// ---------------------------------------------------------------------------
void init() {
  g_stack.clear();
  g_stack.push_back({PageMain, 0, 0});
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
  // Toggle: F5, or pad LB+RB pressed together.
  bool padCombo = input::padDown(0x0100) && input::padDown(0x0200) &&
                  (input::padPressed(0x0100) || input::padPressed(0x0200));
  if ((input::keyPressed(g_MenuKey) || padCombo) && game::now() >= g_IgnoreKeysUntil) {
    g_open = !g_open;
    if (!g_open) Sequence_SetEditingPose(-1);
  }
  // Pad LB+B leaves the camera straight away (menu closed).
  if (!g_open && g_FreeCamActive && input::padDown(0x0100) && input::padPressed(0x2000)) ExitCameras();
  g_MenuOpen = g_open;
  if (!g_open) return;
  blockGameInput(VH_BLOCK_KEYBOARD | VH_BLOCK_PAD_NAV);
  input::blockGame(input::kBlockKeys);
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
