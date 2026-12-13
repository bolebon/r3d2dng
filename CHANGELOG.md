# Changelog

## 1.2

- Anamorphic desqueeze: `--desqueeze F` stretches the still horizontally by the lens's squeeze
  factor (1.25, 1.3, 1.33, 1.5, 1.6, 1.65, 1.8, 2, or any value from 1 to 4), or `auto` to use
  the factor recorded in the clip.
- `--desqueeze-mode tag` stores the pixels as shot and records the stretch in the DNG's
  `DefaultScale` tag instead of resampling.
- The app has a **Desqueeze** menu with the standard factors; the preview and the export follow it.
- `--info` shows a clip's recorded squeeze factor, and `--info --json` has a `pixelAspect` key.

## 1.1

- New Mac app, **R3D to DNG**: open or drop a clip, scrub to a frame, adjust white balance, tint
  and ISO, export.
- `--preview FILE` and `--preview-res`: write a quick display-ready TIFF of a frame instead of a
  DNG.
- `--info --json`: clip details and every frame's timecode in machine-readable form.
- ISO and white balance are now always passed to REDline explicitly, using the clip's recorded
  values by default. The output is identical to before; it allows reduced-resolution decodes.

## 1.0

- Export any frame of an R3D clip as a 16-bit Linear Raw DNG, selected by frame number, list,
  range or timecode.
- Lossless JPEG compression in 512 × 512 tiles, or `--uncompressed`.
- Colour matrices for REDWideGamutRGB, per-frame white level with `BaselineExposure`, embedded
  preview, camera, lens and exposure metadata.
- `--kelvin`, `--tint`, `--iso` to develop with settings other than the clip's.
- REDline's chroma noise reduction is switched off by default; `--chroma-nr` leaves it on.
- `--info` prints a summary of the clip.
