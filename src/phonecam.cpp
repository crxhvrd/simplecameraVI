// Simple Camera - Phone Camera (see phonecam.h).
//
// Threads: a server thread owns the sockets (listen + one WebSocket client) and only queues what it receives; the
// script thread (tick / driveCamera) consumes it. Status for the phone is built on the script thread and sent by the
// server thread.
//
// Axes: WebXR is right-handed, +Y up, the viewer looks down -Z. The game is right-handed, +Z up, yaw 0 looks down
// +Y. So game = (x, -z, y), and the camera angles come from its basis the way the acrobatic mode reads them:
// pitch = asin(fwd.z), yaw = atan2(-fwd.x, fwd.y), roll = atan2(-right.z, up.z).
#include <winsock2.h>
#include <ws2tcpip.h>

#include "phonecam.h"
#include "camera.h"
#include "game.h"
#include "menu.h"
#include "render.h"
#include "sequence.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")

namespace phone {
bool g_Enabled = true;
int g_Port = 8790;
bool g_Network = false;
float g_Scale = 1.0f;
float g_Smoothing = 0.0f;
bool g_LockRoll = false;
int g_RollTurn = 0;
bool g_UsePhoneFov = true;
float g_RecordRate = 30.0f;
float g_Latency = 50.0f;
int g_MoveMode = 0;
float g_MaxSpeed = 6.0f;

namespace {
#include "phone_page.inc" // const char kPage[]

constexpr float kPi = 3.14159265358979f;
constexpr float kDeg = 180.0f / kPi;

double nowMs() {
  static LARGE_INTEGER f = [] { LARGE_INTEGER v; QueryPerformanceFrequency(&v); return v; }();
  LARGE_INTEGER c;
  QueryPerformanceCounter(&c);
  return double(c.QuadPart) * 1000.0 / double(f.QuadPart);
}

float wrap180(float a) {
  while (a > 180.0f) a -= 360.0f;
  while (a <= -180.0f) a += 360.0f;
  return a;
}

// ---------------------------------------------------------------------------------------------------------------
//  Shared state (server thread -> script thread)
// ---------------------------------------------------------------------------------------------------------------
struct Sample {
  double phoneMs, recvMs;
  float p[3], q[4]; // WebXR position, orientation (x, y, z, w)
  bool tracked;     // false = position is a guess (ARCore lost tracking)
};
std::mutex g_lock;
std::vector<Sample> g_samples;      // last ~4 s, oldest first
std::vector<std::string> g_cmds;    // non-pose messages, in order
std::string g_outStatus;            // latest status for the phone
bool g_outPending = false;
std::atomic<uint32_t> g_resets{0};  // the phone's reference space was reset / AR ended
std::atomic<bool> g_hold{false};    // the HOLD button is down (set straight from the server thread)
std::atomic<bool> g_clientUp{false};
std::atomic<bool> g_stop{false};
std::atomic<bool> g_running{false};
std::atomic<bool> g_bindFailed{false};
// Diagnostics (logged every 2 s while the phone streams)
std::atomic<uint32_t> g_statPoses{0}, g_statUntracked{0}, g_statJumps{0}, g_statStalls{0};

// ---------------------------------------------------------------------------------------------------------------
//  SHA-1 + base64 (the WebSocket handshake)
// ---------------------------------------------------------------------------------------------------------------
std::string sha1(const std::string &msg) {
  uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
  std::string m = msg;
  const uint64_t bits = uint64_t(msg.size()) * 8;
  m += char(0x80);
  while (m.size() % 64 != 56) m += char(0);
  for (int i = 7; i >= 0; --i) m += char((bits >> (i * 8)) & 0xFF);
  auto rol = [](uint32_t v, int s) { return (v << s) | (v >> (32 - s)); };
  for (size_t off = 0; off < m.size(); off += 64) {
    uint32_t w[80];
    for (int i = 0; i < 16; ++i)
      w[i] = (uint32_t(uint8_t(m[off + i * 4])) << 24) | (uint32_t(uint8_t(m[off + i * 4 + 1])) << 16) |
             (uint32_t(uint8_t(m[off + i * 4 + 2])) << 8) | uint32_t(uint8_t(m[off + i * 4 + 3]));
    for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; ++i) {
      uint32_t f, k;
      if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
      else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
      else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
      else { f = b ^ c ^ d; k = 0xCA62C1D6; }
      const uint32_t t = rol(a, 5) + f + e + k + w[i];
      e = d; d = c; c = rol(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
  }
  std::string out;
  for (uint32_t v : h)
    for (int i = 3; i >= 0; --i) out += char((v >> (i * 8)) & 0xFF);
  return out;
}

std::string base64(const std::string &in) {
  static const char *t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  size_t i = 0;
  for (; i + 2 < in.size(); i += 3) {
    const uint32_t v = (uint8_t(in[i]) << 16) | (uint8_t(in[i + 1]) << 8) | uint8_t(in[i + 2]);
    out += t[(v >> 18) & 63]; out += t[(v >> 12) & 63]; out += t[(v >> 6) & 63]; out += t[v & 63];
  }
  if (i + 1 == in.size()) {
    const uint32_t v = uint8_t(in[i]) << 16;
    out += t[(v >> 18) & 63]; out += t[(v >> 12) & 63]; out += "==";
  } else if (i + 2 == in.size()) {
    const uint32_t v = (uint8_t(in[i]) << 16) | (uint8_t(in[i + 1]) << 8);
    out += t[(v >> 18) & 63]; out += t[(v >> 12) & 63]; out += t[(v >> 6) & 63]; out += '=';
  }
  return out;
}

// ---------------------------------------------------------------------------------------------------------------
//  Server thread
// ---------------------------------------------------------------------------------------------------------------
bool sendAll(SOCKET s, const char *p, size_t n) {
  while (n > 0) {
    const int k = send(s, p, int(std::min<size_t>(n, 1 << 20)), 0);
    if (k <= 0) return false;
    p += k;
    n -= size_t(k);
  }
  return true;
}

bool sendFrame(SOCKET s, int opcode, const std::string &data) {
  std::string f;
  f += char(0x80 | opcode);
  if (data.size() < 126) {
    f += char(data.size());
  } else if (data.size() < 65536) {
    f += char(126);
    f += char((data.size() >> 8) & 0xFF);
    f += char(data.size() & 0xFF);
  } else {
    return false;
  }
  f += data;
  return sendAll(s, f.data(), f.size());
}

std::string lower(std::string s) {
  for (char &c : s) c = char(tolower(uint8_t(c)));
  return s;
}

// Reads one HTTP request. Returns 1 when the connection became our WebSocket, 0 when it was served (close it).
int handleHttp(SOCKET c) {
  DWORD timeout = 2000;
  setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeout), sizeof(timeout));
  std::string req;
  char buf[2048];
  while (req.find("\r\n\r\n") == std::string::npos && req.size() < 16384) {
    const int k = recv(c, buf, sizeof(buf), 0);
    if (k <= 0) return 0;
    req.append(buf, size_t(k));
  }
  timeout = 0;
  setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeout), sizeof(timeout));

  const size_t sp1 = req.find(' '), sp2 = req.find(' ', sp1 + 1);
  if (sp1 == std::string::npos || sp2 == std::string::npos) return 0;
  const std::string path = req.substr(sp1 + 1, sp2 - sp1 - 1);
  const std::string low = lower(req);
  std::string key;
  const size_t kp = low.find("\r\nsec-websocket-key:");
  if (kp != std::string::npos) {
    size_t b = kp + 20;
    const size_t e = req.find("\r\n", b);
    key = req.substr(b, e - b);
    while (!key.empty() && key.front() == ' ') key.erase(key.begin());
    while (!key.empty() && (key.back() == ' ' || key.back() == '\r')) key.pop_back();
  }

  if (path.rfind("/ws", 0) == 0 && !key.empty()) {
    const std::string accept = base64(sha1(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"));
    const std::string resp = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                             "Sec-WebSocket-Accept: " + accept + "\r\n\r\n";
    return sendAll(c, resp.data(), resp.size()) ? 1 : 0;
  }
  if (path == "/" || path.rfind("/?", 0) == 0 || path == "/index.html") {
    const size_t n = strlen(kPage);
    char head[256];
    snprintf(head, sizeof(head),
             "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %zu\r\n"
             "Cache-Control: no-store\r\nConnection: close\r\n\r\n", n);
    if (sendAll(c, head, strlen(head))) sendAll(c, kPage, n);
    return 0;
  }
  const char *nf = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
  sendAll(c, nf, strlen(nf));
  return 0;
}

void onMessage(const std::string &m) {
  if (m.empty()) return;
  if (m[0] == 'P') {
    Sample s{};
    int tr = 0;
    if (sscanf(m.c_str() + 1, "%lf %f %f %f %f %f %f %f %d", &s.phoneMs, &s.p[0], &s.p[1], &s.p[2], &s.q[0],
               &s.q[1], &s.q[2], &s.q[3], &tr) != 9)
      return;
    s.tracked = tr != 0;
    s.recvMs = nowMs();
    std::lock_guard<std::mutex> l(g_lock);
    if (!g_samples.empty() && s.phoneMs <= g_samples.back().phoneMs) return; // out of order / repeated frame
    g_statPoses.fetch_add(1);
    if (!s.tracked) g_statUntracked.fetch_add(1);
    // A position jump faster than a hand moves is ARCore re-localizing (a monitor showing the game, a blank wall,
    // poor light), not motion: mark the sample untracked so the camera re-bases across it instead of flying off.
    if (s.tracked && !g_samples.empty() && g_samples.back().tracked) {
      const Sample &b = g_samples.back();
      const float dx = s.p[0] - b.p[0], dy = s.p[1] - b.p[1], dz = s.p[2] - b.p[2];
      const double dts = std::max(1.0, s.phoneMs - b.phoneMs) / 1000.0;
      if (sqrtf(dx * dx + dy * dy + dz * dz) / dts > double(std::max(0.5f, g_MaxSpeed))) {
        s.tracked = false;
        g_statJumps.fetch_add(1);
      }
    }
    g_samples.push_back(s);
    if (g_samples.size() > 240) g_samples.erase(g_samples.begin(), g_samples.begin() + 60);
    return;
  }
  if (m[0] == 'H') { // the hold "clutch": straight to the camera, no tick delay
    g_hold = m.size() > 2 && m[2] == '1';
    return;
  }
  if (m[0] == 'Z') { // the phone's reference space reset / AR ended: never move across it
    g_resets.fetch_add(1);
    std::lock_guard<std::mutex> l(g_lock);
    g_samples.clear();
    return;
  }
  std::lock_guard<std::mutex> l(g_lock);
  if (g_cmds.size() < 64) g_cmds.push_back(m);
}

// Consumes whole frames from `in`. False = close the connection.
bool parseFrames(SOCKET s, std::string &in) {
  for (;;) {
    if (in.size() < 2) return true;
    const uint8_t b0 = uint8_t(in[0]), b1 = uint8_t(in[1]);
    const int op = b0 & 15;
    const bool masked = (b1 & 0x80) != 0;
    uint64_t len = b1 & 127;
    size_t idx = 2;
    if (len == 126) {
      if (in.size() < 4) return true;
      len = (uint64_t(uint8_t(in[2])) << 8) | uint8_t(in[3]);
      idx = 4;
    } else if (len == 127) {
      if (in.size() < 10) return true;
      len = 0;
      for (int i = 0; i < 8; ++i) len = (len << 8) | uint8_t(in[2 + i]);
      idx = 10;
    }
    if (len > (1u << 20)) return false;
    uint8_t mask[4] = {0, 0, 0, 0};
    if (masked) {
      if (in.size() < idx + 4) return true;
      memcpy(mask, in.data() + idx, 4);
      idx += 4;
    }
    if (in.size() < idx + len) return true;
    std::string payload = in.substr(idx, size_t(len));
    if (masked)
      for (size_t i = 0; i < payload.size(); ++i) payload[i] = char(payload[i] ^ mask[i & 3]);
    in.erase(0, idx + size_t(len));
    if (op == 8) return false;                   // close
    if (op == 9) sendFrame(s, 10, payload);      // ping -> pong
    else if (op == 1 || op == 0) onMessage(payload);
  }
}

void serverMain(SOCKET ls) {
  SOCKET ws = INVALID_SOCKET;
  std::string in;
  auto dropClient = [&] {
    if (ws != INVALID_SOCKET) closesocket(ws);
    ws = INVALID_SOCKET;
    in.clear();
    g_clientUp = false;
    g_hold = false;
    g_resets.fetch_add(1);
    std::lock_guard<std::mutex> l(g_lock);
    g_samples.clear();
  };
  while (!g_stop.load()) {
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(ls, &rd);
    if (ws != INVALID_SOCKET) FD_SET(ws, &rd);
    timeval tv{0, 50000};
    const int n = select(0, &rd, nullptr, nullptr, &tv);
    if (g_stop.load()) break;
    if (n == SOCKET_ERROR) {
      Sleep(50);
      continue;
    }
    if (n > 0 && FD_ISSET(ls, &rd)) {
      SOCKET c = accept(ls, nullptr, nullptr);
      if (c != INVALID_SOCKET) {
        if (handleHttp(c) == 1) {
          dropClient(); // a new page replaces the old one
          ws = c;
          BOOL nd = TRUE;
          setsockopt(ws, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&nd), sizeof(nd));
          g_clientUp = true;
          std::lock_guard<std::mutex> l(g_lock);
          g_outPending = true; // send the status right away
        } else {
          ::shutdown(c, SD_SEND);
          closesocket(c);
        }
      }
    }
    if (ws != INVALID_SOCKET && n > 0 && FD_ISSET(ws, &rd)) {
      char buf[8192];
      const int k = recv(ws, buf, sizeof(buf), 0);
      if (k <= 0) dropClient();
      else {
        in.append(buf, size_t(k));
        if (!parseFrames(ws, in)) dropClient();
      }
    }
    if (ws != INVALID_SOCKET) {
      std::string out;
      {
        std::lock_guard<std::mutex> l(g_lock);
        if (g_outPending && !g_outStatus.empty()) {
          out = g_outStatus;
          g_outPending = false;
        }
      }
      if (!out.empty() && !sendFrame(ws, 1, out)) dropClient();
    }
  }
  if (ws != INVALID_SOCKET) closesocket(ws);
  closesocket(ls);
  g_clientUp = false;
  g_running = false;
}

