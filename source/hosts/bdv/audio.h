/* External audio in apl_bdv (with Helper): the native state owner behind the reserve hooks.
 *
 * One struct ub_bdv_audio holds every piece of apl_bdv audio state; its leaf mutex (aud_mtx) is taken
 * last, after stock's loader and reader mutexes, never held across a stock call, a blocking syscall or a
 * wait. Reserve hooks only record under it and wake (eventfd, non-blocking).
 * Decoder lifecycle hooks drain the scalar APTS section without this mutex.
 *
 * Stock 1.82/1.85 (code addresses equal; data addresses +0xf0 in 1.85), all confirmed statically:
 * - Loader 1 opens one element per SubPlayItem (SubPitemOpenInner 0x144ad0): OpenPathInfo 0xff6a4 ->
 *   FsAllocAVBuf 0x103c34 (only while the loader has no device) -> GetSpnSize 0x104180 -> FsAvOpen
 *   0x1040a4; at most 5 elements per loader (0x145330), so the reader pool is 5.
 * - FsAvRead 0x104210 is entered holding the loader mutex (param_8 == 1), takes the loader's reader
 *   mutex, releases both across its wait and relocks loader, then reader; every cancel (0x1049ac) runs
 *   under the reader mutex and every AVBuf free (0x103694) under loader -> ... -> reader. So a commit made
 *   under both mutexes after a check cannot meet a cancel or a free.
 * - FsAvRead's callers are CacheRead 0x1460a4 (0x1463cc, 0x1467e4) and the TextST preload 0x13b536 (stock
 *   handles). CacheRead asks for whole cache segments of 0xc0000 bytes, the element's last read for a partial
 *   one, up to its free segments (<= 62): 2-3 segments after a seek or at a PlayItem of 1 s or less, 7-9 in
 *   trick play. Its unit is 4096-packet aligned after a start (CacheReleaseAll); a cached partial segment of
 *   the same element moves it to the segment's fill, on the 32-packet grid only. 0x1463cc runs only for
 *   element +0x54 == 2, which SubPitemOpenInner 0x144ad0 never sets (it sets 1). Helper serves these reads
 *   in chunks of at most one segment, split at absolute 4096-packet boundaries (ub_aud_read).
 * - The getter 0x101170 is the only source of a stream's coding, presentation and sampling at an audio
 *   start (0x109578 calls it at 0x109596, return 0x10959a); 0x133cc0 calls it for the playing stream
 *   (return 0x133e36). Index 0-based, < 32.
 *
 * Lock order (invariants): stock's loader mutex -> its reader mutex -> aud_mtx (the leaf); stock's AVL mutex ->
 * aud_mtx (the getter runs on the AVL dispatcher with it held); MMEX -> aud_mtx (API_Close's hook under 0x87700). Helper
 * takes MMEX and the AVL mutex only by trylock (mm_gate.h), never with aud_mtx held and never in a hook: the select
 * (ub_aud_select) and the AVL snapshots of the judge and the rebind run with no lock of ours, between aud_mtx sections.
 *
 * Rules (the reserve r, its binding generation bgen[r]):
 * - start call for r: starting_slot = r, start_gen = bgen[r], start_at = now, last_start_index = n_d + r; for
 *   any other index: starting_slot clears and last_start_index is that index. Writer calls only answer.
 * - an open of r in the current live load serves the binding iff (starting_slot == r and bgen[r] == start_gen) or bgen[r] ==
 *   opened_gen[r] (a continuation: window open, boundary prefetch, seek reopen); then opened_gen[r] =
 *   bgen[r] and starting_slot clears if it was r. Otherwise the reader supplies silence.
 * - starting_slot also clears 2 s after start_at without an open; never at a close or a writer call.
 * - a rebind of r needs: r not announced current, no open reader of r, starting_slot != r, r not the
 *   pending target, no deferral hold and last_start_index != n_d + r. Bump bgen[r] on rebind. Pick the first free reserve
 *   (alternation): Loader 1's open elements belong to the SubPath started last (a start toward another SubPath closes
 *   them all first, ProcessStartRequest 0x12ff98), so the other reserve is free whenever one holds open readers.
 * - last_start_index and opened_gen are invalid at every fresh load.
 *
 * The effective format (stock 1.82 = 1.85: 0x109578 configures the decoder from the getter's answer at the start
 * call, and the writer 0x133cc0 reads it again at 0x133e32 for the playing stream, cmp #0x83 at 0x133e3a; confirmed):
 * one format per reserve, snapshotted at its start call (ans[r]: the bound plan's, or LPCM 2.0/48/16 for an unbound
 * reserve) and used by the start's answer, every writer call, the reader's PMT and PES and its silence. A reader serves
 * file data only when its binding is served, the plan's format equals the answered one and the plan's generation is
 * the answered one; otherwise silence of the answered format.
 *
 * The timeline (FILL): every unit that owns PES time carries AUs. A segment's list is the file's AUs on the timeline
 * (file time + delay) plus silence AUs on the frame grid anchored at the file's time 0, inside every gap of at least
 * one frame (the delay, the file's start and end, inner gaps, a scan frontier, a reader with no data, a failed plan,
 * the rest of a segment from a damaged AU on). Silence reproduces a reference description, with the generator its
 * plan's qualified entry names: the last one this reader emitted from a validated file AU, else the first file AU to
 * the right that carries one, else the answered format's reference. Unused packet slots carry nulls
 * (including after the last PES of an EP unit and past the clip).
 *
 * Damaged AUs: the format's prepare answers +1 for an AU that fails its own integrity fields; the reader
 * re-plans that AU's segment with it and every later file AU as silence (the same for the segment's later chunks and
 * its neighbours' windows: rd->cor_lo, cor_hi; units an earlier chunk committed keep their bytes). More than eight
 * distinct damaged AUs within a minute of file time in the plan's retained history fail the plan.
 *
 * Settlement evidence (stock 1.82 = 1.85, confirmed):
 * - an Off ends Loader 1 without closing its elements: 0x115ebc calls the getter for the disc stream (0x10959a), then
 *   stop_ldr_wtr(1) 0x11235c -> LDR_Stop 0x12d630 stores state 8 under Loader 1's mutex and calls FsAvCancelRead.
 *   The loop then stores 4 (0x1325c4). Our readers stay open until a later start or the playlist's close.
 * - Loader 1 reads only in state 0x10/0x40 (0x13258a-0x132596); every stopped -> reading transition is a store of 0x10
 *   under its mutex (LDR_Start 0x12d274, LDR_Request 0x12d3d0), and a start reaches ProcessStartRequest 0x12ff98, whose
 *   FsAvSetDecryptInfo call at 0x130174 (return 0x130178: START) precedes that start's reads. */
