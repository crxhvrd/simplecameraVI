// Simple Camera (ViceHook) - common game layer over the ViceHook SDK.
//
// Everything inside Simple Camera works in DEGREES with GTA's Euler convention
// (x = pitch, y = roll, z = yaw, rotation order 2). The game's natives take and
// return radians, so the conversion lives only here (rotToGame / rotFromGame).
#pragma once
#include <windows.h>
#include <cmath>
#include <cstdint>
#include "main.h"
#include "types.h"
#include "natives.h"

namespace game {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDeg2Rad = kPi / 180.0f;
constexpr float kRad2Deg = 180.0f / kPi;

// DEFAULT_SCRIPTED_CAMERA. The type Kerosene verified renders on 1.0.2.1.
constexpr Hash kScriptedCamera = 0x019286A9;

inline Vector3 vec(float x, float y, float z) {
  Vector3 v;
  v.x = x; v.y = y; v.z = z; v._w = 0.0f;
  return v;
}

// True once the game has been seen to use degrees for camera/entity rotations.
// Starts as radians (logged by Kerosene on this build); learnRotationUnits()
// confirms it from the gameplay camera.
bool rotIsDegrees();
void learnRotationUnits();

// Game rotation <-> Simple Camera degrees.
inline Vector3 rotToGame(float pitchDeg, float rollDeg, float yawDeg) {
  float k = rotIsDegrees() ? 1.0f : kDeg2Rad;
  return vec(pitchDeg * k, rollDeg * k, yawDeg * k);
}
inline Vector3 rotFromGame(const Vector3 &r) {
  float k = rotIsDegrees() ? 1.0f : kRad2Deg;
  return vec(r.x * k, r.y * k, r.z * k);
}

Entity playerPed();
bool exists(const Entity &e);
Vector3 coords(const Entity &e);
Vector3 rotationDeg(const Entity &e); // x = pitch, y = roll, z = yaw (degrees)
Vector3 worldToLocal(const Entity &e, const Vector3 &world);
Vector3 localToWorld(const Entity &e, const Vector3 &local);
Entity playerVehicle(); // the vehicle the player is in / using, or none

// Seconds since the plugin started (wall clock, not game time).
double now();

// Game time since our previous tick. ViceHook runs the script only on frames
// where a game script calls PLAYER_PED_ID, so a tick can span 2+ frames:
// GET_FRAME_TIME alone (one frame) lost that motion and the camera stuttered.
// This is GET_FRAME_TIME x frames elapsed (follows the time scale). Call
// beginTick() once per loop pass, before anything reads it.
void beginTick();
float tickDt();     // game time (scaled), 0 if no frame passed
float tickWallDt(); // real time since the previous tick (clamped 0..0.1)
// Window-space projection (0..1, origin top-left). False when off screen.
bool worldToScreen(const Vector3 &w, float *sx, float *sy);

// Script-thread logging into SimpleCamera.log next to the .asi (and ViceHook.log
// for anything marked important).
void log(const char *fmt, ...);
// Folder that holds SimpleCamera.asi, with a trailing backslash.
const char *pluginDir();

} // namespace game