int g_boundPort = 0;
bool g_boundNetwork = false;
double g_nextStart = 0;

void startServer() {
  static bool wsa = false;
  if (!wsa) {
    WSADATA w;
    if (WSAStartup(MAKEWORD(2, 2), &w) != 0) return;
    wsa = true;
    // The server thread runs our code: keep the module mapped across a hot reload until it has exited.
    HMODULE self;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCSTR>(&startServer), &self);
  }
  SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (ls == INVALID_SOCKET) return;
  BOOL excl = TRUE;
  setsockopt(ls, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&excl), sizeof(excl));
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(u_short(g_Port));
  a.sin_addr.s_addr = g_Network ? htonl(INADDR_ANY) : htonl(INADDR_LOOPBACK);
  if (bind(ls, reinterpret_cast<sockaddr *>(&a), sizeof(a)) != 0 || listen(ls, 4) != 0) {
    if (!g_bindFailed.exchange(true))
      game::log("phone: can't listen on port %d (in use?): retrying every 5 s", g_Port);
    closesocket(ls);
    return;
  }
  g_bindFailed = false;
  g_boundPort = g_Port;
  g_boundNetwork = g_Network;
  g_stop = false;
  g_running = true;
  std::thread(serverMain, ls).detach();
  game::log("phone: serving http://localhost:%d%s", g_Port, g_Network ? " (and on the local network)" : "");
}