#ifndef UB_HOSTS_BDV_AUDIO_H
#define UB_HOSTS_BDV_AUDIO_H
#include <pthread.h>
#include <stdint.h>
#include "features/audio/clip/geometry.h"
#include "features/audio/clip/mpls.h"
#include "features/audio/clip/frontier.h"
#include "features/audio/format/silence.h"
#include "features/audio/model/iface.h"
#include "hosts/bdv/mm_gate.h"
#include "hosts/bdv/audio_host.h"

#define UB_AUD_LOADS 32u
#define UB_AUD_READERS 5u                  /* stock's element limit per loader (0x145330) */
#define UB_AUD_NAMES (UB_CLIP_NAME_LAST - UB_CLIP_NAME_FIRST + 1u)
#define UB_AUD_NONE 0xffffffffu            /* no index, no generation, no load */
#define UB_AUD_DEADLINE_MS 2000u           /* a change stock has not begun; the end of a park */
/* Cap retries from the return or the first start after an observed deferral. Stock's busy loop (0x115ebc:
 * while 0x10bdf8(0) == 4) has no bound of its own. */
#define UB_AUD_DEADLINE_CAP_MS 10000u
/* Loader 1's state word (loader mutex + 0x24): the two states in which it reads (0x13258a-0x132596) */
#define UB_AUD_L1_STARTING 0x10u
#define UB_AUD_L1_READING 0x40u
#define UB_AUD_PACK_MAX 0xc0000u           /* one cache segment, 4096 packets (0x1460a4): one read chunk */
#define UB_AUD_SEG_UNITS 128u              /* units of one segment: chunks end at multiples of it */
/* CacheRead's own bound on a read: free segments * 0xc0000 (0x1460a4), and Loader n's segment table holds 62
 * (CacheReleaseAll 0x14692c sets the free count to 0x3e); stock never asks for more */
#define UB_AUD_READ_MAX (62u * UB_AUD_PACK_MAX)
#define UB_AUD_COPY_RETRY_MS 20u           /* first interruptible wait on a full AVBuf */
#define UB_AUD_COPY_MAX_MS 100u
#define UB_AUD_STAGING 0x100000u
#define UB_AUD_SEG_AUS 2048u               /* access units of one EP segment (1 s) a reader handles */
/* 24.5 Mb/s at 512 samples / 48 kHz is 32666 2/3 bytes per interval.
 * Bound the whole AU, including both PES payloads, to 32 KiB. */
#define UB_AUD_CARRY_MAX 32768u
#define UB_AUD_HANDLE_BASE 0x55410000u     /* reader handles given to stock (FsAvOpen's fd) */
#define UB_AUD_PATH_TAG "ub820-audio:"     /* OpenPathInfo's path for our clips: never a file */
#define UB_AUD_IFO_PATH 0x400u             /* an IFO reader's path buffer (0xef268 copies 0x400 bytes) */

/* stock return codes (BDROM_AVL, 0x104210 and its callers) */
#define UB_AUD_ABORT 0xa0040002u           /* "cancel reading": LoaderReadMedia re-dispatches the same request (0x132d0c) */
#define UB_AUD_PARTIAL 0xa004001au         /* CacheRead honors the committed prefix */
#define UB_AUD_ERROR 0xa0040001u           /* from FsAvRead: Loader 1 stops until its next event (running := 0, 0x132d32) */
#define UB_AUD_E_PAR 0x91000122u           /* API_Close: wrong id, nothing closed (0x66e9c) */
/* libsdl's SDL2_CopyFromUser rc when it cannot take the bytes yet (backpressure). libsdl logs nothing for it; stock's
 * wrapper 0x142f94 would log each one, so Helper calls libsdl directly */
#define UB_AUD_SDL_BUSY (-10202)

/* Without a running controller, f1_busy limits each chunk's wait for AVBuf space. Return UB_AUD_PARTIAL
 * when the 45 kHz title clock advances at least 4 s over at least 4 accepted ticks and 3 s of wall
 * time have passed. A tick is accepted only while the PCE plays (state 6, 0x89e594) and its advance is at most 2 s and at
 * most 1.25 times the wall time since the previous tick plus 0.25 s; a standing clock (pause, still) changes nothing;
 * anything else (a jump, trick play, a backward step, another PCE state) resets the anchor and both sums. */
#define UB_AUD_F1_ACC45 180000u            /* 4 s */
#define UB_AUD_F1_TICKS 4u
#define UB_AUD_F1_WALL_MS 3000u
#define UB_AUD_F1_STEP45 90000u            /* 2 s: one accepted tick advances at most this */
#define UB_AUD_PCE_PLAY 6u

/* The format layer's answer for a range it cannot describe yet (a raw scan's frontier): the range is silence, the plan
 * stays. */
#define UB_AUD_AUS_LATER (-2)
/* The default FILL margin covers repeat generators. TrueHD needs
 * UB_THD_EDGE for both the restart interval and the input ramp. */
#define UB_AUD_FILL_EDGE 9000
#define UB_AUD_SIL_BUF 0x10000u            /* the silence frames of one chunk */
/* The format's prepare returns +1 for a damaged AU. Replace the rest of that segment with silence
 * starting at that AU. Keep checking the muted file AUs as their chunks are consumed so every
 * damaged AU counts towards the plan's limit. ub_ai_damage_charge in features/audio/model/iface.h
 * tracks distinct file times across reads. */

/* Settlement without a start call of the target (no evidence that stock began the change): */
#define UB_AUD_DEFER_CAP45 1350000u        /* a deferral ends after 30 s of title time (45 kHz) ... */
#define UB_AUD_DEFER_CAP_MS 30000u         /* ... or of wall time while no clock record was ever seen */
#define UB_AUD_DEFER_POLL_MS 1000u         /* the judge samples the title clock this often during a deferral */
#define UB_AUD_SEL_RETRY_MS 250u           /* a select the gate refused is asked again after this */
/* WEDGED: start calls of one index with gaps under 1 s for 10 s of wall time, 0xb3a590 bit 28 set, no START */
#define UB_AUD_WEDGE_MS 10000u
#define UB_AUD_WEDGE_GAP_MS 1000u
#define UB_AUD_WEDGE_POLL_MS 1000u

