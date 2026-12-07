# 0001 Source layout and its boundaries

## Context

The Helper grew as one directory per module (`modules/<id>/`) plus a core
(`core/`). Payload code for several player processes, the helper side, the
inter-process records and the shared libraries sat side by side, headers
reached each other through `../`, and one module directory included another's
files. Nothing showed which code runs in which process, who owns a resource,
or when a change crossed a boundary.

## Decision

`source/` has one place for each kind of code:

| Directory | Holds |
|---|---|
| `platform/` | mechanisms more than one feature uses, and owners of single resources (`os`, `log`, `supervisor`, `store`, `delivery`, `bus`, `ui`) |
| `lib/` | self-contained libraries with their own API and no hooks |
| `hosts/<process>/` | code compiled into one player process: entry points, glue, that process's state, its hook manifests |
| `features/<feature>/` | one feature's behaviour and its module registration |
| `experimental/` | code no default build contains |
| `generated/` | files the build and its tools write |

A file's place follows the rule in `CONTRIBUTING.md` ("Where a file goes").
Module ids do not change with directory names: they are sections of
`modules.cfg` on the stick.

Every project include is written from `source/` (or bare in the includer's own
directory); the build has one include root.

## Invariants

- Layers: `lib/X` uses only itself and `third_party`; `platform` uses
  `platform` and `generated`; `features/F` uses itself, `platform`, `lib`,
  `generated`; `hosts/P` uses itself, `features`, `platform`, `lib`,
  `generated`. No feature uses another feature, no host another host;
  `experimental` and `tests` may use anything.
- A default build reads nothing in `experimental/` (checked on the compiler's
  dependency files).
- `#include` of a `.c` file only in tests.
- Each payload's undefined imports after linking are pinned; a new import is a
  visible change.
- `source/boundaries.py` checks the source rules (includes, layers, `.c`
  includes, mechanisms, generated files, comments) in the tests and in every
  build, and the build's evidence (dependency files, linked imports,
  constructors) only in `build.py`, after the build. Exceptions that exist
  today are entries of a ratchet with an owner and the phase that removes
  them; the list only shrinks.

## Consequences

- Work on one process or one feature stays in its directories, so parallel
  changes do not touch the same files.
- Moving a file, or adding an include across a boundary, is a reviewed edit of
  `boundaries.json`, not a silent change.
- `build.json` records the files each artifact was built from, so a build can
  be compared with another one input by input.
