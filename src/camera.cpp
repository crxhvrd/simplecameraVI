// Simple Camera (ViceHook) - free camera. Ported from Simple Camera (GTA V) camera.cpp:
// same flight model (Euler / quaternion, drone physics, procedural shake,
// follow + rigid follow, IGCS offsets); the game's natives and input underneath.
#include "autodrive.h"
#include "camdrive.h"
#include "reshade_link.h"
#include "camera.h"
#include "igcs_bridge.h"
#include "input.h"
#include "render.h"
#include "draw.h"
#include "probe.h"
#include "menu.h"
#include "phonecam.h"
#include "sequence.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>

using game::vec;

// ============================================================
//  Globals
// ============================================================
bool g_FreeCamActive = false;
float g_CamSpeed = 1.0f;
float g_CamSensitivity = 1.0f;
float g_CamFOV = 50.0f;
float g_CamRoll = 0.0f;
float g_RollSpeed = 1.0f;
float g_ZoomSpeed = 1.0f;
bool g_LockCamera = false;
bool g_EnablePlayerMovement = false;
bool g_LockHeight = false;
bool g_RotationEngine = false;
bool g_InvertMouseY = false;

int g_FollowMode = 0;
bool g_FollowRigidMode = false;

bool g_DroneMode = false;
float g_DroneDrag = 3.0f;
float g_DroneAcceleration = 15.0f;
float g_DroneGravity = 0.0f;
float g_DroneBanking = 15.0f;
float g_DroneRotSmoothing = 8.0f;
float g_DroneFovSmoothing = 5.0f;

bool g_ShakeEnabled = false;
int g_ShakePreset = 0;
float g_ShakeAmp = 0.0f;
float g_ShakeFreq = 4.0f;
float g_ShakeSpeedAmpCoupling = 1.0f;
float g_ShakeSpeedFreqCoupling = 0.5f;
float g_ShakeRotWeight = 1.0f;
float g_ShakePosWeight = 1.0f;
float g_ShakeSpeedRefMax = 30.0f;
bool g_ShakeStopWhenStill = false;

bool g_HidePlayer = true;
int g_HideGameHud = 1;
bool g_StreamAroundCamera = true;
bool g_RememberCamPosition = false;
float g_WorldTimeScale = 1.0f;
bool g_FreezeWorld = false;
int g_IgcsSessionWorld = 0;
int g_FreezeMethod = 0;
int g_FreezeKey = 'F';
bool g_IgcsFreeze = false;
double g_IgnoreKeysUntil = 0;

// Time scale 0 for a time-scale freeze or an IGCS session. A Full Pause uses
// time scale 0 too for the frames before it takes hold.
constexpr uint64_t kSetHudEnabled = 0xE51744387071BD00ull;

float WorldTimeScaleEffective() {
  if (render::active()) return render::timeScale(); // a render owns the clock
  return (g_FreezeWorld || g_IgcsFreeze) ? 0.0f : g_WorldTimeScale;
}
bool g_TimePaused = false;
int g_TimeHour = 12, g_TimeMinute = 0;
bool g_ShowCamHud = true;

bool g_MenuOpen = false;
int g_CameraMode = -1;
bool g_SequencePlaybackActive = false;

// ============================================================
//  Internal state
// ============================================================
static const float PI = game::kPi;
static const float DEG2RAD = game::kDeg2Rad;

static int s_Cam = -1;
static float s_PosX = 0, s_PosY = 0, s_PosZ = 0;
static float s_Pitch = 0, s_Yaw = 0;
static float s_IgcsOffsetX = 0, s_IgcsOffsetY = 0, s_IgcsOffsetZ = 0;
static float s_IgcsPitchOffset = 0, s_IgcsYawOffset = 0, s_IgcsRollOffset = 0;
static Entity s_FrozenPed;
static bool s_HasSavedPosition = false;
static bool s_FocusSet = false;
static double s_VerifyAt = 0;

// Follow attach state (file scope so teardown can reset it)
static bool s_IsAttached = false;
static Entity s_AttachedEntity;
static Vector3 s_LocalOffset = vec(0, 0, 0);
static bool s_HaveLastTarget = false;
static Vector3 s_LastTargetPos = vec(0, 0, 0), s_LastTargetRot = vec(0, 0, 0);

// Gameplay-camera look fallback (mouse hook never saw motion)
static bool s_HaveGpRot = false;
static Vector3 s_LastGpRot = vec(0, 0, 0);

// Drone physics
static float s_DroneVelX = 0, s_DroneVelY = 0, s_DroneVelZ = 0;
static float s_DroneYawRate = 0, s_DronePitchRate = 0, s_DroneRollRate = 0;
static float s_DroneFovRate = 0;

// Shake
static float s_ShakePhase = 0.0f;
static bool s_HasPrevPos = false;
static float s_PrevPosX = 0, s_PrevPosY = 0, s_PrevPosZ = 0;
static float s_ShakeSeeds[6] = {17.31f, 41.07f, 73.59f, 11.27f, 53.83f, 97.41f};
static float s_ShakeAxisFreqMul[6] = {1.000f, 1.073f, 0.927f, 1.131f, 0.893f, 1.211f};
static float s_ShakeMotionFactor = 1.0f;

// Sequence attach state
static bool s_SequenceAttachActive = false;
static Entity s_SequenceAttachEntity;
static float s_SequenceAttachOffX = 0, s_SequenceAttachOffY = 0, s_SequenceAttachOffZ = 0;

static float wrap180(float a) {
  while (a > 180.0f) a -= 360.0f;
  while (a <= -180.0f) a += 360.0f;
  return a;
}

Entity FollowTarget() {
  if (g_FollowMode == 1) return game::playerPed();
  if (g_FollowMode == 2) return game::playerVehicle();
  return Entity{};
}

// ============================================================
//  Quaternions (acrobatic mode) - unchanged from Simple Camera
// ============================================================
struct Quat { float w, x, y, z; };

