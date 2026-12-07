# 0002 One mechanism per concern

## Context

Features added their own ways to talk between processes (request and status
files, FIFOs, markers in `/tmp`, sockets), their own ways to write the USB
stick, and their own threads that draw on the screen. Two components could
then compete for one resource, and a fix to one path did not reach the others.

## Decision

Each concern has one mechanism and each resource one owner. A new need extends
the existing mechanism; when it truly cannot serve, the mechanism is
redesigned before any code is written. Our modules are never designed to
conflict with each other.

This table is the ownership contract. Phase 1 put every file where its owner
will be; it did not change behaviour, so some paths still run outside their
owner until phase 2 moves them (with Helper, for example, PGS still reads the
stick through the bound libufs functions in `pgs_mode.h`, and the menu talks to
bdplay through the legacy request and status files). Where `boundaries.py` sees
such a path, it is a ratchet entry in `boundaries.json` with the phase that
removes it; the others are phase 2 work all the same.

| Concern | The one mechanism or owner | Where |
|---|---|---|
| Messages between processes | the project's transport (its core: `wire.h`, `bus.h`, `keys.h`, `blob.h`, the registry `ops.h`); today's records and files are its legacy part, each registered with the slice that replaces it | `platform/bus/` (`legacy/`, `clock/`) |
| The USB stick | one store; stick files are written only through it (and its `ufs` tool) | `platform/store/`, `tools/ufs/` |
| The DAVEX subtitle screen (UCDD 0x333 window) | one presenter in apl_meda_bdplay | `hosts/bdplay/present/` |
| A process's state | one owner per process: the engage loop, bdplay's controller, dispsrv's UI thread, mgr's key thread | `platform/supervisor/`, `hosts/<process>/` |
| Threads | started only by a listed owner | `boundaries.json` |
| The log | one RAM log: channels, a current and one previous segment, rotated only by engage | `platform/log/` |
| A second start of the helper | one lock held for the helper's life | `platform/supervisor/` |
| Code delivery into player processes | one injector and one pre-main loader | `platform/delivery/` |

## Invariants

- Sockets, FIFOs, shared mappings and `/tmp/ub820` paths appear only in
  `platform/bus/` and `platform/store/`; the `ufs` tool is called only from
  `platform/store/`; X11, DAVEX and UCDD only in `hosts/bdplay/present/`;
  `pthread_create` and `ub_payload_thread_start` only where an owner is listed.
  `source/boundaries.py` enforces these; today's exceptions are ratchet entries
  with an owner and the phase that removes them.
- No component holds hardware or a file another component writes, unless the
  table names it as the owner.
- The headers of every frozen phase 2 contract, the bus core among them, are
  listed in `boundaries.json` (`frozen`) with their owner and exit; code outside
  a contract includes its headers only as a listed client, added with the slice
  that cuts that client over. The bus core itself reaches only `platform/bus/`,
  `platform/os/` and `generated/`. Every file in `platform/bus/legacy/` is registered there
  (`bus.legacy`) with its slice, owner and fate, and is deleted when its last
  includer is gone.

## Bounded exceptions

Five lanes between processes stay outside the bus core. Each is bounded: its
format, address and owner are fixed, and nothing new may be added to it.

1. **The clock lane** (`platform/bus/clock/`): the datagrams on the abstract
   address `@ub820.srt.clock.v2` (`ub_pc_request`, `ub_pc_record`, version 2,
   with the credential and executable-name checks) between the bdv source
   thread and bdplay's real-time `precision_worker`. The bus owns the format;
   the two threads belong to bdplay's owner. Both directions are
   authenticated, it carries no persistent effect, and without it the player
   falls back to the stock coarse clock.
2. **The native power EV wake lane** (`power.token`, `power.packet`,
   `.ub820_events`, `struct ub_power_packet` in `features/power/power_lane.h`):
   the only way to run code on apl_mgr's own event thread. Its result is a
   REPORT on `engage.sock` (step 4b; the result file is gone), and the packet
   names the apl_mgr process it is for.
3. **The TEXT bootstrap pair** (the `handoff` record and the published
   `libubsubtext-<sha16>.so` in `features/subtitles/engines/text_handoff.h`):
   how bdplay with Helper learns which text engine to map (its path and
   SHA-256) at each TEXT session start, from a library file that a new build
   never replaces in place. Its `green` record became `STYLE_GREEN_COMMIT` on
   the bus (step 6f); its `status` record had no reader and was deleted
   (step 6h).
