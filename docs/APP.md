# The Mac app

**R3D to DNG** is a small window around the `r3d2dng` tool: a viewer, a frame scrubber, three
development controls, a desqueeze menu for anamorphic lenses and an Export button.

- [Using it](#using-it)
- [What the preview is, and is not](#what-the-preview-is-and-is-not)
- [How it is built](#how-it-is-built)
- [Building and installing](#building-and-installing)
- [Limits](#limits)

## Using it

### Opening a clip

Any of these works:

- drop an `.R3D` file on the window;
- **Open Clip…** in the window, or **File › Open Clip…** (⌘O);
- drop a file on the app's icon, or use **Open With** in Finder.

Opening takes about a second while the clip's details and timecodes are read. The window title
becomes the clip's name, and the bottom line shows camera, resolution, frame rate, lens and
exposure.

### Finding a frame

| Control | Action |
| --- | --- |
| Slider | Drag to scrub through the clip |
| ◀ ▶ buttons, or ← → keys | One frame back or forward |
| Shift-← and Shift-→ | Ten frames back or forward |
| Frame field | Type a frame number and press Return |

The frame number counts from 0, and the last frame's number is shown after "of". The timecode of
the current frame is shown at the right.

While you drag a slider the preview is rendered at a quarter of the clip's resolution to keep up;
when you let go, a sharper half-resolution preview replaces it.

### Development controls

| Control | Range | Effect on the exported DNG |
| --- | --- | --- |
| White balance | 2000 K to 10000 K, in steps of 50 | Changes the stored image data: RED's decoder applies the white balance |
| Tint | −50 to +50 | Same |
| ISO | 100 to 25600 | Changes only the default brightness; the stored data is the same |
| As Shot | | Returns all three to the values recorded in the clip |

They start at the clip's recorded values. If a clip was shot with a white balance that does not
match the light, or exposed brightly for its ISO, the first preview shows exactly that; adjust
here, or leave it and correct the DNG in your raw converter.

### Anamorphic lenses

| Control | Choices | Effect on the exported DNG |
| --- | --- | --- |
| Desqueeze | Off, 1.25×, 1.3×, 1.33×, 1.5×, 1.6×, 1.65×, 1.8×, 2× | The image is stretched horizontally by that factor, in the preview and in the export |

Choose the squeeze factor of the lens the clip was shot with. The preview shows the result at
once, so a wrong factor is easy to spot: circles look like ovals.

Desqueeze describes the lens, not the development, so **As Shot** does not reset it and it stays
selected when you open the next clip. It returns to Off when the app is restarted. If a clip
records its own squeeze factor, as RED cameras do in their anamorphic modes, that factor is
selected when the clip is opened.

The app always stretches the stored pixels (the tool's `resample` mode), so the DNG looks right in
every program. For the tag-only alternative, use the command-line tool.

### Exporting

**Export DNG…** (⌘E, also in the File menu) saves the frame on screen at full resolution with the
current settings. The suggested name is `<clip>_<frame>.dng`, and the save dialog starts in the
folder you last exported to.

An export takes a second or two. Afterwards the bottom line shows **Saved …** with a **Show in
Finder** link; if something went wrong, the tool's error message appears there instead.

## What the preview is, and is not

The preview is decoded by RED's software at reduced resolution and shown with a simple filmic tone
curve. It is there to pick a frame and judge white balance and exposure roughly.

It is not a preview of how a raw converter will render the DNG. Converters apply their own tone
curve and highlight handling, typically with more contrast, and highlights that roll off gently in
the app can look clipped in a converter's default rendering until you lower Exposure or Highlights.
The data is the same in both cases.

## How it is built

The app is one Swift file, [`app/R3DtoDNG.swift`](../app/R3DtoDNG.swift), using SwiftUI. It
contains no image processing. Everything is done by running the `r3d2dng` executable that sits
next to the app's own executable inside the bundle:

| When | Command the app runs |
| --- | --- |
| A clip is opened | `r3d2dng <clip> --info --json` |
| A preview is needed | `r3d2dng <clip> --frame N --preview <temporary file> --preview-res half\|quarter --iso … --kelvin … --tint …` |
| Export | `r3d2dng <clip> --frame N -o <file> --force --quiet --iso … --kelvin … --tint …` |

When a desqueeze factor is selected, `--desqueeze F` is added to the last two.

`--force` is passed on export because the save dialog has already asked about replacing an
existing file.

A few details that make scrubbing feel responsive:

- **Only the latest request is rendered.** While a preview is being rendered, further changes are
  not queued. When the render finishes, the app looks at where the controls are now and renders
  that. Dragging a slider across 300 frames therefore renders a handful of them, not 300.
- **Previews are cached** in memory (the last 24), keyed by frame and settings, so stepping back
  and forth is instant.
- **The preview command skips metadata.** Because the app always passes ISO, Kelvin and tint, the
  tool does not need to ask REDline about the clip first.

Temporary preview files live in a per-process folder in the system's temporary directory and are
removed as they are read; the folder is removed when the app quits.

The app remembers one preference: the folder of the last export.

### Structure of the source

| Part | Role |
| --- | --- |
| `ClipInfo`, `Tool` | Decoding the tool's JSON; running the tool off the main thread |
| `Develop` | ISO, Kelvin and tint, and the command-line arguments for them |
| `AppModel` | All state: the clip, the current frame and settings, the preview loop, export |
| `ContentView`, `ViewerView`, `ControlsView` | The window |
| `AppDelegate`, `R3DtoDNGApp` | Lifecycle, opening files from Finder, the File menu |

## Building and installing

```bash
./build_app.sh
```

The script:

1. builds `r3d2dng` with `make`;
2. compiles the Swift source with `swiftc` for the Mac's own architecture, targeting macOS 13;
3. assembles `R3D to DNG.app` by hand (executables, `Info.plist`, icon), with no Xcode project;
4. draws the icon with [`app/make_icon.swift`](../app/make_icon.swift) and converts it to `.icns`;
5. signs the bundle ad hoc.

It needs Apple's command-line developer tools and nothing else.

To install, copy the bundle to Applications:

```bash
ditto "R3D to DNG.app" "/Applications/R3D to DNG.app"
```

The app declares itself as a viewer for `.R3D` files, so after the first launch it appears under
**Open With** in Finder. It does not make itself the default.

## Limits

- The app looks for REDline in the default REDCINE-X PRO location only.
- One clip and one frame at a time. For batches, use the command-line tool.
- No playback: the viewer shows stills.
- The app is signed ad hoc and not notarised. It runs on the Mac that built it; another Mac will
  refuse a copied build unless it is built there.
