/* External audio in apl_bdv. The playlist and reserve hooks pass
 * calls through unless they refer to a playlist Helper composes, a clip from this disc's
 * loads, the file the IFO hook just served, a Helper reader or a reserve of the current load. Until the
 * controller enables injection there is no composed load. These hooks share a single struct
 * ub_bdv_audio (audio.h).
 *
 * Stock 1.82/1.85 hooked functions (same code in both builds, first 16 bytes verified):
 * IFO open 0xef268 (reader, path[0x400], mode): opens through the BD VFS (0x192c68), and on success
 *     stores the descriptor at reader+0x10410, reader at +0x10400 and +0x10404, 0 at +0x10408, the mode at
 *     +0x1040c and the path at +0x10000 (when the VFS open fails, 0xef1c0 may open another path and store
 *     that one); the IFO reader then reads and closes the descriptor with plain read()/close() when it has
 *     no VFS flag bits 25..27 (0x191c7c, 0x191bc8), as a memfd has none.
 * IFO size 0xd13b8 (path): a stat of the path through the BD VFS (0x1931cc), st_size as int64 or -1.
 *     The read length comes from it, never from the descriptor: each IFO reader (0xdad30 playlist, 0xd7010
 *     clip information, and 9 others) calls 0xef268 through 0xef2e4, copies the reader's path at +0x10000
 *     back to its own buffer and passes that to 0xd13b8 on the same thread, then reads exactly that many
 *     bytes (0xef36c). 0xdad30 accepts 1..0x96000 bytes, 0xd7010 1..0x100000. The open hook records
 *     the thread, reader path and size. The size hook returns that size once. A disc size would cut our
 *     longer composition (the parse runs out: flag 0x80, Open_PL 7, 0xb0010013) and fail our clip
 *     information, which the disc does not hold (stat -1: 0xd). Prologue push {lr}; sub sp (no PC use).
 * OpenPathInfo 0xff6a4 (clip, 0, &is_local (byte), path[0x400]) from SubPitemOpenInner 0x144ad0.
 * FsAllocAVBuf 0x103c34 (loader, is_local, out), only while the loader has no device; it calls
 *     BDROM_AVL_SDL_AllocAVBuf 0x142a78 (attr, out), which connects an IN path only when attr[4]
 *     names one (no IN path: no decryption path on Loader 1 for our clip).
 * GetSpnSize 0x104180 (path, &spn), FsAvOpen 0x1040a4 (loader, path, &fd), FsAvRead 0x104210,
 * FsAvCancelRead 0x1049ac (loader), FsAvClose 0x104120 (loader, fd), FsAvSetDecryptInfo
 *     0x104fd0 (loader, kind, ., ., ., clip): its last argument is the element's clip number (0x12f50c
 *     passes element +0x50); the call returning to 0x130178 is ProcessStartRequest's START of the element it
 *     started. FsAvSetPlayMode 0x104d7c (loader, fd, &mode) and
 *     FsAvSetSegmentType 0x1058e8 (loader, ...) both need the AVBuf's IN path, which ours lacks.
 * AVL attribute getter 0x101170 (idx, out[5]): out[2..4] = coding, presentation, sampling.
 * The select: API_ProcessUserEvent 0x640b4 (mm_id, event, keytype, data): checks mm_id against the open session
 *     (0x89e104, 1.85 0x89e1f4) and posts through call_request 0x63d40; the AUDIO key's handler 0x56cf0 makes the same
 *     call with event 0x10 and keytype 1 for the press (0 is the release, which changes nothing). Issued only by
 *     st_select, behind the MM gate. */
#include "hosts/bdv/audio.h"
#include "hosts/bdv/audio_apts.h"
#include "hosts/bdv/audio_io.h"
#include "hosts/bdv/bdv.h"
#include "features/audio/clip/clpi.h"
#include "platform/log/log.h"
#include "platform/os/payload_time.h"
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <sys/eventfd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

