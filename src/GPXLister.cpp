#include "TrackTiming.h"
#include <windows.h>
#include <windowsx.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <commdlg.h>
#include <string>
#include <vector>
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <iterator>
#include <iomanip>
#include <locale>
#include <memory>
#include <mutex> // Added for std::call_once (DPI Fix)
#include <sstream>
#include <shlwapi.h>

#define TILE_READY_MSG (WM_APP+1)
#define TIMER_IMPORT_WARNING 2
#define TIMER_DOWNLOAD 1 // Timer ID for download retries

// Context menu command identifiers. Each constant is commented for traceability.
#define ID_CTX_TOGGLE_TILES         40001 // Toggle tile rendering (keyboard: M)
#define ID_CTX_FIT_TO_WINDOW        40003 // Fit selected/all tracks to window (keyboard: F)
#define ID_CTX_TOGGLE_GRID          40004 // Toggle grid when tiles are disabled (keyboard: G)
#define ID_CTX_TOGGLE_ELEVATION     40005 // Toggle elevation profile (keyboard: E)
#define ID_CTX_TOGGLE_SLOPE_COLOUR  40006 // Toggle slope colouring on track (keyboard: S)
#define ID_CTX_TOGGLE_SPEED         40007 // Toggle speed profile (keyboard: V)
#define ID_CTX_SHOW_INFO            40008 // Show track summary dialog (keyboard: I)
#define ID_CTX_PRINTSCREEN          40009 // Copy current Lister view to clipboard (keyboard: Ctrl+C/Ctrl+Ins)
#define ID_CTX_ADD_TRACK_FILE       40010 // Append additional GPX/FIT/KML/KMZ files to this temporary view
#define ID_CTX_TOGGLE_3D            40011 // Toggle the preferred 3D renderer (keyboard: D)
// Measure-from-here feature requested, designed and developed by JOUBE (Total Commander forum).
#define ID_CTX_MEASURE_FROM_HERE    40012 // Set the measure point at the track point under the cursor (INI: showMeasureFromHereMenuOption)
#define ID_CTX_REMOVE_MEASURE       40013 // Remove the measure point
#define ID_CTX_MEASURE_SUMMARY      40014 // Track summary dialog from the measure point to the point under the cursor
#define ID_CTX_MAP_STYLE_BASE       40100 // First dynamic map style command identifier
#define GPXLISTER_QUERY_RENDER_MODE (WM_APP + 30) // Harness probe: 0=2D, 1=loading, 11/12=ready model
#define GPXLISTER_QUERY_SYNC_STATE  (WM_APP + 31) // Harness probe: selected/guide/hover state bits.

#define ID_MAX_CYCLING_SPEED        150.0 // km/h - used for speed profile scaling

static const double kElevationProfileSmoothingRadiusM = 125.0;

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")

#include "listplug.h"
#include "GPXParser.h"
#include "Mercator.h"
#include "TileCache.h"
#include "Ini.h"
#include "SlopeColouring.h"
#include "Terrain3D.h"

// DPI awareness constants fallbacks for older SDKs
#ifndef DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
#define DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 ((DPI_AWARENESS_CONTEXT)-4)
#endif

static HINSTANCE g_hInst = nullptr;

// --- DPI AWARENESS HELPERS ---

//mutex for one-time DPI awareness configuration
static std::once_flag g_dpiAwarenessOnce;

// Configure DPI awareness once per process. 
// Tries to force the process to be Per-Monitor Aware to avoid virtualization blur/scaling issues.
/* ======================================================================================
 * DPI AWARENESS STRATEGY
 * ======================================================================================
 * This function attempts to force the process into a "Per-Monitor" DPI awareness mode.
 * 
 * THE PROBLEM:
 * If the host application (Total Commander) is only "System Aware" (e.g. scaled to 120%),
 * but the monitor is at 175%, Windows will "virtualise" this plugin. It will report
 * fake coordinates (1.2x) and stretch the rendered bitmap, causing:
 * 1. Blurry graphics.
 * 2. "Drifting" mouse coordinates (physical vs logical mismatch).
 * 3. Incorrect window sizing (e.g. the Elevation Profile appearing too short).
 * 
 * THE SOLUTION:
 * I attempt to override the inherited DPI context using a hierarchy of APIs:
 * 1. SetProcessDpiAwareness (Windows 8.1+) -> Requests Per-Monitor (V1).
 * 2. SetProcessDpiAwarenessContext (Windows 10 v1607+) -> Requests Per-Monitor V2.
 * 3. SetProcessDPIAware (Vista/7) -> Legacy fallback to prevent complete scaling failure.
 * 
 * TECHNICAL NOTE:
 * I use LoadLibrary/GetProcAddress (Dynamic Linking) rather than static linking.
 * This ensures the plugin loads safely on Windows 7 without crashing due to missing
 * entry points in older system DLLs.
 * 
 * REASON:
 * These APIs reside in Shcore.dll (introduced in Windows 8.1) or newer User32 versions.
 * Windows 7 does not contain these libraries or export these functions.
 *
 * If I linked statically (calling the functions directly), the Windows Loader would
 * fail to load this plugin on Windows 7 with an "Entry Point Not Found" error,
 * causing a crash at startup before any code executes.
 *
 * This dynamic approach allows the plugin to:
 * 1. Be fully Per-Monitor V2 DPI aware on Windows 10/11.
 * 2. Run safely (graceful degradation) on Windows 7 without crashing.
 *
 * ======================================================================================
 */
static void ConfigureDpiAwarenessOnce() {
    std::call_once(g_dpiAwarenessOnce, []() 
        {
            HMODULE user32 = GetModuleHandleW(L"user32.dll");
            HMODULE shcore = LoadLibraryW(L"shcore.dll"); // Load dynamically

            // 1. Try SetProcessDpiAwareness (Win 8.1+) - Strongest override
            if (shcore) {
                using SetProcessDpiAwarenessFn = HRESULT(WINAPI*)(int);
                auto setAwareness = (SetProcessDpiAwarenessFn)GetProcAddress(shcore, "SetProcessDpiAwareness");
                if (setAwareness) {
                    // 2 == PROCESS_PER_MONITOR_DPI_AWARE
                    (void)setAwareness(2);
                }
                FreeLibrary(shcore);
            }

            // 2. Try SetProcessDpiAwarenessContext (Win 10 v1607+)
            if (user32) {
                using SetProcessDpiAwarenessContextFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
                auto setCtx = (SetProcessDpiAwarenessContextFn)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
                if (setCtx) {
                    if (setCtx(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
                        return;
                    }
                }

                // 3. Legacy Fallback
                using SetProcessDPIAwareFn = BOOL(WINAPI*)();
                auto setLegacy = (SetProcessDPIAwareFn)GetProcAddress(user32, "SetProcessDPIAware");
                if (setLegacy) {
                    (void)setLegacy();
                }
            }
        }
    );
}

// Helper to retrieve the REAL Monitor DPI (pierces virtualization).
// This ensures we get correct DPI (e.g. 168) even if the Window reports less due to host virtualization.
static UINT GetWindowDpiSafe(HWND hwnd) {
    // 1. Try GetDpiForMonitor (Win 8.1+) - Correct for virtualized processes
    HMODULE hShcore = GetModuleHandleW(L"shcore.dll");
    if (!hShcore) hShcore = LoadLibraryW(L"shcore.dll");

    if (hShcore) {
        typedef HRESULT(WINAPI* GetDpiForMonitorProc)(HMONITOR, int, UINT*, UINT*);
        auto getDpiMonitor = (GetDpiForMonitorProc)GetProcAddress(hShcore, "GetDpiForMonitor");

        if (getDpiMonitor) {
            HMONITOR hMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
            UINT dpiX = 0, dpiY = 0;
            // 0 = MDT_EFFECTIVE_DPI
            if (SUCCEEDED(getDpiMonitor(hMon, 0, &dpiX, &dpiY)) && dpiX > 0) {
                if (dpiX >= 48 && dpiX <= 480) return dpiX;
            }
        }
    }

    // 2. Try GetDpiForWindow (Win 10)
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
        auto getDpi = (GetDpiForWindowFn)GetProcAddress(user32, "GetDpiForWindow");
        if (getDpi) {
            UINT dpi = getDpi(hwnd);
            if (dpi >= 48 && dpi <= 480) return dpi;
        }
    }

    // 3. Fallback: System DPI
    HDC hdc = GetDC(hwnd);
    if (!hdc) return 96;
    int dpiX = GetDeviceCaps(hdc, LOGPIXELSX);
    ReleaseDC(hwnd, hdc);
    if (dpiX < 48 || dpiX > 480) return 96;
    return (UINT)dpiX;
}

// -------------------------------------

// Forward declarations for Sidebar support
static void UpdateSidebarContent(struct State& s);
static void OnSidebarSelChange(struct State& s);
static void Refresh3DView(struct State& s);
static void Update3DLayout(struct State& s);
static void Toggle3DView(struct State& s);

// Helper to format Unix timestamp into localized OS date and time string.
static std::wstring FormatTimestampLocal(double unixTime) {
    // Unix epoch is 1970. Dates before this are negative but valid in Win32.
    // We check for 0.0 which usually indicates missing data in this project.
    if (unixTime == 0.0) {
        return L"";
    }

    // Convert Unix seconds to FILETIME (100-nanosecond intervals since 1601-01-01).
    ULONGLONG ticks = (ULONGLONG)(unixTime * 10000000.0) + 116444736000000000ULL;
    FILETIME ft;
    ft.dwLowDateTime = (DWORD)(ticks & 0xFFFFFFFF);
    ft.dwHighDateTime = (DWORD)(ticks >> 32);

    SYSTEMTIME stUtc, stLocal;
    if (!FileTimeToSystemTime(&ft, &stUtc)) return L"";

    // Convert UTC from GPX to the user's local timezone.
    if (!SystemTimeToTzSpecificLocalTime(NULL, &stUtc, &stLocal)) return L"";

    wchar_t dateBuf[64], timeBuf[64];
    GetDateFormatW(LOCALE_USER_DEFAULT, DATE_SHORTDATE, &stLocal, NULL, dateBuf, 64);
    GetTimeFormatW(LOCALE_USER_DEFAULT, 0, &stLocal, NULL, timeBuf, 64);

    return std::wstring(dateBuf) + L" " + timeBuf;
}

// Formats a duration in seconds as HH:MM:SS.
static std::wstring FormatDurationHhMmSs(double seconds) {
    if (!(seconds > 0.0)) {
        return L"";
    }
        // Clamp extreme values to avoid formatting nonsense if a file contains invalid timestamps.
        if (seconds > (double)60 * 60 * 24 * 365 * 100) {
        seconds = (double)60 * 60 * 24 * 365 * 100;
    }
    
    const unsigned long long total = (unsigned long long)(seconds + 0.5);
    const unsigned long long hh = total / 3600ULL;
    const unsigned long long mm = (total % 3600ULL) / 60ULL;
    const unsigned long long ss = total % 60ULL;
    
    wchar_t buf[32];
    swprintf(buf, 32, L"%02llu:%02llu:%02llu", hh, mm, ss);
    return buf;
}

// High-contrast colour palette for multiple tracks. If there are more than colours, they repeat.
static D2D1_COLOR_F GetTrackColor(size_t index) {
    static const D2D1_COLOR_F palette[] = {
        {1.0f, 0.0f, 0.0f, 1.0f},   // Red
        {0.0f, 0.6f, 0.0f, 1.0f},   // Green
        {0.0f, 0.0f, 1.0f, 1.0f},   // Blue
        {1.0f, 0.6f, 0.0f, 1.0f},   // Orange
        {0.6f, 0.0f, 0.8f, 1.0f},   // Violet
        {0.0f, 0.8f, 0.8f, 1.0f},   // Cyan
        {0.0f, 1.0f, 0.0f, 1.0f},   // Neon Green
        {0.0f, 0.4f, 1.0f, 1.0f},   // Azure Blue
        {1.0f, 0.9f, 0.0f, 1.0f},   // Bright Yellow
        {1.0f, 0.0f, 1.0f, 1.0f},   // Fuchsia
        {0.0f, 1.0f, 0.5f, 1.0f},   // Spring Green
        {1.0f, 0.6f, 0.8f, 1.0f},   // Hot Pink
        {0.5f, 1.0f, 0.0f, 1.0f},   // Chartreuse
        {1.0f, 0.0f, 0.5f, 1.0f},   // Bright Magenta (rarely in maps)
        {0.0f, 0.9f, 0.9f, 1.0f},   // Electric Cyan
        {1.0f, 0.4f, 0.0f, 1.0f},   // Vivid Orange
        {0.6f, 0.2f, 1.0f, 1.0f},   // Deep Purple
        {0.9f, 0.9f, 0.9f, 1.0f},   // Pure White (High contrast on Satellite/Dark areas)
        {0.2f, 0.2f, 0.2f, 1.0f},   // Charcoal Black (High contrast on light City maps)
        {0.6f, 1.0f, 0.2f, 1.0f},   // Lime/Lemon
        {0.2f, 0.6f, 1.0f, 1.0f},   // Sky Blue
        {1.0f, 0.5f, 0.5f, 1.0f}    // Salmon/Coral
    };
    return palette[index % (sizeof(palette) / sizeof(palette[0]))];
}

static int HexDigitValue(wchar_t ch) {
    if (ch >= L'0' && ch <= L'9') return ch - L'0';
    if (ch >= L'a' && ch <= L'f') return 10 + (ch - L'a');
    if (ch >= L'A' && ch <= L'F') return 10 + (ch - L'A');
    return -1;
}

static bool ParseHexColour(const wchar_t* text, D2D1_COLOR_F& out, float alpha) {
    if (!text) return false;
    const wchar_t* p = text;
    while (*p == L' ' || *p == L'\t') p++;
    if (*p == L'#') p++;

    int v[6]{};
    for (int i = 0; i < 6; ++i) {
        v[i] = HexDigitValue(p[i]);
        if (v[i] < 0) return false;
    }

    const int r = (v[0] << 4) | v[1];
    const int g = (v[2] << 4) | v[3];
    const int b = (v[4] << 4) | v[5];
    out = D2D1::ColorF((float)r / 255.0f, (float)g / 255.0f, (float)b / 255.0f, alpha);
    return true;
}

// Haversine distance between two points (in metres)
static double GetDistance(const GpxPoint& p1, const GpxPoint& p2) {
    double dLat = (p2.lat - p1.lat) * PI / 180.0;
    double dLon = (p2.lon - p1.lon) * PI / 180.0;
    double a = sin(dLat / 2) * sin(dLat / 2) +
        cos(p1.lat * PI / 180.0) * cos(p2.lat * PI / 180.0) *
        sin(dLon / 2) * sin(dLon / 2);
    return 2.0 * atan2(sqrt(a), sqrt(1.0 - a)) * 6371000.0;
}

// Track metadata for stats
struct TrackStats {
    double distance = 0; // metres
    double ascent = 0;   // metres
    double descent = 0;  // metres
};

struct Track {
    std::wstring name;           // Track name extracted from the GPX file
    std::vector<GpxPoint> pts;
    std::vector<double> cumElapsed; // Valid intervals only, for constant-time hover measurements.
    std::vector<double> cumDist; // Cumulative distance at each point
    std::vector<double> speed; // Speed at each point in km/h
    TrackStats stats;
};

struct MapTypeDef {
    const wchar_t* id;
    const wchar_t* label;
};

static const MapTypeDef kMapTypes[] = {
    { L"standard", L"Standard" },
    { L"satellite", L"Satellite" },
    { L"topo", L"Topo" },
};

static std::wstring TrimLower(std::wstring s) {
    const size_t first = s.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos) return L"";
    const size_t last = s.find_last_not_of(L" \t\r\n");
    s = s.substr(first, last - first + 1);
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t ch) {
        return (wchar_t)towlower(ch);
    });
    return s;
}

static bool IsKnownMapType(const std::wstring& id) {
    for (const auto& type : kMapTypes) {
        if (id == type.id) return true;
    }
    return false;
}

static const wchar_t* MapTypeLabel(const std::wstring& id) {
    for (const auto& type : kMapTypes) {
        if (id == type.id) return type.label;
    }
    return id.c_str();
}

static const wchar_t* MapTypeEndpoint(const Options& opt, const std::wstring& id) {
    if (id == L"satellite") return opt.satelliteTileEndpoint;
    if (id == L"topo") return opt.topoTileEndpoint;
    return opt.standardTileEndpoint;
}

static std::wstring JoinMapTypeOrder(const std::vector<std::wstring>& order) {
    std::wstring text;
    for (size_t i = 0; i < order.size(); ++i) {
        if (i > 0) text += L",";
        text += order[i];
    }
    return text;
}


static std::vector<std::wstring> SplitMapTypeOrder(const wchar_t* text) {
    std::vector<std::wstring> parts;
    std::wstring raw = text ? text : L"";
    size_t start = 0;
    while (start <= raw.size()) {
        const size_t comma = raw.find(L',', start);
        const size_t len = (comma == std::wstring::npos) ? std::wstring::npos : comma - start;
        parts.push_back(TrimLower(raw.substr(start, len)));
        if (comma == std::wstring::npos) break;
        start = comma + 1;
    }
    return parts;
}

struct MapOrderValidation {
    std::vector<std::wstring> order;
    std::wstring warning;
};

static MapOrderValidation ValidateMapTypeOrder(const Options& opt) {
    static const std::vector<std::wstring> fallback = { L"standard", L"satellite", L"topo" };
    MapOrderValidation result;

    if (!opt.hasMapTypeOrder) {
        result.order = fallback;
        return result;
    }

    std::vector<std::wstring> unknown;
    bool repaired = false;
    for (const auto& token : SplitMapTypeOrder(opt.mapTypeOrder)) {
        if (token.empty()) {
            repaired = true;
            continue;
        }
        if (!IsKnownMapType(token)) {
            unknown.push_back(token);
            repaired = true;
            continue;
        }
        if (std::find(result.order.begin(), result.order.end(), token) != result.order.end()) {
            repaired = true;
            continue;
        }
        result.order.push_back(token);
    }

    if (result.order.empty()) {
        result.order = fallback;
        repaired = true;
        result.warning = L"GPXLister ignored invalid mapTypeOrder values in GPXLister.ini.\n\n"
                         L"Using fallback map order:\nstandard,satellite,topo";
    }

    if (result.order.size() == 1 && result.order[0] == L"standard") {
        result.order.push_back(L"satellite");
        repaired = true;
    }

    if (!result.order.empty() && unknown.size() > 0) {
        result.warning = L"GPXLister ignored unknown map type(s) in GPXLister.ini:\n";
        for (const auto& value : unknown) {
            result.warning += L"\n";
            result.warning += value;
        }
        result.warning += L"\n\nValid map types are:\nstandard, satellite, topo\n\n";
        result.warning += L"Repaired mapTypeOrder:\n" + JoinMapTypeOrder(result.order);
    }

    if (repaired) {
        const std::wstring repairedOrder = JoinMapTypeOrder(result.order);
        SaveOptionString(L"mapTypeOrder", repairedOrder.c_str());
    }

    return result;
}

struct State {
    HWND hwnd = nullptr, parent = nullptr;
    std::wstring loadError;
    HWND importWarning = nullptr;
    std::vector<Track> tracks;
    std::vector<GpxWaypoint> waypoints; //Container for waypoints
    double minLat = 0, maxLat = 0, minLon = 0, maxLon = 0;
    int zoom = 13;
    double cx = 0, cy = 0; // centre in pixel space at zoom
    bool panning = false; POINT panStart{}; double panCx = 0, panCy = 0;
    int wheelAccumulator = 0; // Accumulator for smooth/slower wheel zooming

    // Toggles
    bool tiles = true;
    bool showGridWhenNoTiles = true;
    bool showScale = true;
    bool showCoords = true;

    bool showElevationProfile = true; // toggle for elevation graph overlay
    bool showSpeedProfile = false; // Toggle for speed graph overlay
    bool showSlopeColouringOnTrack = false; // Progressive slope colouring for the map track polyline (opt-in).
    float trackLineWidth = 2.0f; // Stroke width for drawing the track polyline on the map.
    float profileHeight = 120.0f;
    double totalDist = 0, totalAsc = 0, totalDesc = 0; // overall stats
    double minE = 1e6, maxE = -1e6; // Cached elevation bounds

    struct Range {
        int track = -1, first = -1, last = -1;
        bool pending() const { return first >= 0 && last < 0; }
    } range;
    bool tcDark = false;
    bool darkMap = false;
    int hoverTrackIdx = -1; // Index of the track containing the hovered point
    int hoverPointIdx = -1; // Index of the point within that track
    int selectedPointTrackIdx = -1; // Last canonical point, retained only for cross-view hover handoff.
    int selectedPointIdx = -1;
    bool selectedPointGuideVisible = false; // Whether the handoff/selection indicator is currently visible.
    int measureTrackIdx = -1; // Track containing the measure point, -1 = none.
    int measurePointIdx = -1;
    bool draggingMeasure = false; // Green measure point line in the profile is being dragged.
    int renderedHighlightTrackIdx = -1; // Last marker index acknowledged by the 3D web renderer.
    int renderedHighlightPointIdx = -1;
    POINT mousePos = { 0, 0 }; // Persist mouse position for OnPaint (Physical Coords)

    // D2D/DWrite/WIC
    ID2D1Factory* d2d = nullptr;
    ID2D1HwndRenderTarget* rt = nullptr;
    ID2D1SolidColorBrush* brush = nullptr;
    ID2D1StrokeStyle* gridDash = nullptr;
    ID2D1StrokeStyle* trackStrokeStyle = nullptr; // # Round caps/joins for track rendering to avoid micro discontinuities
    IDWriteFactory* dwrite = nullptr;
    IDWriteTextFormat* tf = nullptr;
    IWICImagingFactory* wic = nullptr;

    TileCache* cache = nullptr;
    Options opt{};

    // Factor to scale UI elements and coordinates on High-DPI displays.
    float dpiScale = 1.0f;

    // Map style switching.
    std::vector<std::wstring> mapTypeOrder;
    int currentMapTypeIndex = 0;
    std::wstring mapConfigWarning;

    // Sidebar and Selection state
    HWND hwndList = nullptr;      // Handle of lateral listbox
    int selectedTrack = -1;       // -1 = All, 0..N = Index of selected track
    int sidebarWidth = 150;       // Current width of the sidebar
    bool resizingSidebar = false; // resize interaction state
    std::wstring fileDisplayName; // GPX file stem used as a fallback display name
    bool trackNamesIncludeFileStem = false; // True after an append operation disambiguates sidebar labels by source file.

    // The default renderer remains native 2D. WebView2 is created lazily after a 3D request.
    std::shared_ptr<Terrain3DView> terrain3d;
    bool terrain3dActive = false;
    bool terrain3dLoading = false;
    bool terrain3dFailure = false; // Retained for the harness probe after automatic 2D fallback.
    std::wstring terrain3dError;
};

static int MinSidebarWidthPx(const State& s) {
    return (std::max<int>)(50, (int)(90.0f * s.dpiScale + 0.5f));
}

static int MaxSidebarWidthPx(const State& s, int clientWidthPx) {
    return (std::max<int>)(MinSidebarWidthPx(s), clientWidthPx / 2);
}

static D2D1_COLOR_F SpeedProfileColor(const State& s, float alpha = 0.85f) {
    D2D1_COLOR_F colour = D2D1::ColorF(0.0f, 0.35f, 0.95f, alpha);
    ParseHexColour(s.opt.speedProfileColor, colour, alpha);
    return colour;
}

static const wchar_t* CurrentMapEndpoint(const State& s) {
    if (s.mapTypeOrder.empty()) return s.opt.standardTileEndpoint;
    const int index = std::clamp(s.currentMapTypeIndex, 0, (int)s.mapTypeOrder.size() - 1);
    return MapTypeEndpoint(s.opt, s.mapTypeOrder[(size_t)index]);
}

static void UpdateMapTheme(State& s) {
    switch (s.opt.colorTheme) {
    case 1: s.darkMap = false; break;
    case 2: s.darkMap = true; break;
    case 3: s.darkMap = s.tcDark; break;
    default:
        DWORD light = 1, bytes = sizeof(light);
        s.darkMap = RegGetValueW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &bytes) == ERROR_SUCCESS && !light;
    }
}

static void ApplyMapTypeIndex(State& s, int index) {
    if (s.mapTypeOrder.empty()) return;
    const int count = (int)s.mapTypeOrder.size();
    s.currentMapTypeIndex = ((index % count) + count) % count;

    if (s.cache) {
        s.cache->UpdateEndpoint(CurrentMapEndpoint(s));
        s.cache->Clear();
    }
    if (s.terrain3dActive) Refresh3DView(s);
    InvalidateRect(s.hwnd, NULL, FALSE);
}

struct TrackInfoSummary {
    double distanceM = 0.0;
    double minEleM = 0.0;
    double maxEleM = 0.0;
    double minSpeedKmh = 0.0;
    double maxSpeedKmh = 0.0;
    double avgSpeedKmh = 0.0;
    double minSlopePct = 0.0;
    double maxSlopePct = 0.0;
    double longestAscentM = 0.0;
    double longestDescentM = 0.0;
    double ascentM = 0.0;
    double descentM = 0.0;
    double startTimeUnix = 0.0;
    double endTimeUnix = 0.0;
    double elapsedSeconds = 0.0;
    TrackTiming timing;
    bool hasTimeGaps = false;
    size_t waypointCount = 0;
    size_t trackCount = 0;
    bool hasSpeed = false;
    bool hasSlope = false;
    
};

static bool IsProfileVisible(const State& s) {
    return s.showElevationProfile || s.showSpeedProfile;
}

static float ProfileReservedHeight(const State& s) {
    return IsProfileVisible(s) ? s.profileHeight : 0.0f;
}

static std::wstring GetPathStem(const wchar_t* path) {
    if (!path || !*path) return L"";
    std::wstring s(path);
    const size_t slash = s.find_last_of(L"\\/");
    if (slash != std::wstring::npos) s.erase(0, slash + 1);
    const size_t dot = s.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) s.erase(dot);
    return s;
}

