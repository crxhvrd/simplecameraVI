// Simple Camera, VISE build: the 2D overlay (drawRect / drawText /
// showNotification) that ViceHook provides on its own build.
//
// Adapted from ViceHook's src/overlay.cpp (MIT, see external/vicehook/LICENSE):
// a click-through, layered, topmost window owned by the game window, painted
// with Direct2D/DirectWrite into a premultiplied DIB and shown with
// UpdateLayeredWindow. Hidden whenever nothing is drawn. Being its own window,
// it is never in the game's back buffer (ReShade captures stay clean).
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "main.h"
#include "overlay.h"

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")

void hostLog(const char *fmt, ...);

namespace {

enum Kind { RECT_, TEXT_ };
struct Item {
  Kind kind;
  float x, y, w, h; // text: x, y, -, size
  uint32_t rgba;
  int align;
  std::wstring str;
  bool operator==(const Item &o) const {
    return kind == o.kind && x == o.x && y == o.y && w == o.w && h == o.h && rgba == o.rgba && align == o.align &&
           str == o.str;
  }
};

std::mutex g_lock;
std::vector<Item> g_building;  // script thread
std::vector<Item> g_published; // read by the overlay thread
bool g_dirty;
HANDLE g_wake;

struct Toast {
  std::wstring text;
  ULONGLONG until;
};
std::mutex g_toastLock;
std::vector<Toast> g_toasts;
constexpr ULONGLONG kToastMs = 4500, kFadeMs = 400;

std::wstring wide(const char *utf8) {
  int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, nullptr, 0);
  std::wstring s(n > 0 ? n - 1 : 0, L'\0');
  if (n > 1) MultiByteToWideChar(CP_UTF8, 0, utf8, -1, s.data(), n);
  return s;
}

HWND findGameWindow() {
  struct Best {
    HWND hwnd;
    long area;
  } best{nullptr, 0};
  EnumWindows(
      [](HWND h, LPARAM p) -> BOOL {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid != GetCurrentProcessId() || !IsWindowVisible(h)) return TRUE;
        wchar_t cls[64];
        GetClassNameW(h, cls, 64);
        if (wcscmp(cls, L"ConsoleWindowClass") == 0 || wcscmp(cls, L"SimpleCameraOverlay") == 0) return TRUE;
        RECT r;
        GetClientRect(h, &r);
        long area = (r.right - r.left) * (r.bottom - r.top);
        auto b = reinterpret_cast<Best *>(p);
        if (area > b->area) *b = {h, area};
        return TRUE;
      },
      reinterpret_cast<LPARAM>(&best));
  return best.hwnd;
}

D2D1_COLOR_F colour(uint32_t rgba) {
  return D2D1::ColorF(((rgba >> 24) & 0xFF) / 255.f, ((rgba >> 16) & 0xFF) / 255.f, ((rgba >> 8) & 0xFF) / 255.f,
                      (rgba & 0xFF) / 255.f);
}

void paint(ID2D1RenderTarget *rt, IDWriteFactory *dw, const std::vector<Item> &items, int w, int h) {
  rt->Clear(D2D1::ColorF(0, 0, 0, 0));
  ID2D1SolidColorBrush *brush = nullptr;
  rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush);
  if (!brush) return;
  for (auto &it : items) {
    brush->SetColor(colour(it.rgba));
    if (it.kind == RECT_) {
      rt->FillRectangle(D2D1::RectF(it.x * w, it.y * h, (it.x + it.w) * w, (it.y + it.h) * h), brush);
      continue;
    }
    IDWriteTextFormat *fmt = nullptr;
    float px = std::max(6.f, it.h * h);
    if (FAILED(dw->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
                                    DWRITE_FONT_STRETCH_NORMAL, px, L"en-us", &fmt)))
      continue;
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    fmt->SetTextAlignment(it.align == 1   ? DWRITE_TEXT_ALIGNMENT_CENTER
                          : it.align == 2 ? DWRITE_TEXT_ALIGNMENT_TRAILING
                                          : DWRITE_TEXT_ALIGNMENT_LEADING);
    float x = it.x * w, y = it.y * h, span = static_cast<float>(w);
    D2D1_RECT_F box = it.align == 1   ? D2D1::RectF(x - span, y, x + span, y + px * 2)
                      : it.align == 2 ? D2D1::RectF(x - span, y, x, y + px * 2)
                                      : D2D1::RectF(x, y, x + span, y + px * 2);
    rt->DrawText(it.str.c_str(), static_cast<UINT32>(it.str.size()), fmt, box, brush);
    fmt->Release();
  }
  brush->Release();
}