// ---------------------------------------------------------------------------------------------------------------
//  Script thread: pose sampling, camera driving, recording
// ---------------------------------------------------------------------------------------------------------------
struct V3 { float x, y, z; };
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }

V3 rotate(const float q[4], V3 v) { // q = (x, y, z, w)
  const float qx = q[0], qy = q[1], qz = q[2], qw = q[3];
  const float tx = 2 * (qy * v.z - qz * v.y), ty = 2 * (qz * v.x - qx * v.z), tz = 2 * (qx * v.y - qy * v.x);
  return {v.x + qw * tx + (qy * tz - qz * ty), v.y + qw * ty + (qz * tx - qx * tz),
          v.z + qw * tz + (qx * ty - qy * tx)};
}
V3 toGame(V3 v) { return {v.x, -v.z, v.y}; }
V3 yawRot(V3 v, float deg) {
  const float a = deg / kDeg, c = cosf(a), s = sinf(a);
  return {v.x * c - v.y * s, v.x * s + v.y * c, v.z};
}

double s_bufferMs = 0; // the hold-back last used (diagnostics)

// The phone's pose a little in the past on the phone's own clock (its frames are evenly timed; their arrival isn't).
// The hold-back adapts to the connection: it covers 90% of how late poses have been arriving (Wi-Fi delivers in
// bursts), never less than Stream Buffer, at most 250 ms. `ageMs` = how long since the last pose arrived.
bool samplePose(Sample &out, double &ageMs) {
  std::lock_guard<std::mutex> l(g_lock);
  if (g_samples.empty()) return false;
  const double now = nowMs();
  ageMs = now - g_samples.back().recvMs;
  double offset = 1e300; // phone clock -> PC clock, the fastest delivery seen
  for (const Sample &s : g_samples) offset = std::min(offset, s.recvMs - s.phoneMs);
  std::vector<double> late;
  late.reserve(g_samples.size());
  for (const Sample &s : g_samples) late.push_back(s.recvMs - s.phoneMs - offset);
  const size_t k90 = late.size() * 9 / 10;
  std::nth_element(late.begin(), late.begin() + k90, late.end());
  s_bufferMs = std::max(double(g_Latency), std::min(250.0, late[k90] + 5.0));
  const double tp = now - offset - s_bufferMs;
  if (tp >= g_samples.back().phoneMs || g_samples.size() == 1) { out = g_samples.back(); return true; }
  if (tp <= g_samples.front().phoneMs) { out = g_samples.front(); return true; }
  size_t i = g_samples.size() - 1;
  while (i > 0 && g_samples[i - 1].phoneMs > tp) --i;
  const Sample &a = g_samples[i - 1], &b = g_samples[i];
  const float f = float((tp - a.phoneMs) / std::max(1e-6, b.phoneMs - a.phoneMs));
  out = a;
  out.phoneMs = tp;
  for (int k = 0; k < 3; ++k) out.p[k] = a.p[k] + (b.p[k] - a.p[k]) * f;
  const float dot = a.q[0] * b.q[0] + a.q[1] * b.q[1] + a.q[2] * b.q[2] + a.q[3] * b.q[3];
  const float sgn = dot < 0 ? -1.0f : 1.0f;
  float len = 0;
  for (int k = 0; k < 4; ++k) {
    out.q[k] = a.q[k] + (sgn * b.q[k] - a.q[k]) * f;
    len += out.q[k] * out.q[k];
  }
  len = sqrtf(len);
  for (int k = 0; k < 4; ++k) out.q[k] /= (len > 1e-6f ? len : 1.0f);
  out.tracked = a.tracked && b.tracked;
  return true;
}

