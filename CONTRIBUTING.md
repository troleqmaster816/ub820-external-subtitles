# Writing a module

Keep device captures, diagnostic notes and review reports out of the public
repository. The `docs/` folder holds the public website and its images.

Each feature has a module in `source/features/<feature>/`. The platform in
`source/platform/` finds player processes, checks firmware hashes, installs
payloads, handles process exits and provides configuration, logging and
storage. A module describes the behaviour it adds.

## Source layout

```
source/
  platform/      mechanisms more than one feature uses, and owners of single resources
    os/ log/ supervisor/ store/ delivery/ bus/ ui/ ssh/
  lib/           libraries with their own API and no hooks (subtext, pgs, sonic)
  hosts/<proc>/  entry points, native glue, process state and hook manifests
                 (bdplay, bdv, dvdv, dispsrv, setting, mgr, medm)
  features/<f>/  one feature's module.json, module.c, model and views
  third_party/   third-party sources and build recipes
  generated/     checked-in files produced by the build and tools
  tools/         build tools and embedded utilities (ufs, events, ssh, sftp, fontcheck, ui)
  tests/         run_tests.py and tests grouped like the code they exercise
```

Use `hosts/<proc>/` for code specific to a player process. Keep behaviour
owned by one feature in `features/<feature>/`, even when it runs in two
processes. For example, Blu-ray and DVD share the subtitle host in
`features/subtitles/host/` and the presenter in `features/subtitles/present/`.

Use `platform/` for a mechanism shared by features or for the owner of a
single resource. Use `lib/` for a self-contained library with no hooks.
The public source tree excludes `experimental/` and `decisions/`.

[boundaries.py](source/boundaries.py) checks the source tree against
[boundaries.json](source/boundaries.json). The `boundaries` test runs the
same source checks.

- Libraries use their own code and third-party dependencies. Features can
  use platform code and libraries. Hosts can also use features. A feature
  cannot include another feature, and a host cannot include another host.
- The bus core has stricter dependencies. Only registered clients can include
  frozen headers from outside their contract. Only tests can include C files.
- Reuse the bus, stick store and subtitle presenter. The checks restrict
  sockets, shared mappings, stick access, X11, UCDD and thread creation.
- Keep generated files under `generated/` and review history out of code comments.

Both build modes run `boundaries.py --build` after linking. This also checks
compiler dependencies, pinned imports and the absence of constructors in
injected payloads. An unlisted violation or an obsolete exception fails the
check. Use `--ratchet-down` to remove exceptions after fixing their causes.

## A module

```
source/features/<feature>/
├── module.json       id, build order, optional payloads, assets, patch sets
├── module.c          helper side: options, parts, step() functions
└── (optional)        its model, views and helper-side stores
source/hosts/<process>/
└── payload source + hook manifest for each process the feature enters
```

`build.py` finds every `module.json` under `platform/` and `features/`. The
module's `[id]` section in `sub/modules.cfg` switches it on or off and sets
its options. Use the module ID even when the directory has a different name.
For example, `features/subtitles/` uses `[external_subtitles]`.

For a working example, follow the [remote module manifest](source/features/remote/module.json)
and its [implementation](source/features/remote/module.c). The manifest sets
`format` to 2, names the module `remote` and registers the `keys` payload.

Every path in `module.json` is relative to `source/`. The `helper` array lists
the files linked into `engage`. By default this is just `module.c` next to
`module.json`. Module IDs must be unique.

Modules run in ascending `order`, then by ID. If you need to wait for another
module's payload, use `ub_settled()`. Check the outcome separately, since
installation can also end in failure.

The same order applies to one-time `start()` callbacks, after configuration
has loaded and before the first tick installs any payload. SSH uses order 5
for optional automatic startup. Logging uses 10 for its initial save.
Both full and `--helper` builds regenerate the registry from module metadata.

Every helper build checks the addresses of all embedded ELF images in the
final ARM executable. An unaligned image or section table fails the build.
Host tests use the alignment sanitizer and stop on an invalid aligned access.
`elf_alignment_test` also parses the generated images and checks rejection
of misaligned inputs. An ARM/QEMU run covers that parser separately.

When reviewing binary data, check the alignment of its storage and file
offsets before casting bytes to structures. Inspect the linked ARM artifact
when generated data or its layout changes. Record which startup paths and
on-device operations were actually exercised.

## The interface (`source/platform/supervisor/ub.h`)

A module (`struct ub_module`) has an ID, a one-line summary, a default
`enabled` value and optional settings. Each **part** (`struct ub_part`)
can target one player process or run without a target.