DWORD WINAPI overlayThread(void *) {
  WNDCLASSW wc{};
  wc.lpfnWndProc = DefWindowProcW;
  wc.hInstance = GetModuleHandleW(nullptr);
  wc.lpszClassName = L"SimpleCameraOverlay";
  RegisterClassW(&wc);

  ID2D1Factory *d2d = nullptr;
  IDWriteFactory *dw = nullptr;
  if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2d)) ||
      FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                 reinterpret_cast<IUnknown **>(&dw)))) {
    hostLog("overlay: Direct2D unavailable, drawing is off");
    return 0;
  }
  // Software: the picture ends up in a DIB anyway; a GPU target would read it back every repaint.
  auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
                                            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
  ID2D1DCRenderTarget *rt = nullptr;
  if (FAILED(d2d->CreateDCRenderTarget(&props, &rt))) {
    props.type = D2D1_RENDER_TARGET_TYPE_DEFAULT;
    rt = nullptr;
  }
  if (!rt && FAILED(d2d->CreateDCRenderTarget(&props, &rt))) {
    hostLog("overlay: no Direct2D DC target, drawing is off");
    return 0;
  }
  rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

  HWND overlay = nullptr, owner = nullptr;
  HDC mem = CreateCompatibleDC(nullptr);
  HBITMAP dib = nullptr;
  int dibW = 0, dibH = 0;
  bool shown = false;
  POINT lastOrg{};
  std::vector<Item> items;

  for (;;) {
    WaitForSingleObject(g_wake, 250);
    MSG m;
    while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
    bool dirty;
    {
      std::lock_guard<std::mutex> lock(g_lock);
      dirty = g_dirty;
      g_dirty = false;
      if (dirty) items = g_published;
    }
    if (!owner || !IsWindow(owner)) {
      owner = findGameWindow();
      if (overlay) DestroyWindow(overlay);
      overlay = nullptr;
      if (!owner) continue;
      overlay = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW |
                                    WS_EX_TOPMOST,
                                L"SimpleCameraOverlay", L"Simple Camera", WS_POPUP, 0, 0, 1, 1, owner, nullptr,
                                wc.hInstance, nullptr);
      shown = false;
      hostLog("overlay: on window %p", owner);
    }
    if (items.empty() || IsIconic(owner) || GetForegroundWindow() != owner) {
      if (shown) ShowWindow(overlay, SW_HIDE);
      shown = false;
      continue;
    }
    RECT cr;
    GetClientRect(owner, &cr);
    POINT org{0, 0};
    ClientToScreen(owner, &org);
    int w = cr.right, h = cr.bottom;
    if (w <= 0 || h <= 0) continue;
    bool moved = org.x != lastOrg.x || org.y != lastOrg.y || w != dibW || h != dibH;
    lastOrg = org;
    if (!dirty && shown && !moved) continue;
    if (w != dibW || h != dibH) {
      if (dib) DeleteObject(dib);
      BITMAPINFO bi{};
      bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
      void *bits = nullptr;
      dib = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
      SelectObject(mem, dib);
      dibW = w;
      dibH = h;
    }
    RECT all{0, 0, w, h};
    rt->BindDC(mem, &all);
    rt->BeginDraw();
    paint(rt, dw, items, w, h);
    rt->EndDraw();

    POINT src{0, 0};
    SIZE size{w, h};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(overlay, nullptr, &org, &size, mem, &src, 0, &blend, ULW_ALPHA);
    if (!shown) ShowWindow(overlay, SW_SHOWNOACTIVATE);
    shown = true;
  }
}

} // namespace

void overlayStart() {
  g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (HANDLE t = CreateThread(nullptr, 0, overlayThread, nullptr, 0, nullptr)) CloseHandle(t);
}

void overlayBeginFrame() { g_building.clear(); }

// Bottom left, newest at the bottom; each fades out at the end.
void overlayToasts() {
  std::lock_guard<std::mutex> lock(g_toastLock);
  ULONGLONG now = GetTickCount64();
  g_toasts.erase(std::remove_if(g_toasts.begin(), g_toasts.end(), [&](const Toast &t) { return now >= t.until; }),
                 g_toasts.end());
  float y = 0.86f;
  for (auto it = g_toasts.rbegin(); it != g_toasts.rend(); ++it, y -= 0.046f) {
    ULONGLONG left = it->until - now;
    float fade = left < kFadeMs ? static_cast<float>(left) / kFadeMs : 1.f;
    auto alpha = [&](uint32_t rgba) { return (rgba & 0xFFFFFF00) | static_cast<uint32_t>((rgba & 0xFF) * fade); };
    g_building.push_back({RECT_, 0.015f, y, 0.30f, 0.040f, alpha(0x0E1118E8), 0, {}});
    g_building.push_back({RECT_, 0.015f, y, 0.004f, 0.040f, alpha(0xFF3E9AFF), 0, {}});
    g_building.push_back({TEXT_, 0.026f, y + 0.009f, 0, 0.019f, alpha(0xF2F2F7FF), 0, it->text});
  }
}

void overlayEndFrame() {
  std::lock_guard<std::mutex> lock(g_lock);
  if (g_building == g_published) return; // nothing changed: no repaint
  g_published.swap(g_building);
  g_dirty = true;
  SetEvent(g_wake);
}

VH_API void drawRect(float x, float y, float w, float h, uint32_t rgba) {
  if ((rgba & 0xFF) == 0) return;
  g_building.push_back({RECT_, x, y, w, h, rgba, 0, {}});
}

VH_API void drawText(const char *utf8, float x, float y, float size, uint32_t rgba, int align) {
  if (!utf8 || (rgba & 0xFF) == 0) return;
  g_building.push_back({TEXT_, x, y, 0, size, rgba, align, wide(utf8)});
}

VH_API void showNotification(const char *utf8) {
  if (!utf8 || !*utf8) return;
  std::lock_guard<std::mutex> lock(g_toastLock);
  if (g_toasts.size() >= 5) g_toasts.erase(g_toasts.begin());
  g_toasts.push_back({wide(utf8), GetTickCount64() + kToastMs});
}