4. **The native autostart lane**: engage reads apl_meda_bdplay's loaded
   byte and sets the stock `ENABLE_BD_SRT_TEXT` cache (`0x43504`) through
   `/proc/<pid>/mem`, then posts the stock event `0xb233` with `evtSend`
   (stock 1.82 and 1.85 start the subtitle Open thread only while that cache
   is nonzero). It carries no Helper data and works before any Helper thread
   exists in bdplay, which a bus round trip cannot. The disc's start values
   come from engage's start-up hint on the bus; bdplay alone writes play_dat.
5. **The urgent-log marker** (`UB_LOG_URGENT`, `/tmp/ub820_log.urgent` in
   `platform/log/log.h`): an empty file that the crash reporter
   (`features/log/crash.h`, engage run by the kernel's `core_pattern`) and the
   SSH session guard (`features/ssh/session_guard.h`) create after they wrote
   their lines to the one RAM log, and that the log module removes once it has
   saved the log to the stick. It reports a failure from a path that cannot
   rely on the bus: the process is dying or was started by the kernel, and its
   connection may no longer exist. A file in RAM is the most reliable carrier
   there, and it cannot lose the report. It carries no data.

## Files in /tmp

The one list of the files that may stay in `/tmp` between processes: the
mechanisms of the table above and the bounded exceptions. The phase 2 exit
gate checks the tree against this table and keeps no list of its own. Any
other file in `/tmp` between our processes is a ratchet entry in
`boundaries.json` or a `bus.legacy` record, each with the slice that removes
it. A file that one process writes and only that process reads (dispsrv's
tile images), and the kernel's own interfaces (the crash reporter's copy of
engage that `core_pattern` runs) are not between processes and are not listed.

| Path | Kind | Owner | Why it is a file |
|---|---|---|---|
| `/tmp/.ub820/` (`UB_BUS_ROOT`): the transport's sockets and blobs | messages between processes | `platform/bus/` | the transport itself: Unix sockets and its blob files live in one 0700 directory that engage creates before any install |
| `/tmp/.ub820/store/` (`UB_STORE_DIR`): the job directory and `usb_owner.lock` | the USB stick | `platform/store/` | the store's RAM staging of jobs for its `ufs` tool, and the one lock inode every cooperating USB user takes (store.md 22, D9) |
| `/tmp/.ub820_cpu/` (`UB_CPU_DIR`): a job and a result per worker run (job.NONCE, result.NONCE), the owner, receipt and pending-activation records (owner.bin, instance.bin, pending.bin) and worker.lock | engage's supervised worker | `features/cpu/` (engage's CPU module) | the pattern of the store's job directory for its `ufs` tool: engage writes a job and forks the worker it supervises (engage itself, `--cpu-worker <nonce>`), which writes the result; the owner, receipt and pending-activation records outlive an engage restart so the next engage reconciles with the loaded kernel component, and the worker lock keeps one worker at a time; only `features/cpu/module.c` names the directory, in engage and in its worker |
| `/tmp/ub820_submenu.log` (`UB_LOG_FILE`) and its one predecessor `/tmp/ub820_submenu.log.0` (`UB_LOG_PREV`) | the log | `platform/log/` | the one RAM log: every process appends whole lines by path (one `write()` each, no lock), each named by its channel, also before main in a player process (the pre-main loader), where no Helper log code exists; engage alone renames the current segment to the predecessor above its size, so nothing is truncated under a writer, and numbers the segments in its identity lines |
| `/tmp/ub820_submenu.supervisor.lock` (`UB_BUS_ENGAGE_LOCK`) | a second start of the helper | `platform/supervisor/` | a lock held for the helper's life; a lock file, not a message |
| `/tmp/.ub820_premain/` (`UB_PREMAIN_DIR`, `UB_NATIVE_WAIT_LIBRARY`) and `/tmp/.ub820_native_events/` (`UB_NATIVE_WAIT_DIR`) | code delivery into player processes | `platform/delivery/` | the pre-main loader library, which the player's dynamic loader maps by path, the launch plans it reads before main, and its per-process readiness receipts |
| `ub820_power.token`, `ub820_power.packet`, `.ub820_events` in `/tmp` | exception 2 | `features/power/` | the only way to run code on apl_mgr's own event thread |
| `/tmp/.ub820_text/`: `handoff` and `libubsubtext-<sha16>.so` | exception 3 | the subtitle engines | which text engine bdplay maps at each TEXT session start, from a library file a new build never replaces in place |
| `/tmp/ub820_font_*` (`UB_ST_BUNDLED_FONT_PREFIX`): the bundled fonts | fonts opened by path | `features/subtitles/helper/style_owner.h` (engage's style owner) | libubsubtext (FreeType) opens a font by path, and two of the bundled fonts are larger than the bus's 64 KiB blob; engage copies each from the stick and renames it into place only once its SHA-256 matches its pin, and at start keeps a file there only when it is the pinned one (`style_owner.h` `style_fonts_start`, `style_font_event`), so a file is never replaced in place; TEXT (`text_mode.h` `ub_text_bundled_present`) and the room (`room.c`, whether a font is there) only read them |
| `/tmp/ub820_log.urgent` (`UB_LOG_URGENT`) | exception 5 | `platform/log/` | a dying process's report that the log needs saving |
| `/tmp/.ub820_ssh/` (`UB_SSH_DIR`), `/tmp/.ub820_dropbear` (`DROPBEAR_BIN`) and `/tmp/.ub820_dropbearkey` (`UB_SSH_KEYGEN_BIN`) | a native program | `features/ssh/` | the diagnostic SSH server runs vendored programs from RAM: engage's SSH module installs Dropbear, dropbearkey, the BusyBox shell, sftp-server, scp and ssh and writes the host key, authorized_keys, the password hash, the shell's profile and home; Dropbear takes the host key and pid file paths by argument and reads the rest at paths patched into it (`tools/ssh/patch_dropbear.py`, `patch_sftp.py`), the shell reads its profile (`patch_busybox.py`), the key child writes `hostkey.new`, which the module publishes; `hostkey.stick` and `pw.plain` are the module's own staging; no other Helper process touches them |
| `/tmp/apl_play3dlib_play_dat.dat` (`UB_PLAY_DAT`) and `/tmp/apl_play3dlib_3ddynamic_lock` (`UB_PLAY_LOCK`) | stock interface | `hosts/bdplay/` | stock apl_meda_bdplay's own files: the subtitle settings record its menu and Open read, and the lock its writers take; bdplay's controller is the record's one Helper writer (`playdat.c`, since step 6e1), engage only reads it (the native menu's choices) |

