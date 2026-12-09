/*
        GTA V Free Camera / Photo Mode Plugin
        Camera Sequence Mode — implementation
*/

#include "sequence.h"
#include "render.h"

#include "camera.h"
#include "draw.h"
#include "input.h"
#include "vehicleclip.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <windows.h>

#pragma warning(disable : 4244 4305)

using game::vec;

// ============================================================
//  Constants / helpers
// ============================================================

static const float PI_F = 3.14159265358979323846f;
static const float DEG2RAD_F = PI_F / 180.0f;
static const float RAD2DEG_F = 180.0f / PI_F;

static float clampf(float v, float lo, float hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

static float lerpf(float a, float b, float t) { return a + (b - a) * t; }

// Shortest-arc angle lerp in degrees. Handles wrap-around so that
// going from 170° → -170° travels 20° (through 180), not 340°.
static float lerpAngle(float a, float b, float t) {
  float d = b - a;
  while (d > 180.0f) d -= 360.0f;
  while (d < -180.0f) d += 360.0f;
  return a + d * t;
}

const char *EaseName(EaseType e) {
  switch (e) {
  case EASE_LINEAR: return "Linear";
  case EASE_IN_OUT: return "EaseInOut";
  case EASE_IN:     return "EaseIn";
  case EASE_OUT:    return "EaseOut";
  case EASE_HOLD:   return "Hold";
  }
  return "?";
}

const char *PathName(PathType p) {
  return p == PATH_SPLINE ? "Spline" : "Linear";
}

const char *EffectName(EffectKind k) {
  switch (k) {
  case EFX_SHAKE_ENABLED:     return "Shake On/Off";
  case EFX_SHAKE_PRESET:      return "Shake Preset";
  case EFX_SHAKE_AMP:         return "Shake Amp";
  case EFX_SHAKE_FREQ:        return "Shake Freq";
  case EFX_SHAKE_SPEED_AMP:   return "Speed -> Amp";
  case EFX_SHAKE_SPEED_FREQ:  return "Speed -> Freq";
  case EFX_SHAKE_ROT_WEIGHT:  return "Rotation Weight";
  case EFX_SHAKE_POS_WEIGHT:  return "Position Weight";
  case EFX_SHAKE_STOP_STILL:  return "Stop When Still";
  case EFX_SHAKE_RANDOMIZE:   return "Randomize Pattern";
  default:                    return "(unsupported)";
  }
}

// ============================================================
//  Module state
// ============================================================

// Defaults: letters, not F-keys. Larp owns F6/F7/F9/F10 (F2 in some
// builds) and Kerosene's Larp hotkeys are F5 menu, F8 clean recording, F4 Ghost
// Observer, F11 noclip, F12 first person. Letters are free while the camera
// blocks the game's keyboard (only Kerosene's open menu would also see them).
int g_SeqHotkeyAdd = 'K';
int g_SeqHotkeyPlay = 'P';
int g_SeqHotkeyStop = 'O';
int g_SeqHotkeyNext = 'N';
bool g_SequenceShowMarkers = true;
// Marker / path appearance (overridable via the Appearance menu + INI).
int g_SeqMarkerR = 80, g_SeqMarkerG = 200, g_SeqMarkerB = 80;
float g_SeqMarkerSize = 0.30f;

// Path timestamp interval, shared by the camera-path and vehicle-path time
// labels. Stored as an index into {Off, 0.5s, 1s, 2s, 5s} (so it maps cleanly to
// an Appearance list control); SeqTimeLabelStep() turns it into seconds, 0=off.
int g_SeqTimeLabelMode = 2;
float SeqTimeLabelStep() {
  static const float steps[] = {0.0f, 0.5f, 1.0f, 2.0f, 5.0f};
  int m = g_SeqTimeLabelMode;
  if (m < 0 || m > 4) m = 2;
  return steps[m];
}
int g_SeqPathR = 100, g_SeqPathG = 180, g_SeqPathB = 255;
static int s_EditingPoseIdx = -1;

// Snapshot of the user's shake configuration captured the moment Play
// starts. Effect events mutate the shake globals during playback; on
// Stop / end-of-playback we restore from this snapshot so the user's
// authoring-time shake settings come back unchanged. Without this,
// the camera would keep shaking forever after the sequence ends.
//
// Noise seeds and pattern multipliers are intentionally NOT included —
// the user typically wants any Randomize firing to leave a fresh
// pattern in place.
struct ShakeSnapshot {
  bool enabled;
  int preset;
  float amp, freq;
  float spdAmp, spdFreq;
  float rotW, posW;
  bool stopStill;
};
static ShakeSnapshot s_PreplayShake;
static bool s_HasShakeSnapshot = false;

static void SaveShakeSnapshot() {
  s_PreplayShake.enabled = g_ShakeEnabled;
  s_PreplayShake.preset = g_ShakePreset;
  s_PreplayShake.amp = g_ShakeAmp;
  s_PreplayShake.freq = g_ShakeFreq;
  s_PreplayShake.spdAmp = g_ShakeSpeedAmpCoupling;
  s_PreplayShake.spdFreq = g_ShakeSpeedFreqCoupling;
  s_PreplayShake.rotW = g_ShakeRotWeight;
  s_PreplayShake.posW = g_ShakePosWeight;
  s_PreplayShake.stopStill = g_ShakeStopWhenStill;
  s_HasShakeSnapshot = true;
}

static void RestoreShakeSnapshot() {
  if (!s_HasShakeSnapshot) return;
  g_ShakeEnabled = s_PreplayShake.enabled;
  g_ShakePreset = s_PreplayShake.preset;
  g_ShakeAmp = s_PreplayShake.amp;
  g_ShakeFreq = s_PreplayShake.freq;
  g_ShakeSpeedAmpCoupling = s_PreplayShake.spdAmp;
  g_ShakeSpeedFreqCoupling = s_PreplayShake.spdFreq;
  g_ShakeRotWeight = s_PreplayShake.rotW;
  g_ShakePosWeight = s_PreplayShake.posW;
  g_ShakeStopWhenStill = s_PreplayShake.stopStill;
  s_HasShakeSnapshot = false;
  // Time scale is no longer touched by sequence events — it's owned entirely
  // by the World & Scene slow-motion control (UpdateGlobalEffects), which
  // restores real-time on its own when the slider is back at 1.0.
}

void Sequence_SetEditingPose(int idx) { s_EditingPoseIdx = idx; }
int Sequence_GetEditingPose() { return s_EditingPoseIdx; }

static std::vector<CameraSequence> s_Sequences;
static int s_ActiveIdx = -1;
static bool s_InMode = false;
static bool s_Playing = false;
static bool s_FirstPlayTick = false; // widen event window on the very first tick
static float s_PlaybackTime = 0.0f;
static float s_LastTickTime = 0.0f; // for event cross-detection
static DWORD s_LastFrameTick = 0;

// We forward the playback override to the camera via this flag so
// UpdateFreeCamera (if it runs in some edge case) won't fight us.
// Also used so the sequence mode menu / authoring code knows.
extern bool g_SequencePlaybackActive; // defined in camera.cpp

// Forward decl — defined later, used by Sequence_SetCurrentTime for
// scrub-preview pose application.
static void ApplyPoseAtTime(float t, const CameraSequence *s);

// Forward decl — defined alongside event firing, used by Sequence_Play
// for catch-up when starting playback mid-sequence.
static void ApplyEffectValue(EffectKind kind, float value);

// Forward decls - defined in the persistence section (one JSON per sequence).
static void SaveSequenceJson(int idx);
static void LoadActiveSequenceClips();
static void GetSeqJsonPath(const char *seqName, char *outPath, size_t bufSize);

// ============================================================
//  Easing
// ============================================================

static float ApplyEase(EaseType e, float t) {
  t = clampf(t, 0.0f, 1.0f);
  switch (e) {
  case EASE_LINEAR:
    return t;
  case EASE_IN_OUT:
    // Smoothstep (cubic Hermite): 3t^2 - 2t^3
    return t * t * (3.0f - 2.0f * t);
  case EASE_IN:
    // Quadratic ease-in
    return t * t;
  case EASE_OUT:
    // Quadratic ease-out
    return 1.0f - (1.0f - t) * (1.0f - t);
  case EASE_HOLD:
    // Stay at 0 until t reaches 1, then snap
    return t >= 1.0f ? 1.0f : 0.0f;
  }
  return t;
}

// ============================================================
//  Quaternion slerp for rotation interpolation
//  (Uses the same Euler convention as camera.cpp's Quat helpers)
// ============================================================

struct SQuat {
  float w, x, y, z;
};

static SQuat EulerToSQuat(float pitchDeg, float yawDeg, float rollDeg) {
  // Match the convention used in camera.cpp:EulerToQuat — ZXY order
  // (yaw about Z, pitch about X, roll about Y), with yaw negated.
  float halfYaw = -yawDeg * DEG2RAD_F * 0.5f;
  float halfPitch = pitchDeg * DEG2RAD_F * 0.5f;
  float halfRoll = rollDeg * DEG2RAD_F * 0.5f;
  SQuat qYaw   = {cosf(halfYaw),   0.0f,             0.0f,           sinf(halfYaw)};
  SQuat qPitch = {cosf(halfPitch), sinf(halfPitch),  0.0f,           0.0f};
  SQuat qRoll  = {cosf(halfRoll),  0.0f,             sinf(halfRoll), 0.0f};
  // qYaw * qPitch
  SQuat qa;
  qa.w = qYaw.w*qPitch.w - qYaw.x*qPitch.x - qYaw.y*qPitch.y - qYaw.z*qPitch.z;
  qa.x = qYaw.w*qPitch.x + qYaw.x*qPitch.w + qYaw.y*qPitch.z - qYaw.z*qPitch.y;
  qa.y = qYaw.w*qPitch.y - qYaw.x*qPitch.z + qYaw.y*qPitch.w + qYaw.z*qPitch.x;
  qa.z = qYaw.w*qPitch.z + qYaw.x*qPitch.y - qYaw.y*qPitch.x + qYaw.z*qPitch.w;
  // qa * qRoll
  SQuat r;
  r.w = qa.w*qRoll.w - qa.x*qRoll.x - qa.y*qRoll.y - qa.z*qRoll.z;
  r.x = qa.w*qRoll.x + qa.x*qRoll.w + qa.y*qRoll.z - qa.z*qRoll.y;
  r.y = qa.w*qRoll.y - qa.x*qRoll.z + qa.y*qRoll.w + qa.z*qRoll.x;
  r.z = qa.w*qRoll.z + qa.x*qRoll.y - qa.y*qRoll.x + qa.z*qRoll.w;
  return r;
}

static void SQuatToEuler(const SQuat &q, float &pitchOut, float &yawOut,
                         float &rollOut) {
  // Inverse of EulerToSQuat (ZXY). Lifted from camera.cpp:QuatToEuler.
  float m12 = 2.0f * (q.x * q.y - q.z * q.w);
  float m22 = 1.0f - 2.0f * (q.x * q.x + q.z * q.z);
  float m31 = 2.0f * (q.x * q.z - q.y * q.w);
  float m32 = 2.0f * (q.y * q.z + q.x * q.w);
  float m33 = 1.0f - 2.0f * (q.x * q.x + q.y * q.y);

  pitchOut = asinf(clampf(m32, -1.0f, 1.0f)) * RAD2DEG_F;
  if (fabsf(m32) < 0.999f) {
    yawOut = atan2f(-m12, m22) * RAD2DEG_F;
    rollOut = atan2f(-m31, m33) * RAD2DEG_F;
  } else {
    yawOut = 0.0f;
    rollOut = 0.0f;
  }
}

// Hamilton product. Same maths as the inline composition in
// EulerToSQuat — extracted here so the entity-rotation-lock paths can
// build rotations by composing pre-built quats without duplicating it.
static SQuat QuatMul(const SQuat &a, const SQuat &b) {
  SQuat r;
  r.w = a.w*b.w - a.x*b.x - a.y*b.y - a.z*b.z;
  r.x = a.w*b.x + a.x*b.w + a.y*b.z - a.z*b.y;
  r.y = a.w*b.y - a.x*b.z + a.y*b.w + a.z*b.x;
  r.z = a.w*b.z + a.x*b.y - a.y*b.x + a.z*b.w;
  return r;
}

// Inverse of a UNIT quaternion is its conjugate. Our quats come from
// EulerToSQuat which produces unit-length results, so we can skip the
// /norm step. Used to flip an "object orientation" rotation into the
// world-to-object frame change needed for the rotation-lock maths.
static SQuat QuatConj(const SQuat &q) {
  return {q.w, -q.x, -q.y, -q.z};
}

// Wrap GTA's ENTITY::GET_ENTITY_ROTATION(entity, 2) — returns a Vector3
// with .x = pitch, .y = roll, .z = yaw — into the EulerToSQuat
// convention that the rest of this file uses. Putting the axis re-
// shuffle in one place avoids accidentally mixing them up at the
// (lots of) call sites that need an entity's quat.
static SQuat EntityRotationQuat(const Entity &entity) {
  Vector3 r = game::rotationDeg(entity);
  return EulerToSQuat(r.x, r.z, r.y);
}

static SQuat Slerp(SQuat a, SQuat b, float t) {
  float dot = a.w*b.w + a.x*b.x + a.y*b.y + a.z*b.z;
  if (dot < 0.0f) {
    b.w = -b.w; b.x = -b.x; b.y = -b.y; b.z = -b.z;
    dot = -dot;
  }
  if (dot > 0.9995f) {
    // Nearly identical → linear lerp + renormalize
    SQuat r = {a.w + (b.w - a.w) * t, a.x + (b.x - a.x) * t,
               a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
    float len = sqrtf(r.w*r.w + r.x*r.x + r.y*r.y + r.z*r.z);
    if (len > 0.00001f) { r.w/=len; r.x/=len; r.y/=len; r.z/=len; }
    return r;
  }
  float theta = acosf(dot);
  float sinTheta = sinf(theta);
  float wa = sinf((1.0f - t) * theta) / sinTheta;
  float wb = sinf(t * theta) / sinTheta;
  return {a.w*wa + b.w*wb, a.x*wa + b.x*wb,
          a.y*wa + b.y*wb, a.z*wa + b.z*wb};
}

// ============================================================
//  Catmull-Rom position spline (kept for reference; superseded by
//  HermiteSpline1D below which handles non-uniform time spacing).
// ============================================================

static float CatmullRom1D(float p0, float p1, float p2, float p3, float t) {
  float t2 = t * t;
  float t3 = t2 * t;
  return 0.5f * ((2.0f * p1) + (-p0 + p2) * t + (2.0f*p0 - 5.0f*p1 + 4.0f*p2 - p3) * t2 +
                 (-p0 + 3.0f*p1 - 3.0f*p2 + p3) * t3);
}

// ============================================================
//  Time-aware cubic Hermite spline
// ============================================================
//
// Given 4 control points (p0..p3) at times (t0..t3) and a query time t
// in [t1, t2], compute a smooth interpolated value. The tangents at p1
// and p2 are finite-difference slopes weighted by the actual time
// spacing — so the tangent at p1 reaching one segment FROM behind
// equals the tangent leaving INTO the next segment. Result: velocity
// is C1-continuous across keyframes even when segment durations vary.
//
// Catmull-Rom (uniform parameter) only achieves position continuity
// when all segments have equal duration; with mixed durations the
// camera visibly jerks at keyframes. Hermite with time-weighted slopes
// is the standard fix.
static float HermiteSpline1D(float p0, float p1, float p2, float p3,
                             float t0, float t1, float t2, float t3,
                             float t) {
  float du = t2 - t1;
  if (du < 0.0001f) return p1;
  float dt02 = t2 - t0;
  float dt13 = t3 - t1;
  float m1 = (dt02 > 0.0001f) ? (p2 - p0) / dt02 : 0.0f;
  float m2 = (dt13 > 0.0001f) ? (p3 - p1) / dt13 : 0.0f;
  float u = (t - t1) / du;
  if (u < 0.0f) u = 0.0f;
  if (u > 1.0f) u = 1.0f;
  float u2 = u * u;
  float u3 = u2 * u;
  float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
  float h10 = u3 - 2.0f * u2 + u;
  float h01 = -2.0f * u3 + 3.0f * u2;
  float h11 = u3 - u2;
  return h00 * p1 + h10 * du * m1 + h01 * p2 + h11 * du * m2;
}

// Unwrap `angle` so it's within ±180° of `reference`. Used so Hermite
// rotation interpolation takes the short way around when angles cross
// the ±180 seam.
static float unwrapAngle(float angle, float reference) {
  while (angle - reference > 180.0f) angle -= 360.0f;
  while (angle - reference < -180.0f) angle += 360.0f;
  return angle;
}

// ============================================================
//  Loop closure — tolerances + detector + cyclic neighbor lookup
// ============================================================

// Tuned by feel: a 1m gap is small enough that the eye doesn't catch
// it at the wrap, 5° is below the threshold most users notice for
// rotation continuity, 2° FOV is roughly one click in the in-game menu.
static const float kLoopPosTolerance = 1.0f;
static const float kLoopRotTolerance = 5.0f;
static const float kLoopFovTolerance = 2.0f;

static bool IsLoopClosedImpl(const CameraSequence *s) {
  if (!s || !s->loop || s->poses.size() < 2) return false;
  const PoseKeyframe &a = s->poses.front();
  const PoseKeyframe &b = s->poses.back();
  float dx = b.posX - a.posX, dy = b.posY - a.posY, dz = b.posZ - a.posZ;
  if (sqrtf(dx*dx + dy*dy + dz*dz) > kLoopPosTolerance) return false;
  // unwrapAngle returns b's angle re-expressed within ±180 of a, so the
  // delta is the shortest-arc difference.
  if (fabsf(unwrapAngle(b.pitch, a.pitch) - a.pitch) > kLoopRotTolerance) return false;
  if (fabsf(unwrapAngle(b.yaw,   a.yaw)   - a.yaw)   > kLoopRotTolerance) return false;
  if (fabsf(unwrapAngle(b.roll,  a.roll)  - a.roll)  > kLoopRotTolerance) return false;
  if (fabsf(b.fov - a.fov) > kLoopFovTolerance) return false;
  return true;
}

bool Sequence_IsLoopClosed() { return IsLoopClosedImpl(Sequence_Active()); }

bool Sequence_GetLoopGap(LoopGap *out) {
  if (!out) return false;
  CameraSequence *s = Sequence_Active();
  if (!s || s->poses.size() < 2) return false;
  const PoseKeyframe &a = s->poses.front();
  const PoseKeyframe &b = s->poses.back();
  float dx = b.posX - a.posX, dy = b.posY - a.posY, dz = b.posZ - a.posZ;
  out->posDist = sqrtf(dx*dx + dy*dy + dz*dz);
  out->pitchDelta = fabsf(unwrapAngle(b.pitch, a.pitch) - a.pitch);
  out->yawDelta   = fabsf(unwrapAngle(b.yaw,   a.yaw)   - a.yaw);
  out->rollDelta  = fabsf(unwrapAngle(b.roll,  a.roll)  - a.roll);
  out->fovDelta   = fabsf(b.fov - a.fov);
  return true;
}

// Resolves a control-point index for the spline tangent calc. For
// loop-closed sequences, indices wrap cyclically over poses[0..N-2]
// (the canonical loop — poses[N-1] is a duplicate of poses[0]) and
// the returned tOffset shifts the control point's time value by
// ±duration so time-aware Hermite slopes stay correct across the seam.
// For non-closed sequences this just clamps to [0, N-1] with zero offset.
struct CtrlRef {
  int idx;
  float tOffset;
};

static CtrlRef ResolveCtrl(int idx, int N, bool closed, float dur) {
  CtrlRef r{idx, 0.0f};
  if (!closed) {
    if (r.idx < 0) r.idx = 0;
    if (r.idx >= N) r.idx = N - 1;
    return r;
  }
  int eff = N - 1; // unique poses in the cycle
  if (eff < 1) { r.idx = 0; return r; }
  while (r.idx < 0)    { r.idx += eff; r.tOffset -= dur; }
  while (r.idx >= eff) { r.idx -= eff; r.tOffset += dur; }
  return r;
}

// Resolves a control-point's pos/rot/fov values. When closed and the
// resolved index lands on the seam duplicate (N-1), substitutes pose[0]'s
// values — that's what makes the wrap bit-exact even if the user hasn't
// hard-snapped the last keyframe yet. Returns a copy by value so the
// caller can read .posX / .pitch / .fov / etc. directly without further
// indirection.
static PoseKeyframe ResolvePose(const CameraSequence *s, int idx,
                                bool closed) {
  int N = (int)s->poses.size();
  PoseKeyframe p = s->poses[idx];
  if (closed && idx == N - 1) {
    const PoseKeyframe &q = s->poses[0];
    p.posX = q.posX; p.posY = q.posY; p.posZ = q.posZ;
    p.pitch = q.pitch; p.yaw = q.yaw; p.roll = q.roll;
    p.fov = q.fov;
    // Mirror the lock state too so the seam stays anchored to the same
    // entity as pose[0]. CloseLoop already syncs these for stored poses,
    // but live cyclic resolution may hit this path before/without a
    // CloseLoop having run, so do it defensively.
    p.entity = q.entity;
    p.localOffsetX = q.localOffsetX;
    p.localOffsetY = q.localOffsetY;
    p.localOffsetZ = q.localOffsetZ;
    p.lockEntPitch = q.lockEntPitch;
    p.lockEntYaw   = q.lockEntYaw;
    p.lockEntRoll  = q.lockEntRoll;
    p.lockEntPosX  = q.lockEntPosX;
    p.lockEntPosY  = q.lockEntPosY;
    p.lockEntPosZ  = q.lockEntPosZ;
  }
  // Entity lock: if this keyframe was authored riding along with an
  // entity that still exists, recompute BOTH its world-space position
  // and rotation from the stored entity-relative state. We mutate the
  // returned copy so all downstream consumers (spline tangent calc,
  // marker preview, linear lerp) treat it uniformly as a world-space
  // pose. The original world-space fields stored on the keyframe stay
  // intact on disk — they're the fallback used when the locked entity
  // is gone (DOES_ENTITY_EXIST returns FALSE for stale or never-existed
  // handles, so this branch simply skips and the stored coords remain).
  if (game::exists(p.entity)) {
    Vector3 entNowPos = game::coords(p.entity);

    // Entity lock has two modes. The critical rule: ROTATION may only turn with
    // the car when the POSITION also orbits it. Rotating the view without
    // orbiting points the camera away from the car (the car drifts out of
    // frame) — so rotation-with-car lives strictly inside the rigid branch.
    if (g_FollowRigidMode) {
      // ---- Full rigid mount (orbit + rotate) ----
      // Position: re-expand the stored local offset by the car's CURRENT
      // rotation (GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS), so the camera swings
      // around the car as it turns — bolted on like a hood cam.
      Vector3 w = game::localToWorld(
          p.entity, vec(p.localOffsetX, p.localOffsetY, p.localOffsetZ));
      p.posX = w.x;
      p.posY = w.y;
      p.posZ = w.z;

      // Rotation: add the car's rotation CHANGE since lock to the authored
      // angles. Paired with the orbit above, this keeps the car PRECISELY
      // framed as it turns — the camera's view relative to the car is
      // preserved. Camera and entity share GTA's world Euler convention
      // (rotation order 2), so it's a plain delta, no quaternions.
      // GET_ENTITY_ROTATION order-2: .x = pitch, .y = roll, .z = yaw.
      Vector3 entNowRot = game::rotationDeg(p.entity);
      float dPitch = entNowRot.x - p.lockEntPitch;
      float dRoll  = entNowRot.y - p.lockEntRoll;
      float dYaw   = entNowRot.z - p.lockEntYaw;
      // Shortest-arc each delta so a 179 -> -179 wrap reads as +2, not -358.
      while (dPitch > 180.0f) dPitch -= 360.0f;
      while (dPitch <= -180.0f) dPitch += 360.0f;
      while (dRoll > 180.0f) dRoll -= 360.0f;
      while (dRoll <= -180.0f) dRoll += 360.0f;
      while (dYaw > 180.0f) dYaw -= 360.0f;
      while (dYaw <= -180.0f) dYaw += 360.0f;
      p.pitch += dPitch;
      p.roll  += dRoll;
      p.yaw   += dYaw;
    } else {
      // ---- Translate-only (move with the car, keep world rotation) ----
      // The keyframe rides the car down the road by however far it has
      // TRANSLATED since lock, but KEEPS its authored world pitch/yaw/roll. We
      // deliberately do NOT rotate the view with the car: without an orbit,
      // rotating would swing the camera off the car. "Keyframes only move with
      // the entity." (A look-at "eyesight lock" that keeps the car framed from
      // a fixed spot is a separate planned mode.)
      p.posX += entNowPos.x - p.lockEntPosX;
      p.posY += entNowPos.y - p.lockEntPosY;
      p.posZ += entNowPos.z - p.lockEntPosZ;
    }
  }
  return p;
}

// ============================================================
//  Sequence accessors
// ============================================================

static CameraSequence *EnsureActive() {
  if (s_Sequences.empty()) {
    CameraSequence s;
    s.name = "Default";
    s.loop = false;
    s.playbackSpeed = 1.0f;
    s_Sequences.push_back(s);
    s_ActiveIdx = 0;
  } else if (s_ActiveIdx < 0 || s_ActiveIdx >= (int)s_Sequences.size()) {
    s_ActiveIdx = 0;
  }
  return &s_Sequences[s_ActiveIdx];
}

CameraSequence *Sequence_Active() {
  if (s_Sequences.empty() || s_ActiveIdx < 0 ||
      s_ActiveIdx >= (int)s_Sequences.size())
    return nullptr;
  return &s_Sequences[s_ActiveIdx];
}

int Sequence_ActiveIndex() { return s_ActiveIdx; }
int Sequence_Count() { return (int)s_Sequences.size(); }

CameraSequence *Sequence_At(int index) {
  if (index < 0 || index >= (int)s_Sequences.size())
    return nullptr;
  return &s_Sequences[index];
}

void Sequence_SetActive(int index) {
  if (index >= 0 && index < (int)s_Sequences.size()) {
    if (index == s_ActiveIdx) { Sequence_Stop(); return; }
    // Persist the outgoing sequence (keyframes + its clips) to its JSON, then
    // swap in the new one and load its clips.
    SaveSequenceJson(s_ActiveIdx);
    VehicleClip_Clear();
    s_ActiveIdx = index;
    Sequence_Stop();
    LoadActiveSequenceClips();
  }
}

void Sequence_New(const char *name) {
  // Persist the current sequence (incl. its clips) before switching away.
  SaveSequenceJson(s_ActiveIdx);
  VehicleClip_Clear(); // a new sequence starts without vehicle clips
  CameraSequence s;
  s.name = (name && *name) ? name : "Untitled";
  s.loop = false;
  s.playbackSpeed = 1.0f;
  s_Sequences.push_back(s);
  s_ActiveIdx = (int)s_Sequences.size() - 1;
  Sequence_Stop();
}

void Sequence_DeleteActive() {
  if (s_ActiveIdx < 0 || s_ActiveIdx >= (int)s_Sequences.size())
    return;
  // Remove the sequence's JSON file from disk too.
  char path[MAX_PATH];
  GetSeqJsonPath(s_Sequences[s_ActiveIdx].name.c_str(), path, sizeof(path));
  DeleteFileA(path);
  VehicleClip_Clear();
  s_Sequences.erase(s_Sequences.begin() + s_ActiveIdx);
  if (s_Sequences.empty()) {
    s_ActiveIdx = -1;
    EnsureActive();
  } else if (s_ActiveIdx >= (int)s_Sequences.size()) {
    s_ActiveIdx = (int)s_Sequences.size() - 1;
  }
  Sequence_Stop();
  LoadActiveSequenceClips();
}

void Sequence_SortByTime() {
  CameraSequence *s = Sequence_Active();
  if (!s) return;
  std::sort(s->poses.begin(), s->poses.end(),
            [](const PoseKeyframe &a, const PoseKeyframe &b) { return a.t < b.t; });
  std::sort(s->events.begin(), s->events.end(),
            [](const EffectEvent &a, const EffectEvent &b) { return a.t < b.t; });
}

int Sequence_CloseLoop() {
  CameraSequence *s = Sequence_Active();
  if (!s) return -1;
  // Closing a non-looping sequence makes no sense — flip the flag so
  // playback actually wraps. (The user can still toggle Loop back off
  // afterward if they only wanted the value-snap.)
  s->loop = true;
  if (s->poses.empty()) return -1;

  if (s->poses.size() == 1) {
    // Trivial: duplicate the single pose 2s later. The two-pose result
    // is automatically loop-closed by definition.
    PoseKeyframe k = s->poses[0];
    k.t = s->poses[0].t + 2.0f;
    s->poses.push_back(k);
    Sequence_SortByTime();
    return (int)s->poses.size() - 1;
  }

  // If already within tolerance, hard-snap the last pose's values to
  // exactly match the first. This makes the duplicate bit-exact (and is
  // visible to the user — the deltas drop to 0 in the menu).
  if (IsLoopClosedImpl(s)) {
    PoseKeyframe &last = s->poses.back();
    const PoseKeyframe &first = s->poses.front();
    last.posX = first.posX; last.posY = first.posY; last.posZ = first.posZ;
    last.pitch = first.pitch; last.yaw = first.yaw; last.roll = first.roll;
    last.fov = first.fov;
    // Also mirror the entity-lock state so a locked first keyframe's
    // wrap-around to itself stays anchored to the same entity (otherwise
    // the seam would drift relative to a moving vehicle).
    last.entity = first.entity;
    last.localOffsetX = first.localOffsetX;
    last.localOffsetY = first.localOffsetY;
    last.localOffsetZ = first.localOffsetZ;
    last.lockEntPitch = first.lockEntPitch;
    last.lockEntYaw   = first.lockEntYaw;
    last.lockEntRoll  = first.lockEntRoll;
    last.lockEntPosX  = first.lockEntPosX;
    last.lockEntPosY  = first.lockEntPosY;
    last.lockEntPosZ  = first.lockEntPosZ;
    return (int)s->poses.size() - 1;
  }

  // Otherwise append a new closing pose at last.t + average_gap with
  // values copied from pose[0]. The average gap heuristic keeps the new
  // seam segment's duration consistent with the rest of the sequence,
  // so playback speed across the wrap feels natural.
  float lastT = s->poses.back().t;
  float avgGap = 2.0f;
  if (s->poses.size() >= 2) {
    avgGap = (s->poses.back().t - s->poses.front().t) /
             (float)(s->poses.size() - 1);
    if (avgGap < 0.5f) avgGap = 0.5f;
  }
  PoseKeyframe k = s->poses.front();
  k.t = lastT + avgGap;
  // Spline path for the seam keeps the closing arc smooth; Linear ease
  // gives the constant-velocity wrap we want for a continuous loop.
  k.path = PATH_SPLINE;
  k.ease = EASE_LINEAR;
  s->poses.push_back(k);
  Sequence_SortByTime();
  return (int)s->poses.size() - 1;
}

void Sequence_DeletePose(int idx) {
  CameraSequence *s = Sequence_Active();
  if (!s || idx < 0 || idx >= (int)s->poses.size())
    return;
  s->poses.erase(s->poses.begin() + idx);
}

int Sequence_DuplicatePose(int poseIdx) {
  CameraSequence *s = Sequence_Active();
  if (!s || poseIdx < 0 || poseIdx >= (int)s->poses.size()) return -1;
  PoseKeyframe k = s->poses[poseIdx]; // copy everything (pose, ease, lock, ...)

  // Time placement: midpoint to the next-later keyframe (an insert you'll
  // reshape), or +2s past the end when duplicating the last one (a hold).
  float srcT = k.t;
  float nextT = -1.0f;
  for (const auto &p : s->poses)
    if (p.t > srcT + 0.001f && (nextT < 0.0f || p.t < nextT)) nextT = p.t;
  k.t = (nextT >= 0.0f) ? (srcT + nextT) * 0.5f : srcT + 2.0f;

  // Nudge off any coincident keyframe so we don't create a zero-length segment.
  for (const auto &p : s->poses)
    if (fabsf(p.t - k.t) < 0.05f) k.t = p.t + 0.05f;

  s->poses.push_back(k);
  Sequence_SortByTime();
  // Locate the copy post-sort by its (nudged-unique) time.
  for (int i = 0; i < (int)s->poses.size(); ++i)
    if (fabsf(s->poses[i].t - k.t) < 0.001f) return i;
  return -1;
}

int Sequence_DistributeTimes() {
  CameraSequence *s = Sequence_Active();
  if (!s || (int)s->poses.size() < 3) return 0;
  Sequence_SortByTime(); // make first/last meaningful even after hand edits
  int n = (int)s->poses.size();
  float t0 = s->poses.front().t, t1 = s->poses.back().t;
  if (t1 - t0 < 0.01f) return 0;
  for (int i = 1; i < n - 1; ++i)
    s->poses[i].t = t0 + (t1 - t0) * (float)i / (float)(n - 1);
  return n - 2;
}

void Sequence_AddEvent(EffectKind kind, float t, float value, bool ramp) {
  CameraSequence *s = EnsureActive();
  EffectEvent e = {t, kind, value, ramp};
  s->events.push_back(e);
  Sequence_SortByTime();
}

void Sequence_DeleteEvent(int idx) {
  CameraSequence *s = Sequence_Active();
  if (!s || idx < 0 || idx >= (int)s->events.size())
    return;
  s->events.erase(s->events.begin() + idx);
}

// ============================================================
//  Time / duration / scrub
// ============================================================

float Sequence_TotalDuration() {
  CameraSequence *s = Sequence_Active();
  if (!s) return 0.0f;
  float maxT = 0.0f;
  for (const auto &p : s->poses) if (p.t > maxT) maxT = p.t;
  for (const auto &e : s->events) if (e.t > maxT) maxT = e.t;
  float vd = VehicleClip_Duration(); // vehicle clips extend the timeline
  if (vd > maxT) maxT = vd;
  return maxT;
}

float Sequence_CurrentTime() { return s_PlaybackTime; }

void Sequence_SetCurrentTime(float t) {
  if (t < 0.0f) t = 0.0f;
  float dur = Sequence_TotalDuration();
  if (t > dur) t = dur;
  s_LastTickTime = t;
  s_PlaybackTime = t;
  // Apply the pose at this time immediately so the user sees what's
  // there while scrubbing. Pass dt=0 to suppress shake — a one-shot
  // scrub apply shouldn't animate jitter.
  CameraSequence *s = Sequence_Active();
  if (s && (!s->poses.empty() || VehicleClip_HasData())) {
    ApplyPoseAtTime(t, s);
    if (s->poses.empty()) return; // vehicles only: the camera stays free
    // Idle scrub is a one-shot: route the push through the WORLD-coord path,
    // never the attach path. Attaching would leave free-fly rotation-only
    // (an attached cam ignores SET_CAM_COORD) — and attach+detach within one
    // script frame never takes render effect anyway, so the camera would
    // visibly stay put. Clearing the attach state BEFORE the push makes
    // PushToEngine call SET_CAM_COORD with the resolved locked pose.
    // Playback keeps the native attach (lag-free ride-along) untouched.
    if (!s_Playing) SequenceDetachCamera();
    SequencePushToEngine(0.0f);
  }
}

// Destructively scale the time of EVERY pose keyframe and effect event in the
// active sequence by `factor` (>1 stretches/slows the whole shot, <1 compresses/
// speeds it) — unlike playbackSpeed, this rewrites the keyframe t values. The
// playhead is scaled too so the cursor stays at the same relative position.
void Sequence_ScaleTimes(float factor) {
  if (factor <= 0.0f) return;
  CameraSequence *s = Sequence_Active();
  if (!s) return;
  for (PoseKeyframe &p : s->poses) p.t *= factor;
  for (EffectEvent &e : s->events) e.t *= factor;
  s_PlaybackTime *= factor;
  s_LastTickTime *= factor;
  Sequence_SortByTime();
}

// Translate EVERY keyframe's world position by (dx,dy,dz). The entity-lock world
// anchor (lockEntPos) is shifted by the same delta: for a locked keyframe the
// resolve is `keyframePos + (entityNow - lockEntPos)`, so moving both terms by
// the same delta cancels — the keyframe keeps riding its entity and only genuine
// world-space (unlocked) keyframes relocate. Rigid-locked keyframes resolve from
// the entity + localOffset and are unaffected either way.
void Sequence_TranslateAll(float dx, float dy, float dz) {
  CameraSequence *s = Sequence_Active();
  if (!s) return;
  for (PoseKeyframe &p : s->poses) {
    p.posX += dx; p.posY += dy; p.posZ += dz;
    p.lockEntPosX += dx; p.lockEntPosY += dy; p.lockEntPosZ += dz;
  }
}

bool Sequence_IsPlaying() { return s_Playing; }

void Sequence_Play() {
  CameraSequence *s = Sequence_Active();
  // Allow playback with no camera keyframes as long as there are recorded
  // vehicles to replay (the camera just stays in free-fly).
  if (!s || (s->poses.empty() && !VehicleClip_HasData())) return;
  if (s_PlaybackTime >= Sequence_TotalDuration())
    s_PlaybackTime = 0.0f;

  // Snapshot the user's shake config the moment Play starts (only on
  // first transition into play — Pause+Play preserves the original
  // snapshot so events stay scoped to the sequence).
  if (!s_HasShakeSnapshot) SaveShakeSnapshot();

  // Catch-up: if Play starts past t=0 (user scrubbed forward first), apply
  // every snap event whose time is <= the current scrub position so the
  // engine state matches "what would have happened if we played from 0".
  // Without this, the DoF / shake / weather state at the moment of Play
  // ignores all the events you scrolled past.
  for (const auto &e : s->events) {
    if (e.ramp) continue;
    if (e.t <= s_PlaybackTime) {
      ApplyEffectValue(e.kind, e.value);
    }
  }
  // Apply the visual pose at the current scrub position too. dt=0
  // suppresses shake on this initial push; the first real Sequence_Tick
  // call will start animating shake with the actual frame delta.
  ApplyPoseAtTime(s_PlaybackTime, s);
  if (!s->poses.empty()) SequencePushToEngine(0.0f); // own the camera only with keyframes

  s_LastTickTime = s_PlaybackTime;
  s_FirstPlayTick = true;
  s_Playing = true;
  g_SequencePlaybackActive = true;
}

void Sequence_Stop() {
  s_Playing = false;
  s_PlaybackTime = 0.0f;
  s_LastTickTime = 0.0f;
  g_SequencePlaybackActive = false;
  // Roll back any shake mutations applied by effect events during this
  // playback session so authoring/free-fly state isn't polluted.
  RestoreShakeSnapshot();
}

void Sequence_TogglePlay() {
  if (s_Playing) {
    s_Playing = false;
    g_SequencePlaybackActive = false;
  } else {
    Sequence_Play();
  }
}

void Sequence_JumpToNextPose() {
  CameraSequence *s = Sequence_Active();
  if (!s) return;
  for (const auto &p : s->poses) {
    if (p.t > s_PlaybackTime + 0.001f) {
      Sequence_SetCurrentTime(p.t);
      return;
    }
  }
}

void Sequence_JumpToPrevPose() {
  CameraSequence *s = Sequence_Active();
  if (!s) return;
  float best = -1.0f;
  for (const auto &p : s->poses) {
    if (p.t < s_PlaybackTime - 0.001f && p.t > best)
      best = p.t;
  }
  if (best >= 0.0f) Sequence_SetCurrentTime(best);
  else Sequence_SetCurrentTime(0.0f);
}

int Sequence_ApplyLockToAll(const Entity &entity) {
  CameraSequence *s = Sequence_Active();
  if (!s || !game::exists(entity)) return 0;
  // Snapshot the entity's rotation ONCE — every keyframe gets the same
  // lockEntRot. Conceptually: "at this instant, freeze the world<-entity
  // transform and use it as the basis for all keyframes' lock state".
  Vector3 entRot = game::rotationDeg(entity);
  Vector3 entPos = game::coords(entity);
  int n = 0;
  for (PoseKeyframe &p : s->poses) {
    // Compute local offset from the keyframe's CURRENT stored world
    // coords. After this call the keyframe rides along with the entity
    // starting from exactly the position the user already authored.
    Vector3 local = game::worldToLocal(entity, vec(p.posX, p.posY, p.posZ));
    p.entity = entity;
    p.localOffsetX = local.x;
    p.localOffsetY = local.y;
    p.localOffsetZ = local.z;
    p.lockEntPitch = entRot.x;
    p.lockEntRoll  = entRot.y;
    p.lockEntYaw   = entRot.z;
    p.lockEntPosX  = entPos.x;
    p.lockEntPosY  = entPos.y;
    p.lockEntPosZ  = entPos.z;
    ++n;
  }
  return n;
}

int Sequence_ClearAllLocks() {
  CameraSequence *s = Sequence_Active();
  if (!s) return 0;
  int n = 0;
  for (PoseKeyframe &p : s->poses) {
    // Treat "had a handle" OR "has any non-zero offset / lockEntRot" as
    // locked-ish so the count matches the per-pose editor's hints.
    bool wasLocked = p.entity.valid() ||
                     p.localOffsetX != 0.0f || p.localOffsetY != 0.0f ||
                     p.localOffsetZ != 0.0f ||
                     p.lockEntPitch != 0.0f || p.lockEntYaw != 0.0f ||
                     p.lockEntRoll != 0.0f;
    p.entity = Entity{};
    p.localOffsetX = p.localOffsetY = p.localOffsetZ = 0.0f;
    p.lockEntPitch = p.lockEntYaw = p.lockEntRoll = 0.0f;
    p.lockEntPosX = p.lockEntPosY = p.lockEntPosZ = 0.0f;
    if (wasLocked) ++n;
  }
  return n;
}

int Sequence_BakeLocks() {
  CameraSequence *s = Sequence_Active();
  if (!s) return 0;
  const bool closed = IsLoopClosedImpl(s);
  std::vector<PoseKeyframe> resolved;
  for (int i = 0; i < (int)s->poses.size(); ++i) resolved.push_back(ResolvePose(s, i, closed));
  int n = 0;
  for (int i = 0; i < (int)s->poses.size(); ++i) {
    PoseKeyframe &p = s->poses[i];
    if (!game::exists(p.entity)) continue;
    const PoseKeyframe &r = resolved[i];
    p.posX = r.posX; p.posY = r.posY; p.posZ = r.posZ;
    p.pitch = r.pitch; p.yaw = r.yaw; p.roll = r.roll;
    p.entity = Entity{};
    p.localOffsetX = p.localOffsetY = p.localOffsetZ = 0.0f;
    p.lockEntPitch = p.lockEntYaw = p.lockEntRoll = 0.0f;
    p.lockEntPosX = p.lockEntPosY = p.lockEntPosZ = 0.0f;
    ++n;
  }
  return n;
}

int Sequence_LockedPoseCount() {
  CameraSequence *s = Sequence_Active();
  if (!s) return 0;
  int n = 0;
  for (const PoseKeyframe &p : s->poses) {
    if (p.entity.valid() || p.localOffsetX != 0.0f ||
        p.localOffsetY != 0.0f || p.localOffsetZ != 0.0f ||
        p.lockEntPitch != 0.0f || p.lockEntYaw != 0.0f ||
        p.lockEntRoll != 0.0f) ++n;
  }
  return n;
}

void Sequence_CaptureLockForPose(PoseKeyframe &p) {
  p.entity = Entity{};
  p.localOffsetX = p.localOffsetY = p.localOffsetZ = 0.0f;
  p.lockEntPitch = p.lockEntYaw = p.lockEntRoll = 0.0f;
  p.lockEntPosX = p.lockEntPosY = p.lockEntPosZ = 0.0f;
  // The free-cam follow target (Player, or the player's vehicle) anchors the
  // keyframe so it rides along with that entity during playback.
  Entity target = FollowTarget();
  if (!game::exists(target)) return;
  Vector3 local = game::worldToLocal(target, vec(p.posX, p.posY, p.posZ));
  p.entity = target;
  p.localOffsetX = local.x;
  p.localOffsetY = local.y;
  p.localOffsetZ = local.z;
  // Snapshot the entity's world rotation at lock time so ResolvePose can apply
  // the car's rotation CHANGE since lock to the authored angles each frame
  // (plain Euler delta — no quaternions). Stored in the entity's native
  // (pitch, roll, yaw) layout, matching ResolvePose's read-back.
  Vector3 entRot = game::rotationDeg(target);
  p.lockEntPitch = entRot.x;
  p.lockEntRoll  = entRot.y;
  p.lockEntYaw   = entRot.z;
  // Snapshot the entity's world position too, so the non-rigid translate-only
  // follow can offset by the entity's travel since this moment.
  Vector3 entPos = game::coords(target);
  p.lockEntPosX = entPos.x;
  p.lockEntPosY = entPos.y;
  p.lockEntPosZ = entPos.z;
}

int Sequence_CapturePoseAtCurrentTime() {
  CameraSequence *s = EnsureActive();
  float px, py, pz, pitch, yaw, roll;
  GetCameraState(px, py, pz, pitch, yaw, roll);

  PoseKeyframe k{};
  // Current timeline end (last keyframe's time).
  float lastT = 0.0f;
  bool hasPoses = !s->poses.empty();
  for (const auto &p : s->poses) if (p.t > lastT) lastT = p.t;

  // Where does the new keyframe land in time?
  //
  // If a vehicle clip already defines the timeline length, drop the keyframe
  // exactly at the playhead — you scrub along the pre-recorded action and place
  // camera poses onto that existing timeline, and we never auto-extend past the
  // vehicle (so an "ending" keyframe doesn't tack on a spurious 2s).
  //
  // Otherwise the timeline is built purely from keyframes: an ENDING keyframe
  // (playhead at/after the end) is placed a fixed 2s after the last one so the
  // timeline grows by 2s and the playhead lands exactly on the new end (a valid
  // scrub position that can't be clamped back). An INSERT between existing
  // keyframes is placed at the playhead, adding no time.
  bool vehDrivesTimeline = VehicleClip_Duration() > 0.01f;
  bool isAppend = !hasPoses || s_PlaybackTime >= lastT - 0.01f;
  if (!vehDrivesTimeline && isAppend && hasPoses)
    k.t = lastT + 2.0f;
  else
    k.t = s_PlaybackTime;

  // Nudge off any coincident keyframe so we don't create a zero-length segment.
  // (An append lands past every existing time, so this only matters for inserts.)
  for (const auto &existing : s->poses) {
    if (fabsf(existing.t - k.t) < 0.05f) k.t = existing.t + 0.05f;
  }

  k.posX = px; k.posY = py; k.posZ = pz;
  k.pitch = pitch; k.yaw = yaw; k.roll = roll;
  k.fov = g_CamFOV;
  // Spline + Linear is the smoothest default: time-aware Hermite path
  // through the surrounding keyframes with constant-velocity progress
  // through each segment. Users who want a different feel can change
  // ease/path in the per-pose editor.
  k.ease = EASE_LINEAR;
  k.path = PATH_SPLINE;
  // If free-cam is currently entity-locked, ride along with that entity
  // during playback too. The world-space pos* values stay populated as a
  // fallback for the case where the entity no longer exists at playback.
  Sequence_CaptureLockForPose(k);
  s->poses.push_back(k);
  Sequence_SortByTime();

  // Move the playhead onto the new keyframe. For an append that's the new end
  // (its time is already 2s past the previous last, so the scrub shows the
  // advance and the timeline grew by 2s); for an insert it stays on the inserted
  // pose. Either way it lands exactly on a real keyframe, so it's a valid scrub
  // position that won't be clamped back.
  s_PlaybackTime = k.t;
  s_LastTickTime = s_PlaybackTime;

  // Find the new pose's index after sorting
  for (int i = 0; i < (int)s->poses.size(); ++i)
    if (fabsf(s->poses[i].t - k.t) < 0.0001f) return i;
  return -1;
}

// ============================================================
//  Playback: pose interpolation
// ============================================================

static void ApplyPoseAtTime(float t, const CameraSequence *s) {
  if (!s) return;
  // Vehicles first, so entity-locked keyframes resolve against where the car
  // will be shown at t. Moving (physics / velocity) only while playing.
  VehicleClip_ApplyAtTime(t, s_Playing);
  if (s->poses.empty()) return;

  // Single pose: just hold it
  if (s->poses.size() == 1) {
    const PoseKeyframe p = ResolvePose(s, 0, false);
    // If this lone pose is locked to a live entity, route through the
    // attach path too — otherwise we'd see lag while the camera sits
    // on a moving target.
    if (game::exists(s->poses[0].entity)) {
      SetCameraStateFromSequenceLocked(
          s->poses[0].entity, s->poses[0].localOffsetX,
          s->poses[0].localOffsetY, s->poses[0].localOffsetZ, p.pitch,
          p.yaw, p.roll, p.fov);
    } else {
      SetCameraStateFromSequence(p.posX, p.posY, p.posZ, p.pitch, p.yaw,
                                 p.roll, p.fov);
    }
    return;
  }

  // Find the segment [i, i+1] containing t
  int i = 0;
  for (int k = 0; k < (int)s->poses.size() - 1; ++k) {
    if (t >= s->poses[k].t && t <= s->poses[k + 1].t) {
      i = k; break;
    }
    if (k == (int)s->poses.size() - 2 && t > s->poses[k + 1].t) {
      i = k; // past end, clamp at last segment
    }
  }
  if (t < s->poses.front().t) i = 0;

  const int N = (int)s->poses.size();
  const bool closed = IsLoopClosedImpl(s);
  // Cycle period for closed loops: the seam pose's time. (We could
  // alternatively use TotalDuration, but pose[N-1].t is the canonical
  // wrap point since events past it don't make sense in a closed loop.)
  const float dur = closed ? s->poses[N - 1].t : 0.0f;

  // Resolve a and b. When closed and we're on the seam segment
  // [N-2, N-1], pose[N-1]'s values are substituted from pose[0] so the
  // wrap is bit-exact even if the user hasn't manually snapped them.
  const PoseKeyframe a = ResolvePose(s, i, closed);
  const PoseKeyframe b = ResolvePose(s, i + 1, closed);
  float segDur = b.t - a.t;
  float u = (segDur > 0.0001f) ? clampf((t - a.t) / segDur, 0.0f, 1.0f) : 0.0f;
  float te = ApplyEase(b.ease, u);

  float px, py, pz;
  float pitch, yaw, roll;

  if (b.path == PATH_SPLINE && N >= 2) {
    // Time-aware cubic Hermite across 4 control points (i-1, i, i+1, i+2).
    // For non-closed sequences, boundary clamping produces one-sided
    // slopes at start/end. For closed sequences, ResolveCtrl wraps the
    // neighbor indices and returns a time offset (±dur) so the slope
    // calculation sees the cyclic continuation — making velocity C1-
    // continuous across the seam.
    CtrlRef cp0 = ResolveCtrl(i - 1, N, closed, dur);
    CtrlRef cp3 = ResolveCtrl(i + 2, N, closed, dur);
    const PoseKeyframe p0 = ResolvePose(s, cp0.idx, closed);
    const PoseKeyframe p3 = ResolvePose(s, cp3.idx, closed);
    const float p0t = p0.t + cp0.tOffset;
    const float p3t = p3.t + cp3.tOffset;

    // We pass eased time into the spline via a scaled `t` value so the
    // ease shape (Linear / EaseInOut / etc.) reshapes progress through
    // the segment without breaking position continuity at boundaries.
    float tEased = a.t + te * (b.t - a.t);

    px = HermiteSpline1D(p0.posX, a.posX, b.posX, p3.posX,
                         p0t, a.t, b.t, p3t, tEased);
    py = HermiteSpline1D(p0.posY, a.posY, b.posY, p3.posY,
                         p0t, a.t, b.t, p3t, tEased);
    pz = HermiteSpline1D(p0.posZ, a.posZ, b.posZ, p3.posZ,
                         p0t, a.t, b.t, p3t, tEased);

    // Apply the same spline treatment to rotation. Unwrap angles
    // relative to the segment endpoints (a, b) so the spline takes the
    // short way around the ±180° seam instead of swinging through.
    float a_pitch = a.pitch;
    float b_pitch = unwrapAngle(b.pitch, a_pitch);
    float p0_pitch = unwrapAngle(p0.pitch, a_pitch);
    float p3_pitch = unwrapAngle(p3.pitch, b_pitch);

    float a_yaw = a.yaw;
    float b_yaw = unwrapAngle(b.yaw, a_yaw);
    float p0_yaw = unwrapAngle(p0.yaw, a_yaw);
    float p3_yaw = unwrapAngle(p3.yaw, b_yaw);

    float a_roll = a.roll;
    float b_roll = unwrapAngle(b.roll, a_roll);
    float p0_roll = unwrapAngle(p0.roll, a_roll);
    float p3_roll = unwrapAngle(p3.roll, b_roll);

    pitch = HermiteSpline1D(p0_pitch, a_pitch, b_pitch, p3_pitch,
                            p0t, a.t, b.t, p3t, tEased);
    yaw = HermiteSpline1D(p0_yaw, a_yaw, b_yaw, p3_yaw,
                          p0t, a.t, b.t, p3t, tEased);
    roll = HermiteSpline1D(p0_roll, a_roll, b_roll, p3_roll,
                           p0t, a.t, b.t, p3t, tEased);
  } else {
    // Linear path: simple lerp per axis, shortest-arc for rotation.
    px = lerpf(a.posX, b.posX, te);
    py = lerpf(a.posY, b.posY, te);
    pz = lerpf(a.posZ, b.posZ, te);
    pitch = lerpAngle(a.pitch, b.pitch, te);
    yaw   = lerpAngle(a.yaw,   b.yaw,   te);
    roll  = lerpAngle(a.roll,  b.roll,  te);
  }

  float fov = lerpf(a.fov, b.fov, te);

  // Native-attach when the active segment [i, i+1] is fully locked to
  // the same entity. The interpolated world coord we computed via the
  // spline is converted back to the entity's local frame and handed to
  // the camera driver, which uses ATTACH_CAM_TO_ENTITY for that frame.
  // The engine then positions the camera at render time (after physics)
  // instead of from our script-tick world coord — eliminating the one-
  // frame lag that otherwise looks like jitter on a fast-moving vehicle.
  //
  // We require BOTH endpoints locked to the SAME entity. Mixed lock
  // state means the spline crosses a "world<->entity" boundary; in that
  // case world-coord SET_CAM_COORD is still the right path (the lag is
  // unavoidable but the alternative — attach for only part of the
  // segment — would visibly snap).
  Entity segEntity = s->poses[i].entity;
  if (closed && (i + 1) == N - 1) {
    // Seam segment: pose[N-1] inherits pose[0]'s lock per ResolvePose.
    if (s->poses[0].entity != segEntity) segEntity = Entity{};
  } else if (i + 1 < N) {
    if (s->poses[i + 1].entity != segEntity) segEntity = Entity{};
  } else {
    segEntity = Entity{};
  }
  if (game::exists(segEntity)) {
    // Convert the spline result back into the entity's local frame so
    // the camera driver can attach with this offset.
    Vector3 local = game::worldToLocal(segEntity, vec(px, py, pz));
    SetCameraStateFromSequenceLocked(segEntity, local.x, local.y, local.z,
                                     pitch, yaw, roll, fov);
  } else {
    SetCameraStateFromSequence(px, py, pz, pitch, yaw, roll, fov);
  }
}

// ============================================================
//  Playback: event firing
// ============================================================

static void ApplyEffectValue(EffectKind kind, float value) {
  switch (kind) {
  case EFX_SHAKE_ENABLED:
    g_ShakeEnabled = value >= 0.5f;
    break;
  case EFX_SHAKE_PRESET: {
    int p = (int)(value + 0.5f);
    if (p >= 0 && p <= 4) {
      ApplyShakePreset(p);
      // Auto-enable shake when picking a non-Off preset (otherwise the
      // event silently writes amp/freq but nothing visible happens).
      // Off preset (0) leaves enabled state alone — explicit disable is
      // via SHAKE_ENABLED=0 event.
      if (p > 0) g_ShakeEnabled = true;
    }
    break;
  }
  case EFX_SHAKE_AMP:
    g_ShakeAmp = value;
    break;
  case EFX_SHAKE_FREQ:
    g_ShakeFreq = value;
    break;
  case EFX_SHAKE_SPEED_AMP:
    g_ShakeSpeedAmpCoupling = value;
    break;
  case EFX_SHAKE_SPEED_FREQ:
    g_ShakeSpeedFreqCoupling = value;
    break;
  case EFX_SHAKE_ROT_WEIGHT:
    g_ShakeRotWeight = value;
    break;
  case EFX_SHAKE_POS_WEIGHT:
    g_ShakePosWeight = value;
    break;
  case EFX_SHAKE_STOP_STILL:
    g_ShakeStopWhenStill = value >= 0.5f;
    break;
  case EFX_SHAKE_RANDOMIZE:
    // Fire-once trigger: re-roll the noise seeds. Value is meaningless.
    // If the user marked this event as `ramp` it'll re-roll every frame
    // during the ramp window — that produces a chaotic white-noise look
    // (sometimes desirable). For a single re-roll, use snap mode.
    RandomizeShakePattern();
    break;
  default:
    // Removed kinds (DoF, time, weather, walk mode, world freeze, world
    // speed/slow-motion) are silently ignored if they appear in an old
    // saved sequence. Slow motion now lives in the World & Scene menu.
    break;
  }
}

// For ramp events: find the previous event of the same kind (by index in
// the active sequence's event list). If found, returns its value at
// `out_prevVal` and its time at `out_prevT`; returns true on success.
static bool FindPrevEventOfKind(const CameraSequence *s, int curIdx,
                                EffectKind kind, float &out_prevT,
                                float &out_prevVal) {
  for (int i = curIdx - 1; i >= 0; --i) {
    if (s->events[i].kind == kind) {
      out_prevT = s->events[i].t;
      out_prevVal = s->events[i].value;
      return true;
    }
  }
  return false;
}

// Fire snap events whose t falls in (lastT, nowT]; for ramp events that
// are currently "in flight" (i.e. lastSameKind.t < nowT < this.t), apply
// the lerped value continuously.
// `firstTick` widens the lower bound to include lastT itself, so events
// scheduled exactly at the playback start time (e.g. t=0) fire on the
// very first frame instead of being skipped.
static void DriveEvents(const CameraSequence *s, float lastT, float nowT,
                        bool firstTick) {
  if (!s) return;

  // Pass 1: snap events. Window is (lastT, nowT] in normal flow, but
  // [lastT, nowT] on the first tick so t=0 events fire.
  for (int i = 0; i < (int)s->events.size(); ++i) {
    const EffectEvent &e = s->events[i];
    if (e.ramp) continue;
    bool inWindow = firstTick ? (e.t >= lastT && e.t <= nowT)
                              : (e.t > lastT && e.t <= nowT);
    if (inWindow) {
      ApplyEffectValue(e.kind, e.value);
    }
  }

  // Pass 2: ramp events — for each ramp event, if nowT is within its
  // active span (prevSameKind.t .. e.t], lerp.
  for (int i = 0; i < (int)s->events.size(); ++i) {
    const EffectEvent &e = s->events[i];
    if (!e.ramp) continue;
    float prevT, prevVal;
    if (!FindPrevEventOfKind(s, i, e.kind, prevT, prevVal)) {
      // No predecessor — treat as snap at e.t
      if (e.t > lastT && e.t <= nowT) ApplyEffectValue(e.kind, e.value);
      continue;
    }
    if (nowT >= prevT && nowT <= e.t && e.t > prevT) {
      float u = (nowT - prevT) / (e.t - prevT);
      ApplyEffectValue(e.kind, lerpf(prevVal, e.value, u));
    } else if (nowT > e.t && lastT <= e.t) {
      // Just crossed the end of the ramp — snap to final value
      ApplyEffectValue(e.kind, e.value);
    }
  }
}

// ============================================================
//  Mode lifecycle + per-frame tick
// ============================================================

bool Sequence_IsInMode() { return s_InMode; }

void Sequence_EnterMode() {
  if (s_InMode) return;
  s_InMode = true;
  s_LastFrameTick = 0;
  EnsureActive();
  // Use Free Camera's scripted-camera infrastructure so the view actually
  // gets taken over. We never run UpdateFreeCamera in this mode — the
  // sequence tick drives s_Pos* directly via SetCameraStateFromSequence
  // and pushes to the engine.
  if (!g_FreeCamActive) {
    InitFreeCamera();
  }
  // Drone mode is incompatible with keyframe authoring (it owns its own
  // physics-driven position state). Free-cam's follow mode, on the other
  // hand, is exactly what we want available while authoring — locking the
  // camera to a vehicle / ped while flying around composes naturally with
  // capturing keyframes that ride along with that entity. Sequence_Tick
  // never runs UpdateFreeCamera during playback (only when !s_Playing),
  // so the follow logic can't fight the playback driver.
  g_DroneMode = false;
}

void Sequence_ExitMode() {
  if (!s_InMode) return;
  Sequence_Stop();
  s_InMode = false;
  VehicleClip_Release();
  VehicleClip_DespawnGhosts();
  if (g_FreeCamActive) {
    DestroyFreeCamera();
  }
}

// ============================================================
//  In-world keyframe visualization
// ============================================================
//
// Draws a sphere at each pose keyframe and a thin polyline between
// consecutive poses so the user can see the camera path. The pose
// closest to the current scrub time is highlighted (larger + brighter)
// to act as a "you are here" cursor.
//
// For PATH_SPLINE segments we tessellate the Catmull-Rom curve so the
// preview line matches what playback will actually do.

// Project a world point and draw an overlay label there (skipped off screen).
static void DrawText3D(float x, float y, float z, const char *text, int r,
                       int g, int b, int a, float scale = 0.30f) {
  // Simple Camera's GTA V text scale 0.30 ~= 0.020 of the window height.
  draw::worldText(vec(x, y, z), text, scale * 0.066f, draw::rgba(r, g, b, a));
}

static void DrawLine3D(float x1, float y1, float z1, float x2, float y2,
                       float z2, int r, int g, int b, int a) {
  draw::worldLine(vec(x1, y1, z1), vec(x2, y2, z2), draw::rgba(r, g, b, a));
}

// Cheap position-only interpolation along a sequence's path. Used for
// placing event labels along the camera's trajectory at the event's
// scheduled time. Linear lerp is fine for label positioning; we don't
// need spline accuracy here.
static void ComputePosAtTime(float t, const CameraSequence *s,
                             float &outX, float &outY, float &outZ) {
  outX = outY = outZ = 0.0f;
  if (!s || s->poses.empty()) return;
  if (s->poses.size() == 1) {
    outX = s->poses[0].posX;
    outY = s->poses[0].posY;
    outZ = s->poses[0].posZ;
    return;
  }
  int i = 0;
  for (int k = 0; k < (int)s->poses.size() - 1; ++k) {
    if (t >= s->poses[k].t && t <= s->poses[k + 1].t) { i = k; break; }
    if (k == (int)s->poses.size() - 2 && t > s->poses[k + 1].t) i = k;
  }
  if (t < s->poses.front().t) i = 0;
  const bool closed = IsLoopClosedImpl(s);
  const PoseKeyframe a = ResolvePose(s, i, closed);
  const PoseKeyframe b = ResolvePose(s, i + 1, closed);
  float segDur = b.t - a.t;
  float u = (segDur > 0.0001f) ? clampf((t - a.t) / segDur, 0.0f, 1.0f) : 0.0f;
  outX = lerpf(a.posX, b.posX, u);
  outY = lerpf(a.posY, b.posY, u);
  outZ = lerpf(a.posZ, b.posZ, u);
}

// Compact, human-readable one-line summary of an event for the in-world
// label. Prefixed with "~" for ramp events so the visual distinguishes
// snap vs. lerp at a glance.
static std::string FormatEventLabel(const EffectEvent &e) {
  char buf[64];
  const char *p = e.ramp ? "~" : "";
  switch (e.kind) {
  case EFX_SHAKE_ENABLED:
    sprintf_s(buf, "%sShake %s", p, e.value >= 0.5f ? "On" : "Off"); break;
  case EFX_SHAKE_PRESET: {
    static const char *names[] = {"Off", "Subtle", "Handheld", "Vehicle",
                                  "Earthquake"};
    int idx = (int)(e.value + 0.5f);
    if (idx < 0) idx = 0; if (idx > 4) idx = 4;
    sprintf_s(buf, "%sPreset:%s", p, names[idx]); break;
  }
  case EFX_SHAKE_AMP:        sprintf_s(buf, "%sAmp:%.2f",     p, e.value); break;
  case EFX_SHAKE_FREQ:       sprintf_s(buf, "%sFreq:%.1f",    p, e.value); break;
  case EFX_SHAKE_SPEED_AMP:  sprintf_s(buf, "%sSpdAmp:%.2f",  p, e.value); break;
  case EFX_SHAKE_SPEED_FREQ: sprintf_s(buf, "%sSpdFreq:%.2f", p, e.value); break;
  case EFX_SHAKE_ROT_WEIGHT: sprintf_s(buf, "%sRotW:%.2f",    p, e.value); break;
  case EFX_SHAKE_POS_WEIGHT: sprintf_s(buf, "%sPosW:%.2f",    p, e.value); break;
  case EFX_SHAKE_STOP_STILL:
    sprintf_s(buf, "%sStopStill %s", p, e.value >= 0.5f ? "On" : "Off"); break;
  case EFX_SHAKE_RANDOMIZE:
    sprintf_s(buf, "%sRandomize!", p); break;
  default: sprintf_s(buf, "%s(legacy)", p); break;
  }
  return buf;
}

// Keyframe markers + path preview on ViceHook's overlay (the game has no
// script DRAW_MARKER / DRAW_LINE): dots for keyframes, dotted path, labels.
// The overlay is its own window, so none of this lands in captures.
static void DrawSequenceMarkers() {
  if (!g_SequenceShowMarkers) return;
  // Vehicle paths first: they show before any keyframe exists.
  VehicleClip_DrawPath(s_PlaybackTime, s_Playing);
  CameraSequence *s = Sequence_Active();
  if (!s || s->poses.empty()) return;

  const int N = (int)s->poses.size();
  const bool closed = IsLoopClosedImpl(s);

  int currentIdx = 0;
  float bestDt = 1e9f;
  for (int i = 0; i < N; ++i) {
    float d = fabsf(s->poses[i].t - s_PlaybackTime);
    if (d < bestDt) { bestDt = d; currentIdx = i; }
  }
  bool hasCurrent = bestDt < 0.5f;

  for (int i = 0; i < N; ++i) {
    if (closed && i == N - 1) continue; // duplicate of pose[0]
    const PoseKeyframe p = ResolvePose(s, i, closed);
    bool isEditing = (i == s_EditingPoseIdx);
    bool isCurrent = hasCurrent && (i == currentIdx || (closed && i == 0 && currentIdx == N - 1));
    bool isSeam = closed && i == 0;
    bool isLockedLive = game::exists(p.entity);
    int r, g, b;
    float sizePx;
    if (isEditing)         { r = 255; g =   0; b = 255; sizePx = 14.f; }
    else if (isCurrent)    { r = 255; g = 220; b =   0; sizePx = 12.f; }
    else if (isSeam)       { r =   0; g = 220; b = 255; sizePx = 12.f; }
    else if (isLockedLive) { r =  60; g = 180; b = 200; sizePx = 10.f; }
    else { r = g_SeqMarkerR; g = g_SeqMarkerG; b = g_SeqMarkerB; sizePx = 6.f + g_SeqMarkerSize * 12.f; }
    int a = s_Playing ? 90 : 200;
    if (isEditing) a = 230;
    if (isSeam && !s_Playing) a = 230;
    draw::worldDot(vec(p.posX, p.posY, p.posZ), sizePx, draw::rgba(r, g, b, a));
    // Facing indicator
    float yawRad = p.yaw * DEG2RAD_F, pitchRad = p.pitch * DEG2RAD_F;
    float dx = -sinf(yawRad) * cosf(pitchRad), dy = cosf(yawRad) * cosf(pitchRad), dz = sinf(pitchRad);
    const float arrowLen = isEditing ? 1.2f : 0.8f;
    DrawLine3D(p.posX, p.posY, p.posZ, p.posX + dx * arrowLen, p.posY + dy * arrowLen,
               p.posZ + dz * arrowLen, r, g, b, a);
    char poseLabel[48];
    const char *lockTag = isLockedLive ? " [L]" : "";
    if (isSeam) sprintf_s(poseLabel, "KF 0 / Loop%s  %.1fs", lockTag, p.t);
    else        sprintf_s(poseLabel, "KF %d%s  %.1fs", i, lockTag, p.t);
    DrawText3D(p.posX, p.posY, p.posZ + 0.5f, poseLabel, r, g, b, s_Playing ? 140 : 230, 0.32f);
  }

  // Path preview: spline segments sampled so the line matches playback.
  const int subdiv = 16;
  const float dur = closed ? s->poses[N - 1].t : 0.0f;
  for (int i = 0; i + 1 < N; ++i) {
    const PoseKeyframe a = ResolvePose(s, i, closed);
    const PoseKeyframe b = ResolvePose(s, i + 1, closed);
    int alpha = s_Playing ? 80 : 150;
    bool seam = closed && (i + 1) == N - 1;
    int lr = seam ? 0 : g_SeqPathR, lg = seam ? 220 : g_SeqPathG, lb = seam ? 255 : g_SeqPathB;
    if (b.path == PATH_SPLINE) {
      CtrlRef cp0 = ResolveCtrl(i - 1, N, closed, dur);
      CtrlRef cp3 = ResolveCtrl(i + 2, N, closed, dur);
      const PoseKeyframe p0 = ResolvePose(s, cp0.idx, closed);
      const PoseKeyframe p3 = ResolvePose(s, cp3.idx, closed);
      const float p0t = p0.t + cp0.tOffset, p3t = p3.t + cp3.tOffset;
      float prevX = a.posX, prevY = a.posY, prevZ = a.posZ;
      for (int k = 1; k <= subdiv; ++k) {
        float tt = a.t + (float)k / (float)subdiv * (b.t - a.t);
        float x = HermiteSpline1D(p0.posX, a.posX, b.posX, p3.posX, p0t, a.t, b.t, p3t, tt);
        float y = HermiteSpline1D(p0.posY, a.posY, b.posY, p3.posY, p0t, a.t, b.t, p3t, tt);
        float z = HermiteSpline1D(p0.posZ, a.posZ, b.posZ, p3.posZ, p0t, a.t, b.t, p3t, tt);
        DrawLine3D(prevX, prevY, prevZ, x, y, z, lr, lg, lb, alpha);
        prevX = x; prevY = y; prevZ = z;
      }
    } else {
      DrawLine3D(a.posX, a.posY, a.posZ, b.posX, b.posY, b.posZ, lr, lg, lb, alpha);
    }
  }

  // Timestamp ticks along the path
  float tsStep = SeqTimeLabelStep();
  if (tsStep > 0.0f) {
    float pathDur = s->poses[N - 1].t;
    int ta = s_Playing ? 110 : 180;
    for (float sec = tsStep; sec < pathDur; sec += tsStep) {
      bool nearKf = false;
      for (int i = 0; i < N; ++i)
        if (fabsf(s->poses[i].t - sec) < 0.2f) { nearKf = true; break; }
      if (nearKf) continue;
      float x, y, z;
      ComputePosAtTime(sec, s, x, y, z);
      char buf[16];
      if (sec == floorf(sec)) sprintf_s(buf, "%ds", (int)sec);
      else                    sprintf_s(buf, "%.1fs", sec);
      DrawText3D(x, y, z + 0.15f, buf, g_SeqPathR, g_SeqPathG, g_SeqPathB, ta, 0.24f);
    }
  }

  // Event labels at their scheduled spot on the path
  float lastT = -1.0f;
  int stackCount = 0;
  for (int i = 0; i < (int)s->events.size(); ++i) {
    const EffectEvent &e = s->events[i];
    float ex, ey, ez;
    ComputePosAtTime(e.t, s, ex, ey, ez);
    if (fabsf(e.t - lastT) < 0.05f) stackCount++;
    else { stackCount = 0; lastT = e.t; }
    int r = 255, g = 160, b = 80;
    if (e.kind == EFX_SHAKE_RANDOMIZE) { r = 255; g = 80; b = 220; }
    else if (e.kind >= EFX_COUNT) { r = g = b = 140; }
    int a = s_Playing ? 130 : 220;
    std::string label = FormatEventLabel(e);
    float zOff = 0.9f + 0.3f * stackCount;
    DrawText3D(ex, ey, ez + zOff, label.c_str(), r, g, b, a, 0.28f);
    DrawLine3D(ex, ey, ez, ex, ey, ez + zOff - 0.1f, r, g, b, a / 2);
  }
}

void Sequence_DrawMarkers() {
  if (s_InMode) DrawSequenceMarkers();
}

bool Sequence_TeleportToStart() {
  CameraSequence *s = Sequence_Active();
  if (!s || s->poses.empty()) return false;
  const PoseKeyframe &p = s->poses.front();
  FreeCam_SetPose(p.posX, p.posY, p.posZ, p.pitch, p.yaw, p.roll, p.fov);
  return true;
}

void Sequence_FrameTick() {
  if (!s_InMode) return;
  // Game time follows slow motion (camera and vehicles stay in step with the
  // world). Frozen, the game's frame time is 0: play on real time instead, so
  // the camera can move through the frozen scene.
  // tickDt counts every game frame since the last tick (frames we didn't run
  // on included), so the playhead keeps pace with the world.
  float dt = (WorldTimeScaleEffective() == 0.0f && !render::active()) ? game::tickWallDt() : game::tickDt();

  static bool s_PrevTickPlaying = false;
  Sequence_Tick(dt);

  // Detach once on playing -> stopped so free-fly can translate again (an
  // attached camera ignores SET_CAM_COORD).
  if (s_PrevTickPlaying && !s_Playing) SequenceDetachCamera();
  s_PrevTickPlaying = s_Playing;

  // Parked on the playhead while authoring (the tick drives them while playing).
  if (!s_Playing) VehicleClip_ApplyAtTime(s_PlaybackTime, false);

  CameraSequence *sFt = Sequence_Active();
  bool cameraDriven = s_Playing && sFt && !sFt->poses.empty();
  if (!cameraDriven && g_FreeCamActive) UpdateFreeCamera();
}

void Sequence_Tick(float dt) {
  if (!s_InMode) return;

  // Hotkeys (only while in Sequence mode, and not while the menu has the keys)
  if (!g_MenuOpen && !render::active()) {
    if (input::keyPressed(g_SeqHotkeyAdd))  { Sequence_CapturePoseAtCurrentTime(); }
    if (input::keyPressed(g_SeqHotkeyPlay)) { Sequence_TogglePlay(); }
    if (input::keyPressed(g_SeqHotkeyStop)) { Sequence_Stop(); }
    if (input::keyPressed(g_SeqHotkeyNext)) { Sequence_JumpToNextPose(); }
  }

  if (s_Playing) {
    CameraSequence *s = Sequence_Active();
    bool hasPoses = s && !s->poses.empty();
    if (!hasPoses && !VehicleClip_HasData()) {
      Sequence_Stop();
      return;
    }
    float speed = s->playbackSpeed > 0.0f ? s->playbackSpeed : 1.0f;
    bool firstTick = s_FirstPlayTick;
    s_FirstPlayTick = false;
    bool wrapped = false;
    s_PlaybackTime += dt * speed;
    float dur = Sequence_TotalDuration();
    if (s_PlaybackTime >= dur) {
      if (s->loop && dur > 0.0001f) {
        DriveEvents(s, s_LastTickTime, dur, firstTick);
        s_PlaybackTime = fmodf(s_PlaybackTime, dur);
        s_LastTickTime = 0.0f;
        wrapped = true;
      } else {
        s_PlaybackTime = dur;
        s_Playing = false;
        g_SequencePlaybackActive = false;
        RestoreShakeSnapshot();
      }
    }
    ApplyPoseAtTime(s_PlaybackTime, s);
    DriveEvents(s, s_LastTickTime, s_PlaybackTime, firstTick || wrapped);
    s_LastTickTime = s_PlaybackTime;
    if (hasPoses) SequencePushToEngine(dt); // own the camera only with keyframes
  }
}

// ============================================================
//  Persistence - <plugin dir>\SimpleCamera_Sequences\<name>.json
//  (same JSON as Simple Camera, minus the vehicle clips)
// ============================================================

static void GetSeqDir(char *outDir, size_t bufSize) {
  sprintf_s(outDir, bufSize, "%sSimpleCamera_Sequences", game::pluginDir());
  CreateDirectoryA(outDir, NULL);
}

static void GetSeqJsonPath(const char *seqName, char *outPath, size_t bufSize) {
  char dir[MAX_PATH];
  GetSeqDir(dir, sizeof(dir));
  char safe[128];
  size_t n = 0;
  for (const char *p = seqName; *p && n < sizeof(safe) - 1; ++p) {
    char c = *p;
    bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_' || c == ' ';
    safe[n++] = ok ? c : '_';
  }
  safe[n] = '\0';
  sprintf_s(outPath, bufSize, "%s\\%s.json", dir, safe);
}

// ---- Minimal JSON scanning helpers (sequence side) ----
static const char *SqWs(const char *p) {
  while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
  return p;
}
static const char *SqAfterKey(const char *base, const char *end, const char *key) {
  char pat[40];
  sprintf_s(pat, "\"%s\"", key);
  size_t plen = strlen(pat);
  for (const char *p = base; p + plen <= end; ++p) {
    if (strncmp(p, pat, plen) == 0) {
      p = SqWs(p + plen);
      if (*p == ':') return SqWs(p + 1);
      return SqWs(p);
    }
  }
  return nullptr;
}
static void SqWriteStr(FILE *f, const char *s) { // JSON-escape quotes/backslash
  for (; *s; ++s) {
    if (*s == '"' || *s == '\\') fputc('\\', f);
    fputc(*s, f);
  }
}

static void WritePoseJson(FILE *f, const PoseKeyframe &p, bool last) {
  fprintf(f,
          "    {\"t\":%.3f,\"x\":%.3f,\"y\":%.3f,\"z\":%.3f,\"pitch\":%.3f,"
          "\"yaw\":%.3f,\"roll\":%.3f,\"fov\":%.3f,\"ease\":%d,\"path\":%d,"
          "\"locked\":%d,\"locX\":%.3f,\"locY\":%.3f,\"locZ\":%.3f,"
          "\"lEntP\":%.3f,\"lEntY\":%.3f,\"lEntR\":%.3f,"
          "\"lEpX\":%.3f,\"lEpY\":%.3f,\"lEpZ\":%.3f}%s\n",
          p.t, p.posX, p.posY, p.posZ, p.pitch, p.yaw, p.roll, p.fov,
          (int)p.ease, (int)p.path, p.entity.valid() ? 1 : 0, p.localOffsetX,
          p.localOffsetY, p.localOffsetZ, p.lockEntPitch, p.lockEntYaw,
          p.lockEntRoll, p.lockEntPosX, p.lockEntPosY, p.lockEntPosZ,
          last ? "" : ",");
}

static void WriteEventJson(FILE *f, const EffectEvent &e, bool last) {
  fprintf(f, "    {\"t\":%.3f,\"kind\":%d,\"value\":%.4f,\"ramp\":%d}%s\n", e.t,
          (int)e.kind, e.value, e.ramp ? 1 : 0, last ? "" : ",");
}

static void ParsePoseJson(const char *start, const char *end, PoseKeyframe &p) {
  p = PoseKeyframe{};
  p.ease = EASE_LINEAR;
  p.path = PATH_LINEAR;
  const char *k;
  if ((k = SqAfterKey(start, end, "t")))     p.t = (float)atof(k);
  if ((k = SqAfterKey(start, end, "x")))     p.posX = (float)atof(k);
  if ((k = SqAfterKey(start, end, "y")))     p.posY = (float)atof(k);
  if ((k = SqAfterKey(start, end, "z")))     p.posZ = (float)atof(k);
  if ((k = SqAfterKey(start, end, "pitch"))) p.pitch = (float)atof(k);
  if ((k = SqAfterKey(start, end, "yaw")))   p.yaw = (float)atof(k);
  if ((k = SqAfterKey(start, end, "roll")))  p.roll = (float)atof(k);
  if ((k = SqAfterKey(start, end, "fov")))   p.fov = (float)atof(k);
  if ((k = SqAfterKey(start, end, "ease")))  p.ease = (EaseType)atoi(k);
  if ((k = SqAfterKey(start, end, "path")))  p.path = (PathType)atoi(k);
  if ((k = SqAfterKey(start, end, "locX")))  p.localOffsetX = (float)atof(k);
  if ((k = SqAfterKey(start, end, "locY")))  p.localOffsetY = (float)atof(k);
  if ((k = SqAfterKey(start, end, "locZ")))  p.localOffsetZ = (float)atof(k);
  if ((k = SqAfterKey(start, end, "lEntP"))) p.lockEntPitch = (float)atof(k);
  if ((k = SqAfterKey(start, end, "lEntY"))) p.lockEntYaw = (float)atof(k);
  if ((k = SqAfterKey(start, end, "lEntR"))) p.lockEntRoll = (float)atof(k);
  if ((k = SqAfterKey(start, end, "lEpX")))  p.lockEntPosX = (float)atof(k);
  if ((k = SqAfterKey(start, end, "lEpY")))  p.lockEntPosY = (float)atof(k);
  if ((k = SqAfterKey(start, end, "lEpZ")))  p.lockEntPosZ = (float)atof(k);
  p.entity = Entity{}; // handles are session-scoped — never restored
}

static void ParseEventJson(const char *start, const char *end, EffectEvent &e) {
  e = EffectEvent{};
  const char *k;
  if ((k = SqAfterKey(start, end, "t")))     e.t = (float)atof(k);
  if ((k = SqAfterKey(start, end, "kind")))  e.kind = (EffectKind)atoi(k);
  if ((k = SqAfterKey(start, end, "value"))) e.value = (float)atof(k);
  if ((k = SqAfterKey(start, end, "ramp")))  e.ramp = atoi(k) != 0;
}

// Iterate the flat {...} objects of a named array within [data,end), invoking
// `fn(objStart, objEnd)` for each. Objects must contain no nested braces (poses
// and events are flat scalars), so a plain '}' scan terminates each.
template <typename F>
static void ForEachArrayObject(const char *data, const char *end,
                               const char *arrayKey, F fn) {
  const char *ak = SqAfterKey(data, end, arrayKey);
  if (!ak) return;
  const char *p = strchr(ak, '[');
  if (!p || p >= end) return;
  ++p;
  while (p < end) {
    p = SqWs(p);
    if (*p == ']' || *p == 0) break;
    if (*p != '{') { ++p; continue; }
    const char *objEnd = strchr(p, '}');
    if (!objEnd || objEnd >= end) break;
    fn(p, objEnd);
    p = objEnd + 1;
  }
}

static void ParseSequenceJson(const char *data, int len, CameraSequence &seq) {
  const char *end = data + len;
  seq.playbackSpeed = 1.0f;
  const char *k = SqAfterKey(data, end, "name");
  if (k) {
    k = SqWs(k);
    if (*k == '"') {
      ++k;
      std::string nm;
      while (*k && *k != '"') {
        if (*k == '\\' && k[1]) ++k;
        nm.push_back(*k++);
      }
      seq.name = nm;
    }
  }
  if (seq.name.empty()) seq.name = "Untitled";
  if ((k = SqAfterKey(data, end, "loop"))) seq.loop = atoi(k) != 0;
  if ((k = SqAfterKey(data, end, "playbackSpeed")))
    seq.playbackSpeed = (float)atof(k);
  ForEachArrayObject(data, end, "poses", [&](const char *a, const char *b) {
    PoseKeyframe pk; ParsePoseJson(a, b, pk); seq.poses.push_back(pk);
  });
  ForEachArrayObject(data, end, "events", [&](const char *a, const char *b) {
    EffectEvent ev; ParseEventJson(a, b, ev); seq.events.push_back(ev);
  });
  // The interpolators and event scan assume ascending time; a hand-edited or
  // out-of-order file must not feed them a negative segment duration.
  std::sort(seq.poses.begin(), seq.poses.end(),
            [](const PoseKeyframe &a, const PoseKeyframe &b) { return a.t < b.t; });
  std::sort(seq.events.begin(), seq.events.end(),
            [](const EffectEvent &a, const EffectEvent &b) { return a.t < b.t; });
}

// Write sequence `idx` as a merged JSON file. The clip section uses the runtime
// (singleton) clips, so the caller must ensure those belong to `idx` — true for
// the active sequence and during migration.
static void SaveSequenceJson(int idx) {
  if (idx < 0 || idx >= (int)s_Sequences.size()) return;
  const CameraSequence &s = s_Sequences[idx];
  // Don't persist a completely empty sequence: Camera Sequence mode opens on a
  // fresh scratch sequence, and switching away must not litter the folder.
  if (s.poses.empty() && s.events.empty() && VehicleClip_Count() == 0) return;
  char path[MAX_PATH];
  GetSeqJsonPath(s.name.c_str(), path, sizeof(path));
  FILE *f = nullptr;
  if (fopen_s(&f, path, "wb") != 0 || !f) return;
  fprintf(f, "{\n  \"version\": 1,\n  \"name\": \"");
  SqWriteStr(f, s.name.c_str());
  fprintf(f, "\",\n  \"loop\": %d,\n  \"playbackSpeed\": %.4f,\n", s.loop ? 1 : 0,
          s.playbackSpeed);
  fprintf(f, "  \"poses\": [\n");
  for (int i = 0; i < (int)s.poses.size(); ++i)
    WritePoseJson(f, s.poses[i], i + 1 == (int)s.poses.size());
  fprintf(f, "  ],\n  \"events\": [\n");
  for (int i = 0; i < (int)s.events.size(); ++i)
    WriteEventJson(f, s.events[i], i + 1 == (int)s.events.size());
  fprintf(f, "  ],\n");
  // The runtime clips belong to the active sequence: every caller saves that one.
  VehicleClip_WriteClipsJson(f);
  fprintf(f, "  \"game\": \"ViceHook\"\n}\n");
  fclose(f);
}

// Append a fresh, empty sequence and make it the active one (without touching
// the saved sequences already in the list). Used so Camera Sequence mode always
// opens on a blank take instead of auto-loading a previous one.
// Load the active sequence's vehicle clips from its JSON (none: clear them).
static void LoadActiveSequenceClips() {
  CameraSequence *s = Sequence_Active();
  if (!s) { VehicleClip_Clear(); return; }
  char path[MAX_PATH];
  GetSeqJsonPath(s->name.c_str(), path, sizeof(path));
  FILE *f = nullptr;
  if (fopen_s(&f, path, "rb") != 0 || !f) { VehicleClip_Clear(); return; }
  fseek(f, 0, SEEK_END);
  long len = ftell(f);
  fseek(f, 0, SEEK_SET);
  std::vector<char> buf((size_t)(len > 0 ? len : 0) + 1);
  size_t rd = len > 0 ? fread(buf.data(), 1, (size_t)len, f) : 0;
  fclose(f);
  buf[rd] = 0;
  if (!VehicleClip_ParseClipsFromBuffer(buf.data(), (int)rd)) VehicleClip_Clear();
}

static void StartFreshActiveSequence() {
  CameraSequence s;
  s.name = "Untitled";
  s.loop = false;
  s.playbackSpeed = 1.0f;
  s_Sequences.push_back(s);
  s_ActiveIdx = (int)s_Sequences.size() - 1;
  Sequence_Stop();
}

void Sequence_LoadAll() {
  VehicleClip_Clear();
  s_Sequences.clear();
  s_ActiveIdx = -1;

  // Load every per-sequence JSON file from the sequences directory.
  char dir[MAX_PATH];
  GetSeqDir(dir, sizeof(dir));
  char pattern[MAX_PATH];
  sprintf_s(pattern, "%s\\*.json", dir);
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA(pattern, &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do {
      if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
      char full[MAX_PATH];
      sprintf_s(full, "%s\\%s", dir, fd.cFileName);
      FILE *f = nullptr;
      if (fopen_s(&f, full, "rb") != 0 || !f) continue;
      fseek(f, 0, SEEK_END);
      long len = ftell(f);
      fseek(f, 0, SEEK_SET);
      if (len <= 0) { fclose(f); continue; }
      std::vector<char> buf((size_t)len + 1);
      size_t rd = fread(buf.data(), 1, (size_t)len, f);
      fclose(f);
      buf[rd] = 0;
      CameraSequence seq;
      seq.loop = false;
      seq.playbackSpeed = 1.0f;
      ParseSequenceJson(buf.data(), (int)rd, seq);
      s_Sequences.push_back(seq);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
  }


  // Don't auto-activate a saved sequence. Saved takes stay in the list (pick one
  // from Select Active when you want it), but Camera Sequence mode always opens
  // on a fresh, empty sequence — so a previous take's keyframes and vehicle
  // ghosts never stream in unasked (which was unloading nearby LODs on entry).
  StartFreshActiveSequence();
}

void Sequence_SaveAll() {
  // Only the active sequence can be edited, so persisting it (with its clips) is
  // sufficient; the others were written when last active / on switch-away.
  SaveSequenceJson(s_ActiveIdx);
}
