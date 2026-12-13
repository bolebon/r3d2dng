# Development notes

For anyone changing the code. It covers how to build and check the project, the REDline behaviours
the code depends on, and where the known gaps are.

- [Building](#building)
- [Map of the source](#map-of-the-source)
- [Checking a change](#checking-a-change)
- [REDline behaviours worth knowing](#redline-behaviours-worth-knowing)
- [Design decisions](#design-decisions)
- [Known gaps and ideas](#known-gaps-and-ideas)

## Building

| Command | Result |
| --- | --- |
| `make` | `r3d2dng`, built with `clang++ -std=c++17 -O2 -Wall -Wextra`. It should compile without warnings |
| `./build_app.sh` or `make app` | `R3D to DNG.app`, including a fresh `r3d2dng` |
| `make clean` | Removes both |

There are no dependencies to install. The tool uses only the C++ standard library and POSIX; the
app uses only SwiftUI and AppKit.

## Map of the source

[`r3d2dng.cpp`](../r3d2dng.cpp) is one file, in this order:

| Section | Contents |
| --- | --- |
| Small utilities | `die`, string helpers, `parallelFor` (a simple thread pool over an index range), `runProcess` (start a program, capture its output), temporary-folder cleanup |
| Colour | 3 × 3 matrix helpers, the REDWideGamutRGB matrix, Bradford adaptation, `log3g10ToLinear` |
| Clip metadata | `Clip`, `loadClip` (parses REDline's two metadata listings), `printInfo` |
| TIFF reader | `readTiff16`: just enough TIFF to read REDline's 16-bit RGB output, either byte order, strips of any size |
| Lossless JPEG | `buildHuffTable`, `BitWriter`, `encodeLosslessJpegTile` |
| TIFF / DNG writer | `Ifd`: collects tags, sorts them, serialises a directory at a given file offset |
| Frame export | `Options`, `decodeFrame` (the REDline command line), `renderDisplay` (previews), `stretchRawX` and `stretchX` (desqueeze), `writeDng`, `writePreview` |
| Command line | `printInfoJson`, `usage`, frame-list and timecode parsing, `main` |

[`app/R3DtoDNG.swift`](../app/R3DtoDNG.swift) is described in [APP.md](APP.md#how-it-is-built).

## Checking a change

There is no automated test suite, because every meaningful test needs REDCINE-X PRO and a real
clip. These are the checks used so far; run the ones that match what you touched.

### The compression is lossless

```bash
./r3d2dng clip.R3D -f 100 -o /tmp/c.dng --force
```

```bash
./r3d2dng clip.R3D -f 100 -o /tmp/u.dng --force --uncompressed
```

```bash
python3 tools/verify_dng.py /tmp/c.dng /tmp/u.dng
```

[`tools/verify_dng.py`](../tools/verify_dng.py) decodes every tile of the compressed file with
ffmpeg's lossless-JPEG decoder, which shares no code with this project, and compares it with the
uncompressed file sample by sample. It needs `ffmpeg` on the `PATH`.

### The file is a valid DNG that macOS reads

```bash
sips -g pixelWidth -g pixelHeight -g bitsPerSample -g description /tmp/c.dng
```

```bash
sips -s format jpeg /tmp/c.dng --out /tmp/c.jpg
```

The first command reads the tags through ImageIO; the second renders the raw data with the macOS
RAW engine. The render of the compressed and the uncompressed file should be identical.

### The pixel values are right

The stored value of a pixel should be `round(L / white × 65535)`, where `L` is the Log3G10 inverse
of the value in REDline's TIFF and `white = 2^BaselineExposure`. To check it independently, decode
the same frame with REDline yourself using the options in
[HOW_IT_WORKS.md](HOW_IT_WORKS.md#step-2-decoding-a-frame), apply the formula in another language,
and compare with an `--uncompressed` export, whose pixel data is one plain strip.

### A change did not alter the output

Export the same frame before and after the change with `--uncompressed` and compare the files.
They should be byte-identical unless the change was meant to alter the data. (The compressed files
are deterministic as well.)

### Desqueeze

Export one frame uncompressed without `--desqueeze` and again with it. The stretched file should
be `round(width × F)` wide, and each of its samples should equal the Catmull-Rom formula in
[HOW_IT_WORKS.md](HOW_IT_WORKS.md#anamorphic-desqueeze) applied to the first file's row, to within
1 (the tool computes it in single precision). `tools/verify_dng.py` works on desqueezed files as
well. With `--desqueeze-mode tag` the pixel data should be byte-identical to the export without
desqueeze.

### Error handling

Worth trying by hand after touching `main`: a frame beyond the end, a timecode outside the clip, an
existing output without `--force`, a `.dng` output name with several frames, a path that does not
exist, a file that is not an R3D clip. Each should print one clear line and exit with status 1,
leaving no temporary folder behind.

## REDline behaviours worth knowing

Found by experiment with REDline build 65.2.1 (R3D SDK 9.2.1) on Nikon R3D NE clips. They may
differ in other versions; `REDline --help` lists the options.

| Behaviour | Consequence in the code |
| --- | --- |
| `--printMeta` exits with status 1 even on success; decoding exits 0 | Metadata calls are judged by their output, not their status |
| Output files are named `<name>.<frame, 6 digits>.tif` | `decodeFrame` uses an empty temporary folder and takes whichever TIFF appears |
| Chroma noise reduction is on unless `--cnr 0` is passed. `--deb 0` gives the same output; both are passed | The default would otherwise filter the "raw" data |
| `--useMeta` forces a full-resolution decode and ignores `--res` | As-shot ISO, Kelvin and tint are read from the metadata and passed explicitly |
| Without `--useMeta` and without explicit values, REDline develops at its own defaults (ISO 320, 5600 K), not the clip's | Same |
| ISO scales the linear output proportionally | The clip point in linear units depends on ISO, so the white level is measured per frame |
| After white balance, all channels are clamped to one common clip level | Blown highlights are neutral; one white level serves all three channels |
| No values below black are produced | `BlackLevel` is 0 and negative values need no handling |
| The display transform (output colour space, gamma, tone map options) had no effect on these clips: output stayed Log3G10 | Previews are tone-mapped by `renderDisplay` instead |
| REDline is an Intel binary | Needs Rosetta on Apple silicon; each launch costs about 0.25 s, which is why previews avoid extra launches |

## Design decisions

**One C++ file, no libraries.** The TIFF subset, the lossless JPEG encoder and the DNG writer
together are a few hundred lines. Writing them avoided a dependency on libtiff, libjpeg or the DNG
SDK, and the build is a single compiler command.

**REDline as a subprocess, not the R3D SDK.** No SDK download, licence step or linking; the cost is
a process launch per frame and an intermediate TIFF on disk.

**The app shells out to the tool.** There is one implementation of everything, the tool is usable
alone, and anything the app can do can be reproduced on the command line when debugging.

**Per-frame white level.** Discussed in
[HOW_IT_WORKS.md](HOW_IT_WORKS.md#step-4-scaling-to-16-bits). The alternative, a fixed scale per
camera and ISO, needs a table of clip points that REDline does not provide.

## Known gaps and ideas

- **Other cameras.** Only Nikon ZR clips have been tested. RED-camera clips, HDRx and
  multi-segment clips are untested.
- **Other raw converters.** Only the macOS RAW engine has been tested.
- **Anamorphic clips.** Desqueeze has been tested by stretching spherical footage. `--desqueeze
  auto` relies on REDline's `Pixel Aspect Ratio` metadata field and has not been run on a clip
  where that field is not 1.
- **Desqueeze by reducing height.** Stretching the width keeps every recorded row but makes large
  files. Squashing the height by 1/F instead would give smaller stills; it is not offered.
- **Frame-range check in fast previews.** `--preview` with explicit ISO, Kelvin and tint skips
  metadata and therefore cannot reject a frame number beyond the end of the clip.
- **Speed.** Most of the export time is REDline's decode. Exporting many frames launches REDline
  once per frame; decoding a range in one launch would be faster.
- **Time zone.** Capture times are written without a time zone (`OffsetTimeOriginal` is not set).
- **A second illuminant.** The profile has a single D65 matrix. That is exact for this data,
  because it is already white balanced, but converters that expect dual-illuminant profiles show a
  fixed temperature scale.
- **Distribution.** The app is not notarised, and there is no installer or prebuilt download.
- **Tests.** A small synthetic TIFF fed through the DNG writer would allow testing everything
  after the REDline step without a clip.
