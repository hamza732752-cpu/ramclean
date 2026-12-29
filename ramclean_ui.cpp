// ramclean_ui.cpp — Windows memory trimmer (GUI).
// Borderless dark layered window (GDI+ custom drawn, per-pixel alpha via
// UpdateLayeredWindow): live memory card, Trim Roblox, Clean memory,
// auto-clean toggle + threshold stepper, plus smooth open/close motion.

#define _WIN32_WINNT 0x0A00

#include "memtrim.h"
#include "autoclean.h"

#include <objidl.h>
#include <gdiplus.h>
#include <dwmapi.h>
#include <timeapi.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace Gdiplus;

// ---------------------------------------------------------------- geometry

constexpr int kLogicalW = 760;
constexpr int kLogicalH = 468;
constexpr UINT_PTR kTimerId = 1;       // 1 s live stats
constexpr UINT_PTR kFrameTimerId = 2;  // ~60 fps animation pump
// Icon resource id in ramclean.rc (also embedded in the exe by windres).
constexpr int kIconResourceId = 1;
constexpr ULONGLONG kNoteDurationMs = 4500;
constexpr double kOpenMs = 300.0;
constexpr double kCloseMs = 190.0;
constexpr double kMinimizeMs = 280.0;
constexpr double kRestoreMs = 260.0;
constexpr UINT kFrameIntervalMs = 8; // animation pump cadence; raised timer resolution below
constexpr float kWindowCornerLogical = 14.0f;
// Collapse factor for the minimize/restore motion (0.74 = shrinks to ~3/4 size).
constexpr double kCollapseScale = 0.74;
// A PID that was foreground this recently is skipped by trims too, so quick
// alt-tabbing doesn't trim the app the user just left.
constexpr ULONGLONG kForegroundGraceMs = 3000;
// Posted by the clean worker thread when a clean pass finishes.
constexpr UINT kMsgCleanDone = WM_APP + 1;
// Registry settings schema version (bump when a key changes meaning).
constexpr DWORD kSettingsVersion = 2;

struct Rect {
    float x, y, w, h;
    bool contains(float px, float py) const {
        return px >= x && py >= y && px <= x + w && py <= y + h;
    }
};

// Logical-pixel layout (multiplied by dpi scale at draw/hit time).
const Rect kMinRect{664, 32, 30, 30};
const Rect kCloseRect{700, 32, 30, 30};
const Rect kRobloxRect{366, 66, 160, 44};
const Rect kCleanRect{538, 66, 174, 44};
const Rect kStepperRect{524, 302, 126, 36};
const Rect kMinusHit{528, 302, 34, 36};
const Rect kPlusHit{620, 302, 30, 36};
const Rect kToggleHit{664, 302, 48, 36};

enum Hot {
    HotNone = 0,
    HotRoblox,
    HotClean,
    HotClose,
    HotMin,
    HotMinus,
    HotPlus,
    HotToggle,
    HotCount,
};

// ---------------------------------------------------------------- colors

inline Color Rgb(unsigned char r, unsigned char g, unsigned char b) {
    return Color(255, r, g, b);
}

const Color kBg = Rgb(12, 14, 18);
const Color kCard = Rgb(20, 22, 27);
const Color kCardBorder = Rgb(35, 38, 45);
const Color kDivider = Rgb(31, 34, 40);
const Color kText = Rgb(242, 243, 245);
const Color kMuted = Rgb(150, 156, 166);
const Color kFaint = Rgb(108, 114, 124);
const Color kTrack = Rgb(34, 37, 43);
const Color kFill = Rgb(216, 216, 216);
const Color kBtnDark = Rgb(27, 30, 36);
const Color kBtnDarkHover = Rgb(36, 40, 50);
const Color kBtnDarkPressed = Rgb(22, 25, 30);
const Color kBtnDarkBorder = Rgb(43, 47, 56);
const Color kBtnDarkText = Rgb(205, 209, 215);
const Color kBtnDarkTextDim = Rgb(118, 124, 133);
const Color kWhite = Rgb(255, 255, 255);
const Color kWhiteHover = Rgb(235, 236, 238);
const Color kWhitePressed = Rgb(214, 216, 219);
const Color kInk = Rgb(11, 12, 14);
const Color kToggleOn = Rgb(233, 233, 233);
const Color kToggleOff = Rgb(38, 42, 49);
const Color kKnobOn = Rgb(12, 14, 18);
const Color kKnobOff = Rgb(139, 144, 153);
const Color kHoverWell = Rgb(38, 42, 51);

double Clamp01(double v) {
    return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
}

// Sub-millisecond wall clock in milliseconds. GetTickCount64 only advances on
// the 15.6 ms system tick here, which quantizes animation to ~18 visible steps
// per second of motion; QPC gives smooth per-frame progress.
double NowMs() {
    static LARGE_INTEGER freq{};
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart);
}

// Symmetric S-curve: gentle start, visible motion by the second quarter.
double EaseInOutCubic(double t) {
    t = Clamp01(t);
    if (t < 0.5) return 4.0 * t * t * t;
    const double u = -2.0 * t + 2.0;
    return 1.0 - (u * u * u) / 2.0;
}

Color MixColor(const Color& a, const Color& b, double t) {
    t = Clamp01(t);
    auto lerp = [t](BYTE x, BYTE y) {
        return static_cast<BYTE>(std::lround(x + (static_cast<double>(y) - x) * t));
    };
    return Color(lerp(a.GetA(), b.GetA()), lerp(a.GetR(), b.GetR()),
                 lerp(a.GetG(), b.GetG()), lerp(a.GetB(), b.GetB()));
}

Color WithAlpha(const Color& c, double alpha) {
    const long a = std::lround(c.GetA() * Clamp01(alpha));
    return Color(static_cast<BYTE>(a), c.GetR(), c.GetG(), c.GetB());
}

// ---------------------------------------------------------------- fonts

struct Fonts {
    Font* caption = nullptr; // 15 regular
    Font* big = nullptr;     // 46 bold
    Font* sub = nullptr;     // 15 regular
    Font* btn = nullptr;     // 15 semibold
    Font* footer = nullptr;  // 14.5 regular
    Font* section = nullptr; // 11.5 semibold
    Font* row = nullptr;     // 16 semibold
    Font* sub2 = nullptr;    // 13.5 regular
    Font* stepper = nullptr; // 14 semibold
    Font* note = nullptr;    // 13 regular
    Font* msg = nullptr;     // 13.5 regular
};

bool FamilyAvailable(const wchar_t* name) {
    FontFamily fam(name);
    return fam.GetLastStatus() == Ok && fam.IsAvailable();
}

Font* CreateFont(const wchar_t* family, float px, int style) {
    Font* f = new Font(family, px, style, UnitPixel);
    if (f->GetLastStatus() != Ok) {
        delete f;
        f = new Font(L"Segoe UI", px, style, UnitPixel);
    }
    return f;
}

Font* MakeRegular(float px) {
    return CreateFont(L"Segoe UI", px, FontStyleRegular);
}

Font* MakeSemibold(float px) {
    static const bool hasSemi = FamilyAvailable(L"Segoe UI Semibold");
    if (hasSemi) return CreateFont(L"Segoe UI Semibold", px, FontStyleRegular);
    return CreateFont(L"Segoe UI", px, FontStyleBold);
}

Font* MakeBold(float px) {
    static const wchar_t* family =
        FamilyAvailable(L"Segoe UI Variable Display") ? L"Segoe UI Variable Display" : L"Segoe UI";
    return CreateFont(family, px, FontStyleBold);
}

// ---------------------------------------------------------------- state

struct AppState {
    HWND hwnd = nullptr;
    float scale = 1.0f;
    Fonts fonts{};

    memtrim::MemoryStats stats{};
    size_t robloxCount = 0;
    bool elevated = false;

    bool autoClean = false;
    AutoCleanPolicy policy;
    int threshold = 80;
    ULONGLONG lastCleanTick = 0;
    double noteStart = 0;
    double noteUntil = 0;
    unsigned long long lastFreed = 0;
    bool everCleaned = false;
    bool lastCleanFull = false;

    // Background clean pass state (worker thread + UI thread handoff).
    std::atomic<bool> cleaning{false};
    DWORD lastForegroundPid = 0;
    DWORD prevForegroundPid = 0;
    ULONGLONG lastForegroundChangeMs = 0;

    std::wstring note;
    int hot = HotNone;
    int pressed = HotNone;

