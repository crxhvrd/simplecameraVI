// Simple Camera (ViceHook) - vehicle clips (see vehicleclip.h).
//
// Recording samples the driven vehicle's position and Euler rotation (the game
// has no GET_ENTITY_VELOCITY / quaternion getter on the plugin side; velocity is
// taken from the path itself). Replay puts every clip's car where its clip says
// at timeline time t, on the real recorded car while it exists, else on a
// spawned plain-model ghost.
#include "vehicleclip.h"
#include "camera.h"
#include "draw.h"
#include "input.h"
#include "menu.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using game::vec;

namespace {

// GET_ENTITY_MODEL as the game returns it: a 64-bit model key (the SDK wrapper
// truncates to 32 bits). Same id Kerosene uses; spawnVehicle takes this key.
constexpr uint64_t kGetEntityModel = 0x6DEF2C9A2589560Cull;

struct Sample {
  float t;
  float px, py, pz;
  float pitch, roll, yaw; // degrees
};

struct Clip {
  std::vector<Sample> samples;
  uint64_t model = 0;
  VehicleClipSettings st{};
  Entity actor;            // the car the clip drives (real recorded car or ghost)
  bool actorIsGhost = false;
  double ghostRetryAt = 0; // spawn attempt throttle
  int collision = -1;      // what we last set: -1 untouched, 0 none at all, 1 on, 2 off (plain)
  bool touched = false;    // we've driven it (needs a release)
  bool loggedGhost = false;
};

std::vector<Clip> g_clips;
bool g_recording = false;
Entity g_recVehicle;
float g_recTime = 0, g_lastSampleT = 0;
std::vector<Sample> g_recSamples;
uint64_t g_recModel = 0;
const float kMaxRecordSeconds = 180.0f;
bool g_recSavedFreeze = false; // Freeze World is lifted while you drive a take

float wrap180(float a) {
  while (a > 180.0f) a -= 360.0f;
  while (a <= -180.0f) a += 360.0f;
  return a;
}

VehicleClipSettings DefaultSettings() {
  VehicleClipSettings s{};
  s.enabled = true;
  s.speed = 1.0f;
  s.offset = 0.0f;
  s.lights = 0;
  s.engineOn = true;
  s.mode = 0;
  s.label[0] = 0;
  return s;
}

uint64_t ModelOf(const Entity &e) { return e.valid() ? vh::invoke<uint64_t>(kGetEntityModel, e) : 0; }

Sample SampleOf(const Entity &veh, float t) {
  Sample s{};
  s.t = t;
  Vector3 p = game::coords(veh);
  Vector3 r = game::rotationDeg(veh);
  s.px = p.x; s.py = p.y; s.pz = p.z;
  s.pitch = r.x; s.roll = r.y; s.yaw = r.z;
  return s;
}

int LowerIndex(const std::vector<Sample> &S, float t) {
  int lo = 0, hi = (int)S.size() - 1;
  if (hi <= 0 || t <= S[0].t) return 0;
  if (t >= S[hi].t) return hi;
  while (lo < hi) {
    int mid = (lo + hi + 1) / 2;
    if (S[mid].t <= t) lo = mid;
    else hi = mid - 1;
  }
  return lo;
}

Sample At(const std::vector<Sample> &S, float t) {
  int i = LowerIndex(S, t);
  Sample a = S[i];
  if (i + 1 < (int)S.size()) {
    const Sample &b = S[i + 1];
    float span = b.t - a.t;
    float u = span > 1e-5f ? (t - a.t) / span : 0.0f;
    u = std::max(0.0f, std::min(1.0f, u));
    a.px += u * (b.px - a.px);
    a.py += u * (b.py - a.py);
    a.pz += u * (b.pz - a.pz);
    a.pitch += u * wrap180(b.pitch - a.pitch);
    a.roll += u * wrap180(b.roll - a.roll);
    a.yaw = wrap180(a.yaw + u * wrap180(b.yaw - a.yaw));
    a.t = t;
  }
  return a;
}

float Length(const Clip &c) { return c.samples.empty() ? 0.0f : c.samples.back().t; }

// Path velocity (m/s, clip time) from a centred difference over 0.1 s.
Vector3 VelocityAt(const std::vector<Sample> &S, float t) {
  const float h = 0.05f;
  float t0 = std::max(S.front().t, t - h), t1 = std::min(S.back().t, t + h);
  if (t1 - t0 < 1e-3f) return vec(0, 0, 0);
  Sample a = At(S, t0), b = At(S, t1);
  float d = t1 - t0;
  return vec((b.px - a.px) / d, (b.py - a.py) / d, (b.pz - a.pz) / d);
}

void DeleteEntity(Entity &e) {
  if (!game::exists(e)) { e = Entity{}; return; }
  ENTITY::SET_ENTITY_AS_MISSION_ENTITY(e, TRUE, TRUE);
  Entity ref = e;
  VEHICLE::DELETE_VEHICLE(reinterpret_cast<Any>(&ref));
  if (ENTITY::DOES_ENTITY_EXIST(e)) {
    ref = e;
    ENTITY::DELETE_ENTITY(reinterpret_cast<Any>(&ref));
  }
  e = Entity{};
}

void ReleaseClip(Clip &c) {
  if (c.touched && game::exists(c.actor)) {
    if (c.collision == 0) {
      ENTITY::SET_ENTITY_COMPLETELY_DISABLE_COLLISION(c.actor, TRUE, TRUE);
      ENTITY::SET_ENTITY_HAS_GRAVITY(c.actor, TRUE);
    }
    if (c.collision == 0 || c.collision == 2) ENTITY::SET_ENTITY_COLLISION(c.actor, TRUE, TRUE, FALSE);
    VEHICLE::SET_VEHICLE_HANDBRAKE(c.actor, FALSE);
    ENTITY::SET_ENTITY_VELOCITY(c.actor, vec(0, 0, 0));
    VEHICLE::SET_VEHICLE_LIGHTS(c.actor, 0);
  }
  c.collision = -1;
  c.touched = false;
}

// The car this clip drives: the recorded car while it exists, else a ghost of
// the plain model (spawned once; retried every 5 s if the game refuses).
bool EnsureActor(Clip &c) {
  if (game::exists(c.actor)) return true;
  c.actor = Entity{};
  c.collision = -1;
  c.touched = false;
  if (!c.model || c.samples.size() < 2 || game::now() < c.ghostRetryAt) return false;
  c.ghostRetryAt = game::now() + 5.0;
  const Sample &s0 = c.samples[0];
  Vehicle v;
  // spawnVehicle waits a few frames (scriptWait) inside: fine on our fiber.
  if (!spawnVehicle(c.model, vec(s0.px, s0.py, s0.pz), game::rotToGame(0, 0, s0.yaw).z, &v) || !v.valid()) {
    game::log("vehicle clip: ghost spawn of model 0x%016llX failed", (unsigned long long)c.model);
    return false;
  }
  ENTITY::SET_ENTITY_AS_MISSION_ENTITY(v, TRUE, TRUE);
  ENTITY::SET_ENTITY_VISIBLE(v, TRUE);
  c.actor = v;
  c.actorIsGhost = true;
  game::log("vehicle clip: ghost spawned (model 0x%016llX)", (unsigned long long)c.model);
  return true;
}

// What the car may touch: kOn, kOff (SET_ENTITY_COLLISION off; parked and
// scrub frames) or kNone. kNone ("Exact, no collision") also takes
// SET_ENTITY_COMPLETELY_DISABLE_COLLISION and gravity, since collision off
// alone still let traffic, peds and props hit the car. That native corrupts
// physics (and can crash near roofs) when toggled back and forth, so it is set
// once and only undone when the clip is released or its mode changes.
enum { kNone = 0, kOn = 1, kOff = 2 };
void SetCollision(Clip &c, int want) {
  if (c.collision == want) return;
  if (c.collision == kNone) { // leaving "no collision": once
    ENTITY::SET_ENTITY_COMPLETELY_DISABLE_COLLISION(c.actor, TRUE, TRUE);
    ENTITY::SET_ENTITY_HAS_GRAVITY(c.actor, TRUE);
  }
  if (want == kNone) {
    ENTITY::SET_ENTITY_COMPLETELY_DISABLE_COLLISION(c.actor, FALSE, TRUE);
    ENTITY::SET_ENTITY_HAS_GRAVITY(c.actor, FALSE);
  }
  ENTITY::SET_ENTITY_COLLISION(c.actor, want == kOn ? TRUE : FALSE, TRUE, FALSE);
  c.collision = want;
  if (want == kNone && !c.loggedGhost) {
    c.loggedGhost = true;
    game::log("vehicle clip: no collision (game reports disabled: %s)",
              ENTITY::GET_ENTITY_COLLISION_DISABLED(c.actor) ? "yes" : "no");
  }
}

void ApplyClip(Clip &c, float t, bool playing) {
  if (!c.st.enabled || c.samples.size() < 2) {
    if (c.touched) ReleaseClip(c);
    return;
  }
  if (!EnsureActor(c)) return;
  const Entity &veh = c.actor;

  float len = Length(c);
  float speed = c.st.speed > 0.01f ? c.st.speed : 1.0f;
  float local = (t - c.st.offset) * speed;
  bool moving = playing && local > 0.0f && local < len;
  local = std::max(0.0f, std::min(len, local));
  Sample s = At(c.samples, local);
  Vector3 target = vec(s.px, s.py, s.pz);
  Vector3 rot = game::rotToGame(s.pitch, s.roll, s.yaw);

  if (!c.touched) {
    ENTITY::SET_ENTITY_AS_MISSION_ENTITY(veh, TRUE, TRUE);
    c.touched = true;
  }
  int lights = c.st.lights == 1 ? 2 : (c.st.lights == 2 ? 1 : 0); // 0 game, 1 off, 2 on
  VEHICLE::SET_VEHICLE_LIGHTS(veh, lights);
  VEHICLE::SET_VEHICLE_ENGINE_ON(veh, c.st.engineOn ? TRUE : FALSE, TRUE, FALSE);

  Vector3 vel = moving ? VelocityAt(c.samples, local) : vec(0, 0, 0);
  vel.x *= speed; vel.y *= speed; vel.z *= speed;

  // An empty car brakes itself: that fought every push and made it lag.
  VEHICLE::SET_VEHICLE_HANDBRAKE(veh, FALSE);

  if (c.st.mode == 0 && moving) {
    // Physics: collision on, driven by velocity so the wheels roll and the
    // suspension works. Aim a frame ahead (the push lands on the next physics
    // step), pull firmly onto the path, and set only the heading: pitch and
    // roll stay the suspension's, so the body isn't snapped every frame.
    SetCollision(c, kOn);
    float ahead = std::min(len, local + MISC::GET_FRAME_TIME() * speed); // the next physics step
    Sample sa = At(c.samples, ahead);
    Vector3 cur = game::coords(veh);
    float ex = sa.px - cur.x, ey = sa.py - cur.y, ez = sa.pz - cur.z;
    float err = sqrtf(ex * ex + ey * ey + ez * ez);
    if (err > 3.0f) {
      ENTITY::SET_ENTITY_COORDS_NO_OFFSET(veh, target, FALSE, FALSE, FALSE, 0.0f);
      ENTITY::SET_ENTITY_ROTATION(veh, rot, 2, FALSE);
      ex = ey = ez = 0.0f;
    } else {
      Vector3 now = game::rotationDeg(veh);
      float dyaw = wrap180(s.yaw - now.z);
      if (fabsf(dyaw) > 0.5f) ENTITY::SET_ENTITY_ROTATION(veh, game::rotToGame(now.x, now.y, s.yaw), 2, FALSE);
    }
    const float k = 6.0f; // 1/s
    ENTITY::SET_ENTITY_VELOCITY(veh, vec(vel.x + ex * k, vel.y + ey * k, vel.z + ez * k * 0.5f));
  } else {
    // Exact (and every parked / scrub frame): placed on the path every frame,
    // with the path's velocity so motion carries between script ticks.
    // Mode 2 keeps collision (it shoves what it drives through); 1 has none.
    SetCollision(c, c.st.mode == 1 ? kNone : (c.st.mode == 2 && moving ? kOn : kOff));
    ENTITY::SET_ENTITY_COORDS_NO_OFFSET(veh, target, FALSE, FALSE, FALSE, 0.0f);
    ENTITY::SET_ENTITY_ROTATION(veh, rot, 2, FALSE);
    ENTITY::SET_ENTITY_VELOCITY(veh, vel);
  }
}

const uint32_t kClipColors[] = {0xFF9A3CFF, 0x3CC8FFFF, 0x7CFF6BFF, 0xFF5FA8FF, 0xFFE14DFF, 0xB98CFFFF};

void SetColorAlpha(uint32_t &c, int a) { c = (c & 0xFFFFFF00u) | uint32_t(a & 255); }

} // namespace

