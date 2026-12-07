# 0003 PAL DVD-Video on NTSC-only units

## Context
A unit sold for North America boots with ENABLE_PAL=N (/sbin/init derives it from the area code). Stock 1.82 and
1.85 then refuse a PAL DVD in apl_medm (ActChk_Play, refusal code 7), in libnavi_api.so (no 625/50 capability) and
in apl_meda_dvdv (decoder set for 480 lines); and mocserver, which read the same flag at boot, turns the navigator's
FORCE_PAL into FORCE_NTSC and outputs 480i/59.94. The same stock mocserver switches to 50 Hz for any client that
asks with FORCE_OFF (monitor attribute 0x1b = 2) and then PlayOutputTVSystem PAL (stream attribute 0x54 = 1);
stock apl_bdv does so for 25p/50p Blu-ray on these units.

## Decision
- One Helper row, "PAL DVD" (Off by default), on the Helper page in OPTIONS and on the Setup tile: SYSTEM option
  DVD_PAL (id 9, appended under the SYSTEM contract's versioning rule), CONFIG `[dvd_pal] play_pal=off|on`, saved
  by the CONFIG domain like every other row. It is offered only on a unit whose apl_medm started with ENABLE_PAL=N;
  elsewhere the row does not exist (not greyed).
- Module `dvd_pal` (features/dvd_pal), its own id: the TV system is not the region, and its state has one owner.
- Three changes, RAM only, never EEPROM, nothing in mocserver or hdmi_tx: a hook on apl_medm 0x40de0
  (hosts/medm/pal_gate.c), ENABLE_PAL=Y for apl_meda_dvdv from the launcher (launch.cfg flag DVD_PAL), and a
  pre-main unit in libnavi_api.so (hosts/dvdv/pal_moc.c) that sends FORCE_PAL as FORCE_OFF, then PlayOutputTVSystem
  PAL once that send succeeded, and FORCE_NTSC at DVD_Player_Close after PAL.
- The launch.cfg flag comes from the plan: a part's plan() requests it for its own payload, and it counts only when
  that unit is in the published plan; native_events writes the record after the plans.
- The apl_medm hook goes in on an NTSC-only unit whatever the row says (apl_medm is stopped once, with the
  launcher); without the flag it gives the stock answer. The row is offered only while that hook and the launcher
  are installed in the same apl_medm instance (checked every core tick). On and Off are a plan refresh: from the
  next DVD on; a refresh that cannot publish is retried and said so.
- The EU unit's US emulation (`[dvd_pal] unit=ntsc`) exists only in a private build (UB_CTL_MUTATIONS).

## Invariants
- No flag without the unit that asked for it in the same publication; no unit without the gate installed in the
  running apl_medm of an NTSC-only unit.
- A disc already playing keeps the process it started with: its environment, its unit and its restore at close.
- A unit that admits PAL itself is never changed: no hook, no row, no flag.

## Consequences
- Delivery: pre-main payloads may hook one library of their program (variant module), and plans carry launcher
  requests. Both are generic.
- Residuals: one DVD launch that overlaps a change of the row or a tripped unit can see two publications (the
  admission, the launcher and the loader read at different moments): that disc is refused as stock, plays with
  ENABLE_PAL=Y and no translation (wrong picture), or leaves 50 Hz menus until its close; a unit the loader refuses
  in the child after a valid launch keeps ENABLE_PAL=Y without translation for that disc; an apl_meda_dvdv killed
  mid-PAL leaves FORCE_OFF until the next disc (50 Hz menus); a TV without 50 Hz modes shows no picture for a PAL disc.
- What a real NTSC-only unit's hardware does at 50 Hz is known only from a tester with such a unit.
