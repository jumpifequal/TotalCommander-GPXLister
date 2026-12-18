# GPXLister - Lister Plugin for Total Commander

**Binary names:** `GPXLister.wlx` and `GPXLister.wlx64`

**FIT/KML support:** `.fit` files are converted transparently through `Fit2Gpx.exe`, and `.kml` or `.kmz` files through `kml2gpx.exe`, into a temporary GPX file, rendered through the existing GPX engine, and cleaned up after loading.

The bundled kml2gpx 1.2 accepts Unicode paths and skips points without coordinates. Each polygon boundary becomes a separate closed track, including any inner rings. GPX stores the outlines without a fill. KML conversion errors appear in Lister. Opening the next valid file restores the map.

**Purpose:** Fast preview of .gpx tracks in Total Commander's Lister (10/11+), featuring interactive maps, elevation profiles, and multi-track selection.

## 1) Intent & Overview

**GPXLister** is a high-performance WLX (Lister) plugin for **Total Commander** designed to render GPX tracks directly within the Lister window. It provides a visual alternative to plain text, plotting coordinates onto a responsive map.

- **Visual Rendering:** Displays GPX **tracks** (`trk`/`trkseg`/`trkpt`) with anti-aliased lines and elevation profiles. Waypoints and multiple tracks GPX are supported 
- **Map Background:** Uses Slippy Map tiles (OpenStreetMap by default) with an automatic fallback to a cartographic grid when offline.
- **Map Style Cycle:** Quickly switch forward or backward between configured map styles, or select a specific style from the map context menu.
- **Multi-Track Support:** Handles files with multiple tracks using a selectable and **resizable lateral sidebar**.
- **Performance:** Capable of rendering large GPX files (100,000+ points) smoothly without blocking the UI.
- **Zero Disk Footprint:** All tiles and bitmaps are managed in RAM; no temporary files are written to disk.
- **Clean Lifecycle:** Full resource release (threads, COM, D2D) upon closing the Lister window.

## 2) Technical Design

- **Projection:** Uses **Web Mercator (EPSG:3857)** to project geographic coordinates into pixel space.
- **Rendering Engine:** Utilises **Direct2D** for hardware-accelerated, high-quality drawing.
- **DPI Awareness:** Fully compatible with Windows scaling settings for crisp rendering on high-resolution displays.
- **Asynchronous Loading:** PNG tiles are downloaded via background worker threads and promoted to the UI thread once decoded.
- **Antimeridian Handling:** Correctly handles tracks that cross the 180Â° longitude line.

## 3) Installation

### Build Output Folders

- The Visual Studio project targets the **v145** toolset from the Visual Studio 2026 Insiders distribution.
- Win32 builds write to `x32\<Configuration>\GPXLister.wlx`.
- x64 builds write to `x64\<Configuration>\GPXLister.wlx64`.

### A) Manual Installation

