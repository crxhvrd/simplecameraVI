// Simple Camera (ViceHook) - Render to Images (see render.h).
#include "camdrive.h"
#include "render.h"
#include "camera.h"
#include "draw.h"
#include "game.h"
#include "igcs_bridge.h"
#include "input.h"
#include "menu.h"
#include "sequence.h"
#include "world.h"
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace render {

float g_Fps = 30.0f;
int g_FlushFrames = 1;
int g_BlurSamples = 1;
int g_Format = 0;
int g_JpegQuality = 90;
float g_HighlightBoost = 0.3f;
float g_RangeStart = 0.0f;
float g_RangeEnd = 0.0f;

namespace {

// ---------------------------------------------------------------------------
//  The capture channel. Layout MUST stay byte-identical to FxCaptureBlock in
//  Simple Camera (GTA V)'s src/capture/fx_capture.h, github.com/crxhvrd/simplecamera (the add-on and
//  RockstarEditorPlus map the same block). Only the head (every version has
//  it) is declared; the add-on's later fields after outPath are never touched.
// ---------------------------------------------------------------------------
#pragma pack(push, 4)
struct FxCaptureBlock {
  uint32_t magic;          // 'SCFX'
  uint32_t version;
  uint32_t requestId;      // we bump it to request a capture
  uint32_t ackId;          // the add-on echoes it once written
  uint32_t status;         // 0 ok, 1 capture failed, 2 file write failed
  uint32_t width, height;
  uint32_t sampleCount;    // motion-blur samples for this output frame
  uint32_t sampleIndex;    // 0..sampleCount-1 (reset on 0, write on last)
  uint32_t quality;        // JPEG 1..100
  float highlightBoost;
  uint32_t addonHeartbeat; // bumped every present by the add-on
  char outPath[512];       // .png or .jpg picks the format
};
#pragma pack(pop)

const char *kMappingName = "Local\\SimpleCameraFxCapture";
const uint32_t kMagic = 0x53434658; // 'SCFX'

FxCaptureBlock *g_block = nullptr;
bool g_requested = false;
bool g_active = false;
float g_scale = 1.0f;

// The engine holds the time scale at 1% or more (SET_TIME_SCALE(0) still
// creeps), so "frozen" here means 1%.
const float kMinScale = 0.01f;

void mapBlock() {
  if (g_block) return;
  // Created at a full page so any add-on version's larger struct fits; if the
  // add-on made it first, the view maps the whole section (size 0).
  HANDLE h = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 4096, kMappingName);
  if (!h) {
    game::log("render: capture channel not created (%lu)", GetLastError());
    return;
  }
  bool existed = GetLastError() == ERROR_ALREADY_EXISTS;
  g_block = static_cast<FxCaptureBlock *>(MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, 0));
  if (!g_block) {
    CloseHandle(h);
    return;
  }
  if (!existed) memset(g_block, 0, sizeof(FxCaptureBlock));
  g_block->magic = kMagic;
  g_block->version = 6;
  if (g_block->quality == 0) g_block->quality = 90;
  // The mapping handle stays open for the life of the process (and the
  // module is pinned), so the add-on always finds the same block.
}

void requestSample(const char *path, int count, int index) {
  strncpy_s(g_block->outPath, sizeof(g_block->outPath), path, _TRUNCATE);
  g_block->sampleCount = count < 1 ? 1 : uint32_t(count);
  g_block->sampleIndex = uint32_t(index);
  g_block->status = 0;
  MemoryBarrier();
  g_block->requestId += 1; // last, so the add-on sees a complete request
}

bool lastDone() { return g_block->ackId == g_block->requestId; }

bool newFolder(char *out, size_t cap) {
  char base[MAX_PATH];
  snprintf(base, sizeof(base), "%sSimpleCamera_Captures", game::pluginDir());
  CreateDirectoryA(base, nullptr);
  for (int n = 1; n < 10000; ++n) {
    char folder[MAX_PATH];
    snprintf(folder, sizeof(folder), "%s\\render_%04d", base, n);
    if (GetFileAttributesA(folder) == INVALID_FILE_ATTRIBUTES && CreateDirectoryA(folder, nullptr)) {
      strncpy_s(out, cap, folder, _TRUNCATE);
      return true;
    }
  }
  return false;
}

// Backspace or pad B cancels.
bool cancelPressed() { return input::keyPressed(VK_BACK) || input::padPressed(0x2000); }