bool s_anchored = false, s_recalib = false, s_wasHold = false, s_prevValid = false, s_driving = false;
float s_yawOff = 0;
V3 s_prevM{0, 0, 0}, s_pending{0, 0, 0};
double s_prevPhoneMs = 0;
bool s_stalled = false;
uint32_t s_resetSeen = 0;
float s_phoneFov = -1.0f;
float s_statPhoneDist = 0, s_statCamDist = 0;

// Recording
bool s_rec = false;
float s_recT = 0, s_lastKeyT = 0;
std::string s_take, s_msg;
double s_msgUntil = 0;
double s_nextStatus = 0;

void say(const char *fmt, ...) {
  char buf[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  s_msg = buf;
  s_msgUntil = game::now() + 6.0;
  menu::setStatus("%s", buf);
  game::log("phone: %s", buf);
}

void addKey(float t) {
  CameraSequence *s = Sequence_Active();
  if (!s) return;
  PoseKeyframe k{};
  k.t = t;
  GetCameraState(k.posX, k.posY, k.posZ, k.pitch, k.yaw, k.roll);
  k.fov = g_CamFOV;
  k.ease = EASE_LINEAR;
  k.path = PATH_SPLINE;
  s->poses.push_back(k);
  s_lastKeyT = t;
}

void startRecord() {
  if (!g_FreeCamActive) {
    say("Turn on Free Camera or Camera Sequence first");
    return;
  }
  if (Sequence_IsPlaying()) Sequence_Stop();
  char name[64];
  for (int n = 1;; ++n) {
    snprintf(name, sizeof(name), "Phone take %d", n);
    bool used = false;
    for (int i = 0; i < Sequence_Count() && !used; ++i)
      if (Sequence_At(i) && Sequence_At(i)->name == name) used = true;
    if (!used) break;
  }
  Sequence_New(name);
  s_take = name;
  s_rec = true;
  s_recT = 0;
  addKey(0.0f);
  say("Recording %s", name);
}

void stopRecord() {
  if (!s_rec) return;
  s_rec = false;
  CameraSequence *s = Sequence_Active();
  if (!s) return;
  if (!s->poses.empty() && s_recT > s->poses.back().t + 0.01f) addKey(s_recT);
  if (s->poses.size() < 2) {
    Sequence_DeleteActive();
    say("Take too short: discarded");
    return;
  }
  Sequence_SaveAll();
  say("Saved %s: %.1f s, %d keyframes", s_take.c_str(), s_recT, int(s->poses.size()));
}

void pushStatus() {
  const bool msgLive = game::now() < s_msgUntil;
  std::string msg = msgLive ? s_msg : "";
  for (char &c : msg)
    if (c == '"' || c == '\\') c = '\'';
  char buf[512];
  snprintf(buf, sizeof(buf),
           "{\"cam\":%d,\"drive\":%d,\"rec\":%d,\"recT\":%.2f,\"fov\":%.1f,\"scale\":%.3g,\"hold\":%d,"
           "\"lockRoll\":%d,\"move\":%d,\"msg\":\"%s\"}",
           g_FreeCamActive ? 1 : 0, s_driving ? 1 : 0, s_rec ? 1 : 0, s_recT, g_CamFOV, g_Scale,
           g_hold.load() ? 1 : 0, g_LockRoll ? 1 : 0, g_MoveMode, msg.c_str());
  std::lock_guard<std::mutex> l(g_lock);
  g_outStatus = buf;
  g_outPending = true;
}
} // namespace