    // Animation state
    double displayLoad = 0.0;          // smoothed load percent, also counts up on open
    double hotAmt[HotCount] = {};      // 0..1 hover fade per control
    double toggleAmt = 0.0;            // 0..1 knob/track position
    double noteAlpha = 0.0;            // 0..1 status note fade
    bool opening = false;
    bool closing = false;
    double openStart = 0;
    double closeStart = 0;
    bool minimizing = false;       // collapsing toward the taskbar, then SW_MINIMIZE
    bool restoring = false;        // expanding back out after the taskbar restores us
    bool wasMinimized = false;     // set once SW_MINIMIZE has been issued
    double minStart = 0;
    double restoreStart = 0;
    double animDropDevice = 0.0;   // device px between window bottom and taskbar top
    bool frameTimerOn = false;
    double lastFrameMs = 0;

    // Cached full-size content frame (premultiplied BGRA): motion frames are
    // resampled from this with a tight CPU bilinear pass instead of re-rendering
    // GDI+ every tick.
    std::vector<BYTE> cache;
    int cacheW = 0;
    int cacheH = 0;
    bool cacheValid = false;
    HDC frameDc = nullptr;
    HBITMAP frameDib = nullptr;
    HGDIOBJ frameOld = nullptr;
    void* frameBits = nullptr;
    int frameW = 0;
    int frameH = 0;
};

AppState g;

// The Roblox client executables the "Trim Roblox" button targets.
const wchar_t* const kRobloxNames[] = {
    L"RobloxPlayerBeta.exe",
    L"RobloxStudioBeta.exe",
};

// ---------------------------------------------------------------- helpers

void EnsureFrameTimer();

void CreateFonts() {
    const float s = g.scale;
    g.fonts.caption = MakeRegular(15 * s);
    g.fonts.big = MakeBold(46 * s);
    g.fonts.sub = MakeRegular(15 * s);
    g.fonts.btn = MakeSemibold(15 * s);
    g.fonts.footer = MakeRegular(14.5f * s);
    g.fonts.section = MakeSemibold(11.5f * s);
    g.fonts.row = MakeSemibold(16 * s);
    g.fonts.sub2 = MakeRegular(13.5f * s);
    g.fonts.stepper = MakeSemibold(14 * s);
    g.fonts.note = MakeRegular(13 * s);
    g.fonts.msg = MakeRegular(13.5f * s);
}

void DestroyFonts() {
    Font** list[] = {
        &g.fonts.caption, &g.fonts.big, &g.fonts.sub, &g.fonts.btn,
        &g.fonts.footer, &g.fonts.section, &g.fonts.row, &g.fonts.sub2,
        &g.fonts.stepper, &g.fonts.note, &g.fonts.msg,
    };
    for (Font** f : list) {
        delete *f;
        *f = nullptr;
    }
}

float QueryScale(HWND hwnd) {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    UINT dpi = 96;
    if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        auto fn = reinterpret_cast<GetDpiForWindowFn>(
            reinterpret_cast<void*>(GetProcAddress(user32, "GetDpiForWindow")));
        if (fn) dpi = fn(hwnd);
    }
    if (dpi == 0) {
        HDC dc = GetDC(nullptr);
        if (dc) {
            dpi = static_cast<UINT>(GetDeviceCaps(dc, LOGPIXELSX));
            ReleaseDC(nullptr, dc);
        }
    }
    return static_cast<float>(dpi) / 96.0f;
}

Rect ScaleRect(const Rect& r, float s) {
    return Rect{r.x * s, r.y * s, r.w * s, r.h * s};
}

// LR_SHARED icons live for the process lifetime; never destroy them.
HICON LoadAppIcon(HINSTANCE instance, int cx, int cy) {
    return static_cast<HICON>(LoadImageW(instance,
                                         MAKEINTRESOURCEW(kIconResourceId),
                                         IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR | LR_SHARED));
}

RectF ToRectF(const Rect& r) {
    return RectF(r.x, r.y, r.w, r.h);
}

std::wstring FormatBytes(unsigned long long bytes) {
    return memtrim::FormatBytesWide(bytes);
}

std::wstring FormatGigabytes(unsigned long long bytes) {
    wchar_t buf[32];
    std::swprintf(buf, 32, L"%.1f GB", static_cast<double>(bytes) / 1073741824.0);
    return buf;
}