static bool FileExists(const std::wstring& path) {
    DWORD attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static std::wstring ResolveFromCurrentDir(const std::wstring& configured) {
    wchar_t cwd[MAX_PATH]{};
    if (GetCurrentDirectoryW(MAX_PATH, cwd) <= 0) return L"";
    PathAppendW(cwd, configured.c_str());
    return FileExists(cwd) ? std::wstring(cwd) : L"";
}

static bool IsFitPath(const wchar_t* path) {
    if (!path) return false;
    const wchar_t* ext = PathFindExtensionW(path);
    return ext && _wcsicmp(ext, L".fit") == 0;
}

static bool IsKmlPath(const wchar_t* path) {
    if (!path) return false;
    const wchar_t* ext = PathFindExtensionW(path);
    return ext && (_wcsicmp(ext, L".kml") == 0 || _wcsicmp(ext, L".kmz") == 0);
}

static bool IsSupportedInputPath(const wchar_t* path) {
    if (!path) return false;
    const wchar_t* ext = PathFindExtensionW(path);
    if (!ext || *ext != L'.') return false;
    return _wcsicmp(ext, L".gpx") == 0 || _wcsicmp(ext, L".fit") == 0 ||
           _wcsicmp(ext, L".kml") == 0 || _wcsicmp(ext, L".kmz") == 0;
}

static std::wstring QuoteArg(const std::wstring& s) {
    std::wstring q = L"\"";
    for (wchar_t ch : s) {
        if (ch == L'"') q += L'\\';
        q += ch;
    }
    q += L"\"";
    return q;
}

static bool ReplaceAll(std::wstring& s, const wchar_t* from, const std::wstring& to) {
    bool changed = false;
    size_t pos = 0;
    const size_t fromLen = wcslen(from);
    while ((pos = s.find(from, pos)) != std::wstring::npos) {
        s.replace(pos, fromLen, to);
        pos += to.length();
        changed = true;
    }
    return changed;
}

static std::wstring GetPluginDir() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(g_hInst, path, MAX_PATH);
    PathRemoveFileSpecW(path);
    return path;
}

static std::wstring FindFitConverterInPath(const std::wstring& configured) {
    DWORD need = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    if (need == 0) return L"";

    std::wstring env(need, L'\0');
    DWORD got = GetEnvironmentVariableW(L"PATH", &env[0], need);
    if (got == 0 || got >= need) return L"";
    env.resize(got);

    size_t start = 0;
    while (start <= env.size()) {
        size_t end = env.find(L';', start);
        std::wstring dir = env.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start);
        if (!dir.empty() && !PathIsRelativeW(dir.c_str())) {
            wchar_t candidate[MAX_PATH]{};
            lstrcpynW(candidate, dir.c_str(), MAX_PATH);
            PathAppendW(candidate, configured.c_str());
            if (FileExists(candidate)) return candidate;
        }
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    return L"";
}

static std::wstring FindKmlConverterInPath(const std::wstring& configured) {
    DWORD need = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    if (need == 0) return L"";

    std::wstring env(need, L'\0');
    DWORD got = GetEnvironmentVariableW(L"PATH", &env[0], need);
    if (got == 0 || got >= need) return L"";
    env.resize(got);

    size_t start = 0;
    while (start <= env.size()) {
        size_t end = env.find(L';', start);
        std::wstring dir = env.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start);
        if (!dir.empty() && !PathIsRelativeW(dir.c_str())) {
            wchar_t candidate[MAX_PATH]{};
            lstrcpynW(candidate, dir.c_str(), MAX_PATH);
            PathAppendW(candidate, configured.c_str());
            if (FileExists(candidate)) return candidate;
        }
        if (end == std::wstring::npos) break;
        start = end + 1;
    }
    return L"";
}

static std::wstring ResolveFitConverterPath(const Options& opt) {
    std::wstring configured = opt.fitConverter;
    if (configured.empty()) configured = L"Fit2Gpx.exe";

    if (PathIsRelativeW(configured.c_str())) {
        wchar_t pluginPath[MAX_PATH]{};
        lstrcpynW(pluginPath, GetPluginDir().c_str(), MAX_PATH);
        PathAppendW(pluginPath, configured.c_str());
        if (FileExists(pluginPath)) return pluginPath;

        std::wstring cwdPath = ResolveFromCurrentDir(configured);
        if (!cwdPath.empty()) return cwdPath;

        return FindFitConverterInPath(configured);
    }
    return configured;
}

static std::wstring ResolveKmlConverterPath(const Options& opt) {
    std::wstring configured = opt.kmlConverter;
    if (configured.empty()) configured = L"kml2gpx.exe";

    if (PathIsRelativeW(configured.c_str())) {
        wchar_t pluginPath[MAX_PATH]{};
        lstrcpynW(pluginPath, GetPluginDir().c_str(), MAX_PATH);
        PathAppendW(pluginPath, configured.c_str());
        if (FileExists(pluginPath)) return pluginPath;

        std::wstring cwdPath = ResolveFromCurrentDir(configured);
        if (!cwdPath.empty()) return cwdPath;

        return FindKmlConverterInPath(configured);
    }
    return configured;
}

static std::wstring BuildTempGpxPath(const wchar_t* sourcePath, std::wstring& outTempDir) {
    wchar_t tempDir[MAX_PATH]{};
    DWORD len = GetTempPathW(MAX_PATH, tempDir);
    if (len == 0 || len >= MAX_PATH) {
        lstrcpynW(tempDir, L".\\", MAX_PATH);
    }

    std::wstring base = GetPathStem(sourcePath);
    if (base.empty()) base = L"track";
    if (base.length() > 80) base.resize(80);

    const DWORD pid = GetCurrentProcessId();
    GUID guid{};
    for (int i = 0; i < 100; ++i) {
        if (FAILED(CoCreateGuid(&guid))) break;

        wchar_t guidText[64]{};
        StringFromGUID2(guid, guidText, 64);
        wchar_t dirName[MAX_PATH]{};
        swprintf(dirName, MAX_PATH, L"gpxlister_%lu_%s", (unsigned long)pid, guidText);

        wchar_t dirPath[MAX_PATH]{};
        lstrcpynW(dirPath, tempDir, MAX_PATH);
        PathAppendW(dirPath, dirName);
        if (CreateDirectoryW(dirPath, nullptr)) {
            wchar_t fileName[MAX_PATH]{};
            swprintf(fileName, MAX_PATH, L"%s.gpx", base.c_str());
            wchar_t candidate[MAX_PATH]{};
            lstrcpynW(candidate, dirPath, MAX_PATH);
            PathAppendW(candidate, fileName);
            outTempDir = dirPath;
            return candidate;
        }
    }

    return L"";
}

static std::wstring BuildFitCommandLine(const std::wstring& converter, const wchar_t* fitPath, const std::wstring& outGpxPath, const Options& opt) {
    std::wstring tmpl = opt.fitArgs;
    if (tmpl.empty()) {
        return QuoteArg(converter) + L" " + QuoteArg(fitPath) + L" " + QuoteArg(outGpxPath);
    }

    bool hasTemplate = false;
    hasTemplate |= ReplaceAll(tmpl, L"{converter}", QuoteArg(converter));
    hasTemplate |= ReplaceAll(tmpl, L"{input}", QuoteArg(fitPath));
    hasTemplate |= ReplaceAll(tmpl, L"{output}", QuoteArg(outGpxPath));

    if (hasTemplate) {
        if (tmpl.find(converter) != std::wstring::npos || tmpl.find(L"{converter}") != std::wstring::npos) {
            return tmpl;
        }
        return QuoteArg(converter) + L" " + tmpl;
    }

    return QuoteArg(converter) + L" " + QuoteArg(fitPath) + L" " + QuoteArg(outGpxPath) + L" " + tmpl;
}

static void ShowFitError(HWND parent, const std::wstring& text) {
    MessageBoxW(parent, text.c_str(), L"GPXLister FIT conversion error", MB_OK | MB_ICONERROR);
}

static bool ConvertFitToGpx(HWND parent, const wchar_t* fitPath, const Options& opt, std::wstring& outGpxPath, std::wstring& outTempDir) {
    outGpxPath = BuildTempGpxPath(fitPath, outTempDir);
    if (outGpxPath.empty()) {
        ShowFitError(parent, L"Unable to create a temporary directory for FIT conversion.");
        return false;
    }

    std::wstring converter = ResolveFitConverterPath(opt);
    if (converter.empty() || !FileExists(converter)) {
        ShowFitError(parent, L"Unable to find FIT converter. Check fitConverter in GPXLister.ini.");
        DeleteFileW(outGpxPath.c_str());
        RemoveDirectoryW(outTempDir.c_str());
        outGpxPath.clear();
        outTempDir.clear();
        return false;
    }

    std::wstring cmd = BuildFitCommandLine(converter, fitPath, outGpxPath, opt);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};

    std::vector<wchar_t> cmdline(cmd.begin(), cmd.end());
    cmdline.push_back(L'\0');

    if (!CreateProcessW(converter.c_str(), cmdline.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        wchar_t msg[1024]{};
        swprintf(msg, 1024, L"Unable to start FIT converter:\n%s\n\nWin32 error: %lu", converter.c_str(), (unsigned long)GetLastError());
        ShowFitError(parent, msg);
        DeleteFileW(outGpxPath.c_str());
        RemoveDirectoryW(outTempDir.c_str());
        outGpxPath.clear();
        outTempDir.clear();
        return false;
    }

    DWORD waitMs = (DWORD)opt.fitTimeoutSec * 1000;
    DWORD wait = WaitForSingleObject(pi.hProcess, waitMs);
    if (wait == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        DeleteFileW(outGpxPath.c_str());
        RemoveDirectoryW(outTempDir.c_str());
        outGpxPath.clear();
        outTempDir.clear();
        ShowFitError(parent, L"FIT conversion timed out.");
        return false;
    }

    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (wait != WAIT_OBJECT_0 || exitCode != 0 || !FileExists(outGpxPath)) {
        wchar_t msg[1024]{};
        swprintf(msg, 1024, L"FIT conversion failed.\n\nConverter exit code: %lu", (unsigned long)exitCode);
        ShowFitError(parent, msg);
        DeleteFileW(outGpxPath.c_str());
        RemoveDirectoryW(outTempDir.c_str());
        outGpxPath.clear();
        outTempDir.clear();
        return false;
    }

    return true;
}

static std::wstring BuildKmlCommandLine(const std::wstring& converter, const wchar_t* kmlPath, const std::wstring& outGpxPath, const Options& opt) {
    std::wstring tmpl = opt.kmlArgs;
    if (tmpl.empty()) {
        return QuoteArg(converter) + L" " + QuoteArg(kmlPath) + L" " + QuoteArg(outGpxPath);
    }

    bool hasTemplate = false;
    hasTemplate |= ReplaceAll(tmpl, L"{converter}", QuoteArg(converter));
    hasTemplate |= ReplaceAll(tmpl, L"{input}", QuoteArg(kmlPath));
    hasTemplate |= ReplaceAll(tmpl, L"{output}", QuoteArg(outGpxPath));

    if (hasTemplate) {
        if (tmpl.find(converter) != std::wstring::npos || tmpl.find(L"{converter}") != std::wstring::npos) {
            return tmpl;
        }
        return QuoteArg(converter) + L" " + tmpl;
    }

    return QuoteArg(converter) + L" " + QuoteArg(kmlPath) + L" " + QuoteArg(outGpxPath) + L" " + tmpl;
}

static bool ConvertKmlToGpx(std::wstring& error, const wchar_t* kmlPath, const Options& opt, std::wstring& outGpxPath, std::wstring& outTempDir) {
    outGpxPath = BuildTempGpxPath(kmlPath, outTempDir);
    if (outGpxPath.empty()) {
        error = L"Unable to create a temporary directory for KML conversion.";
        return false;
    }

    std::wstring converter = ResolveKmlConverterPath(opt);
    if (converter.empty() || !FileExists(converter)) {
        error = L"Unable to find KML converter. Check kmlConverter in GPXLister.ini.";
        DeleteFileW(outGpxPath.c_str());
        RemoveDirectoryW(outTempDir.c_str());
        outGpxPath.clear();
        outTempDir.clear();
        return false;
    }

    std::wstring cmd = BuildKmlCommandLine(converter, kmlPath, outGpxPath, opt);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};

    std::vector<wchar_t> cmdline(cmd.begin(), cmd.end());
    cmdline.push_back(L'\0');

    if (!CreateProcessW(converter.c_str(), cmdline.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        wchar_t msg[1024]{};
        swprintf(msg, 1024, L"Unable to start KML converter:\n%s\n\nWin32 error: %lu", converter.c_str(), (unsigned long)GetLastError());
        error = msg;
        DeleteFileW(outGpxPath.c_str());
        RemoveDirectoryW(outTempDir.c_str());
        outGpxPath.clear();
        outTempDir.clear();
        return false;
    }

    DWORD waitMs = (DWORD)opt.kmlTimeoutSec * 1000;
    DWORD wait = WaitForSingleObject(pi.hProcess, waitMs);
    if (wait == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        DeleteFileW(outGpxPath.c_str());
        RemoveDirectoryW(outTempDir.c_str());
        outGpxPath.clear();
        outTempDir.clear();
        error = L"KML conversion timed out.";
        return false;
    }

    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (wait != WAIT_OBJECT_0 || exitCode != 0 || !FileExists(outGpxPath)) {
        wchar_t msg[1024]{};
        swprintf(msg, 1024, L"KML conversion failed.\n\nConverter exit code: %lu", (unsigned long)exitCode);
        error = msg;
        DeleteFileW(outGpxPath.c_str());
        RemoveDirectoryW(outTempDir.c_str());
        outGpxPath.clear();
        outTempDir.clear();
        return false;
    }

    return true;
}

struct TempGpxFile {
    std::wstring path;
    std::wstring dir;
    ~TempGpxFile() {
        if (!path.empty()) {
            DeleteFileW(path.c_str());
        }
        if (!dir.empty()) {
            RemoveDirectoryW(dir.c_str());
        }
    }
};

static std::wstring TrackDisplayName(const State& s, int index) {
    if (index >= 0 && index < (int)s.tracks.size()) {
        const auto& t = s.tracks[index];
        if (!t.name.empty()) return t.name;
        if (s.tracks.size() == 1 && !s.fileDisplayName.empty()) return s.fileDisplayName;
        return L"Track " + std::to_wstring(index + 1);
    }
    if (s.tracks.size() == 1) {
        return TrackDisplayName(s, 0);
    }
    return L"All tracks";
}

// forward declarations for summary dialog
static void BuildElevationMedian3(const Track& t, std::vector<double>& out);
static bool InterpolateElevationAtDistance(const std::vector<double>& cumDistM, const std::vector<double>& eleM, double targetDistM, double& outEleM);
static void BuildDistanceMovingAverage(const std::vector<double>& cumDistM, const std::vector<double>& in, double radiusM, std::vector<double>& out);

static double PercentileNearest(std::vector<double>& values, double percentile) {
    if (values.empty()) {
        return 0.0;
    }
    std::sort(values.begin(), values.end());
    if (percentile <= 0.0) {
        return values.front();
    }
    if (percentile >= 1.0) {
        return values.back();
    }
    const size_t idx = (size_t)((double)(values.size() - 1) * percentile);
    return values[idx];
}

static bool ComputeTrackInfoSummary(const State& s, TrackInfoSummary& out) {
    out = TrackInfoSummary{};
    out.waypointCount = s.waypoints.size();
    
    const bool allTracks = (s.selectedTrack < 0);
    if (!allTracks) {
        if (s.selectedTrack >= (int)s.tracks.size()) {
            return false;            
        }       
    }
    
    bool anyPoint = false;
    bool anySlope = false;
    

    std::vector<double> speedSamples;

    
    double minEle = 1e18;
    double maxEle = -1e18;
    
    double minSpeed = 1e18;
    double maxSpeed = -1e18;
    
    double minSlope = 1e18;
    double maxSlope = -1e18;
    std::vector<double> slopeSamples;
    
    double longestAsc = 0.0;
    double longestDesc = 0.0;
    
    double globalStart = 0.0;
    double globalEnd = 0.0;
    
    const size_t nTracks = s.tracks.size();
    for (size_t ti = 0; ti < nTracks; ++ti) {
        if (!allTracks && (int)ti != s.selectedTrack) {
            continue;
            
        }
        const Track & t = s.tracks[ti];
        out.trackCount++;
        
        if (t.pts.empty()) {
            continue;           
        }

        for (size_t i = 0; i < t.pts.size(); ++i) {
            const GpxPoint & p = t.pts[i];
            anyPoint = true;
            
            if (p.time > 0.0) {
                if (globalStart == 0.0 || p.time < globalStart) {
                    globalStart = p.time;
                    
                }
                 if (globalEnd == 0.0 || p.time > globalEnd) {
                    globalEnd = p.time;                    
                }
            }           
        }
        
        out.distanceM += t.stats.distance;
        out.ascentM += t.stats.ascent;
        out.descentM += t.stats.descent;
        
        for (size_t i = 0; i < t.speed.size(); ++i) {
            const double spd = t.speed[i];
            if (std::isfinite(spd) && spd > 0.0) {
                if (spd < minSpeed) minSpeed = spd;
                if (spd > maxSpeed) maxSpeed = spd;

                if (spd > 0.5 && spd <= ID_MAX_CYCLING_SPEED) {
                    speedSamples.push_back(spd);
                }
            }        
        }

        out.timing.beginSegment();
        for (size_t i = 1; i < t.pts.size(); ++i) {
            out.timing.add(t.pts[i-1].time, t.pts[i].time, t.cumDist[i] - t.cumDist[i-1], s.opt.timeGapThresholdSec);
        }

        std::vector<double> medianEle;
        BuildElevationMedian3(t, medianEle);
        if (medianEle.size() == t.pts.size() && t.pts.size() >= 2) {
            double curAscM = 0.0;
            double curDescM = 0.0;
            
            // Compute summary grade over a sustained distance window. Short point-to-point
            // GPX elevation samples are noisy enough to produce unrealistic "maximum slope"
            // values even on normal live Garmin recordings.
            const double kSlopeWindowM = 500.0;
            const double kMinRunSegmentM = 5.0;       // for ascent/descent run accumulation
            const double kSlopeEpsilonPct = 0.1;      // ignore near-flat noise
            const double kMaxPlausibleSlopePct = 60.0;

            std::vector<double> cumDistM;
            cumDistM.resize(t.pts.size());
            cumDistM[0] = 0.0;

            for (size_t i = 1; i < t.pts.size(); ++i) {
                const double d = GetDistance(t.pts[i - 1], t.pts[i]);
                cumDistM[i] = cumDistM[i - 1] + ((d > 0.0) ? d : 0.0);
            }

            std::vector<double> smoothEle;
            BuildDistanceMovingAverage(cumDistM, medianEle, kElevationProfileSmoothingRadiusM, smoothEle);

            for (double ele : smoothEle) {
                if (std::isfinite(ele)) {
                    if (ele < minEle) minEle = ele;
                    if (ele > maxEle) maxEle = ele;
                }
            }

            for (size_t i = 1; i < t.pts.size(); ++i) {
                const double segDistM = GetDistance(t.pts[i - 1], t.pts[i]);
                if (!(segDistM > 0.0)) {
                    continue;
                }

                const double currentDistM = cumDistM[i];
                const double startDistM = currentDistM - kSlopeWindowM;
                if (!(startDistM >= 0.0)) {
                    continue;
                }

                double startEleM = 0.0;
                if (!InterpolateElevationAtDistance(cumDistM, smoothEle, startDistM, startEleM) || !std::isfinite(smoothEle[i])) {
                    continue;
                }
                
                // some GPX files omit <ele>. My xparser defaults to 0 which creates huge negative grades.
                // Filter suspect windows when the track is clearly not a sea-level track.
                const bool trackNotSeaLevel = (maxEle > 50.0);
                const bool endpointEleIsZero = (t.pts[i].ele == 0.0) || (startEleM == 0.0);
                if (trackNotSeaLevel && endpointEleIsZero) {
                    continue;                    
                }

                const double winEleDiffM = smoothEle[i] - startEleM;
                const double slopePct = (winEleDiffM / kSlopeWindowM) * 100.0;
                if (!std::isfinite(slopePct) || std::abs(slopePct) > kMaxPlausibleSlopePct) {
                    continue;
                }

                slopeSamples.push_back(slopePct);

                // Use the window grade sign to stabilise ascent/descent runs too.
                if (segDistM >= kMinRunSegmentM) {
                    if (slopePct > kSlopeEpsilonPct) {
                        curAscM += segDistM;
                        if (curAscM > longestAsc) longestAsc = curAscM;
                        curDescM = 0.0;
                    }
                    else if (slopePct < -kSlopeEpsilonPct) {
                        curDescM += segDistM;
                        if (curDescM > longestDesc) longestDesc = curDescM;
                        curAscM = 0.0;
                    }
                    else {
                        curAscM = 0.0;
                        curDescM = 0.0;
                    }
                }
            }
        }       
    }
    
    if (!anyPoint || out.trackCount == 0) {
        return false;    
    }

    if (!slopeSamples.empty()) {
        anySlope = true;
        minSlope = PercentileNearest(slopeSamples, 0.02);
        maxSlope = PercentileNearest(slopeSamples, 0.98);
    }
    
    out.minEleM = (minEle < 1e17) ? minEle : 0.0;
    out.maxEleM = (maxEle > -1e17) ? maxEle : 0.0;
    out.startTimeUnix = globalStart;
    out.endTimeUnix = globalEnd;
    out.elapsedSeconds = out.timing.elapsed;
    out.hasTimeGaps = out.timing.skipped && out.elapsedSeconds > 0;
    
        if (out.elapsedSeconds > 0) {
            if (!speedSamples.empty()) {
                out.minSpeedKmh = PercentileNearest(speedSamples, 0.02);
                out.maxSpeedKmh = PercentileNearest(speedSamples, 0.985) * 1.25;
            }
            else {
                out.minSpeedKmh = (minSpeed < 1e17) ? minSpeed : 0.0;
                out.maxSpeedKmh = (maxSpeed > -1e17) ? maxSpeed : 0.0;
            }
            if (out.maxSpeedKmh > ID_MAX_CYCLING_SPEED) out.maxSpeedKmh = ID_MAX_CYCLING_SPEED;
            out.avgSpeedKmh = out.timing.timedDistance * 3.6 / out.elapsedSeconds;
            out.hasSpeed = true;
        }    
        if (anySlope) {
            out.minSlopePct = (minSlope < 1e17) ? minSlope : 0.0;
            out.maxSlopePct = (maxSlope > -1e17) ? maxSlope : 0.0;
            out.longestAscentM = longestAsc;
            out.longestDescentM = longestDesc;
            out.hasSlope = true;
        }    
        return true;
}

struct SummaryDialogModel {
    std::wstring title;
    std::wstring subtitle;
    std::wstring distance;
    std::wstring moving, movingAvg, stopped, longest;
    std::wstring elapsed;
    std::wstring avgSpeed;
    std::wstring maxSpeed;
    std::wstring elevation;
    std::wstring gainLoss;
    std::wstring slope;
    std::wstring tracks;
    std::wstring waypoints;
    std::wstring start;
    std::wstring end;
};

static int ScaleDialogValue(HWND hwnd, int value) {
    const UINT dpi = GetWindowDpiSafe(hwnd);
    return MulDiv(value, (int)dpi, 96);
}

static RECT ScaleDialogRect(HWND hwnd, int left, int top, int right, int bottom) {
    RECT rc = {
        ScaleDialogValue(hwnd, left),
        ScaleDialogValue(hwnd, top),
        ScaleDialogValue(hwnd, right),
        ScaleDialogValue(hwnd, bottom)
    };
    return rc;
}

static void DrawGdiText(HDC hdc, HFONT font, COLORREF color, const std::wstring& text, RECT rc, UINT flags) {
    HGDIOBJ oldFont = SelectObject(hdc, font);
    SetTextColor(hdc, color);
    SetBkMode(hdc, TRANSPARENT);
    DrawTextW(hdc, text.c_str(), (int)text.size(), &rc, flags);
    SelectObject(hdc, oldFont);
}

static void FillRoundRect(HDC hdc, const RECT& rc, COLORREF fill, COLORREF border) {
    HBRUSH brush = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ oldBrush = SelectObject(hdc, brush);
    HGDIOBJ oldPen = SelectObject(hdc, pen);
    const int radius = (std::max<int>)(6, (rc.bottom - rc.top) / 7);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, radius, radius);
    SelectObject(hdc, oldPen);
    SelectObject(hdc, oldBrush);
    DeleteObject(pen);
    DeleteObject(brush);
}

