/* bdplay's units of the engine payload (features/subtitles/module.json), compiled together into one test's
 * translation unit so the white-box tests keep reaching every unit's state and statics (a .c include is a
 * test's own; the payload compiles each unit alone). The payload's other sources
 * (present.c, lib/pgs/pgs.c, platform/store/ident.c) are linked (run_tests.py ENGINE_REST). The list is
 * checked against module.json (job bdplay_payload_sources). */
#include "features/subtitles/host/life_record.c"
#include "hosts/bdplay/life_bd.c"
#include "features/subtitles/host/hooks.c"
#include "features/subtitles/host/controller.c"
#include "hosts/bdplay/clock.c"
#include "features/subtitles/host/io.c"
#include "features/subtitles/host/ufs_gate.c"
#include "hosts/bdplay/playdat.c"
#include "features/subtitles/present/host_rt.c"
#include "features/subtitles/engines/engines.c"