// ---------------------------------------------------------------------------------------------------------------
void tick() {
  // Server lifecycle
  const double now = game::now();
  if (g_running.load() && (!g_Enabled || g_boundPort != g_Port || g_boundNetwork != g_Network)) {
    g_stop = true; // the thread closes its sockets within 50 ms; restart after that
    g_nextStart = now + 0.3;
  }
  if (g_Enabled && !g_running.load() && now >= g_nextStart) {
    startServer();
    if (!g_running.load()) g_nextStart = now + 5.0;
  }

  // Phone commands
  std::vector<std::string> cmds;
  {
    std::lock_guard<std::mutex> l(g_lock);
    cmds.swap(g_cmds);
  }
  for (const std::string &c : cmds) {
    const float v = c.size() > 2 ? float(atof(c.c_str() + 2)) : 0.0f;
    switch (c[0]) {
    case 'C': recalibrate(); say("Recentered"); break;
    case 'R': toggleRecord(); break;
    case 'F': if (v >= 5.0f && v <= 130.0f) s_phoneFov = v; break;
    case 'S': if (v > 0.01f && v <= 100.0f) g_Scale = v; break;
    case 'L': g_LockRoll = v != 0.0f; break;
    case 'M': g_MoveMode = v != 0.0f ? 1 : 0; s_prevValid = false; break;
    default: break;
    }
  }

  // Recording (on the playback clock: game time, or real time while the world is frozen)
  if (s_rec) {
    if (!g_FreeCamActive || render::active()) {
      stopRecord();
    } else {
      const float dt = WorldTimeScaleEffective() == 0.0f ? game::tickWallDt() : game::tickDt();
      s_recT += dt;
      // Ticks don't land on the keyframe grid; take one that is at least 80% of an interval past the last key
      // (an exact ">= interval" skipped every other tick when the tick was a hair shorter).
      if (s_recT - s_lastKeyT >= 0.8f / std::max(1.0f, g_RecordRate)) addKey(s_recT);
    }
  }

  if (!g_FreeCamActive) s_driving = false;
  static double s_nextDiag = 0;
  if (now >= s_nextDiag) {
    const double span = s_nextDiag > 0 ? now - (s_nextDiag - 2.0) : 2.0;
    s_nextDiag = now + 2.0;
    const uint32_t poses = g_statPoses.exchange(0), untr = g_statUntracked.exchange(0), jumps = g_statJumps.exchange(0),
                   stalls = g_statStalls.exchange(0);
    if (poses > 0 || stalls > 0)
      game::log("phone: %.0f poses/s, %u%% tracked, buffer %.0f ms, %u stalls, %u jumps ignored, phone moved %.2f m "
                "(camera %.2f m), scale %.1f, %s",
                poses / std::max(0.5, span), poses ? 100u * (poses - untr) / poses : 0u, s_bufferMs, stalls, jumps,
                s_statPhoneDist, s_statCamDist, g_Scale, g_MoveMode == 0 ? "phone moves" : "rotation only");
    s_statPhoneDist = s_statCamDist = 0.0f;
  }
  if (g_clientUp.load() && now >= s_nextStatus) {
    s_nextStatus = now + 0.2;
    pushStatus();
  }
}