static void DrawSummaryStat(HDC hdc, HFONT labelFont, HFONT valueFont, const wchar_t* label, const std::wstring& value, RECT rc) {
    FillRoundRect(hdc, rc, RGB(255, 255, 255), RGB(226, 226, 222));
    const int pad = (std::max<int>)(8, (rc.right - rc.left) / 12);
    const int labelH = (rc.bottom - rc.top) / 3;
    RECT labelRc = { rc.left + pad, rc.top + labelH / 2, rc.right - pad, rc.top + labelH + labelH / 2 };
    RECT valueRc = { rc.left + pad, rc.top + labelH + labelH / 2, rc.right - pad, rc.bottom - labelH / 3 };
    DrawGdiText(hdc, labelFont, RGB(105, 101, 94), label, labelRc, DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
    DrawGdiText(hdc, valueFont, RGB(28, 28, 26), value, valueRc, DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
}

static void DrawSummarySection(HDC hdc, HFONT labelFont, HFONT valueFont, const wchar_t* title, const std::wstring& line1, const std::wstring& line2, RECT rc) {
    FillRoundRect(hdc, rc, RGB(252, 252, 249), RGB(226, 226, 222));
    const int pad = (std::max<int>)(10, (rc.right - rc.left) / 16);
    const int h = rc.bottom - rc.top;
    RECT titleRc = { rc.left + pad, rc.top + h / 10, rc.right - pad, rc.top + h / 3 };
    RECT line1Rc = { rc.left + pad, rc.top + h * 4 / 10, rc.right - pad, rc.top + h * 65 / 100 };
    RECT line2Rc = { rc.left + pad, rc.top + h * 7 / 10, rc.right - pad, rc.bottom - h / 10 };
    DrawGdiText(hdc, labelFont, RGB(105, 101, 94), title, titleRc, DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
    DrawGdiText(hdc, valueFont, RGB(28, 28, 26), line1, line1Rc, DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
    DrawGdiText(hdc, valueFont, RGB(28, 28, 26), line2, line2Rc, DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
}

static LRESULT CALLBACK SummaryDialogWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    SummaryDialogModel* model = reinterpret_cast<SummaryDialogModel*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
    case WM_NCCREATE: {
        CREATESTRUCTW* cs = (CREATESTRUCTW*)lParam;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return TRUE;
    }
    case WM_CREATE:
    {
        CreateWindowExW(0, L"BUTTON", L"OK", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
            ScaleDialogValue(hwnd, 616), ScaleDialogValue(hwnd, 504),
            ScaleDialogValue(hwnd, 88), ScaleDialogValue(hwnd, 30),
            hwnd, (HMENU)IDOK, g_hInst, nullptr);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == IDOK || LOWORD(wParam) == IDCANCEL) {
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE || wParam == VK_RETURN) {
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT client{};
        GetClientRect(hwnd, &client);

        HBRUSH bg = CreateSolidBrush(RGB(246, 245, 240));
        FillRect(hdc, &client, bg);
        DeleteObject(bg);

        HFONT titleFont = CreateFontW(-ScaleDialogValue(hwnd, 24), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        HFONT subtitleFont = CreateFontW(-ScaleDialogValue(hwnd, 13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        HFONT labelFont = CreateFontW(-ScaleDialogValue(hwnd, 12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        HFONT valueFont = CreateFontW(-ScaleDialogValue(hwnd, 18), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        HFONT smallValueFont = CreateFontW(-ScaleDialogValue(hwnd, 15), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");

        if (model) {
            RECT titleRc = ScaleDialogRect(hwnd, 28, 20, 690, 52);
            RECT subtitleRc = ScaleDialogRect(hwnd, 28, 53, 690, 74);
            DrawGdiText(hdc, titleFont, RGB(22, 22, 20), model->title, titleRc, DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);
            DrawGdiText(hdc, subtitleFont, RGB(105, 101, 94), model->subtitle, subtitleRc, DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_END_ELLIPSIS);

            DrawSummaryStat(hdc, labelFont, valueFont, L"Distance", model->distance, ScaleDialogRect(hwnd, 28, 90, 188, 154));
            DrawSummaryStat(hdc, labelFont, valueFont, L"Elapsed", model->elapsed, ScaleDialogRect(hwnd, 200, 90, 360, 154));
            DrawSummaryStat(hdc, labelFont, valueFont, L"Avg speed", model->avgSpeed, ScaleDialogRect(hwnd, 372, 90, 532, 154));
            DrawSummaryStat(hdc, labelFont, valueFont, L"Max speed", model->maxSpeed, ScaleDialogRect(hwnd, 544, 90, 704, 154));

            DrawSummarySection(hdc, labelFont, smallValueFont, L"Elevation", model->elevation, model->gainLoss, ScaleDialogRect(hwnd, 28, 174, 354, 264));
            DrawSummarySection(hdc, labelFont, smallValueFont, L"Sustained slope", model->slope, L"500 m robust range", ScaleDialogRect(hwnd, 378, 174, 704, 264));
            DrawSummarySection(hdc, labelFont, smallValueFont, L"Contents", model->tracks, model->waypoints, ScaleDialogRect(hwnd, 28, 284, 354, 374));
            DrawSummarySection(hdc, labelFont, smallValueFont, L"Time", model->start, model->end, ScaleDialogRect(hwnd, 378, 284, 704, 374));
            DrawSummarySection(hdc, labelFont, smallValueFont, L"Moving", model->moving, model->movingAvg, ScaleDialogRect(hwnd, 28, 394, 354, 484));
            DrawSummarySection(hdc, labelFont, smallValueFont, L"Stops", model->stopped, model->longest, ScaleDialogRect(hwnd, 378, 394, 704, 484));
        }

        DeleteObject(smallValueFont);
        DeleteObject(valueFont);
        DeleteObject(labelFont);
        DeleteObject(subtitleFont);
        DeleteObject(titleFont);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static bool ShowSummaryDialogWindow(HWND owner, SummaryDialogModel& model) {
    const wchar_t* className = L"GPXListerSummaryDialog";
    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = SummaryDialogWndProc;
        wc.hInstance = g_hInst;
        wc.lpszClassName = className;
        wc.hCursor = LoadCursor(NULL, IDC_ARROW);
        wc.hbrBackground = nullptr;
        if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return false;
        }
        registered = true;
    }

    RECT ownerRc{};
    GetWindowRect(owner, &ownerRc);
    const UINT ownerDpi = GetWindowDpiSafe(owner);
    const int width = MulDiv(735, (int)ownerDpi, 96);
    const int height = MulDiv(581, (int)ownerDpi, 96);
    const int x = ownerRc.left + ((ownerRc.right - ownerRc.left) - width) / 2;
    const int y = ownerRc.top + ((ownerRc.bottom - ownerRc.top) - height) / 2;

    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, className, L"Track summary",
        WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, width, height, owner, nullptr, g_hInst, &model);
    if (!hwnd) {
        return false;
    }

    EnableWindow(owner, FALSE);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG msg{};
    while (IsWindow(hwnd) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
    return true;
}

// Use the full smoothed profile at both ends so adjacent sections add up (JOUBE, #3).
static void ComputeGainLoss(const Track& t, size_t first, size_t last, TrackStats& stats) {
    std::vector<double> median, smooth;
    BuildElevationMedian3(t, median);
    BuildDistanceMovingAverage(t.cumDist, median, kElevationProfileSmoothingRadiusM, smooth);
    if (smooth.size() != t.pts.size()) return;
    for (size_t i = first + 1; i <= last; ++i) {
        const double delta = smooth[i] - smooth[i-1];
        if (delta > 0) stats.ascent += delta;
        else if (delta < 0) stats.descent -= delta;
    }
}

static void ShowTrackInfoDialog(State & s) {
    State slice;
    const bool range = s.range.last >= 0;
    if (range) {
        const auto& track = s.tracks[s.range.track];
        const size_t first = s.range.first, last = s.range.last;
        slice.opt = s.opt;
        slice.tracks.emplace_back();
        auto& section = slice.tracks.back();
        section.pts.assign(track.pts.begin() + first, track.pts.begin() + last + 1);
        section.speed.assign(track.speed.begin() + first, track.speed.begin() + last + 1);
        section.speed.front() = 0;
        for (size_t i = first; i <= last; ++i)
            section.cumDist.push_back(track.cumDist[i] - track.cumDist[first]);
        section.stats.distance = section.cumDist.back();
        ComputeGainLoss(track, first, last, section.stats);
    }
    TrackInfoSummary sum;
    if (!ComputeTrackInfoSummary(range ? slice : s, sum)) {
        MessageBoxW(s.hwnd, L"No track data available.", L"Track summary", MB_OK | MB_ICONINFORMATION);
        return;        
    }
    
    const bool allTracks = (s.selectedTrack < 0);
    std::wstring selectionName = TrackDisplayName(s, range ? s.range.track : s.selectedTrack);
    std::wstring title = L"Track summary";
    if (!selectionName.empty()) {
        title += L" - " + selectionName;
    }
    
    const double distKm = sum.distanceM / 1000.0;
    const std::wstring startStr = FormatTimestampLocal(sum.startTimeUnix);
    const std::wstring endStr = FormatTimestampLocal(sum.endTimeUnix);
    const std::wstring durStr = (sum.elapsedSeconds > 0.0)
        ? FormatDurationHhMmSs(sum.elapsedSeconds)
        : L"";
    
    wchar_t line0[128];
    if (allTracks) {
        if (s.tracks.size() == 1) {
            swprintf(line0, 128, L"Single track");
        }
        else {
            swprintf(line0, 128, L"All tracks (%zu)", sum.trackCount);
        }
    }
    else {
        swprintf(line0, 128, L"Selected track");
    }
    
    wchar_t line1[128];
    swprintf(line1, 128, L"%.2f km", distKm);
    
    wchar_t line2[128];
    swprintf(line2, 128, L"Min %.0f m   Max %.0f m", sum.minEleM, sum.maxEleM);
    
    wchar_t avgSpeedLine[64];
    wchar_t maxSpeedLine[64];
    if (sum.hasSpeed) {
        swprintf(avgSpeedLine, 64, L"%.1f km/h", sum.avgSpeedKmh);
        swprintf(maxSpeedLine, 64, L"%.1f km/h", sum.maxSpeedKmh);
    }
    else {
        swprintf(avgSpeedLine, 64, L"N/A");
        swprintf(maxSpeedLine, 64, L"N/A");
    }
    wchar_t line5[128];
    swprintf(line5, 128, L"Waypoints: %zu", sum.waypointCount);
    
    wchar_t line6[192];
    if (sum.hasSlope) {
        swprintf(line6, 192, L"Down %.1f%%   Up %.1f%%", sum.minSlopePct, sum.maxSlopePct);
    }
    else {
        swprintf(line6, 192, L"N/A");
    }
    
    wchar_t line7[128];
    swprintf(line7, 128, L"Gain +%.0f m   Loss -%.0f m", sum.ascentM, sum.descentM);
    
    wchar_t trackLine[128];
    swprintf(trackLine, 128, L"Tracks: %zu", sum.trackCount);

    SummaryDialogModel model;
    model.title = selectionName.empty() ? L"Track summary" : selectionName;
    if (range) swprintf(line0, 128, L"Selected points %d to %d", s.range.first + 1, s.range.last + 1);
    auto duration = [&](double sec) -> std::wstring {
        if (!sum.elapsedSeconds) return L"N/A";
        return sec > 0 ? FormatDurationHhMmSs(sec) : L"00:00:00";
    };
    model.moving = L"Time: " + duration(sum.timing.moving);
    model.stopped = L"Total: " + duration(sum.timing.stopped);
    model.longest = L"Longest: " + duration(sum.timing.longest);
    model.movingAvg = L"Average: N/A";
    if (sum.timing.moving > 0) {
        wchar_t avg[64];
        swprintf(avg, 64, L"Average: %.1f km/h", 3.6 * sum.timing.movingDistance / sum.timing.moving);
        model.movingAvg = avg;
    }
    model.subtitle = sum.hasTimeGaps ? (std::wstring(line0) + L" - stitched timing") : line0;
    model.distance = line1;
    model.elapsed = durStr.empty() ? L"N/A" : durStr;
    model.avgSpeed = avgSpeedLine;
    model.maxSpeed = maxSpeedLine;
    model.elevation = line2;
    model.gainLoss = line7;
    model.slope = line6;
    model.tracks = trackLine;
    model.waypoints = range ? L"Points: " + std::to_wstring(s.range.last - s.range.first + 1) : std::wstring(line5);
    model.start = startStr.empty() ? L"Start: N/A" : (L"Start: " + startStr);
    if (sum.hasTimeGaps) {
        model.end = L"Filtered intervals (gap > " + std::to_wstring(s.opt.timeGapThresholdSec) + L" s)";
    }
    else {
        model.end = endStr.empty() ? L"End: N/A" : (L"End: " + endStr);
    }

    if (!ShowSummaryDialogWindow(s.hwnd, model)) {
        std::wstring text = model.title + L"\r\n\r\n" + model.distance + L"\r\n" + model.elapsed + L"\r\n" +
            model.avgSpeed + L"\r\n" + model.maxSpeed + L"\r\n" + model.elevation + L"\r\n" +
            model.gainLoss + L"\r\n" + model.slope + L"\r\nMoving: " + model.moving + L" " + model.movingAvg +
            L"\r\nStops: " + model.stopped + L" " + model.longest;
        MessageBoxW(s.hwnd, text.c_str(), title.c_str(), MB_OK | MB_ICONINFORMATION);
    }
}

static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);

// Conservative elevation smoothing for ascent/descent.
// Purpose: avoid bias from a per-sample elevation threshold on quantised elevation data.
// Method: apply a median-of-3 filter to elevation samples, then sum all positive/negative deltas.
static double MedianOf3(double a, double b, double c) {
    if (a > b) {
        std::swap(a, b);
    }
    if (b > c) {
        std::swap(b, c);
    }
    if (a > b) {
        std::swap(a, b);
    }
    return b;
}

static bool InterpolateElevationAtDistance(const std::vector<double>& cumDistM, const std::vector<double>& eleM, double targetDistM, double& outEleM) {
    if (cumDistM.empty() || cumDistM.size() != eleM.size()) {
        return false;
    }
    if (targetDistM <= cumDistM.front()) {
        outEleM = eleM.front();
        return std::isfinite(outEleM);
    }
    if (targetDistM >= cumDistM.back()) {
        outEleM = eleM.back();
        return std::isfinite(outEleM);
    }

    auto it = std::lower_bound(cumDistM.begin(), cumDistM.end(), targetDistM);
    if (it == cumDistM.end()) {
        return false;
    }
    const size_t hi = (size_t)(it - cumDistM.begin());
    if (hi == 0) {
        outEleM = eleM[0];
        return std::isfinite(outEleM);
    }

    const size_t lo = hi - 1;
    const double d0 = cumDistM[lo];
    const double d1 = cumDistM[hi];
    const double e0 = eleM[lo];
    const double e1 = eleM[hi];
    if (!std::isfinite(d0) || !std::isfinite(d1) || !std::isfinite(e0) || !std::isfinite(e1) || !(d1 > d0)) {
        return false;
    }

    const double t = (targetDistM - d0) / (d1 - d0);
    outEleM = e0 + (e1 - e0) * t;
    return std::isfinite(outEleM);
}

static void BuildElevationMedian3(const Track& t, std::vector<double>& out) {
    out.clear();
    out.reserve(t.pts.size());

    if (t.pts.empty()) {
        return;
    }
    const size_t n = t.pts.size();
    for (size_t i = 0; i < n; ++i) {
        const double prev = (i > 0) ? t.pts[i - 1].ele : t.pts[i].ele;
        const double curr = t.pts[i].ele;
        const double next = (i + 1 < n) ? t.pts[i + 1].ele : t.pts[i].ele;
        out.push_back(MedianOf3(prev, curr, next));

    }
}

static void BuildMedian3Series(const std::vector<double>& in, std::vector<double>& out) {
    out.clear();
    out.reserve(in.size());

    if (in.empty()) {
        return;
    }
    const size_t n = in.size();
    for (size_t i = 0; i < n; ++i) {
        const double prev = (i > 0) ? in[i - 1] : in[i];
        const double curr = in[i];
        const double next = (i + 1 < n) ? in[i + 1] : in[i];
        out.push_back(MedianOf3(prev, curr, next));
    }
}

static void BuildDistanceMovingAverage(const std::vector<double>& cumDistM, const std::vector<double>& in, double radiusM, std::vector<double>& out) {
    out.clear();
    out.resize(in.size(), 0.0);

    if (in.empty() || cumDistM.size() != in.size() || !(radiusM > 0.0)) {
        out = in;
        return;
    }

    size_t left = 0;
    size_t right = 0;
    double sum = 0.0;
    size_t count = 0;

    for (size_t i = 0; i < in.size(); ++i) {
        const double center = cumDistM[i];
        while (right < in.size() && cumDistM[right] <= center + radiusM) {
            if (std::isfinite(in[right])) {
                sum += in[right];
                count++;
            }
            right++;
        }
        while (left < right && cumDistM[left] < center - radiusM) {
            if (std::isfinite(in[left])) {
                sum -= in[left];
                count--;
            }
            left++;
        }
        out[i] = (count > 0) ? (sum / (double)count) : in[i];
    }
}

static void ComputeBounds(State& s) {
    bool init = false;
    s.totalDist = 0; s.totalAsc = 0; s.totalDesc = 0;
    s.minE = 1e6; s.maxE = -1e6;

    for (auto& t : s.tracks) {
        if (t.pts.empty()) continue;

        t.cumElapsed.assign(t.pts.size(), 0.0);
        t.cumDist.clear(); t.cumDist.push_back(0);
        t.speed.clear();   t.speed.push_back(0.0);
        t.stats = { 0, 0, 0 };

        // 1. Calculate Raw Speed
        for (size_t i = 0; i < t.pts.size(); ++i) {
            const auto& p = t.pts[i];
            if (!init) { s.minLat = s.maxLat = p.lat; s.minLon = s.maxLon = p.lon; init = true; }
            else {
                s.minLat = (std::min<double>)(s.minLat, p.lat); s.maxLat = (std::max<double>)(s.maxLat, p.lat);
                s.minLon = (std::min<double>)(s.minLon, p.lon); s.maxLon = (std::max<double>)(s.maxLon, p.lon);
            }
            if (p.ele < s.minE) s.minE = p.ele;
            if (p.ele > s.maxE) s.maxE = p.ele;

            if (i > 0) {
                double d = GetDistance(t.pts[i - 1], p);
                const double tPrev = t.pts[i - 1].time;
                const double tCurr = p.time;
                double tDiff = tCurr - tPrev;

                t.stats.distance += d;

                t.cumDist.push_back(t.stats.distance);

                double spd = 0.0;
                t.cumElapsed[i] = t.cumElapsed[i-1];
                if (TrackTiming::valid(tPrev, tCurr, d, s.opt.timeGapThresholdSec)) {
                    t.cumElapsed[i] += tDiff;
                    spd = (d / tDiff) * 3.6;
                }
                t.speed.push_back(spd);
            }
        }

        // 2. Apply Smart Smoothing (Centered Moving Average)
        // A wider window is used to suppress GPS noise (1Hz jitter).
        if (t.speed.size() > 10) {
            std::vector<double> smooth = t.speed;
            const int kWindow = 6; // +/- 6 points (13 points total)

            for (size_t i = 0; i < t.speed.size(); ++i) {
                double sum = 0.0;
                int count = 0;

                for (int offset = -kWindow; offset <= kWindow; ++offset) {
                    int idx = (int)i + offset;
                    if (idx >= 0 && idx < (int)t.speed.size()) {
                        sum += t.speed[idx];
                        count++;
                    }
                }

                if (count > 0) {
                    smooth[i] = sum / count;
                }
            }
            t.speed = smooth;
        }

        ComputeGainLoss(t, 0, t.pts.size()-1, t.stats);
        s.totalDist += t.stats.distance;
        s.totalAsc += t.stats.ascent;
        s.totalDesc += t.stats.descent;
    }
    if (s.maxE <= s.minE) s.maxE = s.minE + 1.0;

    // Bounds for waypoints (existing code...)
    for (const auto& w : s.waypoints) {
        if (!init) { s.minLat = s.maxLat = w.lat; s.minLon = s.maxLon = w.lon; init = true; }
        else {
            s.minLat = (std::min<double>)(s.minLat, w.lat); s.maxLat = (std::max<double>)(s.maxLat, w.lat);
            s.minLon = (std::min<double>)(s.minLon, w.lon); s.maxLon = (std::max<double>)(s.maxLon, w.lon);
        }
    }
}

// Updated to use D2D1_POINT_2F for float precision with high-DPI logic
static bool IsPointInElevationProfile(const State& s, const D2D1_POINT_2F& dipPt) {
    if (!IsProfileVisible(s)) return false;

    RECT rc;
    GetClientRect(s.hwnd, &rc);
    float dipBottom = (float)rc.bottom / s.dpiScale;
    float mapH = dipBottom - s.profileHeight;

    // Sidebar width is physical, must be converted to DIP for logic consistency
    float dipOffset = (s.tracks.size() > 1) ? ((float)s.sidebarWidth / s.dpiScale) : 0.0f;
    bool in_vertical = ((float)dipPt.y >= mapH);
    bool in_horizontal = ((float)dipPt.x >= dipOffset);

    return in_vertical && in_horizontal;
}

// Implementation of FitToWindow corrected for selection filtering and high-DPI logic
static void FitToWindow(State& s) {
    if (!s.loadError.empty()) return;
    RECT rc; GetClientRect(s.hwnd, &rc);

    // Work in DIPs to ensure consistent layout across DPI settings
    float dipW_all = (float)rc.right / s.dpiScale;
    float dipH_all = (float)rc.bottom / s.dpiScale;

    // FIX: Convert physical sidebar width to DIPs before subtracting.
    // Previously, subtracting raw pixels from DIPs reduced available space excessively, causing zoom underestimation.
    float dipSidebarW = (s.tracks.size() > 1) ? ((float)s.sidebarWidth / s.dpiScale) : 0.0f;

    float mapW = dipW_all - dipSidebarW;
    float mapH = dipH_all - ProfileReservedHeight(s);

    if (mapW <= 0 || mapH <= 0) return;

    // Determine boundaries based on current selection
    double minLat = s.minLat, maxLat = s.maxLat, minLon = s.minLon, maxLon = s.maxLon;

    // If a specific track is selected, use only its points for the calculation
    if (s.selectedTrack != -1 && (size_t)s.selectedTrack < s.tracks.size()) {
        const auto& t = s.tracks[s.selectedTrack];
        if (!t.pts.empty()) {
            minLat = maxLat = t.pts[0].lat;
            minLon = maxLon = t.pts[0].lon;
            for (const auto& p : t.pts) {
                minLat = (std::min<double>)(minLat, p.lat);
                maxLat = (std::max<double>)(maxLat, p.lat);
                minLon = (std::min<double>)(minLon, p.lon);
                maxLon = (std::max<double>)(maxLon, p.lon);
            }
        }
    }

    // Pick zoom by binary search so bbox fits
    int lo = 3, hi = 19, best = 13;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        double x1 = lon2x(minLon, mid), y1 = lat2y(maxLat, mid);
        double x2 = lon2x(maxLon, mid), y2 = lat2y(minLat, mid);
        double w = std::abs(x2 - x1), h = std::abs(y2 - y1);

        // FIX: Increased filling factor from 0.9 to 0.96 for a tighter fit.
        // This avoids the "too zoomed out" look when the track almost fits a higher zoom level.
        if (w <= mapW * 0.96 && h <= mapH * 0.96) {
            best = mid;
            lo = mid + 1;
        }
        else {
            hi = mid - 1;
        }
    }
    s.zoom = best;

    // FIX: Calculate center based on projected PIXELS, not geographic average.
    // Mercator projection distorts latitude, so the visual center is not the lat/lon average.
    double x1 = lon2x(minLon, s.zoom);
    double x2 = lon2x(maxLon, s.zoom);
    double y1 = lat2y(maxLat, s.zoom);
    double y2 = lat2y(minLat, s.zoom);

    s.cx = (x1 + x2) / 2.0;
    s.cy = (y1 + y2) / 2.0;
}

static void EnsureRT(State& s) {
    if (s.rt || !s.cache) return;
    RECT rc; GetClientRect(s.hwnd, &rc);
    s.d2d->CreateHwndRenderTarget(D2D1::RenderTargetProperties(),
        D2D1::HwndRenderTargetProperties(s.hwnd, D2D1::SizeU(rc.right, rc.bottom)), &s.rt);

    // IMPORTANT: Keep a stable coordinate system. 
    // We treat 96 DPI as 1:1 and apply our own s.dpiScale via SetTransform.
    // This prevents D2D from double-scaling if the OS thinks we are System Aware.
    s.rt->SetDpi(96.0f, 96.0f);

    s.rt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), &s.brush);
    s.rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    // Dashed stroke for grid
    FLOAT dashes[2] = { 4.0f, 4.0f };
    D2D1_STROKE_STYLE_PROPERTIES sp{};
    sp.dashStyle = D2D1_DASH_STYLE_CUSTOM;
    sp.lineJoin = D2D1_LINE_JOIN_MITER;
    if (!s.gridDash)
        s.d2d->CreateStrokeStyle(sp, dashes, 2, &s.gridDash);
    if (!s.trackStrokeStyle) {
        D2D1_STROKE_STYLE_PROPERTIES tsp = D2D1::StrokeStyleProperties(
            D2D1_CAP_STYLE_ROUND,
            D2D1_CAP_STYLE_ROUND,
            D2D1_CAP_STYLE_ROUND,
            D2D1_LINE_JOIN_ROUND,
            1.0f,
            D2D1_DASH_STYLE_SOLID,
            0.0f);
        s.d2d->CreateStrokeStyle(tsp, nullptr, 0, &s.trackStrokeStyle);
    }
    if (s.cache) {
        s.cache->SetFactories(s.wic, s.rt);
    }
}

static void FillTextBackdrop(const State& s, D2D1_RECT_F rect);

// draws the openstreetmap attribution text
static void DrawAttribution(const State& s) {
    if (!s.rt || !s.tf) return;

    std::wstring text = s.cache->Attribution();
    RECT rc; GetClientRect(s.hwnd, &rc);
    float dipBottom = (float)rc.bottom / s.dpiScale;
    float dipRight = (float)rc.right / s.dpiScale;
    float offset = (s.tracks.size() > 1) ? ((float)s.sidebarWidth / s.dpiScale) : 0.0f;
    D2D1_RECT_F r = D2D1::RectF(offset + 8.f, dipBottom - 24.f, dipRight - 8.f, dipBottom - 6.f);

    FillTextBackdrop(s, r);
    s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::Black, 0.72f));
    s.rt->DrawTextW(text.c_str(), (UINT32)text.size(), s.tf, r, s.brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

static void DrawScale(const State& s) {
    if (!s.showScale) return;

    RECT rc; GetClientRect(s.hwnd, &rc);
    float dipBottom = (float)rc.bottom / s.dpiScale;
    float dipRight = (float)rc.right / s.dpiScale;
    float dipOffset = (s.tracks.size() > 1) ? ((float)s.sidebarWidth / s.dpiScale) : 0.0f;
    float mapW = dipRight - dipOffset;

    double px = 100; // 100 px scale
    double lon1 = x2lon(s.cx - mapW / 2 + 20, s.zoom);
    double lon2 = x2lon(s.cx - mapW / 2 + 20 + px, s.zoom);
    double lat = y2lat(s.cy, s.zoom);
    double dx = (lon2 - lon1) * (PI / 180.0) * 6371000.0 * std::cos(lat * PI / 180.0); // metres
    std::wstring label = (dx >= 1000) ? std::to_wstring((int)(dx / 1000)) + L" km" : std::to_wstring((int)dx) + L" m";

    // Draw line
    float y = dipBottom - 40.f;
    D2D1_RECT_F backR = D2D1::RectF(dipOffset + 14.f, y - 8.f, dipOffset + 224.f, y + 28.f);
    FillTextBackdrop(s, backR);
    s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::Black));
    s.rt->DrawLine(D2D1::Point2F(dipOffset + 20.f, y), D2D1::Point2F(dipOffset + 20.f + (float)px, y), s.brush, 2.f);
    D2D1_RECT_F r = D2D1::RectF(dipOffset + 24.f, y + 4.f, dipOffset + 220.f, y + 24.f);
    s.rt->DrawTextW(label.c_str(), (UINT32)label.size(), s.tf, r, s.brush);
}

static void FillTextBackdrop(const State& s, D2D1_RECT_F rect) {
    if (!s.rt || !s.brush) return;
    rect.left -= 4.0f;
    rect.top -= 2.0f;
    rect.right += 4.0f;
    rect.bottom += 2.0f;
    s.brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.72f));
    s.rt->FillRectangle(rect, s.brush);
}

// DrawCoords updated to display the selected track name
static void DrawCoords(const State& s, POINT pt) {
    if (!s.showCoords) return;

    RECT rc; GetClientRect(s.hwnd, &rc);
    float dipBottom = (float)rc.bottom / s.dpiScale;
    float dipRight = (float)rc.right / s.dpiScale;
    float dipOffset = (s.tracks.size() > 1) ? ((float)s.sidebarWidth / s.dpiScale) : 0.0f;
    float dipMouseX = (float)pt.x / s.dpiScale;

    std::wstring text = TrackDisplayName(s, s.selectedTrack);
    if (dipMouseX >= dipOffset) {
        float mapW = dipRight - dipOffset;
        // Vertical center must account for the elevation profile height
        float mapH = dipBottom - ProfileReservedHeight(s);
        float centerY = mapH / 2.0f;

        double x = s.cx - mapW / 2 + (dipMouseX - dipOffset);
        float dipMouseY = (float)pt.y / s.dpiScale;
        double y = s.cy - centerY + dipMouseY;
        double lon = x2lon(x, s.zoom), lat = y2lat(y, s.zoom);


        wchar_t coords[64];
        swprintf(coords, 64, L" | lat %.6f lon %.6f", lat, lon);
        text += coords;
    }

    D2D1_RECT_F r = D2D1::RectF(dipOffset + 8.f, 8.f, dipRight - 8.f, 28.f);
    FillTextBackdrop(s, r);
    s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::Black));
    s.rt->DrawTextW(text.c_str(), (UINT32)text.size(), s.tf, r, s.brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

static void DrawGrid(const State& s) {
    // Medium gray dashed grid
    s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::Gray, 0.85f));
    RECT rc; GetClientRect(s.hwnd, &rc);
    float dipBottom = (float)rc.bottom / s.dpiScale;
    float dipRight = (float)rc.right / s.dpiScale;

    float dipOffset = (s.tracks.size() > 1) ? ((float)s.sidebarWidth / s.dpiScale) : 0.0f;
    int step = 128; // every ~128 px to be less dense
    for (float x = dipOffset; x < dipRight; x += (float)step)
        s.rt->DrawLine(D2D1::Point2F(x, 0), D2D1::Point2F(x, dipBottom), s.brush, 2.0f, s.gridDash);
    for (int y = 0; y < dipBottom; y += step)
        s.rt->DrawLine(D2D1::Point2F(dipOffset, (float)y), D2D1::Point2F(dipRight, (float)y), s.brush, 2.0f, s.gridDash);
}

static void DrawTiles(const State& s) {
    if (!s.tiles) { if (s.showGridWhenNoTiles) DrawGrid(s); return; }
    if (!s.cache) { if (s.showGridWhenNoTiles) DrawGrid(s); return; }

    RECT rc; GetClientRect(s.hwnd, &rc);
    float dipBottom = (float)rc.bottom / s.dpiScale;
    float dipRight = (float)rc.right / s.dpiScale;
    float dipOffset = (s.tracks.size() > 1) ? ((float)s.sidebarWidth / s.dpiScale) : 0.0f;
    float mapW = dipRight - dipOffset;
    const int z = s.zoom;

    // Calculate map height and vertical centre to match DrawTrack logic
    // This prevents misalignment when the elevation profile is visible
    float mapH = dipBottom - ProfileReservedHeight(s);
    float centerY = mapH / 2.0f;

    // Determine visible tile range
    double left = s.cx - mapW / 2, top = s.cy - centerY;
    int x0 = (int)std::floor(left / 256.0);
    int y0 = (int)std::floor(top / 256.0);
    int xtiles = (int)mapW / 256 + 3;
    int ytiles = (int)dipBottom / 256 + 3;
    bool drewAny = false;
    for (int dy = 0; dy < ytiles; ++dy) {
        for (int dx = 0; dx < xtiles; ++dx) {
            int tx = x0 + dx;
            int ty = y0 + dy;
            int n = 1 << z;
            int wx = (tx % n + n) % n; // wrap x
            if (ty < 0 || ty >= n) continue;
            TileKey k{ z, wx, ty };
            ID2D1Bitmap* bmp = nullptr;
            if (s.cache->TryGetBitmap(k, &bmp)) {
                drewAny = true;
                float x = (float)(tx * 256 - left) + dipOffset;
                float y = (float)(ty * 256 - top);
                s.rt->DrawBitmap(bmp, D2D1::RectF(x, y, x + 256.f, y + 256.f));
                bmp->Release();
            }
            else {
                // Priority: Manhattan distance from centre tile
                int pr = abs(tx - (int)floor((s.cx / 256.0))) + abs(ty - (int)floor((s.cy / 256.0)));
                s.cache->EnqueuePriority(k, pr);
            }
        }
    }
    if (!drewAny && s.showGridWhenNoTiles) DrawGrid(s);

    // PREFETCH RINGS: enqueue an extra ring of tiles around the visible area
    int rings = (std::max<int>)(0, s.opt.prefetchRings);
    if (s.tiles && rings > 0) {
        int n = 1 << z;
        int leftTile = x0, topTile = y0;
        int rightTile = x0 + xtiles - 1;
        int bottomTile = y0 + ytiles - 1;
        int cxTile = (int)std::floor(s.cx / 256.0);
        int cyTile = (int)std::floor(s.cy / 256.0);
        for (int r = 1; r <= rings; r++) {
            // Top and bottom rows of the ring
            for (int tx = leftTile - r; tx <= rightTile + r; ++tx) {
                int ttx = (tx % n + n) % n;
                int tyTop = topTile - r;
                int tyBot = bottomTile + r;
                if (tyTop >= 0 && tyTop < n) {
                    int pr = abs(tx - cxTile) + abs(tyTop - cyTile) + r * 100;
                    s.cache->EnqueuePriority(TileKey{ z, ttx, tyTop }, pr);
                }
                if (tyBot >= 0 && tyBot < n) {
                    int pr = abs(tx - cxTile) + abs(tyBot - cyTile) + r * 100;
                    s.cache->EnqueuePriority(TileKey{ z, ttx, tyBot }, pr);
                }
            }
            // Left and right columns of the ring
            for (int ty = topTile; ty <= bottomTile; ++ty) {
                if (ty < 0 || ty >= n) continue;
                int txL = leftTile - r;
                int txR = rightTile + r;
                int ttxL = (txL % n + n) % n;
                int ttxR = (txR % n + n) % n;
                int prL = abs(txL - cxTile) + abs(ty - cyTile) + r * 100;
                int prR = abs(txR - cxTile) + abs(ty - cyTile) + r * 100;
                s.cache->EnqueuePriority(TileKey{ z, ttxL, ty }, prL);
                s.cache->EnqueuePriority(TileKey{ z, ttxR, ty }, prR);
            }
        }
    }
}

static void DrawTrack(const State& s) {
    RECT rc; GetClientRect(s.hwnd, &rc);

    float dipBottom = (float)rc.bottom / s.dpiScale;
    float dipRight = (float)rc.right / s.dpiScale;
    float dipOffset = (s.tracks.size() > 1) ? ((float)s.sidebarWidth / s.dpiScale) : 0.0f;
    float mapWidth = dipRight - dipOffset;
    float mapH = dipBottom - ProfileReservedHeight(s);
    float centerY = mapH / 2.0f;

    for (size_t tIdx = 0; tIdx < s.tracks.size(); ++tIdx) {
        // Selection filter
        if (s.selectedTrack != -1 && s.selectedTrack != (int)tIdx) continue;

        const auto& t = s.tracks[tIdx];
        if (t.pts.size() < 2) continue;
        // Set colour based on track index
        const D2D1_COLOR_F baseCol = GetTrackColor(tIdx);
        s.brush->SetColor(baseCol);

        double nextArrow = 70;
        D2D1_COLOR_F highlight = D2D1::ColorF(D2D1::ColorF::White);
        ParseHexColour(s.opt.selectionColor, highlight, 1.0f);
        const bool selected = (int)tIdx == s.range.track;
        double slopeBucketStartDist = 0.0;
        double slopeBucketStartEle = 0.0;
        double slopeBucketRunningDist = 0.0;
        double slopeBucketLen = gpxlister_slope::AdaptiveSampleMetresFromGrade(0.0);
        double slopeBucketNextDist = 0.0;
        D2D1_COLOR_F slopeBucketColour = baseCol;

        if (s.showSlopeColouringOnTrack) {
            if (!t.cumDist.empty()) {
                slopeBucketStartDist = t.cumDist[0];
                slopeBucketRunningDist = t.cumDist[0];
            }
            slopeBucketStartEle = t.pts[0].ele;
            slopeBucketLen = gpxlister_slope::AdaptiveSampleMetresFromGrade(0.0);
            slopeBucketNextDist = slopeBucketStartDist + slopeBucketLen;

            if (t.pts.size() >= 2) {
                double initSegDist = 0.0;
                if (1 < t.cumDist.size()) {
                    initSegDist = t.cumDist[1] - t.cumDist[0];
                }
                if (initSegDist <= 0.0) {
                    initSegDist = GetDistance(t.pts[0], t.pts[1]);
                }

                const double initDeltaEle = t.pts[1].ele - t.pts[0].ele;
                const double initGrade = gpxlister_slope::SafeGradePercent(initDeltaEle, initSegDist);
                slopeBucketColour = gpxlister_slope::BlendTrackColour(baseCol, initGrade);
            }
        }

        for (size_t i = 1; i < t.pts.size(); ++i) {
            double x1 = lon2x(t.pts[i - 1].lon, s.zoom) - (s.cx - mapWidth / 2.0) + dipOffset;
            double y1 = lat2y(t.pts[i - 1].lat, s.zoom) - (s.cy - centerY);
            double x2 = lon2x(t.pts[i].lon, s.zoom) - (s.cx - mapWidth / 2.0) + dipOffset;
            double y2 = lat2y(t.pts[i].lat, s.zoom) - (s.cy - centerY);
            if (s.showSlopeColouringOnTrack) {
                double segmentDist = 0.0;
                if (i < t.cumDist.size()) {
                    segmentDist = t.cumDist[i] - t.cumDist[i - 1];
                    slopeBucketRunningDist = t.cumDist[i];
                }
                if (segmentDist <= 0.0) {
                    segmentDist = GetDistance(t.pts[i - 1], t.pts[i]);
                    slopeBucketRunningDist += segmentDist;
                }

                if (slopeBucketRunningDist >= slopeBucketNextDist) {
                    const double spanDist = slopeBucketRunningDist - slopeBucketStartDist;
                    const double spanEle = t.pts[i].ele - slopeBucketStartEle;
                    const double spanGrade = gpxlister_slope::SafeGradePercent(spanEle, spanDist);
                    slopeBucketColour = gpxlister_slope::BlendTrackColour(baseCol, spanGrade);

                    slopeBucketStartDist = slopeBucketRunningDist;
                    slopeBucketStartEle = t.pts[i].ele;
                    slopeBucketLen = gpxlister_slope::AdaptiveSampleMetresFromGrade(spanGrade);
                    slopeBucketNextDist = slopeBucketStartDist + slopeBucketLen;
                }

                s.brush->SetColor(slopeBucketColour);
            }
            const auto from = D2D1::Point2F((float)x1, (float)y1);
            const auto to = D2D1::Point2F((float)x2, (float)y2);
            const auto ink = D2D1::ColorF(0x172034);
            if (selected && (int)i > s.range.first && (int)i <= s.range.last) {
                s.brush->SetColor(ink);
                s.rt->DrawLine(from, to, s.brush, s.trackLineWidth + 6, s.trackStrokeStyle);
                s.brush->SetColor(highlight);
                s.rt->DrawLine(from, to, s.brush, s.trackLineWidth + 3, s.trackStrokeStyle);
                s.brush->SetColor(baseCol);
            } else {
                s.rt->DrawLine(from, to, s.brush, s.trackLineWidth, s.trackStrokeStyle);
            }
            if (!s.opt.directionArrows) continue;
            const double len = std::hypot(x2-x1, y2-y1);
            if (len >= nextArrow) {
                const float dx = (float)((x2-x1)/len), dy = (float)((y2-y1)/len);
                // Skip off-screen runs in a single step at high zoom.
                const double visible = std::hypot(mapWidth, mapH) + 16;
                const double origin = std::hypot(x1-dipOffset, y1);
                nextArrow += 140 * (std::max)(0.0, std::ceil((origin-visible-nextArrow)/140));
                for (; nextArrow <= len && nextArrow <= origin+visible; nextArrow += 140) {
                    const float x = (float)(x1 + dx*nextArrow), y = (float)(y1 + dy*nextArrow);
                    if (x < dipOffset || x > dipRight || y < 0 || y > mapH) continue;
                    for (int pass = 0; pass < 2; ++pass) {
                        s.brush->SetColor(pass ? ink : D2D1::ColorF(D2D1::ColorF::White));
                        for (float side : {-4.f, 4.f})
                            s.rt->DrawLine(D2D1::Point2F(x-4*dx-side*dy, y-4*dy+side*dx),
                                D2D1::Point2F(x+4*dx, y+4*dy), s.brush, pass ? 2.f : 4.f);
                    }
                }
                s.brush->SetColor(baseCol);
                if (nextArrow <= len) nextArrow += 140 * (1 + std::floor((len-nextArrow)/140));
            }
            nextArrow -= len;
        }
        if (selected) {
            for (int index : {s.range.first, s.range.last}) {
                if (index < 0) continue;
                const auto& p = t.pts[index];
                auto marker = D2D1::Ellipse(D2D1::Point2F(
                    (float)(lon2x(p.lon, s.zoom)-s.cx+mapWidth/2+dipOffset),
                    (float)(lat2y(p.lat, s.zoom)-s.cy+centerY)), 6, 6);
                s.brush->SetColor(highlight);
                s.rt->FillEllipse(marker, s.brush);
                s.brush->SetColor(D2D1::ColorF(0x172034));
                s.rt->DrawEllipse(marker, s.brush, 2);
            }
        }
    }
}

// Elevation Rendering Function. Complete segmented multi-colour Elevation Profile with Gap Prevention.
// Keep curves, guides, measurement and hit testing on the same distance axis.
static float ProfilePlotWidth(const State& s, float width) {
    const float right = s.terrain3dActive && s.showSpeedProfile && width >= 240 ? 48.0f : 10.0f;
    return width - (50.0f + right);
}

static size_t HighestPointIndex(const Track& track) {
    size_t peak = track.pts.size();
    for (size_t i = 0; i < track.pts.size(); ++i) {
        if (std::isfinite(track.pts[i].ele) &&
            (peak == track.pts.size() || track.pts[i].ele > track.pts[peak].ele)) peak = i;
    }
    return peak;
}

static void DrawElevationProfile(State& s) {
    // Safety check: ensure we have a valid render target and data
    if (!IsProfileVisible(s) || !s.rt || !s.tf || s.tracks.empty()) return;

    RECT rc; GetClientRect(s.hwnd, &rc);
    float dipBottom = (float)rc.bottom / s.dpiScale;
    float dipRight = (float)rc.right / s.dpiScale;
    float dipOffset = (s.tracks.size() > 1) ? ((float)s.sidebarWidth / s.dpiScale) : 0.0f;
    float width = dipRight - dipOffset;
    float height = s.profileHeight;

    D2D1_RECT_F panelRect = D2D1::RectF(dipOffset, dipBottom - height, dipRight, dipBottom);

    // 1. Draw Panel Background and Border
    s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::White, 0.9f));
    s.rt->FillRectangle(panelRect, s.brush);
    s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::DarkSlateGray));
    s.rt->DrawRectangle(panelRect, s.brush, 0.5f);

    // 2. Determine local display scales and distances based on selection.
    // Profile curves use smoothed samples so short GPS/elevation noise does not dominate the drawing.
    std::vector<std::vector<double>> profileEle(s.tracks.size());
    std::vector<std::vector<double>> profileSpeed(s.tracks.size());
    double minE = 1e6, maxE = -1e6, rawMinE = 1e6, rawMaxE = -1e6;
    double plotTotalDist = 0, plotTotalAsc = 0, plotTotalDesc = 0;
    for (size_t i = 0; i < s.tracks.size(); ++i) {
        if (s.selectedTrack != -1 && s.selectedTrack != (int)i) continue;
        const auto& t = s.tracks[i];
        plotTotalDist += t.stats.distance;
        plotTotalAsc += t.stats.ascent;
        plotTotalDesc += t.stats.descent;
        std::vector<double> medianEle;
        BuildElevationMedian3(t, medianEle);
        BuildDistanceMovingAverage(t.cumDist, medianEle, kElevationProfileSmoothingRadiusM, profileEle[i]);
        BuildMedian3Series(t.speed, profileSpeed[i]);
        for (const auto& p : t.pts) {
            if (std::isfinite(p.ele)) {
                rawMinE = (std::min<double>)(rawMinE, p.ele);
                rawMaxE = (std::max<double>)(rawMaxE, p.ele);
            }
        }
        for (double e : profileEle[i]) {
            if (std::isfinite(e)) {
                minE = (std::min<double>)(minE, e);
                maxE = (std::max<double>)(maxE, e);
            }
        }
    }
    if (plotTotalDist <= 0) return;
    const bool hasElevationScale = (minE < 1e5 && maxE > -1e5);
    if (!hasElevationScale) {
        minE = 0.0;
        maxE = 1.0;
    }

    // Preserve the true track extrema for the statistics overlay.
    // The rendering scale may be adjusted for perfectly flat tracks, but the displayed max/min should remain accurate.
    double displayMinE = (rawMinE < 1e5) ? rawMinE : minE;
    double displayMaxE = (rawMaxE > -1e5) ? rawMaxE : maxE;

    // Include waypoint elevations in displayed extrema when present.
    // Waypoints are part of the GPX snapshot and may contain a lower/higher elevation than sampled track points.
    // Heuristic: ignore zero-valued waypoint elevations, as they are commonly used as the "not provided" default.
    for (const auto& w : s.waypoints) {
        if (w.ele != 0.0 && std::isfinite(w.ele)) {
            if (w.ele < displayMinE) displayMinE = w.ele;
            if (w.ele > displayMaxE) displayMaxE = w.ele;
        }
    }

    // Prevent division by zero if the track is perfectly flat
    if (maxE <= minE) maxE = minE + 1.0;

    // Layout constants
    float leftPadding = 50.0f; // Space for Y-axis labels
    float margin = 10.0f;      // General padding
    float plotW = ProfilePlotWidth(s, width); // Active graph width
    const bool labelled = s.terrain3dActive && s.showElevationProfile && hasElevationScale && plotW >= 180;
    if (labelled) margin = 22.0f;
    float plotH = height - margin - (labelled ? 26.0f : 20.0f);

    if (s.range.track >= 0 && plotW > 0) {
        double offset = 0;
        if (s.selectedTrack < 0)
            for (int i = 0; i < s.range.track; ++i) offset += s.tracks[i].stats.distance;
        auto xAt = [&](int i) {
            const double dist = offset + s.tracks[s.range.track].cumDist[i];
            return dipOffset + leftPadding + (float)(plotW * dist / plotTotalDist);
        };
        float x = xAt(s.range.first);
        s.brush->SetColor(D2D1::ColorF(0x006BAC, 0.22f));
        s.rt->FillRectangle(D2D1::RectF(x-1, panelRect.top,
            s.range.pending() ? x+1 : xAt(s.range.last)+1, panelRect.bottom), s.brush);
    }

    // 3. Draw Y-Axis Ticks and Horizontal Grid Lines
    if (s.showElevationProfile && hasElevationScale) {
        for (int i = 0; i < 4; ++i) {
            double eleVal = minE + (maxE - minE) * (double)i / 3.0;
            float yp = panelRect.bottom - margin - (float)((eleVal - minE) / (maxE - minE) * plotH);

            // Draw light gray grid line
            s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::Black, 0.1f));
            s.rt->DrawLine(D2D1::Point2F(dipOffset + leftPadding, yp), D2D1::Point2F(dipOffset + leftPadding + plotW, yp), s.brush, 0.5f);

            // Render elevation text (e.g., "450m")
            wchar_t valBuf[32]; swprintf(valBuf, 32, L"%.0fm", eleVal);
            s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::DimGray));
            D2D1_RECT_F textRect = D2D1::RectF(dipOffset + 5.0f, yp - 7.0f, dipOffset + leftPadding - (labelled ? 0.0f : 5.0f), yp + 7.0f);
            s.rt->DrawTextW(valBuf, (UINT32)wcslen(valBuf), s.tf, textRect, s.brush);
        }
    }

    // 3b. Draw Right-Axis (Speed) Ticks
    double maxSpeed = 0.0;

    if (s.showSpeedProfile) {
        // Collect valid speeds to find the 98th percentile
        std::vector<double> samples;
        samples.reserve(4096);

        for (size_t i = 0; i < s.tracks.size(); ++i) {
            if (s.selectedTrack != -1 && s.selectedTrack != (int)i) continue;
            const auto& speeds = profileSpeed[i];
            for (double v : speeds) {
                if (v > 0.5) samples.push_back(v); // Ignore stops
            }
        }

        if (!samples.empty()) {
            std::sort(samples.begin(), samples.end());
            size_t idx = (size_t)(samples.size() * 0.985); // robust high speed with headroom
            if (idx >= samples.size()) idx = samples.size() - 1;
            maxSpeed = samples[idx] * 1.25; // Add headroom while ignoring isolated GPS spikes
        }

        // Floor: Walking is ~5km/h. Don't zoom in closer than 0-5.
        if (maxSpeed < 5.0) maxSpeed = 5.0;

        // Draw Axis ticks (Right Side)
        float rightAxisX = dipOffset + leftPadding + plotW;
        for (int i = 0; i <= 4; ++i) {
            double spdVal = maxSpeed * (double)i / 4.0;
            float yp = panelRect.bottom - margin - (float)(spdVal / maxSpeed * plotH);

            s.brush->SetColor(SpeedProfileColor(s, 0.85f));
            s.rt->DrawLine(D2D1::Point2F(rightAxisX, yp), D2D1::Point2F(rightAxisX + 5.0f, yp), s.brush, 1.0f);
            wchar_t buf[32]; swprintf(buf, 32, L"%.0f", spdVal);

            D2D1_RECT_F tr = D2D1::RectF(rightAxisX + 8.0f, yp - 7.0f, rightAxisX + 40.0f, yp + 7.0f);
            s.rt->DrawTextW(buf, (UINT32)wcslen(buf), s.tf, tr, s.brush);
        }
        // Label
        D2D1_RECT_F labelR = D2D1::RectF(rightAxisX, panelRect.top + 5.0f, rightAxisX + 50.0f, panelRect.top + 25.0f);
        s.rt->DrawTextW(L"km/h", 4, s.tf, labelR, s.brush);
    }

    // 4. Render Track Segments with Slope-Based Colouring
    if (s.showElevationProfile && hasElevationScale) {
        double distAcc = 0;
        for (size_t tIdx = 0; tIdx < s.tracks.size(); ++tIdx) {
            if (s.selectedTrack != -1 && s.selectedTrack != (int)tIdx) continue;
            const auto& t = s.tracks[tIdx];
            const auto& ele = profileEle[tIdx];
            if (ele.size() != t.pts.size()) { distAcc += t.stats.distance; continue; }
            auto position = [&](size_t i) {
                return D2D1::Point2F(dipOffset + leftPadding + (float)((distAcc + t.cumDist[i]) / plotTotalDist * plotW),
                    panelRect.bottom - margin - (float)((ele[i] - minE) / (maxE - minE) * plotH));
            };
            auto colour = GetTrackColor(tIdx);
            if (labelled && !ele.empty()) {
                ID2D1PathGeometry* area = nullptr;
                ID2D1GeometrySink* sink = nullptr;
                if (SUCCEEDED(s.d2d->CreatePathGeometry(&area))) {
                    if (SUCCEEDED(area->Open(&sink))) {
                        for (size_t i = 0; i < ele.size(); ) {
                            if (!std::isfinite(ele[i])) { ++i; continue; }
                            sink->BeginFigure(D2D1::Point2F(position(i).x, panelRect.bottom - margin), D2D1_FIGURE_BEGIN_FILLED);
                            while (i < ele.size() && std::isfinite(ele[i])) sink->AddLine(position(i++));
                            sink->AddLine(D2D1::Point2F(position(i-1).x, panelRect.bottom - margin));
                            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                        }
                        if (SUCCEEDED(sink->Close())) {
                            colour.a = 0.13f;
                            s.brush->SetColor(colour);
                            s.rt->FillGeometry(area, s.brush);
                            colour.a = 1.0f;
                        }
                        sink->Release();
                    }
                    area->Release();
                }
            }
            for (size_t i = 1; i < t.pts.size(); ++i) {
                if (!std::isfinite(ele[i - 1]) || !std::isfinite(ele[i])) continue;
                double grade = 0.0;
                const double currentDistM = (i < t.cumDist.size()) ? t.cumDist[i] : 0.0;
                const double startDistM = currentDistM - 100.0;
                double startEleM = 0.0;
                if (startDistM >= 0.0 && InterpolateElevationAtDistance(t.cumDist, ele, startDistM, startEleM)) {
                    grade = (ele[i] - startEleM) / 100.0 * 100.0;
                }
                else {
                    const double segmentDist = t.cumDist[i] - t.cumDist[i - 1];
                    grade = (segmentDist > 1e-3) ? (ele[i] - ele[i - 1]) / segmentDist * 100.0 : 0.0;
                }

                if (grade > 8.0) s.brush->SetColor(D2D1::ColorF(0.8f, 0.0f, 0.0f));
                else if (grade > 2.0) s.brush->SetColor(D2D1::ColorF(0.9f, 0.6f, 0.0f));
                else if (grade < -2.0) s.brush->SetColor(D2D1::ColorF(0.0f, 0.4f, 0.8f));
                else s.brush->SetColor(D2D1::ColorF(0.0f, 0.7f, 0.0f));

                s.rt->DrawLine(position(i-1), position(i), s.brush, 2.0f);
            }
            if (labelled && !ele.empty() && (s.selectedTrack >= 0 || s.tracks.size() == 1)) {
                auto mark = [&](size_t i, const wchar_t* name, float left) {
                    if (!std::isfinite(ele[i])) return;
                    auto pt = position(i);
                    auto dot = D2D1::Ellipse(pt, 4, 4);
                    s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::White));
                    s.rt->FillEllipse(dot, s.brush);
                    s.brush->SetColor(colour);
                    s.rt->DrawEllipse(dot, s.brush, 2);
                    wchar_t label[64];
                    swprintf_s(label, L"%s %.0f m", name, t.pts[i].ele);
                    s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::Black));
                    s.rt->DrawTextW(label, (UINT32)wcslen(label), s.tf,
                        D2D1::RectF(left, panelRect.top + 2, left + 110, panelRect.top + 21), s.brush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
                };
                const float start = position(0).x, end = position(ele.size()-1).x;
                mark(0, L"Start", start);
                mark(ele.size()-1, L"Finish", end - 85);
                size_t peak = HighestPointIndex(t);
                if (peak < ele.size() && position(peak).x > start + 140 && position(peak).x < end - 140)
                    mark(peak, L"High", position(peak).x - 36);
            }
            distAcc += t.stats.distance;
        }
    }

    // 4b. Draw Speed Polyline (with Clipping)
    if (s.showSpeedProfile && maxSpeed > 0) {
        s.brush->SetColor(SpeedProfileColor(s, 0.85f));
        // Clip spikes that exceed maxSpeed
        s.rt->PushAxisAlignedClip(
            D2D1::RectF(dipOffset, panelRect.top + margin, dipRight, panelRect.bottom - margin),
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE
        );

        double distAcc = 0;
        for (size_t tIdx = 0; tIdx < s.tracks.size(); ++tIdx) {
            if (s.selectedTrack != -1 && s.selectedTrack != (int)tIdx) continue;
            const auto& t = s.tracks[tIdx];
            const auto& speeds = profileSpeed[tIdx];

            if (t.pts.size() < 2) { distAcc += t.stats.distance; continue; }

            ID2D1PathGeometry* geo = nullptr;
            s.d2d->CreatePathGeometry(&geo);
            ID2D1GeometrySink* sink = nullptr;
            geo->Open(&sink);

            bool started = false;
            for (size_t i = 0; i < t.pts.size(); ++i) {
                float x = dipOffset + leftPadding + (float)((distAcc + t.cumDist[i]) / plotTotalDist * plotW);
                double val = (i < speeds.size() && std::isfinite(speeds[i])) ? speeds[i] : 0.0;
                val = std::clamp(val, 0.0, maxSpeed);
                float y = panelRect.bottom - margin - (float)(val / maxSpeed * plotH);

                if (!started) {
                    sink->BeginFigure(D2D1::Point2F(x, y), D2D1_FIGURE_BEGIN_HOLLOW);
                    started = true;
                }
                else {
                    sink->AddLine(D2D1::Point2F(x, y));
                }
            }
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            sink->Close();
            s.rt->DrawGeometry(geo, s.brush, 1.5f);
            sink->Release();
            geo->Release();
            distAcc += t.stats.distance;
        }
        s.rt->PopAxisAlignedClip();
    }

    if (labelled) {
        // The card already shows totals. Keep the profile x axis aligned with hit testing.
        int ticks = (std::min)(10, (int)(plotW / 85));
        s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::DimGray));
        for (int i = 0; i <= ticks; ++i) {
            float x = dipOffset + leftPadding + plotW * i / ticks;
            wchar_t label[32];
            swprintf_s(label, L"%.2f km", plotTotalDist * i / ticks / 1000);
            float left = x - (i == ticks ? 65 : i ? 30 : 0);
            s.rt->DrawTextW(label, (UINT32)wcslen(label), s.tf,
                D2D1::RectF(left, dipBottom - 19, left + 75, dipBottom), s.brush);
        }
        return;
    }
    // 5. Render Statistics Overlay
    wchar_t statsBuf[512];
    if (s.showElevationProfile && hasElevationScale) {
        swprintf(statsBuf, 512, L"Dist: %.2f km | Ascent: +%.0f m | Descent: -%.0f m | Maximum: %.0f m | Minimum: %.0f m",
            plotTotalDist / 1000.0, plotTotalAsc, plotTotalDesc, displayMaxE, displayMinE);
    }
    else {
        swprintf(statsBuf, 512, L"Dist: %.2f km | Speed profile", plotTotalDist / 1000.0);
    }
    s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::Black));
    D2D1_RECT_F textR = D2D1::RectF(panelRect.left + leftPadding, panelRect.top + 4.0f, panelRect.right, panelRect.top + 24.0f);
    s.rt->DrawTextW(statsBuf, (UINT32)wcslen(statsBuf), s.tf, textR, s.brush);
}