int (*ub_original_aud_ifo_open)(void *, void *, uint32_t);
int64_t (*ub_original_aud_ifo_size)(const char *);
uint32_t (*ub_original_aud_open_path_info)(uint32_t, uint32_t, uint8_t *, char *);
uint32_t (*ub_original_aud_fs_alloc_avbuf)(int, int, uint32_t *);
int (*ub_original_aud_sdl_alloc_avbuf)(uint32_t *, uint32_t *);
uint32_t (*ub_original_aud_get_spn_size)(const char *, uint32_t *);
uint32_t (*ub_original_aud_fs_av_open)(int, const char *, uint32_t *);
int (*ub_original_aud_fs_av_read)(int, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint64_t *, int);
uint32_t (*ub_original_aud_fs_av_cancel)(int);
uint32_t (*ub_original_aud_fs_av_close)(uint32_t, uint32_t);
uint32_t (*ub_original_aud_set_decrypt)(int, int, uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t (*ub_original_aud_set_play_mode)(int, uint32_t, uint32_t *);
uint32_t (*ub_original_aud_set_segment_type)(int, uint32_t, uint32_t, uint32_t, uint32_t);
uint32_t (*ub_original_aud_wtr_dummy)(void *);
uint32_t (*ub_original_aud_getter)(uint32_t, uint32_t *);
int (*ub_original_aud_unmixed)(void);
uint32_t (*ub_original_aud_kinds)(void);
uint32_t (*ub_original_avl_avd_open)(int);
uint32_t (*ub_original_avl_avd_close)(int);
/* Stock 1.82/1.85 API_ProcessUserEvent 0x640b4 (mm_id, event, keytype, data[2]) */
uint32_t (*ub_original_aud_user_event)(uint32_t, uint32_t, uint32_t, uint32_t *);

/* bindings (the manifest, per firmware) */
volatile const uint32_t *ub_aud_bind_avd_ids;
uint8_t *ub_aud_bind_pts_entry1;
int (*ub_aud_bind_set_pts_mode)(uint32_t, uint32_t);
void (*ub_aud_bind_lock)(void *);                 /* 0x143cb4 */
void (*ub_aud_bind_unlock)(void *);               /* 0x143cd0 */
/* libsdl.so's export, by name (both 1.82 and 1.85; apl_bdv needs libsdl.so). Stock 1.82/1.85: the wrapper
 * BDROM_AVL_SDL_CopyFromUser 0x142f94 passes exactly these ten words and only adds an ERR console and slog line for
 * every nonzero rc, which the routine backpressure answer UB_AUD_SDL_BUSY would make ~15 times a second. */
int SDL2_CopyFromUser(const void *src, uint32_t avbuf, uint32_t seq, uint32_t unit, uint64_t off, uint64_t size,
                      uint32_t mode, uint64_t *done);
int (*ub_aud_bind_vfs_open)(const char *, uint32_t);          /* 0x192c68 */
int (*ub_aud_bind_vfs_read)(int, void *, uint32_t);           /* 0x191c7c */
int (*ub_aud_bind_vfs_close)(int);                            /* 0x191bc8 */
uint8_t *ub_aud_bind_loader_mutex;                /* 0xb45670 (1.85 0xb45760), + n * 0x1b0 */
uint8_t *ub_aud_bind_reader_mutex;                /* 0xb3a100 (1.85 0xb3a1f0), + n * 0x50 */
volatile uint8_t *ub_aud_bind_avbuf_id;           /* 0xb3a120 (1.85 0xb3a210), + n * 0x50 */
volatile uint8_t *ub_aud_bind_subpath_type;       /* 0xb3b686 (1.85 0xb3b776) */
/* Stock 1.82/1.85, 0xb3a358/0xb3a448. 0x115ba4 commits the primary mode after
 * success. The requested speed at 0x105ccc can survive a refusal. */
volatile const uint32_t *ub_aud_bind_current_mode;
volatile const uint32_t *ub_aud_bind_fast13, *ub_aud_bind_trick;   /* 0xb3b714, 0xb3b718 (1.85 0xb3b804, 0xb3b808) */
void *ub_aud_bind_getter_start_ra;                /* 0x10959a: return address of the start call 0x109596 */
void *ub_aud_bind_change_ra;                      /* 0x11607c: return address of the change loop's call 0x116078 */
void *ub_aud_bind_start_ra;                       /* 0x130178: return address of ProcessStartRequest's FsAvSetDecryptInfo call 0x130174 */
void *ub_aud_bind_core_change_ra, *ub_aud_bind_core_start_ra;   /* 0x10bda8, 0x10d030: return addresses of the two calls of 0x11e140 before
                                                                * the second audio decoder's start, in a change and in a START */
volatile const uint16_t *ub_aud_bind_record_audio;   /* 0xb3b696 (1.85 0xb3b786): the audio number in stock's record */
void *ub_aud_bind_left_ra;                        /* 0x115fa0: return address of the change's call of 0x10fec8 */
volatile const uint16_t *ub_aud_bind_sub_path;    /* 0xb3b66c (1.85 0xb3b75c): the main audio's SubPath, 0xffff none */
volatile uint32_t *ub_aud_bind_loader1_use, *ub_aud_bind_writer1_use;   /* 0xb3a780, 0xb3a554 (1.85 0xb3a870, 0xb3a644): 2 not in use */
volatile const uint32_t *ub_aud_bind_pb_audio;
volatile const uint8_t *ub_aud_bind_psr1;
volatile const uint32_t *ub_aud_bind_item, *ub_aud_bind_pl;
uint32_t (*ub_aud_bind_place)(uint32_t, const uint32_t *, uint32_t *, uint32_t *);
void *ub_aud_bind_setup_ra, *ub_aud_bind_query_ra, *ub_aud_bind_total_ra;
void *ub_aud_bind_si_ra, *ub_aud_bind_item_ra, *ub_aud_bind_choice_ra;
uint32_t (*ub_aud_bind_status)(void), (*ub_aud_bind_stop)(void);
uint32_t (*ub_aud_bind_common)(uint32_t, uint32_t *);
void (*ub_aud_bind_post)(uint32_t);
#define AUD_DEFERRED (1u<<16)
#define AUD_EVENT_AUDIO 0x10u
#define AUD_KEY_PRESS 1u
#define AUD_MM_E_VK 0x910000ffu          /* BDROM_MM_E_VK (0x86db0's name for it) */

#define IFO_FD 0x10410u
#define IFO_PATH 0x10000u
#define IFO_PATH_MAX 0x400u
#define MFD_CLOEXEC_FLAG 1u
#ifdef UB_HOST_TEST
#define SYS_MEMFD_CREATE_ARM SYS_memfd_create
#else
#define SYS_MEMFD_CREATE_ARM 385       /* compat_sys_call_table[385] = sys_memfd_create, both kernels */
#endif

static struct ub_bdv_audio aud = { .mtx = PTHREAD_MUTEX_INITIALIZER, .ctl_fd = -1, .w = { .wake_fd = -1 },
                                   .rd = { [0 ... UB_AUD_READERS - 1u] = { .wake_fd = -1 } } };

static void st_lock(void *m) { ub_aud_bind_lock(m); }
static void st_unlock(void *m) { ub_aud_bind_unlock(m); }
static void *st_loader_mutex(uint32_t n) { return ub_aud_bind_loader_mutex + n * 0x1b0u; }
static void *st_reader_mutex(uint32_t n) { return ub_aud_bind_reader_mutex + n * 0x50u; }
static uint32_t st_avbuf_id(uint32_t n) { return *(volatile uint32_t *)(ub_aud_bind_avbuf_id + n * 0x50u); }
static int st_copy(const uint8_t *src, uint32_t avbuf, uint32_t seq, uint32_t unit, uint32_t size, uint64_t *done) {
 *done = 0;
 /* mode 2: libsdl's SDL2_CopyFromUser writes the segment-addressed AVBuf (kernel bufc_rw_buffer); offset 0 */
 return SDL2_CopyFromUser(src, avbuf, seq, unit, 0, size, 2u, done);
}
static int st_type8(void) { return *ub_aud_bind_subpath_type == 8u; }
/* Loader n's state word: the loader block at its mutex + 0x24 (0xb45670 + n * 0x1b0 + 0x24 = 0xb45844 for Loader 1,
 * 1.85 0xb45934; LDR_Start 0x12d274 and LDR_Stop 0x12d630 address it so). One aligned 32-bit load, never a write. */
static uint32_t st_loader_state(uint32_t n) {
 return __atomic_load_n((const uint32_t *)(const void *)(ub_aud_bind_loader_mutex + n * 0x1b0u + 0x24u), __ATOMIC_RELAXED);
}
static uint64_t st_now(void) { uint64_t t = 0; (void)ub_payload_now_ms(&t); return t; }
static uint32_t st_pce_state(void) { return ub_precision_pce_state ? __atomic_load_n(ub_precision_pce_state, __ATOMIC_RELAXED) : 0u; }

/* 0x11e140 returns 0 exactly while the mixing state (0xb3b708, 1.85 0xb3b7f8) is 1: a load and a compare */
static int st_mixes(void) { return ub_original_aud_unmixed && !ub_original_aud_unmixed(); }
static int st_off_speed(void) { return *ub_aud_bind_current_mode || *ub_aud_bind_fast13 || *ub_aud_bind_trick; }

/* Stock 1.82/1.85, confirmed: apl_bdv 0x10c460 and 0x10a94c enclose
 * every open and close, including cleanup. Each successful channel holds
 * the HCM mapping (libavd 0x29162b56, 0x29162632). A primary open
 * writes ids[0] at 0x10c4cc. Only table handles with audio are usable
 * (0x292336ac, 0x2915d490), regardless of the primary's channel number. */
static uint32_t decoder_id(void) {
 if (!ub_aud_bind_avd_ids || !ub_original_avl_avd_open || !ub_original_avl_avd_close) return 0;
 uint32_t id = __atomic_load_n(ub_aud_bind_avd_ids, __ATOMIC_SEQ_CST);
 return (id & ~0x23u) == 0x41564400u ? id : 0;
}

#ifndef UB_APTS_WAIT
#define UB_APTS_WAIT() ((void)usleep(200))
#endif
#ifndef UB_APTS_NOW
#define UB_APTS_NOW ub_payload_now_us
#endif
static void decoder_drain(struct ub_aud_decoder *g) {
 if (!__atomic_load_n(&g->inflight, __ATOMIC_SEQ_CST)) return;
 uint64_t start, end;
 int failed = UB_APTS_NOW(&start);
 while (__atomic_load_n(&g->inflight, __ATOMIC_SEQ_CST)) UB_APTS_WAIT();
 uint32_t us = failed || UB_APTS_NOW(&end) || end < start || end-start >= UINT32_MAX ?
               UINT32_MAX : (uint32_t)(end-start);
 uint32_t seen = __atomic_load_n(&g->max_wait_us, __ATOMIC_SEQ_CST);
 while (us > seen && !__atomic_compare_exchange_n(&g->max_wait_us, &seen, us, 0,
                                                   __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {}
}

/* Keep the collision bit through the last exit. Comparing serials alone
 * misses a second hook that finishes between busy++ and generation++.
 * Only the first entrant can propose a new witness. Publish it by the
 * same CAS that releases an uncontested section to readers. */
#define DECODER_OVERLAP (1u << 31)
static void decoder_release(struct ub_aud_decoder *g, uint32_t depth, uint32_t serial, int arm) {
 uint32_t previous = __atomic_load_n(&g->primary_epoch, __ATOMIC_SEQ_CST);
 if (depth == 1) {
  uint32_t id = decoder_id();
  if (arm && id) {
   __atomic_store_n(&g->primary, id, __ATOMIC_SEQ_CST);
   __atomic_store_n(&g->primary_epoch, serial, __ATOMIC_SEQ_CST);
  } else if (id != __atomic_load_n(&g->primary, __ATOMIC_SEQ_CST))
   __atomic_store_n(&g->primary, 0, __ATOMIC_SEQ_CST);
 }
 uint32_t busy = __atomic_load_n(&g->busy, __ATOMIC_SEQ_CST), next;
 do {
  if (busy != 1) {
   __atomic_store_n(&g->primary, 0, __ATOMIC_SEQ_CST);
   if (depth == 1) __atomic_store_n(&g->primary_epoch, previous, __ATOMIC_SEQ_CST);
  }
  next = (busy & ~DECODER_OVERLAP) == 1 ? 0 : (busy-1) | DECODER_OVERLAP;
 } while (!__atomic_compare_exchange_n(&g->busy, &busy, next, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
}

static uint32_t decoder_call(int channel, int closing, uint32_t (*original)(int)) {
 struct ub_aud_decoder *g = &aud.decoder;
 int saved = errno;
 /* SC pairs with inflight then busy below. Either the reader backs out
  * once or the original waits for its last load. Never serialize stock
  * calls against each other. No controller lock under a hook. */
 uint32_t depth = __atomic_add_fetch(&g->busy, 1, __ATOMIC_SEQ_CST);
#ifdef UB_APTS_BUSY
 UB_APTS_BUSY();
#endif
 uint32_t serial = __atomic_add_fetch(&g->generation, 1, __ATOMIC_SEQ_CST);
 if (!serial) __atomic_store_n(&g->disabled, 1, __ATOMIC_SEQ_CST);
 if (depth != 1) __atomic_add_fetch(&g->overlaps, 1, __ATOMIC_SEQ_CST);
 if (!channel || depth != 1) __atomic_store_n(&g->primary, 0, __ATOMIC_SEQ_CST);
 decoder_drain(g);
 errno = saved;
 uint32_t rc = original ? original(channel) : 4u;
 saved = errno;
 decoder_release(g, depth, serial, !channel && !closing && !rc);
 errno = saved;
 return rc;
}

uint32_t ub_hook_avl_avd_open(int channel) { return decoder_call(channel, 0, ub_original_avl_avd_open); }
uint32_t ub_hook_avl_avd_close(int channel) { return decoder_call(channel, 1, ub_original_avl_avd_close); }

uint32_t ub_bdv_apts_gate(void) {
 struct ub_aud_decoder *g = &aud.decoder;
 uint32_t serial = __atomic_load_n(&g->generation, __ATOMIC_SEQ_CST);
 if (!serial || __atomic_load_n(&g->busy, __ATOMIC_SEQ_CST)) return 0;
 uint32_t id = __atomic_load_n(&g->primary, __ATOMIC_SEQ_CST);
 return id && id == decoder_id() && !__atomic_load_n(&g->disabled, __ATOMIC_SEQ_CST) &&
        !__atomic_load_n(&g->busy, __ATOMIC_SEQ_CST) &&
        serial == __atomic_load_n(&g->generation, __ATOMIC_SEQ_CST) ? serial : 0;
}

/* An idle snapshot for the controller and diagnostics. The serial brackets
 * the fields, so a whole close/reopen between loads is also rejected. */
int ub_bdv_apts_status(struct ub_apts_status *out) {
 struct ub_aud_decoder *g = &aud.decoder;
 uint32_t serial = __atomic_load_n(&g->generation, __ATOMIC_SEQ_CST);
 if (__atomic_load_n(&g->busy, __ATOMIC_SEQ_CST)) return 0;
 struct ub_apts_status s = {
  .generation=serial, .primary=__atomic_load_n(&g->primary, __ATOMIC_SEQ_CST),
  .primary_epoch=__atomic_load_n(&g->primary_epoch, __ATOMIC_SEQ_CST),
  .disabled=__atomic_load_n(&g->disabled, __ATOMIC_SEQ_CST),
  .overlaps=__atomic_load_n(&g->overlaps, __ATOMIC_SEQ_CST),
  .max_wait_us=__atomic_load_n(&g->max_wait_us, __ATOMIC_SEQ_CST)
 };
 if (s.disabled || s.primary != decoder_id()) s.primary = 0;
#ifdef UB_APTS_STATUS_LOADED
 UB_APTS_STATUS_LOADED();
#endif
 if (__atomic_load_n(&g->busy, __ATOMIC_SEQ_CST) ||
     serial != __atomic_load_n(&g->generation, __ATOMIC_SEQ_CST)) return 0;
 *out = s;
 return 1;
}

static int decoder_enter(uint32_t serial) {
 struct ub_aud_decoder *g = &aud.decoder;
 __atomic_add_fetch(&g->inflight, 1, __ATOMIC_SEQ_CST);
#ifdef UB_APTS_ENTER
 UB_APTS_ENTER();
#endif
 if (serial && ub_bdv_apts_gate() == serial) return 1;
 __atomic_sub_fetch(&g->inflight, 1, __ATOMIC_SEQ_CST);
 return 0;
}
static int decoder_leave(uint32_t serial) {
 int valid = ub_bdv_apts_gate() == serial;
 __atomic_sub_fetch(&aud.decoder.inflight, 1, __ATOMIC_SEQ_CST);
 return valid;
}


/* Stock 1.82/1.85, confirmed: libavd mode 1 selects four words at
 * 0x2917b896, loads at 0x2917b8b6 and masks at 0x2917b8c6. Calling
 * the getter itself would take the channel mutex at 0x2917b85c. */
#ifndef UB_APTS_ADDRESS
#define UB_APTS_ADDRESS(a) ((uintptr_t)(a))
#endif
struct ub_ac_sample ub_bdv_apts_read(struct ub_ac_life life, int64_t at, int trick) {
 struct ub_ac_sample s = {.life=life, .at=at, .trick=!!trick};
 struct ub_aud_decoder *g = &aud.decoder;
 if (!life.binding || !decoder_enter(life.gate)) return s;
 uint32_t id = __atomic_load_n(&g->primary, __ATOMIC_SEQ_CST);
 if (id) {
  uintptr_t addr = UB_APTS_ADDRESS(0x40023400u + (id & 3u) * 0x1600u);
  s.pts = *(volatile const uint32_t *)addr & 0xfffffff0u;
  addr = UB_APTS_ADDRESS(0x40022070u + (id & 3u) * 0x1600u);   /* BUFSTATUSA, bit 8: nothing left (libavd 0x29137200, 1.82 = 1.85) */
  s.empty = *(volatile const uint32_t *)addr >> 8 & 1u;
 }
 s.valid = decoder_leave(life.gate) && id;
 if (s.valid) {
  s.play = st_pce_state() == 6;
  s.valid = ub_precision_pce_state && !ub_bdv_title_clock(&s.title, &s.record) && s.record;
 }
 return s;
}

static void st_set_wedged(int on) { ub_bdv_mm_set_wedged(on); }
/* The one select of Helper, behind the MM gate (mm_gate.h): with MMEX held by trylock, the slot free, the AVL snapshot
 * IDLE, no WEDGED latch and the guard patch in place, exactly one request, then the leave on every path.
 * Stock's AUDIO key (0x56cf0) calls through the slot 0x89e164 (1.85 0x89e254), where MMEX's install 0x87a14 puts the
 * wrapper 0x877a4: lock MMEX, call 0x640b4, on 0 run 0x87e28 (QuickJump mode 0x89e458 := 100, 1.85 0x89e548), unlock,
 * answer 0 for BDROM_MM_E_VK 0x910000ff. Ours calls 0x640b4 itself (MMEX is already held: the wrapper's blocking lock
 * would wait on ourselves), and so differs in two ways: E_VK is mapped to 0 here as the wrapper does; the QuickJump
 * reset is not done (stock's state, never written by Helper: a QuickJump mode stays on after a Helper select).
 * With MMEX held, just before the request, the fence is checked again (atomic loads only: aud_mtx is never taken under
 * MMEX): a load committed, a session reopened or a native selection made since the controller checked under aud_mtx
 * makes the stream index another playlist's or the restore obsolete, so nothing is requested (1). */
#ifndef UB_AUD_SELECT_TIME
#define UB_AUD_SELECT_TIME ub_payload_now_us
#endif
static int st_select(uint32_t stream, const struct ub_aud_fence *f, uint32_t *rc) {
 uint32_t data[2] = { stream, 0 }, id;
 if (!aud.host.selection || !ub_original_aud_user_event || ub_bdv_mm_enter(UB_BDV_MM_SELECT)) return -1;
 id = ub_bdv_mm_open_id();
 if (id && !ub_aud_fence_holds(&aud, f, id)) { ub_bdv_mm_leave(); return 1; }
 if (id) {
  uint64_t at;
  int running = __atomic_load_n(&aud.host.running,__ATOMIC_ACQUIRE) != AH_NEW;
  if (running && aud.host.grant.from.binding && aud.stock->off_speed()) {
   ub_bdv_mm_leave();
   return UB_AUD_SEL_SPEED;
  }
  if (running &&
      (UB_AUD_SELECT_TIME(&at) || !ub_ah_claim(&aud,stream,id,at))) {
   const struct ub_ac_grant *g = &aud.host.grant;
   int follow = g->binding && !g->from.binding && ub_aud_fence_holds(&aud,f,id) &&
                !__atomic_load_n(&aud.host.permit,__ATOMIC_ACQUIRE);
   ub_bdv_mm_leave();
   return follow ? -1 : 1;
  }
  /* MMEX serializes all viewer submissions with this one, including our
   * returns. Only an explicit refusal before PB can be retried. */
  uint64_t call = (uint64_t)f->epoch<<32 | aud.host.grant.from.stream<<8 | stream;
  __atomic_store_n(&aud.host.call,call,__ATOMIC_RELEASE);
  *rc = ub_original_aud_user_event(id, AUD_EVENT_AUDIO, AUD_KEY_PRESS, data);
  if (__atomic_exchange_n(&aud.host.call,0,__ATOMIC_ACQ_REL) & AUD_DEFERRED) {
   ub_bdv_mm_leave();
   return -1;
  }
  if (*rc == AUD_MM_E_VK) *rc = 0;
 }
 ub_bdv_mm_leave();
 return id ? 0 : -1;
}
static void st_wait(int fd, uint32_t ms) {
 struct pollfd p = { fd, POLLIN, 0 };
 (void)poll(&p, 1, (int)(ms > 0x7fffffffu ? 0x7fffffffu : ms));
}
/* not a tail call: linux44_check reads the number at each call site of syscall() */
static uint32_t st_tid(void) { long t = syscall(SYS_gettid); return t > 0 ? (uint32_t)t : 0u; }

static int return_to(uint32_t epoch, uint32_t saved);
static const struct ub_aud_stock stock = { .lock = st_lock, .unlock = st_unlock, .loader_mutex = st_loader_mutex,
                                           .reader_mutex = st_reader_mutex, .avbuf_id = st_avbuf_id, .copy = st_copy,
                                           .type8 = st_type8, .now_ms = st_now, .wait = st_wait, .tid = st_tid,
                                           .loader_state = st_loader_state, .title_clock = ub_bdv_title_clock,
                                           .pce_state = st_pce_state, .mixes = st_mixes, .off_speed = st_off_speed, .avl_state = ub_bdv_avl_state,
                                           .avl_relaxed = ub_bdv_avl_relaxed, .avl_running = ub_bdv_avl_running,
                                           .set_wedged = st_set_wedged, .return_to = return_to, .select = st_select };

struct ub_bdv_audio *ub_bdv_audio(void) { return &aud; }
void ub_ah_announce(uint32_t stream) {
 if (!ub_ah_running(&aud.host)) return;
 pthread_mutex_lock(&aud.mtx);
 if (stream > 32) stream = 0;
 if (aud.host.facts.announced != stream) {
  ub_ah_changed(&aud.host);
  aud.host.facts.announced = stream;
 }
 ub_aud_wake(aud.ctl_fd);
 pthread_mutex_unlock(&aud.mtx);
}
/* Passive startup does not allocate the reader arena or enable playlist composition. */
int ub_bdv_audio_init(void) {
 /* A passive observer owns only its existing controller wake. Leave the
  * reserve hooks unarmed and never start optical or stick work. */
 if (!aud.host.selection) {
  aud.ctl_fd = eventfd(0,EFD_NONBLOCK|EFD_CLOEXEC);
  if (aud.ctl_fd < 0) return -1;
  aud.cur = aud.last_start_index = UB_AUD_NONE;
  aud.stock = &stock;
  return 0;
 }
 if (ub_aud_init(&aud, &stock)) return -1;
 if (!ub_aud_io_start(&aud, "", "/mnt/odd")) return 0;
 __atomic_store_n(&aud.ready, 0, __ATOMIC_RELEASE);  /* no worker: every hook is the original again */
 return -1;
}
void ub_bdv_audio_close_enter(void) { ub_aud_close_enter(&aud); }
void ub_bdv_audio_close_leave(uint32_t mm_id, uint32_t rc) { ub_aud_close_leave(&aud, mm_id, rc); }

static int ready(void) { return __atomic_load_n(&aud.ready, __ATOMIC_ACQUIRE); }

/* ---------------------------------------------------------------- names in paths */

/* ".../<dir>/NNNNN.<ext>": the clip or playlist number, or -1 */
static long ifo_number(const char *path, const char *dir, const char *ext) {
 size_t n = strnlen(path, IFO_PATH_MAX), d = strlen(dir);
 long v = 0;
 int i;
 if (n == IFO_PATH_MAX || n < d + 12u || memcmp(path + n - 5, ext, 5) || path[n - 11] != '/' ||
     memcmp(path + n - 11 - d, dir, d) || (n > d + 11u && path[n - 12 - d] != '/'))
  return -1;
 for (i = 0; i < 5; i++) {
  char c = path[n - 10 + i];
  if (c < '0' || c > '9') return -1;
  v = v * 10 + (c - '0');
 }
 return v;
}

static int token_clip(const char *p, uint32_t *clip) {
 size_t t = sizeof UB_AUD_PATH_TAG - 1u;
 uint32_t v = 0, i;
 if (!p || strncmp(p, UB_AUD_PATH_TAG, t)) return 0;
 for (i = 0; i < 5; i++) {
  if (p[t + i] < '0' || p[t + i] > '9') return 0;
  v = v * 10u + (uint32_t)(p[t + i] - '0');
 }
 if (p[t + 5]) return 0;
 *clip = v;
 return 1;
}

/* ---------------------------------------------------------------- IFO open */

/* bytes into a new memfd positioned at 0, or -1 */
static int memfd_of(const uint8_t *b, uint32_t n) {
 uint32_t done = 0;
 int fd = (int)syscall(SYS_MEMFD_CREATE_ARM, "ub820-audio", MFD_CLOEXEC_FLAG);
 if (fd < 0) return -1;
 while (done < n) {
  ssize_t w = write(fd, b + done, n - done);
  if (w < 0 && errno == EINTR) continue;
  if (w <= 0) { close(fd); return -1; }
  done += (uint32_t)w;
 }
 if (lseek(fd, 0, SEEK_SET) != 0) { close(fd); return -1; }
 return fd;
}

/* The original's success path with fd in place of its VFS descriptor (0xef268). */
static void ifo_install(void *reader, const void *path, uint32_t mode, int fd) {
 uint8_t *r = reader;
 memcpy(r + IFO_PATH, path, IFO_PATH_MAX);
 *(int *)(r + IFO_FD) = fd;
 /* the buffer cursors point at the reader itself (a 32-bit address on the player) */
 *(uint32_t *)(r + IFO_FD - 0x10u) = (uint32_t)(uintptr_t)reader;
 *(uint32_t *)(r + IFO_FD - 0x0cu) = (uint32_t)(uintptr_t)reader;
 *(uint32_t *)(r + IFO_FD - 0x08u) = 0;
 *(uint32_t *)(r + IFO_FD - 0x04u) = mode;
}

/* 0 and *served (the bytes in the memfd: at most UB_CLIP_CLPI_MAX, 0xd7010's limit), or -1 */
static int serve_clpi(void *reader, void *path, uint32_t mode, uint32_t clip, uint32_t *served) {
 uint32_t l, r, k, n = 0;
 struct ub_clip_geom g;
 uint8_t version[4], *b;
 int fd = -1;
 if (!ub_aud_name_lookup(&aud, clip, &l, &r, &k) || ub_aud_load_geom(&aud, l, k, &g, version)) return -1;
 b = malloc(ub_clip_clpi_size(&g));
 if (b && !ub_clip_clpi_compose(&g, version, b, ub_clip_clpi_size(&g), &n)) fd = memfd_of(b, n);
 free(b);
 if (fd < 0) return -1;
 ifo_install(reader, path, mode, fd);
 *served = n;
 return 0;
}

/* the playlist's own reasons (enum ub_clip_refusal, in order), then the IFO open hook's */
static const char *const reasons[] = { "ok", "malformed", "subpath type", "3D/SS", "audio count changes at seamless join", "audio full",
                                       "too many parts", "still part", "part geometry", "size", "no disc audio", "names",
                                       "read", "loads", "disc", "allocation", "memfd" };
/* H1_DISC: an MM open whose disc the io worker has not listed yet (its clip names unknown) */
enum { H1_NAMES = UB_CLIP_R_END, H1_READ, H1_LOADS, H1_DISC, H1_ALLOC, H1_MEMFD, H1_REASONS = (int)(sizeof reasons / sizeof *reasons) };
_Static_assert(H1_MEMFD + 1 == H1_REASONS, "one log word per refusal reason");

/* Each pair is the authored count and incoming connection. Keep even a
 * partial parse distinguishable from silence. At most 16 lines per list. */
static void part_log(long pl, const struct ub_clip_mpls *m, const char *result) {
 if (!m || !m->counts_known) {
  ub_log_line("bdv","audio: pl=%05ld P=? M=? n/cc=? result=%s",pl,result);
  return;
 }
 for (unsigned first=0; ; first+=16) {
  char pairs[16*7+1] = {0};
  unsigned k = first, at = 0;
  for (; k < m->parsed && k < first+16; k++) {
   int n = snprintf(pairs+at,sizeof pairs-at,"%s%u/%u",k==first?"":",",m->pi[k].n_audio,m->pi[k].cc);
   if (n < 0 || (unsigned)n >= sizeof pairs-at) return;
   at += (unsigned)n;
  }
  ub_log_line("bdv","audio: pl=%05ld P=%u M=%u k=%u n/cc=%s%s result=%s",pl,m->n_pi,m->n_sp,first,
              pairs,k==m->parsed && k<m->n_pi ? (k?",...?":"?") : "",result);
  if (k == m->parsed) break;
 }
}

/* The disc's playlist through a separate stock VFS open: 0 and its bytes, or -1. */
static int read_playlist(const char *path, uint32_t mode, uint8_t *b, uint32_t *n) {
 int fd = ub_aud_bind_vfs_open(path, mode), got;
 *n = 0;
 if (fd < 0) return -1;
 do {
  got = ub_aud_bind_vfs_read(fd, b + *n, UB_CLIP_MPLS_MAX - *n);
  if (got > 0) *n += (uint32_t)got;
 } while (got > 0 && *n < UB_CLIP_MPLS_MAX);
 /* one more byte than stock reads (0xdad30) is a playlist we cannot hold whole */
 if (got > 0) { uint8_t extra; got = ub_aud_bind_vfs_read(fd, &extra, 1) ? -1 : 0; }
 ub_aud_bind_vfs_close(fd);
 return got < 0 ? -1 : 0;
}

/* stock's rc, with the original's errno (it runs with the caller's, entry); *served: the bytes in the memfd now at
 * reader+0x10410 (at most UB_CLIP_MPLS_MAX, 0xdad30's limit, by eligibility), or 0 when the reader holds stock's
 * own descriptor */
static int compose_mpls(void *reader, void *path, uint32_t mode, long number, uint32_t mm_id, int entry, uint32_t *served,
                        uint32_t waited) {
 struct ub_clip_mpls *m = malloc(sizeof *m);
 struct ub_clip_geom *g = malloc(sizeof *g * UB_CLIP_PI_MAX);
 uint8_t *src = malloc(UB_CLIP_MPLS_MAX), *dst = 0;
 uint32_t n = 0, out = 0, first = UB_AUD_NONE, l = UB_AUD_NONE, i;
 int why = H1_READ, rc = 0, fd = -1, composed = 0, err = 0;
 const struct ub_clip_mpls *parsed = NULL;
 if (!m || !g || !src) { why = H1_ALLOC; goto refuse; }
 if (read_playlist(path, mode, src, &n)) goto refuse;
 parsed = m;
 why = ub_clip_mpls_parse(src, n, m);
 if (!why) why = ub_clip_mpls_eligible(m);
 if (!why && ub_clip_mpls_geoms(m, g)) why = UB_CLIP_R_PI_GEOM;
 if (!why && ub_aud_loads_full(&aud)) why = H1_LOADS;
 if (why) goto refuse;
 first = ub_aud_names_find(&aud, 2u * m->n_pi);
 if (first == UB_AUD_NONE) { why = ub_aud_disc_known(&aud) ? H1_NAMES : H1_DISC; goto refuse; }
 dst = malloc(ub_clip_mpls_composed_size(m));
 if (!dst) { why = H1_ALLOC; goto refuse; }
 why = ub_clip_mpls_compose(src, m, first, dst, ub_clip_mpls_composed_size(m), &out);
 if (why) goto refuse;
 fd = memfd_of(dst, out);
 if (fd < 0) { why = H1_MEMFD; goto refuse; }
 errno = entry;
 rc = ub_original_aud_ifo_open(reader, path, mode);
 err = errno;
 if (rc) { part_log(number,m,"stock open"); goto done; }
 /* the names are reserved only now, after the whole admission: a refusal here leaves stock's playlist */
 l = ub_aud_load_commit(&aud, m, g, first, mm_id, (uint32_t)number);
 if (l == UB_AUD_NONE) { why = ub_aud_loads_full(&aud) ? H1_LOADS : ub_aud_disc_known(&aud) ? H1_NAMES : H1_DISC; goto refuse_opened; }
 /* The parser checked every PlayItem length. Never retain a pointer
  * into the playlist beyond the hook. */
 struct ub_ai_clip order[UB_CLIP_PI_MAX];
 uint8_t edition[16];
 for (i = 0; i < m->n_pi; i++) {
  const struct ub_clip_pi *pi = m->pi+i;
  order[i] = (struct ub_ai_clip){.in=pi->in,.out=pi->out,.cc=pi->cc};
  memcpy(order[i].name,src+pi->off+2,5);
 }
 if (ub_ai_edition(order,m->n_pi,edition)) {
  pthread_mutex_lock(&aud.mtx);
  if (aud.cur == l) { memcpy(aud.edition,edition,16); aud.disc_rate=m->rate; }
  pthread_mutex_unlock(&aud.mtx);
 }
 ub_aud_bind_vfs_close(*(int *)((uint8_t *)reader + IFO_FD));
 *(int *)((uint8_t *)reader + IFO_FD) = fd;
 fd = -1;
 composed = 1;
 *served = out;
 part_log(number,m,"composed");
 ub_log_line("bdv", "audio: playlist %05ld composed: load %u, %u parts, up to %u disc audio streams, names %u..%u, waited %u ms",
             number, (unsigned)l, (unsigned)m->n_pi, (unsigned)m->n_max, (unsigned)first,
             (unsigned)(first + 2u * m->n_pi - 1u), (unsigned)waited);
 for (i = 0; i < m->n_pi; i++)
  ub_log_line("bdv", "audio: part %u in %u out %u cc %u", (unsigned)i, (unsigned)m->pi[i].in, (unsigned)m->pi[i].out,
              (unsigned)m->pi[i].cc);
 goto done;
refuse:
 errno = entry;
 rc = ub_original_aud_ifo_open(reader, path, mode);
 err = errno;
refuse_opened:
 if (why < 0 || why >= H1_REASONS) why = UB_CLIP_R_MALFORMED;
 part_log(number,parsed,reasons[why]);
 ub_log_line("bdv", "audio: playlist %05ld not served (%s)", number, reasons[why]);
done:
 if (!composed) ub_aud_load_none(&aud);
 if (fd >= 0) close(fd);
 free(dst);
 free(src);
 free(g);
 free(m);
 /* the original's errno reaches stock unchanged (the hook restores the caller's when we served) */
 errno = err;
 return rc;
}

/* The first playlist of an apl_bdv (the film after HOME and Resume) opens before the payload's thread exists. With
 * selection only, a playlist open of an MM session starts that thread and waits, at most UB_AUD_HOLD_MS from the
 * session's first open, while the audio side is coming and cannot compose yet. Before ready() only the path, the MM
 * words, the bootstrap and atomics are touched; no Helper lock is held while waiting. Stock's nearest timer is 60 s. */
#ifndef UB_AUD_HOLD_WAIT
#define UB_AUD_HOLD_WAIT() ((void)usleep(10000))
#endif
#ifndef UB_AUD_HOLD_NOW
#define UB_AUD_HOLD_NOW ub_payload_now_us
#endif
#define UB_AUD_HOLD_MS 3000u
static int composable(uint32_t mm_id) {
 return ready() && __atomic_load_n(&aud.inject, __ATOMIC_ACQUIRE) &&
        (!ub_ah_running(&aud.host) || mm_id == __atomic_load_n(&aud.host.disc_mm, __ATOMIC_ACQUIRE));
}
static int audio_coming(void) {   /* the thread in flight or up, the host not stopping */
 uint8_t s = __atomic_load_n(&aud.host.running, __ATOMIC_ACQUIRE);
 return s == AH_STARTING || s == AH_RUNNING || (s == AH_NEW && ub_bdv_source_started());
}
static uint32_t hold_open(uint32_t mm_id) {
 uint64_t now;
 if (UB_AUD_HOLD_NOW(&now)) return 0;
 uint32_t t0 = (uint32_t)ub_clip_div(now, 1000u, NULL), ms = t0;   /* no 64-bit division in the payload */
 if (__atomic_load_n(&aud.hold_mm, __ATOMIC_ACQUIRE) != mm_id) {   /* deadline before session: a racing first open */
  __atomic_store_n(&aud.hold_until, t0+UB_AUD_HOLD_MS, __ATOMIC_RELEASE);   /* at worst restarts it once */
  __atomic_store_n(&aud.hold_said, 0u, __ATOMIC_RELEASE);
  __atomic_store_n(&aud.hold_mm, mm_id, __ATOMIC_RELEASE);
 }
 uint32_t until = __atomic_load_n(&aud.hold_until, __ATOMIC_ACQUIRE);
 while ((int32_t)(until-ms) > 0 && audio_coming() && !composable(mm_id)) {
  UB_AUD_HOLD_WAIT();
  if (UB_AUD_HOLD_NOW(&now)) break;
  ms = (uint32_t)ub_clip_div(now, 1000u, NULL);
 }
 return ms-t0;
}
/* A playlist passed through, said once per MM session and reason ("stopped": the audio side will not come). */
static void not_served(long number, uint32_t mm_id, unsigned why, uint32_t waited) {
 static const char *const said[] = {"starting", "stopped", "other session", "no engage", "disc not listed"};
 if (__atomic_load_n(&aud.hold_mm, __ATOMIC_ACQUIRE) == mm_id &&
     (__atomic_fetch_or(&aud.hold_said, 1u << why, __ATOMIC_ACQ_REL) & 1u << why)) return;
 ub_log_line("bdv", "audio: playlist %05ld not served (audio side not ready: %s, waited %u ms)", number, said[why], waited);
}

int ub_hook_aud_ifo_open(void *reader, void *path, uint32_t mode) {
 long number = -1;
 uint32_t mm_id = 0, served = 0, waited = UINT32_MAX;
 int saved = errno, rc, err;
 if (path && ub_bdv_audio_selected() && (number = ifo_number(path, "PLAYLIST", ".mpls")) >= 0 &&
     (mm_id = ub_bdv_mm_open_id())) {
  ub_bdv_audio_bootstrap();
  waited = hold_open(mm_id);
 }
 if (!ready() || !path) {
  if (waited != UINT32_MAX) not_served(number, mm_id, audio_coming() ? 0u : 1u, waited);
  errno = saved;
  return ub_original_aud_ifo_open(reader, path, mode);
 }
 number = ifo_number(path, "CLIPINF", ".clpi");
 if (number >= 0 && !serve_clpi(reader, path, mode, (uint32_t)number, &served)) {
  rc = 0;
 } else if ((number = ifo_number(path, "PLAYLIST", ".mpls")) < 0) {
  rc = ub_original_aud_ifo_open(reader, path, mode);
 } else if (mm_id = ub_bdv_mm_open_id(), !__atomic_load_n(&aud.inject, __ATOMIC_ACQUIRE) || !mm_id ||
            (ub_ah_running(&aud.host) && mm_id != __atomic_load_n(&aud.host.disc_mm,__ATOMIC_ACQUIRE))) {
  if (waited != UINT32_MAX)   /* never a silent pass-through with selection */
   not_served(number, mm_id, ub_ah_running(&aud.host) ? (mm_id != __atomic_load_n(&aud.host.disc_mm,__ATOMIC_ACQUIRE) ? 2u :
              ub_aud_disc_known(&aud) ? 3u : 4u) : audio_coming() ? 0u : 1u, waited);
  ub_aud_load_none(&aud);
  errno = saved;
  rc = ub_original_aud_ifo_open(reader, path, mode);
 } else {
  rc = compose_mpls(reader, path, mode, number, mm_id, saved, &served, waited == UINT32_MAX ? 0 : waited);
 }
 err = errno;
 /* the size stock asks for next on this thread: ours for the reader's path, or the disc's */
 ub_aud_ifo_served(&aud, aud.stock->tid(), (const char *)reader + IFO_PATH, rc ? 0u : served);
 /* the original's errno reaches stock unchanged; a file we served leaves the caller's */
 errno = !rc && served ? saved : err;
 return rc;
}

/* ---------------------------------------------------------------- IFO size */

int64_t ub_hook_aud_ifo_size(const char *path) {
 uint32_t n;
 if (ready() && path && ub_aud_ifo_size(&aud, aud.stock->tid(), path, &n)) return (int64_t)n;
 return ub_original_aud_ifo_size(path);
}

/* ---------------------------------------------------------------- clip path, AVBuf and packet count */

uint32_t ub_hook_aud_open_path_info(uint32_t clip, uint32_t b, uint8_t *is_local, char *path) {
 uint32_t l, r, k, tid;
 if (!ready()) return ub_original_aud_open_path_info(clip, b, is_local, path);
 tid = aud.stock->tid();
 if (!ub_aud_name_lookup(&aud, clip, &l, &r, &k)) {
  __atomic_compare_exchange_n(&aud.mark_tid, &tid, 0u, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
  return ub_original_aud_open_path_info(clip, b, is_local, path);
 }
 memcpy(path, UB_AUD_PATH_TAG, sizeof UB_AUD_PATH_TAG - 1u);
 for (k = 0, l = clip; k < 5; k++) {
  uint32_t q = (uint32_t)ub_clip_div(l, 10u, &r);
  path[sizeof UB_AUD_PATH_TAG - 1u + 4u - k] = (char)('0' + r);
  l = q;
 }
 path[sizeof UB_AUD_PATH_TAG + 4u] = 0;
 *is_local = 1;
 /* the FsAllocAVBuf that may follow on this thread is for our clip */
 __atomic_store_n(&aud.mark_tid, tid, __ATOMIC_RELEASE);
 return 0;
}

/* FsAllocAVBuf 0x103c34 allocates (and then calls SDL AllocAVBuf 0x142a78) only when the loader's
 * cached kind differs (it frees the old AVBuf first, 0x103694); else it keeps the AVBuf it has. SDL may hand
 * back the id it just freed. Detect allocation by the nested SDL call, since the id may stay the same. */
uint32_t ub_hook_aud_fs_alloc_avbuf(int loader, int is_local, uint32_t *out) {
 uint32_t tid, rc;
 int ours, ran;
 if (!ready() || loader != 1) return ub_original_aud_fs_alloc_avbuf(loader, is_local, out);
 tid = aud.stock->tid();
 ours = __atomic_load_n(&aud.mark_tid, __ATOMIC_ACQUIRE) == tid;
 if (ours) __atomic_store_n(&aud.mark_alloc_tid, tid, __ATOMIC_RELEASE);
 __atomic_store_n(&aud.alloc1_ran, 0u, __ATOMIC_RELEASE);
 __atomic_store_n(&aud.alloc1_tid, tid, __ATOMIC_RELEASE);
 rc = ub_original_aud_fs_alloc_avbuf(loader, is_local, out);
 __atomic_store_n(&aud.alloc1_tid, 0u, __ATOMIC_RELEASE);
 ran = __atomic_load_n(&aud.alloc1_ran, __ATOMIC_ACQUIRE) == tid;
 if (ours) {
  __atomic_store_n(&aud.mark_alloc_tid, 0u, __ATOMIC_RELEASE);
  /* the mark served this allocation: a later FsAllocAVBuf(1) without an OpenPathInfo first (AVL_SetTitleType
   * 0xf64e0 -> 0x12cd60) is stock's own */
  __atomic_compare_exchange_n(&aud.mark_tid, &tid, 0u, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
 }
 if (!rc && ran) ub_aud_alloc_avbuf(&aud, 1, ours);
 return rc;
}

int ub_hook_aud_sdl_alloc_avbuf(uint32_t *attr, uint32_t *out) {
 uint32_t copy[7], tid;
 if (ready()) {
  tid = aud.stock->tid();
  if (__atomic_load_n(&aud.alloc1_tid, __ATOMIC_ACQUIRE) == tid) __atomic_store_n(&aud.alloc1_ran, tid, __ATOMIC_RELEASE);
 }
 if (!ready() || !attr || __atomic_load_n(&aud.mark_alloc_tid, __ATOMIC_ACQUIRE) != aud.stock->tid())
  return ub_original_aud_sdl_alloc_avbuf(attr, out);
 memcpy(copy, attr, sizeof copy);
 copy[4] = (uint32_t)(uintptr_t)"";             /* no IN path: memory-fed, never decrypted */
 return ub_original_aud_sdl_alloc_avbuf(copy, out);
}

uint32_t ub_hook_aud_get_spn_size(const char *path, uint32_t *spn) {
 uint32_t clip, l, r, k;
 uint8_t version[4];
 struct ub_clip_geom g;
 if (!ready() || !token_clip(path, &clip)) return ub_original_aud_get_spn_size(path, spn);
 if (!ub_aud_name_lookup(&aud, clip, &l, &r, &k) || ub_aud_load_geom(&aud, l, k, &g, version)) return UB_AUD_ERROR;
 *spn = UB_CLIP_UNIT_PACKETS * g.units;
 return 0;
}

/* ---------------------------------------------------------------- reader and playback hooks */

uint32_t ub_hook_aud_fs_av_open(int loader, const char *path, uint32_t *fd) {
 uint32_t clip, l, r, k, tid;
 if (!ready() || !token_clip(path, &clip)) return ub_original_aud_fs_av_open(loader, path, fd);
 /* FsAvOpen ends SubPitemOpenInner's sequence for our clip. Clear the OpenPathInfo mark even
  * when the loader already had a device and skipped FsAllocAVBuf. */
 tid = aud.stock->tid();
 __atomic_compare_exchange_n(&aud.mark_tid, &tid, 0u, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
 if (loader != 1 || !ub_aud_name_lookup(&aud, clip, &l, &r, &k)) return UB_AUD_ERROR;
 return ub_aud_open(&aud, l, r, k, fd);
}

int ub_hook_aud_fs_av_read(int n, uint32_t fd, uint32_t size, uint32_t size_hi, uint32_t seq, uint32_t unit, uint64_t *ret,
                           int held_loader) {
 if (!ub_aud_is_handle(&aud, fd)) return ub_original_aud_fs_av_read(n, fd, size, size_hi, seq, unit, ret, held_loader);
 /* CacheRead never asks for 4 GiB or more (its bound is 62 segments): ERROR, which stock does not repeat */
 if (size_hi) { *ret = 0; return (int)UB_AUD_ERROR; }
 return (int)ub_aud_read(&aud, (uint32_t)n, fd, size, seq, unit, ret, (uint8_t)held_loader == 1u);
}

uint32_t ub_hook_aud_fs_av_cancel(int n) {
 if (ub_aud_cancel(&aud, (uint32_t)n)) return 0;
 return ub_original_aud_fs_av_cancel(n);
}

uint32_t ub_hook_aud_fs_av_close(uint32_t n, uint32_t fd) {
 if (!ub_aud_is_handle(&aud, fd)) return ub_original_aud_fs_av_close(n, fd);
 return ub_aud_close(&aud, fd);
}

uint32_t ub_hook_aud_set_decrypt(int n, int kind, uint32_t c, uint32_t d, uint32_t e, uint32_t clip) {
 uint32_t l, r, k;
 /* START: ProcessStartRequest 0x12ff98 calls it at 0x130174 for the element it started, on Loader 1's thread before
  * that start's first read; every other caller (next element 0x12f54a/0x12f9e6, boundary 0x133650, dependent view
  * 0x130b76/0x1339b6, TextST 0x13b42c) is not a start */
 if (n == 1 && ((uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1) == (uintptr_t)ub_aud_bind_start_ra) {
  if (ub_aud_start(&aud, clip)) return 0;
 } else if (n == 1 && ub_aud_name_lookup(&aud, clip, &l, &r, &k)) {
  /* it runs for the next element before that element is current (0x12f50c): decided by the clip number */
  return 0;
 }
 return ub_original_aud_set_decrypt(n, kind, c, d, e, clip);
}

uint32_t ub_hook_aud_set_play_mode(int n, uint32_t fd, uint32_t *mode) {
 if (n == 1 && ub_aud_is_handle(&aud, fd)) return 0;
 return ub_original_aud_set_play_mode(n, fd, mode);
}

uint32_t ub_hook_aud_set_segment_type(int n, uint32_t b, uint32_t c, uint32_t d, uint32_t e) {
 if (n == 1 && ready() && __atomic_load_n(&aud.avbuf_ours, __ATOMIC_ACQUIRE)) return 0;
 return ub_original_aud_set_segment_type(n, b, c, d, e);
}

/* ---------------------------------------------------------------- AUDIO */

/* 0x10bdf8 (decoder) in stock's change loop: a busy answer (4) is repeated without end under the AVL mutex, any other failure
 * drops the change (0x1162ee). So busy becomes 2 ("cannot change audio") after 5 s, or 1 s when our track has stalled or the
 * last change ended so: read before stock's own start call clears it, kept from the first busy answer on. No lock, no wait. */
uint32_t (*ub_original_aud_change)(int);
uint32_t ub_aud_change_answer(struct ub_bdv_audio *a, int quick, uint32_t rc) {
 struct ub_aud_host *h = &a->host;
 uint64_t t = a->stock->now_ms();
 if (rc != 4) h->busy_at = 0;
 else if (!h->busy_at) { h->busy_at = t; h->busy_ms = quick ? 1000 : 5000; }
 if (rc != 4 || t - h->busy_at < h->busy_ms) return rc;
 h->busy_at = 0;
 __atomic_store_n(&h->facts.refused, 1, __ATOMIC_RELEASE);
 if (a->ctl_fd >= 0) ub_aud_wake(a->ctl_fd);
 return 2;
}
uint32_t ub_hook_aud_change(int n) {
 int ours = !n && ready() && ((uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1) == (uintptr_t)ub_aud_bind_change_ra;
 int quick = ours && (__atomic_load_n(&aud.host.quick, __ATOMIC_ACQUIRE) || __atomic_load_n(&aud.host.facts.refused, __ATOMIC_ACQUIRE));
 uint32_t rc = ub_original_aud_change(n);
 int saved = errno;
 if (ours) rc = ub_aud_change_answer(&aud, quick, rc);
 errno = saved;
 return rc;
}

/* Stock 1.82/1.85: only playback sees the extra primary. The disc's
 * choice, secondary combinations, Java events and resume image stay native. */
uint32_t (*ub_original_aud_list)(uint32_t,uint32_t,uint32_t,uint32_t,uint8_t *);
uint32_t (*ub_original_aud_count)(uint32_t,uint32_t,uint32_t,uint32_t,uint8_t *);
uint32_t (*ub_original_aud_attr)(uint32_t,uint32_t,uint32_t,uint8_t *);
uint32_t (*ub_original_aud_sub)(int16_t *,void *);
uint32_t (*ub_original_aud_pce_change)(uint32_t,uint32_t);
uint32_t (*ub_original_aud_pb)(uint32_t *);
void (*ub_original_aud_set)(uint32_t *);
void (*ub_original_aud_mm)(const uint32_t *);
void (*ub_original_aud_play)(uint32_t,const uint32_t *);

static uint64_t projection(void) { return __atomic_load_n(&aud.host.projection,__ATOMIC_ACQUIRE); }
static uint32_t playlist(uint64_t s) { return ub_ah_playlist(s); }
static uint32_t discs(uint64_t s) { return ub_ah_discs(s); }
static uint32_t output(uint64_t s) { return (s & 3) ? discs(s)+(s & 3) : 0; }
static int reserve(uint64_t s, uint32_t x) { return discs(s) && x-discs(s)-1u < 2; }
/* Stock 1.82/1.85 pins the sole playlist during playback and SI (0xd4950,
 * 0xd34dc). The controller reads outside that scope and checks its epoch. */
static uint32_t parts(uint64_t s) { return ub_ah_parts(&aud.host,s); }
static uint32_t authored(uint64_t s, uint32_t k) { return ub_ah_authored(&aud.host,s,k); }
static int return_to(uint32_t epoch, uint32_t saved) {
 return ub_ah_return_to(&aud.host,projection(),epoch,saved,ub_aud_bind_pl,ub_aud_bind_item,ub_aud_bind_psr1);
}
static void cap_audio(uint64_t s, uint32_t pl, uint32_t pi, uint8_t *n) {
 if (!discs(s) || pl != playlist(s)) return;
 uint32_t limit = authored(s,pi);
 if (*n > limit) *n = (uint8_t)limit;
}
#define AUD_CALLER ((uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1)
uint32_t ub_hook_aud_list(uint32_t c,uint32_t l,uint32_t pl,uint32_t pi,uint8_t *b) {
 uintptr_t ra = AUD_CALLER;
 uint32_t rc = ub_original_aud_list(c,l,pl,pi,b);
 if (ra == (uintptr_t)ub_aud_bind_si_ra || ra == (uintptr_t)ub_aud_bind_item_ra) cap_audio(projection(),pl,pi,b+1);
 return rc;
}
/* Use stock's location resolver for marks and time (1.82/1.85 0xbfe88). */
static void logical(uint64_t s,uint32_t pl,uint32_t kind,uint32_t pi,uint32_t off,uint8_t *b) {
 if (kind != 1) {
  uint32_t at[4] = {kind-1,0,pi,off}, start;
  if (ub_aud_bind_place(pl,at,&pi,&start)) { b[1] = 0; return; }
 }
 cap_audio(s,pl,pi,b+1);
}
uint32_t ub_hook_aud_count(uint32_t pl,uint32_t kind,uint32_t pi,uint32_t off,uint8_t *b) {
 uintptr_t ra = AUD_CALLER;
 uint32_t rc = ub_original_aud_count(pl,kind,pi,off,b);
 uint64_t s = projection();
 if (!rc && discs(s) && pl == playlist(s)) {
  if (parts(s)) {
   if (ra != (uintptr_t)ub_aud_bind_total_ra) logical(s,pl,kind,pi,off,b);
  } else if (ra == (uintptr_t)ub_aud_bind_choice_ra) cap_audio(s,pl,pi,b+1);
 }
 return rc;
}
/* Stock 1.82/1.85: 0xc51fa validates a row even if it ignores the status.
 * Only 0xb9452 builds the playback table. Zero there clears PB (0xb9476). */
uint32_t (*ub_original_aud_rows)(uint32_t,uint32_t,uint32_t,uint32_t,uint8_t *);
uint32_t ub_hook_aud_rows(uint32_t pl,uint32_t kind,uint32_t pi,uint32_t off,uint8_t *b) {
 uintptr_t ra = AUD_CALLER;
 uint32_t rc = ub_original_aud_rows(pl,kind,pi,off,b);
 uint64_t s = projection();
 if (discs(s) && pl == playlist(s) && parts(s)) {
  if (ra == (uintptr_t)ub_aud_bind_query_ra) logical(s,pl,kind,pi,off,b);
  if (!rc && ra == (uintptr_t)ub_aud_bind_setup_ra && !output(s) && !authored(s,pi)) b[1] = 0;
 }
 return rc;
}
uint32_t ub_hook_aud_attr(uint32_t id,uint32_t pl,uint32_t pi,uint8_t *b) {
 uint32_t rc = ub_original_aud_attr(id,pl,pi,b);
 uint64_t s = projection();
 if (!rc && discs(s) && parts(s)) {
  /* Stock 1.82/1.85 0x98fe4 uses the active PL (0xbee18), not the argument. */
  if (*ub_aud_bind_pl == playlist(s) && (id == 2 || (id == 3 && !output(s) && !authored(s,pi)))) {
   cap_audio(s,playlist(s),pi,b+10);
   if (!b[10]) b[6] = b[7] = b[8] = 0;
  }
 } else if (!rc && id == 2) cap_audio(s,pl,pi,b+10);
 return rc;
}
uint32_t ub_hook_aud_sub(int16_t *q,void *ctx) {
 uint64_t s = projection();
 int16_t i = q[10], n = (s>>7)&255;
 if (!discs(s) || ((uint8_t *)q)[5]!=0x32 || (uint16_t)q[8]!=playlist(s) || i<n) return ub_original_aud_sub(q,ctx);
 if (!n) { q[0]=q[1]=-1; return 0; }
 q[10]=n+2;   /* the first missing row: stock's title information for BD-J (SI) then gives its own answer */
 uint32_t rc = ub_original_aud_sub(q,ctx);
 q[10]=i;
 return rc;
}

/* 0xbb4e4 takes ten words by pointer. The caller still needs the original
 * primary to commit PSR1, even when it restarts the same PlayItem. */
void ub_hook_aud_set(uint32_t *p) {
 uint64_t s = projection();
 if (!output(s) && !reserve(s,p[0])) { ub_original_aud_set(p); return; }
 uint32_t copy[10];
 memcpy(copy,p,sizeof copy);
 copy[0] = output(s) ? output(s) : 255;
 ub_original_aud_set(copy);
}

static uint32_t physical(uint64_t s,uint32_t *change,uint32_t slot,int viewer) {
 uint32_t epoch = s>>32;
 /* The getter can run before return. Only the viewer leaves a departure
  * mark. Do not clear the next load's mark on a late refusal. */
 if (viewer) __atomic_store_n(&aud.host.mark,epoch,__ATOMIC_RELEASE);
 uint32_t rc = ub_original_aud_pb(change);
 if (!rc) {
  uint64_t next = (s & ~UINT64_C(3)) | slot;
  if (__atomic_compare_exchange_n(&aud.host.projection,&s,next,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE) && slot)
   __atomic_compare_exchange_n(&aud.host.mark,&epoch,0,0,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED);
 } else if (viewer) __atomic_compare_exchange_n(&aud.host.mark,&epoch,0,0,__ATOMIC_ACQ_REL,__ATOMIC_RELAXED);
 return rc;
}

/* 0x93e7a -> 0xc5028 is the sole caller of 0xbab58, under the API
 * mutex. Mode 0 includes secondary audio, mode 1 only the primary. */
uint32_t ub_hook_aud_pb(uint32_t *p) {
 uint64_t s = projection();
 if (!discs(s)) return ub_original_aud_pb(p);
 if (parts(s) && p[0] < 2 && p[1] > authored(s,*ub_aud_bind_item)) return 0xb0010002u;
 if (aud.host.program) {
  if (p[1] > discs(s)) return 0xb0010002u;
  if (output(s)) {
   if (p[0] == 1) return 0;
   uint32_t secondary[3] = {2,0,p[2]};
   return ub_original_aud_pb(secondary);
  }
 }
 return physical(s,p,0,output(s) && !aud.host.program && !__atomic_load_n(&aud.host.call,__ATOMIC_ACQUIRE));
}

/* 0x8b18c holds the API lock across 0x93c6c. PCE ids 1 and 2 are the
 * disc's interpreters, 3 is MM. A stopped SetStream is for the next
 * title (0xa5b9c -> 0xa5aec), so only PB checks a live program target.
 * The MM walk must still skip every non-disc row before stock stores it. */
uint32_t ub_hook_aud_pce_change(uint32_t id,uint32_t x) {
 uint64_t s = projection(), call = id==3 ? __atomic_load_n(&aud.host.call,__ATOMIC_ACQUIRE) : 0;
 if (call && ((call>>32)!=(s>>32) || (uint8_t)call!=x)) return 0xb0010004u;
 if (!discs(s)) return ub_original_aud_pce_change(id,x);
 int program = id==1 || id==2, crossed = 0;
 if (id==3 && parts(s)) {
  uint32_t k = *ub_aud_bind_item, n = authored(s,k);
  crossed = call && (*ub_aud_bind_pl != playlist(s) || k >= parts(s) || (x <= discs(s) && x > n) ||
                     (!n && !reserve(s,(uint8_t)(call>>8))));
  /* With no authored row the walk cannot get back to a current 0 or 255. */
  if (!call && !n) return output(s) ? 0 : 0xb0010002u;
  if (!call && x > n && x <= discs(s)) return 0xb0010006u;
 }
 if (id==3 && !call && reserve(s,x)) return x==output(s) ? 0 : 0xb0010006u;
 if (call && (crossed || *ub_aud_bind_pb_audio != (uint8_t)(call>>8) || (reserve(s,x) && st_pce_state()!=6))) {
  if (crossed || (reserve(s,x) && (uint8_t)(call>>8)<=discs(s)))
   __atomic_compare_exchange_n(&aud.host.call,&call,call|AUD_DEFERRED,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
  return 0xb0010004u;
 }
 if (id==3 && (reserve(s,x) || (output(s) && x && x<=discs(s) && *ub_aud_bind_psr1==x))) {
  /* Stock's same-number request does not reach PB. It still has to
   * leave an external output. A physical-only change posts normal type 2. */
  switch (ub_aud_bind_status()) {
   case 0: break;
   case 2: return 0;
   case 4: return 0xb0010006u;
   case 1: case 3: return 0xb0010004u;
   default: return 0xb0010005u;
  }
  uint32_t pos[6], rc = ub_aud_bind_common(id,pos);
  if (rc) return rc;
  if (ub_aud_bind_stop()) return 0;
  uint32_t change[3] = {1,x,0}, slot = reserve(s,x) ? x-discs(s) : 0;
  rc = physical(s,change,slot,!call);
  if (!rc) ub_aud_bind_post(2);
  return rc;
 }
 aud.host.program = program;
 uint32_t rc = ub_original_aud_pce_change(id,x);
 aud.host.program = 0;
 return rc;
}

static void declared_audio(uint8_t *b) {
 b[0]=UB_CLIP_DECL_CODING; b[1]=UB_CLIP_DECL_PRESENTATION; b[2]=UB_CLIP_DECL_FS;
}
#define AUD_LANG ((uint32_t)UB_CLIP_DECL_LANG[0]<<16 | (uint32_t)UB_CLIP_DECL_LANG[1]<<8 | UB_CLIP_DECL_LANG[2])
/* MM alone receives these copies. 0xaeb48 and 0xaf1b4 build the
 * records before the callback lock, from the disc's logical choice. */
void ub_hook_aud_mm(const uint32_t *p) {
 uint32_t x = output(projection());
 if (!x || p[0]!=2) { ub_original_aud_mm(p); return; }
 uint32_t m[0x120/4];
 memcpy(m,p,sizeof m);
 m[1]=x; m[2]=m[4]=AUD_LANG;
 declared_audio((uint8_t *)(m+3));
 ub_original_aud_mm(m);
}
void ub_hook_aud_play(uint32_t pl,const uint32_t *p) {
 uint64_t s = projection();
 if (!output(s) || p[0]!=6 || pl!=playlist(s)) { ub_original_aud_play(pl,p); return; }
 uint32_t m[0x330/4];
 memcpy(m,p,sizeof m);
 m[0x2e8/4]=output(s); m[0x94/4]=AUD_LANG;
 declared_audio((uint8_t *)m+0x56);
 declared_audio((uint8_t *)m+0x90);
 ub_original_aud_play(pl,m);
}

/* 0x55014 (app): stock's thread for the HDMI transmitter takes the next event, one call per event; 0: an event was
 * read. Every kind counts: what the outputs take is asked for, never read out of the event. Atomics and a wake only. */
uint32_t (*ub_original_hdmi_event)(void *);
uint32_t ub_hook_hdmi_event(void *app) {
 uint32_t rc = ub_original_hdmi_event(app);
 if (!rc) {
  int saved = errno;
  __atomic_add_fetch(&aud.hdmi_events, 1u, __ATOMIC_RELEASE);
  if (ready()) ub_aud_wake(aud.w.wake_fd);
  errno = saved;
 }
 return rc;
}

/* ---------------------------------------------------------------- stream attribute getter */

uint32_t ub_hook_aud_getter(uint32_t idx, uint32_t *out) {
 uint32_t rc = ub_original_aud_getter(idx, out);
 uint8_t fmt[3];
 /* the start call is the one at 0x109596; the writer (0x133e32) and the slideshow branch only read */
 int start = ((uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1) == (uintptr_t)ub_aud_bind_getter_start_ra;
 /* a failed stock call (rc != 0) answers nothing and changes no start bookkeeping */
 int saved = errno;
 if (rc == 0 && ub_aud_getter(&aud, idx, start, fmt)) {
  out[2] = fmt[0];
  out[3] = fmt[1];
  out[4] = fmt[2];
 }
 errno = saved;
 return rc;
}

/* ---------------------------------------------------------------- the second decoder and the second video layer
 * Stock 1.82 and 1.85, confirmed. At these places both run on the AVL thread inside stock's own call. The caller comes first, before
 * ready() and aud_mtx: both functions have other callers, and the I/O thread asks the original of the first (st_mixes). Whatever is not known
 * is stock's way. */
static int called_from(const void *ra, const void *site) { return ((uintptr_t)ra & ~(uintptr_t)1) == (uintptr_t)site; }

/* 0x11e140, "nothing is mixed into the main track", decides at two of its nine callers whether stock starts its second audio decoder for a
 * TrueHD track's AC-3 core. Ours has none, and libavd's watch would end the film's second video layer after 5 s without data. So "no"
 * there, an answer stock knows, for our track. The other seven ask about mixing and hear the truth. */
int ub_hook_aud_unmixed(void) {
 const void *ra = __builtin_return_address(0);
 if ((called_from(ra, ub_aud_bind_core_change_ra) || called_from(ra, ub_aud_bind_core_start_ra)) && ready() &&
     ub_aud_starts(&aud, *ub_aud_bind_record_audio)) return 0;
 return ub_original_aud_unmixed();
}
/* 0x10fec8 runs in a change (0x115ebc) when the new record is in, before stock compares what each stream comes from. While Loader 1 counts
 * as in use, "no SubPath" (0xffff) equals the number of an entry that is empty; what lies in the main path has 0x100. So the empty PiP entry
 * makes stock stop the second channel, and with it the film's second video layer. Stock writes "not in use" itself a few calls later
 * (0x11235c), and nothing but that compare reads the two words before. */
uint32_t ub_hook_aud_kinds(void) {
 uint32_t rc = ub_original_aud_kinds();
 if (called_from(__builtin_return_address(0), ub_aud_bind_left_ra) && ready() && ub_aud_leaves(&aud, *ub_aud_bind_sub_path)) {
  *ub_aud_bind_loader1_use = 2u;
  *ub_aud_bind_writer1_use = 2u;
 }
 return rc;
}

/* Loader 1's feed limit, PTS_TABLE[1]: the hardware feeds the second path 2.0 s past this time of the PlayItem with this tag
 * (0x134058). With the entry's lock held, as the decoder's report writes it (0x105ecc): kept as it was when the setter fails. */
static int pts_limit(uint8_t *entry, uint8_t tag, uint32_t pts) {
 if (ub_aud_bind_set_pts_mode(1, pts)) return 0;
 *(volatile uint8_t *)(entry + 0x18) = tag;
 *(volatile uint32_t *)(entry + 0x1c) = pts;
 return 1;
}
/* A decoder that ran dry reports nothing, so the limit follows the film too: never lowered, never another item's, not once
 * stock has started or cancelled a read since the clock was read (entry lock before aud_mtx). 1: raised, from *from. */
int ub_aud_feed_follows(struct ub_bdv_audio *a, uint32_t getter, uint32_t discontinuity, uint8_t tag, uint32_t to, uint32_t *from) {
 uint8_t *entry = ub_aud_bind_pts_entry1;
 if (!entry || !ub_aud_bind_set_pts_mode) return 0;
 st_lock(entry);
 *from = *(volatile uint32_t *)(entry + 0x1c);
 pthread_mutex_lock(&a->mtx);
 int raise = a->host.facts.getter == getter && a->host.facts.discontinuity == discontinuity;
 pthread_mutex_unlock(&a->mtx);
 raise = raise && *(volatile uint8_t *)(entry + 0x18) == tag && to > *from && pts_limit(entry, tag, to);
 st_unlock(entry);
 return raise;
}
/* Stock 1.82/1.85: CNT (0x136f2e) skips SML's PTS reset
 * (0x136ee8, 0x13765c). Both reach WriterSendDummyPacket at 0x1378f0.
 * A cached AVBuf alone cannot identify the current element (0x144ad0).
 * The writer serializes the element. Only take the callback's lock (0x105ecc). */
uint32_t ub_hook_aud_wtr_dummy(void *wtr) {
 const uint8_t *w = wtr;
 uint8_t *entry = ub_aud_bind_pts_entry1;
 if (ready() && entry && ub_aud_bind_set_pts_mode && w && *(const uint32_t *)w == 1 &&
     __atomic_load_n(&aud.avbuf_ours, __ATOMIC_ACQUIRE)) {
  uint32_t kind = *(const uint32_t *)(w + 0x1f0);
  const uint8_t *elem;
  int saved = errno;
  memcpy(&elem, w + 0x130, sizeof elem);
  if ((kind == 2 || kind == 3) && elem &&
      *(const uint32_t *)(elem + 0x58) - UB_AUD_HANDLE_BASE < UB_AUD_READERS) {
   st_lock(entry);
   uint8_t tag = w[0x1d6];
   uint32_t in = *(const uint32_t *)(w + 0x140);
   if (entry[0x18] != tag) (void)pts_limit(entry, tag, in);
   st_unlock(entry);
  }
  errno = saved;
 }
 return ub_original_aud_wtr_dummy(wtr);
}