enum { UB_AUD_LOAD_FREE = 0, UB_AUD_LOAD_LIVE = 1, UB_AUD_LOAD_DEAD = 2 };
enum { UB_AUD_H6_IDLE = 0, UB_AUD_H6_BUSY = 1 };
/* Read outcomes before the final copy check */
enum { UB_AUD_OUT_ABORT = 0, UB_AUD_OUT_DATA = 1, UB_AUD_OUT_NULLS = 2 };

/* What a select must still find at the native serialization point (MMEX held, before 0x640b4): the attempt's load
 * (cur_epoch) and its MM session (0: not known). */
struct ub_aud_fence { uint32_t epoch, mm_id; };

/* Stock's side, bound by the hooks (tests script them). Every call except now_ms and wait is made with
 * the mutexes the comment names. */
struct ub_aud_stock {
 void (*lock)(void *m);                  /* stock mutex wrappers 0x143cb4 / 0x143cd0 */
 void (*unlock)(void *m);
 void *(*loader_mutex)(uint32_t n);      /* 0xb45670 + n * 0x1b0 */
 void *(*reader_mutex)(uint32_t n);      /* 0xb3a100 + n * 0x50 */
 uint32_t (*avbuf_id)(uint32_t n);       /* 0xb3a120 + n * 0x50: -1 when freed; read under both mutexes */
 /* libsdl's SDL2_CopyFromUser (mode 2) at (seq, unit): 0 and *done, or an error */
 int (*copy)(const uint8_t *src, uint32_t avbuf, uint32_t seq, uint32_t unit, uint32_t size, uint64_t *done);
 int (*type8)(void);                     /* the current SubPath record's type byte 0xb3b686 is 8 */
 uint64_t (*now_ms)(void);               /* monotonic */
 /* sleep on fd until readable or timeout_ms (poll); a test runs its script here */
 void (*wait)(int fd, uint32_t timeout_ms);
 uint32_t (*tid)(void);
 /* Loader n's state word, loader mutex + 0x24 (0xb45844, 1.85 0xb45934 for n 1): one aligned 32-bit load, never a
  * write, without stock's mutex (the judge reads it under aud_mtx; a store it must see is ordered before it through
  * aud_mtx by the hook that follows that store) */
 uint32_t (*loader_state)(uint32_t n);
 /* the title clock: 0, the callback record's low word (45 kHz) and its record count; -1 while no record was seen
  * (ub_bdv_title_clock; relaxed, a one-record stale pair is possible) */
 int (*title_clock)(uint32_t *lo, uint32_t *tick);
 int (*mixes)(void);                     /* stock mixes secondary audio, so it decodes the main track itself (0x11e140) */
 int (*off_speed)(void);                 /* 1.3x play or fast play: stock changes the mixing state for that time only */
 uint32_t (*pce_state)(void);            /* the PCE state 0x89e594 (1.85 0x89e684): 6 plays */
 /* The AVL change state (mm_gate.h). avl_state is the snapshot under an AVL-mutex trylock: called only for a decision
  * that needs IDLE (a possible refusal after a relaxed idle reading, or a rebind), never with aud_mtx held (stock's
  * order is AVL mutex -> aud_mtx: the getter runs on the AVL dispatcher). avl_relaxed judges the same words without a lock;
  * avl_running is 0xb3a590 bit 28, relaxed. */
 enum ub_bdv_avl (*avl_state)(void);
 enum ub_bdv_avl (*avl_relaxed)(void);
 int (*avl_running)(void);
 void (*set_wedged)(int on);             /* the gate's WEDGED latch: no Helper MM request while set */
 /* Current authored destination, 0 if none here, -1 if the scope cannot be verified. */
 int (*return_to)(uint32_t epoch, uint32_t saved);
 /* The gated select: ub_bdv_mm_enter(SELECT), then API_ProcessUserEvent 0x640b4 (MM id, 0x10, keytype 1: the AUDIO key's
  * press, {stream, 0}) for the 1-based stream, then the leave. 0 and *rc the call's return, -1 when the gate refused
  * (nothing selected), 1 when the fence failed with MMEX held, just before the request (ub_aud_fence_holds: nothing
  * selected), UB_AUD_SEL_SPEED if speed changed at the fence. Never with aud_mtx held. */
 int (*select)(uint32_t stream, const struct ub_aud_fence *f, uint32_t *rc);
};

/* The format layer of a bound file. */
struct ub_aud_plan;
struct ub_aud_fmt {
 /* One AU's bytes as read (len, in the reader's staging): 0 and the bytes as the decoder takes them, in
  * place; -1 when they are not the AU the plan expects there (the plan fails: silence from then on); +1 when the AU
  * fails its own integrity fields (it and the rest of its segment become silence; the reader counts it).
  * NULL: the bytes go as read. */
 int (*prepare)(const struct ub_aud_plan *p, uint8_t *au, uint32_t len);
 /* A prepared AU's own full description: 1 and *d when it carries one (AC-3 syncinfo and BSI), else 0. NULL: every AU
  * carries the plan's ref_desc. LPCM uses the reference header for every access unit. */
 int (*desc)(const struct ub_aud_plan *p, const uint8_t *au, uint32_t len, struct ub_aud_desc *d);
};
/* A track's reserve: its own units [from, to) in memory, without a gap. The I/O worker alone extends to, gives back what lies
 * before at and closes a run it leaves. Stock's reading thread sets at and reads [at, to): what it reads never moves. */
