/* External audio in apl_bdv: the io worker (with Helper). One thread, one step a pass, the first of these that has work:
 * RECLAIM of plans nobody holds, a decoder that has ended or is needed no more, the disc job of an MM open (its
 * clip names and its ub_disc_id, one answer bound to the open's epoch), a reserve that is short, an admission step, a
 * reserve that can wait, a window of a file's index. Stock's thread asks for nothing here: it reads what lies in a track's reserve
 * (audio.h), and the worker keeps that filled from the film's place on. Whatever it should know is noted under aud_mtx and
 * wakes its eventfd; a pass consumes the wake before it samples any work, so nothing is lost.
 *
 * Plan admission (one file, in steps, so that a reserve that is short comes between them):
 *  OPEN   the stick's sysfs identity equals the pinned one (ub_ident_sysfs, ub_ident_sysfs_same), its
 *         logical blocks are 512 bytes, /dev/sd<disk> opens O_RDONLY | O_DIRECT | O_CLOEXEC, the pinned
 *         volume opens (ub_vol_open_pinned: the same file system, place and boot-sector digest);
 *  LOOKUP the exact UTF-8 path (ub_vol_lookup_path_utf8: FAT32 and exFAT, duplicates refused) names a
 *         file of the size the request saw, with ValidDataLength = DataLength;
 *  MAP    its clusters as at most 4096 runs (every link and allocation bit checked);
 *  PROBE  Check the SHA-256 of the first 64 KiB against any remembered digest. For unaligned
 *         AC-3, E-AC-3 or DTS, look for three consecutive frames. For decoded tracks the child
 *         returns PCM or the first coded AU. Inspect the first AU or LPCM header to select the
 *         layout. Check PCM and ExSS capacity with the clip packer. The stream's tuple
 *         (ub_aud_cbr_tuple) needs a qualified entry (ub_aud_qual_find, no extra). Its generator
 *         builds the reference (ub_aud_silence_ref). Silence must match the AU duration and its
 *         description span must fit the FILL window so adjacent segments agree on gaps.
 *         Where the outputs or this file do not allow the original, the child's PCM is the plan instead
 *         (audio_sink.h, UB_AI_AUTO_PCM).
 *  VBR    Publish after the first validated AU. The worker advances one aligned window per scan turn.
 *         A reserve starts only where the index has been. The worker alone walks the paged anchors. TrueHD
 *         verifies the sample grid up to that frontier. Each AU is checked again on its way into the reserve.
 *         Less than one AU of cut frame or padding at the physical end ends the file at the last whole AU.
 *  RAW    A decoded raw stream without timestamps (ADTS, LOAS, MP2, as the child's probe reports) and an
 *         elementary Dolby or DTS file played as PCM get the same paged anchors over their frame lengths. A cold
 *         seek requests the anchor two seconds before its target (TrueHD: the next major sync) and waits until
 *         the scan has passed it. Each input past the turn's furthest byte renews the turn. A change between the
 *         original and PCM, or a second pick of the file, goes on from the index the other plan has built.
 * The plan keeps its descriptor, volume, index and runs until its last reference (RECLAIM).
 *
 * A data read: the sysfs sample still equal and the boot sector's digest unchanged (ub_vol_check_digest), then
 * the extents' bytes through aligned windows of at most 256 KiB (none larger than the window buffer, a short read
 * only exactly at the disk's end). Any difference or error ends the reserve's run there: what lies in memory is heard
 * to its end, then the track is lost and the disc plays. */
#ifndef UB_HOSTS_BDV_AUDIO_IO_H
#define UB_HOSTS_BDV_AUDIO_IO_H
#include <stdint.h>
#include "hosts/bdv/audio.h"
#include "platform/store/ufs_abi.h"

#define UB_AUD_PLANS 16u                 /* the plan pool */
#define UB_AUD_PATH_MAX 960u             /* exact UTF-8 path bytes on the stick */