int g_VehicleClipSampleHz = 30;

// ============================================================
//  Recording
// ============================================================
bool VehicleClip_StartRecording() {
  if (g_recording) return true;
  Entity ped = game::playerPed();
  Entity veh = game::playerVehicle();
  if (!game::exists(veh)) {
    menu::setStatus("Get in a vehicle and drive it to record");
    return false;
  }
  for (const Clip &c : g_clips)
    if (c.actor == veh) {
      menu::setStatus("This car already has a clip: delete that clip or use another car");
      return false;
    }
  g_recVehicle = veh;
  g_recModel = ModelOf(veh);
  g_recSamples.clear();
  g_recTime = 0;
  g_lastSampleT = 0;
  g_recSamples.push_back(SampleOf(veh, 0.0f));
  g_recording = true;
  g_recSavedFreeze = g_FreezeWorld;
  g_FreezeWorld = false;
  FreeCam_SuspendForDrive();
  game::log("vehicle clip: recording model 0x%016llX (ped in seat: %s)", (unsigned long long)g_recModel,
            VEHICLE::GET_PED_IN_VEHICLE_SEAT(veh, -1) == ped ? "driver" : "other/unknown");
  return true;
}

void VehicleClip_StopRecording() {
  if (!g_recording) return;
  g_recording = false;
  if (g_recSamples.size() >= 2) {
    Clip c;
    c.samples = g_recSamples;
    c.model = g_recModel;
    c.st = DefaultSettings();
    c.actor = g_recVehicle; // the real car replays its own clip
    c.actorIsGhost = false;
    g_clips.push_back(c);
    game::log("vehicle clip %d: %zu samples, %.1f s", (int)g_clips.size(), g_recSamples.size(), g_recTime);
    menu::setStatus("Vehicle %d recorded: %.1f s", (int)g_clips.size(), g_recTime);
  }
  g_recSamples.clear();
  g_FreezeWorld = g_recSavedFreeze;
  FreeCam_ResumeAfterDrive();
}

