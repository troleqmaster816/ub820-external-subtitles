# libpgs

Blu-ray Presentation Graphics (`.sup`) parser, RLE decoder and composition
engine for external PGS subtitles. Helper links `pgs.c` into both subtitle
payloads (`engine` and `dvd_engine` in `features/subtitles/module.json`).
They share `features/subtitles/engines/pgs_mode.h`. This directory is a
library and has no `module.json`.

Original C99 (`pgs.h`, `pgs.c`). FFmpeg and libbluray were not used as code.
The library calls no libc function, allocates nothing and does no I/O. The
only external symbols a compiler may emit are `memcpy`, `memset` and
`memmove`; `tests/run_tests.py` checks this on a payload-style ARM link.
The Helper links `pgs.c` as a source of its own; only tests (and standalone
programs outside the Helper) `#include "lib/pgs/pgs.c"` into one file, then
with `#define PGS_API static` first and `-Wno-unused-function` unless the file
uses every API function (the engine payload keeps `PGS_API` empty).

## API

| Part | Use |
|---|---|
| `pgs_reader` | `pgs_reader_next()` takes any byte chunks and returns whole segments (`struct pgs_segment`). It skips bytes that cannot start a header (`"PG"` + a known type) and counts them in `resync_bytes`. Holds one 64 KB segment buffer. |
| `pgs_scanner` | Header-only index pass. `pgs_scan_want()` says how many bytes to read and from which offset, and `pgs_scan_feed()` takes them. It reads 13-byte headers and at most 64 bytes of each PCS, and skips everything else (0.3% of a synthetic 60 MB file). Each display set gives one 24-byte `struct pgs_index_entry`: offset, length, PTS, composition number, state, flags (complete, entry point, palette-only, forced, empty). |
| `pgs_index_find()` | Finds the last display set with PTS ≤ t and the entry point to start from. After a seek: `pgs_decoder_reset()`, then feed the sets from that start up to the found set. |
| `pgs_decoder` | `pgs_decoder_segment()` returns `PGS_FRAME` at each END. `pgs_decoder_frame()` then gives the composed `struct pgs_frame`. |
| colour | `pgs_palette_to_argb32()` converts limited-range YCbCr to straight-alpha `0xAARRGGBB` (BT.709, or BT.601 from `pgs_matrix_for_size()` for heights up to 576). It stays within 1 of a floating-point reference. |

`struct pgs_frame`:

- `pixels`/`stride`: the LUT8 canvas, `width` × `height` (from the PCS, at
  most 1920×1080). Pixels outside drawn areas are `PGS_CLEAR_INDEX` (0xFF).
- `palette[256]`: the active YCbCrA palette. Entry 0xFF is always fully
  transparent, so the canvas background is transparent. A stream that gives
  0xFF a visible colour is counted in `stats.palette_ff_opaque`.
- `dirty[]` (up to 4): the canvas areas whose look may have changed, which
  is the union of the previous and the new object areas. If `size_changed` is
  set, the whole canvas is dirty and the old surface must be cleared.
- `pixels_changed` is 0 for a palette-only update (only the palette changed;
  `dirty` still lists the visible areas). `palette_changed`, `empty`,
  `forced`, `pts` (90 kHz, 32 bits as stored), `composition_state` and
  `composition_number` are also set.
- `objects[]` (≤ 2) and `windows[]` (≤ 2) describe what is shown. Each object
  has its id, its forced and cropped flags, its crop rectangle and the canvas
  area actually written.

The caller owns all memory. `pgs_decoder_init(d, canvas, size, stride, arena,
arena_size, options)` needs:

- a canvas of at least `stride × 1080` bytes, with `stride ≥ 1920`. The
  decoder writes only columns 0–1919, so a hardware LUT8 plane with a wider
  pitch can be the canvas.
- an object arena of at least 64 KB. 4 MB is recommended.

`struct pgs_decoder` is about 11 KB and `struct pgs_reader` about 64 KB.
`PGS_OPT_FORCED_ONLY` draws only objects flagged forced.

## Semantics

- **Epoch Start** clears all objects, palettes and windows. **Acquisition
  Point** and **Epoch Continue** refresh without clearing, and the index marks
  all three as entry points. **Normal** applies updates.
- PDS and ODS take effect when they arrive. Composition happens at END.
  Objects and palettes persist for the epoch. An object id that arrives again
  replaces the old object. More than 64 ids in one epoch reuse the least
  recently used slot that no composition needs.
- Outside a palette-only update, the first PDS for a palette id in a display
  set defines the whole palette: entries it leaves out are transparent. A
  palette-only update patches the listed entries.
- At each composition (other than a palette-only update) the previously
  drawn areas are cleared. Then up to two objects are drawn in PCS order.
  Each one is cropped, clipped to its window (or only to the canvas if the
  window id is undefined, counted in `windows_missing`) and clipped to the
  canvas. Object pixels are copied as indices, not blended.
- A palette-only update (`palette_update_flag` in a Normal PCS) changes only
  the palette id and entries. It does not redraw.
