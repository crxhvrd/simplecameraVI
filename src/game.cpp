// Simple Camera (ViceHook) - common game layer (see game.h).
#include "game.h"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <share.h>

namespace game {

namespace {
int g_units = 0; // 0 unknown (assume radians), 1 degrees, 2 radians
int g_degVotes = 0, g_radVotes = 0;
char g_dir[MAX_PATH] = {0};
LARGE_INTEGER g_freq{}, g_start{};

Vector3 dirFrom(const Vector3 &rot, bool degrees) {
  float k = degrees ? kDeg2Rad : 1.0f;
  float p = rot.x * k, y = rot.z * k;
  return vec(-sinf(y) * cosf(p), cosf(y) * cosf(p), sinf(p));
}
float dot(const Vector3 &a, const Vector3 &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
} // namespace

bool rotIsDegrees() { return g_units == 1; }

// Vote from the gameplay camera: whichever interpretation of its rotation
// points at the player is the right one. Same method as Kerosene.
void learnRotationUnits() {
  if (g_units != 0) return;
  if (!CAM::IS_GAMEPLAY_CAM_RENDERING()) return;
  Entity p = playerPed();
  if (!p.valid()) return;
  Vector3 cam = CAM::GET_GAMEPLAY_CAM_COORD();
  Vector3 rot = CAM::GET_GAMEPLAY_CAM_ROT(2);
  Vector3 tgt = coords(p);
  tgt.z += 0.4f;
  Vector3 d = vec(tgt.x - cam.x, tgt.y - cam.y, tgt.z - cam.z);
  float len = sqrtf(dot(d, d));
  if (len < 0.5f) return;
  d = vec(d.x / len, d.y / len, d.z / len);
  float dd = dot(dirFrom(rot, true), d), dr = dot(dirFrom(rot, false), d);
  if (fabsf(dd - dr) < 0.4f) return;
  if (dd > 0.8f && dd > dr) ++g_degVotes;
  if (dr > 0.8f && dr > dd) ++g_radVotes;
  if (g_degVotes >= 12 && g_degVotes > g_radVotes * 4) { g_units = 1; log("rotations are degrees"); }
  if (g_radVotes >= 12 && g_radVotes > g_degVotes * 4) { g_units = 2; log("rotations are radians"); }
}

Entity playerPed() { return PLAYER::PLAYER_PED_ID(); }
bool exists(const Entity &e) { return e.valid() && ENTITY::DOES_ENTITY_EXIST(e) != FALSE; }
Vector3 coords(const Entity &e) { return ENTITY::GET_ENTITY_COORDS(e, TRUE); }
Vector3 rotationDeg(const Entity &e) { return rotFromGame(ENTITY::GET_ENTITY_ROTATION(e, 2)); }
Vector3 worldToLocal(const Entity &e, const Vector3 &w) {
  return ENTITY::GET_OFFSET_FROM_ENTITY_GIVEN_WORLD_COORDS(e, w);
}
Vector3 localToWorld(const Entity &e, const Vector3 &l) {
  return ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(e, l);
}
Entity playerVehicle() {
  Entity p = playerPed();
  if (!p.valid()) return Entity{};
  return PED::GET_VEHICLE_PED_IS_USING(p, FALSE);
}

double now() {
  if (!g_freq.QuadPart) {
    QueryPerformanceFrequency(&g_freq);
    QueryPerformanceCounter(&g_start);
  }
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return double(t.QuadPart - g_start.QuadPart) / double(g_freq.QuadPart);
}

namespace {
float g_tickDt = 0.016f, g_tickWall = 0.016f;
int g_lastFrame = -1;
double g_lastWall = 0;
} // namespace

void beginTick() {
  int frame = MISC::GET_FRAME_COUNT();
  float ft = MISC::GET_FRAME_TIME();
  int n = g_lastFrame < 0 ? 1 : frame - g_lastFrame;
  if (n < 0 || n > 8) n = 1; // counter reset / long stall: one frame's worth
  g_lastFrame = frame;
  if (ft < 0.0f || ft > 0.1f) ft = 0.0f;
  g_tickDt = ft * float(n);
  if (g_tickDt > 0.25f) g_tickDt = 0.25f;
  double t = now();
  float w = g_lastWall > 0 ? float(t - g_lastWall) : 0.016f;
  g_lastWall = t;
  g_tickWall = w < 0.0f ? 0.0f : (w > 0.1f ? 0.1f : w);
  // Every 30 s: how many game frames a tick spans (1.0 = we run every frame).
  static int s_ticks = 0, s_frames = 0;
  static double s_reportAt = 0;
  ++s_ticks;
  s_frames += n;
  if (s_reportAt == 0) s_reportAt = t + 30.0;
  if (t >= s_reportAt) {
    log("timing: %.2f game frames per script tick (%d ticks, %d frames in 30 s), frame time %.4f", s_ticks ? double(s_frames) / s_ticks : 0.0,
        s_ticks, s_frames, ft);
    s_ticks = s_frames = 0;
    s_reportAt = t + 30.0;
  }
}

float tickDt() { return g_tickDt; }
float tickWallDt() { return g_tickWall; }

bool worldToScreen(const Vector3 &w, float *sx, float *sy) {
  static bool nativeWorked = false;
  static int nativeFails = 0;
  if (nativeFails < 600) {
    alignas(16) float x[4] = {}, y[4] = {};
    BOOL on = GRAPHICS::GET_SCREEN_COORD_FROM_WORLD_COORD(
        w, reinterpret_cast<Any>(x), reinterpret_cast<Any>(y));
    if (on && x[0] >= 0.f && x[0] <= 1.f && y[0] >= 0.f && y[0] <= 1.f) {
      nativeWorked = true;
      *sx = x[0];
      *sy = y[0];
      return true;
    }
    if (nativeWorked) return false; // native works: the point is off screen
    ++nativeFails;
  }
  // Own projection from the rendered camera (vertical FOV, as in GTA V).
  Vector3 cam = CAM::GET_FINAL_RENDERED_CAM_COORD();
  Vector3 rot = rotFromGame(CAM::GET_FINAL_RENDERED_CAM_ROT(2));
  float fov = CAM::GET_FINAL_RENDERED_CAM_FOV();
  if (!(fov > 1.f && fov < 170.f)) fov = 50.f;
  float yaw = rot.z * kDeg2Rad, pitch = rot.x * kDeg2Rad, roll = rot.y * kDeg2Rad;
  float cp = cosf(pitch), sp = sinf(pitch), cyw = cosf(yaw), syw = sinf(yaw);
  float cr = cosf(roll), sr = sinf(roll);
  Vector3 fwd = vec(-syw * cp, cyw * cp, sp);
  Vector3 right = vec(cyw * cr + syw * sp * sr, syw * cr - cyw * sp * sr, cp * sr);
  Vector3 up = vec(-cyw * sr + syw * sp * cr, -syw * sr - cyw * sp * cr, cp * cr);
  Vector3 d = vec(w.x - cam.x, w.y - cam.y, w.z - cam.z);
  float zf = dot(d, fwd);
  if (zf < 0.1f) return false;
  RECT rc{};
  float aspect = 16.f / 9.f;
  HWND fg = GetForegroundWindow();
  if (fg && GetClientRect(fg, &rc) && rc.bottom > 64)
    aspect = float(rc.right) / float(rc.bottom);
  float t = tanf(fov * 0.5f * kDeg2Rad);
  float px = dot(d, right) / (zf * t * aspect);
  float py = dot(d, up) / (zf * t);
  *sx = 0.5f + px * 0.5f;
  *sy = 0.5f - py * 0.5f;
  return *sx >= 0.f && *sx <= 1.f && *sy >= 0.f && *sy <= 1.f;
}

const char *pluginDir() {
  if (!g_dir[0]) {
    HMODULE m = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(&pluginDir), &m);
    GetModuleFileNameA(m, g_dir, MAX_PATH);
    char *s = strrchr(g_dir, '\\');
    if (s) s[1] = 0;
  }
  return g_dir;
}

void log(const char *fmt, ...) {
  char msg[1024];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  static FILE *f = nullptr;
  if (!f) {
    char path[MAX_PATH];
    snprintf(path, sizeof(path), "%sSimpleCamera.log", pluginDir());
    // Append: a ViceHook hot reload starts a new instance, and the lines from
    // before it are the ones that explain why you reloaded.
    f = _fsopen(path, "a", _SH_DENYNO);
    if (f) fprintf(f, "\n");
  }
  if (f) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(f, "[%02d:%02d:%02d.%03d] %s\n", st.wHour, st.wMinute, st.wSecond,
            st.wMilliseconds, msg);
    fflush(f);
  }
}

} // namespace game