bool VehicleClip_IsRecording() { return g_recording; }

void VehicleClip_RecordTick() {
  if (!g_recording) return;
  if (!game::exists(g_recVehicle)) {
    VehicleClip_StopRecording();
    return;
  }
  // Every game frame since the last tick: frames the script didn't run on used
  // to be dropped from the clip's clock, so takes replayed fast and jerky.
  g_recTime += game::tickDt();
  float minInterval = g_VehicleClipSampleHz > 0 ? 1.0f / g_VehicleClipSampleHz : 0.0f;
  if (g_recTime - g_lastSampleT >= minInterval - 1e-6f) {
    g_recSamples.push_back(SampleOf(g_recVehicle, g_recTime));
    g_lastSampleT = g_recTime;
  }
  // Earlier clips drive around you on the same clock.
  for (Clip &c : g_clips) ApplyClip(c, g_recTime, true);
  if (g_recTime >= kMaxRecordSeconds) VehicleClip_StopRecording();
}

void VehicleClip_DrawRecordingBanner() {
  if (!g_recording) return;
  char buf[160];
  snprintf(buf, sizeof(buf), "REC  vehicle %d   %.1f s   drive; %s (or pad %s) stops", (int)g_clips.size() + 1,
           g_recTime, menu::g_MenuKey == VK_F1 ? "F1" : "the menu key", menu::padComboName());
  float size = 0.022f, w = draw::textWidth(buf, size) + draw::px(32);
  draw::rect(0.5f - w * 0.5f, 0.06f - size, w, size * 2.0f, 0x200008C0);
  draw::rect(0.5f - w * 0.5f, 0.06f - size, draw::px(4), size * 2.0f, 0xFF3040FF);
  draw::text(buf, 0.5f, 0.06f, size, 0xFFFFFFFF, 1);
}