ULONGLONG FileTimeNow() {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    return (static_cast<ULONGLONG>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

ULONGLONG g_lastCleanFileTime = 0;

std::wstring RelativeSinceLastClean() {
    const ULONGLONG sec = (FileTimeNow() - g_lastCleanFileTime) / 10000000ULL;
    if (sec < 5) return L"just now";
    if (sec < 60) return std::to_wstring(sec) + L" s ago";
    if (sec < 3600) return std::to_wstring(sec / 60) + L" min ago";
    return std::to_wstring(sec / 3600) + L" h ago";
}

void SetNote(const std::wstring& text) {
    const double now = NowMs();
    g.note = text;
    g.noteStart = now;
    g.noteUntil = now + kNoteDurationMs;
    EnsureFrameTimer();
}

// ---------------------------------------------------------------- animation

// Exponential approach: frame-rate independent, no overshoot.
double Approach(double current, double target, double dt, double tau) {
    return current + (target - current) * (1.0 - std::exp(-dt / tau));
}

struct WindowPose {
    double scale = 1.0;
    double alpha = 1.0;
    float pivotX = 0.5f;  // fraction of window width the scale/translate is anchored to
    float pivotY = 0.5f;  // fraction of window height
    double shiftX = 0.0;  // device px applied to the pivot
    double shiftY = 0.0;  // device px applied to the pivot
};

// Device px from the window's bottom edge down to the top of the taskbar
// (0 when the taskbar is hidden/absent). Caps the collapse travel, not the fade.
double ComputeTaskbarDrop(HWND hwnd) {
    RECT wr{};
    if (!GetWindowRect(hwnd, &wr)) return 0.0;
    const HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!mon || !GetMonitorInfoW(mon, &mi)) return 0.0;
    LONG gap = mi.rcWork.bottom - wr.bottom;
    if (gap < 0) gap = 0;
    const LONG cap = static_cast<LONG>(150.0 * g.scale);
    if (gap > cap) gap = cap;
    return static_cast<double>(gap);
}

WindowPose EvalPose(double now, double deviceScale) {
    WindowPose pose;
    if (g.minimizing) {
        // Collapse toward the taskbar: pivot on the bottom-center edge.
        const double t = Clamp01((now - g.minStart) / kMinimizeMs);
        const double e = EaseInOutCubic(t);
        pose.pivotX = 0.5f;
        pose.pivotY = 1.0f;
        pose.scale = 1.0 - (1.0 - kCollapseScale) * e;
        pose.shiftX = 0.0;
        pose.shiftY = g.animDropDevice * e;
        pose.alpha = 1.0 - e;
    } else if (g.restoring) {
        // Expand back out from the taskbar: mirror of the minimize curve.
        const double t = Clamp01((now - g.restoreStart) / kRestoreMs);
        const double u = 1.0 - t;
        const double e = 1.0 - u * u * u; // easeOutCubic
        pose.pivotX = 0.5f;
        pose.pivotY = 1.0f;
        pose.scale = kCollapseScale + (1.0 - kCollapseScale) * e;
        pose.shiftX = 0.0;
        pose.shiftY = g.animDropDevice * (1.0 - e);
        pose.alpha = e;
    } else if (g.opening) {
        const double t = Clamp01((now - g.openStart) / kOpenMs);
        const double u = 1.0 - t;
        const double e = 1.0 - u * u * u; // easeOutCubic
        pose.pivotX = 0.5f;
        pose.pivotY = 0.5f;
        pose.scale = 0.94 + 0.06 * e;
        pose.shiftY = (1.0 - e) * 16.0 * deviceScale;
        pose.alpha = e;
    } else if (g.closing) {
        const double t = Clamp01((now - g.closeStart) / kCloseMs);
        const double e = t * t * t; // easeInCubic
        pose.pivotX = 0.5f;
        pose.pivotY = 0.5f;
        pose.scale = 1.0 - 0.035 * e;
        pose.shiftY = 8.0 * e * deviceScale;
        pose.alpha = 1.0 - e;
    }
    return pose;
}

bool NeedsFrame(double now) {
    if (g.opening || g.closing || g.minimizing || g.restoring) return true;
    if (std::fabs(g.displayLoad - static_cast<double>(g.stats.loadPercent)) > 0.05) return true;
    for (int i = 1; i < HotCount; ++i) {
        const double target = (g.hot == i) ? 1.0 : 0.0;
        if (std::fabs(g.hotAmt[i] - target) > 0.004) return true;
    }
    const double toggleTarget = g.autoClean ? 1.0 : 0.0;
    if (std::fabs(g.toggleAmt - toggleTarget) > 0.002) return true;
    const double noteTarget =
        (!g.note.empty() && now >= g.noteStart && now < g.noteUntil) ? 1.0 : 0.0;
    if (std::fabs(g.noteAlpha - noteTarget) > 0.01) return true;
    return false;
}

void EnsureFrameTimer() {
    if (g.frameTimerOn || !g.hwnd) return;
    // 1 ms scheduler resolution while animating: SetTimer(8) then lands at ~8-9 ms
    // instead of snapping to the default 15.6 ms tick.
    timeBeginPeriod(1);
    g.lastFrameMs = NowMs();
    SetTimer(g.hwnd, kFrameTimerId, kFrameIntervalMs, nullptr);
    g.frameTimerOn = true;
}

void StopFrameTimer() {
    if (!g.frameTimerOn) return;
    KillTimer(g.hwnd, kFrameTimerId);
    timeEndPeriod(1);
    g.frameTimerOn = false;
}

// Per-frame phase timings in microseconds (diagnostics only).
unsigned long long g_lastPaintUs = 0;
unsigned long long g_lastUpdateUs = 0;

inline unsigned long long NowUs() {
    static LARGE_INTEGER freq{};
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    const unsigned long long f = static_cast<unsigned long long>(freq.QuadPart);
    const unsigned long long q = static_cast<unsigned long long>(c.QuadPart);
    return (q / f) * 1000000ULL + ((q % f) * 1000000ULL) / f;
}

bool g_lastCacheRefreshed = false;
bool g_lastInMotion = false;
int g_lastPresentW = 0;
int g_lastPresentH = 0;

// ---------------------------------------------------------------- drawing

void RoundRectPath(GraphicsPath& path, const RectF& r, float radius) {
    path.Reset();
    const float d = radius * 2.0f;
    if (d <= 0.0f || d > r.Width || d > r.Height) {
        path.AddRectangle(r);
        return;
    }
    path.AddArc(r.X, r.Y, d, d, 180, 90);
    path.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    path.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    path.CloseFigure();
}

void FillRoundRect(Graphics& gfx, const RectF& r, float radius, const Color& color) {
    if (color.GetA() == 0) return;
    SolidBrush b(color);
    GraphicsPath p;
    RoundRectPath(p, r, radius);
    gfx.FillPath(&b, &p);
}

void StrokeRoundRect(Graphics& gfx, const RectF& r, float radius, const Color& color, float width) {
    Pen pen(color, width);
    GraphicsPath p;
    RoundRectPath(p, r, radius);
    gfx.DrawPath(&pen, &p);
}

void DrawTextIn(Graphics& gfx, const std::wstring& text, Font* font, const RectF& rc,
                const Color& color, int align = 0, int valign = 1) {
    SolidBrush brush(color);
    StringFormat sf;
    sf.SetAlignment(align == 0 ? StringAlignmentNear
                               : (align == 1 ? StringAlignmentCenter : StringAlignmentFar));
    sf.SetLineAlignment(valign == 0 ? StringAlignmentNear
                                    : (valign == 1 ? StringAlignmentCenter : StringAlignmentFar));
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    sf.SetTrimming(StringTrimmingEllipsisCharacter);
    gfx.DrawString(text.c_str(), static_cast<INT>(text.size()), font, rc, &sf, &brush);
}

float TextWidth(Graphics& gfx, Font* font, const std::wstring& text) {
    RectF rc;
    StringFormat sf;
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    gfx.MeasureString(text.c_str(), static_cast<INT>(text.size()), font,
                      PointF(0, 0), &sf, &rc);
    return rc.Width;
}

void DrawSpacedText(Graphics& gfx, const std::wstring& text, Font* font, float x, float y,
                    float spacing, const Color& color) {
    SolidBrush brush(color);
    StringFormat sf(StringFormat::GenericTypographic());
    sf.SetFormatFlags(sf.GetFormatFlags() | StringFormatFlagsMeasureTrailingSpaces);
    float cursor = x;
    for (const wchar_t ch : text) {
        wchar_t buf[2] = {ch, 0};
        RectF bounds;
        gfx.MeasureString(buf, 1, font, PointF(0, 0), &sf, &bounds);
        gfx.DrawString(buf, 1, font, PointF(cursor, y), &sf, &brush);
        cursor += bounds.Width + spacing;
    }
}

// 2x2 grid glyph.
void DrawGridIcon(Graphics& gfx, float x, float y, float size, const Color& color) {
    const float cell = size * 0.43f;
    const float gap = size - 2.0f * cell;
    const float rad = cell * 0.28f;
    SolidBrush b(color);
    for (int row = 0; row < 2; ++row) {
        for (int col = 0; col < 2; ++col) {
            const RectF cellRect{x + col * (cell + gap), y + row * (cell + gap), cell, cell};
            GraphicsPath p;
            RoundRectPath(p, cellRect, rad);
            gfx.FillPath(&b, &p);
        }
    }
}

// 4-point sparkle.
void DrawSparkle(Graphics& gfx, float cx, float cy, float radius, const Color& color) {
    PointF pts[8];
    const float inner = radius * 0.30f;
    for (int i = 0; i < 8; ++i) {
        const double angle = (-90.0 + i * 45.0) * 3.14159265358979 / 180.0;
        const float rad = (i % 2 == 0) ? radius : inner;
        pts[i] = PointF(cx + static_cast<float>(std::cos(angle)) * rad,
                        cy + static_cast<float>(std::sin(angle)) * rad);
    }
    SolidBrush b(color);
    gfx.FillPolygon(&b, pts, 8);
}

void DrawClockIcon(Graphics& gfx, float cx, float cy, float radius, const Color& color) {
    Pen pen(color, 1.5f);
    gfx.DrawEllipse(&pen, cx - radius, cy - radius, radius * 2.0f, radius * 2.0f);
    gfx.DrawLine(&pen, cx, cy, cx, cy - radius * 0.55f);
    gfx.DrawLine(&pen, cx, cy, cx + radius * 0.42f, cy + radius * 0.12f);
}

void DrawCloseGlyph(Graphics& gfx, float cx, float cy, float arm, const Color& color) {
    Pen pen(color, 1.6f);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    gfx.DrawLine(&pen, cx - arm, cy - arm, cx + arm, cy + arm);
    gfx.DrawLine(&pen, cx + arm, cy - arm, cx - arm, cy + arm);
}

void DrawMinimizeGlyph(Graphics& gfx, float cx, float cy, float arm, const Color& color) {
    Pen pen(color, 1.6f);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    gfx.DrawLine(&pen, cx - arm, cy, cx + arm, cy);
}

// ---------------------------------------------------------------- actions

void RefreshStats() {
    g.stats = memtrim::ReadMemoryStats();
    const std::vector<DWORD> pids =
        memtrim::FindProcessIdsByName(kRobloxNames, sizeof(kRobloxNames) / sizeof(kRobloxNames[0]));
    g.robloxCount = pids.size();
}

struct CleanOutcome {
    bool automatic = false;
    bool busy = false;
    memtrim::MemoryStats before{};
    memtrim::MemoryStats after{};
    memtrim::TrimResult ws{};
    long standbyStatus = 0;
    DWORD cacheErr = 0;
    ULONGLONG elapsedMs = 0;
};

// Runs the trim passes off the UI thread and posts the result back. Auto-clean
// only trims working sets (no standby purge / cache reset) so it stays gentle.
void StartClean(bool automatic) {
    if (g.cleaning.exchange(true)) {
        if (!automatic) SetNote(L"Clean already running");
        return;
    }
    const HWND hwnd = g.hwnd;
    DWORD skipPrev = 0;
    if (GetTickCount64() - g.lastForegroundChangeMs < kForegroundGraceMs) {
        skipPrev = g.prevForegroundPid;
    }
    std::thread([automatic, skipPrev, hwnd]() {
        CleanOutcome* out = new CleanOutcome();
        out->automatic = automatic;
        memtrim::TrimGate gate;
        if (!gate.Acquire(0)) {
            out->busy = true;
            if (!PostMessageW(hwnd, kMsgCleanDone, 0, reinterpret_cast<LPARAM>(out))) delete out;
            return;
        }
        const ULONGLONG t0 = GetTickCount64();
        out->before = memtrim::ReadMemoryStats();
        const DWORD skips[1] = {skipPrev};
        out->ws = memtrim::TrimWorkingSets(false, skipPrev ? skips : nullptr,
                                           skipPrev ? 1 : 0);
        out->standbyStatus = automatic ? 0 : memtrim::PurgeStandbyList();
        out->cacheErr = automatic ? 0 : memtrim::TrimSystemFileCache();
        out->after = memtrim::ReadMemoryStats();
        out->elapsedMs = GetTickCount64() - t0;
        gate.Release();
        if (!PostMessageW(hwnd, kMsgCleanDone, 0, reinterpret_cast<LPARAM>(out))) delete out;
    }).detach();
}

void ApplyCleanOutcome(CleanOutcome& out) {
    g.cleaning.store(false);
    if (out.busy) {
        SetNote(L"Another trim is already running");
        return;
    }
    g.lastFreed = (out.before.valid && out.after.valid &&
                   out.before.usedBytes > out.after.usedBytes)
                      ? out.before.usedBytes - out.after.usedBytes
                      : 0;
    g.everCleaned = true;
    g.lastCleanTick = GetTickCount64();
    g_lastCleanFileTime = FileTimeNow();
    g.lastCleanFull = out.ws.ok && out.standbyStatus == 0 && out.cacheErr == 0;

    std::wstring msg = out.automatic ? L"Auto-cleaned"
                                     : (g.lastCleanFull ? L"Cleaned" : L"Partial clean");
    if (g.lastFreed > 0) {
        msg += L" · freed " + FormatBytes(g.lastFreed);
    } else {
        msg += L" · no pages freed";
    }
    msg += L" · " + std::to_wstring(out.elapsedMs) + L" ms";
    if (!g.lastCleanFull && !out.automatic) msg += L" · run as admin";
    SetNote(msg);
    RefreshStats();
}

void DoTrimRoblox() {
    if (g.cleaning.load()) {
        SetNote(L"Clean already running");
        return;
    }
    memtrim::TrimGate gate;
    if (!gate.Acquire(0)) {
        SetNote(L"Another trim is already running");
        return;
    }
    const memtrim::TrimResult r = memtrim::TrimProcessesByName(
        kRobloxNames, sizeof(kRobloxNames) / sizeof(kRobloxNames[0]));
    gate.Release();
    if (r.enumerated == 0) {
        SetNote(L"No Roblox clients open");
    } else if (r.trimmed == r.enumerated) {
        SetNote(L"Trimmed " + std::to_wstring(r.trimmed) + (r.trimmed == 1 ? L" Roblox client" : L" Roblox clients"));
    } else {
        std::wstring note = L"Trimmed " + std::to_wstring(r.trimmed) + L" of " +
                            std::to_wstring(r.enumerated) + L" Roblox clients";
        if (r.denied > 0) note += L" · " + std::to_wstring(r.denied) + L" access denied";
        SetNote(note);
    }
    RefreshStats();
}

void RequestClose() {
    if (g.closing || g.minimizing) return;
    g.closing = true;
    g.opening = false;
    g.restoring = false;
    g.closeStart = NowMs();
    EnsureFrameTimer();
}

// Begin the collapse animation; SW_MINIMIZE is issued once it reaches alpha 0.
void StartMinimize() {
    if (g.minimizing || g.closing || g.restoring) return;
    g.minimizing = true;
    g.hot = HotNone;
    g.pressed = HotNone;
    g.minStart = NowMs();
    g.animDropDevice = ComputeTaskbarDrop(g.hwnd);
    EnsureFrameTimer();
}

constexpr wchar_t kRegKey[] = L"Software\\ramclean";

void SaveSettings() {
    const DWORD on = g.autoClean ? 1 : 0;
    const DWORD limit = static_cast<DWORD>(g.threshold);
    const DWORD version = kSettingsVersion;
    const LSTATUS r1 = RegSetKeyValueW(HKEY_CURRENT_USER, kRegKey, L"Version", REG_DWORD,
                                       &version, sizeof(version));
    const LSTATUS r2 = RegSetKeyValueW(HKEY_CURRENT_USER, kRegKey, L"AutoClean", REG_DWORD,
                                       &on, sizeof(on));
    const LSTATUS r3 = RegSetKeyValueW(HKEY_CURRENT_USER, kRegKey, L"Threshold", REG_DWORD,
                                       &limit, sizeof(limit));
    if (r1 != ERROR_SUCCESS || r2 != ERROR_SUCCESS || r3 != ERROR_SUCCESS) {
        SetNote(L"Could not save settings");
    }
}

void LoadSettings() {
    DWORD value = 0;
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, kRegKey, L"AutoClean", RRF_RT_REG_DWORD,
                     nullptr, &value, &size) == ERROR_SUCCESS) {
        g.autoClean = value != 0;
    }
    size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, kRegKey, L"Threshold", RRF_RT_REG_DWORD,
                     nullptr, &value, &size) == ERROR_SUCCESS &&
        value >= 50 && value <= 95) {
        g.threshold = static_cast<int>(value);
    }
    g.toggleAmt = g.autoClean ? 1.0 : 0.0;
}

