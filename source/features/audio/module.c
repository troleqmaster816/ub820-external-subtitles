/* A separately committed pre-main unit. Its AVCC hook needs the exact
 * caller image too, since it recognizes libavd return addresses. */
#include "platform/supervisor/ub.h"
#include "platform/delivery/premain.h"
#include "platform/delivery/plan_build.h"
#include "generated/payloads.h"
#include <string.h>

static const struct ub_option options[] = {{0}};

static int audio_plan(struct ub_part *p, struct ub_plan_builder *b, const char *sha) {
 static const char path[] = "/usr/dtvrec/lib/libavd.so";
 const struct ub_payload_variant *v = ub_payload_variant(p->payload,sha);
 if (!v || !v->module) return 0;
 /* libavd: the caller image of the filter's return addresses. Code-identical in 1.82 and 1.85 (only prelink
  * metadata differ, so its file hash does). The loader verifies both library identities again if a file is
  * replaced after plan creation. */
 const char *digest = !strcmp(v->firmware,"1.82") ? "766fd7245412d7f960db233079096424050ea6942b6df53358c39ef3ccd402c3"
                    : !strcmp(v->firmware,"1.85") ? "9e2e9a04eda8b7525bcd46c3d9a2945a08409dd7c5a597a6352db2b04a66e2b6" : NULL;
 if (!digest) return 0;
 int caller = ub_premain_module(b,path,digest);
 if (caller < 0) return 0;
 int target = ub_premain_module(b,v->module,v->module_sha256);
 if (target < 0) return 0;
 int unit = ub_plan_add_payload_in(b,p->payload,v,NULL,0,target);
 if (unit >= 0) ub_plan_add_guard_digest(b,unit,path,b->module[caller].id,digest);
 return 0; /* manual insertion, never add an unguarded copy */
}

/* apl_bdv normally exits between discs. The core breaker cannot distinguish
 * that from a crash, so keep this per-disc part unguarded like the precise clock.
 * Each new process still requires its exact firmware and validated install. */
static struct ub_part parts[] = {
 {.name="libavd",.process="apl_bdv",.sha256=UB_SHA256_APL_BDV,
  .payload=&ub_payload_external_audio_libavd,.guarded=0,.plan=audio_plan}
};

int ub_flac_command(int argc,char **argv);
struct ub_module ub_module_external_audio = {
 .command=ub_flac_command,
 .id="external_audio",.summary="Port 1 audio filter",.parts=parts,
 .options=options,
 .enabled=1,.part_count=1,
};