1. Copy **`x32\Release\GPXLister.wlx`** (and/or **`x64\Release\GPXLister.wlx64`**) to a dedicated folder (e.g. `%COMMANDER_PATH%\Plugins\WLX\GPXLister\`). Copy the complete **`web`** folder beside the plugin for 3D support. Keep **`Fit2Gpx.exe`** in the same folder if you want `.fit` support and **`kml2gpx.exe`** in the same folder if you want `.kml` and `.kmz` support.
2. In **Total Commander**: Navigate to `Configuration -> Options... -> Plugins -> Lister plugins (WLX) -> Add...`.
3. Select the plugin binary and confirm the detect string.
4. On a new installation, optionally copy `GPXLister_example.ini` to `GPXLister.ini` beside the plugin before first use. If the file already exists, keep it.

**Updating an existing installation.** Close Lister and extract the new distribution into the plugin folder. Both the plugin and source ZIPs include `GPXLister_example.ini`. Extracting them leaves `GPXLister.ini` unchanged. Compare the example with your active file and merge individual settings as needed. Keep custom keys and endpoints in the active file because future updates can replace the example.

### B) Recommended Detect String

EXT="GPX" | EXT="FIT" | EXT="KML" | EXT="KMZ"

## 4) Usage & Controls

### Keyboard Shortcuts

- **D / d** - Toggle between the default flat 2D view and the preferred 3D renderer from `3d_model`.

- **Arrow Keys** - Pan the map.

- **+ / -** - Zoom in and out.

- **F / f** - **Fit to window** (recentre and choose the best zoom for the active selection).

- **M/m** - Toggle **map tiles** on/off.

- **T / t** - Cycle forward through the configured map styles from `mapTypeOrder`.

- **Shift+T** - Cycle backward through the configured map styles.

- **G/g** - Toggle **grid overlay** on/off.

- **E/e** - Toggle **elevation profile** (the state is saved automatically to the INI file).

- **V/v** - Toggle **speed profile** independently from the elevation profile.

- **Ctrl+C / Ctrl+Ins** - Copy the current visible Lister view to the clipboard as PNG.

- **I/i** - Show statistics for the highlighted range, selected track or all tracks.

- **Ctrl+click**, then **Ctrl+click** or **click** another recorded point on the same track in 2D, 3D or the profile. Either order works. The summary opens automatically. Click the map again to clear the range. Set `selectionColor=#FFFFFF` to set the 2D highlight and the 3D outline or `directionArrows=0` to hide the direction markers.

- **S/s** - Toggle **slope-based track colouring** on/off (progressive colouring based on gradient).

### Measuring a section

In 3D, Ctrl+click the start and Ctrl+click the end. The selected section appears in blue with a contrasting outline on the map and a blue band on the profile. After closing the summary, Ctrl+click again to start a new section or click normally to clear the highlighted range. The green measurement reference has its own **Remove measure from here** command.

Move the mouse at least four CSS pixels while holding Ctrl and the left button to rotate or tilt the map. This leaves an unfinished or completed selection intact, even if you drag back to the starting position before releasing.

Right-click a point on the track and choose **Measure from here**. A green circle marks the reference on the 2D or 3D map. Drag its green line on the profile to change the reference. Hover another point to read the distance along the track and the elapsed time when available. Values before the reference are negative. Without a reference on that track, the measurement starts at its first point.

Choose **Measure summary** at the destination to highlight the section and open its statistics. The summary uses positive distances and durations in either direction. Gain and loss use the full track's smoothed elevation so adjacent sections add up. **Remove measure from here** clears the reference and the highlight. Ctrl+click also sets the reference when the menu is enabled. Set `showMeasureFromHereMenuOption=0` to keep only Ctrl+click selection.

The summary adds recorded intervals within each segment. Missing, duplicate or reversed times, gaps over `timeGapThresholdSec` (default 600 seconds) and speeds above 150 km/h contribute neither time nor distance to the averages. The distance card still shows the entire geometry. Movement starts at 1 km/h. Moving average uses only moving distance and time. Slower consecutive samples form a stop. A segment boundary or discarded interval ends the stop. These estimates leave source timestamps unchanged.

### Map appearance

The 2D map uses `colorTheme=0` for the Windows app theme, `1` for light, `2` for dark or `3` for the Total Commander theme. Dark mode dims the raster background while preserving track colours.

### Mouse Interactions

- **Left-drag** - Pan the map.

- **3D rotate/pitch** - Right-drag, or hold **Ctrl** or **Shift** while left-dragging. `Shift`+arrow keys provide keyboard rotation/pitch.

- **3D orientation** - Press **N** for north-up, **U** for top-down, and **Space** to stop camera animation.

- **Mouse wheel** - Zoom in/out toward the cursor position.

- **Double-click** - Fit to window the track

- **Right-click (map view)** - Open a context menu with direct access to existing actions.
  
  - Toggle tiles (M)
  - 3D view (D)
  - Map style submenu (uses `mapTypeOrder`)
  - Fit to window (F)
  - Toggle grid when tiles are off (G)
  - Add track file...
  - Track summary (I)
  - Copy view to clipboard (Ctrl+C)
  - Toggle elevation profile (E)
  - Toggle speed profile visibility (V)
  - Toggle slope colouring on track (S)
  
  The menu is shown only when the pointer is inside the map view.
  It is not shown when right-clicking the sidebar or the elevation profile area.

- **Sidebar drag** - Drag the right edge of the lateral panel to resize the track list.
* **Mouse over** - Go near the track or on the elevation window to activate mouse over.
  
  ### Overlays
- **Top-left:** Active **track name**, latitude, and longitude.

- **Bottom-left:** Mandatory map data attribution.

- **Bottom-centre:** Dynamic **scale bar**.

- **Elevation Profile:** Synchronised hover line showing elevation at specific points along the track.

- **3D overlays:** The left toolbar fits and zooms the track, changes the pitch, toggles statistics, labels, elevation and slope colours, opens track information and returns to 2D. The layers button below the compass cycles maps (Shift reverses direction). The statistics card shows distance, ascent, descent, highest point, moving time and average speed over valid timed intervals. Hovering a track point shows coordinates, elevation, speed, and the source GPX time converted to local time. Hovering or clicking the altitude/speed profile highlights the same position with a visible 3D point marker; double-click also focuses the camera. Pressing `D` immediately hands the active hover point to the incoming view, showing its marker and one matching profile guide without requiring camera movement. These are transient hover indicators: both follow the live point and disappear on mouse-out instead of returning to the transition point.

For a single displayed track, the map marks the start, finish and highest sample. Start and finish share a label when less than 15 m apart. Named waypoints use the remaining slots in a 64-label budget. Overlapping map labels are suppressed. The shaded elevation profile uses the same track distances and shows the high point when space permits. Compact windows simplify the card and profile.

Drag anywhere on the statistics card with the left mouse button to reposition it. When 3D opens, GPXLister checks the rendered track for free space. If the full card would overlap the route, it tries a compact layout. If neither fits, use the statistics button on the left toolbar to show it manually. Panning and zooming keep the card in place.

### Optional 3D view

Files always open in the native flat 2D renderer. The `D` key or **3D view (D)** context-menu item starts the preferred renderer only when requested. Model `1` is a pitched perspective map without a terrain mesh. Model `2` is real terrain built from DEM tiles. Both models require the bundled `web` folder and the Microsoft Edge WebView2 Evergreen Runtime; the plugin needs no separate `WebView2Loader.dll`. If WebView2, local web assets, or the terrain provider fail during startup, GPXLister closes the 3D renderer and returns to flat 2D with a diagnostic banner. An isolated terrain-tile failure after startup does not close an otherwise working 3D session.

### Slope-based track colouring

GPXLister can render the track polyline with progressive colouring driven by the local gradient (slope). This is designed to be readable and stable rather than flickery on dense GPX samples.

- **Enable/disable:** Press **S** or use the map right-click context menu item.

- **How it is calculated:** The gradient is computed from elevation change divided by horizontal distance, then mapped to a colour ramp (downhill->blue, flat->green, uphill->red) and blended with the per-track base colour.

- **Noise control:** The colour is updated in distance windows (not on every raw GPX segment). The window length is adaptive, using longer windows on near-flat sections and shorter windows on steeper sections, while staying above GPX noise.

- **Rendering quality:** Track stroke uses rounded joins and caps to avoid visible seams when colours change between windows.

## 5) INI Configuration (`GPXLister.ini`)

The plugin looks for `GPXLister.ini` beside the WLX binary first, then in the working directory. Missing options use built-in defaults. The plugin can save settings during use. Editing `GPXLister_example.ini` alone has no effect.

| Key                         | Type   | Default                                                 | Description                                                                                                                     |
| --------------------------- | ------ | ------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------- |
| `useTiles`                  | bool   | `1`                                                     | Enable map tile background.                                                                                                     |
| `showGridWhenNoTiles`       | bool   | `1`                                                     | Draw grid lines when tiles are unavailable.                                                                                     |
| `showScale`                 | bool   | `1`                                                     | Show the dynamic scale bar.                                                                                                     |
| `showCoords`                | bool   | `1`                                                     | Show latitude, longitude, and track name.                                                                                       |
| `initialZoom`               | int    | `13`                                                    | Default zoom level (3..19).                                                                                                     |
| `showElevationProfile`      | int    | `1`                                                     | Default visibility of the elevation window.                                                                                     |
| `showSpeedProfile`          | int    | `0`                                                     | Default visibility of the speed profile. Runtime changes made with V or the context menu are saved here.                        |
| `showSlopeColouringOnTrack` | int    | `0`                                                     | Default visibility of slope-based progressive colouring on the map track polyline.                                              |
| `trackLineWidth`            | float  | `2.0`                                                   | Stroke width used to draw the track polyline on the map (clamped to a safe range).                                              |
| `hoverCircleRadius`         | float  | `6.0`                                                   | DPI-aware logical radius shared by the 2D and 3D hover marker, clamped to `2.0` through `30.0`.                                 |
| `speedProfileColor`         | string | `#0059F2`                                               | Speed profile colour as `#RRGGBB`. Invalid values fall back to the default blue.                                                |
| `3d_model`                  | int    | `2`                                                     | Preferred 3D renderer: `1` perspective, `2` real DEM terrain. Missing/invalid values are written as `2`.                        |
| `terrainProvider`           | string | `terrarium`                                             | Real-terrain provider: `terrarium` or `maptiler`.                                                                               |
| `terrariumTerrainEndpoint`  | string | AWS Terrarium URL                                       | Free Terrarium XYZ elevation tiles; no API key required.                                                                        |
| `mapTilerTerrainEndpoint`   | string | MapTiler Terrain RGB TileJSON                           | MapTiler terrain URL; `{key}` is replaced by `mapTilerApiKey`.                                                                  |
| `mapTilerApiKey`            | string | empty                                                   | API key required for the default MapTiler terrain endpoint.                                                                     |
| `terrainExaggeration`       | float  | `1.0`                                                   | Vertical terrain scale, clamped to `0.1` through `5.0`.                                                                         |
| `fitConverter`              | string | `Fit2Gpx.exe`                                           | Converter executable for `.fit` files. Relative names search the plugin folder first, then `PATH`.                              |
| `fitArgs`                   | string | `{input} {output} --elevation-dataset srtm30m,eudem25m` | Fit2Gpx command-line template. Supports `{converter}`, `{input}`, and `{output}`.                                               |
| `fitTimeoutSec`             | int    | `60`                                                    | Maximum FIT conversion time before the converter is terminated and an error is shown.                                           |
| `kmlConverter`              | string | `kml2gpx.exe`                                           | Converter executable for `.kml` and `.kmz` files. Relative names search the plugin folder first, then `PATH`.                   |
| `kmlArgs`                   | string | `{input} {output} --elevation-dataset srtm30m,eudem25m` | kml2gpx command-line template. Supports `{converter}`, `{input}`, and `{output}`.                                               |
| `kmlTimeoutSec`             | int    | `60`                                                    | Maximum KML/KMZ conversion time before the converter is terminated and an error is shown.                                       |
| `mapTypeOrder`              | string | `standard,satellite,topo`                               | Startup, forward/backward keyboard-cycle, and context-menu order for map styles. Valid values: `standard`, `satellite`, `topo`. |
| `standardTileEndpoint`      | string | `OSM URL`                                               | URL template for the standard map style. Legacy `tileEndpoint` is still accepted as an alias.                                   |
| `satelliteTileEndpoint`     | string | `Google Sat`                                            | URL template for the satellite map style.                                                                                       |
| `topoTileEndpoint`          | string | `OpenTopoMap URL`                                       | URL template for the topo map style.                                                                                            |
| `userAgent`                 | string | `GPXLister`                                             | HTTP User-Agent for requests.                                                                                                   |
| `workers`                   | int    | `4`                                                     | Concurrent download threads (1..8).                                                                                             |
| `requestDelayMs`            | int    | `75`                                                    | Base inter-request delay (throttling).                                                                                          |
| `backoffStartMs`            | int    | `500`                                                   | Initial exponential backoff after network errors.                                                                               |
| `backoffMaxMs`              | int    | `4000`                                                  | Maximum backoff delay for retries.                                                                                              |
| `prefetchRings`             | int    | `2`                                                     | Number of tile rings to pre-load around the view.                                                                               |
| `maxBitmaps`                | int    | `512`                                                   | LRU capacity for in-memory bitmaps.                                                                                             |

## 6) Supported Map Tile Providers

GPXLister supports raster map tiles that return PNG or JPEG images from a URL template containing `{z}`, `{x}`, and `{y}`. Use `mapTypeOrder` to choose the startup, keyboard-cycle, and context-menu order for `standard`, `satellite`, and `topo`; `T` moves forward and `Shift+T` moves backward through that order. Unknown values are ignored, duplicates are removed, and the `mapTypeOrder` key is repaired when possible.

Example:

```ini
mapTypeOrder=standard,satellite,topo
standardTileEndpoint=https://tile.openstreetmap.org/{z}/{x}/{y}.png
satelliteTileEndpoint=https://server.arcgisonline.com/ArcGIS/rest/services/World_Imagery/MapServer/tile/{z}/{y}/{x}
topoTileEndpoint=https://a.tile.opentopomap.org/{z}/{x}/{y}.png
userAgent=GPXLister/2.9
```

| Provider                    | INI endpoint example                                                                                                                                                        | Pros                                                                                                                   | Cons and limits                                                                                                                                                                                             |
| --------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| OpenStreetMap Standard      | `standardTileEndpoint=https://tile.openstreetmap.org/{z}/{x}/{y}.png`                                                                                                       | Best general street map; current OSM road, path, and POI data; no API key.                                             | Community-funded service with a strict [tile usage policy](https://operations.osmfoundation.org/policies/tiles/). Use a stable `userAgent`, avoid bulk/offline downloading, and keep request volume modest. |
| OpenTopoMap                 | `topoTileEndpoint=https://a.tile.opentopomap.org/{z}/{x}/{y}.png`                                                                                                           | Topographic map with contours and hill shading; lowest-impact way to get cliff/terrain shadowing without code changes. | Third-party service with its own availability and usage expectations; can be slower than commercial CDNs; style is less clean for city navigation.                                                          |
| CARTO Voyager raster        | `standardTileEndpoint=https://a.basemaps.cartocdn.com/rastertiles/voyager/{z}/{x}/{y}.png`                                                                                  | Clean, high-contrast presentation map; GPX tracks remain easy to see.                                                  | Check CARTO terms for redistributed or heavy use; no terrain shadows.                                                                                                                                       |
| Esri World Imagery          | `satelliteTileEndpoint=https://server.arcgisonline.com/ArcGIS/rest/services/World_Imagery/MapServer/tile/{z}/{y}/{x}`                                                       | Good satellite/air-photo coverage; useful as the alternate **T** layer.                                                | Uses ArcGIS cached tile order `{z}/{y}/{x}`. Esri requires attribution for Esri and data providers; imagery age and resolution vary by area.                                                                |
| ArcGIS Static Basemap Tiles | `standardTileEndpoint=https://static-map-tiles-api.arcgis.com/arcgis/rest/services/static-basemap-tiles-service/v1/arcgis/outdoor/static/tile/{z}/{y}/{x}?token=YOUR_TOKEN` | Professional street, outdoor, light, and dark styles.                                                                  | Requires an ArcGIS token unless authorization headers are used; GPXLister can only pass tokens in the URL. Uses `{z}/{y}/{x}` and 512 px source tiles, so visual scaling may differ.                        |
| Thunderforest               | `topoTileEndpoint=https://api.thunderforest.com/outdoors/{z}/{x}/{y}.png?apikey=YOUR_KEY`                                                                                   | Outdoor, cycle, transport, landscape, and other specialist OSM-derived styles.                                         | Requires an API key and is plan/rate-limit based. See the [Thunderforest tile docs](https://www.thunderforest.com/docs/map-tiles-api/).                                                                     |
| Stadia Maps raster          | `topoTileEndpoint=https://tiles.stadiamaps.com/tiles/outdoors/{z}/{x}/{y}.png?api_key=YOUR_KEY`                                                                             | CDN-backed raster styles, including outdoors and migrated Stamen styles.                                               | Usually requires domain auth or an API key outside localhost; max zoom depends on style. Use the 256 px URL, not `{r}` retina placeholders.                                                                 |
| MapTiler raster             | `satelliteTileEndpoint=https://api.maptiler.com/tiles/satellite-v2/{z}/{x}/{y}.jpg?key=YOUR_KEY`                                                                            | Commercial satellite and map styles with predictable service levels.                                                   | Requires a MapTiler API key. Many examples are TileJSON or vector style URLs; GPXLister needs a direct raster tile URL.                                                                                     |
| Self-hosted XYZ tiles       | `standardTileEndpoint=https://your-server.example/tiles/{z}/{x}/{y}.png`                                                                                                    | Full control; best for offline/private/high-volume use, custom styles, or pre-rendered DEM hillshade.                  | You operate storage, rendering, caching, attribution, and uptime. Tiles must use Web Mercator XYZ-compatible coordinates.                                                                                   |

Unsupported or limited cases:

- Vector tiles (`.pbf`), Mapbox/MapLibre style JSON, and TileJSON-only endpoints are not rendered.

- Provider templates using `{s}`, `{r}`, `{quadkey}`, signed headers, or POST-created sessions are not expanded.

- Official Google Map Tiles API 2D tiles require a session token created by a POST request and have strict caching/attribution rules, so they are not a simple INI-only provider. Older direct Google tile URLs may work technically, but they are not recommended unless your usage is explicitly allowed by Google terms.

- Tiles are cached in RAM only. GPXLister is an interactive viewer, not an offline tile downloader.

## 7) Troubleshooting

- **Blank background:** Verify internet connectivity and ensure map tiles are enabled (**M** key).

- **Fit not working:** Ensure a track is actually selected. Press **F** to recentre the view.

- **Slow loading:** Increase the number of `workers` or `prefetchRings` in the INI file if your connection permits.

## 8) License & Attribution

- Map data Â© **OpenStreetMap contributors**.

- Developed utilising Windows **Direct2D**, **WIC**, and **WinINet** APIs.

- Largely coded via Gemini Pro.

## Versions

### v2.9.2 (2026-12-18)

- Keep the 3D rotation pivot at a fixed elevation during Ctrl+drag and Shift+drag. Returning to the original angle keeps the track aligned with the cursor.
- Ship `GPXLister_example.ini` to preserve the user configuration during upgrades.
- Added Ctrl+click selection and blue section highlighting to both 3D views. Ctrl+drag continues to rotate the map.

### v2.9.1 (2026-12-18)

- Keep Ctrl pressed for both clicks to complete a section on the same track. A plain second click still works.
- Right-click directly on the 3D track to measure from that point or end a section there. Right-clicking empty space disables both commands.

### v2.9.0 (2026-12-18)

- Measure a section in either direction and inspect moving time, stops and recording gaps.
- Choose the 2D colour theme, direction arrows and selection highlight in the INI.
- Use the 3D toolbar, reposition the statistics card and follow landmarks on the shaded profile.
- Import KML and KMZ with kml2gpx 1.2. The Win32 plugin also removes a static dependency on the precise Windows clock API.

* **v2.8.2 - Minor ahestetic adjustments**
  
  - New ini setting for hovering circle radius in logic pixels (DPI adapted) `hoverCircleRadius`, default value to 6.0. Valid range 2.0 - 30.0
  - Hovering circle is now DPI-aware
  - Current 2D map center and zoom are now preserved when entering 3D.
- **v2.8.1 - Reliable 3D hover synchronisation**
  
  - Made the 3D hover marker visible and correctly aligned immediately after entering 3D, without requiring a resize or camera drag.
  - Kept the active point and altitude/speed profile guide synchronised across view switches, profile interaction, and downsampled tracks.
  - Fixed stale or duplicate hover indicators, incorrect 3D timestamps, and marker fading at some camera angles.
  - Prevented isolated terrain-tile failures from closing an active 3D session.

- **v2.8 - Optional perspective and real 3D terrain**
  
  - Added on-demand 3D via `D` and the map context menu while preserving flat 2D startup.
  - Added perspective and real DEM terrain modes with Terrarium default and MapTiler API-key support.
  - Kept overlays, track filtering, profiles, point selection, slope colouring, and keyboard/mouse navigation synchronised in 3D.
  - Added bounded memory caches, deterministic renderer release, and safe fallback to 2D.

- **v2.7.1 - Reverse map style cycling**
  
  - Added **Shift+T** to cycle backward through configured map styles for quick side-by-side comparisons such as Standard vs Topo.

- **v2.7 - Configurable map styles**
  
  - Added `mapTypeOrder` to control startup map style, keyboard cycle order, and context-menu order.
  - Added standard, satellite, and topo map style slots with `standardTileEndpoint`, `satelliteTileEndpoint`, and `topoTileEndpoint`.
  - Replaced the old context-menu tile-server toggle with a **Map style** submenu for direct style selection.
  - Added **Add track file...** to append GPX/FIT/KML/KMZ files temporarily to the current view.
  - Added safe repair for invalid or duplicate `mapTypeOrder` values, while preserving legacy `tileEndpoint` compatibility.

- **v2.6 - Clipboard copy and persistent speed profile**
  
  - Added **Ctrl+C / Ctrl+Ins / Copy view to clipboard** for the current visible Lister view.
  - Added the same copy action to the map right-click context menu.
  - Persisted **V / speed profile** visibility in `showSpeedProfile`.

- **v2.5.1 - Reliable Fit to Window shortcut**
  
  - Fixed unreliable **F / Fit to window** activation in Total Commander by handling its WLX host command path.
  - Preserved matching behavior for the map keyboard shortcut and contextual-menu action.

- **v2.5 - KMZ import support and recompile via VS 2026**
  
  * Added transparent `.kmz` support through hidden `kml2gpx.exe` conversion, with template-based `kmlArgs` and temporary GPX cleanup.
  
  * Recompilation via stable VS 2026 to avoid false VirusTotal positive warnings
* **v2.4 - KML import support**
  
  - Added transparent `.kml` support through hidden `kml2gpx.exe` conversion, with template-based `kmlArgs` and temporary GPX cleanup.
- **v2.3 - GPX viewing polish**
  
  - Changed **Fit to Window** to the standard **F** shortcut and removed the old X shortcut.
  - Redesigned the **I** information dialog with a DPI-aware card layout and clearer spacing.
  - Fixed summary elapsed time and average speed for patched/multi-track files with large timestamp gaps.
  - Made ascent/descent and sustained slope calculations robust against noisy live-recorded GPX samples.
  - Made speed and elevation profiles independently toggleable (**V** and **E**) and gave the speed profile its own scale.
  - Added configurable `speedProfileColor` with blue as the default.
  - Added transparent `.fit` support through hidden `Fit2Gpx.exe` conversion, with template-based `fitArgs` and temporary GPX cleanup.
  - Improved mouse-wheel zoom anchoring, sidebar resizing, profile/map hover synchronisation, and overlay readability under DPI scaling.
  - Build outputs are now organised under `x32` and `x64`.

- **v1.0** - Initial public release.

- **v1.3** - Added elevation profiles and support for multiple track colours.

- **v1.4** - Added multi-track support, resizable sidebar, and track name overlays.

- **v1.5** - Added **Satellite Mode toggle ('T' key)** with customisable satelliteTileEndpoint in INI. Improved Google Maps tile support. Added mouse hover on the track window

- v1.6 - Added mouse contextual menu

- v1.7 - Added support for waypoints

- v1.8 - Added slope-based track colouring and configurable track stroke width.

- v1.9 - A bunch of functions and fixes
  
  - Added Speed Profile support ('V' key) with locale-independent parsing fix. Supports ISO 8601 time format (used by GPX ) 
  
  - Improved mouse interactions: Smooth Zoom on scroll/touchpad, Double-Click on Map to zoom in, and Double-Click on  Profile to jump to the corresponding track location. 
  
  - Added smart smoothing for speed data to reduce GPS noise. 
  
  - Fixed elevation calculation. Now the Ascent and Descent are correct
  
  - Added Maximum and Minimum elevation in the Elevation window
  
  - Added to the tooltips the time, meaning when I passed in that point
  
  - Improved colouring of tooltips in Satellite mode

- **v2.0 - High-DPI Support & Precision Update**
  
  - **Added** full **High-DPI (Per-Monitor V2) support**. The plugin now renders crisp text and lines at any Windows scaling factor (125%, 150%, 175%+) without blurring or virtualization.
  
  - **Fixed** critical mouse misalignment ("cursor drift"). The red alignment circle now stays perfectly under the mouse cursor regardless of zoom level or screen scaling.
  
  - **Fixed** the Elevation Profile window appearing flattened/invisible on high-resolution screens by enforcing correct monitor-aware scaling.
  
  - **Improved** "Fit to Window" ('F' key) algorithm: increased map usage (tighter margins) and corrected vertical centering logic for a perfect view of the track.
  
  - **Fixed**: Switched internal coordinate systems to floating-point precision to prevent sub-pixel rounding errors during panning and zooming.
  
  - **Fixed:** Implemented dynamic linking for modern DPI APIs to ensure continued stability on older systems (Windows 7).

- **v2.1 - security increase**
  
  - increased handling of lock conditions (e.g. too long tracks, not responding or badly formed tiles servers, switches in between a tile download, locks)
  - added recap window with tracks statistics, invoked also with "I"
