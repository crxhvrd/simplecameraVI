// Simple Camera (ViceHook) - free camera (ported from Simple Camera's camera.cpp).
// All angles in degrees (GTA convention: pitch, roll, yaw; order 2).
#pragma once
#include "game.h"

// ---- Camera state / tunables ----
extern bool g_FreeCamActive;
extern float g_CamSpeed;
extern float g_CamSensitivity;
extern float g_CamFOV;
extern float g_CamRoll;
extern float g_RollSpeed;
extern float g_ZoomSpeed;
extern bool g_LockCamera;
extern bool g_EnablePlayerMovement;
extern bool g_LockHeight;
extern bool g_RotationEngine; // false = Euler, true = Quaternion (acrobatic)
extern bool g_InvertMouseY;

// ---- Follow ----
extern int g_FollowMode;       // 0 = None, 1 = Player, 2 = Player's vehicle
extern bool g_FollowRigidMode; // also turn with the target (bolted on)
Entity FollowTarget();         // resolved target for g_FollowMode, or none

// ---- Drone ----
extern bool g_DroneMode;
extern float g_DroneDrag, g_DroneAcceleration, g_DroneGravity, g_DroneBanking;
extern float g_DroneRotSmoothing, g_DroneFovSmoothing;

// ---- Procedural shake ----
extern bool g_ShakeEnabled;
extern int g_ShakePreset; // 0 Off, 1 Subtle, 2 Handheld, 3 Vehicle, 4 Earthquake, 5 Custom
extern float g_ShakeAmp, g_ShakeFreq, g_ShakeSpeedAmpCoupling, g_ShakeSpeedFreqCoupling;
extern float g_ShakeRotWeight, g_ShakePosWeight, g_ShakeSpeedRefMax;
extern bool g_ShakeStopWhenStill;
void ApplyShakePreset(int preset);
void RandomizeShakePattern();

// ---- World ----
extern bool g_HidePlayer;
extern int g_HideGameHud; // 0 never, 1 while a camera is up, 2 always (renders always hide it)
extern bool g_StreamAroundCamera;
extern bool g_RememberCamPosition;
extern float g_WorldTimeScale; // slow motion 0.05..1
// Freeze World: the world's clock stopped (script time scale 0) while the
// camera, rendering and Simple Camera keep running on real time. The game takes
// the MINIMUM of six time-scale entries (SET_TIME_SCALE writes the script's,
// rva 0x6DD88F4 in 1.0.2.1) with no lower clamp, so 0 is a full stop.
extern bool g_FreezeWorld;
// What an IGCS screenshot session does to the world: 0 freeze, 1 slow to 1%, 2 nothing.
extern int g_IgcsSessionWorld;
// How Freeze World stops the world:
//  0 = Time Scale 0: the camera keeps flying; some things still crawl.
//  1 = Full Pause: the game's own pause (as photo mode; everything stops,
//      effects too). the game stops every script while paused, Simple Camera
//      included, so the camera holds its shot; the freeze key (or menu key)
//      resumes, caught by the side thread's keyboard hook.
extern int g_FreezeMethod;
extern int g_FreezeKey;   // toggles Freeze World while a camera is up (default F)
extern bool g_IgcsFreeze; // an IGCS session holds the world at time scale 0
// After a Full Pause resumes, the resume key may still be down: ignore the
// freeze and menu keys until this time (game::now()).
extern double g_IgnoreKeysUntil;
float WorldTimeScaleEffective(); // 0 when frozen, else the slow-motion value
extern bool g_TimePaused;
extern int g_TimeHour, g_TimeMinute;
extern bool g_ShowCamHud;

// ---- Modes ----
extern bool g_MenuOpen;
extern int g_CameraMode; // -1 none, 0 Free Camera, 1 Camera Sequence
extern bool g_SequencePlaybackActive;

void InitFreeCamera();
void DestroyFreeCamera();
void UpdateFreeCamera();
bool FreeCam_HasCamera();
void SnapCameraToPlayer();
void LevelCameraHorizon();
void FreeCam_SetPose(float x, float y, float z, float pitch, float yaw, float roll, float fov);
void MovePlayerToCamera();
void UpdateWorld();
void RestoreGameHud(); // HUD back on (startup: a reload may have left it hidden)     // time, slow motion, hide player (every frame)
void DrawCameraHud();   // small status line while flying
void FreeCam_ForceRelease(); // plugin unload: give the game its camera back
bool FreeCam_WasActiveLastRun();
// Hand the view and the player back to the game while a vehicle take is driven,
// keeping the camera's pose; Resume brings the same shot back.
void FreeCam_SuspendForDrive();
void FreeCam_ResumeAfterDrive();
bool FreeCam_IsSuspended();

// ---- IGCS ----
void IGCS_ResetOffsets();
void IGCS_ShiftCamera(float rightStep, float upStep, float forwardStep, float pitchDelta,
                      float yawDelta, float rollDelta);
void GetCameraState(float &posX, float &posY, float &posZ, float &pitch, float &yaw, float &roll);

// ---- Sequence driver ----
void SetCameraStateFromSequence(float posX, float posY, float posZ, float pitch, float yaw,
                                float roll, float fov);
void SetCameraStateFromSequenceLocked(const Entity &entity, float localX, float localY,
                                      float localZ, float pitch, float yaw, float roll, float fov);
void SequencePushToEngine(float dt);
void SequenceDetachCamera();