bool driveCamera(float dt, float &x, float &y, float &z, float &pitch, float &yaw, float &roll, float &fov) {
  s_driving = false;
  if (!g_Enabled || !g_clientUp.load()) {
    s_prevValid = false;
    return false;
  }
  Sample sm;
  double ageMs = 0;
  if (!samplePose(sm, ageMs) || ageMs > 3000.0) { // nothing, or silent for 3 s: the mouse / keyboard take over
    s_prevValid = false;
    return false;
  }
  s_driving = true;
  if (ageMs > 300.0) {
    // The connection stalled: hold the shot (don't hand the camera to the mouse mid-take, don't lurch), and carry
    // on from here when the poses come back instead of jumping by whatever the phone did meanwhile.
    s_prevValid = false;
    s_pending = {0, 0, 0};
    if (!s_stalled) g_statStalls.fetch_add(1);
    s_stalled = true;
    return true;
  }
  s_stalled = false;

  // Phone basis in game axes, before the heading offset
  V3 r = toGame(rotate(sm.q, {1, 0, 0})), f = toGame(rotate(sm.q, {0, 0, -1})), u = toGame(rotate(sm.q, {0, 1, 0}));
  V3 m = toGame({sm.p[0], sm.p[1], sm.p[2]});
  const float rawYaw = atan2f(-f.x, f.y) * kDeg;

  const bool hold = g_hold.load();
  if (!s_anchored || s_recalib || (s_wasHold && !hold)) {
    s_yawOff = wrap180(yaw - rawYaw); // keep the camera's heading; the phone's becomes "straight ahead"
    s_anchored = true;
    s_recalib = false;
    s_prevValid = false;
  }
  s_wasHold = hold;

  const float fk = 1.0f - expf(-8.0f * std::max(0.0f, dt));
  if (g_UsePhoneFov && s_phoneFov > 0.0f) fov += (s_phoneFov - fov) * fk;
  if (hold) { // clutch: the camera stays; on release the phone re-anchors to it
    s_prevValid = false;
    s_pending = {0, 0, 0};
    return true;
  }

  r = yawRot(r, s_yawOff);
  f = yawRot(f, s_yawOff);
  u = yawRot(u, s_yawOff);
  m = yawRot(m, s_yawOff);
  float tPitch = asinf(std::max(-1.0f, std::min(1.0f, f.z))) * kDeg;
  const float tYaw = atan2f(-f.x, f.y) * kDeg;
  float tRoll = wrap180(atan2f(-r.z, u.z) * kDeg + float(g_RollTurn == 1 ? 90 : g_RollTurn == 2 ? 180 : g_RollTurn == 3 ? -90 : 0));
  if (g_LockRoll) tRoll = 0.0f;
  tPitch = std::max(-89.0f, std::min(89.0f, tPitch));

  // Position: relative motion (follow modes and the anchor keep working), no jumps across tracking loss / resets
  // (rotation-only mode: the keyboard / pad moves the camera, the phone's position is ignored)
  const uint32_t resets = g_resets.load();
  if (g_MoveMode == 0 && s_prevValid && sm.tracked && resets == s_resetSeen) {
    const V3 d = m - s_prevM;
    const float len = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
    const double dts = std::max(1.0, sm.phoneMs - s_prevPhoneMs) / 1000.0;
    if (len / dts <= double(std::max(0.5f, g_MaxSpeed))) {
      s_pending.x += d.x * g_Scale;
      s_pending.y += d.y * g_Scale;
      s_pending.z += d.z * g_Scale;
      s_statPhoneDist += len;
      s_statCamDist += len * g_Scale;
    }
  }
  s_prevM = m;
  s_prevPhoneMs = sm.phoneMs;
  s_prevValid = sm.tracked && g_MoveMode == 0;
  s_resetSeen = resets;

  const float k = g_Smoothing > 0.001f ? 1.0f - expf(-std::max(0.0f, dt) / g_Smoothing) : 1.0f;
  x += s_pending.x * k;
  y += s_pending.y * k;
  z += s_pending.z * k;
  s_pending.x *= 1.0f - k;
  s_pending.y *= 1.0f - k;
  s_pending.z *= 1.0f - k;
  pitch += (tPitch - pitch) * k;
  yaw = wrap180(yaw + wrap180(tYaw - yaw) * k);
  roll = wrap180(roll + wrap180(tRoll - roll) * k);
  return true;
}

bool movesPosition() { return g_MoveMode == 0; }
void recalibrate() { s_recalib = true; }
void toggleRecord() { s_rec ? stopRecord() : startRecord(); }
bool recording() { return s_rec; }
float recordSeconds() { return s_recT; }
bool driving() { return s_driving; }

const char *status() {
  static char buf[160];
  if (!g_Enabled) return "Off";
  if (!g_running.load()) return g_bindFailed.load() ? "Port in use (change Port in SimpleCamera.ini)" : "Starting";
  if (!g_clientUp.load()) return "Waiting for the phone";
  if (s_rec) {
    snprintf(buf, sizeof(buf), "Recording %.1f s", s_recT);
    return buf;
  }
  if (!g_FreeCamActive) return "Phone connected: turn on a camera";
  if (!s_driving) return "Phone connected: tap Start on it";
  if (s_stalled) return "Connection stalled: holding the shot";
  return g_hold.load() ? "Holding" : "Driving the camera";
}

void shutdown() { g_stop = true; }
} // namespace phone