// ============================================================
//  Replay
// ============================================================
void VehicleClip_ApplyAtTime(float t, bool playing) {
  if (g_recording) return;
  for (Clip &c : g_clips) ApplyClip(c, t, playing);
}

void VehicleClip_Release() {
  for (Clip &c : g_clips) ReleaseClip(c);
}

void VehicleClip_DespawnGhosts() {
  for (Clip &c : g_clips) {
    ReleaseClip(c);
    if (c.actorIsGhost) {
      DeleteEntity(c.actor);
      c.actorIsGhost = false;
      c.ghostRetryAt = 0;
    }
  }
}

// ============================================================
//  Path overlay
// ============================================================
void VehicleClip_DrawPath(float currentTime, bool playing) {
  for (int ci = 0; ci < (int)g_clips.size(); ++ci) {
    const Clip &c = g_clips[ci];
    if (c.samples.size() < 2) continue;
    uint32_t col = kClipColors[ci % 6];
    SetColorAlpha(col, c.st.enabled ? (playing ? 90 : 170) : 50);
    int n = (int)c.samples.size();
    int step = std::max(1, n / 150);
    for (int i = step; i < n; i += step) {
      const Sample &a = c.samples[i - step], &b = c.samples[i];
      draw::worldLine(vec(a.px, a.py, a.pz + 0.3f), vec(b.px, b.py, b.pz + 0.3f), col, 2.0f);
    }
    const Sample &s0 = c.samples.front(), &s1 = c.samples.back();
    draw::worldDot(vec(s0.px, s0.py, s0.pz + 0.3f), 10.0f, 0x40E070E0);
    draw::worldDot(vec(s1.px, s1.py, s1.pz + 0.3f), 10.0f, 0xE04040E0);
    char label[48];
    VehicleClip_GetLabel(ci, label, sizeof(label));
    draw::worldText(vec(s0.px, s0.py, s0.pz + 1.6f), label, 0.017f, col | 0xFF);
    // Playhead
    float speed = c.st.speed > 0.01f ? c.st.speed : 1.0f;
    float local = std::max(0.0f, std::min(Length(c), (currentTime - c.st.offset) * speed));
    Sample p = At(c.samples, local);
    draw::worldDot(vec(p.px, p.py, p.pz + 0.3f), 9.0f, 0xFFDC00E6);
  }
}