#define UB_RES_RINGS 2u                   /* the track that plays and the next one */
#define UB_AUD_LANES 2u                   /* and a decoder for each */
#define UB_RES_BYTES 8388608u             /* 2.7 s at 24.5 Mb/s, 3.6 s of 7.1 PCM at 96 kHz, 10 s of an ordinary DTS-HD film track */
#define UB_RES_UNITS 16384u               /* 13.6 s of TrueHD */
#define UB_RES_READY 360000u              /* 4 s: stock asks up to 2.0 s past the film within a second of the select; 2 s are left for a stick that stands still */
#define UB_RES_BEHIND 22500u              /* 0.25 s: a track on its way is supplied from this much before the film's clock */
#define UB_RES_FULL 1800000u              /* 20 s: longer than a disk takes to wake; more is only more traffic */
#define UB_AUD_LEAD 27000u                /* 0.3 s: stock looks at its empty buffer every 120 ms and takes 25 ms a segment; we look every 50 ms */
#define UB_AUD_GONE_MS 10000u             /* waited for a decoder that says nothing new; silence given for lateness: lost */
#define UB_AUD_SPARE 90000u               /* 1 s: with this much in memory a track leaves every other turn to a pick */
#define UB_AUD_POOR 270000u               /* 3 s of silence in a row: the stick is too slow for this track */
#define UB_AUD_STAND_MS 1500u             /* the film stands still: it may wait for us */
#define UB_RES_TRIES 3u                   /* a pick the film has overtaken this often cannot be played here */
#define UB_RES_NONE UINT32_MAX            /* from, to: there is no run; at: the place is not known yet */
struct ub_aud_unit { uint32_t pos, timing, len; };   /* pos in ring; timing: TrueHD major << 16 | lead; len 0: timed gap, no bytes. Immutable below to. */
struct ub_aud_reserve {
 uint8_t *mem;                           /* the ring, then its first UB_AUD_CARRY_MAX bytes again: a unit is always in one piece */
 struct ub_aud_unit *unit;
 uint32_t from, to, at;                  /* unit ordinals; the run is [from, to), at the place asked for */
 uint32_t hole;                          /* the run was begun for this place; [hole, from) is empty in the file */
 uint32_t count;                         /* the track's end; UINT32_MAX: not known yet */
 uint32_t blind;                         /* the place waits is about; the way to any later one is not known either */
 uint32_t starts;                        /* how often stock has started this track; 0: not yet */
 uint32_t cuts;                          /* the controller's move count when the run began */
 uint32_t due, lead;                     /* not started yet: the place of the film by which the run has to have caught up; how far ahead of the film the
                                          * next run begins, after one that did not */
 uint32_t silent;                        /* 90 kHz: silence given in a row because the units were late */
 uint8_t owes;                           /* the worker has something to do for this track */
 uint8_t broken;                         /* the last step gained nothing: this run ends at to and nothing is owed, until stock starts anew */
 uint8_t outrun;                         /* not started yet: how often the film, playing on, was ahead of the run when it should have caught up */
 uint8_t read;                           /* stock's thread copies from the ring */
 uint8_t waits;                          /* percent of the file's index on the way to blind; 0: the way is known */
};
struct ub_aud_plan {
 struct ub_aud_reserve res;
 uint16_t ticks;                         /* one unit, 90 kHz */
 uint8_t decoded;                        /* its bytes come from the decoder process */
 uint8_t coded;                          /* and are a container's cinema track, not PCM */
 /* The title time of the plan's time 0 (90 kHz, signed): a container's
  * first audio after its first video. Every reader of the plan adds it. */
 int64_t d90;
#define UB_AUD_SHIFT(p) ((p)->d90)
 uint32_t ref;                           /* bindings, readers and the worker holding it */
 uint8_t failed;                         /* plan failed, so later requests supply silence */
 uint8_t muted;                          /* no longer needed: another change took its place, or it neither plays nor is on its way; FILL in place */
 uint8_t again;                          /* the outputs now call for the other form of this track (the worker's sink_turn) */
 struct ub_ai_damage bad;                /* damaged AU times retained by ub_ai_damage_charge */
 uint8_t pooled;                         /* the io worker's (audio_io.c): its last reference wakes RECLAIM */
 uint8_t coding, presentation, fs;       /* format reported by the stream attribute getter */
 uint32_t media_gen;                     /* the stick attachment it was admitted on */
 uint64_t size;
 uint8_t channels;                       /* the original: what its header states; PCM: what the decoder gives out */
 uint8_t substreams, objects;            /* objects: UB_AI_OBJECTS* of its first AU, a native route's */
 struct ub_thd_grid grid; /* fixed under aud_mtx at first coverage, before binding */
 int64_t end; /* exclusive 90 kHz end (0 until EOF) */
 struct ub_clip_stream st;
 /* its reference description, fixed at admission: built by its qualified entry's generator from the structure and the
  * AU the probe read it from (ub_aud_silence_ref; LPCM: the header); gen is that generator */
 struct ub_aud_desc ref_desc;
 const struct ub_aud_fmt *fmt;
 void *ctx;                              /* the format's and reader's own */
};

/* Under aud_mtx. The end on the title clock: 0 unknown, else at least 1,
 * so a known end at or before the title's start returns at once. */
static inline int64_t ub_aud_end(const struct ub_aud_plan *p) {
 return !p->end ? 0 : p->end+UB_AUD_SHIFT(p)>0 ? p->end+UB_AUD_SHIFT(p) : 1;
}
/* Under aud_mtx. The film (title time) has reached the end of a run that nothing follows, or there is no run and none comes. */
static inline int ub_aud_ran_out(const struct ub_aud_plan *p,int64_t film) {
 return p->res.broken && (p->res.to==UB_RES_NONE || film-UB_AUD_SHIFT(p)>=(int64_t)p->res.to*p->ticks);
}
/* Under aud_mtx. -1: dead, past the end, or too little before a run's end that nothing follows. 1: the sound from the film's place on
 * lies in memory, UB_RES_READY of it or all there is room for. */
static inline int ub_aud_position(const struct ub_aud_plan *p,const struct ub_aud_host *h) {
 const struct ub_aud_reserve *s=&p->res;
 int64_t x=h->core.view.x-UB_AUD_SHIFT(p);
 if (p->failed || (s->broken && s->to==UB_RES_NONE)) return -1;
 if (!h->film_known) return 0;
 if ((p->end && x>=p->end) || ub_aud_ran_out(p,h->core.view.x+UB_RES_READY)) return -1;
 if (!s->mem || (s->from && x-UB_RES_BEHIND<(int64_t)s->from*p->ticks)) return 0;   /* the worker's place, or it would begin again */
 uint32_t at=x>0 ? (uint32_t)ub_clip_div((uint64_t)x,p->ticks,NULL) : 0;
 return at>=s->from && at<=s->to && (!s->owes || (s->to-at)*p->ticks>=UB_RES_READY);
}

/* Clip k's inputs: the geometry is ub_clip_geom_make(in, out, f, base). */
struct ub_aud_seg { uint32_t in, out; uint64_t f, base; };

struct ub_aud_load {
 uint8_t state;                          /* UB_AUD_LOAD_* */
 uint8_t n_d;                            /* maximum primary count: reserves are getter indices n_d, n_d + 1 */
 uint16_t n_pi;                          /* P */
 uint32_t first;                         /* clip name of (reserve 0, PlayItem 0): first + r * P + k */
 uint32_t seq, mm_id, disc;
 uint8_t version[4];                     /* the playlist's, for the CLPIs */
 struct ub_aud_seg *seg;                 /* P entries (arena) */
};

/* An effective format: the getter's answer, how the reader's PMT and PES carry it, and the reference its silence copies
 * when nothing was emitted. */