| Field | Meaning |
| --- | --- |
| `name` | label in the log |
| `process`, `sha256` | Target program and its exact 1.82 hash. A `NULL` process means no target. |
| `payload` | optional in-process code (see below), installed before `step()` runs |
| `guarded` | Allows the circuit breaker to disable the part after a process exit. See rule 6 below. |
| `prepare` | optional, called before each payload install attempt |
| `step` | Optional periodic work, once per second. A targeted part needs a running process with a matching hash. |
| `plan` | Optional function for choosing pre-main payloads and patches. |

`step(part, target)` gets `target->pid` and `target->state[8]`, which is
zeroed for every new process instance. Call `ub_changed(part)` the first
time the part changes the process, so the breaker knows who changed it last.

See [ub.h](source/platform/supervisor/ub.h) for the current structures and
process helpers (`ub_mem_read`, `ub_mem_write`, `ub_map_base`, `ub_mount_for`).
[The injector header](source/platform/delivery/injector.h) declares
`ub_overlay_pages` and `ub_hash_file`. Log with `ub_log(id, level, ...)`.
Helper always keeps `UB_ALWAYS` lines. The `[log]` level controls `UB_INFO`
and `UB_DEBUG`.

### Reading and saving files

Use the [stick store](source/platform/store/store.h) for Helper's USB files.
For an explicit job in `engage`, follow [the log module](source/features/log/module.c).
Its `submit()` sets up the job and calls `ub_engage_submit()`, declared in
[engage_bus.h](source/platform/supervisor/engage_bus.h). A return of zero
means the store accepted the job. Keep the job ID and let the loop deliver
the matching `UB_STORE_EV_JOB_DONE` event. Copy any output you need
during the event handler. The log module's `job_event()` records the result
and `job_finished()` checks whether the write succeeded.

### Registering the module

Use project includes relative to `source/`. The build passes `-I source`
and `-I source/generated`. A bare filename is fine for a header in the
same directory. Do not use `../`.

The exported name must be `ub_module_<id>`. In the remote example, follow
`options` and `parts` down to `ub_module_remote`. For new code, use
designated initializers with the field names from `ub.h`. Terminate the
option list with `{0}`. An option that no menu sets uses `.bus = 0`.

Before installation, `prepare(part, target)` may set `target->retry` to defer
without consuming an injection attempt, or `target->failed` to refuse this
process instance. The core checks both before installing any branch. This
allows an earlier writer to finish and detach before ownership changes.

## Native-loader assets

The optional `assets` list in `module.json` builds shared libraries for
the native ELF loader separately from injected payloads. See the `premain`
entry in the [delivery manifest](source/platform/delivery/module.json)
and the DVD `x_bridge` entry in the [subtitle manifest](source/features/subtitles/module.json).

The build embeds `ub_asset_<module>_<name>`, its `_size` and `_sha256` in
`generated/assets.c` and declares them in `assets.h`. It links these DSOs
against the firmware's libc with undefined symbols rejected and checks
required symbol versions against that libc. Constructors are appropriate
only for this normal loader path; injected payloads still have no constructors.
The native_events module publishes its asset (the pre-main loader) atomically
in RAM; the launchers add it only for the children that have a launch plan,
first in LD_PRELOAD, and the loader removes itself from the environment.

## Pre-main delivery (Class A children)

The children our launchers start (`apl_bdv`, `apl_meda_bdplay`,
`apl_meda_dvdv`, `apl_setting`) get their code before `main()`: the helper
builds one launch plan per program (`platform/delivery/plan.h`, `platform/delivery/plan_build.c`,
`platform/delivery/premain.c`) and the loader (`platform/delivery/loader/premain.c`) applies
it, so they are never stopped by ptrace. A payload takes this path when its
manifest says `"delivery": "premain"` (`build.py` allows it only for those
four programs); code patches are declared in a patch manifest (module.json
`"patches"`, format `ub820-patches-v1`) with a closed list of replacements per
site that `build.py` checks against both firmwares. Sites in a library of the
program name it (`"module": "/usr/dtvrec/lib/<name>.so"`, with `module_sha256`
in every variant); the part then adds that library to the plan by its file
identity and uses `ub_plan_add_patch_in` (`features/region/dvd_patches.json`). A part
may set `plan(part, builder, sha)` to leave its payload out or add patch units.
Anything a payload needs per process instance must be read where it is used,
since its hooks are live from the first instruction of the process.

## Payloads (code inside a player process)

A payload is a small position-independent shared object without
constructors. For an example, compare the `keys` entry in the
[remote manifest](source/features/remote/module.json) with its
[hook manifest](source/hosts/mgr/keys_hooks.json).

A payload is linked from all its `sources`, each compiled with the payload's
`defines` (`-D` flags). `build.json` records for every payload, asset, library
and the helper the project files that went in (`inputs`, with SHA-256), the
payload's flags and the toolchain.

