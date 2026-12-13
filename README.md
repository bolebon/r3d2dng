<p align="center"><img src="docs/icon.png" width="128" alt="R3D to DNG icon"></p>

# R3D to DNG

Export any frame of a RED `.R3D` clip — including Nikon ZR **R3D NE** — as a DNG still that opens
in a raw converter with raw-style latitude for exposure, white balance and highlights.

The project has two parts:

- **R3D to DNG**, a small Mac app: open a clip, scrub to a frame, adjust white balance and ISO,
  export.
- **`r3d2dng`**, the command-line tool the app is built on. It can also be used on its own and in
  scripts.

Decoding is done by RED's own `REDline` tool, which ships with REDCINE-X PRO. This project contains
no RED code and does not read the R3D format itself; it drives REDline, then turns its output into
a properly described DNG.

## Contents

- [What you get](#what-you-get)
- [What you do not get](#what-you-do-not-get)
- [Requirements](#requirements)
- [Install](#install)
- [Using the app](#using-the-app)
- [Using the command-line tool](#using-the-command-line-tool)
- [How it works, in short](#how-it-works-in-short)
- [Working with the DNGs](#working-with-the-dngs)
- [Anamorphic footage](#anamorphic-footage)
- [Troubleshooting](#troubleshooting)
- [What has and has not been tested](#what-has-and-has-not-been-tested)
- [Project layout](#project-layout)
- [Further documentation](#further-documentation)
- [License and legal](#license-and-legal)

## What you get

- **Full-resolution, 16-bit, scene-linear image data** in REDWideGamutRGB, stored as a DNG
  "Linear Raw" image.
- **RED's primary development only**: demosaic and white balance, nothing else. No tone curve,
  highlight roll-off, sharpening, noise reduction or creative LUT is applied.
- **The clip's full highlight range.** The brightest value in the frame becomes the DNG white level
  and `BaselineExposure` records the scale, so the frame opens at its as-shot brightness with all
  the headroom still there for the Exposure and Highlights sliders.
- **Anamorphic desqueeze** for the standard squeeze factors (1.25×, 1.3×, 1.33×, 1.5×, 1.6×,
  1.65×, 1.8×, 2×), so stills from anamorphic lenses come out with their true proportions.
- **Lossless compression** (lossless JPEG, the compression DNG uses for raw data). A 6048 × 3402
  frame is about 80 MB, or about 125 MB with `--uncompressed`.
- **Colour description** (`ColorMatrix1`, `ForwardMatrix1`, D65 calibration illuminant) so raw
  converters interpret REDWideGamutRGB correctly.
- **Metadata**: camera, lens, shutter, aperture, ISO, focal length, focus distance, the capture
  time of the individual frame, frame rate, and the clip name, frame number and timecode.
- **An embedded preview** for file browsers.

## What you do not get

- **Not a Bayer-mosaic DNG.** RED's software never hands out the undebayered sensor data, so the
  frame is demosaiced by RED's decoder and stored as linear raw. You keep raw-style latitude, but
  the demosaic is RED's, not your raw converter's.
- **White balance is applied before the data is stored.** A raw converter therefore shows the
  as-shot white balance as roughly 6500 K with neutral tint, whatever the clip's Kelvin was. The
  temperature and tint sliders still work; they act relative to that starting point.
- **No audio, no sequences as a movie.** The output is stills. You can export many frames in one
  run, but each is its own DNG.

## Requirements

| | |
| --- | --- |
| Operating system | macOS. The app needs macOS 13 or later. |
| REDCINE-X PRO | Installed in its default location. It is a free download from red.com and provides `REDline`, which does the decoding. Any camera and codec your REDCINE-X version supports works here. |
| Rosetta 2 | Needed on Apple silicon, because `REDline` is an Intel binary (true of REDCINE-X PRO 65.2). |
| To build | Apple's command-line developer tools (`xcode-select --install`). Xcode itself is not required. |

## Install

```bash
git clone https://github.com/bolebon/r3d2dng.git
```

```bash
cd r3d2dng
```

Build the app (this also builds the command-line tool and puts a copy inside the app):

```bash
./build_app.sh
```

Then copy it to your Applications folder:

```bash
ditto "R3D to DNG.app" "/Applications/R3D to DNG.app"
```

To build only the command-line tool:

```bash
make
```

The result is a single `r3d2dng` executable with no dependencies beyond REDline. Put it anywhere
on your `PATH`.

The app is signed ad hoc, which is enough to run it on the Mac that built it. It is not notarised,
so build it on each Mac you want to use it on rather than copying the built app between machines.

## Using the app

1. Open **R3D to DNG**, then drop a clip on the window, choose **Open Clip…** (⌘O), or drop a clip
   on the app's icon.
2. **Find the frame.** Drag the slider, type a frame number, or step with ← and → (hold Shift to
   move ten frames). The timecode of the current frame is shown next to the frame number.
3. **Adjust if you want.** White balance, Tint and ISO start at the values recorded in the clip.
   The preview follows your changes. **As Shot** puts them back.
   For an anamorphic lens, choose its squeeze factor under **Desqueeze**.
4. **Export DNG…** (⌘E) saves the frame on screen at full resolution with those settings, then
   offers **Show in Finder**.

The preview is a quick reduced-resolution render with a simple tone curve. A raw converter shows
the exported DNG with its own rendering, usually with more contrast and harder highlights.

More detail: [docs/APP.md](docs/APP.md).

## Using the command-line tool

```bash
./r3d2dng clip.R3D --info                 # camera, resolution, frame count, timecode range
./r3d2dng clip.R3D --frame 120            # one frame  ->  clip_000120.dng
./r3d2dng clip.R3D --frame 0,48,100-104   # several frames and ranges
./r3d2dng clip.R3D --tc 00:00:21:08       # pick the frame by timecode
./r3d2dng clip.R3D -f 120 -o ~/Pictures/stills        # into a folder
./r3d2dng clip.R3D -f 120 -o ~/Pictures/hero.dng      # to a specific file
./r3d2dng clip.R3D -f 120 --kelvin 5600 --iso 800     # different white balance and ISO
./r3d2dng clip.R3D -f 120 --desqueeze 2               # 2x anamorphic lens
```

Frames are numbered from 0. Existing files are not overwritten unless you add `--force`.

| Option | Meaning |
| --- | --- |
| `-f`, `--frame LIST` | Frame numbers and ranges: `120`, `0,48,96`, `100-104`. Default: frame 0 |
| `-t`, `--tc TIMECODE` | The frame at this timecode, as listed by `--info` |
| `-o`, `--out PATH` | A `.dng` file name (single frame) or a folder. Default: `<clip>_<frame>.dng` in the current folder |
| `--force` | Overwrite existing files |
| `--uncompressed` | Skip lossless compression |
| `--kelvin K`, `--tint T` | Develop with a different white balance than the one recorded in the clip |
| `--iso N` | Different ISO. Only changes the default brightness; the stored image data is identical |
| `--chroma-nr` | Let REDline apply its chroma noise reduction (off by default) |
| `--desqueeze F` | Anamorphic squeeze factor: `1.25`, `1.3`, `1.33`, `1.5`, `1.6`, `1.65`, `1.8`, `2` (any value from 1 to 4), or `auto` to use the one recorded in the clip |
| `--desqueeze-mode M` | `resample` (default) stretches the stored pixels; `tag` stores them as shot and records the stretch for the raw converter |
| `--info` | Print clip information and exit. Add `--json` for machine-readable output |
| `--preview FILE` | Write a quick display-ready TIFF of one frame instead of a DNG |
| `--preview-res R` | Preview size: `half`, `quarter` (default) or `eighth` |
| `--redline PATH` | Use a REDline binary somewhere else (or set `$REDLINE`) |
| `-q`, `--quiet` | Only print errors |

Full reference, including the JSON format and exit codes: [docs/CLI.md](docs/CLI.md).

## How it works, in short

```
clip.R3D ──► REDline ──► 16-bit TIFF ──► r3d2dng ──► frame.dng
             (RED's      REDWideGamutRGB  undo Log3G10,
              decoder)   Log3G10,         scale to 16-bit linear,
                         primary dev      compress, add DNG tags
```

1. `r3d2dng` asks REDline for the clip's metadata, then for one frame as a 16-bit TIFF in
   REDWideGamutRGB / Log3G10 with every optional processing step switched off.
2. It undoes the Log3G10 curve using RED's published formula, which gives scene-linear values.
3. It scales those to fill 16 bits, with the brightest value in the frame as the white level, and
   records the scale in `BaselineExposure` so the default brightness is unchanged.
4. It compresses the image losslessly and writes it with the tags a raw converter needs.

The full story, with the reasoning behind each choice:
[docs/HOW_IT_WORKS.md](docs/HOW_IT_WORKS.md). The exact file structure and every tag written:
[docs/DNG_FORMAT.md](docs/DNG_FORMAT.md).

## Working with the DNGs

- **The DNG opens with the clip's as-shot ISO and white balance.** If a clip looks too bright or
  too cool in REDCINE-X, it looks the same here. Correct it in the raw converter, or export with
  `--iso` and `--kelvin` (or the app's controls).
- **ISO never changes the stored image.** It only moves `BaselineExposure`. Exporting at ISO 800
  and pulling Exposure down by three stops on an ISO 6400 export give the same result.
- **Clipped highlights are neutral.** RED's decoder brings all three channels to a common clip
  level, so blown areas come out white rather than tinted.
- **Raw converters pick profiles by camera name.** The DNG's `UniqueCameraModel` is deliberately
  not the plain camera name (for example `NIKON ZR R3D (REDWideGamutRGB)`), so a converter does
  not apply a profile meant for that camera's native stills to data that is in REDWideGamutRGB.

## Anamorphic footage

An anamorphic lens squeezes the picture horizontally onto the sensor. Give the lens's squeeze
factor with `--desqueeze` (or the app's **Desqueeze** menu) and the still is stretched back to its
true proportions. A 6048 × 3402 frame from a 2× lens becomes 12096 × 3402.

There are two ways to do it:

| Mode | What is stored | Shown correctly by |
| --- | --- | --- |
| `resample` (default; what the app does) | Pixels stretched horizontally with a cubic filter, in linear light. The height is untouched. The file grows with the factor | Everything |
| `tag` | Pixels exactly as shot, plus the DNG `DefaultScale` tag telling the raw converter to stretch them | Converters that apply `DefaultScale`. The macOS RAW engine (Preview, Quick Look, Photos) does not: it shows the image squeezed |

`tag` is the purist's choice, since no pixel is interpolated and the file stays small, but only use
it if you know your raw converter honours the tag.

`--desqueeze auto` uses the pixel aspect ratio recorded in the clip, which RED cameras set in
their anamorphic modes. Clips that record none (the Nikon ZR does not) are left alone, so give the
factor explicitly for those.

## Troubleshooting

| Problem | What to do |
| --- | --- |
| `REDline not found` | Install REDCINE-X PRO, or pass `--redline /path/to/REDline`, or set `$REDLINE`. The app looks in the default install location only. |
| `REDline could not read this clip` | The message includes REDline's own output. Check the clip opens in REDCINE-X PRO; update REDCINE-X PRO if the camera is newer than your version. |
| Nothing happens, or `Bad CPU type` on Apple silicon | Install Rosetta 2: `softwareupdate --install-rosetta` |
| The DNG looks very bright or blown out | The clip was exposed brightly for its ISO. Lower Exposure in the raw converter, or export at a lower `--iso`. No data is lost either way. |
| The DNG looks blue or orange | The clip's recorded white balance does not match the light. Set `--kelvin` (or the app's White balance slider), or correct it in the raw converter. |
| `… already exists` | Add `--force`, or choose another name or folder. |
| A desqueezed DNG still looks squeezed | It was exported with `--desqueeze-mode tag` and the program showing it ignores the tag. Export again without that option. |
| `ffmpeg` cannot open the DNG | Expected. ffmpeg does not implement lossless-JPEG tiles for non-Bayer DNGs. Export with `--uncompressed` if you need ffmpeg to read it. |
| macOS will not open the app | The app is not notarised. Build it on the Mac you use it on. |

## What has and has not been tested

Tested, on Apple silicon with macOS 26.4, REDCINE-X PRO 65.2.1 (R3D SDK 9.2.1):

- Nikon ZR **R3D NE** clips, 6048 × 3402 at 59.94 fps, at both of the camera's sensitivity modes.
- Stored pixel values against an independent implementation of the Log3G10 formula.
- The lossless compression, by decoding every tile with ffmpeg's lossless-JPEG decoder and
  comparing with the uncompressed export (see [tools/verify_dng.py](tools/verify_dng.py)).
- Reading and rendering the DNGs with the macOS RAW engine (Preview, Quick Look, `sips`).
- The app: opening clips, scrubbing, the controls, and exporting.
- Desqueeze, by applying it to ordinary (spherical) clips: the stretched pixel data against an
  independent implementation of the filter, the result in the macOS RAW engine, and the app's
  preview and export.

Not tested:

- Clips from RED's own cameras (KOMODO, V-RAPTOR and so on). They go through the same REDline
  path, so they are expected to work, but no such clip was available.
- Adobe Lightroom, Camera Raw, Capture One and other third-party raw converters. The file follows
  the DNG specification and uses the same structure Adobe's own linear DNGs use, but it has not
  been opened in them.
- Footage actually shot with an anamorphic lens, and `--desqueeze auto` on a clip that records
  its squeeze factor. No such clip was available.
- Whether third-party raw converters apply the `DefaultScale` tag written by `--desqueeze-mode tag`.
- HDRx clips, clips with frame guides, and multi-segment clips.

Speed on that machine: about 1.1 s for a full-resolution export, about 0.4 s for a preview.

## Project layout

```
r3d2dng.cpp          The command-line tool: REDline driver, TIFF reader, lossless JPEG
                     encoder, DNG writer. One file, no dependencies.
Makefile             Builds r3d2dng (and `make app` runs build_app.sh).
build_app.sh         Builds "R3D to DNG.app": compiles the Swift front end, bundles r3d2dng,
                     draws the icon, signs the bundle.
app/R3DtoDNG.swift   The app: a SwiftUI front end that runs the bundled r3d2dng.
app/Info.plist       The app's bundle description.
app/make_icon.swift  Draws the app icon.
tools/verify_dng.py  Checks the lossless compression of an exported DNG bit for bit.
docs/                Detailed documentation (see below).
```

## Further documentation

- [docs/HOW_IT_WORKS.md](docs/HOW_IT_WORKS.md) — the processing pipeline and why it is built this way
- [docs/DNG_FORMAT.md](docs/DNG_FORMAT.md) — the structure of the DNG files and every tag written
- [docs/CLI.md](docs/CLI.md) — complete command-line reference
- [docs/APP.md](docs/APP.md) — the Mac app: use, design, building
- [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) — building, verifying, REDline behaviours worth knowing, ideas
- [CHANGELOG.md](CHANGELOG.md) — version history

## License and legal

This project is not affiliated with or endorsed by RED Digital Cinema, Nikon or Adobe. RED, R3D,
REDCINE-X PRO, REDline, REDWideGamutRGB and Log3G10 are trademarks of RED Digital Cinema. Nikon is
a trademark of Nikon Corporation. DNG is a trademark of Adobe. REDline is RED's software and is
used under the terms that come with REDCINE-X PRO; this repository neither contains nor
redistributes it.

The code in this repository is released under the [MIT License](LICENSE). That license covers
this project only, not REDline or REDCINE-X PRO, which you need to obtain from RED.
