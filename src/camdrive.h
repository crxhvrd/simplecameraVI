// Simple Camera - smooth camera driving between script ticks.
//
// The hook runs our script only on the frames where a game script calls PLAYER_PED_ID: about 1.6 game frames per
// tick, unevenly (measured 12-10: 510-620 ticks against 830-1010 frames in 30 s). A camera set once per tick
// therefore stands still on ~4 frames in 10 - the free camera and sequences judder however their timing is done.
// This module keeps the last two poses the script pushed and, on a thread of its own (~250 Hz), carries the motion
// forward between ticks and hands the pose to the game through the same functions the SET_CAM_* natives call, under
// the game's camera lock. The game then sees a fresh pose every frame.
#pragma once

namespace camdrive {
extern bool g_Enabled; // ini [Camera] SmoothDrive (default on)

void setCamera(int handle);  // the script camera we drive (-1: none / destroyed: stop at once)
void setAttached(bool on);   // attached to an entity: the game places it, we leave the position alone
// What the script just sent through SET_CAM_COORD / SET_CAM_ROT (Simple Camera degrees) / SET_CAM_FOV.
void pushCoord(float x, float y, float z);
void pushRot(float pitchDeg, float rollDeg, float yawDeg);
void pushFov(float fov);
void endTick();              // after the script tick: the pushed pose becomes the newest sample
void suspend(bool on);       // Render to Images: exact poses only (no carrying between ticks)
void shutdown();             // DllMain detach
bool active();               // the game code matched and the thread is driving
} // namespace camdrive