//Renders waypoints as markers on the map
static void DrawWaypoints(const State& s) {
    if (s.waypoints.empty()) return;

    RECT rc; GetClientRect(s.hwnd, &rc);
    float dipBottom = (float)rc.bottom / s.dpiScale;
    float dipRight = (float)rc.right / s.dpiScale;
    float dipOffset = (s.tracks.size() > 1) ? ((float)s.sidebarWidth / s.dpiScale) : 0.0f;
    float mapWidth = dipRight - dipOffset;
    float mapH = dipBottom - ProfileReservedHeight(s);
    float centerY = mapH / 2.0f;

    for (const auto& w : s.waypoints) {
        double x = lon2x(w.lon, s.zoom) - (s.cx - mapWidth / 2.0) + dipOffset;
        double y = lat2y(w.lat, s.zoom) - (s.cy - centerY);

        // Simple visibility check (loose bounds)
        if (x < dipOffset - 20 || x > dipRight + 20 || y < -20 || y > mapH + 20) continue;

        // Draw a marker (Circle with border)
        // Note: Without an asset system, we map "sym" to basic colours or use a default.
        D2D1_COLOR_F fillCol = D2D1::ColorF(D2D1::ColorF::Yellow);

        // Simple heuristic for common GPX symbols
        if (w.sym.find(L"Flag") != std::wstring::npos) fillCol = D2D1::ColorF(D2D1::ColorF::Red);
        else if (w.sym.find(L"Residence") != std::wstring::npos) fillCol = D2D1::ColorF(D2D1::ColorF::Blue);
        else if (w.sym.find(L"Parking") != std::wstring::npos) fillCol = D2D1::ColorF(D2D1::ColorF::Gray);

        s.brush->SetColor(fillCol);
        s.rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F((float)x, (float)y), 6.0f, 6.0f), s.brush);

        s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::Black));
        s.rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F((float)x, (float)y), 6.0f, 6.0f), s.brush, 1.5f);
    }
}