- Objects are stored RLE-encoded and decoded straight into the canvas.
  Before an object is used, its RLE is checked against its size.

## Limits and malformed input

Every size comes from the file and is checked before use. The decoder never
reads past a segment or writes outside the canvas, and every multi-byte field
is read byte by byte.

| Input | Handling |
|---|---|
| PCS canvas 0 or above 1920×1080; palette id ≥ 8; truncated PCS | The whole display set is skipped (`canvas_rejected`, `ds_skipped`). |
| More than 2 composition objects or windows | The first two are kept (`comp_objects_clamped`, `windows_clamped`). |
| Declared RLE length above 4 MB, width or height 0 or above 4096, data length < 4 | The object is rejected and an older object with the same id is dropped. |
| Fragments that add up to more than the declared length, or no last-in-sequence flag | The object is marked invalid and is not drawn. |
| Fewer bytes than declared, last fragment flagged | Accepted when the RLE holds every row (`objects_short_declared`); invalid otherwise. |
| RLE run past the row width, or a code cut off | The object is invalid. |
| Fewer rows than the height, or a short row | Accepted; the missing pixels are transparent (`rle_short`). |
| Rows after the height | Ignored (`rle_trailing`). |
| Arena full | Live objects are compacted. If that is not enough, objects the current PCS does not use are evicted, and as a last resort the new object is dropped (`objects_evicted`, `objects_dropped`). |
| Segment outside a display set; END without PCS; PCS without END | Counted (`ignored_segments`, `ds_incomplete`). The next PCS starts again. |
| A continuation fragment with another object version; a WDS with no windows | Ignored (`fragments_orphaned`; the epoch's windows stay). |
| "PG" + END type with a non-zero size | Not a header: END is always empty, so the reader and scanner skip on. |

## Tests

`tests/lib/pgs/pgs_test.c`, run by `tests/run_tests.py` as:

- `pgs_test`: alignment sanitizer, writes PNGs to `<run dir>/pgs-png`.
- `pgs_asan_test`: ASan + UBSan.
- `pgs_c99`: `-std=c99 -pedantic`.
- `pgs_freestanding`: ARM `-nostdlib -ffreestanding` link; undefined
  symbols must be a subset of the mem* functions.
- `pgs_arm`: the same test, static ARMv7 Thumb, under `qemu-arm -cpu
  cortex-a9`.

The fixtures come from a test-only encoder (`tests/lib/pgs/pgs_encoder.h`), with
canonical and long-form RLE and fragmentation at 64 KB. Each composed frame
is compared byte for byte with an independent per-pixel reference
compositor. ARGB checksums of every frame are kept as goldens. Each stream is
also decoded whole, byte by byte and in random chunks, and all three must
give identical frames.

The remaining cases are:

- hand-written RLE vectors and malformed cases
- every prefix of a small stream
- garbage between segments (resync)
- index, seek and acquisition-point equivalence
- arena compaction and eviction
- 4000 mutation-fuzz iterations (400 on ARM), with guard columns past the
  canvas width
- a 3000-display-set (60 MB) indexing and decoding run

Real-disc `.sup` files are kept outside the repository: `pgs_sample_test` and
`subtitle_pgs_test` decode them when `UB820_PGS_SAMPLES` names them.

## PGS playback with Helper

The browser lists `.sup` files alongside text subtitles. Helper uses PGS
for `.sup` and TEXT for `.srt` and `.txt`. Both support disc memory and
RELOAD. In apl_meda_bdplay, Helper hooks the native ESL session and settings
calls while its own presenter draws the subtitles.

The PGS decoder and the shared presenter have separate responsibilities.
See `features/subtitles/engines/pgs_mode.h` and `pgs_source.h`.

- The file is read through libufs (`UFS_Init`, `UFS_Open`, `UFS_Read`,
  `UFS_Close`, as the native SRT parser does), with a 64 KB cache per handle.
  After a backward or long jump with `UFS_Seek`, the reader checks for
  the indexed `PG` header. If the seek fails verification, the reader
  reopens the file and reads through to the requested position.
- The decode thread builds the index in 512 KB steps and fills two LUT8
  slots with the requested display set and the following one. A seek
  restarts decoding at the nearest epoch start or acquisition point.
- In apl_meda_bdplay the time source is the precise 45 kHz clock or the
  firmware's whole-second Draw. The subtitle time in 90 kHz ticks is
  `2 × ticks + 90 × D` before extrapolation (`ub_pgs_media_pts`). The
  controller owns the offset D in ms (`features/subtitles/model/sub_sync.h`).
  It takes updates from the Synchronization window, the player's own row
  through Set_Attr (0x1d2ac) and disc memory. Display depends on
  Set_DisplayMode (0x1d4e0) and the viewer's On/Off setting. See
  `hosts/bdplay/backend_hooks.json` for firmware 1.82 and 1.85.
- The presenter expands LUT8 to ARGB32 through the PGS source. The level
  scales the palette's RGB and leaves alpha unchanged. The presenter owns
  a 1920×1080 DAVEX layer-0 window over UCDD 0x333 (pitch 7680),
  created the way `esl_tst_PreDisplay` creates its 1498×408 one. Only the
  previous and new object areas are rewritten, then presented with
  `XdxUpdateWindow` + `XSync`. 720p and SD canvases are scaled
  nearest-neighbour. The whole buffer is cleared before the window and
  mapping are released.
- Timing measurements with Helper illustrate why the presenter works
  ahead. An update plus `XSync` took 25–40 ms, mapping added about 40 ms,
  and decoding took 0–3 ms. Starting at the PTS can cost 1–2 frames.
  The presenter opens the window when the binding becomes visible, maps
  about 1.5 s before content and unmaps after a 3 s gap.
  While the precise clock advances, the presenter can extrapolate up to
  250 ms past the latest sample's timestamp. A sample can take tens of ms
  to arrive, so a 60 ms limit can stop the estimate before a planned wake.
  The clock ignores timestamps already processed. The time value itself
  can legitimately repeat because it advances once per output frame
  (at 24p every other ~20 ms sample repeats the last value), so a repeat
  within 100 ms is not a stall. The media time kept is a lower bound: each
  sample's value minus its arrival time (the read happened at the latest
  then, and a stepped value is never ahead), the highest over the newest
  256 samples. It never runs ahead of the clock; the stamps themselves
  (the middle of a query of up to ~80 ms) would put the estimate ~15 ms
  ahead and every set half a frame from its vsync. A stall is no sample
  arriving for 120 ms.
