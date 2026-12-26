/* The X bridge (asset x_bridge of external_subtitles): a shared object with no code whose only content is its
 * DT_NEEDED list, libXdavex.so.1, libXext.so.6, libX11.so.6, in apl_meda_bdplay's own order (build.py links it
 * against the player's libraries, the "needed" list in features/subtitles/module.json).
 *
 * Why it exists: the player starts every process with LD_BIND_NOW=1 (romfs/target/startrc line 7, 1.82 and 1.85),
 * so ld-2.20 binds every dlopen at once whatever its flags. libX11 needs libXdavex's org_XdxSetShmWindowBuffer and
 * libXdavex needs libX11's xgll, and neither names the other in DT_NEEDED: loading them one by one fails in every
 * order. One dlopen of this object maps all three before relocating any, as apl_meda_bdplay's own DT_NEEDED does.
 * The DVD presenter (davex_x_late.h) opens it; engage publishes it beside the TEXT engine library. */
extern int ub_x_bridge_has_no_code;