The manifest names the `program`, its `sha256`, the `hooks` (target address,
replacement function, original-pointer variable) and `bindings` (fixed
addresses handed to the payload), all for firmware 1.82. The full build turns
each hook into a trampoline from the stock executable and refuses to build if
two modules hook overlapping bytes. At run time the injector checks the
original bytes again before patching, and installs nothing if they differ. The
payload is then available to `module.c` as `ub_payload_<id>_<name>`.

Another firmware whose program changed gets a `variants` entry with its own
hash and the address of **every** hook (by replacement) and **every** binding
(by symbol); the build refuses a variant that leaves one out, and builds its
trampolines from that firmware's executable (`UB820_FIRMWARE_DIR_185` for
1.85). The remote hook manifest shows the 1.85 variant for
`ub_hook_key_filter`. The payload code is shared across variants.

At run time, `ub_payload_variant()` first checks for a matching process
hash. It can reuse the base variant only when `ub_firmware_injectable()`
allows that exact hash pair. See [injector.c](source/platform/delivery/injector.c).
Compare a new variant's code with 1.82 instruction by instruction and
document the comparison in its `note`.

Several payloads may live in the same process, one per module part.

## Rules

1. **Exact hash first.** Never touch a process (or a file you patch in
   memory) whose SHA-256 is not the one you analysed. The core does this for
   processes; check files yourself, as `features/subtitles/helper/english_text.h` does.
2. **Verify before you write.** Read the bytes or value you are about to
   change and compare them with the stock value; if they differ, log it and
   do nothing.
3. **RAM only.** No writes to flash, EEPROM, firmware files or the drive.
4. **Prefer data over code.** A data write or page overlay is safer than a
   hook. If you need a hook, keep the payload small and on the thread that
   already calls the hooked function.
5. **Fail closed and say why.** If something is unexpected, leave the player
   as it is and write one `UB_ALWAYS` line explaining it.
6. **Call `ub_changed()` after changes.** Mark long-lived process parts
   `guarded` when appropriate. The current breaker treats any process exit
   as a failure, so do not use it for a process that normally ends per disc.
7. **Document the firmware facts** in the module's header comment. Give the
   firmware version, function and address, what it does and the evidence.

## Building the helper

### Docker (optional)

Docker builds both firmware variants and prepares the files for a USB stick.
Install Docker with Compose and place the extracted firmware trees in sibling
directories named `v182` and `v185`. From the repository root on Linux or macOS:

```sh
export UB820_FIRMWARE_BASE=/path/to/firmware
export OPENSUBTITLES_API_KEY='<project API key>'
docker compose run --build --rm builder
```

In PowerShell with Docker Desktop:

```powershell
$env:UB820_FIRMWARE_BASE = 'C:/firmware'
$env:OPENSUBTITLES_API_KEY = '<project API key>'
docker compose run --build --rm builder
```

Firmware is mounted read-only and dependencies are cached in a Docker volume.
After a successful build, `release/` contains the USB files and license texts.
Known output files are overwritten; other files already in `release/` are left
alone. The folder is ignored by Git because its configuration can contain
credentials and its helper embeds the API key. It is not a complete source
distribution; see [license information](source/licenses/README.md) before
redistributing a build.

The existing Windows Python/WSL workflow below is unchanged; Docker is optional.

### Native Linux or Windows/WSL

Run these commands from the repository root. On Windows, the build uses
Windows Python and a WSL distribution named `Ubuntu`; on Linux, `build.py`
runs the build tools natively.

- **Python** needs `pyelftools`, `capstone` and `keystone-engine`.
- **Linux or WSL** needs Python 3 with tarfile extraction filters, `curl`, `make`, `gcc`,
  the ARM hard-float cross compiler
  (`arm-linux-gnueabihf-gcc`), its binutils and libc development files,
  and `qemu-arm`.

The OpenSubtitles worker uses curl 7.49.1 headers, matching the firmware library.
The build downloads and verifies the curl source archive into `~/.cache/ub820-flac/`
if it is not already cached. It tests the worker against each configured firmware tree.

**Both builds link FFmpeg.** The [WSL recipe](source/third_party/ffmpeg/build.py)
downloads `ffmpeg-7.1.6.tar.xz` if it is missing from `~/.cache/ub820-flac/`.
It checks the archive's SHA-256 even when the compiled libraries are cached.
For an offline build, have the tools and the verified archive in place first.

### Build without firmware files