void OnClick(int hot) {
    switch (hot) {
    case HotClose:
        RequestClose();
        break;
    case HotMin:
        // Collapse animation runs first; it ends in ShowWindow(SW_MINIMIZE).
        StartMinimize();
        break;
    case HotClean:
        StartClean(false);
        break;
    case HotRoblox:
        DoTrimRoblox();
        break;
    case HotMinus:
        g.threshold = (g.threshold > 50) ? g.threshold - 5 : 50;
        // Re-arm for the new threshold but keep the minimum-interval clock so a
        // stepper click at high load can't fire a clean on the very next tick.
        g.policy.Reset(GetTickCount64(), true);
        break;
    case HotPlus:
        g.threshold = (g.threshold < 95) ? g.threshold + 5 : 95;
        g.policy.Reset(GetTickCount64(), true);
        break;
    case HotToggle:
        g.autoClean = !g.autoClean;
        if (g.autoClean) g.policy.Reset(GetTickCount64(), true); // re-arm, 60 s minimum
        SetNote(g.autoClean ? L"Auto-clean on" : L"Auto-clean off");
        break;
    default:
        break;
    }
    if (hot == HotMinus || hot == HotPlus || hot == HotToggle) SaveSettings();
    EnsureFrameTimer();
}

// ---------------------------------------------------------------- painting

