// Simple Camera - Auto Drive (see autodrive.h).
//
// The game's driving tasks (ids and argument cells from the native lists, 12-10):
//   TASK_VEHICLE_DRIVE_WANDER 0x62CC82FFB7FEBD6A (ped, vehicle, float speed, Hash drivingStyle, BOOL) - 7 cells
//   TASK_VEHICLE_DRIVE_TO_DESTINATION 0xEBCABA7C80DBE5F2 (driver, vehicle, Vector3, float speed, Hash drivingFlags,
//     int, float stoppingRange1, float stoppingRange2, BOOL, BOOL) - 13 cells
//   SET_DRIVE_TASK_CRUISE_SPEED (ped, float); waypoint: IS_WAYPOINT_ACTIVE / _GET_WAYPOINT_COORDS
// Driving styles are HASHES here (GTA V used bit flags): the case-sensitive JOAAT of the style's name in the game's
// DrivingStyleName enum, a table of 34 {hash, index} entries at RVA 0x6383CBC (found 12-10 from DSN_Scooter /
// DSN_Caddy, the two names in the game's data). Names cracked by dictionary where possible; the rest are listed by
// their index. Only DSN_Cruise (0xC7012982) is used: style 0 (the game's choice) drove into traffic, and the other
// styles behaved the same or worse (some drove backwards; user test 12-10). Known: 0 Cruise, 3 Race, 5 RaceTrack,
// 6 RaceTrackBike, 7 OffroadRace, 8 OffroadRaceBike, 9 OffroadRaceSafe, 10 RacePursue, 18 Player, 21 BoatMedium,
// 23 BoatSpeed, 25 JetSki, 26 AirBoat, 27 Bicycle, 28 Scooter, 29 Caddy, 33 Max.
// Like the GTA V version: the task is only (re)issued when something changes - re-tasking every tick makes the car
// brake and stutter.
#include "autodrive.h"
#include "game.h"

#include "main.h"
#include "natives.h"

#include <cmath>

namespace autodrive {
bool g_Enabled = false;
int g_Mode = 1;
float g_Speed = 15.0f;

namespace {
constexpr uint64_t kDriveWander = 0x62CC82FFB7FEBD6Aull;
constexpr uint64_t kDriveToDestination = 0xEBCABA7C80DBE5F2ull;

bool s_tasked = false;
Entity s_veh;
Vector3 s_dest;
float s_lastSpeed = -1.0f;
int s_lastStyle = -1, s_lastMode = -1;
const char *s_status = "Off";

constexpr uint32_t kCruise = 0xC7012982u; // DSN_Cruise
uint32_t styleHash() { return kCruise; }

void clearTask(const Entity &ped) {
  if (s_tasked && game::exists(ped)) TASK::CLEAR_PED_TASKS(ped, FALSE, FALSE);
  s_tasked = false;
}
} // namespace

void stop() {
  clearTask(game::playerPed());
  g_Enabled = false;
  s_veh = Entity{};
  s_lastSpeed = -1.0f;
  s_lastStyle = s_lastMode = -1;
  s_status = "Off";
}

bool driving() { return g_Enabled && s_tasked; }
const char *status() { return s_status; }

void tick() {
  if (!g_Enabled) return;
  Entity ped = game::playerPed();
  Entity veh = game::playerVehicle();
  if (!game::exists(ped) || !game::exists(veh)) {
    // nothing to drive (on foot): drop a stale task and wait for a car
    clearTask(ped);
    s_veh = Entity{};
    s_status = "Waiting: get in a vehicle";
    return;
  }
  // a frozen driver can't drive (the free camera holds the player): Auto Drive owns the car now
  ENTITY::FREEZE_ENTITY_POSITION(ped, FALSE);

  const uint32_t style = styleHash();
  bool retask = !s_tasked || veh != s_veh || int(style) != s_lastStyle || g_Mode != s_lastMode;

  if (g_Mode == 0) {
    if (!HUD::IS_WAYPOINT_ACTIVE()) {
      clearTask(ped); // no pin: stop and wait; re-tasks as soon as one is placed
      s_status = "Waiting: place a map waypoint";
      return;
    }
    Vector3 dest = MAP::_GET_WAYPOINT_COORDS();
    const float dx = dest.x - s_dest.x, dy = dest.y - s_dest.y;
    if (dx * dx + dy * dy > 25.0f) retask = true; // the pin moved more than ~5 m
    if (retask) {
      vh::invoke<void>(kDriveToDestination, ped, veh, dest, g_Speed, style, 0, 7.0f, 7.0f, FALSE, FALSE);
      s_dest = dest;
      game::log("autodrive: to the waypoint (%.0f, %.0f) at %.1f m/s, style 0x%08X", dest.x, dest.y, g_Speed, style);
    }
    s_status = "Driving to the waypoint";
  } else {
    if (retask) {
      vh::invoke<void>(kDriveWander, ped, veh, g_Speed, style, FALSE);
      game::log("autodrive: wandering at %.1f m/s, style 0x%08X", g_Speed, style);
    }
    s_status = "Driving anywhere";
  }
  if (retask) {
    s_tasked = true;
    s_veh = veh;
    s_lastStyle = int(style);
    s_lastMode = g_Mode;
    s_lastSpeed = g_Speed;
  } else if (std::fabs(g_Speed - s_lastSpeed) > 0.01f) {
    TASK::SET_DRIVE_TASK_CRUISE_SPEED(ped, g_Speed); // a speed change needs no new task
    s_lastSpeed = g_Speed;
  }
}
} // namespace autodrive
