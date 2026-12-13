# The DNG files

This document describes exactly what `r3d2dng` writes. It is meant for anyone who needs to check
the files against the DNG specification, read them with their own code, or work out why a
particular program treats them the way it does.

## File structure

The file is a little-endian classic TIFF (not BigTIFF), so it is limited to 4 GB.

| Order | Block | Contents |
| --- | --- | --- |
| 1 | Header | `II`, 42, offset 8 |
| 2 | IFD0 | The preview image, plus all camera-wide DNG tags |
| 3 | Exif IFD | Exposure details |
| 4 | Raw IFD | The full-resolution image; reached through IFD0's `SubIFDs` tag |
| 5 | Preview pixels | One uncompressed strip |
| 6 | Raw pixels | Lossless-JPEG tiles, or one uncompressed strip |

Putting the preview in IFD0 and the raw image in a SubIFD is the layout the DNG specification
recommends and the one most cameras and Adobe's converter use.

Inside each IFD, entries are sorted by tag number, and values longer than four bytes follow the
directory, padded to even offsets.

## IFD0: preview and camera description

| Tag | Name | Type | Value |
| --- | --- | --- | --- |
| 254 | NewSubFileType | LONG | 1 (reduced-resolution image) |
| 256, 257 | ImageWidth, ImageLength | LONG | Preview size; the long edge is about 1024 pixels. Always shown desqueezed when `--desqueeze` is used |
| 258 | BitsPerSample | SHORT × 3 | 8, 8, 8 |
| 259 | Compression | SHORT | 1 (none) |
| 262 | PhotometricInterpretation | SHORT | 2 (RGB) |
| 270 | ImageDescription | ASCII | For example `A001_C002.R3D frame 100, TC 00:00:21:08, ISO 800, WB 5600K`. With desqueeze, `, anamorphic 2x desqueezed` or `, anamorphic 2x (not desqueezed)` is added |
| 271 | Make | ASCII | `NIKON` if the camera model starts with "NIKON", otherwise `RED` |
| 272 | Model | ASCII | The clip's camera model, for example `NIKON ZR` |
| 273, 278, 279 | StripOffsets, RowsPerStrip, StripByteCounts | LONG | One strip holding the whole preview |
| 274 | Orientation | SHORT | 1 |
| 277 | SamplesPerPixel | SHORT | 3 |
| 284 | PlanarConfiguration | SHORT | 1 (interleaved) |
| 305 | Software | ASCII | `r3d2dng <version>` |
| 306 | DateTime | ASCII | Capture time of this frame (see below) |
| 330 | SubIFDs | LONG | Offset of the raw IFD |
| 34665 | ExifIFD | LONG | Offset of the Exif IFD |
| 50706 | DNGVersion | BYTE × 4 | 1.4.0.0 |
| 50707 | DNGBackwardVersion | BYTE × 4 | 1.1.0.0 |
| 50708 | UniqueCameraModel | ASCII | `<Model> R3D (REDWideGamutRGB)` |
| 50721 | ColorMatrix1 | SRATIONAL × 9 | XYZ → REDWideGamutRGB |
| 50728 | AsShotNeutral | RATIONAL × 3 | 1, 1, 1 |
| 50730 | BaselineExposure | SRATIONAL | log2 of the frame's white point in scene-linear units |
| 50731 | BaselineNoise | RATIONAL | 1 |
| 50732 | BaselineSharpness | RATIONAL | 1 |
| 50735 | CameraSerialNumber | ASCII | The clip's camera PIN, if present |
| 50778 | CalibrationIlluminant1 | SHORT | 21 (D65) |
| 50827 | OriginalRawFileName | ASCII | The clip's file name |
| 50936 | ProfileName | ASCII | `REDWideGamutRGB` |
| 50964 | ForwardMatrix1 | SRATIONAL × 9 | White-balanced REDWideGamutRGB → XYZ D50 |
| 51044 | FrameRate | SRATIONAL | The clip's frame rate; NTSC rates are written exactly, for example 60000/1001 |

Tags that depend on clip metadata (306, 50735, 51044) are left out when the clip does not provide
the value.

### Matrix values

Rational matrix entries are written with a denominator of 1,000,000.

`ColorMatrix1`:

```
 1.412807  −0.177522  −0.151770
−0.486203   1.290696   0.157400
−0.037139   0.286376   0.687680
```

`ForwardMatrix1` (rows sum to the D50 white point 0.9642, 1.0000, 0.8249):

```
 0.781057   0.108657   0.074486
 0.307078   0.842918  −0.149996
−0.062376  −0.249019   1.136295
```

### Why UniqueCameraModel is not the camera's name

Raw converters use `UniqueCameraModel` to look up their own camera profiles. A profile for, say, a
Nikon ZR is built for that camera's native sensor colour, as found in its stills. The data in
these files is REDWideGamutRGB, so applying such a profile would give wrong colour. The distinct
name makes converters fall back to the matrices embedded in the file, which are correct. `Make`
and `Model` still carry the real camera name for sorting and searching.

## Exif IFD

| Tag | Name | Type | Value |
| --- | --- | --- | --- |
| 33434 | ExposureTime | RATIONAL | From the clip's shutter speed, for example 1/125 |
| 33437 | FNumber | RATIONAL | Aperture of this frame |
| 34855 | ISOSpeedRatings | SHORT | ISO used for the development, capped at 65535 |
| 36864 | ExifVersion | UNDEFINED | `0231` |
| 36867 | DateTimeOriginal | ASCII | Capture time of this frame |
| 37382 | SubjectDistance | RATIONAL | Focus distance of this frame, in metres |
| 37386 | FocalLength | RATIONAL | Focal length of this frame, in millimetres |
| 37521 | SubSecTimeOriginal | ASCII | Milliseconds part of the capture time |
| 42035 | LensMake | ASCII | From the clip |
| 42036 | LensModel | ASCII | From the clip |
| 42037 | LensSerialNumber | ASCII | From the clip |