static bool TrackPointLonLat(const State& s, int trackIndex, int pointIndex, double& lon, double& lat) {
    if (trackIndex < 0 || trackIndex >= (int)s.tracks.size()) return false;
    const auto& track = s.tracks[(size_t)trackIndex];
    if (pointIndex < 0 || pointIndex >= (int)track.pts.size()) return false;
    lon = track.pts[(size_t)pointIndex].lon;
    lat = track.pts[(size_t)pointIndex].lat;
    return true;
}

// Keep original endpoints even when the 3D polyline skips intermediate samples.
static void Sync3DRange(State& s) {
    if (!s.terrain3dActive || !s.terrain3d) return;
    const auto& r = s.range;
    double lon1 = 0, lat1 = 0, lon2 = 0, lat2 = 0;
    TrackPointLonLat(s, r.track, r.first, lon1, lat1);
    TrackPointLonLat(s, r.track, r.last, lon2, lat2);
    s.terrain3d->SetRange(r.track, r.first, r.last, lon1, lat1, lon2, lat2);
}

static void SetTrackRange(State& s, State::Range range) {
    if (s.range.track < 0 && range.track < 0) return;
    s.range = range;
    Sync3DRange(s);
}

// Show (or hide) the green measure point in the 3D view.
static void Sync3DMeasurePoint(State& s) {
    if (!s.terrain3dActive || !s.terrain3d) return;
    double lon = 0.0, lat = 0.0;
    const bool visible = (s.selectedTrack < 0 || s.selectedTrack == s.measureTrackIdx) &&
        TrackPointLonLat(s, s.measureTrackIdx, s.measurePointIdx, lon, lat);
    s.terrain3d->SetMeasurePoint(visible, lon, lat);
}

static void DrawSelectedPoint(State& s) {
    const int trackIndex = s.selectedPointTrackIdx;
    const int pointIndex = s.selectedPointIdx;
    if (trackIndex < 0 || trackIndex >= (int)s.tracks.size()) return;
    const auto& track = s.tracks[(size_t)trackIndex];
    if (pointIndex < 0 || pointIndex >= (int)track.pts.size()) return;
    if (s.selectedTrack != -1 && s.selectedTrack != trackIndex) return;
    if (!s.selectedPointGuideVisible) return;

    RECT rc{};
    GetClientRect(s.hwnd, &rc);
    const float dipBottom = (float)rc.bottom / s.dpiScale;
    const float dipRight = (float)rc.right / s.dpiScale;
    const float dipOffset = s.tracks.size() > 1 ? (float)s.sidebarWidth / s.dpiScale : 0.0f;
    const float mapWidth = dipRight - dipOffset;

    if (!s.terrain3dActive) {
        const float mapHeight = dipBottom - ProfileReservedHeight(s);
        const auto& point = track.pts[(size_t)pointIndex];
        const float x = (float)(lon2x(point.lon, s.zoom) - (s.cx - mapWidth / 2.0) + dipOffset);
        const float y = (float)(lat2y(point.lat, s.zoom) - (s.cy - mapHeight / 2.0));
        s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::OrangeRed));
        s.rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), 8.0f, 8.0f), s.brush, 2.5f);
    }

    if (!IsProfileVisible(s)) return;
    double totalDistance = 0.0;
    double selectedDistance = 0.0;
    for (size_t i = 0; i < s.tracks.size(); ++i) {
        if (s.selectedTrack != -1 && s.selectedTrack != (int)i) continue;
        if ((int)i == trackIndex && pointIndex < (int)s.tracks[i].cumDist.size()) {
            selectedDistance = totalDistance + s.tracks[i].cumDist[(size_t)pointIndex];
        }
        totalDistance += s.tracks[i].stats.distance;
    }
    const float plotWidth = ProfilePlotWidth(s, mapWidth);
    if (totalDistance > 0.0 && plotWidth > 0.0f) {
        const float x = dipOffset + 50.0f + (float)(selectedDistance / totalDistance * plotWidth);
        s.brush->SetColor(D2D1::ColorF(0.9f, 0.1f, 0.15f, 0.85f));
        s.rt->DrawLine(D2D1::Point2F(x, dipBottom - s.profileHeight),
                       D2D1::Point2F(x, dipBottom), s.brush, 2.0f);
    }
}

static bool ProfilePointX(const State& s, int trackIndex, int pointIndex, float& x) {
    if (!IsProfileVisible(s) || trackIndex < 0 || trackIndex >= (int)s.tracks.size() ||
        pointIndex < 0 || pointIndex >= (int)s.tracks[trackIndex].cumDist.size()) return false;
    if (s.selectedTrack != -1 && s.selectedTrack != trackIndex) return false;

    RECT rc{};
    GetClientRect(s.hwnd, &rc);
    const float dipRight = (float)rc.right / s.dpiScale;
    const float dipOffset = s.tracks.size() > 1 ? (float)s.sidebarWidth / s.dpiScale : 0.0f;
    const float plotWidth = ProfilePlotWidth(s, dipRight - dipOffset);

    double totalDistance = 0.0;
    double measureDistance = 0.0;
    for (size_t i = 0; i < s.tracks.size(); ++i) {
        if (s.selectedTrack != -1 && s.selectedTrack != (int)i) continue;
        if ((int)i == trackIndex) measureDistance = totalDistance + s.tracks[i].cumDist[(size_t)pointIndex];
        totalDistance += s.tracks[i].stats.distance;
    }
    if (totalDistance <= 0.0 || plotWidth <= 0.0f) return false;
    x = dipOffset + 50.0f + (float)(measureDistance / totalDistance * plotWidth);
    return true;
}

// Green marker for the measure point on map and profile.
static void DrawMeasureStart(State& s) {
    const int trackIndex = s.measureTrackIdx;
    const int pointIndex = s.measurePointIdx;
    if (trackIndex < 0) return;
    if (s.selectedTrack != -1 && s.selectedTrack != trackIndex) return;
    const auto& track = s.tracks[(size_t)trackIndex];

    RECT rc{};
    GetClientRect(s.hwnd, &rc);
    const float dipBottom = (float)rc.bottom / s.dpiScale;
    const float dipRight = (float)rc.right / s.dpiScale;
    const float dipOffset = s.tracks.size() > 1 ? (float)s.sidebarWidth / s.dpiScale : 0.0f;
    const float mapWidth = dipRight - dipOffset;
    const D2D1_COLOR_F measureColour = D2D1::ColorF(0.0f, 0.6f, 0.2f, 1.0f);

    s.brush->SetColor(measureColour);
    if (!s.terrain3dActive) {
        const float mapHeight = dipBottom - ProfileReservedHeight(s);
        const auto& point = track.pts[(size_t)pointIndex];
        const float x = (float)(lon2x(point.lon, s.zoom) - (s.cx - mapWidth / 2.0) + dipOffset);
        const float y = (float)(lat2y(point.lat, s.zoom) - (s.cy - mapHeight / 2.0));
        // Same size as the red hover circle (hoverCircleRadius), green outline only so the track colour stays visible.
        const D2D1_ELLIPSE measureMarker = D2D1::Ellipse(D2D1::Point2F(x, y), s.opt.hoverCircleRadius, s.opt.hoverCircleRadius);
        s.rt->DrawEllipse(measureMarker, s.brush, 2.0f);
    }

    float profileX = 0.0f;
    if (ProfilePointX(s, trackIndex, pointIndex, profileX)) {
        s.rt->DrawLine(D2D1::Point2F(profileX, dipBottom - s.profileHeight),
                       D2D1::Point2F(profileX, dipBottom), s.brush, 2.0f);
    }
}

static int MeasureStartIndex(const State& s, int trackIndex) {
    return s.measureTrackIdx == trackIndex ? s.measurePointIdx : 0;
}

// "From meas. pt: 12.34 km  01:02:03" for a track point, measured from the measure point
// or the track start; distance and time are negative before the measure point.
static std::wstring MeasureLine(const State& s, int trackIndex, int pointIndex) {
    const auto& t = s.tracks[(size_t)trackIndex];
    const int startIndex = MeasureStartIndex(s, trackIndex);
    const wchar_t* sign = pointIndex < startIndex ? L"-" : L"";
    const size_t fromIdx = (size_t)(std::min)(pointIndex, startIndex);
    const size_t toIdx = (size_t)(std::max)(pointIndex, startIndex);
    const double distanceKm = (t.cumDist[toIdx] - t.cumDist[fromIdx]) / 1000.0;
    const double seconds = t.cumElapsed[toIdx] - t.cumElapsed[fromIdx];
    const wchar_t* label = (s.measureTrackIdx == trackIndex) ? L"From meas. pt:" : L"From start:";

    wchar_t line[128];
    if (seconds > 0.0) {
        swprintf(line, 128, L"%s %s%.2f km  %s%s", label, sign, distanceKm, sign, FormatDurationHhMmSs(seconds).c_str());
    }
    else {
        swprintf(line, 128, L"%s %s%.2f km", label, sign, distanceKm);
    }
    return line;
}

static void OnPaint(State& s) {
    EnsureRT(s);
    if (!s.rt) return;
    s.rt->BeginDraw();

    // Apply global scaling to the render target to match Windows scaling
    // This allows us to use logical DIPs in all Draw calls.
    s.rt->SetTransform(D2D1::Matrix3x2F::Scale(s.dpiScale, s.dpiScale));

    RECT rc; GetClientRect(s.hwnd, &rc);
    float dipBottom = (float)rc.bottom / s.dpiScale;
    float dipRight = (float)rc.right / s.dpiScale;
    float dipOffset = (s.tracks.size() > 1) ? ((float)s.sidebarWidth / s.dpiScale) : 0.0f;

    D2D1_RECT_F mapArea = D2D1::RectF(dipOffset, 0, dipRight, dipBottom);
    s.rt->PushAxisAlignedClip(mapArea, D2D1_ANTIALIAS_MODE_ALIASED);

    // Convert physical mouse position to DIPs for hit-testing
    D2D1_POINT_2F dipMouse = { (float)s.mousePos.x / s.dpiScale, (float)s.mousePos.y / s.dpiScale };

    s.rt->Clear(D2D1::ColorF(1, 1, 1, 1));
    if (!s.terrain3dActive) {
        if (s.darkMap) s.rt->Clear(D2D1::ColorF(0x152033));
        DrawTiles(s); // Uses dipOffset and dipRight internally
        if (s.darkMap) {
            s.brush->SetColor(D2D1::ColorF(0x061126, 0.56f));
            s.rt->FillRectangle(D2D1::RectF(dipOffset, 0, dipRight, dipBottom - ProfileReservedHeight(s)), s.brush);
        }
        DrawTrack(s); // Uses dipOffset and dipRight internally
        DrawWaypoints(s);
        DrawScale(s);
        POINT pt; GetCursorPos(&pt); ScreenToClient(s.hwnd, &pt); // physical for DrawCoords
        DrawCoords(s, pt);
        DrawAttribution(s);
        if (!s.terrain3dError.empty()) {
            D2D1_RECT_F errorRect = D2D1::RectF(dipOffset + 8.0f, 8.0f,
                                                (std::min)(dipRight - 8.0f, dipOffset + 570.0f), 58.0f);
            FillTextBackdrop(s, errorRect);
            s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::DarkRed));
            const std::wstring message = L"3D view unavailable; using flat 2D. " + s.terrain3dError;
            s.rt->DrawTextW(message.c_str(), (UINT32)message.size(), s.tf, errorRect, s.brush);
        }
    }
    DrawElevationProfile(s);
    DrawSelectedPoint(s);
    DrawMeasureStart(s);

    //Direct Point Access Logic (Tooltips)
    const GpxPoint* hp = nullptr;
    const GpxWaypoint* hw = nullptr; // Pointer for hovered waypoint

    float mapW = dipRight - dipOffset;
    float mapH = dipBottom - ProfileReservedHeight(s);
    float centerY = mapH / 2.0f;

    // 1. Check if the mouse is hovering over a Waypoint (Priority over tracks)
    // We re-calculate this here to avoid adding complex state indices.
    float minSafeDist = 15.0f;
    for (const auto& w : s.waypoints) {
        double px = lon2x(w.lon, s.zoom) - (s.cx - mapW / 2.0) + dipOffset;
        double py = lat2y(w.lat, s.zoom) - (s.cy - centerY);
        float d = std::hypot((float)(dipMouse.x - px), (float)(dipMouse.y - py));
        if (d < minSafeDist) {
            hw = &w;
            break; // Found the closest waypoint
        }
    }

    // 2. If no waypoint is hovered, check if a Track Point is hovered
    if (!hw && s.hoverTrackIdx >= 0 && s.hoverTrackIdx < (int)s.tracks.size()) {
        const auto& t = s.tracks[s.hoverTrackIdx];
        if (s.hoverPointIdx >= 0 && s.hoverPointIdx < (int)t.pts.size()) {
            // Only show hover if the track is currently visible
            if (s.selectedTrack == -1 || s.selectedTrack == s.hoverTrackIdx) {
                hp = &t.pts[s.hoverPointIdx];
            }
        }
    }

    // 3. Render the Tooltip
    if (hw) {
        // --- WAYPOINT LOGIC ---
        //Elevation Profile Vertical Line (Snap-to-Track)
        if (IsPointInElevationProfile(s, dipMouse)) {
            float leftPadding = 50.0f;
            float plotW = ProfilePlotWidth(s, mapW);

            double bestGeoDist = 1e9;
            double snappedProfileDist = -1.0;
            double currentOffset = 0;
            double totalPlotDist = 0;

            // Helper struct for distance calc
            GpxPoint wpPt = { hw->lat, hw->lon, hw->ele };

            for (size_t i = 0; i < s.tracks.size(); ++i) {
                if (s.selectedTrack != -1 && s.selectedTrack != (int)i) continue;

                const auto& t = s.tracks[i];
                totalPlotDist += t.stats.distance;

                // Search for closest point on this track to the waypoint
                for (size_t j = 0; j < t.pts.size(); ++j) {
                    double d = GetDistance(t.pts[j], wpPt);
                    if (d < bestGeoDist) {
                        bestGeoDist = d;
                        snappedProfileDist = currentOffset + t.cumDist[j];
                    }
                }
                currentOffset += t.stats.distance;
            }

            // Draw line if we found a match within 250m and have valid plot dimensions
            if (totalPlotDist > 0 && snappedProfileDist >= 0 && bestGeoDist < 250.0) {
                float hx = dipOffset + leftPadding + (float)(snappedProfileDist / totalPlotDist * plotW);
                s.brush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.5f));
                s.rt->DrawLine(D2D1::Point2F(hx, dipBottom - s.profileHeight),
                    D2D1::Point2F(hx, dipBottom), s.brush, 1.0f);
            }
        }

        //Draw Waypoint Tooltip
        float mx = (float)(lon2x(hw->lon, s.zoom) - (s.cx - mapW / 2.0) + dipOffset);
        float my = (float)(lat2y(hw->lat, s.zoom) - (s.cy - centerY));

        // Draw highlight ring
        s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::OrangeRed));
        s.rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(mx, my), 9.0f, 9.0f), s.brush, 2.0f);

        // Prepare text
        std::wstring tip = hw->name;
        if (tip.empty()) tip = L"Waypoint";
        if (!hw->sym.empty()) tip += L" (" + hw->sym + L")";

        //Append Elevation to tooltip
        wchar_t eleBuf[32];
        swprintf(eleBuf, 32, L" | %.1fm", hw->ele);
        tip += eleBuf;

        // Append localized time if available
        std::wstring timeStr = FormatTimestampLocal(hw->time);
        if (!timeStr.empty()) {
            tip += L"\n" + timeStr;
        }

        // Adjust tooltip height for the extra line
        float rectHeight = timeStr.empty() ? 42.0f : 64.0f;
        D2D1_RECT_F tipR = D2D1::RectF((float)dipMouse.x + 15.0f, (float)dipMouse.y - rectHeight, (float)dipMouse.x + 280.0f, (float)dipMouse.y + 4.0f);

        // Draw white background for text for readability
        FillTextBackdrop(s, tipR);
        s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::Black));
        s.rt->DrawTextW(tip.c_str(), (UINT32)tip.size(), s.tf, tipR, s.brush);
    }
    else if (hp) {
        // Existing Track Point Tooltip Logic
        float mx = (float)(lon2x(hp->lon, s.zoom) - (s.cx - mapW / 2.0) + dipOffset);
        float my = (float)(lat2y(hp->lat, s.zoom) - (s.cy - centerY));

        const float hoverRadius = s.opt.hoverCircleRadius;
        const D2D1_ELLIPSE hoverMarker = D2D1::Ellipse(D2D1::Point2F(mx, my), hoverRadius, hoverRadius);
        s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::White, 0.5f));
        s.rt->FillEllipse(hoverMarker, s.brush);
        s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::Red));
        s.rt->DrawEllipse(hoverMarker, s.brush, 2.0f);

        float hx = 0;
        if (ProfilePointX(s, s.hoverTrackIdx, s.hoverPointIdx, hx)) {
            s.brush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.5f));
            s.rt->DrawLine(D2D1::Point2F(hx, dipBottom - s.profileHeight), D2D1::Point2F(hx, dipBottom), s.brush, 1.0f);
            if (s.opt.showMeasureFromHereMenuOption) {
                const auto& t = s.tracks[(size_t)s.hoverTrackIdx];
                const double distanceKm = (t.cumDist[s.hoverPointIdx] - t.cumDist[MeasureStartIndex(s, s.hoverTrackIdx)]) / 1000.0;
                wchar_t profileBuf[32];
                swprintf(profileBuf, 32, L"%.2f km", distanceKm);
                const float labelW = 80.0f;
                const float labelX = (hx + 4.0f + labelW > dipRight) ? hx - 4.0f - labelW : hx + 4.0f; // flip left at the right edge
                const D2D1_RECT_F labelR = D2D1::RectF(labelX, dipBottom - s.profileHeight + 2.0f, labelX + labelW, dipBottom - s.profileHeight + 20.0f);
                FillTextBackdrop(s, labelR);
                s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::Black));
                s.rt->DrawTextW(profileBuf, (UINT32)wcslen(profileBuf), s.tf, labelR, s.brush);
            }
        }

        wchar_t hoverBuf[128];
        std::wstring timeStr = FormatTimestampLocal(hp->time);

        double currentSpeed = 0.0;

        if (s.hoverTrackIdx >= 0 && s.hoverTrackIdx < (int)s.tracks.size()) {
            const auto& t = s.tracks[s.hoverTrackIdx];
            // Ensure index safety
            if (s.hoverPointIdx >= 0 && s.hoverPointIdx < (int)t.speed.size()) {
                currentSpeed = t.speed[s.hoverPointIdx];
            }
        }

        // Display elevation and speed, adding the localized date/time on the third line if available.
        if (!timeStr.empty()) {
            swprintf(hoverBuf, 128, L"%.1f m\n%.1f km/h\n%s", hp->ele, currentSpeed, timeStr.c_str());
        }
        else {
            swprintf(hoverBuf, 128, L"%.1f m\n%.1f km/h", hp->ele, currentSpeed);
        }

        // Adjust tooltip rectangle height based on the presence of the time string.
        float rectHeight = timeStr.empty() ? 42.0f : 64.0f;
        float rectWidth = timeStr.empty() ? 120.0f : 220.0f;

        // Distance and riding time from the measure point (or the track start if none is set
        // on this track); both are negative before the measure point.
        std::wstring tipText = hoverBuf;
        if (s.opt.showMeasureFromHereMenuOption) {
            tipText += L"\n" + MeasureLine(s, s.hoverTrackIdx, s.hoverPointIdx);
            rectHeight += 22.0f; // one extra line, same step as the original (42 -> 64)

            // Widen (never narrow) the tooltip if the text needs more room than the fixed width.
            IDWriteTextLayout* layout = nullptr;
            if (SUCCEEDED(s.dwrite->CreateTextLayout(tipText.c_str(), (UINT32)tipText.size(), s.tf, 1000.0f, 1000.0f, &layout))) {
                DWRITE_TEXT_METRICS metrics{};
                layout->GetMetrics(&metrics);
                rectWidth = (std::max)(rectWidth, 15.0f + metrics.widthIncludingTrailingWhitespace + 8.0f); // 15 = tooltip offset from the cursor
                layout->Release();
            }
        }

        const float left = dipMouse.x + rectWidth <= dipRight ? dipMouse.x + 15.f :
            (std::max)(dipOffset, dipMouse.x - rectWidth);
        const float top = (std::max)(0.f, dipMouse.y - rectHeight);
        D2D1_RECT_F tipR = D2D1::RectF(left, top, left + rectWidth - 15.f, top + rectHeight + 4.f);
        FillTextBackdrop(s, tipR);
        s.brush->SetColor(D2D1::ColorF(D2D1::ColorF::Black));

        s.rt->DrawTextW(tipText.c_str(), (UINT32)tipText.size(), s.tf, tipR, s.brush);
    }

    s.rt->PopAxisAlignedClip();
    s.rt->EndDraw();
}