struct ub_aud_afmt {
 uint8_t substreams;
 struct ub_thd_grid grid;
 uint8_t coding, presentation, fs;
 struct ub_clip_stream st;
 struct ub_aud_desc ref;
};
/* The format answered at reserve r's last start call, with the binding generation it was answered for. */
struct ub_aud_answer { struct ub_aud_afmt f; uint32_t gen; uint8_t valid; };

struct ub_aud_binding {
 struct ub_aud_plan *plan;               /* 0: unbound (declared TrueHD 2.0) */
 int32_t delay_ms;
};

/* First packet still owed, including between AUs. The open fixes the
 * stream headers, delay and binding generation (rd->gen; ub_aud_read drops
 * the frontier once bgen moved on). The carried AU keeps its own time and
 * both PES placements, including padding. Never point into worker staging. */
#define UB_AUD_HINT_MAX 1528u
struct ub_aud_timing {
 int64_t next;
 uint32_t room;
 uint8_t valid, silence, span;
 uint16_t delay;
};
struct ub_aud_front {
 struct ub_aud_timing timing;
 uint32_t allocation, segment, unit, ord, cc, hints;
 int64_t next_time;
 uint8_t valid, tail, genuine, blocked, later;
 struct ub_clip_au au;
 struct ub_clip_place place;
 uint8_t bytes[UB_AUD_CARRY_MAX];
 struct ub_clip_hint hint[UB_AUD_HINT_MAX];
 struct ub_thd_fifo fifo;
 int64_t eof;
};
#if defined(__arm__)
_Static_assert(sizeof(struct ub_aud_front)<=49272,"ARM audio storage must stay within 4180760 bytes");
#endif
struct ub_aud_reader {
 struct ub_aud_front *front;              /* swapped with staged only after a complete copy */
 uint8_t orphan;                          /* a failed request cannot contribute proof */
 uint8_t open, h6, cancelled, close_pending;
 uint8_t serve;                          /* the binding is served (the plan reference is held) */
 uint8_t data;                           /* serve, and the plan's format and generation are the answered ones */
 uint8_t desc_ok;                        /* desc holds the last description this reader emitted (Loader 1's thread) */
 uint8_t next_ok;                        /* next: the description the chunk being produced ends with (FsAvRead only) */
 uint8_t r;
 uint16_t k;
 uint32_t load;
 uint32_t ticket;                        /* one per chunk, never reset for the process: names the chunk that fed */
 uint32_t gen;                           /* the binding generation served */
 int64_t d90;                            /* the delay snapshot of this open (90 kHz) */
 struct ub_aud_plan *plan;
 uint32_t avbuf, alloc_gen;              /* the destination admitted (ABA check) */
 int wake_fd;
 struct ub_aud_afmt fmt;                 /* the format of every byte this reader serves (fixed at its open) */
 struct ub_aud_desc desc;                /* (FsAvRead only, like the pack): committed, published after a chunk's copy */
 struct ub_aud_desc next;                /* (FsAvRead only) staged with the chunk; a chunk not copied leaves desc as it was */
 /* (FsAvRead only) the re-plan after a damaged AU: file AUs of the timeline [cor_lo, cor_hi) are silence (the rest of that
  * AU's segment), for this segment's every chunk and its neighbours' windows; empty when cor_lo >= cor_hi */
 int64_t cor_lo, cor_hi;
};

struct ub_aud_worker { int wake_fd; };

/* Native evidence for settlement, recorded by the hooks for the unsettled attempt (the judge reads it; all under
 * aud_mtx). Every field but fed_gen is cleared at the attempt's begin and end and at every fresh load. */
struct ub_aud_evidence {
 uint32_t fed_gen[UB_CLIP_RESERVES];     /* the generation of r whose complete copy held a whole AU of its file (UB_AUD_NONE) */
 uint8_t disc_start;                     /* Off: a start call of its disc index, and no other start call, open or START of
                                          * ours since */
 uint8_t start_seen;                     /* pick: a start call of its reserve with its generation, and no other start call since */
 uint8_t started;                        /* pick: Loader 1's START of an element of its reserve after start_seen */
 uint32_t start_k;                       /* that START's segment (the PlayItem stock started at) */
};

/* The controller's attempt: one at a time, settled exactly once (ub_aud_judge). */
struct ub_aud_attempt {
 uint32_t id, settled;                   /* the newest attempt (0: none yet) and the last one ended */
 uint32_t r, gen;                        /* target reserve and the generation bound for it; r UB_AUD_NONE: Off */
 uint32_t idx;                           /* the target's getter index (stream - 1): the Off's disc stream, a pick's n_d + r */
 uint32_t k;                             /* the PlayItem the select asked for (UB_AUD_NONE: unknown) */
 uint32_t epoch;                         /* cur_epoch at the begin: the load it was made for */
 uint32_t mm_id;                         /* that load's MM session (0: none) */
 uint8_t returned;                       /* the select's return: 0 not yet, UB_AUD_RET_* */
 uint8_t called;                         /* the target received a start call during this attempt */
 uint8_t refused;                        /* the gate refused its select at least once */
 uint8_t ended;                          /* ended at its select (UB_AUD_RSN_BUSY_WEDGED, _STALE): settles
                                          * FAILED_START */
 uint64_t begun_at;                      /* the begin (a refused pick's 2 s) */
 uint64_t retry_at;                      /* a refused select is asked again from here */
 uint64_t ret_at;                        /* return time, reset by the first start after a deferral */
 uint64_t at;                            /* the deadline's anchor: the return, moved to each later start call of the target */
 /* Deferral limit on the title clock: the advance counted since the return (45 kHz) and the last record seen */
 uint64_t def_acc;
 uint32_t def_lo, def_tick;
 uint8_t def_seen;
 uint8_t deferred;                       /* stock deferred the change, so its first start call restarts the
                                          * deadline */
};
enum { UB_AUD_RET_ACCEPTED = 1, UB_AUD_RET_REFUSED = 2 };
/* The native judge's one receipt kind; the controller uses the failed plan and serving facts for every return. */
enum { UB_AUD_RCPT_SETTLED = 1 };
enum { UB_AUD_SETTLE_OK = 1, UB_AUD_SETTLE_REFUSED = 2, UB_AUD_SETTLE_MOVED = 3, UB_AUD_SETTLE_FAILED_START = 4 };
/* why a FAILED_START: BUSY the gate kept a pick's select out for 2 s; BUSY_WEDGED an Off while WEDGED; DEFERRED_TOO_LONG
 * stock deferred the change for 30 s of play; STALE its load or MM session was replaced before its select ran */