void PaintCard(Graphics& gfx, float s) {
    // Main card
    const RectF card = ToRectF(ScaleRect(Rect{22, 22, 716, 212}, s));
    FillRoundRect(gfx, card, 18 * s, kCard);
    StrokeRoundRect(gfx, card, 18 * s, kCardBorder, 1.0f);

    // Minimize button (top-right inside the card, left of close)
    const RectF minR = ToRectF(ScaleRect(kMinRect, s));
    const double minHover = g.hotAmt[HotMin];
    if (minHover > 0.01) {
        FillRoundRect(gfx, minR, 15 * s, WithAlpha(kHoverWell, minHover));
    }
    DrawMinimizeGlyph(gfx, minR.X + minR.Width / 2.0f, minR.Y + minR.Height / 2.0f, 5.0f * s,
                      MixColor(kMuted, kText, minHover));

    // Close button (top-right inside the card)
    const RectF close = ToRectF(ScaleRect(kCloseRect, s));
    const double closeHover = g.hotAmt[HotClose];
    if (closeHover > 0.01) {
        FillRoundRect(gfx, close, 15 * s, WithAlpha(kHoverWell, closeHover));
    }
    DrawCloseGlyph(gfx, close.X + close.Width / 2.0f, close.Y + close.Height / 2.0f, 5.0f * s,
                   MixColor(kMuted, kText, closeHover));

    // Caption
    DrawTextIn(gfx, L"Memory in use", g.fonts.caption,
               ToRectF(ScaleRect(Rect{48, 40, 300, 20}, s)), kMuted, 0, 1);

    // Big percentage (smoothed: counts up on open, glides after a clean)
    const double shownLoad = Clamp01(g.displayLoad / 100.0) * 100.0;
    wchar_t pct[16];
    std::swprintf(pct, 16, L"%ld%%", std::lround(shownLoad));
    DrawTextIn(gfx, pct, g.fonts.big, ToRectF(ScaleRect(Rect{46, 56, 320, 64}, s)), kText, 0, 0);

    // Sub line: used of total
    std::wstring sub;
    if (g.stats.valid) {
        sub = FormatGigabytes(g.stats.usedBytes) + L" of " + FormatGigabytes(g.stats.totalBytes);
    } else {
        sub = L"memory statistics unavailable";
    }
    DrawTextIn(gfx, sub, g.fonts.sub, ToRectF(ScaleRect(Rect{48, 114, 320, 22}, s)), kMuted, 0, 1);

    // Trim Roblox button
    {
        const RectF r = ToRectF(ScaleRect(kRobloxRect, s));
        const bool hover = (g.hot == HotRoblox);
        const bool press = (g.pressed == HotRoblox && hover);
        Color fill = MixColor(kBtnDark, kBtnDarkHover, g.hotAmt[HotRoblox]);
        if (press) fill = kBtnDarkPressed;
        FillRoundRect(gfx, r, r.Height / 2.0f, fill);
        StrokeRoundRect(gfx, r, r.Height / 2.0f, kBtnDarkBorder, 1.0f);

        const Color content = (g.robloxCount == 0) ? kBtnDarkTextDim : kBtnDarkText;
        const float iconSize = 12.5f * s;
        const float iconX = r.X + 18 * s;
        DrawGridIcon(gfx, iconX, r.Y + (r.Height - iconSize) / 2.0f, iconSize, content);
        DrawTextIn(gfx, L"Trim Roblox", g.fonts.btn,
                   RectF(iconX + iconSize + 8 * s, r.Y, r.Width - (iconSize + 26 * s), r.Height),
                   content, 0, 1);
    }

    // Clean memory button
    {
        const RectF r = ToRectF(ScaleRect(kCleanRect, s));
        const bool hover = (g.hot == HotClean);
        const bool press = (g.pressed == HotClean && hover);
        Color fill = MixColor(kWhite, kWhiteHover, g.hotAmt[HotClean]);
        if (press) fill = kWhitePressed;
        FillRoundRect(gfx, r, r.Height / 2.0f, fill);

        const float cy = r.Y + r.Height / 2.0f;
        DrawSparkle(gfx, r.X + 24 * s, cy + 0.5f * s, 6.8f * s, kInk);
        DrawSparkle(gfx, r.X + 31.5f * s, cy - 5.0f * s, 2.8f * s, kInk);
        DrawTextIn(gfx, L"Clean memory", g.fonts.btn,
                   RectF(r.X + 42 * s, r.Y, r.Width - 52 * s, r.Height), kInk, 0, 1);
    }

    // Progress bar (smoothed fill)
    {
        const RectF bar = ToRectF(ScaleRect(Rect{48, 150, 664, 8}, s));
        FillRoundRect(gfx, bar, 4 * s, kTrack);
        const float frac = g.stats.valid
                               ? static_cast<float>(shownLoad / 100.0)
                               : 0.0f;
        const float fillW = bar.Width * (frac < 0.012f ? 0.0f : (frac > 1.0f ? 1.0f : frac));
        if (fillW > 0.0f) {
            FillRoundRect(gfx, RectF(bar.X, bar.Y, fillW < 8 * s ? 8 * s : fillW, bar.Height),
                          4 * s, kFill);
        }
    }

    // Footer status items
    {
        const float cy = 193 * s;
        const float icon = 11.5f * s;
        const float textH = 20 * s;
        const float textTop = cy - textH / 2.0f;

        std::wstring robloxText;
        if (g.robloxCount == 0) {
            robloxText = L"No Roblox clients open";
        } else if (g.robloxCount == 1) {
            robloxText = L"1 Roblox client open";
        } else {
            robloxText = std::to_wstring(g.robloxCount) + L" Roblox clients open";
        }

        float x = 48 * s;
        DrawGridIcon(gfx, x, cy - icon / 2.0f, icon, kMuted);
        x += icon + 8 * s;
        DrawTextIn(gfx, robloxText, g.fonts.footer, RectF(x, textTop, 320 * s, textH), kMuted, 0, 1);
        x += TextWidth(gfx, g.fonts.footer, robloxText) + 22 * s;

        std::wstring cleanText;
        if (!g.everCleaned) {
            cleanText = L"Not cleaned since start";
        } else {
            cleanText = L"Cleaned " + RelativeSinceLastClean();
            if (g.lastFreed > 0) cleanText += L" · freed " + FormatBytes(g.lastFreed);
        }
        DrawClockIcon(gfx, x + icon / 2.0f, cy, icon * 0.46f, kMuted);
        x += icon + 8 * s;
        DrawTextIn(gfx, cleanText, g.fonts.footer, RectF(x, textTop, 480 * s, textH), kMuted, 0, 1);
    }
}

void PaintAutoSection(Graphics& gfx, float s) {
    // Section header, letter-spaced
    DrawSpacedText(gfx, L"AUTOMATIC CLEANING", g.fonts.section, 26 * s, 256 * s, 1.6f * s, kFaint);

    // Section card
    const RectF card = ToRectF(ScaleRect(Rect{22, 280, 716, 118}, s));
    FillRoundRect(gfx, card, 16 * s, kCard);
    StrokeRoundRect(gfx, card, 16 * s, kCardBorder, 1.0f);

    // Labels
    DrawTextIn(gfx, L"Clean automatically", g.fonts.row,
               ToRectF(ScaleRect(Rect{48, 298, 420, 22}, s)), kText, 0, 1);
    DrawTextIn(gfx, L"When memory use passes the threshold", g.fonts.sub2,
               ToRectF(ScaleRect(Rect{48, 322, 420, 20}, s)), kMuted, 0, 1);

    // Stepper control
    {
        const RectF r = ToRectF(ScaleRect(kStepperRect, s));
        FillRoundRect(gfx, r, r.Height / 2.0f, kBtnDark);
        StrokeRoundRect(gfx, r, r.Height / 2.0f, kBtnDarkBorder, 1.0f);

        const float cy = r.Y + r.Height / 2.0f;
        const float minusCx = r.X + 20 * s;
        const float plusCx = r.X + r.Width - 20 * s;

        if (g.hotAmt[HotMinus] > 0.01) {
            FillRoundRect(gfx, RectF(minusCx - 14 * s, cy - 14 * s, 28 * s, 28 * s), 14 * s,
                          WithAlpha(kHoverWell, g.hotAmt[HotMinus]));
        }
        if (g.hotAmt[HotPlus] > 0.01) {
            FillRoundRect(gfx, RectF(plusCx - 14 * s, cy - 14 * s, 28 * s, 28 * s), 14 * s,
                          WithAlpha(kHoverWell, g.hotAmt[HotPlus]));
        }

        Pen pen(kText, 1.8f * s);
        pen.SetStartCap(LineCapRound);
        pen.SetEndCap(LineCapRound);
        const float arm = 5 * s;
        gfx.DrawLine(&pen, minusCx - arm, cy, minusCx + arm, cy);
        gfx.DrawLine(&pen, plusCx - arm, cy, plusCx + arm, cy);
        gfx.DrawLine(&pen, plusCx, cy - arm, plusCx, cy + arm);

        const std::wstring value = std::to_wstring(g.threshold) + L"%";
        DrawTextIn(gfx, value, g.fonts.stepper,
                   RectF(minusCx + 14 * s, r.Y, (plusCx - 14 * s) - (minusCx + 14 * s), r.Height),
                   kText, 1, 1);
    }

    // Toggle switch (animated knob slide + track/knob color blend)
    {
        const RectF r = ToRectF(ScaleRect(Rect{664, 306, 48, 28}, s));
        const double e = Clamp01(g.toggleAmt);
        FillRoundRect(gfx, r, 14 * s, MixColor(kToggleOff, kToggleOn, e));
        const float margin = 4 * s;
        const float knob = r.Height - margin * 2.0f;
        const float knobX = r.X + margin + static_cast<float>((r.Width - margin * 2.0f - knob) * e);
        SolidBrush knobBrush(MixColor(kKnobOff, kKnobOn, e));
        gfx.FillEllipse(&knobBrush, knobX, r.Y + margin, knob, knob);
    }

    // Divider
    {
        Pen pen(kDivider, 1.0f);
        gfx.DrawLine(&pen, 48 * s, 356 * s, 712 * s, 356 * s);
    }

    // Row 2
    DrawTextIn(gfx, L"Runs once, then waits for memory to drop (or 10 min)", g.fonts.note,
               ToRectF(ScaleRect(Rect{48, 364, 470, 20}, s)), kFaint, 0, 1);
    DrawTextIn(gfx, g.autoClean ? L"Auto-clean on" : L"Auto-clean off", g.fonts.note,
               ToRectF(ScaleRect(Rect{540, 364, 172, 20}, s)), kMuted, 2, 1);
}