// ============================================================
//  Data
// ============================================================
bool VehicleClip_HasData() {
  for (const Clip &c : g_clips)
    if (c.st.enabled && c.samples.size() >= 2) return true;
  return false;
}

float VehicleClip_Duration() {
  float d = g_recording ? g_recTime : 0.0f;
  for (const Clip &c : g_clips) {
    if (!c.st.enabled || c.samples.size() < 2) continue;
    float speed = c.st.speed > 0.01f ? c.st.speed : 1.0f;
    d = std::max(d, c.st.offset + Length(c) / speed);
  }
  return d;
}

int VehicleClip_Count() { return (int)g_clips.size(); }
int VehicleClip_SampleCount(int i) { return (i >= 0 && i < (int)g_clips.size()) ? (int)g_clips[i].samples.size() : 0; }
float VehicleClip_Length(int i) { return (i >= 0 && i < (int)g_clips.size()) ? Length(g_clips[i]) : 0.0f; }

void VehicleClip_DeleteClip(int i) {
  if (i < 0 || i >= (int)g_clips.size()) return;
  Clip &c = g_clips[i];
  ReleaseClip(c);
  if (c.actorIsGhost) DeleteEntity(c.actor);
  g_clips.erase(g_clips.begin() + i);
}

void VehicleClip_Clear() {
  VehicleClip_DespawnGhosts();
  VehicleClip_Release();
  g_clips.clear();
}

bool VehicleClip_GetSettings(int i, VehicleClipSettings *out) {
  if (i < 0 || i >= (int)g_clips.size() || !out) return false;
  *out = g_clips[i].st;
  return true;
}

void VehicleClip_SetSettings(int i, const VehicleClipSettings *in) {
  if (i < 0 || i >= (int)g_clips.size() || !in) return;
  g_clips[i].st = *in;
}

void VehicleClip_GetLabel(int i, char *out, int n) {
  if (i < 0 || i >= (int)g_clips.size()) { snprintf(out, n, "-"); return; }
  if (g_clips[i].st.label[0]) snprintf(out, n, "%s", g_clips[i].st.label);
  else snprintf(out, n, "Vehicle %d", i + 1);
}

const char *VehicleClip_ActorState(int i) {
  if (i < 0 || i >= (int)g_clips.size()) return "-";
  const Clip &c = g_clips[i];
  if (!game::exists(c.actor)) return c.model ? "ghost on next use" : "none";
  return c.actorIsGhost ? "ghost (plain model)" : "recorded car";
}

bool VehicleClip_OwnsEntity(const Entity &e) {
  if (!e.valid()) return false;
  for (const Clip &c : g_clips)
    if (c.actor == e) return true;
  return e == g_recVehicle && g_recording;
}

