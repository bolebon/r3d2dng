# How it works

This document follows one frame from the R3D clip to the finished DNG and explains each decision
along the way. Function names refer to [`r3d2dng.cpp`](../r3d2dng.cpp).

- [Overview](#overview)
- [Why REDline](#why-redline)
- [Step 1: reading the clip's metadata](#step-1-reading-the-clips-metadata)
- [Step 2: decoding a frame](#step-2-decoding-a-frame)
- [Step 3: from Log3G10 to linear](#step-3-from-log3g10-to-linear)
- [Step 4: scaling to 16 bits](#step-4-scaling-to-16-bits)
- [Step 5: colour](#step-5-colour)
- [Step 6: compression](#step-6-compression)
- [Step 7: writing the file](#step-7-writing-the-file)
- [Anamorphic desqueeze](#anamorphic-desqueeze)
- [Previews](#previews)
- [Why not a Bayer DNG](#why-not-a-bayer-dng)

## Overview

```
                    ┌──────────────────────────── r3d2dng ────────────────────────────┐
clip.R3D ─► REDline │ read TIFF ─► Log3G10 → linear ─► scale to 16 bit ─► lossless    │ ─► frame.dng
            (TIFF)  │                    │                                  JPEG tiles │
                    │                    └─► tone curve + sRGB ─► embedded preview     │
                    └──────────────────────────────────────────────────────────────────┘
```

Everything `r3d2dng` adds on top of REDline is a reversible change of encoding. No filtering,
sharpening, noise reduction or colour adjustment happens in this program. The one exception is
[anamorphic desqueeze](#anamorphic-desqueeze), which resamples the image when you ask for it.

## Why REDline

R3D is a proprietary format. The only supported way to decode it is RED's R3D SDK, which RED also
ships as a ready-made command-line program, `REDline`, inside REDCINE-X PRO. Using REDline means:

- no SDK licence step and nothing to link against;
- every camera and codec REDCINE-X supports works, including Nikon's R3D NE;
- the image science is RED's own, the same as in REDCINE-X PRO.

`r3d2dng` starts REDline as a child process (`runProcess`, using `posix_spawnp`, with no shell
involved so file names need no quoting) and reads what it writes.

REDline is found in this order: the `--redline` option, the `$REDLINE` environment variable, the
default REDCINE-X PRO install path, then `REDline` on the `PATH`.

## Step 1: reading the clip's metadata

`loadClip` runs REDline twice:

| Call | Output | Used for |
| --- | --- | --- |
| `REDline --i clip --printMeta 1 --silent` | One `Key:<tab>Value` line per field | Resolution, frame count, frame rate, ISO, Kelvin, tint, camera, lens, shutter, date |
| `REDline --i clip --printMeta 5 --silent` | CSV, one row per frame | Each frame's timecode, aperture, focal length and focus distance |

Some keys appear more than once in the first listing (for example `Aperture` and `Lens`); the first
non-empty value is kept. If the per-frame table does not have exactly one row per frame it is
ignored, and timecode selection is then unavailable.

REDline exits with status 1 after printing metadata even when it succeeded, so success is judged
by whether the expected fields were found, not by the exit status.

## Step 2: decoding a frame

`decodeFrame` asks REDline for one frame as a 16-bit TIFF in a temporary folder:

| REDline option | Why |
| --- | --- |
| `--format 1` | TIFF output, 16 bits per channel, uncompressed |
| `--start N --end N` | Exactly one frame |
| `--res 1` | Full resolution with the full-quality debayer (previews use 2, 4 or 8) |
| `--primaryDev` | "Primary development only": stop after demosaic and white balance, before any grading or output transform |
| `--colorSciVersion 3` | RED's current colour pipeline (IPP2) |
| `--colorSpace 25` | REDWideGamutRGB, RED's camera-native wide gamut |
| `--gammaCurve 34` | Log3G10 (see below for why a log curve) |
| `--outputToneMap 3 --rollOff 0` | No tone map, no highlight roll-off |
| `--NR 0 --OLPF 0 --flashingPixels 0` | No noise reduction, no sharpening, no pixel repair |
| `--cnr 0 --deb 0` | No chroma noise reduction. REDline applies it unless told otherwise; `--chroma-nr` leaves it on |
| `--iso`, `--kelvin`, `--tint` | Always passed explicitly: the clip's as-shot values unless overridden on the command line |

### Why Log3G10 and not linear

REDline can write linear data directly, but a 16-bit integer TIFF cannot hold it: scene-linear
values above 1.0 would be clipped, and highlights reach more than 20 in the clips tested. Log3G10
maps linear values from about −0.01 up to 184 into the 0–1 range, so nothing is clipped. At
16 bits its steps are finer than the camera's own quantisation everywhere, so undoing the curve
afterwards loses nothing that was in the recording.

### Why ISO and white balance are passed explicitly

REDline has a `--useMeta` option that applies the clip's own settings, but with it REDline ignores
`--res` and always decodes at full resolution, which makes it useless for fast previews. Passing
the as-shot ISO, Kelvin and tint read in step 1 gives pixel-identical output (checked by comparing
both decodes of the same frame) and works at every resolution. If the metadata does not contain
usable values, `r3d2dng` falls back to `--useMeta`.

## Step 3: from Log3G10 to linear

`log3g10ToLinear` is RED's published inverse of the Log3G10 curve:

```
a = 0.224282    b = 155.975327    c = 0.01

linear = (10^(code / a) − 1) / b − c        for code ≥ 0
```

where `code` is the TIFF value divided by 65535. The result is scene-linear: an 18% grey card
exposed normally is 0.18. Because the input is a 16-bit integer, the function is evaluated once
for each of the 65,536 possible values and stored in a table (`log3g10Table`).

Values that come out below zero are set to zero. In practice REDline's output does not go below
black, so the DNG's black level is 0.

## Step 4: scaling to 16 bits

The linear values have to be stored as integers again. `writeDng`:

1. finds the largest linear value in the frame, across all three channels, and calls it `white`;
2. stores every sample as `round(linear / white × 65535)`;
3. writes `WhiteLevel = 65535` and `BaselineExposure = log2(white)`.

### Why the frame's own maximum

A DNG's white level should sit at the point where the sensor clips. In RED's pipeline that point
moves with ISO (ISO is a gain applied to the linear data) and differs between cameras, and REDline
does not report it. Using the frame's own maximum needs no per-camera table and always uses the
full 16-bit range:

- if the frame has clipped highlights, its maximum *is* the clip level;
- if it has none, the white level is simply the brightest pixel, which is harmless.

### Why BaselineExposure

A raw converter normalises the data so that the white level is 1.0. Without correction, a frame
scaled by `1 / white` would look `white` times too dark. `BaselineExposure` tells the converter how
many stops to add back, so that scene-linear 0.18 is again treated as 0.18. Because each frame
records its own scale, two frames of the same clip render at the same brightness even if their
white levels differ.

This is also why ISO never changes the stored image: a different ISO multiplies every linear value
and `white` by the same factor, the stored integers stay the same, and only `BaselineExposure`
moves.

### Is 16 bits enough

Yes. The source is at most a 16-bit recording (12-bit for the Nikon ZR), linear, with a clip
point; 65,536 linear steps up to that clip point are finer than the original steps.

## Step 5: colour

The data is white-balanced REDWideGamutRGB with a D65 white point. Three tags tell a raw converter
how to interpret it:

| Tag | Value | Meaning |
| --- | --- | --- |
| `AsShotNeutral` | 1, 1, 1 | A neutral object has equal R, G and B: the data is already white balanced |
| `CalibrationIlluminant1` | 21 (D65) | The matrices below describe the camera under D65 |
| `ColorMatrix1` | inverse of RWG→XYZ | XYZ to camera space, as DNG defines it |
| `ForwardMatrix1` | Bradford(D65→D50) × RWG→XYZ | White-balanced camera space to XYZ D50 |

The REDWideGamutRGB to XYZ matrix is the one RED publishes:

```
 0.735275   0.068609   0.146571
 0.286694   0.842979  −0.129673
−0.079681  −0.347343   1.516082
```

`ColorMatrix1` and `ForwardMatrix1` are computed from it at run time (`inverse`,
`bradfordD65toD50`), so there are no hand-copied derived numbers in the source. The rows of
`ForwardMatrix1` sum to the D50 white point, as the DNG specification requires.

A consequence of storing white-balanced data: the converter sees a camera whose as-shot white is
D65, so its temperature slider starts near 6500 K whatever Kelvin the clip was shot or developed
at.

## Step 6: compression

DNG stores raw data with lossless JPEG (ITU T.81 process 14), not with the lossy JPEG used for
photographs. `encodeLosslessJpegTile` implements it:

- The image is cut into 512 × 512 tiles. Each tile is an independent JPEG stream, so tiles are
  compressed in parallel on all CPU cores.
- Each sample is predicted from its left neighbour (predictor 1). The first column is predicted
  from the row above, and the very first sample from the mid value 32768.
- The difference between sample and prediction is coded as a size category (0 to 16) with a
  Huffman code, followed by that many extra bits.
- Each tile gets its own optimal Huffman table per colour channel, built from the tile's actual
  statistics (`buildHuffTable`, the same procedure libjpeg uses).
- Tiles at the right and bottom edges are filled out to 512 × 512 by repeating the last column and
  row, because TIFF tiles are always stored at full size.

Typical result on a noisy 6K frame: about 80 MB instead of 125 MB.

## Step 7: writing the file

A DNG is a TIFF file with extra tags. The file is assembled in memory by the small `Ifd` class and
written in one pass:

```
header ─ IFD0 (preview + camera and colour tags) ─ Exif IFD ─ raw IFD ─ preview pixels ─ tiles
```

All offsets must be known before the directories can be written, so they are built twice: once to
measure them, once with the real offsets. The file is written under a temporary `.part` name and
renamed when complete, so an interrupted export never leaves a truncated DNG behind.

The complete list of tags is in [DNG_FORMAT.md](DNG_FORMAT.md).

## Anamorphic desqueeze

An anamorphic lens compresses the picture horizontally by its squeeze factor, so the recorded
pixels are not square: each one covers `F` times more of the scene horizontally than vertically.
Desqueezing stretches the image back by `F`.

REDline is not asked to do this: its own fit options cover only a few factors (2, 1.3 and 1.25).
The frame is decoded as shot, and the stretch happens in `r3d2dng`, between step 4 and step 6, in
one of two ways.

**Resample (the default).** `stretchRawX` produces a new image `round(width × F)` pixels wide.
Each output pixel is computed from four neighbouring input pixels on the same row with a
Catmull-Rom cubic, which is sharp without the ringing of longer filters:

```
position = (x + 0.5) / F − 0.5              (in input pixels; i = floor, t = fraction)

w₋₁ = −0.5t³ + t² − 0.5t        w₀ = 1.5t³ − 2.5t² + 1
w₁  = −1.5t³ + 2t² + 0.5t       w₂ = 0.5t³ − 0.5t²

output = w₋₁·in[i−1] + w₀·in[i] + w₁·in[i+1] + w₂·in[i+2]      (clamped to 0…65535)
```

It runs on the scaled 16-bit linear data, so it interpolates amounts of light, which is the
physically meaningful thing to average. Rows are never mixed, so vertical detail is untouched. The
white level and `BaselineExposure` are measured before the stretch and are the same as for the
unstretched frame.

**Tag only.** The pixels are stored as shot and the DNG's `DefaultScale` tag is set to `F, 1`.
`DefaultScale` exists in DNG for sensors with non-square pixels: it tells the raw converter to
scale the image on output. Nothing is interpolated by this program and the file is no larger, but
the result depends on the program reading it. The macOS RAW engine ignores the tag.

Resampling is the default because a still that silently shows up squeezed in some programs is the
worse failure.

In both modes the embedded preview and `--preview` images are stretched (`stretchX`, linear
interpolation on the 8-bit display image), so file browsers and the app show true proportions.

## Previews

Two things need a picture a screen can show: the preview embedded in each DNG, and the app's
viewer (`--preview`). Both use `renderDisplay`:

1. average blocks of pixels down to the target size (embedded preview only);
2. convert REDWideGamutRGB to sRGB primaries with a 3 × 3 matrix;
3. apply a filmic tone curve, so highlights roll off instead of clipping:
   `x' = 0.8·x`, then `y = x'(2.51x' + 0.03) / (x'(2.43x' + 0.59) + 0.14)`;
4. apply the sRGB transfer curve and round to 8 bits.

The tone curve is applied to each channel separately, which shifts the hue of very bright,
saturated colours (bright blue drifts towards cyan). That is acceptable for a preview and does not
affect the raw data.

REDline's own display transform is not used for previews because, for the clips tested, REDline
skipped it and returned Log3G10 images whatever output settings were requested.

`--preview` decodes at reduced resolution (`--res 2`, `4` or `8`), which REDline does much faster
than a full decode. When ISO, Kelvin and tint are all given on the command line, `r3d2dng` skips
step 1 entirely, saving two REDline launches; that is what the app does while you scrub.

## Why not a Bayer DNG

A classic raw file stores the sensor's colour-filter mosaic and leaves demosaicing to the raw
converter. That is not possible here: neither REDline nor the public R3D SDK gives access to the
mosaic. They only return demosaiced RGB.

Building a fake mosaic by throwing away two of every three values would let the converter
demosaic again, but it would discard real data and then interpolate it back, which is strictly
worse than keeping RED's result.

A "Linear Raw" DNG is the honest container for what is available: demosaiced, scene-linear,
camera-native data with no rendering applied. It is the same kind of file Adobe's DNG Converter
writes when asked for a linear DNG.
