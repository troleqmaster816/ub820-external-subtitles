# 0004 Disc controls: the disc's user-operation prohibitions read as zero at their readers

## Context
Blu-ray discs and DVDs forbid keys (skip, scan, chapter and time search, menu call, audio and
subtitle change) during warnings, trailers and menus through masks in their navigation files
(user-operation prohibitions, UOP/PUO). Stock firmware 1.82 and 1.85 read these masks in a few
places and every check (the BD engine, its key layer, the GUI, the BD-J side, apl_meda_dvdv's own
key checks) consumes what those readers produce:
- apl_bdv: the PlayList's and the PlayItem's UO_mask_table, the mask of a new interactive-graphics
  page, the menu-call and title-search masks of a MovieObject and of a BD-J title's TerminalInfo;
- libnavi_api.so in apl_meda_dvdv: the VOBU's and the PGC's UOP_CTL in the one UOP check, the
  title's UOP0/UOP1 in time and PTT search, and the mask DVD_Current_UOP_CTL reports.
None of these readers is part of AACS, BD+, the audio watermark check, CGMS or HDCP.

## Decision
- One row, "Unlock disc controls" (SYSTEM option UOP, id 10; CONFIG `[uop] unlock=off|on`, Off by
  default), offered while the launcher is installed and a known build of apl_bdv or apl_meda_dvdv
  was found by the plan builder.
- With the row On, the pre-main launch plans of apl_bdv and apl_meda_dvdv carry one patch unit each
  (features/uop/bd_patches.json, dvd_patches.json) whose "unlock" bytes make those readers produce
  zero. The player then acts exactly as for a disc that carries no masks.
- Zero at the readers, not at the checks: one fact for every consumer, no check left with a
  different view; no Helper code runs in the player's processes.
- On and Off are a plan refresh and apply from the next disc on; a disc that plays keeps its process.

## Invariants
- Everything that is not a disc mask stays stock: checks of the player's state, hidden titles,
  resume_intention, the BD-J TerminalInfo's other fields, the DVD cell access restriction (frame
  step and backward scan in restricted cells), time search only in one-sequential titles.
- Each unit is all or nothing: another build or library, or a site that is not stock, leaves that
  program stock (the loader checks every site before it writes one).
- The row's availability never hashes on a tick: it reads the plan builder's results.

## Consequences
- A disc's own program logic (BD-J applications that ignore keys, navigation commands that jump
  back) is untouched: on such discs the row changes nothing.
- Top Menu during First Play is allowed; a disc may then show its menu before it set its own
  registers (a default menu language). Stop or Top Menu again recovers.
- A future player for BDMV/ISO through apl_bdv gets the same behaviour from the same unit.