void banner(int done, int total, bool capturing) {
  char buf[160];
  snprintf(buf, sizeof(buf), "RENDERING  %d / %d%s   (Backspace / B = cancel)", done, total,
           capturing ? "  *" : "");
  float size = 0.022f;
  float w = draw::textWidth(buf, size) + draw::px(40);
  draw::rect(0.5f - w * 0.5f, 0.06f - size, w, size * 2.0f, 0x0B0B12C0);
  draw::text(buf, 0.5f, 0.06f, size, 0xFFFFFFFF, 1);
}

void run() {
  CameraSequence *s = Sequence_Active();
  if (!Sequence_IsInMode() || !s || s->poses.size() < 2) {
    menu::setStatus("Render: needs Sequence mode and at least 2 keyframes");
    return;
  }
  mapBlock();
  if (!g_block || !addonPresent()) {
    menu::setStatus("Render: the IGCS Connector add-on (Simple Camera build) isn't running in ReShade");
    return;
  }
  if (IGCS_IsSessionActive()) {
    menu::setStatus("Render: end the IGCS session first");
    return;
  }

  float dur = Sequence_TotalDuration();
  float speed = s->playbackSpeed > 0.0001f ? s->playbackSpeed : 1.0f;
  float fps = g_Fps < 1.0f ? 30.0f : g_Fps;
  const float stepT = speed / fps; // sequence time per output frame
  float rs = g_RangeStart < 0 ? 0 : (g_RangeStart > dur ? dur : g_RangeStart);
  float re = g_RangeEnd > 0.0001f ? (g_RangeEnd > dur ? dur : g_RangeEnd) : dur;
  if (re <= rs) { rs = 0; re = dur; }
  int total = int((re - rs) / speed * fps + 0.5f);
  if (total < 1) {
    menu::setStatus("Render: the sequence is too short");
    return;
  }
  char folder[MAX_PATH];
  if (!newFolder(folder, sizeof(folder))) {
    menu::setStatus("Render: couldn't create the output folder");
    return;
  }

  // State the render overrides, restored at the end.
  bool prevFreeze = g_FreezeWorld;
  bool prevMarkers = g_SequenceShowMarkers;
  bool prevOverlay = g_ShowInfoOverlay;
  bool prevHud = g_ShowCamHud;
  float prevTime = Sequence_CurrentTime();
  float savedSpeed = s->playbackSpeed;
  bool savedLoop = s->loop;
  if (Sequence_IsPlaying()) Sequence_Stop();
  menu::close();
  g_FreezeWorld = false;
  g_SequenceShowMarkers = false;
  g_ShowInfoOverlay = false;
  g_ShowCamHud = false;

  g_block->quality = uint32_t(g_JpegQuality < 1 ? 1 : (g_JpegQuality > 100 ? 100 : g_JpegQuality));
  g_block->highlightBoost = g_HighlightBoost < 0 ? 0 : (g_HighlightBoost > 0.99f ? 0.99f : g_HighlightBoost);
  const char *ext = g_Format == 1 ? "jpg" : "png";
  int samples = g_BlurSamples < 1 ? 1 : g_BlurSamples;
  // No blur: a frame is an instant, so the playhead is held (1%) while the
  // image settles and is grabbed, and only moves in the catch-up loop.
  // With blur the samples need the world moving between them, so the work
  // block runs live and the time scale is tuned to fit it in one step.
  const bool instant = samples == 1;
  float cur;
  if (instant) {
    cur = stepT * 5.0f;
  } else {
    int work = 1 + g_FlushFrames + samples;
    cur = stepT / (float(work) * 0.033f) * 0.7f;
  }
  if (cur < kMinScale * 2) cur = kMinScale * 2;
  if (cur > 0.5f) cur = 0.5f;

  game::log("render: %d frames at %.0f fps (%.2f..%.2f s, speed %.2f), blur %d, %s -> %s", total, fps, rs, re,
            speed, samples, ext, folder);

  g_active = true;
  camdrive::suspend(true); // exact poses for the captures
  s->playbackSpeed = 1.0f; // speed is folded into stepT
  s->loop = false;
  Sequence_SetCurrentTime(rs);
  g_scale = instant ? kMinScale : cur;
  MISC::SET_TIME_SCALE(g_scale); // before the first tick: it sets the NEXT frame's dt
  Sequence_Play();

  int done = 0, rewinds = 0;
  bool cancelled = false, failed = false;
  auto step = [&](float scale, bool capturing) {
    game::beginTick();
    input::beginFrame();
    draw::beginFrame();
    g_scale = scale;
    Sequence_FrameTick(); // camera, vehicle clips, events on the game clock
    UpdateWorld();        // holds SET_TIME_SCALE(g_scale) while active
    world::tick();
    banner(done, total, capturing);
    if (cancelPressed()) cancelled = true;
    scriptWait(0);
  };
  auto workScale = [&] { return instant ? kMinScale : cur; };

  for (int f = 0; f < total && !cancelled && !failed; ++f) {
    done = f;
    float target = rs + float(f) * stepT;
    int safety = 0;
    float lastAdv = 0;
    while (Sequence_CurrentTime() < target && !cancelled) {
      float remain = target - Sequence_CurrentTime();
      float scale = cur;
      // Creep the last few steps so the grab lands close to the mark.
      if (instant && lastAdv > 0 && remain < lastAdv * 3.0f) scale = cur * 0.25f;
      if (scale < kMinScale) scale = kMinScale;
      float t0 = Sequence_CurrentTime();
      step(scale, false);
      lastAdv = Sequence_CurrentTime() - t0;
      if (!Sequence_IsPlaying() || ++safety > 20000) break;
    }
    if (cancelled) break;
    float tWork = Sequence_CurrentTime();

    for (int k = 0; k < g_FlushFrames && !cancelled; ++k) step(workScale(), true);

    // The camera's clock is pinned to the output frames (12-10 fix: with motion blur the samples took more sequence
    // time than one frame - our tick only comes every ~1.6 game frames and the engine won't go below ~1% time -
    // so every frame started late and a 10 s sequence was used up by frame ~150 of 300). Each frame starts at its
    // own mark, sample j is held inside [mark + j/n, mark + (j+1)/n) of one frame interval; the world keeps running
    // slowly underneath.
    auto holdAt = [&](float t) {
      if (Sequence_CurrentTime() > t + 1e-5f) {
        Sequence_SetCurrentTime(t);
        ++rewinds;
      }
    };
    holdAt(target);

    char path[MAX_PATH];
    snprintf(path, sizeof(path), "%s\\frame_%06d.%s", folder, f, ext);
    for (int j = 0; j < samples && !failed && !cancelled; ++j) {
      const float slotStart = target + stepT * float(j) / float(samples);
      const float slotEnd = target + stepT * float(j + 1) / float(samples);
      holdAt(slotStart);
      requestSample(path, samples, j);
      int guard = 0;
      while (!lastDone() && guard < 300 && !cancelled) {
        step(workScale(), true);
        holdAt(slotEnd); // never past this sample's slot while the add-on grabs it
        ++guard;
      }
      if (guard >= 300) failed = true;
      else if (g_block->status != 0) {
        game::log("render: frame %d sample %d: add-on status %u", f, j, g_block->status);
        failed = true;
      }
    }
    if (!instant) {
      float used = Sequence_CurrentTime() - tWork;
      if (used > stepT * 0.85f) cur *= 0.7f;
      else if (used < stepT * 0.40f) cur *= 1.15f;
      if (cur < kMinScale * 2) cur = kMinScale * 2;
      if (cur > 0.5f) cur = 0.5f;
    }
  }

  Sequence_Stop();
  s->playbackSpeed = savedSpeed;
  s->loop = savedLoop;
  g_active = false;
  camdrive::suspend(false);
  MISC::SET_TIME_SCALE(1.0f); // UpdateWorld re-asserts slow motion if the user has it
  g_FreezeWorld = prevFreeze;
  g_SequenceShowMarkers = prevMarkers;
  g_ShowInfoOverlay = prevOverlay;
  g_ShowCamHud = prevHud;
  Sequence_SetCurrentTime(prevTime);
  g_IgnoreKeysUntil = game::now() + 0.4;

  if (failed) {
    menu::setStatus("Render stopped: the capture add-on didn't answer (frame %d)", done);
    game::log("render: add-on stopped answering at frame %d", done);
  } else if (cancelled) {
    menu::setStatus("Render cancelled at frame %d of %d", done, total);
    game::log("render: cancelled at %d / %d", done, total);
  } else {
    menu::setStatus("Render done: %d frames in SimpleCamera_Captures\\%s", total, strrchr(folder, '\\') + 1);
    game::log("render: done, %d frames (%d playhead holds)", total, rewinds);
  }
}

} // namespace

void init() { mapBlock(); }
bool addonPresent() { return g_block && g_block->addonHeartbeat != 0; }
void request() { g_requested = true; }
bool pending() { return g_requested; }
bool active() { return g_active; }
float timeScale() { return g_scale; }

void runIfRequested() {
  if (!g_requested) return;
  g_requested = false;
  run();
}

} // namespace render