// ============================================================
//  JSON (inside the sequence file)
// ============================================================
void VehicleClip_WriteClipsJson(FILE *f) {
  fprintf(f, "  \"sampleHz\": %d,\n  \"clips\": [\n", g_VehicleClipSampleHz);
  for (size_t ci = 0; ci < g_clips.size(); ++ci) {
    const Clip &c = g_clips[ci];
    std::string label;
    for (const char *p = c.st.label; *p; ++p)
      if (*p != '"' && *p != '\\') label.push_back(*p);
    fprintf(f,
            "    {\"label\":\"%s\",\"model\":\"0x%016llX\",\"enabled\":%d,\"speed\":%.4f,\"offset\":%.3f,"
            "\"lights\":%d,\"engine\":%d,\"mode\":%d,\n     \"samples\":[",
            label.c_str(), (unsigned long long)c.model, c.st.enabled ? 1 : 0, c.st.speed, c.st.offset,
            c.st.lights, c.st.engineOn ? 1 : 0, c.st.mode);
    for (size_t i = 0; i < c.samples.size(); ++i) {
      const Sample &s = c.samples[i];
      fprintf(f, "%s%.3f,%.3f,%.3f,%.3f,%.2f,%.2f,%.2f", i ? "," : "", s.t, s.px, s.py, s.pz, s.pitch, s.roll,
              s.yaw);
      if (i % 8 == 7) fprintf(f, "\n      ");
    }
    fprintf(f, "]}%s\n", ci + 1 < g_clips.size() ? "," : "");
  }
  fprintf(f, "  ],\n");
}

namespace {
const char *Ws(const char *p, const char *end) {
  while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) ++p;
  return p;
}
// Value position for "key" within [base, end), or null.
const char *Key(const char *base, const char *end, const char *key) {
  char pat[40];
  snprintf(pat, sizeof(pat), "\"%s\"", key);
  size_t n = strlen(pat);
  for (const char *p = base; p + n <= end; ++p)
    if (!strncmp(p, pat, n)) {
      p = Ws(p + n, end);
      if (p < end && *p == ':') return Ws(p + 1, end);
    }
  return nullptr;
}
} // namespace

bool VehicleClip_ParseClipsFromBuffer(const char *data, int len) {
  VehicleClip_Clear();
  const char *end = data + len;
  const char *k = Key(data, end, "sampleHz");
  if (k) g_VehicleClipSampleHz = atoi(k);
  const char *p = Key(data, end, "clips");
  if (!p || *p != '[') return false;
  ++p;
  while (p < end) {
    p = Ws(p, end);
    if (p >= end || *p == ']') break;
    if (*p != '{') { ++p; continue; }
    const char *objEnd = static_cast<const char *>(memchr(p, '}', end - p)); // no braces inside a clip
    if (!objEnd) break;
    Clip c;
    c.st = DefaultSettings();
    if ((k = Key(p, objEnd, "label")) && *k == '"') {
      const char *q = k + 1;
      size_t n = 0;
      while (q < objEnd && *q != '"' && n + 1 < sizeof(c.st.label)) c.st.label[n++] = *q++;
      c.st.label[n] = 0;
    }
    if ((k = Key(p, objEnd, "model")) && *k == '"') c.model = strtoull(k + 1, nullptr, 0);
    if ((k = Key(p, objEnd, "enabled"))) c.st.enabled = atoi(k) != 0;
    if ((k = Key(p, objEnd, "speed"))) c.st.speed = (float)atof(k);
    if ((k = Key(p, objEnd, "offset"))) c.st.offset = (float)atof(k);
    if ((k = Key(p, objEnd, "lights"))) c.st.lights = atoi(k);
    if ((k = Key(p, objEnd, "engine"))) c.st.engineOn = atoi(k) != 0;
    if ((k = Key(p, objEnd, "mode"))) c.st.mode = std::max(0, std::min(2, atoi(k)));
    if ((k = Key(p, objEnd, "samples")) && *k == '[') {
      const char *q = k + 1;
      float v[7];
      int vi = 0;
      while (q < objEnd && *q != ']') {
        q = Ws(q, objEnd);
        if (*q == ',') { ++q; continue; }
        char *next = nullptr;
        float f = strtof(q, &next);
        if (next == q) break;
        q = next;
        v[vi++] = f;
        if (vi == 7) {
          c.samples.push_back({v[0], v[1], v[2], v[3], v[4], v[5], v[6]});
          vi = 0;
        }
      }
    }
    if (c.samples.size() >= 2) g_clips.push_back(c);
    p = objEnd + 1;
  }
  game::log("vehicle clips: %d loaded (ghosts spawn on use)", (int)g_clips.size());
  return true;
}