static Quat MultiplyQuat(const Quat &a, const Quat &b) {
  return {a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
          a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
          a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
          a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w};
}
static Quat AxisAngleToQuat(float ax, float ay, float az, float angleRad) {
  float h = angleRad * 0.5f, s = sinf(h);
  return {cosf(h), ax * s, ay * s, az * s};
}
static Quat NormalizeQuat(const Quat &q) {
  float len = sqrtf(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
  if (len > 0.00001f) return {q.w / len, q.x / len, q.y / len, q.z / len};
  return {1, 0, 0, 0};
}
static float s_LastRoll = 0.0f;
static void QuatToEuler(const Quat &q, float &pitchOut, float &yawOut, float &rollOut) {
  float m11 = 1.0f - 2.0f * (q.y * q.y + q.z * q.z);
  float m12 = 2.0f * (q.x * q.y - q.z * q.w);
  float m21 = 2.0f * (q.x * q.y + q.z * q.w);
  float m22 = 1.0f - 2.0f * (q.x * q.x + q.z * q.z);
  float m31 = 2.0f * (q.x * q.z - q.y * q.w);
  float m32 = 2.0f * (q.y * q.z + q.x * q.w);
  float m33 = 1.0f - 2.0f * (q.x * q.x + q.y * q.y);
  pitchOut = asinf(std::max(-1.0f, std::min(1.0f, m32))) * (180.0f / PI);
  if (fabsf(m32) < 0.999f) {
    yawOut = atan2f(-m12, m22) * (180.0f / PI);
    rollOut = atan2f(-m31, m33) * (180.0f / PI);
    s_LastRoll = rollOut;
  } else {
    yawOut = atan2f(m21, m11) * (180.0f / PI);
    yawOut += (m32 < 0) ? -s_LastRoll : s_LastRoll;
    rollOut = s_LastRoll;
  }
}
static Quat EulerToQuat(float pitchDeg, float yawDeg, float rollDeg) {
  Quat qYaw = AxisAngleToQuat(0, 0, 1, -yawDeg * DEG2RAD);
  Quat qPitch = AxisAngleToQuat(1, 0, 0, pitchDeg * DEG2RAD);
  Quat qRoll = AxisAngleToQuat(0, 1, 0, rollDeg * DEG2RAD);
  return MultiplyQuat(MultiplyQuat(qYaw, qPitch), qRoll);
}
static Quat s_AcroMatrix = {1, 0, 0, 0};

// ============================================================
//  Procedural shake - unchanged from Simple Camera
// ============================================================
static float ShakeNoise1D(float t, float seed) {
  return sinf(t + seed) * 0.5714f + sinf(t * 2.03f + seed * 1.7f) * 0.2857f +
         sinf(t * 4.11f + seed * 2.3f) * 0.1429f;
}
struct ShakePresetData { float amp, freq, spdAmp, spdFreq; };
static const ShakePresetData kShakePresets[5] = {
    {0.00f, 4.0f, 0.0f, 0.0f},  {0.15f, 2.5f, 0.5f, 0.3f}, {0.40f, 4.0f, 1.0f, 0.5f},
    {0.70f, 6.0f, 1.5f, 1.0f},  {1.50f, 10.0f, 0.0f, 0.0f},
};

void ApplyShakePreset(int preset) {
  if (preset < 0 || preset > 4) return;
  const ShakePresetData &p = kShakePresets[preset];
  g_ShakeAmp = p.amp;
  g_ShakeFreq = p.freq;
  g_ShakeSpeedAmpCoupling = p.spdAmp;
  g_ShakeSpeedFreqCoupling = p.spdFreq;
  g_ShakePreset = preset;
}

void RandomizeShakePattern() {
  for (int i = 0; i < 6; ++i) {
    s_ShakeSeeds[i] = (rand() / (float)RAND_MAX) * 1000.0f;
    s_ShakeAxisFreqMul[i] = 0.80f + (rand() / (float)RAND_MAX) * 0.45f;
  }
  s_ShakePhase = 0.0f;
}

// dt may be negative or zero for sequences: it is the change of the SEQUENCE clock since the last push, so the shake
// follows the timeline - a render that holds or rewinds the clock to its frame marks holds or rewinds the shake too
// (12-11: the shake ran on per-tick dt, and a render ticks many times per output frame - flush frames, motion-blur
// sample waits - so rendered shake came out faster than live).
static float s_ShakeLastSpeed = 0.0f;
static void ComputeShakeOffsets(float dt, float &dx, float &dy, float &dz, float &dPitch,
                                float &dYaw, float &dRoll) {
  dx = dy = dz = dPitch = dYaw = dRoll = 0.0f;
  if (!g_ShakeEnabled || g_ShakeAmp <= 0.0001f) return;
  const float adt = fabsf(dt);
  float speed = s_ShakeLastSpeed; // held while the clock stands still
  if (g_DroneMode) {
    speed = sqrtf(s_DroneVelX * s_DroneVelX + s_DroneVelY * s_DroneVelY + s_DroneVelZ * s_DroneVelZ);
  } else if (s_HasPrevPos && adt > 0.0001f) {
    float ddx = s_PosX - s_PrevPosX, ddy = s_PosY - s_PrevPosY, ddz = s_PosZ - s_PrevPosZ;
    speed = sqrtf(ddx * ddx + ddy * ddy + ddz * ddz) / adt;
  } else if (!s_HasPrevPos) {
    speed = 0.0f;
  }
  s_ShakeLastSpeed = speed;
  float speedNorm = speed / (g_ShakeSpeedRefMax > 0.0f ? g_ShakeSpeedRefMax : 30.0f);
  speedNorm = std::max(0.0f, std::min(1.0f, speedNorm));
  float effFreq = g_ShakeFreq * (1.0f + g_ShakeSpeedFreqCoupling * speedNorm);
  float effAmp = g_ShakeAmp * (1.0f + g_ShakeSpeedAmpCoupling * speedNorm);
  if (g_ShakeStopWhenStill) {
    float target = (speed > 0.05f) ? 1.0f : 0.0f;
    float rate = (target > s_ShakeMotionFactor) ? 12.0f : 4.0f;
    s_ShakeMotionFactor += (target - s_ShakeMotionFactor) * (1.0f - expf(-adt * rate));
  } else {
    s_ShakeMotionFactor = 1.0f;
  }
  if (s_ShakeMotionFactor < 0.001f) return;
  s_ShakePhase += dt * effFreq * 2.0f * PI;
  if (s_ShakePhase > 1000.0f * 2.0f * PI) s_ShakePhase -= 1000.0f * 2.0f * PI;
  if (s_ShakePhase < 0.0f) s_ShakePhase += 1000.0f * 2.0f * PI;
  float n[6];
  for (int i = 0; i < 6; ++i) n[i] = ShakeNoise1D(s_ShakePhase * s_ShakeAxisFreqMul[i], s_ShakeSeeds[i]);
  float posMag = effAmp * 0.05f * g_ShakePosWeight * s_ShakeMotionFactor;
  float rotMag = effAmp * 1.0f * g_ShakeRotWeight * s_ShakeMotionFactor;
  dx = n[0] * posMag; dy = n[1] * posMag; dz = n[2] * posMag;
  dPitch = n[3] * rotMag; dYaw = n[4] * rotMag; dRoll = n[5] * rotMag;
}

// ============================================================
//  Engine pushes
// ============================================================
// Every pose also goes to camdrive, which keeps the camera moving on the game frames between script ticks.
static void PushCoord(float x, float y, float z) {
  if (s_Cam >= 0) CAM::SET_CAM_COORD(s_Cam, vec(x, y, z), FALSE);
  camdrive::pushCoord(x, y, z);
}
static void PushRot(float pitch, float roll, float yaw) {
  if (s_Cam >= 0) CAM::SET_CAM_ROT(s_Cam, game::rotToGame(pitch, roll, yaw), 2, FALSE);
  camdrive::pushRot(pitch, roll, yaw);
}
static void PushFov(float fov) {
  if (s_Cam >= 0) CAM::SET_CAM_FOV(s_Cam, fov);
  camdrive::pushFov(fov);
}
static void Attach(const Entity &e, float ox, float oy, float oz) {
  if (s_Cam >= 0) CAM::ATTACH_CAM_TO_ENTITY(s_Cam, e, vec(ox, oy, oz), TRUE);
  camdrive::setAttached(true);
}
static void Detach() {
  if (s_Cam >= 0) CAM::DETACH_CAM(s_Cam);
  camdrive::setAttached(false);
}

// Keep the world streaming around the shot, not the player (who stays home).
static void StreamFollowTick() {
  if (s_Cam < 0) return;
  if (g_StreamAroundCamera) {
    STREAMING::SET_FOCUS_POS_AND_VEL(vec(s_PosX, s_PosY, s_PosZ), vec(0, 0, 0));
    s_FocusSet = true;
  } else if (s_FocusSet) {
    STREAMING::CLEAR_FOCUS();
    s_FocusSet = false;
  }
}

// ============================================================
//  Init / destroy
// ============================================================
bool FreeCam_HasCamera() { return s_Cam >= 0; }

static bool s_Suspended = false;

void FreeCam_SuspendForDrive() {
  if (!g_FreeCamActive || s_Suspended) return;
  s_Suspended = true;
  if (s_IsAttached) Detach();
  s_IsAttached = false;
  s_AttachedEntity = Entity{};
  CAM::SET_CAM_ACTIVE(s_Cam, FALSE);
  CAM::RENDER_SCRIPT_CAMS(FALSE, FALSE, 0, TRUE, FALSE, 0);
  input::setMouseCapture(false);
  if (s_FocusSet) { STREAMING::CLEAR_FOCUS(); s_FocusSet = false; }
  if (game::exists(s_FrozenPed)) {
    ENTITY::FREEZE_ENTITY_POSITION(s_FrozenPed, FALSE);
    ENTITY::SET_ENTITY_VISIBLE(s_FrozenPed, TRUE);
  }
}

void FreeCam_ResumeAfterDrive() {
  if (!s_Suspended) return;
  s_Suspended = false;
  if (s_Cam >= 0) {
    CAM::SET_CAM_ACTIVE(s_Cam, TRUE);
    CAM::RENDER_SCRIPT_CAMS(TRUE, FALSE, 0, TRUE, FALSE, 0);
  }
  input::setMouseCapture(true);
  s_HaveLastTarget = false;
  s_HasPrevPos = false;
}

bool FreeCam_IsSuspended() { return s_Suspended; }

// "Camera is up" marker in SimpleCamera.ini, so the next load after a hot reload or
// crash can give the game its camera, player and streaming focus back.
static void WriteActiveState(bool on) {
  char path[MAX_PATH];
  snprintf(path, sizeof(path), "%sSimpleCamera.ini", game::pluginDir());
  WritePrivateProfileStringA("State", "CameraActive", on ? "1" : "0", path);
}

bool FreeCam_WasActiveLastRun() {
  char path[MAX_PATH];
  snprintf(path, sizeof(path), "%sSimpleCamera.ini", game::pluginDir());
  return GetPrivateProfileIntA("State", "CameraActive", 0, path) != 0;
}

void InitFreeCamera() {
  if (g_FreeCamActive) return;
  if (!(g_RememberCamPosition && s_HasSavedPosition)) {
    Vector3 p = CAM::GET_GAMEPLAY_CAM_COORD();
    Vector3 r = game::rotFromGame(CAM::GET_GAMEPLAY_CAM_ROT(2));
    s_PosX = p.x; s_PosY = p.y; s_PosZ = p.z;
    s_Pitch = r.x;
    s_Yaw = r.z;
    g_CamRoll = 0.0f;
    float fov = CAM::GET_GAMEPLAY_CAM_FOV();
    g_CamFOV = (fov > 5.0f && fov < 130.0f) ? fov : 50.0f;
  }
  s_AcroMatrix = EulerToQuat(s_Pitch, s_Yaw, g_CamRoll);

  s_Cam = CAM::CREATE_CAMERA(game::kScriptedCamera, FALSE);
  camdrive::setAttached(false);
  camdrive::setCamera(s_Cam);
  if (s_Cam < 0) {
    game::log("freecam: CREATE_CAMERA failed (%d)", s_Cam);
    showNotification("Simple Camera: the game refused a script camera");
    return;
  }
  CAM::SET_CAM_ACTIVE(s_Cam, TRUE);
  PushCoord(s_PosX, s_PosY, s_PosZ);
  PushRot(s_Pitch, g_CamRoll, s_Yaw);
  PushFov(g_CamFOV);
  CAM::RENDER_SCRIPT_CAMS(TRUE, FALSE, 0, TRUE, FALSE, 0);
  s_VerifyAt = game::now() + 0.5;
  game::log("freecam: camera %d at %.1f %.1f %.1f, pitch %.1f yaw %.1f fov %.1f", s_Cam, s_PosX, s_PosY,
            s_PosZ, s_Pitch, s_Yaw, g_CamFOV);

  s_FrozenPed = game::playerPed();
  s_IsAttached = false;
  s_AttachedEntity = Entity{};
  s_HaveLastTarget = false;
  s_HaveGpRot = false;
  s_DroneVelX = s_DroneVelY = s_DroneVelZ = 0;
  s_DroneYawRate = s_DronePitchRate = s_DroneRollRate = s_DroneFovRate = 0;
  RandomizeShakePattern();
  s_HasPrevPos = false;
  s_ShakeMotionFactor = g_ShakeStopWhenStill ? 0.0f : 1.0f;
  IGCS_ResetOffsets();
  input::setMouseCapture(true);
  WriteActiveState(true);
  g_FreeCamActive = true;
}

void DestroyFreeCamera() {
  if (!g_FreeCamActive) return;
  s_Suspended = false;
  input::setMouseCapture(false);
  if (s_FocusSet) {
    STREAMING::CLEAR_FOCUS();
    s_FocusSet = false;
  }
  if (game::exists(s_FrozenPed)) {
    ENTITY::FREEZE_ENTITY_POSITION(s_FrozenPed, FALSE);
    ENTITY::SET_ENTITY_VISIBLE(s_FrozenPed, TRUE);
  }
  if (s_Cam >= 0) {
    if (s_IsAttached) Detach();
    CAM::RENDER_SCRIPT_CAMS(FALSE, FALSE, 0, TRUE, FALSE, 0);
    CAM::SET_CAM_ACTIVE(s_Cam, FALSE);
    camdrive::setCamera(-1); // before the camera goes
    CAM::DESTROY_CAM(s_Cam, FALSE);
  }
  s_Cam = -1;
  s_IsAttached = false;
  s_AttachedEntity = Entity{};
  s_SequenceAttachActive = false;
  s_HasSavedPosition = true;
  g_LockCamera = false;
  g_FreeCamActive = false;
  WriteActiveState(false);
  game::log("freecam: off");
}

void FreeCam_ForceRelease() {
  CAM::RENDER_SCRIPT_CAMS(FALSE, FALSE, 0, TRUE, FALSE, 0);
  STREAMING::CLEAR_FOCUS();
  camdrive::setCamera(-1);
  if (s_Cam >= 0) CAM::DESTROY_CAM(s_Cam, FALSE);
  s_Cam = -1;
  Entity p = game::playerPed();
  if (p.valid()) {
    ENTITY::FREEZE_ENTITY_POSITION(p, FALSE);
    ENTITY::SET_ENTITY_VISIBLE(p, TRUE);
  }
  g_FreeCamActive = false;
  WriteActiveState(false);
}

void SnapCameraToPlayer() {
  if (!g_FreeCamActive) return;
  Vector3 p = game::coords(game::playerPed());
  s_PosX = p.x; s_PosY = p.y; s_PosZ = p.z + 2.0f;
  s_HasPrevPos = false;
}

void MovePlayerToCamera() {
  Entity p = game::playerPed();
  if (!p.valid()) return;
  ENTITY::SET_ENTITY_COORDS(p, vec(s_PosX, s_PosY, s_PosZ), FALSE, FALSE, FALSE, FALSE, 0.0f);
}

void FreeCam_SetPose(float x, float y, float z, float pitch, float yaw, float roll, float fov) {
  if (!g_FreeCamActive) return;
  s_PosX = x; s_PosY = y; s_PosZ = z;
  s_Pitch = pitch; s_Yaw = yaw; g_CamRoll = roll;
  if (fov > 1.0f && fov < 130.0f) g_CamFOV = fov;
  s_AcroMatrix = EulerToQuat(s_Pitch, s_Yaw, g_CamRoll);
  s_HasPrevPos = false;
}

void LevelCameraHorizon() {
  g_CamRoll = 0.0f;
  s_AcroMatrix = EulerToQuat(s_Pitch, s_Yaw, 0.0f);
}

// Without "Allow Player Movement": the game gets none of the keyboard or mouse
// (our hooks swallow them; larp's raw input ignores blockGameInput), no pad
// d-pad/A/B, and the player is held in place. Turned on mid-flight: let go.
static bool s_PedHeld = false;
static void HoldPlayer() {
  if (!g_EnablePlayerMovement) {
    blockGameInput(VH_BLOCK_KEYBOARD | VH_BLOCK_PAD_NAV);
    input::blockGame(input::kBlockKeys | input::kBlockMouse | input::kBlockPad);
    if (autodrive::driving()) {
      // Auto Drive has the car: the driver must not be frozen (input stays blocked)
      if (s_PedHeld && game::exists(s_FrozenPed)) ENTITY::FREEZE_ENTITY_POSITION(s_FrozenPed, FALSE);
      s_PedHeld = false;
    } else if (game::exists(s_FrozenPed)) {
      ENTITY::FREEZE_ENTITY_POSITION(s_FrozenPed, TRUE);
      s_PedHeld = true;
    }
  } else if (s_PedHeld) {
    if (game::exists(s_FrozenPed)) ENTITY::FREEZE_ENTITY_POSITION(s_FrozenPed, FALSE);
    s_PedHeld = false;
  }
}

// ============================================================
//  Look input: mouse hook (pixels) + right stick, or the gameplay
//  camera's rotation changes when the hook never saw motion.
// ============================================================
static void ReadLook(float dt, float &yawDelta, float &pitchDelta) {
  yawDelta = pitchDelta = 0.0f;
  const input::Pad &pad = input::pad();
  // The right stick is read directly (the game no longer gets the pad while
  // the player is held, so its camera can't be followed for the stick).
  const float stickRate = 110.0f * g_CamSensitivity;
  yawDelta -= pad.rx * stickRate * dt;
  pitchDelta += pad.ry * stickRate * dt;
  if (input::mouseHookAlive()) {
    const float degPerPx = 0.06f * g_CamSensitivity;
    yawDelta -= input::mouseDX() * degPerPx;
    pitchDelta -= input::mouseDY() * degPerPx * (g_InvertMouseY ? -1.0f : 1.0f);
    s_HaveGpRot = false;
  } else if (!pad.connected) {
    // Fallback: the game still turns its own camera with the mouse.
    Vector3 gr = game::rotFromGame(CAM::GET_GAMEPLAY_CAM_ROT(2));
    if (s_HaveGpRot) {
      yawDelta += wrap180(gr.z - s_LastGpRot.z) * g_CamSensitivity;
      pitchDelta += (gr.x - s_LastGpRot.x) * g_CamSensitivity;
    }
    s_LastGpRot = gr;
    s_HaveGpRot = true;
  }
  if (!g_MenuOpen) {
    float turn = 60.0f * g_CamSensitivity * dt;
    if (input::keyDown(VK_LEFT)) yawDelta += turn;
    if (input::keyDown(VK_RIGHT)) yawDelta -= turn;
    if (input::keyDown(VK_UP)) pitchDelta += turn;
    if (input::keyDown(VK_DOWN)) pitchDelta -= turn;
  }
}

// ============================================================
//  Per-frame update
// ============================================================
// The camera flies on real time: game time when the world runs at speed
// (matches the frames shown), wall time in slow motion / frozen.
static float FrameDt() {
  float dt = WorldTimeScaleEffective() < 0.999f ? game::tickWallDt() : game::tickDt();
  if (dt > 0.1f) dt = 0.1f;
  return dt < 0.0f ? 0.0f : dt;
}

void UpdateFreeCamera() {
  if (!g_FreeCamActive || s_Cam < 0 || s_Suspended) return;
  float dt = FrameDt();

  // One-time render check (logged; helps when a build refuses script cams)
  if (s_VerifyAt > 0 && game::now() >= s_VerifyAt) {
    s_VerifyAt = 0;
    Vector3 rc = CAM::GET_FINAL_RENDERED_CAM_COORD();
    float dx = rc.x - s_PosX, dy = rc.y - s_PosY, dz = rc.z - s_PosZ;
    bool ok = CAM::IS_CAM_RENDERING(s_Cam) || sqrtf(dx * dx + dy * dy + dz * dz) < 2.0f;
    game::log("freecam: script camera %s (rendered cam %.1f %.1f %.1f)", ok ? "renders" : "does NOT render",
              rc.x, rc.y, rc.z);
    if (!ok) showNotification("Simple Camera: script camera isn't rendering (see SimpleCamera.log)");
  }

  // Keep the game out of our keys; freeze the player.
  HoldPlayer();

  // ---- Follow ----
  Entity target = FollowTarget();
  if (game::exists(target)) {
    Vector3 curPos = game::coords(target);
    Vector3 curRot = game::rotationDeg(target);
    if (g_FollowRigidMode) {
      if (!s_IsAttached || s_AttachedEntity != target) {
        s_LocalOffset = game::worldToLocal(target, vec(s_PosX, s_PosY, s_PosZ));
        Attach(target, s_LocalOffset.x, s_LocalOffset.y, s_LocalOffset.z);
        s_IsAttached = true;
        s_AttachedEntity = target;
      }
      Vector3 w = game::localToWorld(target, s_LocalOffset);
      s_PosX = w.x; s_PosY = w.y; s_PosZ = w.z;
      if (s_HaveLastTarget) {
        s_Pitch += wrap180(curRot.x - s_LastTargetRot.x);
        g_CamRoll += wrap180(curRot.y - s_LastTargetRot.y);
        s_Yaw += wrap180(curRot.z - s_LastTargetRot.z);
      }
    } else {
      if (s_IsAttached) {
        Detach();
        s_IsAttached = false;
        s_AttachedEntity = Entity{};
      }
      if (s_HaveLastTarget) {
        s_PosX += curPos.x - s_LastTargetPos.x;
        s_PosY += curPos.y - s_LastTargetPos.y;
        s_PosZ += curPos.z - s_LastTargetPos.z;
      }
    }
    s_LastTargetPos = curPos;
    s_LastTargetRot = curRot;
    s_HaveLastTarget = true;
  } else {
    s_HaveLastTarget = false;
    if (s_IsAttached) {
      Detach();
      s_IsAttached = false;
      s_AttachedEntity = Entity{};
    }
  }

  // ---- Phone camera (phonecam.cpp) replaces mouse/keyboard while it streams a live pose ----
  // In Rotation Only mode the phone aims and the keyboard / pad still moves the camera (translation below).
  const bool phoneDrove = phone::driveCamera(dt, s_PosX, s_PosY, s_PosZ, s_Pitch, s_Yaw, g_CamRoll, g_CamFOV);
  const bool phoneMoves = phoneDrove && phone::movesPosition();
  if (phoneDrove) {
    s_AcroMatrix = EulerToQuat(s_Pitch, s_Yaw, g_CamRoll);
    if (phoneMoves) s_DroneVelX = s_DroneVelY = s_DroneVelZ = 0.0f;
  }
  if (!phoneMoves && !IGCS_IsSessionActive() && !g_LockCamera) {
    // ---- User input (not while IGCS holds the camera or it's locked) ----
    const input::Pad &pad = input::pad();
    if (!phoneDrove) { // rotation + zoom: the phone has them while it drives
      float lookYaw, lookPitch;
      ReadLook(dt, lookYaw, lookPitch);

      if (g_DroneMode) {
        // Drone: rotation rates chase the input (look deltas -> deg/sec)
        float targetYawRate = dt > 0 ? lookYaw / dt : 0;
        float targetPitchRate = dt > 0 ? lookPitch / dt : 0;
        float sf = 1.0f - expf(-g_DroneRotSmoothing * dt);
        s_DroneYawRate += (targetYawRate - s_DroneYawRate) * sf;
        s_DronePitchRate += (targetPitchRate - s_DronePitchRate) * sf;
        if (!g_RotationEngine) {
          s_Yaw += s_DroneYawRate * dt;
          s_Pitch += s_DronePitchRate * dt;
        }
      } else if (!g_RotationEngine) {
        s_Yaw += lookYaw;
        s_Pitch += lookPitch;
      }
      if (!g_RotationEngine) s_Pitch = std::max(-89.0f, std::min(89.0f, s_Pitch));

      // Roll: Q/E, pad LB/RB
      float rollDelta = 0.0f;
      if (input::keyDown('Q')) rollDelta -= 45.0f * dt;
      if (input::keyDown('E')) rollDelta += 45.0f * dt;
      if (!g_MenuOpen) {
        if (input::padDown(0x0100)) rollDelta -= 45.0f * dt; // LB
        // RB rolls, except while D-pad Right is down: RB + D-pad Right is the menu combo
        if (input::padDown(0x0200) && !input::padDown(0x0008)) rollDelta += 45.0f * dt; // RB
      }
      rollDelta *= g_RollSpeed;
      if (g_DroneMode && !g_RotationEngine) {
        g_CamRoll += rollDelta;
        float bankTarget = -s_DroneYawRate * (g_DroneBanking / 60.0f);
        g_CamRoll += (bankTarget - g_CamRoll) * (1.0f - expf(-4.0f * dt));
      } else if (!g_RotationEngine) {
        g_CamRoll += rollDelta;
      }
      if (!g_RotationEngine) g_CamRoll = wrap180(g_CamRoll);

      if (g_RotationEngine) {
        float pitchDelta = g_DroneMode ? s_DronePitchRate * dt : lookPitch;
        float yawDelta = g_DroneMode ? s_DroneYawRate * dt : lookYaw;
        float finalRoll = rollDelta;
        if (g_DroneMode) {
          float sf = 1.0f - expf(-g_DroneRotSmoothing * dt);
          s_DroneRollRate += (rollDelta * 60.0f - s_DroneRollRate) * sf;
          finalRoll = s_DroneRollRate * dt;
        }
        s_AcroMatrix = MultiplyQuat(s_AcroMatrix, AxisAngleToQuat(0, 0, 1, yawDelta * DEG2RAD));
        s_AcroMatrix = MultiplyQuat(s_AcroMatrix, AxisAngleToQuat(1, 0, 0, pitchDelta * DEG2RAD));
        s_AcroMatrix = MultiplyQuat(s_AcroMatrix, AxisAngleToQuat(0, 1, 0, finalRoll * DEG2RAD));
        s_AcroMatrix = NormalizeQuat(s_AcroMatrix);
        QuatToEuler(s_AcroMatrix, s_Pitch, s_Yaw, g_CamRoll);
      } else {
        s_AcroMatrix = EulerToQuat(s_Pitch, s_Yaw, g_CamRoll);
      }

      // ---- FOV: +/- keys, pad D-pad up/down (menu closed). Wheel = speed ----
      float zoomRate = g_ZoomSpeed * 30.0f;
      float targetFovRate = 0.0f;
      if (input::keyDown(VK_OEM_PLUS) || input::keyDown(VK_ADD)) targetFovRate -= zoomRate;
      if (input::keyDown(VK_OEM_MINUS) || input::keyDown(VK_SUBTRACT)) targetFovRate += zoomRate;
      if (!g_MenuOpen) {
        if (input::padDown(0x0001)) targetFovRate -= zoomRate; // D-pad up
        if (input::padDown(0x0002)) targetFovRate += zoomRate; // D-pad down
      }
      if (g_DroneMode && g_DroneFovSmoothing > 0.0f) {
        s_DroneFovRate += (targetFovRate - s_DroneFovRate) * (1.0f - expf(-g_DroneFovSmoothing * dt));
        g_CamFOV += s_DroneFovRate * dt;
      } else {
        g_CamFOV += targetFovRate * dt;
        s_DroneFovRate = 0.0f;
      }
      g_CamFOV = std::max(5.0f, std::min(130.0f, g_CamFOV));
    }
    int wheel = input::mouseWheel();
    if (wheel) g_CamSpeed = std::max(0.1f, std::min(20.0f, g_CamSpeed * powf(1.15f, float(wheel))));

    // ---- Translation ----
    float moveForward = pad.ly, moveRight = pad.lx, moveUp = pad.rt - pad.lt;
    if (input::keyDown('W')) moveForward += 1.0f;
    if (input::keyDown('S')) moveForward -= 1.0f;
    if (input::keyDown('D')) moveRight += 1.0f;
    if (input::keyDown('A')) moveRight -= 1.0f;
    if (input::keyDown(VK_SPACE)) moveUp += 1.0f;
    if (input::keyDown(VK_CONTROL)) moveUp -= 1.0f;
    float speedMult = 1.0f;
    if (input::keyDown(VK_SHIFT)) speedMult = 3.0f;
    else if (input::keyDown(VK_MENU)) speedMult = 0.25f;
    float moveLen = sqrtf(moveForward * moveForward + moveRight * moveRight + moveUp * moveUp);
    if (moveLen > 1.0f) { moveForward /= moveLen; moveRight /= moveLen; moveUp /= moveLen; }

    float fwdX, fwdY, fwdZ, rightX, rightY, rightZ, upX, upY, upZ;
    if (g_RotationEngine) {
      const Quat &q = s_AcroMatrix;
      fwdX = 2.0f * (q.x * q.y - q.w * q.z);
      fwdY = 1.0f - 2.0f * (q.x * q.x + q.z * q.z);
      fwdZ = 2.0f * (q.y * q.z + q.w * q.x);
      rightX = 1.0f - 2.0f * (q.y * q.y + q.z * q.z);
      rightY = 2.0f * (q.x * q.y + q.w * q.z);
      rightZ = 2.0f * (q.x * q.z - q.w * q.y);
      upX = 2.0f * (q.x * q.z + q.w * q.y);
      upY = 2.0f * (q.y * q.z - q.w * q.x);
      upZ = 1.0f - 2.0f * (q.x * q.x + q.y * q.y);
    } else {
      float yr = s_Yaw * DEG2RAD, pr = s_Pitch * DEG2RAD;
      fwdX = -sinf(yr) * cosf(pr); fwdY = cosf(yr) * cosf(pr); fwdZ = sinf(pr);
      rightX = cosf(yr); rightY = sinf(yr); rightZ = 0.0f;
      upX = 0.0f; upY = 0.0f; upZ = 1.0f;
    }
    if (g_LockHeight) {
      fwdZ = 0.0f;
      float l = sqrtf(fwdX * fwdX + fwdY * fwdY);
      if (l > 0.001f) { fwdX /= l; fwdY /= l; }
      rightZ = 0.0f;
      l = sqrtf(rightX * rightX + rightY * rightY);
      if (l > 0.001f) { rightX /= l; rightY /= l; }
    }

    if (g_DroneMode) {
      float accel = g_DroneAcceleration * g_CamSpeed * speedMult * 2.0f;
      s_DroneVelX += (fwdX * moveForward + rightX * moveRight + upX * moveUp) * accel * dt;
      s_DroneVelY += (fwdY * moveForward + rightY * moveRight + upY * moveUp) * accel * dt;
      s_DroneVelZ += (fwdZ * moveForward + rightZ * moveRight + upZ * moveUp) * accel * dt;
      s_DroneVelZ -= g_DroneGravity * dt;
      float drag = expf(-g_DroneDrag * dt);
      s_DroneVelX *= drag; s_DroneVelY *= drag; s_DroneVelZ *= drag;
      s_PosX += s_DroneVelX * dt;
      s_PosY += s_DroneVelY * dt;
      s_PosZ += s_DroneVelZ * dt;
    } else {
      float speed = g_CamSpeed * speedMult * dt * 40.0f;
      s_PosX += (fwdX * moveForward + rightX * moveRight + upX * moveUp) * speed;
      s_PosY += (fwdY * moveForward + rightY * moveRight + upY * moveUp) * speed;
      s_PosZ += (fwdZ * moveForward + rightZ * moveRight + upZ * moveUp) * speed;
    }
  }

  // The user (or IGCS) moved an attached camera: re-seat the attach offset.
  if (s_IsAttached && game::exists(target)) {
    Vector3 ap = game::localToWorld(target, s_LocalOffset);
    if (fabsf(s_PosX - ap.x) > 0.001f || fabsf(s_PosY - ap.y) > 0.001f || fabsf(s_PosZ - ap.z) > 0.001f) {
      s_LocalOffset = game::worldToLocal(target, vec(s_PosX, s_PosY, s_PosZ));
      Attach(target, s_LocalOffset.x, s_LocalOffset.y, s_LocalOffset.z);
    }
  }

  // ---- Shake ----
  float sdx, sdy, sdz, sdp, sdyw, sdr;
  ComputeShakeOffsets(dt, sdx, sdy, sdz, sdp, sdyw, sdr);
  s_PrevPosX = s_PosX; s_PrevPosY = s_PosY; s_PrevPosZ = s_PosZ;
  s_HasPrevPos = true;

  // ---- Apply ----
  static bool s_IgcsTemporarilyOffset = false;
  float wx = s_PosX + s_IgcsOffsetX + sdx, wy = s_PosY + s_IgcsOffsetY + sdy,
        wz = s_PosZ + s_IgcsOffsetZ + sdz;
  if (IGCS_IsSessionActive()) {
    if (s_IsAttached && game::exists(target)) {
      Vector3 l = game::worldToLocal(target, vec(wx, wy, wz));
      Attach(target, l.x, l.y, l.z);
      s_IgcsTemporarilyOffset = true;
    } else {
      PushCoord(wx, wy, wz);
    }
  } else if (s_IsAttached) {
    if (s_IgcsTemporarilyOffset) {
      Attach(target, s_LocalOffset.x, s_LocalOffset.y, s_LocalOffset.z);
      s_IgcsTemporarilyOffset = false;
    }
  } else {
    PushCoord(s_PosX + sdx, s_PosY + sdy, s_PosZ + sdz);
  }
  PushRot(s_Pitch + s_IgcsPitchOffset + sdp, g_CamRoll + s_IgcsRollOffset + sdr,
          s_Yaw + s_IgcsYawOffset + sdyw);
  PushFov(g_CamFOV);
  StreamFollowTick();
}

// ============================================================
//  World (every frame)
// ============================================================
void UpdateWorld() {
  // Full Pause (Freeze Method 1). Our loop doesn't run while the game is
  // paused, so the shot holds; the side thread's keyboard hook resumes it.
  static bool s_GamePaused = false;
  static int s_PauseCountdown = 0;
  static int s_PauseFrame = 0;
  if (s_GamePaused) {
    // Running again: either a key resumed it, or the pause hasn't taken hold
    // yet (same / next game frame), or something else unpaused the game.
    bool byKey = input::fullPauseReleasedByKey();
    int frame = MISC::GET_FRAME_COUNT();
    bool stillTakingHold = !byKey && frame - s_PauseFrame <= 1;
    if (!stillTakingHold) {
      MISC::SET_GAME_PAUSED(FALSE); // complete the unpause the key started
      s_GamePaused = false;
      input::setFullPause(false, 0, 0);
      draw::setSuppressed(false);
      if (g_FreezeMethod == 1) g_FreezeWorld = false;
      g_IgnoreKeysUntil = game::now() + 0.6;
      game::log("freeze: full pause ended%s", byKey ? " (key)" : "");
    }
  } else {
    // Only when the game was found: the unpause is a write into it, and nothing
    // runs our script while the game is paused to undo it any other way.
    bool wantPause = g_FreezeWorld && g_FreezeMethod == 1 && probe::canUnpause();
    if (wantPause) {
      // Close the menu and draw nothing for a couple of frames first, so no
      // stale overlay is left on the frozen picture.
      if (s_PauseCountdown == 0) {
        s_PauseCountdown = 3;
        menu::close();
        draw::setSuppressed(true);
      }
      if (--s_PauseCountdown == 0) {
        input::setFullPause(true, g_FreezeKey, menu::g_MenuKey);
        MISC::SET_GAME_PAUSED(TRUE);
        s_GamePaused = true;
        s_PauseFrame = MISC::GET_FRAME_COUNT();
        game::log("freeze: full pause (camera holds); freeze key 0x%02X or menu key resumes", g_FreezeKey);
      }
    } else if (s_PauseCountdown) {
      s_PauseCountdown = 0;
      draw::setSuppressed(false);
    }
  }

  // Slow motion / Freeze World: SET_TIME_SCALE held every frame while below 1
  // (0 = frozen), restored once. The camera runs on wall-clock time meanwhile.
  static bool s_SlowMo = false;
  float scale = WorldTimeScaleEffective();
  if (scale < 0.999f) {
    MISC::SET_TIME_SCALE(scale);
    s_SlowMo = true;
  } else if (s_SlowMo) {
    MISC::SET_TIME_SCALE(1.0f);
    s_SlowMo = false;
  }

  // Clock: hold the chosen time while paused.
  static bool s_ClockHeld = false;
  if (g_TimePaused) {
    CLOCK::SET_CLOCK_TIME(g_TimeHour, g_TimeMinute, 0, FALSE);
    CLOCK::PAUSE_CLOCK(TRUE, FALSE);
    s_ClockHeld = true;
  } else if (s_ClockHeld) {
    CLOCK::PAUSE_CLOCK(FALSE, FALSE);
    s_ClockHeld = false;
  }

  // Hide the player while a camera is up (restored once when it stops).
  static bool s_Hidden = false;
  Entity p = game::playerPed();
  bool want = g_HidePlayer && g_FreeCamActive && !s_Suspended;
  if (p.valid()) {
    if (want) {
      ENTITY::SET_ENTITY_VISIBLE(p, FALSE);
      s_Hidden = true;
    } else if (s_Hidden) {
      ENTITY::SET_ENTITY_VISIBLE(p, TRUE);
      s_Hidden = false;
    }
  }

  // The game's HUD. GTA V's DISPLAY_HUD / DISPLAY_RADAR are gone from this
  // build; 0xE51744387071BD00 (BOOL enabled) is the HUD switch VISE's menu uses
  // for its Hide Game HUD. Re-asserted now and then while hidden (the game's
  // own scripts may turn it back on), restored once when no longer wanted.
  static bool s_HudHidden = false;
  static int s_HudTick = 0;
  bool cameraUp = (g_FreeCamActive || g_CameraMode == 1) && !s_Suspended;
  bool hideHud = render::active() || g_HideGameHud == 2 || (g_HideGameHud == 1 && cameraUp);
  // The native does nothing on this build (tested 12-10); what works is leaving out the game's interface plane
  // when larp composites it (needs ReShade: reshade_link.cpp). The native call stays for other hosts/builds.
  rs::setHideUi(hideHud);
  rs::logPlaneStats();
  if (hideHud) {
    if (!s_HudHidden || ++s_HudTick >= 30) {
      vh::invoke<void>(kSetHudEnabled, FALSE);
      s_HudTick = 0;
    }
    s_HudHidden = true;
  } else if (s_HudHidden) {
    vh::invoke<void>(kSetHudEnabled, TRUE);
    s_HudHidden = false;
  }
}

void RestoreGameHud() {
  rs::setHideUi(false);
  vh::invoke<void>(kSetHudEnabled, TRUE);
}

void DrawCameraHud() {
  if (!g_ShowCamHud || !g_FreeCamActive || g_MenuOpen) return;
  char buf[200];
  snprintf(buf, sizeof(buf), "%s%s   speed %.2f   FOV %.0f   roll %.0f%s%s",
           g_CameraMode == 1 ? "SEQUENCE" : "FREE CAMERA", (g_FreezeWorld || g_IgcsFreeze) ? "   WORLD FROZEN" : "",
           g_CamSpeed, g_CamFOV, g_CamRoll,
           IGCS_IsConnected() ? "   IGCS" : "", IGCS_IsSessionActive() ? " (session)" : "");
  float size = 0.016f;
  float w = draw::textWidth(buf, size) + draw::px(24);
  float y = 0.965f;
  draw::rect(0.5f - w * 0.5f, y - size * 0.8f, w, size * 1.6f, 0x0B0B12A0);
  draw::text(buf, 0.5f, y, size, 0xE8E8F0FF, 1);
}

// ============================================================
//  IGCS helpers - unchanged from Simple Camera
// ============================================================
void IGCS_ResetOffsets() {
  s_IgcsOffsetX = s_IgcsOffsetY = s_IgcsOffsetZ = 0.0f;
  s_IgcsPitchOffset = s_IgcsYawOffset = s_IgcsRollOffset = 0.0f;
}

void IGCS_ShiftCamera(float rightStep, float upStep, float forwardStep, float pitchDelta,
                      float yawDelta, float rollDelta) {
  if (!g_FreeCamActive) return;
  float yr = (s_Yaw + s_IgcsYawOffset) * DEG2RAD;
  float pr = (s_Pitch + s_IgcsPitchOffset) * DEG2RAD;
  float rr = (g_CamRoll + s_IgcsRollOffset) * DEG2RAD;
  float cp = cosf(pr), sp = sinf(pr), cy = cosf(yr), sy = sinf(yr), cr = cosf(rr), sr = sinf(rr);
  float fwdX = -sy * cp, fwdY = cy * cp, fwdZ = sp;
  float rightX = cy * cr + sy * sp * sr, rightY = sy * cr - cy * sp * sr, rightZ = cp * sr;
  float upX = -cy * sr + sy * sp * cr, upY = -sy * sr - cy * sp * cr, upZ = cp * cr;
  float dx = rightX * rightStep + upX * upStep + fwdX * forwardStep;
  float dy = rightY * rightStep + upY * upStep + fwdY * forwardStep;
  float dz = rightZ * rightStep + upZ * upStep + fwdZ * forwardStep;
  if (IGCS_IsSessionActive()) {
    s_IgcsOffsetX += dx; s_IgcsOffsetY += dy; s_IgcsOffsetZ += dz;
    s_IgcsPitchOffset += pitchDelta; s_IgcsYawOffset += yawDelta; s_IgcsRollOffset += rollDelta;
  } else {
    s_PosX += dx; s_PosY += dy; s_PosZ += dz;
    s_Pitch += pitchDelta; s_Yaw += yawDelta; g_CamRoll += rollDelta;
  }
}

void GetCameraState(float &posX, float &posY, float &posZ, float &pitch, float &yaw, float &roll) {
  posX = s_PosX; posY = s_PosY; posZ = s_PosZ;
  pitch = s_Pitch; yaw = s_Yaw; roll = g_CamRoll;
}

// ============================================================
//  Sequence driver
// ============================================================
void SetCameraStateFromSequence(float posX, float posY, float posZ, float pitch, float yaw,
                                float roll, float fov) {
  s_PosX = posX; s_PosY = posY; s_PosZ = posZ;
  s_Pitch = pitch; s_Yaw = yaw; g_CamRoll = roll; g_CamFOV = fov;
  s_SequenceAttachActive = false;
  s_SequenceAttachEntity = Entity{};
}

void SetCameraStateFromSequenceLocked(const Entity &entity, float lx, float ly, float lz, float pitch,
                                      float yaw, float roll, float fov) {
  Vector3 w = game::localToWorld(entity, vec(lx, ly, lz));
  s_PosX = w.x; s_PosY = w.y; s_PosZ = w.z;
  s_Pitch = pitch; s_Yaw = yaw; g_CamRoll = roll; g_CamFOV = fov;
  s_SequenceAttachActive = true;
  s_SequenceAttachEntity = entity;
  s_SequenceAttachOffX = lx; s_SequenceAttachOffY = ly; s_SequenceAttachOffZ = lz;
}

void SequencePushToEngine(float dt) {
  if (s_Cam < 0 || s_Suspended) return;
  // Attached when the playback segment rides one entity: the engine places the
  // camera after physics, so a moving car doesn't lag a frame behind.
  bool useAttach = s_SequenceAttachActive && game::exists(s_SequenceAttachEntity);
  if (useAttach)
    Attach(s_SequenceAttachEntity, s_SequenceAttachOffX, s_SequenceAttachOffY, s_SequenceAttachOffZ);
  else
    Detach();
  float sdx = 0, sdy = 0, sdz = 0, sdp = 0, sdyw = 0, sdr = 0;
  // While playing, the shake runs on the sequence clock (see ComputeShakeOffsets), so every push during playback -
  // including the render's clock holds/rewinds, which arrive with dt 0 - carries the shake for that exact time.
  static float s_ShakeSeqT = 0.0f;
  static bool s_ShakeSeqValid = false;
  (void)dt;
  if (g_SequencePlaybackActive) {
    const float t = Sequence_CurrentTime();
    float d = s_ShakeSeqValid ? t - s_ShakeSeqT : 0.0f;
    if (fabsf(d) > 0.5f) d = 0.0f; // loop wrap or a jump: no sweep through the noise
    s_ShakeSeqT = t;
    s_ShakeSeqValid = true;
    ComputeShakeOffsets(d, sdx, sdy, sdz, sdp, sdyw, sdr);
    if (d != 0.0f) {
      s_PrevPosX = s_PosX; s_PrevPosY = s_PosY; s_PrevPosZ = s_PosZ;
      s_HasPrevPos = true;
    }
  } else {
    s_ShakeSeqValid = false; // idle scrub: no shake (as before)
  }
  if (!useAttach) PushCoord(s_PosX + sdx, s_PosY + sdy, s_PosZ + sdz);
  PushRot(s_Pitch + sdp, g_CamRoll + sdr, s_Yaw + sdyw);
  PushFov(g_CamFOV);
  StreamFollowTick();
  HoldPlayer();
}

void SequenceDetachCamera() {
  Detach();
  s_SequenceAttachActive = false;
  s_SequenceAttachEntity = Entity{};
  // Free-fly follow re-attaches on its own next frame if it should.
  s_IsAttached = false;
  s_AttachedEntity = Entity{};
}