static void OnSize(State& s, int w, int h) {
    // Layout logic for the Sidebar
    if (s.tracks.size() > 1) {
        // Ensure sidebarWidth remains within sensible bounds during resizing
        s.sidebarWidth = std::clamp(s.sidebarWidth, MinSidebarWidthPx(s), MaxSidebarWidthPx(s, w));

        if (!s.hwndList) {
            s.hwndList = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"",
                WS_CHILD | WS_VISIBLE | LBS_NOTIFY | WS_VSCROLL,
                0, 0, s.sidebarWidth, h, s.hwnd, (HMENU)101, g_hInst, NULL);
            UpdateSidebarContent(s);
        }
        MoveWindow(s.hwndList, 0, 0, s.sidebarWidth, h, TRUE);
        if (s.rt) s.rt->Resize(D2D1::SizeU(w, h));
    }
    else {
        if (s.rt) s.rt->Resize(D2D1::SizeU(w, h));
    }
    Update3DLayout(s);
}

static bool FindProfilePointAtX(const State& s, float dipX, int& trackIndex, int& pointIndex) {
    RECT rc{};
    GetClientRect(s.hwnd, &rc);
    const float dipRight = (float)rc.right / s.dpiScale;
    const float dipOffset = s.tracks.size() > 1 ? (float)s.sidebarWidth / s.dpiScale : 0.0f;
    const float plotWidth = ProfilePlotWidth(s, dipRight - dipOffset);
    if (plotWidth <= 0.0f) return false;

    double totalDistance = 0.0;
    for (size_t i = 0; i < s.tracks.size(); ++i) {
        if (s.selectedTrack == -1 || s.selectedTrack == (int)i) totalDistance += s.tracks[i].stats.distance;
    }
    if (totalDistance <= 0.0) return false;

    const double targetDistance = ((double)dipX - dipOffset - 50.0) / plotWidth * totalDistance;
    if (targetDistance < 0.0 || targetDistance > totalDistance) return false;

    double accumulated = 0.0;
    for (size_t i = 0; i < s.tracks.size(); ++i) {
        if (s.selectedTrack != -1 && s.selectedTrack != (int)i) continue;
        const auto& track = s.tracks[i];
        if (targetDistance <= accumulated + track.stats.distance) {
            const double localDistance = targetDistance - accumulated;
            const auto it = std::lower_bound(track.cumDist.begin(), track.cumDist.end(), localDistance);
            if (it == track.cumDist.end()) return false;
            trackIndex = (int)i;
            pointIndex = (int)std::distance(track.cumDist.begin(), it);
            return pointIndex >= 0 && pointIndex < (int)track.pts.size();
        }
        accumulated += track.stats.distance;
    }
    return false;
}