void PaintFooter(Graphics& gfx, float s) {
    const RectF left = ToRectF(ScaleRect(Rect{48, 424, 420, 20}, s));
    RectF right = ToRectF(ScaleRect(Rect{430, 424, 282, 20}, s));

    if (g.elevated) {
        DrawTextIn(gfx, L"Administrator — all trim passes available", g.fonts.note, left, kMuted, 0, 1);
    } else {
        DrawTextIn(gfx, L"Standard user — standby purge and file cache reset need admin",
                   g.fonts.note, left, kFaint, 0, 1);
    }

    if (!g.note.empty() && g.noteAlpha > 0.01) {
        right.Y += static_cast<float>((1.0 - g.noteAlpha) * 3.0 * s);
        DrawTextIn(gfx, g.note, g.fonts.msg, right, WithAlpha(kText, g.noteAlpha), 2, 1);
    }
}

// Paints the full UI (untranformed) into gfx.
void PaintContent(Graphics& gfx, int w, int h) {
    gfx.SetSmoothingMode(SmoothingModeAntiAlias);
    gfx.SetPixelOffsetMode(PixelOffsetModeHalf);
    gfx.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    gfx.SetCompositingQuality(CompositingQualityHighQuality);
    gfx.Clear(Color(0, 0, 0, 0));
    const float s = g.scale;
    // Window backdrop with rounded outer corners; corners stay alpha 0 so they pass clicks.
    FillRoundRect(gfx, RectF(0, 0, static_cast<float>(w), static_cast<float>(h)),
                  kWindowCornerLogical * s, kBg);
    PaintCard(gfx, s);
    PaintAutoSection(gfx, s);
    PaintFooter(gfx, s);
}

// Repaints the full-size UI into the CPU cache. Cost is a few ms; called
// once per state change (or on the first frame of a motion, never per tick).
void RefreshContentCache(int w, int h) {
    g.cache.resize(static_cast<size_t>(w) * h * 4);
    g.cacheW = w;
    g.cacheH = h;
    Bitmap wrapped(w, h, w * 4, PixelFormat32bppPARGB, g.cache.data());
    Graphics gfx(&wrapped);
    PaintContent(gfx, w, h);
    g.cacheValid = true;
}

// CPU bilinear resample of the premultiplied BGRA cache into the frame DIB,
// inverting the window pose:  out = P + shift + s * (p - P).
// ~1-2 ms for 760x468, versus ~20 ms for GDI+'s DrawImage through a transform.
void ResampleToFrame(const BYTE* src, int sw, int sh, BYTE* dst, int dw, int dh,
                     const WindowPose& pose) {
    const size_t bytes = static_cast<size_t>(sw) * sh * 4;
    if (pose.scale == 1.0 && pose.shiftX == 0.0 && pose.shiftY == 0.0) {
        std::memcpy(dst, src, bytes);
        return;
    }
    const float invS = 1.0f / static_cast<float>(pose.scale);
    const float px = static_cast<float>(sw) * pose.pivotX;
    const float py = static_cast<float>(sh) * pose.pivotY;
    const float shiftX = static_cast<float>(pose.shiftX);
    const float shiftY = static_cast<float>(pose.shiftY);

    // Horizontal taps, computed once per frame. Weights are 0..256; a pixel
    // outside the source contributes weight 0 (transparent).
    struct Tap {
        int a, b;
        int wa, wb;
    };
    std::vector<Tap> xt(static_cast<size_t>(dw));
    for (int x = 0; x < dw; ++x) {
        const float sx = px + (static_cast<float>(x) + 0.5f - px - shiftX) * invS - 0.5f;
        const int i0 = static_cast<int>(std::floor(sx));
        const float f = sx - static_cast<float>(i0);
        Tap t{0, 0, 0, 0};
        if (i0 >= 0 && i0 < sw) {
            t.a = i0;
            t.wa = static_cast<int>(std::lround((1.0f - f) * 256.0f));
        }
        if (i0 + 1 >= 0 && i0 + 1 < sw) {
            t.b = i0 + 1;
            t.wb = static_cast<int>(std::lround(f * 256.0f));
        }
        xt[static_cast<size_t>(x)] = t;
    }

    static const BYTE kZero[4] = {0, 0, 0, 0};
    const size_t srcStride = static_cast<size_t>(sw) * 4;
    const size_t dstStride = static_cast<size_t>(dw) * 4;
    for (int y = 0; y < dh; ++y) {
        const float sy = py + (static_cast<float>(y) + 0.5f - py - shiftY) * invS - 0.5f;
        const int j0 = static_cast<int>(std::floor(sy));
        const float f = sy - static_cast<float>(j0);
        const bool r0ok = (j0 >= 0 && j0 < sh);
        const bool r1ok = (j0 + 1 >= 0 && j0 + 1 < sh);
        const int wy0 = r0ok ? static_cast<int>(std::lround((1.0f - f) * 256.0f)) : 0;
        const int wy1 = r1ok ? static_cast<int>(std::lround(f * 256.0f)) : 0;
        const BYTE* row0 = r0ok ? src + static_cast<size_t>(j0) * srcStride : nullptr;
        const BYTE* row1 = r1ok ? src + static_cast<size_t>(j0 + 1) * srcStride : nullptr;
        BYTE* out = dst + static_cast<size_t>(y) * dstStride;
        if (wy0 == 0 && wy1 == 0) {
            std::memset(out, 0, dstStride);
            continue;
        }
        for (int x = 0; x < dw; ++x) {
            const Tap& t = xt[static_cast<size_t>(x)];
            BYTE* const o = out + static_cast<size_t>(x) * 4;
            if (t.wa == 0 && t.wb == 0) {
                *reinterpret_cast<DWORD*>(o) = 0;
                continue;
            }
            const BYTE* const p00 = (row0 && t.wa) ? row0 + static_cast<size_t>(t.a) * 4 : kZero;
            const BYTE* const p01 = (row1 && t.wa) ? row1 + static_cast<size_t>(t.a) * 4 : kZero;
            const BYTE* const p10 = (row0 && t.wb) ? row0 + static_cast<size_t>(t.b) * 4 : kZero;
            const BYTE* const p11 = (row1 && t.wb) ? row1 + static_cast<size_t>(t.b) * 4 : kZero;
            const int w00 = t.wa * wy0, w01 = t.wa * wy1;
            const int w10 = t.wb * wy0, w11 = t.wb * wy1;
            for (int c = 0; c < 4; ++c) {
                const int v = p00[c] * w00 + p01[c] * w01 + p10[c] * w10 + p11[c] * w11;
                o[c] = static_cast<BYTE>((v + 32768) >> 16);
            }
        }
    }
}

// Allocates the persistent 32bpp frame surface sized to the window (once).
bool EnsureFrameSurface(HDC screenDc, int w, int h) {
    if (g.frameDib && g.frameW == w && g.frameH == h) return true;
    if (g.frameDc) {
        if (g.frameOld) SelectObject(g.frameDc, g.frameOld);
        DeleteDC(g.frameDc);
        g.frameDc = nullptr;
        g.frameOld = nullptr;
    }
    if (g.frameDib) {
        DeleteObject(g.frameDib);
        g.frameDib = nullptr;
        g.frameBits = nullptr;
    }
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    g.frameDc = CreateCompatibleDC(screenDc);
    if (!g.frameDc) return false;
    g.frameDib = CreateDIBSection(screenDc, &bi, DIB_RGB_COLORS, &g.frameBits, nullptr, 0);
    if (!g.frameDib || !g.frameBits) {
        if (g.frameDib) DeleteObject(g.frameDib);
        g.frameDib = nullptr;
        g.frameBits = nullptr;
        return false;
    }
    g.frameOld = SelectObject(g.frameDc, g.frameDib);
    g.frameW = w;
    g.frameH = h;
    return true;
}

