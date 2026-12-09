// Simple Camera (ViceHook) - Render to Images (ported from Simple Camera, GTA V).
//
// The active sequence PLAYS at a low time scale, so camera, world, vehicle
// clips and effect events all advance on the game's own clock (GET_FRAME_TIME
// follows SET_TIME_SCALE here). Each time playback crosses the next 1/fps
// mark, the frame is grabbed by our IgcsConnector.addon64 build in ReShade
// over the shared "Local\SimpleCameraFxCapture" block, which writes PNG/JPEG
// to <mods>\SimpleCamera_Captures\render_NNNN\frame_NNNNNN.png. Motion blur
// averages N consecutive live frames per output frame (in the add-on).
//
// ViceHook's overlay is its own window above the game, so the progress banner
// is never in the captured back buffer.
#pragma once

namespace render {

extern float g_Fps;            // output frame rate
extern int g_FlushFrames;      // frames to let the image settle before each grab
extern int g_BlurSamples;      // 1 = off
extern int g_Format;           // 0 PNG, 1 JPEG
extern int g_JpegQuality;      // 1..100
extern float g_HighlightBoost; // 0..0.95, blur accumulation highlight lift
extern float g_RangeStart;     // seconds; 0 = sequence start
extern float g_RangeEnd;       // seconds; <= start = to the end

void init();            // map the shared block (startup)
bool addonPresent();    // the capture add-on has beaten at least once
void request();         // menu: start a render on the next loop pass
bool pending();         // a request is waiting
void runIfRequested();  // main loop: runs the whole render (blocks, waits frames)
bool active();          // true while a render owns the clock
float timeScale();      // the time scale the render holds this frame

} // namespace render