Exceptions 1 (an abstract socket address) and 4 (`/proc/<pid>/mem` and a stock
event) use no file in `/tmp`.

## One vocabulary per wire value

A value that crosses a process boundary and means one of a closed set (a subtitle state, a refusal reason, a save
result, an encoding, a room profile) has one source, and every reader derives its bound and its words from it.
Reader and writer drifting apart is the defect class this rule closes: a value appended at the writer and lagging
at some reader is refused, mislabelled or left unsaid there.

- The source is a tagged enum whose last member is its end (`..._END`, or `UB_SUBTITLE_WHY_COUNT`,
  `UB_ST_ENC_COUNT`); a value is only appended right above the end.
- Every bound is the end: never a named member, a literal or a mask. A value packed into fewer bits has a
  `_Static_assert` against the end beside the pack.
- A reader maps a value with a switch on the enum's type (the wire integer cast to it). The switch lists every
  member, the end included, and has no `default`. Its fail-closed answer comes after the switch, where holes, values
  past the end and negative values land. `-Wall -Werror` (`-Wswitch`), which every build and test uses, then refuses
  a value added without its case. An enum of a frozen header with no end (the bus's ticket states and receipt
  outcomes) is mapped the same way, every member listed. A word array indexed by a value is not used.
- Data that several components hold for each value is one X-macro table with a compile-time bijection check:
  count, range, and no duplicate (the rows as case labels). Today that is
  `features/subtitles/model/encodings.h`. Its stick names are persisted on viewers' sticks and are never renamed.
- Unknown means a defect. The bus binds both ends of a session to one build, so an unknown value is never a newer
  peer's. Every end of a request either has words or takes down its own transient words.
- Each table has a round trip over its whole range in its tests, with a named mutant that appends a value or drops
  a case.

## Consequences

- A change of transport, storage or presentation happens in one place and
  reaches every feature.
- Today's exceptions are visible and counted; each has an owner and leaves in
  a named phase.