enum { UB_AUD_RSN_NONE = 0, UB_AUD_RSN_BUSY = 1, UB_AUD_RSN_BUSY_WEDGED = 2, UB_AUD_RSN_DEFERRED_TOO_LONG = 3,
       UB_AUD_RSN_STALE = 4 };
struct ub_aud_receipt {
 uint8_t kind;                           /* UB_AUD_RCPT_* */
 uint8_t outcome;                        /* UB_AUD_SETTLE_* (SETTLED) */
 uint8_t reason;                         /* UB_AUD_RSN_* (SETTLED) */
 uint8_t next_part;                      /* OK of a pick whose first served segment is past the PlayItem asked for */
 uint32_t id, r, gen;
 uint32_t k;                             /* OK of a pick: its first served segment */
};

/* Process lifetime, independent of load and arena resets. SC atomics only. */
struct ub_aud_decoder {
 uint32_t busy, inflight, generation, primary, disabled;
 uint32_t primary_epoch, overlaps, max_wait_us;
};

struct ub_bdv_audio {
 pthread_mutex_t mtx;                    /* aud_mtx: the leaf */
 struct ub_aud_decoder decoder;
 struct ub_aud_host host;
 const struct ub_aud_stock *stock;
 uint8_t ready;                          /* arena and descriptors exist */
 uint8_t inject;                         /* allow playlist composition while enabled with a fresh topic */
 uint32_t hold_mm, hold_until, hold_said; /* playlist open wait: the MM session, its deadline (ms), reasons logged; atomics */
 uint8_t closing;                        /* stock API_Close is running */
 uint8_t disc_known;                     /* present[] describes this disc */
 uint32_t disc;                          /* this disc's epoch: names resolve only for its loads */
 char disc_id[33];                       /* ub_disc_id of this epoch's disc ("": unknown) */
 uint8_t present[(UB_AUD_NAMES + 7u) / 8u];   /* names of 90000..99999 on this disc */
 uint8_t used[(UB_AUD_NAMES + 7u) / 8u];      /* names allocated in this process: never freed */
 struct ub_aud_load load[UB_AUD_LOADS];
 uint8_t disc_rate;
 uint8_t edition[16];                    /* current composed play order only */
 uint32_t n_loads, load_seq, cur;        /* cur: the load stock plays (UB_AUD_NONE) */
 uint32_t cur_epoch;                     /* bumped at every playlist open (fresh_marks): two playlists of ours or stock's
                                          * differ; stored atomically under aud_mtx, read without it by the fence */
 struct ub_aud_seg *segs;                /* arena: UB_AUD_LOADS * UB_CLIP_PI_MAX */
 struct ub_aud_binding bind[UB_CLIP_RESERVES];
 uint32_t bgen[UB_CLIP_RESERVES], opened_gen[UB_CLIP_RESERVES];
 uint8_t open_count[UB_CLIP_RESERVES];
 uint32_t starting_slot, start_gen, last_start_index;
 uint32_t start_seq;                     /* bumped by every start call of another index than the last (a native selection);
                                          * stored atomically under aud_mtx, read without it by the fence */
 uint64_t start_at;
 uint32_t pending_target;                /* the reserve of the unsettled attempt (UB_AUD_NONE) */
 struct ub_aud_answer ans[UB_CLIP_RESERVES];
 struct ub_aud_evidence ev;
 struct ub_aud_attempt att;
 /* a pick that expired while deferred: stock may still make (r, gen) current, so r keeps it until a rebind's snapshot
  * reads IDLE; a later START of it is logged */
 struct { uint32_t id, r, gen; uint8_t on, late; } held;
 /* WEDGED (start calls of idx since first, the last at last; latched: the gate holds every Helper MM request) */
 struct { uint32_t idx; uint64_t first, last; uint8_t latched, said; } wedge;
 struct ub_aud_reader rd[UB_AUD_READERS];
 struct ub_aud_front *staged;             /* one producer, as for pack */
 struct ub_aud_worker w;
 uint32_t alloc_gen;                     /* Loader 1 AVBuf allocations seen by FsAllocAVBuf */
 uint8_t avbuf_ours;                     /* Loader 1's AVBuf was allocated for our clip (no IN path) */
 uint32_t mark_tid, mark_alloc_tid;      /* OpenPathInfo -> FsAllocAVBuf -> SDL allocation on one thread */
 /* Pair the last IFO open with its size lookup on the same thread (tid 0 means no match). Stock uses a
  * stat of the reader's path (0xd13b8), so return the served size for that path only. */
 struct { uint32_t tid, size; char path[UB_AUD_IFO_PATH]; } ifo;
 uint32_t alloc1_tid, alloc1_ran;        /* thread in FsAllocAVBuf(1) and thread seen in its SDL allocation */
 int ctl_fd;                             /* wakes the controller */
 uint32_t hdmi_events;                   /* the HDMI events stock has read (0x55014), atomic */
 uint32_t disc_want, disc_done;          /* MM opens posted and answered (the io worker's disc job) */
 struct ub_aud_io *io;                   /* the io worker's context (audio_io.c); 0 until it starts */
 /* One FsAvRead at a time on Loader 1. Only CacheRead 0x1460a4 (calls at 0x1463cc and
  * 0x1467e4) reads our handles, on Loader 1's thread; FsAvRead's third caller 0x13b536 is the TextST
  * preload with a stock handle. So the pack, staging and AU tables belong to one read at a time. */
 uint8_t *staging, *pack;
 struct ub_clip_au *au;
 uint64_t *au_off;
 struct ub_clip_place *place;
 struct ub_clip_au *fau;                 /* the file's AUs around one segment (FILL's window) */
 uint64_t *fau_off;
 uint8_t *sil;                           /* au[i] is silence */
 uint8_t *silbuf;                        /* UB_AUD_SIL_BUF: the silence frames of one chunk */
 struct ub_aud_desc sil_desc[2];         /* a description read and the last one built (FsAvRead only) */
};

/* Arena and descriptors; 0, or -1 (nothing changes: the feature stays off). Idempotent. */
void ub_aud_wake(int fd);
int ub_aud_init(struct ub_bdv_audio *a, const struct ub_aud_stock *stock);

/* -- clip names and playlist loads -- */
/* The first name of an available contiguous run of n names (unused in this process, absent from this
 * disc), or UB_AUD_NONE. Reserves nothing. */
uint32_t ub_aud_names_find(struct ub_bdv_audio *a, uint32_t n);
/* Creates the load of a composed playlist (g: its clips, ub_clip_mpls_geoms) and makes it current: its
 * names (2P from first) must still be free. Returns the load index, or UB_AUD_NONE (table full, names taken:
 * nothing changes). */
