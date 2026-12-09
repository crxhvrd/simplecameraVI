// Simple Camera (ViceHook) - vehicle clips: record a driven vehicle's path and
// replay it on the sequence timeline (ported from Simple Camera, GTA V).
//
// Differences from the GTA V version:
//  - The clip replays on the REAL recorded vehicle while it exists, so its paint
//    and parts are kept. The game has no GTA V-style colour/mod setter (paint and
//    parts are item-database items), so a respawned ghost (after loading a saved
//    sequence, or once the car is gone) is the plain model.
//  - No memory wheel writes. Replay mode "Physics" drives the car by velocity
//    with collision on, so the game rolls the wheels and works the suspension;
//    "Exact" teleports it every frame (frame-exact, wheels don't turn).
#pragma once
#include <cstdio>
#include "game.h"

struct VehicleClipSettings {
  bool enabled;
  float speed;  // playback multiplier
  float offset; // seconds into the timeline before this clip starts
  int lights;   // 0 game, 1 on, 2 off
  bool engineOn;
  int mode;     // 0 Physics, 1 Exact without collision, 2 Exact with collision
  char label[32];
};

extern int g_VehicleClipSampleHz; // recording rate, 0 = every frame

// ---- Recording ----
bool VehicleClip_StartRecording(); // false: player isn't driving a vehicle
void VehicleClip_StopRecording();
bool VehicleClip_IsRecording();
void VehicleClip_RecordTick();     // every frame
void VehicleClip_DrawRecordingBanner();

// ---- Replay ----
// Put every clip at timeline time t. playing = moving (physics drive / velocity);
// false = parked on the scrub pose.
void VehicleClip_ApplyAtTime(float t, bool playing);
void VehicleClip_Release();        // hand the cars back (collision, velocity)
void VehicleClip_DespawnGhosts();  // delete spawned ghosts (not real cars)

// ---- Path overlay ----
void VehicleClip_DrawPath(float currentTime, bool playing);

// ---- Data ----
bool VehicleClip_HasData();
float VehicleClip_Duration(); // longest clip end on the timeline (offset + length / speed)
int VehicleClip_Count();
int VehicleClip_SampleCount(int index);
float VehicleClip_Length(int index);
void VehicleClip_DeleteClip(int index);
void VehicleClip_Clear();
bool VehicleClip_GetSettings(int index, VehicleClipSettings *out);
void VehicleClip_SetSettings(int index, const VehicleClipSettings *in);
void VehicleClip_GetLabel(int index, char *out, int outLen);
const char *VehicleClip_ActorState(int index); // "recorded car" / "ghost" / "none"
bool VehicleClip_OwnsEntity(const Entity &e);

// ---- Sequence JSON ----
void VehicleClip_WriteClipsJson(FILE *f);              // writes `"clips": [...],`
bool VehicleClip_ParseClipsFromBuffer(const char *data, int len);
