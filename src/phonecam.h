// Simple Camera - Phone Camera: a phone (Chrome + ARCore, WebXR) as a handheld virtual camera.
//
// The mod serves a page (http://localhost:<port>, reached from the phone through `adb reverse`) and a WebSocket.
// The page runs an immersive-ar session and streams the phone's 6DoF pose; the mod turns it into the free camera's
// pose: rotation absolute (pitch/roll from gravity, heading relative to a calibration), position as relative motion
// scaled by Movement Scale. Takes are recorded as new sequences ("Phone take N") on the playback clock.
#pragma once

namespace phone {
extern bool g_Enabled;      // serve the page + WebSocket
extern int g_Port;          // TCP port (default 8790)
extern bool g_Network;      // also accept connections from the LAN (default: this PC only)
extern float g_Scale;       // in-game metres per metre the phone moves
extern float g_Smoothing;   // seconds (0 = raw)
extern bool g_LockRoll;     // keep the horizon level
extern int g_RollTurn;      // screen-orientation fix: 0 = none, 1 = +90, 2 = 180, 3 = -90
extern bool g_UsePhoneFov;  // the phone's zoom slider sets the FOV
extern float g_RecordRate;  // keyframes per second in a recorded take
extern float g_Latency;     // ms the stream is held back to even out network jitter
extern int g_MoveMode;      // 0 = the phone moves the camera (walk around), 1 = the phone only rotates; WASD/pad move
extern float g_MaxSpeed;    // m/s: faster phone position jumps are tracking glitches and are ignored

void tick(); // script thread, every loop: server lifecycle, phone commands, recording, status to the phone

// Free camera, instead of mouse/keyboard: moves the pose by the phone. Returns false (and touches nothing) when no
// live phone pose is available, so the normal controls keep working.
bool driveCamera(float dt, float &x, float &y, float &z, float &pitch, float &yaw, float &roll, float &fov);

bool movesPosition(); // the phone (not the keyboard/pad) moves the camera
void recalibrate();  // the phone's current heading becomes the camera's current heading
void toggleRecord();
bool recording();
float recordSeconds();
bool driving();       // a live pose drove the camera on the last tick
const char *status(); // one line for the menu
void shutdown();      // DLL unload: stops the server thread
} // namespace phone
