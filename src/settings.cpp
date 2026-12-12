// Simple Camera (ViceHook) - settings in SimpleCamera.ini next to the .asi.
#include "autodrive.h"
#include "camdrive.h"
#include "camera.h"
#include "menu.h"
#include "phonecam.h"
#include "sequence.h"
#include "world.h"
#include "render.h"
#include <vector>
#include <cstdio>
#include <cstdlib>

namespace settings {

namespace {
enum Kind { F, I, B };
struct Entry { const char *section, *key; Kind kind; void *ptr; };

const Entry kEntries[] = {
    {"UI", "MenuPosX", F, &menu::g_MenuPosX},
    {"UI", "MenuPosY", F, &menu::g_MenuPosY},
    {"UI", "MenuScale", F, &menu::g_MenuScale},
    {"UI", "AccentR", I, &menu::g_MenuAccentR}, {"UI", "AccentG", I, &menu::g_MenuAccentG},
    {"UI", "AccentB", I, &menu::g_MenuAccentB},
    {"UI", "BgR", I, &menu::g_MenuBgR}, {"UI", "BgG", I, &menu::g_MenuBgG}, {"UI", "BgB", I, &menu::g_MenuBgB},
    {"UI", "TextR", I, &menu::g_MenuTextR}, {"UI", "TextG", I, &menu::g_MenuTextG},
    {"UI", "TextB", I, &menu::g_MenuTextB},
    {"UI", "SelR", I, &menu::g_MenuSelR}, {"UI", "SelG", I, &menu::g_MenuSelG}, {"UI", "SelB", I, &menu::g_MenuSelB},
    {"UI", "SelTextR", I, &menu::g_MenuSelTextR}, {"UI", "SelTextG", I, &menu::g_MenuSelTextG},
    {"UI", "SelTextB", I, &menu::g_MenuSelTextB},
    {"Camera", "Speed", F, &g_CamSpeed},
    {"Camera", "Sensitivity", F, &g_CamSensitivity},
    {"Camera", "InvertMouseY", B, &g_InvertMouseY},
    {"Camera", "RollSpeed", F, &g_RollSpeed},
    {"Camera", "ZoomSpeed", F, &g_ZoomSpeed},
    {"Camera", "QuaternionEngine", B, &g_RotationEngine},
    {"Camera", "LockHeight", B, &g_LockHeight},
    {"Camera", "RememberPosition", B, &g_RememberCamPosition},
    {"Camera", "ShowHud", B, &g_ShowCamHud},
    {"Camera", "SmoothDrive", B, &camdrive::g_Enabled},
    {"Phone", "Enabled", B, &phone::g_Enabled},
    {"Phone", "Port", I, &phone::g_Port},
    {"Phone", "AllowNetwork", B, &phone::g_Network},
    {"Phone", "Scale", F, &phone::g_Scale},
    {"Phone", "Smoothing", F, &phone::g_Smoothing},
    {"Phone", "LevelHorizon", B, &phone::g_LockRoll},
    {"Phone", "RollTurn", I, &phone::g_RollTurn},
    {"Phone", "ZoomFromPhone", B, &phone::g_UsePhoneFov},
    {"Phone", "RecordRate", F, &phone::g_RecordRate},
    {"Phone", "StreamBufferMs", F, &phone::g_Latency},
    {"Phone", "MoveMode", I, &phone::g_MoveMode},
    {"Phone", "MaxSpeed", F, &phone::g_MaxSpeed},
    {"AutoDrive", "Destination", I, &autodrive::g_Mode},
    {"AutoDrive", "Speed", F, &autodrive::g_Speed},
    {"Drone", "Enabled", B, &g_DroneMode},
    {"Drone", "Drag", F, &g_DroneDrag},
    {"Drone", "Acceleration", F, &g_DroneAcceleration},
    {"Drone", "Gravity", F, &g_DroneGravity},
    {"Drone", "Banking", F, &g_DroneBanking},
    {"Drone", "RotSmoothing", F, &g_DroneRotSmoothing},
    {"Drone", "FovSmoothing", F, &g_DroneFovSmoothing},
    {"Follow", "Mode", I, &g_FollowMode},
    {"Follow", "Rigid", B, &g_FollowRigidMode},
    {"Shake", "Enabled", B, &g_ShakeEnabled},
    {"Shake", "Preset", I, &g_ShakePreset},
    {"Shake", "Amp", F, &g_ShakeAmp},
    {"Shake", "Freq", F, &g_ShakeFreq},
    {"Shake", "SpeedAmp", F, &g_ShakeSpeedAmpCoupling},
    {"Shake", "SpeedFreq", F, &g_ShakeSpeedFreqCoupling},
    {"Shake", "RotWeight", F, &g_ShakeRotWeight},
    {"Shake", "PosWeight", F, &g_ShakePosWeight},
    {"Shake", "StopWhenStill", B, &g_ShakeStopWhenStill},
    {"World", "HidePlayer", B, &g_HidePlayer},
    {"World", "HideGameHud", I, &g_HideGameHud},
    {"World", "StreamAroundCamera", B, &g_StreamAroundCamera},
    {"World", "ShowInfoOverlay", B, &g_ShowInfoOverlay},
    {"World", "IgcsSessionWorld", I, &g_IgcsSessionWorld},
    {"World", "FreezeMethod", I, &g_FreezeMethod},
    {"Sequence", "ShowMarkers", B, &g_SequenceShowMarkers},
    {"Sequence", "TimeLabels", I, &g_SeqTimeLabelMode},
    {"Render", "Fps", F, &render::g_Fps},
    {"Render", "FlushFrames", I, &render::g_FlushFrames},
    {"Render", "BlurSamples", I, &render::g_BlurSamples},
    {"Render", "Format", I, &render::g_Format},
    {"Render", "JpegQuality", I, &render::g_JpegQuality},
    {"Render", "HighlightBoost", F, &render::g_HighlightBoost},
    {"Keys", "MenuKey", I, &menu::g_MenuKey},
    {"Keys", "FreezeKey", I, &g_FreezeKey},
    {"Keys", "AddKeyframe", I, &g_SeqHotkeyAdd},
    {"Keys", "PlayPause", I, &g_SeqHotkeyPlay},
    {"Keys", "Stop", I, &g_SeqHotkeyStop},
    {"Keys", "NextKeyframe", I, &g_SeqHotkeyNext},
};

// The built-in values, captured before the ini is read (Reset to Defaults).
struct Saved { float f; int i; bool b; };
std::vector<Saved> g_defaults;

void IniPath(char *out, size_t n) { snprintf(out, n, "%sSimpleCamera.ini", game::pluginDir()); }
} // namespace

void captureDefaults() {
  g_defaults.clear();
  for (const Entry &e : kEntries) {
    Saved s{};
    switch (e.kind) {
    case F: s.f = *(float *)e.ptr; break;
    case I: s.i = *(int *)e.ptr; break;
    case B: s.b = *(bool *)e.ptr; break;
    }
    g_defaults.push_back(s);
  }
}

void resetDefaults() {
  if (g_defaults.size() != sizeof(kEntries) / sizeof(kEntries[0])) return;
  for (size_t k = 0; k < g_defaults.size(); ++k) {
    const Entry &e = kEntries[k];
    switch (e.kind) {
    case F: *(float *)e.ptr = g_defaults[k].f; break;
    case I: *(int *)e.ptr = g_defaults[k].i; break;
    case B: *(bool *)e.ptr = g_defaults[k].b; break;
    }
  }
}

void load() {
  char path[MAX_PATH];
  IniPath(path, sizeof(path));
  if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) return;
  for (const Entry &e : kEntries) {
    char buf[64];
    if (!GetPrivateProfileStringA(e.section, e.key, "", buf, sizeof(buf), path) || !buf[0]) continue;
    switch (e.kind) {
    case F: *(float *)e.ptr = (float)atof(buf); break;
    case I: *(int *)e.ptr = (int)strtol(buf, nullptr, 0); break;
    case B: *(bool *)e.ptr = atoi(buf) != 0; break;
    }
  }
  game::log("settings: loaded %s", path);
}

void save() {
  char path[MAX_PATH];
  IniPath(path, sizeof(path));
  for (const Entry &e : kEntries) {
    char buf[64];
    switch (e.kind) {
    case F: snprintf(buf, sizeof(buf), "%.4g", *(float *)e.ptr); break;
    case I:
      if (e.section[0] == 'K') snprintf(buf, sizeof(buf), "0x%02X", *(int *)e.ptr); // virtual-key codes
      else snprintf(buf, sizeof(buf), "%d", *(int *)e.ptr);
      break;
    case B: snprintf(buf, sizeof(buf), "%d", *(bool *)e.ptr ? 1 : 0); break;
    }
    WritePrivateProfileStringA(e.section, e.key, buf, path);
  }
}

} // namespace settings