// Renders one frame into the 32bpp DIB and pushes it through UpdateLayeredWindow.
// While a window motion is playing, the cached content is rescaled instead of
// repainting text/shapes every tick.
void Present(HWND hwnd) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    const HDC screenDc = GetDC(nullptr);
    if (!screenDc) return;
    if (!EnsureFrameSurface(screenDc, w, h)) {
        ReleaseDC(nullptr, screenDc);
        return;
    }
    const HDC memDc = g.frameDc;
    void* const bits = g.frameBits;

    const ULONGLONG tPaint0 = NowUs();
    const double now = NowMs();
    const WindowPose pose = EvalPose(now, g.scale);
    const bool inMotion = g.minimizing || g.restoring || g.closing || g.opening;
    g_lastInMotion = inMotion;
    g_lastCacheRefreshed = false;
    g_lastPresentW = w;
    g_lastPresentH = h;

    if (inMotion) {
        // Fast path: CPU bilinear resample of the cached frame (no GDI+).
        if (!g.cacheValid || g.cacheW != w || g.cacheH != h) {
            g_lastCacheRefreshed = true;
            RefreshContentCache(w, h);
        }
        ResampleToFrame(g.cache.data(), g.cacheW, g.cacheH, static_cast<BYTE*>(bits), w, h,
                        pose);
    } else {
        // Idle path: full GDI+ paint so text stays crisp, then mirror the result
        // into the cache with a cheap copy so motion starts with zero stall.
        Bitmap wrapped(w, h, w * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(bits));
        Graphics gfx(&wrapped);
        PaintContent(gfx, w, h);
        g.cache.resize(static_cast<size_t>(w) * h * 4);
        std::memcpy(g.cache.data(), bits, g.cache.size());
        g.cacheW = w;
        g.cacheH = h;
        g.cacheValid = true;
    }

    const ULONGLONG tPaint1 = NowUs();
    g_lastPaintUs = tPaint1 - tPaint0;

    RECT wr{};
    GetWindowRect(hwnd, &wr);
    POINT dst{wr.left, wr.top};
    POINT src{0, 0};
    SIZE size{w, h};
    BLENDFUNCTION blend{};
    blend.BlendOp = AC_SRC_OVER;
    blend.BlendFlags = 0;
    blend.SourceConstantAlpha =
        static_cast<BYTE>(std::lround(Clamp01(pose.alpha) * 255.0));
    blend.AlphaFormat = AC_SRC_ALPHA;
    UpdateLayeredWindow(hwnd, screenDc, &dst, &size, memDc, &src, 0, &blend, ULW_ALPHA);
    g_lastUpdateUs = NowUs() - tPaint1;
    ReleaseDC(nullptr, screenDc);
}

// ---------------------------------------------------------------- input

int HitTest(const POINT& pt) {
    const float x = static_cast<float>(pt.x) / g.scale;
    const float y = static_cast<float>(pt.y) / g.scale;
    if (kCloseRect.contains(x, y)) return HotClose;
    if (kMinRect.contains(x, y)) return HotMin;
    if (kCleanRect.contains(x, y)) return HotClean;
    if (kRobloxRect.contains(x, y)) return HotRoblox;
    if (kMinusHit.contains(x, y)) return HotMinus;
    if (kPlusHit.contains(x, y)) return HotPlus;
    if (kToggleHit.contains(x, y)) return HotToggle;
    return HotNone;
}

void Tick() {
    RefreshStats();

    // Track foreground changes so trims can skip the just-left app too.
    DWORD fg = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &fg);
    if (fg != g.lastForegroundPid) {
        g.prevForegroundPid = g.lastForegroundPid;
        g.lastForegroundPid = fg;
        g.lastForegroundChangeMs = GetTickCount64();
    }

    if (g.autoClean && !g.cleaning.load() && g.stats.valid &&
        g.policy.ShouldFire(g.stats.loadPercent, static_cast<unsigned>(g.threshold), GetTickCount64())) {
        StartClean(true);
    }
    EnsureFrameTimer();
}

// Optional diagnostics: set RAMCLEAN_FRAMELOG=<file> to record per-frame
// timestamps (ms since start) and present cost (us) during window motion.
struct FrameLog {
    FILE* file = nullptr;
    ULONGLONG t0 = 0;
    bool checked = false;
    void Write(double now, ULONGLONG costUs) {
        if (!checked) {
            checked = true;
            wchar_t path[MAX_PATH]{};
            const DWORD n = GetEnvironmentVariableW(L"RAMCLEAN_FRAMELOG", path, MAX_PATH);
            if (n > 0 && n < MAX_PATH) _wfopen_s(&file, path, L"a");
            t0 = static_cast<ULONGLONG>(now);
        }
        if (!file) return;
        std::fprintf(file, "%llu %llu %llu %llu %d %d %d\n",
                     static_cast<ULONGLONG>(now) - t0, costUs, g_lastPaintUs,
                     g_lastUpdateUs, g_lastInMotion ? 1 : 0, g_lastCacheRefreshed ? 1 : 0,
                     g_lastPresentW);
        std::fflush(file);
    }
} g_frameLog;

void FrameTick() {
    if (!g.hwnd) return;
    // ShowWindow inside a tick pumps messages; never let timer messages re-enter Present.
    static bool inFrame = false;
    if (inFrame) return;
    inFrame = true;
    struct FrameGuard {
        bool& flag;
        ~FrameGuard() { flag = false; }
    } guard{inFrame};
    const double now = NowMs();
    double dt = (now - g.lastFrameMs) / 1000.0;
    g.lastFrameMs = now;
    dt = dt < 0.001 ? 0.001 : (dt > 0.05 ? 0.05 : dt);

    if (g.opening && now - g.openStart >= kOpenMs) g.opening = false;
    if (g.restoring && now - g.restoreStart >= kRestoreMs) g.restoring = false;
    if (g.closing) {
        const double closeT = Clamp01((now - g.closeStart) / kCloseMs);
        if (closeT >= 1.0) {
            DestroyWindow(g.hwnd);
            return;
        }
    }
    const bool minimizeDone = g.minimizing && now - g.minStart >= kMinimizeMs;

    // Micro-animations pause during window motion so the cached frame stays valid.
    const bool microPaused = g.minimizing || g.restoring || g.opening;
    if (!microPaused) {
    // Hover fades: faster in, slightly slower out.
    for (int i = 1; i < HotCount; ++i) {
        const double target = (g.hot == i) ? 1.0 : 0.0;
        g.hotAmt[i] = Approach(g.hotAmt[i], target, dt, target > g.hotAmt[i] ? 0.055 : 0.09);
        if (std::fabs(g.hotAmt[i] - target) < 0.004) g.hotAmt[i] = target;
    }

    // Toggle knob slide.
    const double toggleTarget = g.autoClean ? 1.0 : 0.0;
    g.toggleAmt = Approach(g.toggleAmt, toggleTarget, dt, 0.045);
    if (std::fabs(g.toggleAmt - toggleTarget) < 0.002) g.toggleAmt = toggleTarget;

    // Memory load count-up / glide.
    const double loadTarget = static_cast<double>(g.stats.loadPercent);
    g.displayLoad = Approach(g.displayLoad, loadTarget, dt, 0.13);
    if (std::fabs(g.displayLoad - loadTarget) < 0.05) g.displayLoad = loadTarget;

    // Status note fade in/out.
    const double noteTarget =
        (!g.note.empty() && now >= g.noteStart && now < g.noteUntil) ? 1.0 : 0.0;
    g.noteAlpha = Approach(g.noteAlpha, noteTarget, dt, noteTarget > g.noteAlpha ? 0.07 : 0.11);
    if (std::fabs(g.noteAlpha - noteTarget) < 0.01) g.noteAlpha = noteTarget;
    } // !microPaused

    LARGE_INTEGER q0, q1, qf;
    QueryPerformanceCounter(&q0);
    Present(g.hwnd);
    QueryPerformanceCounter(&q1);
    QueryPerformanceFrequency(&qf);
    const ULONGLONG costUs = static_cast<ULONGLONG>(
        (static_cast<double>(q1.QuadPart - q0.QuadPart) * 1e6) / static_cast<double>(qf.QuadPart));
    g_frameLog.Write(now, costUs);

    if (minimizeDone) {
        // Final frame above is fully transparent and shrunk at the taskbar edge,
        // so the real SW_MINIMIZE is invisible (DWM transitions are disabled for this window).
        g.minimizing = false;
        g.wasMinimized = true;
        ShowWindow(g.hwnd, SW_MINIMIZE);
        StopFrameTimer();
        return;
    }

    if (!NeedsFrame(now)) StopFrameTimer();
}