uint32_t ub_aud_load_commit(struct ub_bdv_audio *a, const struct ub_clip_mpls *m, const struct ub_clip_geom *g, uint32_t first,
                           uint32_t mm_id, uint32_t playlist);
/* No free slot in the UB_AUD_LOADS table. A dead load can be reused once it is no longer current
 * and no open reader holds it. Its clip names remain reserved for the life of the process. */
int ub_aud_loads_full(struct ub_bdv_audio *a);
/* An open of a playlist we did not compose: no load is current, and every mark is fresh (also after another such
 * open: an attempt made during one playlist never takes evidence from the next). */
void ub_aud_load_none(struct ub_bdv_audio *a);
/* A clip name of this disc's loads: 1 and (load, r, k), else 0. */
int ub_aud_name_lookup(struct ub_bdv_audio *a, uint32_t clip, uint32_t *load, uint32_t *r, uint32_t *k);
/* Clip k of load l: geometry and the playlist version (0, or -1). */
int ub_aud_load_geom(struct ub_bdv_audio *a, uint32_t l, uint32_t k, struct ub_clip_geom *g, uint8_t version[4]);

/* -- IFO open and size lookup (stock 0xd13b8) -- */
/* Record the IFO open on thread tid: n bytes served for the reader's path (the path stock sizes next), or
 * n 0: nothing served, and an earlier record of tid ends. One record: a later one of any thread replaces it. */
void ub_aud_ifo_served(struct ub_bdv_audio *a, uint32_t tid, const char *path, uint32_t n);
/* Return 1 and consume the recorded size for this thread and path, else 0 to use stock's stat. */
int ub_aud_ifo_size(struct ub_bdv_audio *a, uint32_t tid, const char *path, uint32_t *n);

/* -- stream attribute getter -- */
/* Getter index idx; start: the call returns to 0x10959a. 1 and the format to answer (coding,
 * presentation, fs) when idx is a reserve of the current load, else 0 (stock's answer stands). A start call answers
 * the reserve's format now (the bound plan's, unbound: LPCM 2.0/48/16) and keeps it as the reserve's answered format;
 * every other call answers the answered format (or the format now, before the first start call). */
int ub_aud_getter(struct ub_bdv_audio *a, uint32_t idx, int start, uint8_t fmt[3]);
/* Two questions about a track that only we can answer, both by the last start call. rec: the audio number in stock's record. 1: that
 * track is starting and is ours. sub: the main audio's SubPath from now on. 1: ours leaves its SubPath and nothing takes its place. */
int ub_aud_starts(struct ub_bdv_audio *a, uint32_t rec);
int ub_aud_leaves(struct ub_bdv_audio *a, uint16_t sub);
extern uint8_t *ub_aud_bind_pts_entry1;   /* +0x18 the item's tag, +0x1c its time (45 kHz) */
int ub_aud_feed_follows(struct ub_bdv_audio *a, uint32_t getter, uint32_t discontinuity, uint8_t tag, uint32_t to, uint32_t *from);

/* -- AVBuf allocation and reader lifetime -- */
void ub_aud_alloc_avbuf(struct ub_bdv_audio *a, uint32_t loader, int ours);
/* 0 and *handle, or UB_AUD_ERROR (pool full, unknown load). */
uint32_t ub_aud_open(struct ub_bdv_audio *a, uint32_t load, uint32_t r, uint32_t k, uint32_t *handle);
int ub_aud_is_handle(struct ub_bdv_audio *a, uint32_t handle);
uint32_t ub_aud_close(struct ub_bdv_audio *a, uint32_t handle);
/* FsAvCancelRead(n): 1 when a read of ours on loader n was cancelled (stock's own is then not called). For n 1 it
 * also wakes the controller while an Off is unsettled (LDR_Stop stores state 8 before it calls this), hit or miss. */
int ub_aud_cancel(struct ub_bdv_audio *a, uint32_t n);
/* FsAvSetDecryptInfo called from ProcessStartRequest's START site (return 0x130178) for Loader 1's started element:
 * 1 when clip is a name of this disc's loads (Helper's: the original is not called), else 0. It voids an Off's
 * evidence and is a pick's OK after the pick's start call. */
int ub_aud_start(struct ub_bdv_audio *a, uint32_t clip);
/* FsAvRead for our handle; the caller holds loader n's mutex when held_loader. 0 and *ret = size once every
 * chunk is copied; UB_AUD_ABORT after a stop (cancel, close, a changed AVBuf, a park); UB_AUD_ERROR for a request
 * CacheRead never makes. Both return zero bytes. UB_AUD_PARTIAL reports complete chunks on copy failure. */
uint32_t ub_aud_read(struct ub_bdv_audio *a, uint32_t n, uint32_t handle, uint32_t size, uint32_t seq, uint32_t unit,
                     uint64_t *ret, int held_loader);

/* -- the controller's side -- */
/* Binds plan (0: unbound) with its delay to reserve r if the rules allow: 0 and the new generation in
 * *gen, else -1 (nothing changes). announced: the getter index of the stream NotifyInfo shows current (stream - 1;
 * UB_AUD_NONE: not known). The binding takes a plan reference; the old binding's is dropped. The rules include the
 * AVL snapshot reading IDLE (no stock change pending that could still make r current), taken here before aud_mtx;
 * an IDLE snapshot also ends a reserve held by an expired deferral. The controller's thread only. */
#ifdef UB_HOST_TEST
int ub_aud_rebind(struct ub_bdv_audio *a, uint32_t r, uint32_t announced, struct ub_aud_plan *plan, int32_t delay_ms,
                  uint32_t *gen);
/* The same for the first reserve (0, then 1) the rules allow, chosen and bound in one step: 0, *r and *gen, or -1
 * when none is free (the controller answers FAILED_START at once; nothing changes). */
int ub_aud_rebind_free(struct ub_bdv_audio *a, uint32_t announced, struct ub_aud_plan *plan, int32_t delay_ms, uint32_t *r,
                       uint32_t *gen);
#endif
void ub_aud_set_inject(struct ub_bdv_audio *a, int on);
/* Drops a plan reference (aud_mtx held by the caller). */
void ub_aud_plan_put_locked(struct ub_bdv_audio *a, struct ub_aud_plan *p);