static void SelectRange(State& s, int track, int point, bool ctrl) {
    // Holding Ctrl for both clicks still completes a range on the same track.
    if (ctrl && (!s.range.pending() || s.range.track != track)) {
        SetTrackRange(s, {track, point, -1});
        if (s.opt.showMeasureFromHereMenuOption) {
            s.measureTrackIdx = track;
            s.measurePointIdx = point;
            Sync3DMeasurePoint(s);
        }
    } else if (s.range.pending()) {
        if (s.range.track != track || point == s.range.first) return;
        SetTrackRange(s, {track, (std::min)(s.range.first, point), (std::max)(s.range.first, point)});
        InvalidateRect(s.hwnd, nullptr, FALSE);
        UpdateWindow(s.hwnd);
        ShowTrackInfoDialog(s);
    } else {
        SetTrackRange(s, {});
    }
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

static void OnMouse(State& s, UINT msg, WPARAM wParam, LPARAM lParam) {
    // Single GetClientRect at the top level of the function for efficiency and consistency
    RECT rc; GetClientRect(s.hwnd, &rc);
    float dipRight = (float)rc.right / s.dpiScale;
    float dipBottom = (float)rc.bottom / s.dpiScale;
    float dipOffset = (s.tracks.size() > 1) ? ((float)s.sidebarWidth / s.dpiScale) : 0.0f;
    float dipMapW = dipRight - dipOffset;

    POINT mouse = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
    D2D1_POINT_2F dipMouse = { (float)mouse.x / s.dpiScale, (float)mouse.y / s.dpiScale };

    // STORE PHYSICAL for OnPaint
    s.mousePos = mouse;

    switch (msg) {
    case WM_LBUTTONDOWN: {
        if (s.tracks.size() > 1 && std::abs(mouse.x - s.sidebarWidth) < (int)(7.0f * s.dpiScale + 0.5f)) {
            SetFocus(s.hwnd); // Ensure we have focus
            s.resizingSidebar = true;
            SetCapture(s.hwnd);
            break;
        }

        if (dipMouse.x < dipOffset) break;

        float measureX = 0.0f;
        if (!(wParam & MK_CONTROL) && !s.range.pending() && IsPointInElevationProfile(s, dipMouse) &&
            ProfilePointX(s, s.measureTrackIdx, s.measurePointIdx, measureX) &&
            std::abs(dipMouse.x - measureX) <= 5.0f) { // grab tolerance in DIP
            SetFocus(s.hwnd);
            s.draggingMeasure = true;
            SetCapture(s.hwnd);
            break;
        }

        if (IsPointInElevationProfile(s, dipMouse)) {
            int trackIndex = -1, pointIndex = -1;
            if (FindProfilePointAtX(s, dipMouse.x, trackIndex, pointIndex)) {
                if ((wParam & MK_CONTROL) || s.range.pending()) {
                    SelectRange(s, trackIndex, pointIndex, (wParam & MK_CONTROL) != 0);
                    break;
                }
                SetTrackRange(s, {});
                s.selectedPointTrackIdx = trackIndex;
                s.selectedPointIdx = pointIndex;
                s.selectedPointGuideVisible = true;
                s.hoverTrackIdx = trackIndex;
                s.hoverPointIdx = pointIndex;
                double lon, lat;
                if (s.terrain3dActive && s.terrain3d && TrackPointLonLat(s, trackIndex, pointIndex, lon, lat)) {
                    s.terrain3d->HighlightPoint(trackIndex, pointIndex, lon, lat, false);
                }
                InvalidateRect(s.hwnd, nullptr, FALSE);
            }
            break;
        }

        // 2. Map Panning Initiation
        SetFocus(s.hwnd);
        if ((wParam & MK_CONTROL) || s.range.pending()) {
            double best = 12;
            int track = -1, point = -1;
            const float centerY = (dipBottom - ProfileReservedHeight(s)) / 2;
            for (int ti = (int)s.tracks.size()-1; ti >= 0; --ti) {
                if (s.selectedTrack >= 0 && ti != s.selectedTrack) continue;
                if (!(wParam & MK_CONTROL) && ti != s.range.track) continue;
                const auto& pts = s.tracks[ti].pts;
                for (int i = 0; i < (int)pts.size(); ++i) {
                    double x = lon2x(pts[i].lon, s.zoom)-s.cx+dipMapW/2+dipOffset;
                    double y = lat2y(pts[i].lat, s.zoom)-s.cy+centerY;
                    double distance = std::hypot(x-dipMouse.x, y-dipMouse.y);
                    if (distance < best) {
                        best = distance;
                        track = ti;
                        point = i;
                    }
                }
            }
            if (track >= 0) {
                SelectRange(s, track, point, (wParam & MK_CONTROL) != 0);
                break;
            }
        }
        s.panning = true;
        s.panStart = { (LONG)dipMouse.x, (LONG)dipMouse.y }; // Store DIP for logic
        s.panCx = s.cx;
        s.panCy = s.cy;
        SetCapture(s.hwnd);
        break;
    }
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT tracking{ sizeof(tracking), TME_LEAVE, s.hwnd, 0 };
        TrackMouseEvent(&tracking);
        s.hoverTrackIdx = -1;
        s.hoverPointIdx = -1;
        // Real mouse movement is live interaction, which always supersedes the
        // one-time view-switch handoff guide (mirrors TERRAIN3D_HOVER_MSG's handling
        // in the 3D view) — regardless of whether it lands on a new track point.
        s.selectedPointGuideVisible = false;

        if (s.resizingSidebar) {
            s.sidebarWidth = std::clamp((int)mouse.x, MinSidebarWidthPx(s), MaxSidebarWidthPx(s, rc.right));
            OnSize(s, rc.right, rc.bottom);
            InvalidateRect(s.hwnd, NULL, FALSE);
            break;
        }

        if (s.panning) {
            // Delta is DIP
            s.cx = s.panCx - (double)(dipMouse.x - (float)s.panStart.x);
            s.cy = s.panCy - (double)(dipMouse.y - (float)s.panStart.y);
            InvalidateRect(s.hwnd, NULL, FALSE);
            break;
        }

        if (s.draggingMeasure) {
            int trackIndex = -1, pointIndex = -1;
            if (FindProfilePointAtX(s, dipMouse.x, trackIndex, pointIndex)) {
                SetTrackRange(s, {});
                s.measureTrackIdx = trackIndex;
                s.measurePointIdx = pointIndex;
                s.hoverTrackIdx = trackIndex;
                s.hoverPointIdx = pointIndex;
                Sync3DMeasurePoint(s);
            }
            InvalidateRect(s.hwnd, NULL, FALSE);
            break;
        }
        if (IsPointInElevationProfile(s, dipMouse)) {
            float leftPadding = 50.0f;
            float plotW = ProfilePlotWidth(s, dipMapW);
            double plotTotalDist = 0;
            for (size_t i = 0; i < s.tracks.size(); ++i) {
                if (s.selectedTrack == -1 || s.selectedTrack == (int)i) plotTotalDist += s.tracks[i].stats.distance;
            }

            double targetDist = ((double)dipMouse.x - (double)dipOffset - (double)leftPadding) / (double)plotW * plotTotalDist;

            if (targetDist >= 0 && targetDist <= plotTotalDist) {
                double curAccumulated = 0;
                for (size_t i = 0; i < s.tracks.size(); ++i) {
                    if (s.selectedTrack == -1 || s.selectedTrack == (int)i) {
                        const auto& t = s.tracks[i];
                        if (targetDist <= curAccumulated + t.stats.distance) {
                            double localDist = targetDist - curAccumulated;
                            for (size_t j = 0; j < t.pts.size(); ++j) {
                                if (t.cumDist[j] >= localDist) {
                                    s.hoverTrackIdx = (int)i;
                                    s.hoverPointIdx = (int)j;
                                    break;
                                }
                            }
                            break;
                        }
                        curAccumulated += t.stats.distance;
                    }
                }
            }
            double lon, lat;
            if (s.terrain3dActive && s.terrain3d) {
                if (s.hoverTrackIdx >= 0 && s.hoverPointIdx >= 0 &&
                    TrackPointLonLat(s, s.hoverTrackIdx, s.hoverPointIdx, lon, lat)) {
                    s.terrain3d->HighlightPoint(s.hoverTrackIdx, s.hoverPointIdx, lon, lat, false);
                } else {
                    s.terrain3d->ClearHighlight();
                }
            }
        }
        else if (dipMouse.x >= dipOffset) {
            float minSafeDist = 15.0f; // Threshold in pixels
            float mapH = dipBottom - ProfileReservedHeight(s);
            float centerY = mapH / 2.0f;
            float halfMapW = dipMapW / 2.0f;

            s.hoverTrackIdx = -1;
            s.hoverPointIdx = -1;

            //Check for Waypoint Hover (Highest Priority)
            int hoverWptIdx = -1;
            for (size_t i = 0; i < s.waypoints.size(); ++i) {
                const auto& w = s.waypoints[i];
                double px = lon2x(w.lon, s.zoom) - (s.cx - halfMapW) + dipOffset;
                double py = lat2y(w.lat, s.zoom) - (s.cy - centerY);
                float d = std::hypot((float)(dipMouse.x - px), (float)(dipMouse.y - py));
                if (d < minSafeDist) {
                    minSafeDist = d;
                    hoverWptIdx = (int)i;
                }
            }

            // Iterate in reverse to detect the 'top-most' rendered tracks first
            for (int tIdx = (int)s.tracks.size() - 1; tIdx >= 0; --tIdx) {
                if (s.selectedTrack == -1 || s.selectedTrack == tIdx) {
                    const auto& pts = s.tracks[tIdx].pts;
                    for (size_t i = 0; i < pts.size(); ++i) {
                        // Project exactly as in DrawTrack to ensure pixel alignment
                        double px = lon2x(pts[i].lon, s.zoom) - (s.cx - halfMapW) + dipOffset;
                        double py = lat2y(pts[i].lat, s.zoom) - (s.cy - centerY);

                        float d = std::hypot((float)(dipMouse.x - px), (float)(dipMouse.y - py));
                        if (d < minSafeDist) {
                            minSafeDist = d;
                            s.hoverTrackIdx = tIdx;
                            s.hoverPointIdx = (int)i;
                        }
                    }
                }
            }
        }
        InvalidateRect(s.hwnd, nullptr, FALSE);
        break;
    }
    case WM_LBUTTONUP: {
        if (s.panning && s.range.track >= 0 &&
            std::abs(dipMouse.x-s.panStart.x) < 3 && std::abs(dipMouse.y-s.panStart.y) < 3)
            SetTrackRange(s, {});
        if (s.resizingSidebar || s.panning || s.draggingMeasure) {
            s.draggingMeasure = false;
            s.resizingSidebar = false;
            s.panning = false;
            if (GetCapture() == s.hwnd) {
                ReleaseCapture();
            }
            InvalidateRect(s.hwnd, nullptr, FALSE);
        }
        s.resizingSidebar = false;
        break;
    }
    case WM_MOUSEWHEEL: {
        auto _mouse = POINT{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        if (!ScreenToClient(s.hwnd, &_mouse)) break;
        D2D1_POINT_2F dipWheelMouse = { (float)_mouse.x / s.dpiScale, (float)_mouse.y / s.dpiScale };
        s.mousePos = _mouse;
        if (dipWheelMouse.x < dipOffset) break;

        // Smoother/Slower zooming logic
        // Accumulate delta to handle high-precision touchpads/mice and slow down zoom
        s.wheelAccumulator += GET_WHEEL_DELTA_WPARAM(wParam);

        // Only trigger zoom if we have accumulated enough delta (standard 120 units)
        const int threshold = WHEEL_DELTA;
        if (std::abs(s.wheelAccumulator) < threshold) break;

        // Determine how many steps to zoom (usually 1 or -1)
        const int steps = s.wheelAccumulator / threshold;
        // Keep remainder for next event
        s.wheelAccumulator %= threshold;

        const int nz = std::clamp(s.zoom + steps, 3, 19);
        if (nz == s.zoom) break;

        // Fixed projection for Zoom-at-Mouse-Point using DIPs
        float mapH = dipBottom - ProfileReservedHeight(s);
        float centerY = mapH / 2.0f;

        const double beforeX = s.cx - (double)dipMapW * 0.5 + (double)(dipWheelMouse.x - dipOffset);
        const double beforeY = s.cy - (double)centerY + (double)dipWheelMouse.y;

        const double lon = x2lon(beforeX, s.zoom);
        const double lat = y2lat(beforeY, s.zoom);
        s.zoom = nz;

        const double afterX = lon2x(lon, s.zoom);
        const double afterY = lat2y(lat, s.zoom);
        s.cx += (afterX - beforeX);
        s.cy += (afterY - beforeY);

        s.hoverTrackIdx = -1; // Invalidate hover on zoom
        s.hoverPointIdx = -1;
        InvalidateRect(s.hwnd, nullptr, FALSE);
        break;
    }
    }
}

static bool CopyListerViewToClipboard(State& s) {
    if (!s.hwnd || !s.wic) return false;

    RECT rc{};
    if (!GetClientRect(s.hwnd, &rc)) return false;

    const int width = rc.right - rc.left;
    const int height = rc.bottom - rc.top;
    if (width <= 0 || height <= 0) return false;

    POINT origin{ 0, 0 };
    if (!ClientToScreen(s.hwnd, &origin)) return false;

    HDC screenDc = GetDC(nullptr);
    if (!screenDc) return false;

    HDC memDc = CreateCompatibleDC(screenDc);
    if (!memDc) {
        ReleaseDC(nullptr, screenDc);
        return false;
    }

    HBITMAP bitmap = CreateCompatibleBitmap(screenDc, width, height);
    if (!bitmap) {
        DeleteDC(memDc);
        ReleaseDC(nullptr, screenDc);
        return false;
    }

    HGDIOBJ oldBitmap = SelectObject(memDc, bitmap);
    const BOOL copied = BitBlt(memDc, 0, 0, width, height, screenDc, origin.x, origin.y, SRCCOPY);
    SelectObject(memDc, oldBitmap);
    DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);

    if (!copied) {
        DeleteObject(bitmap);
        return false;
    }

    IWICBitmap* wicBitmap = nullptr;
    HRESULT hr = s.wic->CreateBitmapFromHBITMAP(bitmap, nullptr, WICBitmapIgnoreAlpha, &wicBitmap);
    DeleteObject(bitmap);
    if (FAILED(hr) || !wicBitmap) return false;

    IStream* stream = nullptr;
    hr = CreateStreamOnHGlobal(nullptr, FALSE, &stream);
    if (FAILED(hr) || !stream) {
        wicBitmap->Release();
        return false;
    }

    IWICBitmapEncoder* encoder = nullptr;
    IWICBitmapFrameEncode* frame = nullptr;
    IPropertyBag2* props = nullptr;
    HGLOBAL pngData = nullptr;

    hr = s.wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (SUCCEEDED(hr)) hr = encoder->Initialize(stream, WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = encoder->CreateNewFrame(&frame, &props);
    if (SUCCEEDED(hr)) hr = frame->Initialize(props);
    if (SUCCEEDED(hr)) hr = frame->SetSize((UINT)width, (UINT)height);
    if (SUCCEEDED(hr)) {
        WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
        hr = frame->SetPixelFormat(&format);
    }
    if (SUCCEEDED(hr)) hr = frame->WriteSource(wicBitmap, nullptr);
    if (SUCCEEDED(hr)) hr = frame->Commit();
    if (SUCCEEDED(hr)) hr = encoder->Commit();
    if (SUCCEEDED(hr)) hr = GetHGlobalFromStream(stream, &pngData);

    if (props) props->Release();
    if (frame) frame->Release();
    if (encoder) encoder->Release();
    stream->Release();
    wicBitmap->Release();

    if (FAILED(hr) || !pngData) return false;

    const UINT pngFormat = RegisterClipboardFormatW(L"PNG");
    if (pngFormat == 0) {
        GlobalFree(pngData);
        return false;
    }

    if (!OpenClipboard(s.hwnd)) {
        GlobalFree(pngData);
        return false;
    }

    EmptyClipboard();
    if (!SetClipboardData(pngFormat, pngData)) {
        CloseClipboard();
        GlobalFree(pngData);
        return false;
    }

    CloseClipboard();
    return true;
}

static void OnKey(State& s, WPARAM vk, LPARAM forwardedModifiers = -1) {
    const bool shiftPressed = forwardedModifiers >= 0
        ? (forwardedModifiers & TERRAIN3D_MOD_SHIFT) != 0
        : (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool controlPressed = forwardedModifiers >= 0
        ? (forwardedModifiers & TERRAIN3D_MOD_CONTROL) != 0
        : (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (vk == 'D' || vk == 'd') {
        Toggle3DView(s);
        return;
    }
    if (vk == 'I' || vk == 'i') { // Track summary dialog
        if (!s.loadError.empty()) return;
        ShowTrackInfoDialog(s);
        return;
    }

    if (vk == 'T' || vk == 't') { // Cycle map style; Shift reverses direction
        const int direction = shiftPressed ? -1 : 1;
        ApplyMapTypeIndex(s, s.currentMapTypeIndex + direction);
        return;
    }
    if (vk == 'F' || vk == 'f') { // Fit to Window
        if (s.terrain3dActive && s.terrain3d) s.terrain3d->FitTrack();
        else FitToWindow(s);
        InvalidateRect(s.hwnd, NULL, FALSE);
        return;
    }
    if ((vk == 'C' || vk == 'c' || vk == VK_INSERT) && controlPressed) { // Copy current view
        CopyListerViewToClipboard(s);
        return;
    }
    if (vk == 'E' || vk == 'e' || vk == 'A' || vk == 'a') { // Toggle Elevation Profile
        s.showElevationProfile = !s.showElevationProfile;
        Update3DLayout(s);
        InvalidateRect(s.hwnd, NULL, FALSE);
        return;
    }
    if (vk == 'V' || vk == 'v') { // Toggle Speed Profile
        s.showSpeedProfile = !s.showSpeedProfile;
        s.opt.showSpeedProfile = s.showSpeedProfile;
        SaveOptionBool(L"showSpeedProfile", s.showSpeedProfile);
        Update3DLayout(s);
        InvalidateRect(s.hwnd, NULL, FALSE);
        return;
    }

    if (vk == 'S' || vk == 's') { // Toggle slope colouring
        s.showSlopeColouringOnTrack = !s.showSlopeColouringOnTrack;
        if (s.terrain3dActive && s.terrain3d) s.terrain3d->SetSlopeColouring(s.showSlopeColouringOnTrack);
        InvalidateRect(s.hwnd, NULL, FALSE);
        return;
    }
    if (vk == 'M') {
        s.tiles = !s.tiles;
        if (s.terrain3dActive) Refresh3DView(s);
        InvalidateRect(s.hwnd, NULL, FALSE);
    }
    else if (vk == 'G') {
        s.showGridWhenNoTiles = !s.showGridWhenNoTiles;
        InvalidateRect(s.hwnd, NULL, FALSE);
    }
    else if (vk == VK_OEM_PLUS || vk == VK_ADD) {
        POINT pt = s.mousePos;
        ClientToScreen(s.hwnd, &pt);
        SendMessageW(s.hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), MAKELPARAM((SHORT)pt.x, (SHORT)pt.y));
    }
    else if (vk == VK_OEM_MINUS || vk == VK_SUBTRACT) {
        POINT pt = s.mousePos;
        ClientToScreen(s.hwnd, &pt);
        SendMessageW(s.hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), MAKELPARAM((SHORT)pt.x, (SHORT)pt.y));
    }
    else if (vk == VK_LEFT) { s.cx -= 50; InvalidateRect(s.hwnd, NULL, FALSE); }
    else if (vk == VK_RIGHT) { s.cx += 50; InvalidateRect(s.hwnd, NULL, FALSE); }
    else if (vk == VK_UP) { s.cy -= 50; InvalidateRect(s.hwnd, NULL, FALSE); }
    else if (vk == VK_DOWN) { s.cy += 50; InvalidateRect(s.hwnd, NULL, FALSE); }
}

// UpdateSidebarContent updated to use real track names from GPX
static void UpdateSidebarContent(State& s) {
    if (!s.hwndList) return;
    SendMessage(s.hwndList, LB_RESETCONTENT, 0, 0);
    SendMessage(s.hwndList, LB_ADDSTRING, 0, (LPARAM)L"--- All Tracks ---");
    for (size_t i = 0; i < s.tracks.size(); ++i) {
        wchar_t buf[64];
        if (!s.tracks[i].name.empty()) {
            (void)lstrcpynW(buf, s.tracks[i].name.c_str(), 64);
        }
        else {
            swprintf(buf, 64, L"Track %zu", i + 1);
        }
        SendMessage(s.hwndList, LB_ADDSTRING, 0, (LPARAM)buf);
    }
    SendMessage(s.hwndList, LB_SETCURSEL, 0, 0); // Default on "All"
}

// Handle sidebar selection changes
static void OnSidebarSelChange(State& s) {
    int sel = (int)SendMessage(s.hwndList, LB_GETCURSEL, 0, 0);
    SetTrackRange(s, {});
    s.selectedTrack = sel - 1;
    s.hoverTrackIdx = -1; // Clear hover state on selection change
    s.hoverPointIdx = -1;
    if (s.terrain3dActive && s.terrain3d) s.terrain3d->SelectTrack(s.selectedTrack);
    Sync3DMeasurePoint(s);
    InvalidateRect(s.hwnd, nullptr, FALSE);
    if (s.terrain3dActive && s.terrain3d) s.terrain3d->Focus();
    else SetFocus(s.hwnd);
}

// Map view helpers for context menu hit-testing.
static bool GetMapViewClientRect(const State& s, RECT& outRc) {
    if (!s.hwnd) {
        return false;
    }

    RECT rcClient{};
    if (!GetClientRect(s.hwnd, &rcClient)) {
        return false;
    }
    int sidebarOffset = 0;
    if (s.tracks.size() > 1) {
        sidebarOffset = s.sidebarWidth;
    }

    outRc.left = sidebarOffset;
    outRc.top = 0;
    outRc.right = rcClient.right;
    outRc.bottom = rcClient.bottom;

    if (IsProfileVisible(s)) {
        outRc.bottom -= (LONG)(s.profileHeight * s.dpiScale);
    }

    if (outRc.left < 0) {
        outRc.left = 0;
    }

    if (outRc.bottom < outRc.top) {
        outRc.bottom = outRc.top;
    }

    return true;
}

// Returns true only when the point is inside the map drawing area.
static bool IsClientPointInMapView(const State& s, const POINT& clientPt) {
    RECT mapRc{};
    if (!GetMapViewClientRect(s, mapRc)) {
        return false;
    }
    if (PtInRect(&mapRc, clientPt) == 0) {
        return false;
    }
    return true;
}

static std::wstring JsonEscape(const std::wstring& value) {
    std::wstring escaped;
    escaped.reserve(value.size() + 16);
    for (wchar_t ch : value) {
        switch (ch) {
            case L'\\': escaped += L"\\\\"; break;
            case L'\"': escaped += L"\\\""; break;
            case L'\r': escaped += L"\\r"; break;
            case L'\n': escaped += L"\\n"; break;
            case L'\t': escaped += L"\\t"; break;
            default:
                if (ch < 0x20) {
                    wchar_t code[8]{};
                    swprintf_s(code, L"\\u%04X", (unsigned int)ch);
                    escaped += code;
                }
                else {
                    escaped += ch;
                }
                break;
        }
    }
    return escaped;
}

static std::wstring EffectiveTerrainProvider(const Options& options) {
    std::wstring provider = TrimLower(options.terrainProvider);
    return provider == L"maptiler" ? L"maptiler" : L"terrarium";
}

static std::wstring EffectiveTerrainEndpoint(const Options& options) {
    const std::wstring provider = EffectiveTerrainProvider(options);
    std::wstring endpoint = provider == L"maptiler"
        ? options.mapTilerTerrainEndpoint
        : options.terrariumTerrainEndpoint;
    if (provider == L"maptiler") ReplaceAll(endpoint, L"{key}", options.mapTilerApiKey);
    return endpoint;
}

static std::wstring BuildTerrain3DPayload(const State& s, bool preserveViewport = false) {
#ifdef _WIN64
    constexpr size_t totalPointBudget = 24000;
#else
    constexpr size_t totalPointBudget = 12000;
#endif
    size_t totalPoints = 0;
    for (const auto& track : s.tracks) totalPoints += track.pts.size();

    const std::wstring provider = EffectiveTerrainProvider(s.opt);
    const std::wstring terrainEndpoint = EffectiveTerrainEndpoint(s.opt);
    const std::wstring basemapEndpoint = CurrentMapEndpoint(s);
    const double centerLon = x2lon(s.cx, s.zoom);
    const double centerLat = y2lat(s.cy, s.zoom);

    std::wostringstream json;
    json.imbue(std::locale::classic());
    json << std::setprecision(8)
         << L"{\"model\":" << s.opt.preferred3dModel
         << L",\"provider\":\"" << JsonEscape(provider) << L"\""
         << L",\"terrainUrl\":\"" << JsonEscape(terrainEndpoint) << L"\""
         << L",\"basemapUrl\":\"" << JsonEscape(basemapEndpoint) << L"\""
         << L",\"attribution\":\"" << JsonEscape(s.cache ? s.cache->Attribution() : L"") << L"\""
         << L",\"exaggeration\":" << s.opt.terrainExaggeration
         << L",\"lineWidth\":" << s.trackLineWidth
         << L",\"selectionColor\":\"" << JsonEscape(s.opt.selectionColor) << L"\""
         << L",\"hoverRadius\":" << s.opt.hoverCircleRadius
         << L",\"slopeEnabled\":" << (s.showSlopeColouringOnTrack ? L"true" : L"false")
         << L",\"tilesEnabled\":" << (s.tiles ? L"true" : L"false")
         << L",\"preserveViewport\":" << (preserveViewport ? L"true" : L"false")
         << L",\"selectedTrack\":" << s.selectedTrack
         << L",\"name\":\"" << JsonEscape(TrackDisplayName(s, -1)) << L"\""
         << L",\"center\":[" << centerLon << L"," << centerLat << L"]"
         << L",\"zoom\":" << s.zoom << L",\"tracks\":[";

    for (size_t ti = 0; ti < s.tracks.size(); ++ti) {
        if (ti) json << L",";
        const auto& track = s.tracks[ti];
        const size_t proportionalBudget = totalPoints == 0
            ? track.pts.size()
            : (std::max<size_t>)(2, totalPointBudget * track.pts.size() / totalPoints);
        const size_t step = track.pts.size() > proportionalBudget
            ? (track.pts.size() + proportionalBudget - 1) / proportionalBudget
            : 1;
        // Derive the card and summit from original samples before decimation.
        TrackTiming timing;
        for (size_t i = 1; i < track.pts.size(); ++i)
            timing.add(track.pts[i-1].time, track.pts[i].time,
                       track.cumDist[i] - track.cumDist[i-1], s.opt.timeGapThresholdSec);
        json << L"{\"name\":\"" << JsonEscape(TrackDisplayName(s, (int)ti))
             << L"\",\"distance\":" << track.stats.distance
             << L",\"ascent\":" << track.stats.ascent << L",\"descent\":" << track.stats.descent
             << L",\"moving\":" << timing.moving << L",\"elapsed\":" << timing.elapsed
             << L",\"timedDistance\":" << timing.timedDistance;
        const size_t peak = HighestPointIndex(track);
        if (peak < track.pts.size()) {
            const auto& pt = track.pts[peak];
            json << L",\"peak\":[" << pt.lon << L"," << pt.lat << L"," << pt.ele << L"]";
        }
        json << L",\"points\":[";
        bool firstPoint = true;
        for (size_t pi = 0; pi < track.pts.size(); pi += step) {
            if (!firstPoint) json << L",";
            firstPoint = false;
            const auto& point = track.pts[pi];
            const double speed = pi < track.speed.size() ? track.speed[pi] : -1.0;
            json << std::setprecision(8) << L"[" << point.lon << L"," << point.lat << L"," << point.ele
                 << L"," << speed << L"," << pi << L"," << std::fixed << std::setprecision(3) << point.time
                 << std::defaultfloat << L"]";
        }
        if (track.pts.size() > 1 && ((track.pts.size() - 1) % step) != 0) {
            const size_t pi = track.pts.size() - 1;
            const auto& point = track.pts[pi];
            const double speed = pi < track.speed.size() ? track.speed[pi] : -1.0;
            if (!firstPoint) json << L",";
            json << std::setprecision(8) << L"[" << point.lon << L"," << point.lat << L"," << point.ele
                 << L"," << speed << L"," << pi << L"," << std::fixed << std::setprecision(3) << point.time
                 << std::defaultfloat << L"]";
        }
        json << L"]}";
    }

    json << L"],\"waypoints\":[";
    const size_t waypointCount = (std::min<size_t>)(s.waypoints.size(), 2000);
    for (size_t i = 0; i < waypointCount; ++i) {
        if (i) json << L",";
        const auto& waypoint = s.waypoints[i];
        json << std::setprecision(8) << L"[" << waypoint.lon << L"," << waypoint.lat << L"," << waypoint.ele
             << L",\"" << JsonEscape(waypoint.name) << L"\",\"" << JsonEscape(waypoint.sym) << L"\"]";
    }
    json << L"]}";
    return json.str();
}

static void Update3DLayout(State& s) {
    if (!s.terrain3d) return;
    RECT mapRect{};
    if (GetMapViewClientRect(s, mapRect)) s.terrain3d->Resize(mapRect);
}

static bool CanActivate3D(const State& s, std::wstring& error) {
    if (s.tracks.empty()) {
        error = L"No track is available for 3D rendering.";
        return false;
    }
    if (s.opt.preferred3dModel == 2) {
        const std::wstring provider = EffectiveTerrainProvider(s.opt);
        const std::wstring endpoint = EffectiveTerrainEndpoint(s.opt);
        if (endpoint.empty()) {
            error = L"The terrain endpoint is empty in GPXLister.ini.";
            return false;
        }
        if (provider == L"maptiler" && s.opt.mapTilerApiKey[0] == L'\0' &&
            std::wstring(s.opt.mapTilerTerrainEndpoint).find(L"{key}") != std::wstring::npos) {
            error = L"MapTiler terrain requires mapTilerApiKey in GPXLister.ini.";
            return false;
        }
    }
    return true;
}

static void Refresh3DView(State& s) {
    if (!s.terrain3dActive || !s.terrain3d) return;
    s.terrain3dLoading = true;
    s.terrain3d->Activate(BuildTerrain3DPayload(s));
    Update3DLayout(s);
}

static void Activate3DView(State& s) {
    std::wstring error;
    if (!CanActivate3D(s, error)) {
        MessageBoxW(s.hwnd, error.c_str(), L"GPXLister 3D view", MB_OK | MB_ICONWARNING);
        return;
    }
    s.terrain3dFailure = false;
    s.terrain3dError.clear();
    if (!s.terrain3d) {
        std::wstring assetPath = GetPluginDir();
        if (!assetPath.empty() && assetPath.back() != L'\\') assetPath += L'\\';
        assetPath += L"web";
        RECT bounds{};
        GetMapViewClientRect(s, bounds);
        s.terrain3d = Terrain3DView::Create(s.hwnd, bounds, assetPath);
        if (!s.terrain3d) {
            MessageBoxW(s.hwnd, L"The 3D view could not be initialised. The flat 2D view remains active.",
                        L"GPXLister 3D view", MB_OK | MB_ICONWARNING);
            return;
        }
    }
    s.terrain3dActive = true;
    s.terrain3dLoading = true;
    s.terrain3d->Activate(BuildTerrain3DPayload(s, true));
    Update3DLayout(s);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

static void Deactivate3DView(State& s) {
    if (!s.terrain3dActive) return;
    if (s.terrain3d) {
        const auto camera = s.terrain3d->Camera();
        if (camera.valid) {
            s.zoom = std::clamp((int)std::lround(camera.zoom), 1, 19);
            s.cx = lon2x(camera.longitude, s.zoom);
            s.cy = lat2y(camera.latitude, s.zoom);
        }
        // Releasing the controller also tears down its renderer process and bounded tile cache.
        // This keeps an inactive 2D view from retaining hundreds of MB of WebView working set.
        s.terrain3d->Shutdown();
        s.terrain3d.reset();
    }
    s.terrain3dActive = false;
    s.terrain3dLoading = false;
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

static void Toggle3DView(State& s) {
    if (!s.loadError.empty()) return;
    const bool hasHoverPoint = s.hoverTrackIdx >= 0 && s.hoverPointIdx >= 0;
    if (hasHoverPoint) {
        s.selectedPointTrackIdx = s.hoverTrackIdx;
        s.selectedPointIdx = s.hoverPointIdx;
    }
    s.hoverTrackIdx = -1;
    s.hoverPointIdx = -1;
    s.selectedPointGuideVisible = hasHoverPoint;
    s.renderedHighlightTrackIdx = -1;
    s.renderedHighlightPointIdx = -1;
    if (s.terrain3dActive) Deactivate3DView(s);
    else Activate3DView(s);
}

static void ShowAddTrackFileDialog(State& s);

// Show a context menu for map-specific toggles, mirroring existing keyboard shortcuts.
static void ShowMapContextMenu(State& s, const POINT& screenPt, int menuTrackIdx, int menuPointIdx) {
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) {
        return;
    }
    UINT view3dFlags = MF_STRING;
    if (s.terrain3dActive) view3dFlags |= MF_CHECKED;
    AppendMenuW(hMenu, view3dFlags, ID_CTX_TOGGLE_3D, L"3D view (D)");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    UINT tilesFlags = MF_STRING;
    if (s.tiles) {
        tilesFlags |= MF_CHECKED;
    }
    AppendMenuW(hMenu, tilesFlags, ID_CTX_TOGGLE_TILES, L"Toggle tiles (M)");
    HMENU hMapStyleMenu = CreatePopupMenu();
    if (hMapStyleMenu) {
        for (size_t i = 0; i < s.mapTypeOrder.size(); ++i) {
            UINT styleFlags = MF_STRING;
            if ((int)i == s.currentMapTypeIndex) {
                styleFlags |= MF_CHECKED;
            }
            AppendMenuW(hMapStyleMenu, styleFlags, ID_CTX_MAP_STYLE_BASE + (UINT)i, MapTypeLabel(s.mapTypeOrder[i]));
        }
        AppendMenuW(hMenu, MF_POPUP, (UINT_PTR)hMapStyleMenu, L"Map style (T)");
    }
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, ID_CTX_FIT_TO_WINDOW, L"Fit to window (F)");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);

    UINT gridFlags = s.terrain3dActive ? MF_GRAYED : MF_STRING;
    if (s.showGridWhenNoTiles) {
        gridFlags |= MF_CHECKED;
    }
    AppendMenuW(hMenu, gridFlags, ID_CTX_TOGGLE_GRID, L"Toggle grid when tiles are off (G)");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMenu, MF_STRING, ID_CTX_ADD_TRACK_FILE, L"Add track file...");
    AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);

    // Opening the menu can clear hover. Use only the captured click target.
    if (menuTrackIdx < 0 || menuTrackIdx >= (int)s.tracks.size() ||
        menuPointIdx < 0 || menuPointIdx >= (int)s.tracks[menuTrackIdx].pts.size() ||
        (s.selectedTrack >= 0 && s.selectedTrack != menuTrackIdx)) {
        menuTrackIdx = menuPointIdx = -1;
    }
    if (s.opt.showMeasureFromHereMenuOption) {
        const bool canMeasure = menuTrackIdx >= 0 && menuPointIdx >= 0;
        AppendMenuW(hMenu, canMeasure ? MF_STRING : MF_GRAYED, ID_CTX_MEASURE_FROM_HERE, L"Measure from here");
        const bool hasMark = s.measureTrackIdx >= 0 && menuTrackIdx == s.measureTrackIdx;
        const bool canSummarize = menuTrackIdx >= 0 && menuPointIdx >= 0 && menuPointIdx != MeasureStartIndex(s, menuTrackIdx);
        AppendMenuW(hMenu, canSummarize ? MF_STRING : MF_GRAYED, ID_CTX_MEASURE_SUMMARY,
            hasMark ? L"Measure summary (from measure point to here)" : L"Measure summary (from start to here)");
        AppendMenuW(hMenu, s.measureTrackIdx >= 0 ? MF_STRING : MF_GRAYED, ID_CTX_REMOVE_MEASURE, L"Remove measure from here");
        AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
    }
    AppendMenuW(hMenu, MF_STRING, ID_CTX_SHOW_INFO, L"Track summary (I)");
    AppendMenuW(hMenu, MF_STRING, ID_CTX_PRINTSCREEN, L"Copy view to clipboard (Ctrl+C)");
    
    UINT elevationFlags = MF_STRING;
    if (s.showElevationProfile) {
        elevationFlags |= MF_CHECKED;
    }
    AppendMenuW(hMenu, elevationFlags, ID_CTX_TOGGLE_ELEVATION, L"Toggle altitude profile (E/A)");

    UINT slopeFlags = MF_STRING;
    if (s.showSlopeColouringOnTrack) {
        slopeFlags |= MF_CHECKED;
    }

    UINT speedFlags = MF_STRING;
    if (s.showSpeedProfile) {
        speedFlags |= MF_CHECKED;
    }
    AppendMenuW(hMenu, speedFlags, ID_CTX_TOGGLE_SPEED, L"Toggle speed profile (V)");

    AppendMenuW(hMenu, slopeFlags, ID_CTX_TOGGLE_SLOPE_COLOUR, L"Toggle slope colouring on track (S)");

    const UINT trackFlags = TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY;
    const int cmd = (int)TrackPopupMenuEx(hMenu, trackFlags, screenPt.x, screenPt.y, s.hwnd, nullptr);

    DestroyMenu(hMenu);

    if ((cmd == ID_CTX_MEASURE_FROM_HERE || cmd == ID_CTX_MEASURE_SUMMARY) &&
        (menuTrackIdx < 0 || menuTrackIdx >= (int)s.tracks.size() ||
         menuPointIdx < 0 || menuPointIdx >= (int)s.tracks[menuTrackIdx].pts.size())) return;

    if (cmd == 0) {
        return;
    }
    if (s.terrain3dActive && s.terrain3d) s.terrain3d->Focus();
    else SetFocus(s.hwnd);
    if (cmd == ID_CTX_TOGGLE_3D) {
        Toggle3DView(s);
        return;
    }
    if (cmd == ID_CTX_TOGGLE_TILES) {
        OnKey(s, 'M');
        return;
    }
    if (cmd >= ID_CTX_MAP_STYLE_BASE && cmd < ID_CTX_MAP_STYLE_BASE + (int)s.mapTypeOrder.size()) {
        ApplyMapTypeIndex(s, cmd - ID_CTX_MAP_STYLE_BASE);
        return;
    }
    if (cmd == ID_CTX_FIT_TO_WINDOW) {
        OnKey(s, 'F');
        return;
    }
    if (cmd == ID_CTX_TOGGLE_GRID) {
        OnKey(s, 'G');
        return;
    }
    if (cmd == ID_CTX_ADD_TRACK_FILE) {
        ShowAddTrackFileDialog(s);
        return;
    }
    if (cmd == ID_CTX_TOGGLE_ELEVATION) {
        OnKey(s, 'E');
        return;
    }
    if (cmd == ID_CTX_TOGGLE_SPEED) {
        OnKey(s, 'V');
        return;
    }
    if (cmd == ID_CTX_TOGGLE_SLOPE_COLOUR) {
        OnKey(s, 'S');
        return;
    }
    if (cmd == ID_CTX_SHOW_INFO) {
        OnKey(s, 'I');
        return;
    }
    if (cmd == ID_CTX_PRINTSCREEN) {
        CopyListerViewToClipboard(s);
        return;
    }
    if (cmd == ID_CTX_MEASURE_FROM_HERE) {
        SetTrackRange(s, {});
        s.measureTrackIdx = menuTrackIdx;
        s.measurePointIdx = menuPointIdx;
        Sync3DMeasurePoint(s);
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return;
    }
    if (cmd == ID_CTX_MEASURE_SUMMARY) {
        const int start = MeasureStartIndex(s, menuTrackIdx);
        SetTrackRange(s, {menuTrackIdx, (std::min)(start, menuPointIdx), (std::max)(start, menuPointIdx)});
        InvalidateRect(s.hwnd, nullptr, FALSE);
        UpdateWindow(s.hwnd);
        ShowTrackInfoDialog(s);
        return;
    }
    if (cmd == ID_CTX_REMOVE_MEASURE) {
        SetTrackRange(s, {});
        s.measureTrackIdx = -1;
        s.measurePointIdx = -1;
        Sync3DMeasurePoint(s);
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return;
    }
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    auto s = reinterpret_cast<State*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    switch (m) {
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
        if (s) {
            UpdateMapTheme(*s);
            InvalidateRect(h, nullptr, FALSE);
        }
        break;
    case GPXLISTER_QUERY_RENDER_MODE:
        if (!s) return 0;
        if (s->terrain3dFailure) return -1;
        if (!s->terrain3dActive) return 0;
        if (s->terrain3dLoading) return 1;
        return 10 + s->opt.preferred3dModel;
    case GPXLISTER_QUERY_SYNC_STATE: {
        if (!s) return 0;
        const bool hasHover = s->hoverTrackIdx >= 0 && s->hoverPointIdx >= 0;
        const bool guideVisible = s->selectedPointGuideVisible;
        const int visibleTrack = hasHover ? s->hoverTrackIdx :
            (guideVisible ? s->selectedPointTrackIdx : -1);
        const int visiblePoint = hasHover ? s->hoverPointIdx :
            (guideVisible ? s->selectedPointIdx : -1);
        return (s->selectedPointTrackIdx >= 0 && s->selectedPointIdx >= 0 ? 1 : 0) |
               (guideVisible ? 2 : 0) |
               (hasHover ? 4 : 0) |
               (s->renderedHighlightTrackIdx == visibleTrack &&
                s->renderedHighlightPointIdx == visiblePoint && visibleTrack >= 0 ? 8 : 0);
    }
    case WM_COMMAND:
        if (LOWORD(w) == 101 && HIWORD(w) == LBN_SELCHANGE) {
            if (s) OnSidebarSelChange(*s);
        } break;
    case WM_GETDLGCODE: return DLGC_WANTALLKEYS | DLGC_WANTCHARS;
        // Handle resize cursor
    case WM_SETCURSOR:
        if (s && s->tracks.size() > 1) {
            POINT pt; GetCursorPos(&pt); ScreenToClient(h, &pt);
            if (s->resizingSidebar || abs(pt.x - s->sidebarWidth) < (int)(5.0f * s->dpiScale + 0.5f)) {
                SetCursor(LoadCursor(NULL, IDC_SIZEWE));
                return TRUE;
            }
        } break;
    case WM_CONTEXTMENU:
        if (s) {
            POINT screenPt{};
            screenPt.x = GET_X_LPARAM(l);
            screenPt.y = GET_Y_LPARAM(l);

            if (screenPt.x == -1 && screenPt.y == -1) {
                GetCursorPos(&screenPt);
            }

            POINT clientPt = screenPt;
            if (!ScreenToClient(h, &clientPt)) {
                break;
            }

            if (!IsClientPointInMapView(*s, clientPt)) {
                break;
            }

            ShowMapContextMenu(*s, screenPt, s->hoverTrackIdx, s->hoverPointIdx);
            return 0;
        } break;
    case WM_NCCREATE: {
        CREATESTRUCTW* cs = (CREATESTRUCTW*)l;
        s = (State*)cs->lpCreateParams;
        s->hwnd = h;
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)s);
        // Create factories
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &s->d2d)) || !s->d2d) return FALSE;
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&s->dwrite)) || !s->dwrite) return FALSE;
        if (FAILED(s->dwrite->CreateTextFormat(L"Segoe UI", NULL, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 14.f, L"", &s->tf)) || !s->tf) return FALSE;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&s->wic))) || !s->wic) return FALSE;

        // Initialise DPI scale.
        // Try to force Awareness first (to prevent virtualization)
        ConfigureDpiAwarenessOnce();

        // Get safe DPI (prioritizing Monitor DPI to fix "short window" if virtualized)
        s->dpiScale = (float)GetWindowDpiSafe(h) / 96.0f;

        return TRUE;
    } break;
    case WM_SIZE:
        if (s) {
            OnSize(*s, LOWORD(l), HIWORD(l));
        } break;
    case TILE_READY_MSG:
        if (s) {
            InvalidateRect(h, NULL, FALSE);
            if (s->cache->Pending() > 0)
                SetTimer(h, TIMER_DOWNLOAD, 150, NULL);
            else
                KillTimer(h, TIMER_DOWNLOAD);
        } break;
    case TERRAIN3D_READY_MSG:
        if (s && s->terrain3dActive) {
            s->terrain3dLoading = false;
            Update3DLayout(*s);
            if (s->terrain3d) {
                double lon, lat;
                if (s->hoverTrackIdx >= 0 && s->hoverPointIdx >= 0 &&
                    TrackPointLonLat(*s, s->hoverTrackIdx, s->hoverPointIdx, lon, lat)) {
                    s->terrain3d->HighlightPoint(s->hoverTrackIdx, s->hoverPointIdx, lon, lat, false);
                }
                else if (s->selectedPointTrackIdx >= 0 && s->selectedPointIdx >= 0 &&
                    TrackPointLonLat(*s, s->selectedPointTrackIdx, s->selectedPointIdx, lon, lat)) {
                    s->terrain3d->HighlightPoint(s->selectedPointTrackIdx, s->selectedPointIdx, lon, lat, false);
                }
                Sync3DMeasurePoint(*s);
                Sync3DRange(*s);
                s->terrain3d->Focus();
            }
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case TERRAIN3D_FAILED_MSG:
        if (s && s->terrain3d) {
            const std::wstring detail = s->terrain3d->LastError();
            s->terrain3dError = detail;
            s->terrain3dActive = false;
            s->terrain3dLoading = false;
            s->terrain3dFailure = true;
            s->terrain3d->Shutdown();
            s->terrain3d.reset();
            InvalidateRect(h, nullptr, TRUE);
        }
        return 0;
    case TERRAIN3D_HOVER_MSG:
        if (s && (int)w == -1 && (int)l == -1) {
            s->hoverTrackIdx = -1;
            s->hoverPointIdx = -1;
            s->selectedPointGuideVisible = false;
            if (s->terrain3dActive && s->terrain3d) {
                s->terrain3d->ClearHighlight();
            }
            InvalidateRect(h, nullptr, FALSE);
        }
        else if (s && (int)w >= 0 && (int)w < (int)s->tracks.size() &&
            (int)l >= 0 && (int)l < (int)s->tracks[(size_t)w].pts.size()) {
            s->hoverTrackIdx = (int)w;
            s->hoverPointIdx = (int)l;
            s->selectedPointGuideVisible = false;
            double lon, lat;
            if (s->terrain3dActive && s->terrain3d && TrackPointLonLat(*s, (int)w, (int)l, lon, lat)) {
                s->terrain3d->HighlightPoint((int)w, (int)l, lon, lat, false);
                if (s->opt.showMeasureFromHereMenuOption)
                    s->terrain3d->SetMeasureText((int)w, (int)l, MeasureLine(*s, (int)w, (int)l));
            }
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case TERRAIN3D_RANGE_MSG:
    case TERRAIN3D_SELECT_MSG:
        if (!s || !s->terrain3dActive) return 0;
        if (m == TERRAIN3D_SELECT_MSG && (int)w == -1 && (int)l == -1) {
            SetTrackRange(*s, {});
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if ((int)w >= 0 && (int)w < (int)s->tracks.size() &&
            (s->selectedTrack < 0 || s->selectedTrack == (int)w) &&
            (int)l >= 0 && (int)l < (int)s->tracks[(size_t)w].pts.size()) {
            if (m == TERRAIN3D_RANGE_MSG || s->range.pending()) {
                SelectRange(*s, (int)w, (int)l, m == TERRAIN3D_RANGE_MSG);
                if (s->terrain3dActive && s->terrain3d) s->terrain3d->Focus();
                return 0;
            }
            SetTrackRange(*s, {});
            s->selectedPointTrackIdx = (int)w;
            s->selectedPointIdx = (int)l;
            s->selectedPointGuideVisible = true;
            s->hoverTrackIdx = (int)w;
            s->hoverPointIdx = (int)l;
            double lon, lat;
            if (s->terrain3d && TrackPointLonLat(*s, (int)w, (int)l, lon, lat)) {
                s->terrain3d->HighlightPoint((int)w, (int)l, lon, lat, false);
            }
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case TERRAIN3D_HIGHLIGHTED_MSG:
        if (s) {
            s->renderedHighlightTrackIdx = (int)w;
            s->renderedHighlightPointIdx = (int)l;
        }
        return 0;
    case TERRAIN3D_CONTEXT_MSG:
        if (s && s->terrain3dActive && s->terrain3d)
            ShowMapContextMenu(*s, s->terrain3d->ContextScreenPoint(), (int)w, (int)l);
        return 0;
    case TERRAIN3D_KEY_MSG:
        if (s) OnKey(*s, w, l);
        return 0;
    case WM_DPICHANGED:
        if (s) {
            UINT newDpiX = (UINT)LOWORD(w);
            if (newDpiX < 48 || newDpiX > 480) newDpiX = GetWindowDpiSafe(h);

            s->dpiScale = (float)newDpiX / 96.0f;
            if (s->rt) {
                s->rt->Release();
                s->rt = nullptr;
            } // Force RT recreation with new DPI
            Update3DLayout(*s);
            InvalidateRect(h, NULL, TRUE);
        } break;
    case WM_TIMER:
        if (s && w == TIMER_IMPORT_WARNING) {
            KillTimer(h, TIMER_IMPORT_WARNING);
            if (s->importWarning) ShowWindow(s->importWarning, SW_HIDE);
            return 0;
        }
        if (s && w == TIMER_DOWNLOAD) {
            InvalidateRect(h, NULL, FALSE);
            if (s->cache->Pending() == 0)
                KillTimer(h, TIMER_DOWNLOAD);
        } break;
    case WM_PAINT:
        if (s) {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            if (!s->loadError.empty()) {
                RECT box;
                GetClientRect(h, &box);
                FillRect(dc, &box, GetSysColorBrush(COLOR_WINDOW));
                InflateRect(&box, -16, -16);
                SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
                SetBkMode(dc, TRANSPARENT);
                const auto message = s->fileDisplayName + L"\n\n" + s->loadError;
                DrawTextW(dc, message.c_str(), -1, &box, DT_WORDBREAK | DT_NOPREFIX);
            } else OnPaint(*s);
            EndPaint(h, &ps);
        } break;
        // Zoom on Double Click logic replacing FitToWindow
    case WM_LBUTTONDBLCLK: {
        if (!s) break;
        POINT pt; GetCursorPos(&pt); ScreenToClient(h, &pt);
        D2D1_POINT_2F dipPt = { (float)pt.x / s->dpiScale, (float)pt.y / s->dpiScale };
        RECT rc; GetClientRect(h, &rc);
        float dipRight = (float)rc.right / s->dpiScale;
        float dipBottom = (float)rc.bottom / s->dpiScale;
        float dipOffset = (s->tracks.size() > 1) ? ((float)s->sidebarWidth / s->dpiScale) : 0.0f;

        // Double-click handling for Elevation Profile, zooms to clicked point
        if (IsPointInElevationProfile(*s, dipPt)) {
            if (dipPt.x < dipOffset) break;

            int selectedTrackIndex = -1, selectedPointIndex = -1;
            if (FindProfilePointAtX(*s, dipPt.x, selectedTrackIndex, selectedPointIndex)) {
                s->selectedPointTrackIdx = selectedTrackIndex;
                s->selectedPointIdx = selectedPointIndex;
                s->selectedPointGuideVisible = true;
                s->hoverTrackIdx = selectedTrackIndex;
                s->hoverPointIdx = selectedPointIndex;
                double lon, lat;
                if (s->terrain3dActive && s->terrain3d &&
                    TrackPointLonLat(*s, selectedTrackIndex, selectedPointIndex, lon, lat)) {
                    s->terrain3d->HighlightPoint(selectedTrackIndex, selectedPointIndex, lon, lat, true);
                    InvalidateRect(h, nullptr, FALSE);
                    break;
                }
            }

            float leftPadding = 50.0f;
            float plotW = ProfilePlotWidth(*s, dipRight - dipOffset);
            double plotTotalDist = 0;

            for (size_t i = 0; i < s->tracks.size(); ++i) {
                if (s->selectedTrack == -1 || s->selectedTrack == (int)i)
                    plotTotalDist += s->tracks[i].stats.distance;
            }

            if (plotTotalDist > 0) {
                // Map click X to distance
                double targetDist = ((double)dipPt.x - (double)dipOffset - (double)leftPadding) / (double)plotW *
                    plotTotalDist;

                // Find the corresponding point on the track
                if (targetDist >= 0 && targetDist <= plotTotalDist) {
                    double curAccumulated = 0;
                    const GpxPoint* targetPoint = nullptr;

                    for (size_t i = 0; i < s->tracks.size(); ++i) {
                        if (s->selectedTrack == -1 || s->selectedTrack == (int)i) {
                            const auto& t = s->tracks[i];
                            if (targetDist <= curAccumulated + t.stats.distance) {
                                double localDist = targetDist - curAccumulated;
                                for (size_t j = 0; j < t.pts.size(); ++j) {
                                    if (t.cumDist[j] >= localDist) {
                                        targetPoint = &t.pts[j];
                                        break; // Found point
                                    }
                                }
                                break; // Found track
                            }
                            curAccumulated += t.stats.distance;
                        }
                    }

                    if (targetPoint) {
                        // Increase zoom slightly for detail if zoomed out
                        if (s->zoom < 16) s->zoom = 16;
                        else if (s->zoom < 19) s->zoom++;

                        s->cx = lon2x(targetPoint->lon, s->zoom);
                        s->cy = lat2y(targetPoint->lat, s->zoom);
                        InvalidateRect(h, NULL, FALSE);
                    }
                }
            }
            break; // Handled profile click
        }

        // zoom if double click is on the map area
        if (dipPt.x >= dipOffset) {
            if (s->zoom < 19) {
                float mapW = dipRight - dipOffset;
                float mapH = dipBottom - ProfileReservedHeight(*s);
                float centerY = mapH / 2.0f;

                double targetX = s->cx - mapW / 2.0 + (dipPt.x - dipOffset);
                double targetY = s->cy - centerY + dipPt.y;

                // Get geographic location of click
                double lon = x2lon(targetX, s->zoom);
                double lat = y2lat(targetY, s->zoom);

                s->zoom++; // Zoom in

                // Set new center to the clicked location
                s->cx = lon2x(lon, s->zoom);
                s->cy = lat2y(lat, s->zoom);

                s->hoverTrackIdx = -1;
                s->hoverPointIdx = -1;
                InvalidateRect(h, NULL, FALSE);
            }
        }
    } break;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_MOUSEMOVE:
    case WM_MOUSEWHEEL: if (s) { OnMouse(*s, m, w, l); } break;
    case WM_MOUSELEAVE:
        if (s) {
            if (s->terrain3dActive && s->terrain3dLoading) return 0;
            s->hoverTrackIdx = -1;
            s->hoverPointIdx = -1;
            s->selectedPointGuideVisible = false;
            if (s->terrain3dActive && s->terrain3d) {
                s->terrain3d->ClearHighlight();
            }
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_KEYDOWN: if (s) { OnKey(*s, w); } break;
    case WM_CHAR: if (s) {
        wchar_t ch = (wchar_t)w;
        if (ch == L'f' || ch == L'F') OnKey(*s, ch);
    } break;
    case WM_CAPTURECHANGED:
        if (s && (HWND)l != h) {
            s->resizingSidebar = false;
            s->panning = false;
            s->draggingMeasure = false;
        }
        break;
    case WM_DESTROY:
        if (s) {
            if (s->terrain3d) { s->terrain3d->Shutdown(); s->terrain3d.reset(); }
            if (s->cache) { s->cache->Stop(); delete s->cache; s->cache = nullptr; }
            if (s->gridDash) { s->gridDash->Release(); s->gridDash = nullptr; }
            if (s->trackStrokeStyle) { s->trackStrokeStyle->Release(); s->trackStrokeStyle = nullptr; }
            if (s->brush) { s->brush->Release(); s->brush = nullptr; }
            if (s->rt) { s->rt->Release(); s->rt = nullptr; }
            if (s->wic) { s->wic->Release(); s->wic = nullptr; }
            if (s->d2d) { s->d2d->Release(); s->d2d = nullptr; }
            if (s->tf) { s->tf->Release(); s->tf = nullptr; }
            if (s->dwrite) { s->dwrite->Release(); s->dwrite = nullptr; }
        }
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(h, m, w, l);
}

// Create child rendering window
static HWND CreateViewer(HWND parent, State* s) {
    WNDCLASSW wc{};
    wc.style = CS_DBLCLKS;
    wc.lpszClassName = L"GPXListerD2DWndClass";
    wc.hInstance = g_hInst;
    wc.lpfnWndProc = WndProc;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    RegisterClassW(&wc);
    RECT prc; GetClientRect(parent, &prc);
    return CreateWindowExW(0, wc.lpszClassName, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
        0, 0, prc.right - prc.left, prc.bottom - prc.top, parent, NULL, g_hInst, s);
}

static bool ParseGpxFile(const wchar_t* path, std::vector<Track>& tracks) {
    std::vector<GpxTrack> gt;
    if (!ParseGpxFile(path, gt)) return false; // Calls the logic in GPXParser.cpp
    tracks.clear(); // Prevent stale data
    tracks.reserve(gt.size());
    for (const auto& t : gt) {
        Track tt;
        tt.name = t.name; // Copy track name from parser output
        tt.pts.reserve(t.pts.size());
        for (const auto& p : t.pts) {
            // Ensure all four fields are copied: lat, lon, ele, and time
            tt.pts.push_back({ p.lat, p.lon, p.ele, p.time });
        }
        tracks.push_back(std::move(tt));
    }
    return !tracks.empty();
}

static void PrefixTrackNamesWithFileStem(std::vector<Track>& tracks, const std::wstring& fileStem) {
    if (fileStem.empty()) return;
    const bool multiTrackFile = tracks.size() > 1;
    for (size_t i = 0; i < tracks.size(); ++i) {
        std::wstring name = tracks[i].name;
        if (name.empty()) {
            if (multiTrackFile) {
                name = L"Track " + std::to_wstring(i + 1);
            } else {
                tracks[i].name = fileStem;
                continue;
            }
        }
        if (_wcsicmp(name.c_str(), fileStem.c_str()) == 0) {
            tracks[i].name = fileStem;
            continue;
        }
        tracks[i].name = fileStem + L" / " + name;
    }
}

static bool LoadTracksFromSupportedPath(HWND parent, const wchar_t* filePath, const Options& opt,
                                        std::vector<Track>& tracks, std::vector<GpxWaypoint>& waypoints,
                                        std::wstring& error) {
    tracks.clear();
    waypoints.clear();
    error.clear();

    if (!IsSupportedInputPath(filePath)) {
        error = L"Unsupported file type";
        return false;
    }

    TempGpxFile tempGpx;
    const wchar_t* pathToLoad = filePath;
    if (IsFitPath(filePath)) {
        if (!ConvertFitToGpx(parent, filePath, opt, tempGpx.path, tempGpx.dir)) {
            error = L"FIT conversion failed";
            return false;
        }
        pathToLoad = tempGpx.path.c_str();
    }
    if (IsKmlPath(filePath)) {
        if (!ConvertKmlToGpx(error, filePath, opt, tempGpx.path, tempGpx.dir)) {
            return false;
        }
        pathToLoad = tempGpx.path.c_str();
    }

    const bool hasTracks = ParseGpxFile(pathToLoad, tracks);
    const bool hasWaypoints = ParseGpxWaypoints(pathToLoad, waypoints);
    if (!hasTracks && !hasWaypoints) {
        error = L"No GPX tracks or waypoints found";
        return false;
    }

    PrefixTrackNamesWithFileStem(tracks, GetPathStem(filePath));
    return true;
}

static std::vector<std::wstring> OpenAdditionalTrackFilesDialog(HWND owner) {
    std::vector<std::wstring> files;
    std::vector<wchar_t> buffer(65536, L'\0');

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"GPX/FIT/KML/KMZ Files (*.gpx;*.fit;*.kml;*.kmz)\0*.gpx;*.fit;*.kml;*.kmz\0All Files (*.*)\0*.*\0\0";
    ofn.lpstrFile = buffer.data();
    ofn.nMaxFile = (DWORD)buffer.size();
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER | OFN_ALLOWMULTISELECT;
    ofn.lpstrTitle = L"Add GPX, FIT, KML, or KMZ track files";

    if (!GetOpenFileNameW(&ofn)) {
        return files;
    }

    const wchar_t* p = buffer.data();
    std::wstring first = p;
    p += first.size() + 1;
    if (*p == L'\0') {
        files.push_back(first);
        return files;
    }

    while (*p != L'\0') {
        wchar_t combined[MAX_PATH]{};
        PathCombineW(combined, first.c_str(), p);
        files.push_back(combined);
        p += wcslen(p) + 1;
    }
    return files;
}

static void RefreshSidebarAfterTrackAppend(State& s) {
    RECT rc{};
    if (GetClientRect(s.hwnd, &rc)) {
        OnSize(s, rc.right - rc.left, rc.bottom - rc.top);
    }
    if (s.hwndList) {
        UpdateSidebarContent(s);
        ShowWindow(s.hwndList, s.tracks.size() > 1 ? SW_SHOW : SW_HIDE);
    }
}

static void ShowAddTrackFileDialog(State& s) {
    const std::vector<std::wstring> files = OpenAdditionalTrackFilesDialog(s.hwnd);
    if (files.empty()) return;

    if (!s.trackNamesIncludeFileStem) {
        PrefixTrackNamesWithFileStem(s.tracks, s.fileDisplayName);
        s.trackNamesIncludeFileStem = true;
    }

    size_t appendedTracks = 0;
    size_t appendedWaypoints = 0;
    std::wstring failures;

    for (const auto& file : files) {
        std::vector<Track> newTracks;
        std::vector<GpxWaypoint> newWaypoints;
        std::wstring error;
        if (!LoadTracksFromSupportedPath(s.hwnd, file.c_str(), s.opt, newTracks, newWaypoints, error)) {
            failures += L"\n";
            failures += GetPathStem(file.c_str());
            if (!error.empty()) {
                failures += L" - ";
                failures += error;
            }
            continue;
        }

        appendedTracks += newTracks.size();
        appendedWaypoints += newWaypoints.size();
        s.tracks.insert(s.tracks.end(), std::make_move_iterator(newTracks.begin()), std::make_move_iterator(newTracks.end()));
        s.waypoints.insert(s.waypoints.end(), std::make_move_iterator(newWaypoints.begin()), std::make_move_iterator(newWaypoints.end()));
    }

    if (!failures.empty()) {
        // Keep the existing map usable when an additional file fails.
        if (!s.importWarning)
            s.importWarning = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | SS_NOPREFIX | WS_BORDER,
                0, 0, 0, 0, s.hwnd, nullptr, g_hInst, nullptr);
        RECT client{};
        GetClientRect(s.hwnd, &client);
        SetWindowTextW(s.importWarning, (L"Could not add:" + failures).c_str());
        SetWindowPos(s.importWarning, HWND_TOP, 8, 8, (std::max)(1L, client.right-16),
                     (int)(90*s.dpiScale), SWP_SHOWWINDOW | SWP_NOACTIVATE);
        SetTimer(s.hwnd, TIMER_IMPORT_WARNING, 10000, nullptr);
    }
    if (appendedTracks == 0 && appendedWaypoints == 0) return;

    s.loadError.clear();
    s.range = {};
    s.selectedTrack = -1;
    s.hoverTrackIdx = -1;
    s.hoverPointIdx = -1;
    s.selectedPointTrackIdx = -1;
    s.selectedPointIdx = -1;
    s.selectedPointGuideVisible = false;
    ComputeBounds(s);
    RefreshSidebarAfterTrackAppend(s);
    FitToWindow(s);
    if (s.terrain3dActive) Refresh3DView(s);
    InvalidateRect(s.hwnd, NULL, TRUE);

}

static HWND DoLoad(HWND ParentWin, const wchar_t* path, const wchar_t* displayPath, int ShowFlags, const std::wstring& error = {}) {
    HRESULT hrCo = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (FAILED(hrCo) && hrCo != RPC_E_CHANGED_MODE) return NULL;

    // Configure DPI awareness early so Win32 does not DPI-virtualise input and sizing.
    ConfigureDpiAwarenessOnce();

    State* s = new State();
    s->parent = ParentWin;
    s->fileDisplayName = GetPathStem(displayPath ? displayPath : path);
    LoadOptions(s->opt);
    s->tcDark = (ShowFlags & lcp_darkmode) != 0;
    UpdateMapTheme(*s);
    MapOrderValidation mapOrder = ValidateMapTypeOrder(s->opt);
    s->mapTypeOrder = std::move(mapOrder.order);
    s->mapConfigWarning = std::move(mapOrder.warning);
    if (!s->mapConfigWarning.empty()) {
        MessageBoxW(ParentWin, s->mapConfigWarning.c_str(), L"GPXLister map configuration", MB_OK | MB_ICONWARNING);
    }

    s->loadError = error;
    if (error.empty()) {
        ParseGpxFile(path, s->tracks);
        ParseGpxWaypoints(path, s->waypoints);
        if (s->tracks.empty() && s->waypoints.empty() && IsKmlPath(displayPath))
            s->loadError = L"No GPX tracks or waypoints found after KML conversion.";
        ComputeBounds(*s);
    }

    s->showElevationProfile = s->opt.showElevationProfile; // Initialise the elevation profile flag
    s->showSpeedProfile = s->opt.showSpeedProfile; // Initialise the speed profile flag
    s->showSlopeColouringOnTrack = s->opt.showSlopeColouringOnTrack; // Initialise slope colouring flag
    s->trackLineWidth = s->opt.trackLineWidth; // Initialise track stroke width

    HWND hwnd = CreateViewer(ParentWin, s);
    if (hwnd) {
        SetFocus(hwnd);
        RECT prc; GetClientRect(ParentWin, &prc);
        MoveWindow(hwnd, 0, 0, prc.right - prc.left, prc.bottom - prc.top, TRUE);
        ShowWindow(hwnd, SW_SHOW);
        UpdateWindow(hwnd);
        s->zoom = std::clamp(s->opt.initialZoom, 3, 19);
        FitToWindow(*s);

        s->tiles = s->opt.useTiles;
        s->showGridWhenNoTiles = s->opt.showGridWhenNoTiles;
        s->showScale = s->opt.showScale;
        s->showCoords = s->opt.showCoords;

        s->cache = new TileCache();
        s->cache->Configure(CurrentMapEndpoint(*s), s->opt.userAgent, (size_t)std::max<int>(256, s->opt.maxBitmaps), s->opt.requestDelayMs, s->opt.backoffStartMs, s->opt.backoffMaxMs);
        s->cache->SetNotify(s->hwnd, TILE_READY_MSG);
        s->cache->Start((int)std::max<int>(1, s->opt.workers));
        InvalidateRect(hwnd, NULL, TRUE);
    }
    else {
        delete s;
        CoUninitialize();
        return NULL;
    }
    return hwnd;
}

HWND WINAPI ListLoad(HWND ParentWin, char* FileToLoad, int ShowFlags) {
    int wchars = MultiByteToWideChar(CP_ACP, 0, FileToLoad, -1, NULL, 0);
    if (wchars <= 0) return NULL;
    std::wstring wpath(wchars, L'\0'); MultiByteToWideChar(CP_ACP, 0, FileToLoad, -1, &wpath[0], wchars);
    return ListLoadW(ParentWin, (WCHAR*)wpath.c_str(), ShowFlags);
}

HWND WINAPI ListLoadW(HWND ParentWin, WCHAR* FileToLoad, int ShowFlags) {
    if (!IsSupportedInputPath(FileToLoad)) {
        return NULL;
    }

    Options opt{};
    LoadOptions(opt);

    TempGpxFile tempGpx;
    const wchar_t* pathToLoad = FileToLoad;
    if (IsFitPath(FileToLoad)) {
        if (!ConvertFitToGpx(ParentWin, FileToLoad, opt, tempGpx.path, tempGpx.dir)) {
            return NULL;
        }
        pathToLoad = tempGpx.path.c_str();
    }
    if (IsKmlPath(FileToLoad)) {
        std::wstring error;
        if (!ConvertKmlToGpx(error, FileToLoad, opt, tempGpx.path, tempGpx.dir)) {
            return DoLoad(ParentWin, nullptr, FileToLoad, ShowFlags, error);
        }
        pathToLoad = tempGpx.path.c_str();
    }

    HWND hwnd = DoLoad(ParentWin, pathToLoad, FileToLoad, ShowFlags);
    return hwnd;
}

int WINAPI ListLoadNext(HWND ParentWin, HWND ListWin, char* FileToLoad, int ShowFlags) {
    int wchars = MultiByteToWideChar(CP_ACP, 0, FileToLoad, -1, NULL, 0);
    if (wchars <= 0) return NULL;
    std::wstring wpath(wchars, L'\0'); MultiByteToWideChar(CP_ACP, 0, FileToLoad, -1, &wpath[0], wchars);
    return ListLoadNextW(ParentWin, ListWin, (WCHAR*)wpath.c_str(), ShowFlags);
}

int WINAPI ListLoadNextW(HWND ParentWin, HWND ListWin, WCHAR* FileToLoad, int ShowFlags) {
    auto s = reinterpret_cast<State*>(GetWindowLongPtrW(ListWin, GWLP_USERDATA));
    if (!s) return LISTPLUGIN_ERROR;
	if (!IsSupportedInputPath(FileToLoad)) return LISTPLUGIN_ERROR;

    TempGpxFile tempGpx;
    const wchar_t* pathToLoad = FileToLoad;
    if (IsFitPath(FileToLoad)) {
        if (!ConvertFitToGpx(ParentWin, FileToLoad, s->opt, tempGpx.path, tempGpx.dir)) {
            return LISTPLUGIN_ERROR;
        }
        pathToLoad = tempGpx.path.c_str();
    }
    std::wstring loadError;
    if (IsKmlPath(FileToLoad) && ConvertKmlToGpx(loadError, FileToLoad, s->opt, tempGpx.path, tempGpx.dir))
        pathToLoad = tempGpx.path.c_str();

    std::vector<Track> newTracks;
    std::vector<GpxWaypoint> newWaypoints;
    if (loadError.empty()) {
        ParseGpxFile(pathToLoad, newTracks);
        ParseGpxWaypoints(pathToLoad, newWaypoints);
        if (newTracks.empty() && newWaypoints.empty()) {
            if (!IsKmlPath(FileToLoad)) return LISTPLUGIN_ERROR;
            loadError = L"No GPX tracks or waypoints found after KML conversion.";
        }
    }
    if (!loadError.empty() && s->terrain3dActive) Deactivate3DView(*s);
    if (s->importWarning) ShowWindow(s->importWarning, SW_HIDE);
    s->tcDark = (ShowFlags & lcp_darkmode) != 0;
    UpdateMapTheme(*s);
    s->range = {};
    //Reset hover state for new file to prevent stale index access
    s->hoverTrackIdx = -1;
    s->hoverPointIdx = -1;
    s->selectedPointTrackIdx = -1;
    s->selectedPointIdx = -1;
    s->selectedPointGuideVisible = false;
    s->measureTrackIdx = -1;
    s->measurePointIdx = -1;
    s->draggingMeasure = false;
    s->terrain3dFailure = false;
    s->terrain3dError.clear();
    s->loadError = std::move(loadError);
    s->tracks = std::move(newTracks);
    s->waypoints = std::move(newWaypoints);
    s->selectedTrack = -1;
    s->fileDisplayName = GetPathStem(FileToLoad);
    ComputeBounds(*s);

    //Refresh Sidebar
    if (s->tracks.size() > 1) {
        UpdateSidebarContent(*s);
        if (s->hwndList) ShowWindow(s->hwndList, SW_SHOW);
    }
    else {
        if (s->hwndList) ShowWindow(s->hwndList, SW_HIDE);
    }

    SetFocus(ListWin);
    UpdateWindow(ListWin);
    s->zoom = std::clamp(s->opt.initialZoom, 3, 19);
    FitToWindow(*s);
    if (s->terrain3dActive) Refresh3DView(*s);
    Sync3DMeasurePoint(*s);
    InvalidateRect(ListWin, NULL, TRUE);
    return LISTPLUGIN_OK;
}

void WINAPI ListCloseWindow(HWND ListWin) {
    if (!ListWin) return;
    auto s = reinterpret_cast<State*>(GetWindowLongPtrW(ListWin, GWLP_USERDATA));
    DestroyWindow(ListWin);
    if (s) { CoUninitialize(); delete s; }
}

void WINAPI ListGetDetectString(char* DetectString, int maxlen) {
    // Extension-only detection keeps Total Commander falling back to the normal lister
    // for unrelated text/config files.
    const char* ds = "(EXT=\"GPX\") | (EXT=\"FIT\") | (EXT=\"KML\") | (EXT=\"KMZ\")";
    if (DetectString && maxlen > 0) {
        (void)lstrcpynA(DetectString, ds, maxlen);
    }
}

int WINAPI ListSendCommand(HWND ListWin, int Command, int Parameter) {
    auto s = reinterpret_cast<State*>(GetWindowLongPtrW(ListWin, GWLP_USERDATA));
    if (!s) return LISTPLUGIN_ERROR;

    if (Command == lc_copy) {
        CopyListerViewToClipboard(*s);
        SetFocus(ListWin);
        return LISTPLUGIN_OK;
    }

    if (Command == lc_newparams) {
        s->tcDark = (Parameter & lcp_darkmode) != 0;
        UpdateMapTheme(*s);
        InvalidateRect(ListWin, nullptr, FALSE);
    }
    if (Command == lc_newparams && (Parameter & lcp_fittowindow) != 0) {
        // Total Commander routes its F shortcut here as a toggled image-view option.
        // For a map view, fit is an action: both toggle directions should re-fit.
        if (s->terrain3dActive && s->terrain3d) s->terrain3d->FitTrack();
        else FitToWindow(*s);
        InvalidateRect(ListWin, nullptr, FALSE);
        SetFocus(ListWin);
    }

    return LISTPLUGIN_OK;
}

void WINAPI ListSetDefaultParams(ListDefaultParamStruct*) {}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) { g_hInst = (HINSTANCE)hModule; }
    return TRUE;
}