Every entry except `ExifVersion` is written only when the clip provides the value.

Aperture, focal length and focus distance come from REDline's per-frame table when it is
available, so they follow changes during the take. Otherwise the clip-wide values are used.

### Capture time of a frame

The clip records the date and time recording started. The time of frame *N* is that start time
plus *N* ÷ frame rate, so consecutive frames get distinct, correctly ordered timestamps. The whole
seconds go into `DateTime` and `DateTimeOriginal`, the remainder into `SubSecTimeOriginal`. No
time zone is recorded.

## Raw IFD: the image

| Tag | Name | Type | Value |
| --- | --- | --- | --- |
| 254 | NewSubFileType | LONG | 0 (main image) |
| 256, 257 | ImageWidth, ImageLength | LONG | Full clip resolution. With `--desqueeze F` in resample mode the width is `round(width × F)` |
| 258 | BitsPerSample | SHORT × 3 | 16, 16, 16 |
| 259 | Compression | SHORT | 7 (lossless JPEG), or 1 with `--uncompressed` |
| 262 | PhotometricInterpretation | SHORT | 34892 (LinearRaw) |
| 277 | SamplesPerPixel | SHORT | 3 |
| 284 | PlanarConfiguration | SHORT | 1 (interleaved) |
| 322, 323 | TileWidth, TileLength | LONG | 512, 512 (compressed files) |
| 324, 325 | TileOffsets, TileByteCounts | LONG × *n* | One per tile, in row order (compressed files) |
| 273, 278, 279 | StripOffsets, RowsPerStrip, StripByteCounts | LONG | One strip holding the whole image (uncompressed files) |
| 50714 | BlackLevel | LONG × 3 | 0, 0, 0 |
| 50717 | WhiteLevel | LONG × 3 | 65535, 65535, 65535 |
| 50718 | DefaultScale | RATIONAL × 2 | 1, 1. With `--desqueeze F --desqueeze-mode tag`: F, 1 (horizontal, vertical; denominator 10000) |
| 50719 | DefaultCropOrigin | LONG × 2 | 0, 0 |
| 50720 | DefaultCropSize | LONG × 2 | Full width and height |
| 50829 | ActiveArea | LONG × 4 | 0, 0, height, width |

The image is not cropped: every pixel REDline returns is stored and shown.

### Anamorphic footage

| | Resample mode (default) | Tag mode |
| --- | --- | --- |
| Stored width | `round(width × F)` | As shot |
| Pixel data | Stretched horizontally with a Catmull-Rom cubic | As shot |
| DefaultScale | 1, 1 | F, 1 |
| DefaultCropSize, ActiveArea | The stored (stretched) size | The stored (as-shot) size |

`DefaultCropSize` is given in stored pixels, before `DefaultScale` is applied, as the DNG
specification defines it.

## The pixel data

Samples are 16-bit unsigned integers, three per pixel in R, G, B order, in REDWideGamutRGB
primaries, proportional to scene-linear light:

```
scene_linear = sample / 65535 × 2^BaselineExposure
```

With that scale, a normally exposed 18% grey card is 0.18.

### Lossless JPEG tiles

Each tile is a complete JPEG stream:

| Segment | Contents |
| --- | --- |
| SOI | `FF D8` |
| SOF3 | Lossless Huffman frame: precision 16, 512 × 512, 3 components with ids 0, 1, 2, no subsampling |
| DHT × 3 | One Huffman table per component (table ids 0, 1, 2) |
| SOS | 3 components, component *i* uses table *i*; predictor 1; no point transform |
| Entropy-coded data | With `FF` bytes followed by a stuffed `00`; final byte padded with 1 bits |
| EOI | `FF D9` |

Notes for decoder writers:

- Differences are taken modulo 65536. A difference of 32768 is coded as size category 16 with no
  extra bits, as the JPEG standard specifies.
- No restart markers are used.
- Edge tiles are a full 512 × 512; the area beyond the image repeats the last column and row and
  should be discarded.
- The Huffman tables are built with a reserved code point, so no symbol is assigned the code that
  consists only of 1 bits.

## Compatibility notes

- **macOS** (Preview, Quick Look, Photos' RAW engine, `sips`): reads and renders both the
  compressed and the uncompressed files. Tested.
- **ffmpeg**: reads the uncompressed files. It refuses the compressed ones with "DNG
  JPG-compressed tiled non-bayer-encoded images is not implemented", which is a limitation of
  ffmpeg, not a fault in the files. Its stand-alone lossless-JPEG decoder decodes the individual
  tiles correctly, which is how [`tools/verify_dng.py`](../tools/verify_dng.py) checks them.
- **`DefaultScale`** (tag-mode desqueeze): ignored by the macOS RAW engine, which shows the pixels
  as stored. Tested. Not tested elsewhere.
- **Adobe and other raw converters**: not tested. The structure matches the linear DNGs written by
  Adobe's DNG Converter (LinearRaw, three 16-bit samples, lossless-JPEG tiles, preview in IFD0).
  If a program has trouble with the compressed files, try `--uncompressed`.
