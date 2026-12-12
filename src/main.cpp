// Simple Camera (ViceHook) - free camera + camera sequences, a ViceHook plugin.
// Ported from Simple Camera (GTA V). Entry point and main script loop.
#include "autodrive.h"
#include "camdrive.h"
#include "camera.h"
#include "draw.h"
#include "igcs_bridge.h"
#include "input.h"
#include "menu.h"
#include "phonecam.h"
#include "sequence.h"
#include "world.h"
#include "vehicleclip.h"
#include "probe.h"
#include "render.h"
#include <cstdlib>

#define SIMPLECAMERA_VERSION "0.5.0"
#ifdef SC_HOST_VISE
#define SC_HOST_NAME "VISE"
#else
#define SC_HOST_NAME "ViceHook"
#endif

static void ScriptMain() {
  srand(GetTickCount());
  game::log("Simple Camera %s on %s %06X, game %u", SIMPLECAMERA_VERSION, SC_HOST_NAME, getHookVersion(), getGameVersion());
  input::init();
  probe::init();
  settings::captureDefaults();
  settings::load();
  Sequence_LoadAll();
  render::init();
  menu::init();
  g_FreeCamActive = false;
  g_CameraMode = -1;
  // A hot reload (ViceHook's Insert) or crash while flying leaves a script
  // camera up and the player hidden/frozen: give the game its camera back.
  if (FreeCam_WasActiveLastRun()) {
    FreeCam_ForceRelease();
    RestoreGameHud();
    game::log("recovered the camera after an unload while flying");
  }

  while (true) {
    game::beginTick();
    input::beginFrame();
    draw::beginFrame();
    game::learnRotationUnits();

    if (VehicleClip_IsRecording()) {
      // Driving a take: the player has the car and the gameplay camera; the
      // menu key (or pad LB+RB) stops it and brings the camera back.
      VehicleClip_RecordTick();
      VehicleClip_DrawRecordingBanner();
      bool padCombo = input::padDown(0x0100) && input::padDown(0x0200) &&
                      (input::padPressed(0x0100) || input::padPressed(0x0200));
      if (input::keyPressed(menu::g_MenuKey) || padCombo) VehicleClip_StopRecording();
    } else {
      menu::tick();
      // Freeze key: toggles Freeze World while a camera is up (menu closed).
      if (g_FreeCamActive && !menu::isOpen() && game::now() >= g_IgnoreKeysUntil &&
          input::keyPressed(g_FreezeKey)) {
        g_FreezeWorld = !g_FreezeWorld;
        game::log("freeze: %s by key", g_FreezeWorld ? "on" : "off");
      }
      render::runIfRequested(); // blocks for the whole render (waits frames itself)
      if (g_CameraMode == 1 && Sequence_IsInMode()) {
        Sequence_FrameTick();
        Sequence_DrawMarkers();
      } else if (g_FreeCamActive) {
        UpdateFreeCamera();
      }
    }

    UpdateWorld();
    world::tick();
    if (!VehicleClip_IsRecording()) autodrive::tick();
    world::drawInfoOverlay();
    DrawCameraHud();

    // IGCS belongs to Free Camera; in Sequence mode advertise "disabled" so a
    // ReShade-side session lets go cleanly.
    if (g_CameraMode != 1) {
      IGCS_TryConnect();
      if (IGCS_IsConnected()) {
        float px, py, pz, pitch, yaw, roll;
        GetCameraState(px, py, pz, pitch, yaw, roll);
        IGCS_UpdateData(px, py, pz, pitch, yaw, roll, g_CamFOV, g_FreeCamActive);
      }
    } else if (IGCS_IsConnected()) {
      IGCS_UpdateData(0, 0, 0, 0, 0, 0, g_CamFOV, false);
    }

    phone::tick();
    camdrive::endTick();
    scriptWait(0);
  }
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
  switch (reason) {
  case DLL_PROCESS_ATTACH:
    scriptRegister(module, ScriptMain);
    keyboardHandlerRegister(input::onKeyboard);
    break;
  case DLL_PROCESS_DETACH:
    phone::shutdown();
    camdrive::shutdown();
    input::shutdown();
    keyboardHandlerUnregister(input::onKeyboard);
    scriptUnregister(module);
    break;
  }
  return TRUE;
}