/* Why an admission refused its file. */
enum {
 UB_AUD_ADM_OK = 0,
 UB_AUD_ADM_STICK = 1,                 /* another stick, no raw view, the device or volume unreadable */
 UB_AUD_ADM_MISSING = 2,               /* no such file (or a folder) */
 UB_AUD_ADM_CHANGED = 3,               /* another size, or another first 64 KiB than remembered */
 UB_AUD_ADM_LAYOUT = 4,                /* VDL short of the length, over 4096 runs, a structure our rules refuse */
 UB_AUD_ADM_FORMAT = 5,                /* empty file, unsupported format, invalid frame
                                          * or layout, failed decoder or coded span setup,
                                          * or insufficient transport capacity */
 UB_AUD_ADM_BUSY = 6,                  /* all 16 plans held */
 UB_AUD_ADM_SUPERSEDED = 7,            /* a newer request replaced this one */
 UB_AUD_ADM_TRACK_LIMIT = 9,
 UB_AUD_ADM_UNQUALIFIED = 8            /* unqualified tuple or incompatible silence generator */
};

/* A plan admission's input: the store's pinned identity and its epoch (ub_store_volume), the path and
 * size the picker listed, the remembered hash if any. */
struct ub_aud_want {
 uint8_t pcm;
 uint32_t pick;
 struct ub_ai_edit edit;
 uint64_t boot,owner,token;
 uint32_t rev,load;
 int64_t position;
 struct ub_ufs_media media;
 uint32_t media_gen;
 uint64_t size;
 uint16_t path_len;
 uint8_t sha_known;
 uint8_t sha[32];
 char path[UB_AUD_PATH_MAX];
};

/* Starts the worker (its context and thread) once: 0, or -1 (nothing started, the feature stays off).
 * root: "" on the player (a directory standing for "/" in host tests); disc: the disc's mount. */
int ub_aud_io_start(struct ub_bdv_audio *a, const char *root, const char *disc);
/* The context alone, without the thread (host tests run passes themselves). */
int ub_aud_io_init(struct ub_bdv_audio *a, const char *root, const char *disc);
/* One pass (the io thread only): 1 when it did work, 0 when nothing was queued. */
int ub_aud_io_pass(struct ub_bdv_audio *a);
/* The thread's loop until *stop (tests; the player's thread never stops). */
void ub_aud_io_loop(struct ub_bdv_audio *a, const volatile int *stop);

/* Queues an admission (replacing one queued, running or unclaimed): its ticket, or 0 when the worker's
 * context does not exist. */
/* What the worker has taken since the last call, for the log: ms on a CPU, ready but waiting for one, and waiting for a disk; -1: the kernel
 * does not say. The controller's alone. */
struct ub_aud_cost { int cpu, ready, disk; };
void ub_aud_io_cost(struct ub_bdv_audio *a, struct ub_aud_cost *c);
struct ub_ai_topic;
int ub_aud_choose(struct ub_bdv_audio *,uint32_t,const struct ub_ai_topic *,int64_t);
uint32_t ub_aud_plan_post(struct ub_bdv_audio *a, const struct ub_aud_want *w);
/* The answer for ticket: 1 with *plan (one reference passed to the caller) or 0 and *why; 0 not yet, *why is
 * what it waits for: 0 nothing, 1 to 99 its file's index (percent so far);
 * A NULL plan retires this ticket, including an unfinished scan. -1 superseded (or never posted). sha: the file's first-64-KiB SHA-256 on success. */
int ub_aud_plan_take(struct ub_bdv_audio *a, uint32_t ticket, struct ub_aud_plan **plan, int *why, uint8_t sha[32]);

/* The plan slots' holds: a slot is held from its take (the admission's OPEN step, before the device is opened) to its
 * free (RECLAIM, a refused admission, a replaced or cancelled one), and while held its file's exact path (as looked up)
 * and attachment are kept beside it. seq changes at every take and every free, so equal seqs mean the same hold.
 * Taken under aud_mtx (any thread). */
struct ub_aud_hold { uint32_t seq, media_gen; uint8_t held; };
void ub_aud_holds(struct ub_bdv_audio *a, struct ub_aud_hold out[UB_AUD_PLANS]);
/* Slot's path into out (UB_AUD_PATH_MAX) while its hold is still seq: its length (0 when free), else -1. */
int ub_aud_hold_path(struct ub_bdv_audio *a, unsigned slot, uint32_t seq, uint8_t *out);
#endif
