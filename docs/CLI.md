# Command-line reference

```
r3d2dng <clip.R3D> --info [--json]
r3d2dng <clip.R3D> [--frame LIST] [--tc TIMECODE] [-o OUTPUT] [--desqueeze F] [options]
r3d2dng <clip.R3D> --frame N --preview FILE [--preview-res R] [options]
```

Exactly one clip is given per run. Options may come before or after it.

- [Inspecting a clip](#inspecting-a-clip)
- [Choosing frames](#choosing-frames)
- [Where the files go](#where-the-files-go)
- [Development settings](#development-settings)
- [Anamorphic footage](#anamorphic-footage)
- [Previews](#previews)
- [Other options](#other-options)
- [What is printed](#what-is-printed)
- [Exit status and errors](#exit-status-and-errors)
- [Recipes](#recipes)

## Inspecting a clip

```bash
r3d2dng clip.R3D --info
```

```
/path/to/clip.R3D
  Camera         NIKON ZR
  Firmware       NIKON ZR Ver.01.01
  Codec          R3D NE
  Resolution     6048 x 3402
  Frame rate     59.940
  Frames         600  (numbered 0 to 599)
  Timecode       00:00:19:18  to  00.00.29.18
  Time of day TC 11:59:48:18
  ISO            6400
  White balance  3000 K, tint 0
  Shutter        1/125 s
  Aperture       F2.8
  Focal length   28mm
  Lens           NIKKOR Z 28-75mm f/2.8
  Recorded       20250614 115948
```

Rows the clip has no value for are left out. A clip that records an anamorphic squeeze factor also
gets an `Anamorphic` row. The exact spelling of values such as aperture and
focal length is REDline's.

### `--info --json`

The same information for programs. The app uses this to open a clip.

```json
{
  "path": "/path/to/clip.R3D",
  "camera": "NIKON ZR",
  "codec": "R3D NE",
  "lens": "NIKKOR Z 28-75mm f/2.8",
  "aperture": "F2.8",
  "focalLength": "28mm",
  "shutter": "1/125",
  "width": 6048,
  "height": 3402,
  "frames": 600,
  "fps": 59.940060,
  "iso": 6400,
  "kelvin": 3000,
  "tint": 0,
  "pixelAspect": 1,
  "timecodes": ["00:00:19:18", "00.00.19.19", "00:00:19:19", "…"]
}
```

| Key | Type | Notes |
| --- | --- | --- |
| `path` | string | Absolute path of the clip |
| `camera`, `codec`, `lens`, `aperture`, `focalLength`, `shutter` | string | Empty string when unknown |
| `width`, `height`, `frames` | integer | |
| `fps` | number | |
| `iso`, `kelvin`, `tint` | number | The clip's as-shot values; 0 when unknown |
| `pixelAspect` | number | Anamorphic squeeze factor recorded in the clip; 1 for spherical footage or when unknown |
| `timecodes` | array of strings | One per frame, in order. Empty when the clip has no per-frame table |

## Choosing frames

Frames are numbered from 0. With neither option, frame 0 is exported.

| Option | Meaning |
| --- | --- |
| `-f`, `--frame LIST` | A comma-separated list of frame numbers and ranges: `120`, `0,48,96`, `100-104`, `0,10-12,300`. May be repeated. `--frames` is accepted too |
| `-t`, `--tc TIMECODE` | The frame with this timecode. May be repeated. `--timecode` is accepted too |

Timecodes are the ones REDline reports; `--info` shows the first and last, and `--info --json`
lists all of them. A timecode is first looked up exactly as written. If that finds nothing, it is
compared by its digits alone, so `00002108` or `00;00;21;08` also work.

At frame rates above 30 fps, timecode counts at half the frame rate, so each timecode number
covers two frames. REDline tells them apart by the separators, for example `00:00:21:08` and
`00.00.21.08`. Write the timecode exactly as listed to get a particular one of the two.

`--frame` and `--tc` can be combined. A frame asked for twice is exported once. Frames are exported
in the order given.

## Where the files go

| `-o`, `--out` value | Result |
| --- | --- |
| *(not given)* | `<clip>_<frame>.dng` in the current folder, with the frame number padded to six digits: `clip_000120.dng` |
| A name ending in `.dng` | Exactly that file. Only valid when a single frame is exported |
| Anything else | Treated as a folder, created if needed; files are named as above |

`--output` is accepted too.

Existing files are never overwritten unless `--force` is given. The check happens for every frame
before any work starts, so a run either has room for all its files or does nothing.

Each DNG is written under a temporary `.part` name and renamed when complete.

| Option | Meaning |
| --- | --- |
| `--force` | Overwrite existing files |
| `--uncompressed` | Store the image without lossless compression. Larger files (width × height × 6 bytes) that every TIFF reader can open |

## Development settings

Without these options a frame is developed with the ISO and white balance recorded in the clip.

| Option | Meaning |
| --- | --- |
| `--kelvin K` | White balance colour temperature, in kelvin |
| `--tint T` | White balance tint, on RED's scale (0 is neutral) |
| `--iso N` | ISO. This only shifts the default brightness (`BaselineExposure`); the stored image data does not change |
| `--chroma-nr` | Leave REDline's chroma noise reduction on. It is switched off by default so the data stays as unprocessed as possible |

White balance is applied by RED's decoder before the data is stored, so `--kelvin` and `--tint` do
change the image data. See
[HOW_IT_WORKS.md](HOW_IT_WORKS.md#step-4-scaling-to-16-bits) for why ISO does not.

## Anamorphic footage

| Option | Meaning |
| --- | --- |
| `--desqueeze F` | Stretch the image horizontally by the lens's squeeze factor |
| `--desqueeze-mode M` | How: `resample` (default) or `tag` |

`F` is one of:

- a factor from 1 to 4, with or without a trailing `x`: `2`, `1.33`, `1.8x`. The standard
  anamorphic factors are 1.25, 1.3, 1.33, 1.5, 1.6, 1.65, 1.8 and 2;
- `auto`, to use the pixel aspect ratio recorded in the clip (no stretch if it records none);
- `none`, for no stretch, which is the default.

The width becomes `round(width × F)`; the height does not change.

| Mode | Stored image | `DefaultScale` tag |
| --- | --- | --- |
| `resample` | Stretched pixels, `round(width × F)` wide | 1, 1 |
| `tag` | Pixels as shot | F, 1 |

In `resample` mode every program shows the still correctly. In `tag` mode only raw converters that
apply `DefaultScale` do; the macOS RAW engine is not one of them. The embedded preview and
`--preview` images are stretched in both modes.

```bash
r3d2dng clip.R3D -f 120 --desqueeze 1.8
```

```
frame 120  TC 00:00:21:18  ->  ./clip_000120.dng
    10886 x 3402, 16-bit linear, 132.3 MB, brightest value 7.0 stops above mid grey
    anamorphic 1.8x: desqueezed from 6048 x 3402
```

## Previews

```bash
r3d2dng clip.R3D --frame 120 --preview frame.tif
```

Writes an 8-bit sRGB TIFF, tone-mapped for display, instead of a DNG. This is what the app shows
while you scrub. It takes exactly one frame and overwrites `FILE` without asking.

| Option | Meaning |
| --- | --- |
| `--preview FILE` | Write the preview here |
| `--preview-res R` | `half`, `quarter` (default) or `eighth` of the clip's resolution |

`--desqueeze` applies to previews too.

When `--iso`, `--kelvin` and `--tint` are all given (and `--desqueeze` is not `auto`), the clip's
metadata is not read at all, which
roughly halves the time per preview (about 0.4 s instead of 0.9 s on the test machine). In that
mode the frame number is not checked against the clip's length.

## Other options

| Option | Meaning |
| --- | --- |
| `--redline PATH` | The REDline binary to use |
| `-q`, `--quiet` | Print nothing except errors |
| `-h`, `--help` | Print a summary of the options |

REDline is looked for in this order:

1. `--redline PATH`
2. the `REDLINE` environment variable
3. `/Applications/REDCINE-X Professional/REDCINE-X PRO.app/Contents/MacOS/REDline`
4. `REDline` on the `PATH`

## What is printed

For each exported frame, two lines on standard output:

```
frame 120  TC 00:00:21:18  ->  ./clip_000120.dng
    6048 x 3402, 16-bit linear, 81.9 MB, brightest value 7.0 stops above mid grey
```

"Brightest value" is the frame's white point compared with 18% grey. It tells you how much
highlight range the frame holds: a high number on a frame with blown highlights is the camera's
clip point at that ISO.

Errors go to standard error, prefixed with `r3d2dng: `.

## Exit status and errors

| Status | Meaning |
| --- | --- |
| 0 | Everything asked for was written |
| 1 | An error; the message says which. Also returned when no clip is given |
| 130, 143 | Interrupted (Ctrl-C) or terminated |

The temporary folder used for REDline's output is removed in every case.

| Message | Cause |
| --- | --- |
| `no such file: …` | The clip path is wrong |
| `REDline not found at …` | REDCINE-X PRO is not installed where expected; see `--redline` |
| `REDline could not read this clip:` | REDline rejected the file. Its own last lines of output follow |
| `frame N is out of range; this clip has frames 0 to M` | |
| `timecode … is not in this clip (it runs from … to …)` | |
| `this clip has no per-frame timecode table; use --frame instead` | REDline returned no usable per-frame table |
| `… already exists (use --force to overwrite)` | |
| `-o names a single .dng file but several frames were requested; give a folder instead` | |
| `--desqueeze takes a squeeze factor from 1 to 4 …` | The value is not a number in that range, `auto` or `none` |
| `REDline did not produce frame N.` | REDline failed during decoding. Its last lines of output follow |
| `decoded frame is not an uncompressed 16-bit RGB TIFF (unexpected REDline output)` | A REDline version that writes a different TIFF layout; please report it |
| `frame is too large for a DNG file (over 4 GB)` | |
| `failed while writing … (disk full?)` | |

## Recipes

Every tenth frame of the first second of a 60 fps clip:

```bash
r3d2dng clip.R3D -f 0,10,20,30,40,50 -o stills
```

The frame at a timecode noted in an editor, as a named file:

```bash
r3d2dng clip.R3D --tc 01:02:03:04 -o ~/Pictures/hero.dng
```

Frame 100 of every clip in a folder:

```bash
for clip in *.R3D; do r3d2dng "$clip" -f 100 -o stills; done
```

A daylight-balanced, lower-ISO development of a clip shot at 3000 K and ISO 6400:

```bash
r3d2dng clip.R3D -f 100 --kelvin 5600 --iso 800
```

A still from a 1.33× anamorphic lens:

```bash
r3d2dng clip.R3D -f 100 --desqueeze 1.33
```

Frame count of a clip, for a script (needs `jq`):

```bash
r3d2dng clip.R3D --info --json | jq .frames
```