- Without a vsync lock the presenter uses a moving average of the commit cost
  (compose, one `XdxUpdateWindow` per changed area, `XFlush`, `XSync`), so
  the sync completes at about the PTS.

  Mapping is followed by an invisible 1×1 update and sync, so the server's
  mapping work finishes before the next set (one measured delay was 68 ms).

  The presenter avoids early commits while paused, after 120 ms without
  a sample or on whole-second times. See `subtitle_pgs_test` for timing
  checks with simulated display costs.
- The presenter estimates the output grid from paced update completions
  (`features/subtitles/present/vsync_grid.h`). It estimates period and phase
  at 23.976, 24, 25, 29.97, 50, 59.94 or 60 Hz after each mode change. A grid whose
  completions also fit double the rate waits for one on an odd vsync. A
  0.1 % neighbour (24 vs 23.976) is corrected in place. The lock comes from
  the newest completions that fit (within 2 ms): older ones off the grid are
  dropped, as are syncs that returned in under 5 ms (not paced; 12 such
  syncs at title start, while the output switched to 24p, held the
  lock back for 140 s).

  The output observer (`features/subtitles/present/output_observer.h`)
  supplies a rate hint from MOC_HDMIOUT_FrameRate (key 0x9b, values
  1 for 50 Hz, 2 for 60 Hz, 3 for 23.976 Hz and 4 for 24 Hz).
  It queries `_MOC_GetMonitorAttributes` every 500 ms while subtitles
  are shown and stops asking after 5 consecutive failures. Four matching
  completions lock the hinted rate. If they disagree, the presenter tests
  every rate. A hint change restarts learning. The log shows
  `firmware output rate: FrameRate f (…)`.

  Each set is aimed at the vsync nearest its PTS. The update goes out a
  learned interval before that vsync. With Helper, measured server delays
  of about 13–20 ms after the send fit one frame at 24p but can require
  two at 60 Hz. At 50 Hz they straddle a vsync.

  The lead is kept in half frames and learnt from where sets sent on plan
  land. Nine in ten late (four at least) means a whole frame more; one in four late and
  none early means half a frame. A reversal stops half way, and the lead it
  gave up is not tried again.

  Before the first set, invisible 1×1 probes teach the grid and then the
  lead; a run the server did not pace stops after 3 and comes again 400 ms
  later, one that left no lock 3 s later (at most 4). Without a grid, the
  moving-average lead above stays. Each set logs
  `commit set … vsync +v ms from due, landed +l ms from it, sent +p ms from
  plan, lead U us`.
- Memory per open `.sup`: canvas 2025 KB, arena 4096 KB, reader 64 KB, two
  64 KB caches, index 24 B per display set (at most 131072) and two frame
  slots for the drawn areas. About 6.3 MB plus the index and slots, freed
  when the session ends.
- Helper writes to the `pgs` channel in `/tmp/ub820_submenu.log`. Above
  512 KiB, engage rotates the log to `/tmp/ub820_submenu.log.0`.
- Cost per display set (decode, expand, present, two-line subtitle): 0.3 ms
  on the x86 host and 1.0 ms under qemu-arm.

### Stream limitations

- libpgs forces palette entry 0xFF to transparent and counts overrides.
  A stream that uses it for a visible colour loses that colour.
- A `.sup` file with an absolute (m2ts) PTS origin can require an offset
  beyond the synchronization range.
- The index search assumes non-decreasing PTS. Check for backward jumps
  (`pts back` in the log).