/* -- settlement (the controller's thread) --
 * Only hook evidence can confirm success. A successful select return or NotifyInfo alone cannot. Evidence that
 * came before the return counts (stock's AVL thread runs independently of the select's return):
 * - REFUSED: the select returned an error;
 * - OK (pick of (r, gen)): Loader 1's START of an element of r that an open reader serves with gen, after a start call
 *   of r with gen (both after the begin);
 * - OK (Off to disc index idx): a start call of idx with no other start call, open or START of ours after it, no read
 *   of ours in flight, and either no reader of ours open or Loader 1 not in a reading state (sampled now);
 * - after a target start, allow 2 s from the return or last timely start, capped at 10 s. The first start
 *   after an observed deferral resets both limits. At expiry the result is MOVED when
 *   NotifyInfo announces another stream than the target, else FAILED_START;
 * - without a start call, check for deferral, expiry or an idle AVL snapshot (ub_aud_judge).
 * - a select the gate kept out: a pick FAILED_START BUSY 2 s after its begin; an Off while WEDGED FAILED_START
 *   BUSY_WEDGED.
 * Off OK means stock made the target disc stream current and none of ours is read or in flight; whether the disc
 * stream is audible is stock's. A continuation open of a settled (r, gen) settles nothing.
 * An attempt belongs to the load current at its begin (cur_epoch): after another load became current no start call
 * moves its deadline or counts for it. */
/* Begins an attempt to make r current with generation gen, the binding the controller just made (r UB_AUD_NONE: Off to
 * the disc stream of getter index idx, stream - 1; gen ignored; for a pick idx is ignored: the target is r's index in
 * the current load), asked at PlayItem k (UB_AUD_NONE: unknown). r is the pending target (no rebind) until it ends. Returns its id,
 * or 0 (nothing changes) while another attempt is unsettled, when gen is no longer r's binding, or when the target
 * names no stream (an Off to UB_AUD_NONE, a pick with no current load). */
uint32_t ub_aud_attempt_begin(struct ub_bdv_audio *a, uint32_t r, uint32_t gen, uint32_t idx, uint32_t k);
/* The fence of a select (no lock: the gated select reads it with MMEX held): 1 while the attempt's load, MM session
 * (mm_open, ub_bdv_mm_open_id) are still current. */
int ub_aud_fence_holds(struct ub_bdv_audio *a, const struct ub_aud_fence *f, uint32_t mm_open);
/* The attempt's synchronous select returned rc (0: stock accepted it, else refused). The deadline starts here. Clears
 * nothing else (a stale return must not end a newer start). */
void ub_aud_attempt_returned(struct ub_bdv_audio *a, uint32_t id, uint32_t rc);
/* The controller issued no select for it (its fence failed): the attempt ends without a receipt. Ignored
 * once the select returned (then only the judge ends it). */
void ub_aud_attempt_drop(struct ub_bdv_audio *a, uint32_t id);
/* The one place Helper selects a stream, on the controller's thread with no lock held: the begun attempt id's
 * target through the gated select (stock->select), its return recorded (ub_aud_attempt_returned). Lock order
 * (invariants): aud_mtx is never held across the gate, MMEX or the select (the MM worker's AVL_ChangeStreamId takes the
 * AVL mutex, and the AVL dispatcher holds that mutex while the getter takes aud_mtx); MMEX is taken only inside the gate, by
 * trylock, with nothing else held. Returns UB_AUD_SEL_DONE (the select ran), UB_AUD_SEL_BUSY (the gate refused,
 * nothing selected: ask again after UB_AUD_SEL_RETRY_MS, the judge says when; a pick still unselected 2 s after its
 * begin settles FAILED_START BUSY) or UB_AUD_SEL_ENDED (nothing to select: no such attempt waiting for its select, or
 * one ended here that settles FAILED_START at the next judge: STALE when its load or MM session was replaced, also
 * when that happened inside the gate (the fence, checked again with MMEX held before the request), BUSY_WEDGED for an
 * Off while WEDGED). */
enum { UB_AUD_SEL_SPEED = -2, UB_AUD_SEL_DONE = 0, UB_AUD_SEL_BUSY = 1, UB_AUD_SEL_ENDED = 2 };
int ub_aud_select(struct ub_bdv_audio *a, uint32_t id);
/* The judge: 1 and one receipt (the attempt's settlement, once), else 0. announced:
 * the getter index of the stream NotifyInfo shows current (UB_AUD_NONE: not known). *wake_at: the monotonic ms at which the
 * judge has news without a wake (a deadline, a deferral's clock, a select to ask again, a latched WEDGED),
 * else UINT64_MAX; the hooks wake ctl_fd for the rest. The controller's thread only, no lock held: an apparent refusal
 * takes the AVL snapshot between two aud_mtx sections and settles only if the attempt is still the same.
 *
 * If the target has had no start call in this attempt:
 * - While AVL is not IDLE (relaxed, or by the snapshot; UNKNOWN is not IDLE): no outcome, until 30 s of
 *   title time (advancing records only, at most 2 s per record; wall time while no record was ever seen) after the
 *   return: FAILED_START DEFERRED_TOO_LONG, no restore, and the reserve stays held until a rebind's snapshot reads IDLE;
 * - An IDLE snapshot immediately gives MOVED (another stream announced) or FAILED_START.
 * An attempt whose load was replaced settles at the deadline as with start calls. */
int ub_aud_judge(struct ub_bdv_audio *a, uint32_t announced, struct ub_aud_receipt *out, uint64_t *wake_at);

/* -- stock API_Close, shared with the precision source -- */
void ub_aud_close_enter(struct ub_bdv_audio *a);
/* After the original returned rc: a real Close (not E_PAR) makes this session's loads DEAD. */
void ub_aud_close_leave(struct ub_bdv_audio *a, uint32_t mm_id, uint32_t rc);

/* -- the disc (MM open) -- */
/* A new MM session: nothing composes until the io worker read this disc's clip names. */
void ub_aud_disc_post(struct ub_bdv_audio *a);
/* This disc's clip names are known (the io worker answered the newest MM open). */
int ub_aud_disc_known(struct ub_bdv_audio *a);
/* The io worker: the epoch of an MM open not answered yet, or 0. */
uint32_t ub_aud_disc_wanted(struct ub_bdv_audio *a);
/* The io worker's answer for epoch: present (0: the disc could not be read; nothing composes) and the disc's
 * ub_disc_id (0 or "": unknown). Ignored when a newer MM open was posted meanwhile. */
void ub_aud_disc_answer(struct ub_bdv_audio *a, uint32_t epoch, const uint8_t *present, const char *id);
/* 1 and the newest MM open's disc id (32 hex digits), or 0 (not answered yet, or unknown). */
int ub_aud_disc_id(struct ub_bdv_audio *a, char id[33]);

struct ub_aud_io;
#endif