Set `OPENSUBTITLES_API_KEY` in the build environment to include the project's API key.
It is embedded in the resulting helper binary and is therefore extractable; keep it out of
source control and treat it as a public client-side key. If unset, OpenSubtitles search and
downloads are unavailable in that build.
Obtain the key for the application through the OpenSubtitles API consumers profile section.
Their API docs require one developer key per application, prohibit prompting users to create
their own keys, and ask developers to contact OpenSubtitles when releasing an application.

```powershell
$env:OPENSUBTITLES_API_KEY = '<project API key>'
python source/build.py --helper
```

This rebuilds `engage` using the checked-in payloads in `source/generated/`.
It refreshes the module registry. If the bus inputs or build flags have
changed, the build ID check can require a full build. Payload changes also
need a full build to take effect.

### Full build

Keep the decoded 1.82 and 1.85 firmware trees side by side. They are not
included in the repository. Preserve their directory structure, including
`appfs/dtvrec/bin`, `appfs/dtvrec/lib`, `rootfs` and `romfs`. Adjust the
paths below to match your copies.

```powershell
$env:OPENSUBTITLES_API_KEY = '<project API key>'
$env:UB820_V182 = 'C:/firmware/v182'
$env:UB820_FIRMWARE_DIR = 'C:/firmware/v182/appfs/dtvrec/bin'
$env:UB820_FIRMWARE_DIR_185 = 'C:/firmware/v185/appfs/dtvrec/bin'
$env:UB820_FIRMWARE_ROOT = 'C:/firmware/v185'
python source/build.py
```

The build looks for `libc-2.20-2014.11.so` in the 1.82 tree's `rootfs/lib`.
If you override that directory with `UB820_ROOTFS_LIB`, keep the same layout.
The DVD bridge finds `libXdavex`, `libXext` and `libX11` under
`rootfs/usr_root/X11R6/lib` relative to the firmware root derived from that
libc path.

All build modes write `source/build/engage`, run its self-test and file hashing
check under QEMU, and write reports to `source/build/`. Neither mode updates
the program in `USB-CONTENTS/`.

The optional CPU component is embedded from its checked-in binary. Ordinary
helper builds do not rebuild the kernel component. Its source, licenses,
verification and separate rebuild instructions are in
[`source/features/cpu/kernel/`](source/features/cpu/kernel/README.md).

## Testing

**A public checkout and the firmware extracts alone cannot reproduce a full
`ALL PASSED` result.** The suite also uses recordings, sample media and test
fonts. You can build the binary without these test inputs.

Keep the firmware variables above set for tests. In particular, `UB820_V182`
points to the 1.82 root containing `romfs/local/fonts`, with `v185` beside it.
These jobs need additional tools and data.

- [Audio tests](source/tests/features/audio/audio_jobs.py) use recorded
  playlists (`UB820_MPLS_CORPUS`), a playback trace (`UB820_AUDIO_RUN_A`),
  a recording of an AUDIO button press (`UB820_AUDIO_PAIR`) and media samples
  (`UB820_AUDIO_CORPUS`, `UB820_PCM_CORPUS`, `UB820_CIN_CORPUS`). The tests ask
  for each sample by a plain name such as `ac3-5.0.ac3`. An optional
  `samples.json` in the folder can point a name to another file. Some of these
  inputs are unavailable in the public tree.
- [Font checks](source/tests/tools/fontcheck_jobs.py) also need a large CJK
  font and a variable font. See `UB820_UF_BIG_FONT` and `UB820_UF_VAR_FONT`.
- [Storage tests](source/tests/platform/store/store_jobs.py) use
  `mkfs.exfat` and `fsck.exfat` from `exfatprogs`.

In WSL, install `rsync`, `exfatprogs`, `flac`, `mkvmerge`, `ffmpeg`, `ffprobe`, `lame`,
`twolame`, `opusenc` and `oggenc`, plus NumPy, pyelftools, Unicorn and Capstone
for WSL Python. The FFmpeg libraries linked into Helper supply no command-line
tools. A missing tool can cause a job to fail.

```powershell
python source/tests/run_tests.py --list
python source/tests/run_tests.py
```

The first command lists jobs. The second runs the full suite. If all the jobs
that ran passed but a required check was skipped, the runner reports
`INCOMPLETE` and exits with code 3. That result describes test coverage.
It doesn't mean the binary failed to build.

For development, use `--only REGEX` to select jobs or `--quick` for a shorter
run. Neither qualifies as a full pass. Before a commit or a build for the
player, the full suite must report `ALL PASSED` and the full build must succeed.

Put parser and decision tests alongside the tests for their layer. For
example, `source/tests/features/region/region_test.c` tests `source/features/region/`.
The `config_test` job checks the shipped `modules.cfg` against the real modules.
Include your module's settings there. If you tested on a player, report
the disc types and menu languages you tried.