// ---------------------------------------------------------------- window

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        g.hwnd = hwnd;
        g.scale = QueryScale(hwnd);
        CreateFonts();
        g.elevated = memtrim::IsElevated();
        memtrim::EnablePrivileges();
        LoadSettings();
        RefreshStats();
        GetWindowThreadProcessId(GetForegroundWindow(), &g.lastForegroundPid);
        g.prevForegroundPid = g.lastForegroundPid;
        g.lastForegroundChangeMs = GetTickCount64();
        SetTimer(hwnd, kTimerId, 1000, nullptr);

        // Taskbar / alt-tab icon; DPI-aware sizes.
        const HINSTANCE inst = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE));
        const int bigCx = GetSystemMetrics(SM_CXICON);
        const int bigCy = GetSystemMetrics(SM_CYICON);
        const int smallCx = GetSystemMetrics(SM_CXSMICON);
        const int smallCy = GetSystemMetrics(SM_CYSMICON);
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(LoadAppIcon(inst, bigCx, bigCy)));
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(LoadAppIcon(inst, smallCx, smallCy)));

        // Win11 rounded corners; harmless no-op on older systems / layered windows.
        const DWORD pref = 2; // DWMWCP_ROUND
        DwmSetWindowAttribute(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &pref, sizeof(pref));
        // Suppress the shell's own minimize/restore transition so our collapse/expand
        // animation is the only motion the user sees.
        const BOOL noTransitions = TRUE;
        DwmSetWindowAttribute(hwnd, 3 /* DWMWA_TRANSITIONS_FORCEDISABLED */,
                              &noTransitions, sizeof(noTransitions));
        return 0;
    }
    case WM_TIMER:
        if (wParam == kTimerId) {
            Tick();
        } else if (wParam == kFrameTimerId) {
            FrameTick();
        }
        return 0;
    case kMsgCleanDone: {
        CleanOutcome* out = reinterpret_cast<CleanOutcome*>(lParam);
        if (out) {
            ApplyCleanOutcome(*out);
            delete out;
        }
        EnsureFrameTimer();
        return 0;
    }
    case WM_DPICHANGED: {
        // Per-monitor DPI changed: rescale fonts and snap to the suggested rect.
        const UINT newDpi = HIWORD(wParam);
        if (newDpi != 0) {
            g.scale = static_cast<float>(newDpi) / 96.0f;
            DestroyFonts();
            CreateFonts();
            g.cacheValid = false;
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested) {
                SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                             suggested->right - suggested->left,
                             suggested->bottom - suggested->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            EnsureFrameTimer();
        }
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        Present(hwnd);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED) {
            // Drop any held hover/press state and park the animation pump while hidden.
            g.hot = HotNone;
            g.pressed = HotNone;
            g.minimizing = false;
            StopFrameTimer();
        } else if (wParam == SIZE_RESTORED || wParam == SIZE_MAXIMIZED) {
            g.hot = HotNone;
            g.pressed = HotNone;
            if (g.wasMinimized) {
                // Restored from the taskbar: replay the collapse in reverse.
                g.wasMinimized = false;
                g.restoring = true;
                g.restoreStart = NowMs();
                g.animDropDevice = ComputeTaskbarDrop(hwnd);
                g.cacheValid = false; // refresh % / clock before expanding
            }
            EnsureFrameTimer();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_CLOSE:
        RequestClose();
        return 0;
    case WM_MOUSEMOVE: {
        const POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
        const int hot = (g.closing || g.minimizing || g.restoring) ? HotNone : HitTest(pt);
        if (hot != g.hot) {
            g.hot = hot;
            EnsureFrameTimer();
        }
        TRACKMOUSEEVENT tme{};
        tme.cbSize = sizeof(tme);
        tme.dwFlags = TME_LEAVE;
        tme.hwndTrack = hwnd;
        TrackMouseEvent(&tme);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (g.hot != HotNone) {
            g.hot = HotNone;
            EnsureFrameTimer();
        }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) {
            SetCursor(LoadCursorA(nullptr, g.hot != HotNone ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN: {
        if (g.closing || g.minimizing || g.restoring) return 0;
        const POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
        const int hot = HitTest(pt);
        if (hot != HotNone) {
            g.pressed = hot;
            g.hot = hot;
            SetCapture(hwnd);
            EnsureFrameTimer();
        } else {
            ReleaseCapture();
            SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        const int wasPressed = g.pressed;
        if (wasPressed != HotNone) {
            g.pressed = HotNone;
            ReleaseCapture();
            if (!g.closing && !g.minimizing && !g.restoring) {
                const POINT pt{static_cast<short>(LOWORD(lParam)), static_cast<short>(HIWORD(lParam))};
                const int hot = HitTest(pt);
                g.hot = hot;
                if (hot == wasPressed) OnClick(hot);
            }
            EnsureFrameTimer();
        }
        return 0;
    }
    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE) {
            RequestClose();
            return 0;
        }
        break;
    case WM_DESTROY:
        StopFrameTimer();
        KillTimer(hwnd, kTimerId);
        g.cache.clear();
        g.cacheW = 0;
        g.cacheH = 0;
        g.cacheValid = false;
        if (g.frameDc) {
            if (g.frameOld) SelectObject(g.frameDc, g.frameOld);
            DeleteDC(g.frameDc);
            g.frameDc = nullptr;
            g.frameOld = nullptr;
        }
        if (g.frameDib) {
            DeleteObject(g.frameDib);
            g.frameDib = nullptr;
            g.frameBits = nullptr;
        }
        g.hwnd = nullptr;
        DestroyFonts();
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void BeginOpen() {
    g.opening = true;
    g.closing = false;
    g.openStart = NowMs();
    g.displayLoad = 0.0; // percentage counts up and the bar fills as the window opens
    EnsureFrameTimer();
    FrameTick(); // push the first (transparent) frame so the layered window exists
}

} // namespace

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int) {
    using SetDpiContextFn = BOOL(WINAPI*)(HANDLE);
    if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
        auto fn = reinterpret_cast<SetDpiContextFn>(
            reinterpret_cast<void*>(GetProcAddress(user32, "SetProcessDpiAwarenessContext")));
        if (fn) {
            fn(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4))); // PER_MONITOR_AWARE_V2
        } else {
            SetProcessDPIAware();
        }
    }

    // Only one window: two copies would both auto-clean.
    CreateMutexW(nullptr, TRUE, L"Local\\RamCleanUI");
    if (GetLastError() == ERROR_ALREADY_EXISTS || GetLastError() == ERROR_ACCESS_DENIED) {
        if (HWND other = FindWindowW(L"RamCleanUIWindow", nullptr)) SetForegroundWindow(other);
        return 0;
    }

    GdiplusStartupInput gdipInput;
    ULONG_PTR gdipToken = 0;
    if (GdiplusStartup(&gdipToken, &gdipInput, nullptr) != Ok) return 1;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hIcon = LoadAppIcon(hInstance, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON));
    wc.hIconSm = LoadAppIcon(hInstance, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON));
    wc.hCursor = LoadCursorA(nullptr, IDC_ARROW);
    wc.lpszClassName = L"RamCleanUIWindow";
    RegisterClassExW(&wc);

    // Layered window: every frame is pushed with UpdateLayeredWindow (per-pixel alpha).
    // WS_MINIMIZEBOX keeps the taskbar button live so SW_MINIMIZE works and restores.
    HWND hwnd = CreateWindowExW(WS_EX_LAYERED, wc.lpszClassName, L"RAM Cleaner",
                                WS_POPUP | WS_MINIMIZEBOX,
                                0, 0, 100, 100, nullptr, nullptr, hInstance, nullptr);
    if (!hwnd) {
        GdiplusShutdown(gdipToken);
        return 1;
    }

    const float scale = g.scale;
    const int winW = static_cast<int>(kLogicalW * scale + 0.5f);
    const int winH = static_cast<int>(kLogicalH * scale + 0.5f);
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int x = work.left + ((work.right - work.left) - winW) / 2;
    const int y = work.top + ((work.bottom - work.top) - winH) / 2;
    SetWindowPos(hwnd, nullptr, x, y, winW, winH, SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    BeginOpen();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    GdiplusShutdown(gdipToken);
    return 0;
}
