/* External audio in apl_bdv: the native state owner (audio.h). No '/' or '%' (payload code). */
#include "hosts/bdv/audio.h"
#include "platform/log/log.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <unistd.h>

#define LOCK(a) pthread_mutex_lock(&(a)->mtx)
#define UNLOCK(a) pthread_mutex_unlock(&(a)->mtx)

/* The format of an unbound reserve: LPCM 2.0, 48 kHz, 16 bit (BD coding 0x80, stream_id 0xbd with its 4-byte header). */
static void unbound_fmt(struct ub_aud_afmt *f) {
 memset(f, 0, sizeof *f);
 f->coding = UB_AUD_LPCM_CODING;
 f->presentation = 3;                       /* stereo */
 f->fs = 1;                                 /* 48 kHz */
 f->st = (struct ub_clip_stream){ .stream_type = UB_AUD_LPCM_CODING, .sid = 0xbd, .ext = 0, .priv_len = 4 };
 memcpy(f->st.priv, ub_aud_lpcm_default, 4);
 ub_aud_lpcm_desc(ub_aud_lpcm_default, &f->ref);
}
static void plan_fmt(const struct ub_aud_plan *p, struct ub_aud_afmt *f) {
 memset(f, 0, sizeof *f);
 f->coding = p->coding;
 f->presentation = p->presentation;
 f->fs = p->fs;
 f->st = p->st;
 f->ref = p->ref_desc;
 f->grid = p->grid;
 f->substreams = p->substreams;
}
/* fmt_of(r): the format of r's binding now (aud_mtx held). */
static void fmt_of(const struct ub_bdv_audio *a, uint32_t r, struct ub_aud_afmt *f) {
 if (a->bind[r].plan) plan_fmt(a->bind[r].plan, f);
 else unbound_fmt(f);
}
/* The plan's format is f, the way a decoder takes it: coding, presentation, rate and the PES layout with its private
 * header and its split (ext2 and the core's size). */
static int plan_is(const struct ub_aud_plan *p, const struct ub_aud_afmt *f) {
 return p->coding == f->coding && p->presentation == f->presentation && p->fs == f->fs && p->st.stream_type == f->st.stream_type &&
        p->st.sid == f->st.sid && p->st.ext == f->st.ext && p->st.ext2 == f->st.ext2 && p->st.split == f->st.split &&
        p->st.priv_len == f->st.priv_len && !memcmp(p->st.priv, f->st.priv, 4);
}
static int desc_same(const struct ub_aud_desc *x, const struct ub_aud_desc *y) {
 return x->coding == y->coding && x->gen == y->gen && x->len == y->len && x->len <= UB_AUD_DESC_MAX && !memcmp(x->d, y->d, x->len);
}
/* A file AU's own description through the plan's desc op, bound to the plan's generator (its qualified entry's): 1 and
 * *d, or 0 when the AU carries none. */
static int plan_desc(const struct ub_aud_plan *p, const uint8_t *au, uint32_t len, struct ub_aud_desc *d) {
 if (p->fmt->desc(p, au, len, d) != 1) return 0;
 d->gen = p->ref_desc.gen;
 return 1;
}

static int bit(const uint8_t *m, uint32_t i) { return m[i >> 3] >> (i & 7u) & 1; }
static void set_bit(uint8_t *m, uint32_t i) { m[i >> 3] |= (uint8_t)(1u << (i & 7u)); }

void ub_aud_wake(int fd) {
 uint64_t one = 1;
 ssize_t rc;
 if (fd < 0) return;
 do rc = write(fd, &one, sizeof one); while (rc < 0 && errno == EINTR);
 /* EAGAIN: the counter is already non-zero, the sleeper wakes anyway */
}
/* Consumed before the state is sampled, so a wake that arrives after the sample is never lost. */
static void drain(int fd) {
 uint64_t v;
 ssize_t rc;
 if (fd < 0) return;
 do rc = read(fd, &v, sizeof v); while (rc < 0 && errno == EINTR);
}

static uint64_t now(struct ub_bdv_audio *a) { return a->stock->now_ms(); }
/* Monotonic milliseconds: no wrap in a process's life. */
static int expired(uint64_t t, uint64_t since, uint32_t limit) { return t >= since && t - since >= limit; }

/* The rolling deadline under aud_mtx is 2 s from the return or the last timely target start. The first
 * start after an observed deferral resets the cap too. Stock can retry a busy start indefinitely. */
static uint64_t attempt_due(const struct ub_bdv_audio *a) {
 uint64_t due = a->att.at + UB_AUD_DEADLINE_MS, cap = a->att.ret_at + UB_AUD_DEADLINE_CAP_MS;
 return due < cap ? due : cap;
}

/* An Off is unsettled: its judge needs a wake at every stop, read exit and close of ours (aud_mtx held). */
static int off_pending(const struct ub_bdv_audio *a) { return a->att.id != a->att.settled && a->att.r == UB_AUD_NONE; }

/* A start of r that saw no open within 2 s is over (aud_mtx held). */
static void expire_start(struct ub_bdv_audio *a) {
 if (a->starting_slot != UB_AUD_NONE && expired(now(a), a->start_at, UB_AUD_DEADLINE_MS)) a->starting_slot = UB_AUD_NONE;
}

void ub_aud_plan_put_locked(struct ub_bdv_audio *a, struct ub_aud_plan *p) {
 if (!p || !p->ref) return;
 /* a pooled plan's last reference: the io worker closes its descriptor (RECLAIM) */
 if (!--p->ref && p->pooled) ub_aud_wake(a->w.wake_fd);
}

int ub_aud_init(struct ub_bdv_audio *a, const struct ub_aud_stock *stock) {
 uint32_t i;
 uint8_t *arena;
 size_t segs = sizeof(struct ub_aud_seg) * UB_AUD_LOADS * UB_CLIP_PI_MAX;
 size_t aus = sizeof(struct ub_clip_au) * UB_AUD_SEG_AUS, offs = sizeof(uint64_t) * UB_AUD_SEG_AUS;
 size_t places = sizeof(struct ub_clip_place) * UB_AUD_SEG_AUS, sil = UB_AUD_SEG_AUS + UB_AUD_SIL_BUF;
 int fds[UB_AUD_READERS + 2];
 if (__atomic_load_n(&a->ready, __ATOMIC_ACQUIRE)) return 0;
 /* a start whose io worker failed (ready back to 0) keeps its arena and descriptors: ready again */
 if (a->segs) { __atomic_store_n(&a->ready, 1, __ATOMIC_RELEASE); return 0; }
 /* one allocation, 8-aligned pieces: segments, AU tables, then the byte buffers */
 arena = malloc(segs + 2u * (aus + offs) + places + UB_AUD_STAGING + UB_AUD_PACK_MAX + sil
                + (UB_AUD_READERS+1u)*sizeof(struct ub_aud_front));
 if (!arena) return -1;
 for (i = 0; i < UB_AUD_READERS + 2u; i++) {
  fds[i] = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  if (fds[i] < 0) {
   while (i-- > 0) close(fds[i]);
   free(arena);
   return -1;
  }
 }
 LOCK(a);
 a->stock = stock;
 a->segs = (struct ub_aud_seg *)arena;
 a->au = (struct ub_clip_au *)(arena + segs);
 a->au_off = (uint64_t *)(arena + segs + aus);
 a->place = (struct ub_clip_place *)(arena + segs + aus + offs);
 a->staging = arena + segs + aus + offs + places;
 a->pack = a->staging + UB_AUD_STAGING;
 a->fau = (struct ub_clip_au *)(void *)(a->pack + UB_AUD_PACK_MAX);
 a->fau_off = (uint64_t *)(void *)((uint8_t *)a->fau + aus);
 a->sil = (uint8_t *)a->fau_off + offs;
 a->silbuf = a->sil + UB_AUD_SEG_AUS;
 _Static_assert((UB_AUD_SEG_AUS + UB_AUD_SIL_BUF) % 8 == 0, "aligned carry arena");
 a->staged = (struct ub_aud_front *)(void *)(a->silbuf+UB_AUD_SIL_BUF);
 for (i = 0; i < UB_AUD_READERS; i++) {
  a->rd[i].wake_fd = fds[i];
  a->rd[i].front = a->staged+1+i;
 }
 a->w.wake_fd = fds[UB_AUD_READERS];
 a->ctl_fd = fds[UB_AUD_READERS + 1u];
 a->cur = a->starting_slot = a->last_start_index = a->pending_target = a->wedge.idx = UB_AUD_NONE;
 for (i = 0; i < UB_CLIP_RESERVES; i++) a->opened_gen[i] = a->ev.fed_gen[i] = UB_AUD_NONE;
 UNLOCK(a);
 __atomic_store_n(&a->ready, 1, __ATOMIC_RELEASE);
 return 0;
}

/* ---------------------------------------------------------------- names and loads */

static uint32_t names_find_locked(struct ub_bdv_audio *a, uint32_t n) {
 uint32_t i, run = 0;
 if (!a->disc_known || !n || n > UB_AUD_NAMES) return UB_AUD_NONE;
 for (i = 0; i < UB_AUD_NAMES; i++) {
  run = bit(a->used, i) || bit(a->present, i) ? 0 : run + 1u;
  if (run == n) return UB_CLIP_NAME_FIRST + i + 1u - n;
 }
 return UB_AUD_NONE;
}

uint32_t ub_aud_names_find(struct ub_bdv_audio *a, uint32_t n) {
 uint32_t first;
 LOCK(a);
 first = names_find_locked(a, n);
 UNLOCK(a);
 return first;
}

/* The unsettled attempt's evidence ends (aud_mtx held): at its begin and end and at every fresh load. */
static void clear_evidence(struct ub_bdv_audio *a) {
 a->ev.disc_start = a->ev.start_seen = a->ev.started = 0;
 a->ev.start_k = UB_AUD_NONE;
}

/* aud_mtx held. The film's place is unknown until a clock record newer than this one, noted here: the next pass may already see it. */
static void film_left(struct ub_bdv_audio *a) {
 uint32_t x, record;
 a->host.film_known = 0;
 if (a->stock->title_clock && !a->stock->title_clock(&x,&record) && record) a->host.old_clock = record;
}
/* A fresh load: nothing of the previous one carries over (no implicit "disc" start, no continuation, no
 * attempt evidence: an unsettled attempt is judged at its deadline). */
static void fresh_marks(struct ub_bdv_audio *a) {
 uint32_t r;
 ub_ah_changed(&a->host);
 ub_ah_retire_output(&a->host);
 film_left(a);
 memset(a->edition, 0, sizeof a->edition);
 a->host.facts.announced = a->host.facts.stream = 0;
 __atomic_store_n(&a->host.facts.refused, 0, __ATOMIC_RELEASE);   /* a playlist without audio makes no start call */
 a->host.facts.copied = a->host.facts.fed = 0;
 if (a->cur_epoch != UINT32_MAX) __atomic_store_n(&a->cur_epoch, a->cur_epoch + 1u, __ATOMIC_RELEASE);   /* the fence reads it without aud_mtx */
 a->starting_slot = a->last_start_index = UB_AUD_NONE;
 clear_evidence(a);
 /* no answered format, held reserve or current pick carries over; a latched WEDGED ends with the playlist */
 a->held.on = 0;
 if (a->wedge.latched) a->stock->set_wedged(0);
 a->wedge.latched = a->wedge.said = 0;
 a->wedge.idx = UB_AUD_NONE;
 for (r = 0; r < UB_CLIP_RESERVES; r++) {
  a->ans[r].valid = 0;
  ub_aud_plan_put_locked(a, a->bind[r].plan);
  a->bind[r].plan = 0;
  a->bind[r].delay_ms = 0;
  a->bgen[r]++;
  a->opened_gen[r] = a->ev.fed_gen[r] = UB_AUD_NONE;
 }
}

/* A slot for a new load: the next one, else a closed load no reader holds (its clip names are never
 * reused, so stock cannot reach it again). */
static uint32_t free_load_locked(struct ub_bdv_audio *a) {
 if (a->n_loads < UB_AUD_LOADS) return a->n_loads;
 for (uint32_t l = 0, i; l < UB_AUD_LOADS; l++) {
  for (i = 0; i < UB_AUD_READERS && !(a->rd[i].open && a->rd[i].load == l); i++) {}
  if (a->load[l].state == UB_AUD_LOAD_DEAD && l != a->cur && i == UB_AUD_READERS) return l;
 }
 return UB_AUD_NONE;
}

uint32_t ub_aud_load_commit(struct ub_bdv_audio *a, const struct ub_clip_mpls *m, const struct ub_clip_geom *g, uint32_t first,
                           uint32_t mm_id, uint32_t playlist) {
 uint32_t i, l = UB_AUD_NONE, n = 2u * m->n_pi, slot;
 if (!m->n_pi || m->n_pi > UB_CLIP_PI_MAX || first < UB_CLIP_NAME_FIRST || first + n - 1u > UB_CLIP_NAME_LAST) return UB_AUD_NONE;
 LOCK(a);
 slot = free_load_locked(a);
 if (!a->ready || !a->disc_known || a->cur_epoch >= UINT32_MAX-1u || slot == UB_AUD_NONE) goto out;
 for (i = 0; i < n; i++)
  if (bit(a->used, first - UB_CLIP_NAME_FIRST + i) || bit(a->present, first - UB_CLIP_NAME_FIRST + i)) goto out;
 l = slot;
 for (i = 0; i < m->n_pi; i++) a->segs[l * UB_CLIP_PI_MAX + i] = (struct ub_aud_seg){ g[i].in, g[i].out, g[i].f, g[i].base };
 for (i = 0; i < n; i++) set_bit(a->used, first - UB_CLIP_NAME_FIRST + i);
 if (l == a->n_loads) a->n_loads++;
 a->load[l] = (struct ub_aud_load){ UB_AUD_LOAD_LIVE, m->n_max, m->n_pi, first, ++a->load_seq, mm_id, a->disc,
                                    { m->version[0], m->version[1], m->version[2], m->version[3] }, a->segs + l * UB_CLIP_PI_MAX };
 a->cur = l;
 fresh_marks(a);
 /* Leave the preceding projection's bank intact for readers finishing that load. */
 uint8_t *bank = a->host.tracks[a->cur_epoch & 1];
 for (i = 0; m->n_fill && i < m->n_pi; i++) __atomic_store_n(bank+1+i,m->pi[i].n_audio,__ATOMIC_RELEASE);
 __atomic_store_n(bank,m->n_fill ? m->n_pi : 0,__ATOMIC_RELEASE);
 __atomic_store_n(&a->host.projection, ub_ah_projection(a->cur_epoch,playlist,m->n_max,m->n_sp), __ATOMIC_RELEASE);
out:
 UNLOCK(a);
 if (l != UB_AUD_NONE) ub_aud_wake(a->ctl_fd);
 return l;
}

int ub_aud_loads_full(struct ub_bdv_audio *a) {
 int full;
 LOCK(a);
 full = a->cur_epoch >= UINT32_MAX-1u || free_load_locked(a) == UB_AUD_NONE;
 UNLOCK(a);
 return full;
}

void ub_aud_load_none(struct ub_bdv_audio *a) {
 LOCK(a);
 a->cur = UB_AUD_NONE;
 fresh_marks(a);
 UNLOCK(a);
}

static int lookup_locked(struct ub_bdv_audio *a, uint32_t clip, uint32_t *load, uint32_t *r, uint32_t *k) {
 uint32_t l, rel;
 if (clip < UB_CLIP_NAME_FIRST || clip > UB_CLIP_NAME_LAST || !bit(a->used, clip - UB_CLIP_NAME_FIRST)) return 0;
 for (l = 0; l < a->n_loads; l++) {
  const struct ub_aud_load *ld = &a->load[l];
  if (ld->state == UB_AUD_LOAD_FREE || ld->disc != a->disc || clip < ld->first || clip - ld->first >= 2u * ld->n_pi) continue;
  rel = clip - ld->first;
  *load = l;
  *r = rel >= ld->n_pi;
  *k = rel - (*r ? ld->n_pi : 0u);
  return 1;
 }
 return 0;
}

int ub_aud_name_lookup(struct ub_bdv_audio *a, uint32_t clip, uint32_t *load, uint32_t *r, uint32_t *k) {
 int hit;
 if (!__atomic_load_n(&a->ready, __ATOMIC_ACQUIRE)) return 0;
 LOCK(a);
 hit = a->disc_known && lookup_locked(a, clip, load, r, k);
 UNLOCK(a);
 return hit;
}

static int geom_locked(struct ub_bdv_audio *a, uint32_t l, uint32_t k, struct ub_clip_geom *g) {
 const struct ub_aud_seg *s;
 if (l >= a->n_loads || k >= a->load[l].n_pi) return -1;
 s = &a->load[l].seg[k];
 return ub_clip_geom_make(s->in, s->out, s->f, s->base, g);
}

int ub_aud_load_geom(struct ub_bdv_audio *a, uint32_t l, uint32_t k, struct ub_clip_geom *g, uint8_t version[4]) {
 int rc;
 LOCK(a);
 rc = geom_locked(a, l, k, g);
 if (!rc) memcpy(version, a->load[l].version, 4);
 UNLOCK(a);
 return rc;
}

/* ---------------------------------------------------------------- IFO open and size */

void ub_aud_ifo_served(struct ub_bdv_audio *a, uint32_t tid, const char *path, uint32_t n) {
 size_t len = n && tid ? strnlen(path, UB_AUD_IFO_PATH) : UB_AUD_IFO_PATH;
 LOCK(a);
 if (len < UB_AUD_IFO_PATH) {
  a->ifo.tid = tid;
  a->ifo.size = n;
  memcpy(a->ifo.path, path, len + 1u);
 } else if (a->ifo.tid == tid) {
  a->ifo.tid = 0;
 }
 UNLOCK(a);
}

int ub_aud_ifo_size(struct ub_bdv_audio *a, uint32_t tid, const char *path, uint32_t *n) {
 int hit;
 LOCK(a);
 /* the recorded path ends within the buffer, so the compare reads at most that much of the caller's */
 hit = tid && a->ifo.tid == tid && !strncmp(a->ifo.path, path, UB_AUD_IFO_PATH);
 if (hit) {
  *n = a->ifo.size;
  a->ifo.tid = 0;
 }
 UNLOCK(a);
 return hit;
}

/* ---------------------------------------------------------------- stream attributes */

/* The reserve behind getter index idx in the current load, or UB_AUD_NONE (aud_mtx held). */
static uint32_t reserve_of(struct ub_bdv_audio *a, uint32_t idx) {
 const struct ub_aud_load *ld;
 if (a->cur == UB_AUD_NONE) return UB_AUD_NONE;
 ld = &a->load[a->cur];
 if (ld->state != UB_AUD_LOAD_LIVE || idx < ld->n_d || idx - ld->n_d >= UB_CLIP_RESERVES) return UB_AUD_NONE;
 return idx - ld->n_d;
}

int ub_aud_starts(struct ub_bdv_audio *a, uint32_t rec) {
 LOCK(a);
 int ours = rec == a->last_start_index && reserve_of(a, rec) != UB_AUD_NONE;
 UNLOCK(a);
 return ours;
}
int ub_aud_leaves(struct ub_bdv_audio *a, uint16_t sub) {
 LOCK(a);
 int ours = reserve_of(a, a->last_start_index) != UB_AUD_NONE;
 UNLOCK(a);
 return ours && sub == 0xffffu;
}

/* A start call of idx at t (aud_mtx held): a run of start calls of one index with gaps under 1 s is what a wedged
 * change loop makes (0x115ebc: while 0x10bdf8(0) == 4); a START of ours ends the run (ub_aud_start). */
static void wedge_call(struct ub_bdv_audio *a, uint32_t idx, uint64_t t) {
 if (a->wedge.idx != idx || t < a->wedge.last || t - a->wedge.last >= UB_AUD_WEDGE_GAP_MS) { a->wedge.idx = idx; a->wedge.first = t; }
 a->wedge.last = t;
}

int ub_aud_getter(struct ub_bdv_audio *a, uint32_t idx, int start, uint8_t fmt[3]) {
 uint32_t r;
 if (!__atomic_load_n(&a->ready, __ATOMIC_ACQUIRE) &&
     !(start && ub_ah_running(&a->host))) return 0;
 LOCK(a);
 r = reserve_of(a, idx);
 if (start) {
  ub_ah_changed(&a->host);
  a->host.facts.getter++;
  film_left(a);
  __atomic_store_n(&a->host.facts.refused, 0, __ATOMIC_RELEASE);   /* a jump, a change and a PlayItem's new clock all start with this call */
  /* a retry of a busy start (0x115ebc: while 0x10bdf8(0) == 4) is another start call and refreshes the mark; a start
   * of another index is a new selection (a queued restore's fence sees it) */
  if (idx != a->last_start_index) __atomic_store_n(&a->start_seq, a->start_seq + 1u, __ATOMIC_RELEASE);
  a->last_start_index = idx;
  wedge_call(a, idx, now(a));
  /* the unsettled attempt's evidence, in its own load only, from its begin on (also before the select returned: the
   * AVL thread may run the change first). The target's start call is it; any other start call supersedes it. */
  if (a->att.id != a->att.settled && a->att.epoch == a->cur_epoch) {
   int own = a->att.r == UB_AUD_NONE ? idx == a->att.idx : r == a->att.r && a->bgen[r] == a->att.gen;
   if (a->att.r == UB_AUD_NONE) a->ev.disc_start = (uint8_t)own;
   else a->ev.start_seen = (uint8_t)own;
   /* the first start call after a deferral the judge saw (stock held the change, e.g. through a pause): the deadline
    * runs from it; a late start call with no deferral seen never reopens the attempt */
   if (own && !a->att.called && a->att.deferred) a->att.ret_at = a->att.at = now(a);
   if (own) a->att.called = 1;
   /* the rolling deadline: 2 s after the target's last start call; one that comes after it passed (the judge's pass
    * was late) does not reopen the attempt */
   if (own && a->att.returned == UB_AUD_RET_ACCEPTED && now(a) < attempt_due(a)) a->att.at = now(a);
  }
  if (r != UB_AUD_NONE) {
   a->starting_slot = r;
   a->start_gen = a->bgen[r];
   a->start_at = now(a);
   /* the decoder is configured from this answer: it is the reserve's format until its next start call */
   fmt_of(a, r, &a->ans[r].f);
   a->ans[r].gen = a->bgen[r];
   a->ans[r].valid = 1;
  } else {
   a->starting_slot = UB_AUD_NONE;
  }
 }
 if (r != UB_AUD_NONE) {
  /* the writer (0x133cc0) and every other call: what the start saw; before the first start, what a start would see */
  const struct ub_aud_plan *p = a->bind[r].plan;
  if (a->ans[r].valid) { fmt[0] = a->ans[r].f.coding; fmt[1] = a->ans[r].f.presentation; fmt[2] = a->ans[r].f.fs; }
  else if (p) { fmt[0] = p->coding; fmt[1] = p->presentation; fmt[2] = p->fs; }
  else { fmt[0] = UB_AUD_LPCM_CODING; fmt[1] = 3; fmt[2] = 1; }
 }
 if (start) ub_aud_wake(a->ctl_fd);
 UNLOCK(a);
 return r != UB_AUD_NONE;
}

/* ---------------------------------------------------------------- readers */

void ub_aud_alloc_avbuf(struct ub_bdv_audio *a, uint32_t loader, int ours) {
 if (loader != 1u || !__atomic_load_n(&a->ready, __ATOMIC_ACQUIRE)) return;
 LOCK(a);
 ub_ah_changed(&a->host);
 a->alloc_gen++;
 __atomic_store_n(&a->avbuf_ours, (uint8_t)(ours != 0), __ATOMIC_RELEASE);   /* read lock-free by the FsAvSetSegmentType hook */
 UNLOCK(a);
}

static struct ub_aud_reader *reader_of(struct ub_bdv_audio *a, uint32_t handle) {
 uint32_t i = handle - UB_AUD_HANDLE_BASE;
 return i < UB_AUD_READERS && a->rd[i].open ? &a->rd[i] : 0;
}

int ub_aud_is_handle(struct ub_bdv_audio *a, uint32_t handle) {
 int hit;
 if (handle - UB_AUD_HANDLE_BASE >= UB_AUD_READERS || !__atomic_load_n(&a->ready, __ATOMIC_ACQUIRE)) return 0;
 LOCK(a);
 hit = reader_of(a, handle) != 0;
 UNLOCK(a);
 return hit;
}

uint32_t ub_aud_open(struct ub_bdv_audio *a, uint32_t load, uint32_t r, uint32_t k, uint32_t *handle) {
 uint32_t i;
 struct ub_aud_reader *rd = 0;
 struct ub_clip_geom g;
 LOCK(a);
 for (i = 0; i < UB_AUD_READERS && !rd; i++)
  if (!a->rd[i].open) rd = &a->rd[i];
 /* stock opens at most 5 elements per loader; an SS/3D dependent view (byte 0xb3b686 == 8) would let
  * loader 0's FsAllocAVBuf free Loader 1's AVBuf (0x103c34): never open then */
 if (!rd || r >= UB_CLIP_RESERVES || geom_locked(a, load, k, &g) || a->stock->type8()) { UNLOCK(a); return UB_AUD_ERROR; }
 expire_start(a);
 rd->open = 1;
 ub_ah_changed(&a->host);
 rd->h6 = UB_AUD_H6_IDLE;
 rd->cancelled = rd->close_pending = 0;
 rd->r = (uint8_t)r;
 rd->k = (uint16_t)k;
 rd->load = load;
 rd->plan = 0;
 rd->d90 = 0;
 rd->cor_lo = rd->cor_hi = 0;
 rd->serve = load == a->cur && a->load[load].state == UB_AUD_LOAD_LIVE &&
             ((a->starting_slot == r && a->bgen[r] == a->start_gen) || a->bgen[r] == a->opened_gen[r]);
 rd->gen = a->bgen[r];
 /* every byte this reader serves is of the format answered at r's start (before any start: r's format now) */
 if (a->ans[r].valid) rd->fmt = a->ans[r].f;
 else fmt_of(a, r, &rd->fmt);
 rd->desc_ok = 0;
 rd->front->valid = rd->orphan = 0;
 rd->data = 0;
 if (rd->serve) {
  a->opened_gen[r] = a->bgen[r];
  if (a->starting_slot == r) a->starting_slot = UB_AUD_NONE;
  rd->plan = a->bind[r].plan;
  if (rd->plan) {
   rd->plan->ref++;
   rd->data = plan_is(rd->plan, &rd->fmt) && (!a->ans[r].valid || a->ans[r].gen == rd->gen);
  }
  rd->d90 = (int64_t)a->bind[r].delay_ms * 90 + (rd->plan ? UB_AUD_SHIFT(rd->plan) : 0);
 }
 a->ev.disc_start = 0;                      /* Loader 1 opens an element of ours: an Off's evidence is void */
 a->open_count[r]++;
 *handle = UB_AUD_HANDLE_BASE + (uint32_t)(rd - a->rd);
 UNLOCK(a);
 ub_aud_wake(a->ctl_fd);
 return 0;
}

static void close_slot(struct ub_bdv_audio *a, struct ub_aud_reader *rd) {
 rd->front->valid = 0;
 ub_aud_plan_put_locked(a, rd->plan);
 rd->plan = 0;
 rd->open = rd->close_pending = 0;
 if (a->open_count[rd->r]) a->open_count[rd->r]--;
}

uint32_t ub_aud_close(struct ub_bdv_audio *a, uint32_t handle) {
 struct ub_aud_reader *rd;
 LOCK(a);
 rd = reader_of(a, handle);
 if (rd) {
  ub_ah_changed(&a->host);
  /* a read in flight closes the slot at its exit (stock closes only stopped loaders: never expected) */
  if (rd->h6 != UB_AUD_H6_IDLE) { rd->close_pending = 1; ub_aud_wake(rd->wake_fd); }
  else close_slot(a, rd);
 }
 UNLOCK(a);
 if (rd) ub_aud_wake(a->ctl_fd);
 return rd ? 0u : UB_AUD_ERROR;
}

/* Stock calls FsAvCancelRead(1) from LDR_Stop 0x12d630 and StopForSlowReverse 0x12d71c after storing state 8 under
 * Loader 1's mutex, and from LDR_Close, ChangeMode, SpinUpDrive and the dependent-view calls without a stop. So the
 * hook reads no state: it only wakes an unsettled Off's judge, which samples the state word itself. The wake is written
 * after this aud_mtx section, on a hit and a miss: the judge it wakes takes aud_mtx after this section and so sees
 * every store stock made before the call. */
int ub_aud_cancel(struct ub_bdv_audio *a, uint32_t n) {
 uint32_t i;
 int hit = 0, off;
 if (n != 1u || !__atomic_load_n(&a->ready, __ATOMIC_ACQUIRE)) return 0;
 a->stock->lock(a->stock->reader_mutex(n));
 LOCK(a);
 ub_ah_changed(&a->host);
 a->host.facts.discontinuity++;
 film_left(a);
 for (i = 0; i < UB_AUD_READERS; i++) {
  if (a->rd[i].open && a->rd[i].plan) a->rd[i].plan->res.at = UB_RES_NONE;   /* the film may be elsewhere now */
  if (a->rd[i].open && a->rd[i].h6 != UB_AUD_H6_IDLE) { a->rd[i].cancelled = 1; ub_aud_wake(a->rd[i].wake_fd); hit = 1; }
 }
 off = off_pending(a);
 UNLOCK(a);
 a->stock->unlock(a->stock->reader_mutex(n));
 if (off) ub_aud_wake(a->ctl_fd);
 return hit;
}

/* Check for a reader serving generation gen of element (l, r, k) under aud_mtx.
 * An open at startup or a continuation can supply this evidence. An expired start mark
 * alone cannot authorize file data or confirm a pick. */
static int serving_el(const struct ub_bdv_audio *a, uint32_t l, uint32_t r, uint32_t k, uint32_t gen) {
 uint32_t i;
 for (i = 0; i < UB_AUD_READERS; i++) {
  const struct ub_aud_reader *rd = &a->rd[i];
  if (rd->open && rd->serve && rd->load == l && rd->r == r && rd->k == k && rd->gen == gen) return 1;
 }
 return 0;
}

int ub_aud_start(struct ub_bdv_audio *a, uint32_t clip) {
 uint32_t l, r, k;
 int hit;
 if (!__atomic_load_n(&a->ready, __ATOMIC_ACQUIRE)) return 0;
 LOCK(a);
 hit = a->disc_known && lookup_locked(a, clip, &l, &r, &k);
 if (hit) {
  struct ub_aud_facts *f = &a->host.facts;
  ub_ah_changed(&a->host);
  if (l == a->cur && a->last_start_index == a->load[l].n_d + r && a->ans[r].valid &&
      a->ans[r].gen == a->bgen[r] && serving_el(a,l,r,k,a->bgen[r])) {
   f->serving++;
   f->stream = a->last_start_index + 1;
   f->part = k;
   f->start = a->start_seq;
   f->allocation = a->alloc_gen;
   f->gen = a->bgen[r];
   f->fed = f->copied = 0;
   a->host.feed = (struct ub_aud_feed){.start=(uint32_t)now(a)};
  }
  /* Loader 1 starts an element of ours (a restart included, which reaches its reads only after this): an Off's
   * evidence is void */
  a->ev.disc_start = 0;
  if (a->bind[r].plan && serving_el(a,l,r,k,a->bgen[r])) {   /* asked anew, also behind what could not be read before; where, the first read says */
   struct ub_aud_reserve *v = &a->bind[r].plan->res;
   v->starts++; v->broken = 0; v->at = UB_RES_NONE;
  }
  /* a START ends a run of start calls (not a wedge) */
  a->wedge.idx = UB_AUD_NONE;
  /* a START of a pick that expired deferred: no second settlement (logged by the controller's next judge) */
  if (a->held.on && !a->held.late && a->held.r == r && a->bgen[r] == a->held.gen && l == a->cur && serving_el(a, l, r, k, a->held.gen))
   a->held.late = 1;
  /* the pick's OK: its start call came first, and this START is of its reserve in its load (the first one names the
   * PlayItem stock started at) */
  if (a->att.id != a->att.settled && a->att.r == r && a->att.epoch == a->cur_epoch && l == a->cur && a->ev.start_seen &&
      !a->ev.started && serving_el(a, l, r, k, a->att.gen)) {
   a->ev.started = 1;
   a->ev.start_k = k;
  }
 }
 UNLOCK(a);
 if (hit) { ub_aud_wake(a->ctl_fd); ub_aud_wake(a->w.wake_fd); }
 return hit;
}

enum { FETCH_OK = 0, FETCH_ABORT = 1, FETCH_PARK = 2, FETCH_FAIL = 3 };

/* Whether the units for stock's sound from title time t on come too late: the film is there but for UB_AUD_LEAD. Until the film's clock
 * has moved since the last start or cut, or when it stands still in play, the picture may itself be waiting for us: then after
 * UB_AUD_STAND_MS of it (*stood: ms of this wait in which the film stood, *seen: its place). In a pause nothing is late. */
static int late(struct ub_bdv_audio *a, int64_t t, uint32_t waited, int64_t *seen, uint32_t *stood) {
 const struct ub_ac_view *v = &a->host.core.view;
 int64_t film = a->host.film_known ? v->x : -1;
 if (v->now && !v->play) return 0;
 *stood = film == *seen ? *stood+waited : 0;
 *seen = film;
 return (film >= 0 && film >= t-UB_AUD_LEAD) || *stood >= UB_AUD_STAND_MS;
}
/* The units of [lo, hi) from p's reserve into a->fau (Loader 1's thread), for stock's sound from title time t on (sound: 90 kHz of it;
 * the units then stay in memory until the next such call. 0: only a look). While the run does not reach them it waits as long as they
 * are not late; then UB_AUD_AUS_LATER: this EP is silence. For a start's first request, which the picture waits for, also at once
 * where the way to that place is not known yet. */
static int locate(struct ub_bdv_audio *a, struct ub_aud_reader *rd, struct ub_aud_plan *p, int64_t lo, int64_t hi, int64_t t, uint32_t sound, int *count) {
 struct ub_aud_reserve *v = &p->res;
 uint32_t waits = 0, waited = 0, stood = 0, first = lo <= 0 ? 0 : (uint32_t)ub_clip_div((uint64_t)lo+p->ticks-1u,p->ticks,0),
          last = hi <= 0 ? 0 : (uint32_t)ub_clip_div((uint64_t)hi+p->ticks-1u,p->ticks,0);
 int64_t seen = -1;
 int rc = FETCH_OK;
 *count = 0;
 for (;;) {
  drain(rd->wake_fd);
  LOCK(a);
  uint32_t end = last < v->count ? last : v->count;
  if (rd->cancelled) rc = FETCH_ABORT;
  else if (a->closing || rd->close_pending) rc = FETCH_PARK;
  else if (p->failed || p->muted || last-first > UB_AUD_SEG_AUS) rc = FETCH_FAIL;
  if (rc) break;
  if (sound && v->at != first) { v->at = first; ub_aud_wake(a->w.wake_fd); }
  if (v->broken && (v->to == UB_RES_NONE || end > v->to)) end = v->to == UB_RES_NONE ? 0 : v->to;   /* nothing follows the run */
  if (first >= v->hole && first < v->from && v->from != UB_RES_NONE) first = v->from;   /* nothing there */
  if (first >= end) break;
  if (first >= v->from && end <= v->to) {
   uint64_t off = v->unit[first & (UB_RES_UNITS-1u)].pos;
   for (uint32_t i = 0; i < end-first; i++) {
    const struct ub_aud_unit *u = &v->unit[(first+i) & (UB_RES_UNITS-1u)];
    if (!u->len) continue;   /* covered time without bytes: fill() supplies this slot */
    a->fau[*count] = (struct ub_clip_au){ .t = (int64_t)(first+i)*p->ticks, .dur = p->ticks, .len = u->len, .independent = u->timing >> 16, .lead = (uint16_t)u->timing };
    a->fau_off[(*count)++] = off;
    off += u->len;
   }
   v->read = 1; v->silent = 0;
   break;
  }
  int blind = v->waits && first >= v->blind;
  if ((blind && !a->host.facts.copied) || late(a,t,waited,&seen,&stood)) {
   *count = UB_AUD_AUS_LATER;
   v->silent = blind ? 0 : v->silent+(a->stock->off_speed() ? 0 : sound);   /* off normal speed nothing is heard anyway */
   if (v->silent >= UB_AUD_GONE_MS*90u) rc = FETCH_FAIL;
   break;
  }
  UNLOCK(a);
  uint32_t from = (uint32_t)now(a);
  a->stock->wait(rd->wake_fd, 50);
  waited = (uint32_t)now(a)-from;
  waits += waited;
 }
 UNLOCK(a);
 if (waits) ub_log_line("bdv","audio waited %u ms reserve=%u served=%d",waits,rd->r,!rc && *count >= 0);
 return rc;
}
static void gather(const struct ub_aud_plan *p, uint64_t off, uint32_t len, uint8_t *dst) {
 uint32_t at = (uint32_t)off & (UB_RES_BYTES-1u), k = UB_RES_BYTES-at < len ? UB_RES_BYTES-at : len;
 memcpy(dst,p->res.mem+at,k);
 memcpy(dst+k,p->res.mem,len-k);
}

/* No copy and no request while stock is closing or the slot is: wait for stock's cancel (LDR_Stop sets
 * the loader's stop state before it cancels, 0x12d630) or the deadline, so the ABORT that follows never
 * makes a loader stock has not stopped re-dispatch at once (0x132558 -> 0x1325ec). */
static void park(struct ub_bdv_audio *a, struct ub_aud_reader *rd, uint64_t deadline) {
 for (;;) {
  uint64_t t;
  drain(rd->wake_fd);
  LOCK(a);
  t = now(a);
  if (rd->cancelled || t >= deadline) { UNLOCK(a); return; }
  UNLOCK(a);
  a->stock->wait(rd->wake_fd, (uint32_t)(deadline - t));
 }
}

static void nulls(const struct ub_clip_geom *g, const struct ub_clip_stream *st, uint32_t u0, uint32_t n, uint8_t *out) {
 uint32_t i;
 for (i = 0; i < n; i++) ub_clip_unit_empty(g, u0 + i, st, out + UB_CLIP_UNIT_BYTES * i);
}

/* The grid point anchor + j * dur at or after x (90 kHz). */
static int64_t grid_at(int64_t x, int64_t anchor, uint32_t dur) {
 uint32_t rem;
 uint64_t j;
 if (x < anchor) return anchor - (int64_t)(ub_clip_div((uint64_t)(anchor - x), dur, 0) * dur);
 j = ub_clip_div((uint64_t)(x - anchor), dur, &rem);
 return anchor + (int64_t)(j * dur) + (rem ? (int64_t)dur : 0);
}

/* FILL: one segment's AU list (pure). fa[0..nf): the file's AUs of the window [lo - UB_AUD_FILL_EDGE, hi +
 * UB_AUD_FILL_EDGE) on the timeline, in order; kept where they start in [lo, hi). Silence AUs of shape sh (dur 0: no
 * generator, gaps stay empty) sit on the grid anchored at the file's time 0 and fill every gap they fit whole, from
 * the end of the file AU before them (or the window's start) to the start of the next one (or the window's end); a
 * remainder shorter than one AU stays a gap. The window is wider than any AU, so a segment sees every file AU that
 * reaches into its range and every one its last silence AU could reach: neighbouring segments decide the same gaps.
 * After silence a file AU that is not independent is part of the gap (a TrueHD cold entry resumes at a major sync).
 * Out: au (data 0), off (file AUs), sil (1: silence); the count, or -1 over cap. */
static int fill(const struct ub_clip_au *fa, const uint64_t *foff, uint32_t nf, int64_t lo, int64_t hi, int64_t anchor,
                const struct ub_aud_sil *sh, struct ub_clip_au *au, uint64_t *off, uint8_t *sil, uint32_t cap) {
 int64_t edge=sh->dur==UB_THD_TICKS ? UB_THD_EDGE : UB_AUD_FILL_EDGE;
 int64_t gs = lo - edge, t;
 uint32_t i, n = 0;
 for (i = 0; i <= nf; i++) {
  int64_t ge = i < nf ? fa[i].t : hi + edge;
  int fits = sh->dur && grid_at(gs, anchor, sh->dur) + (int64_t)sh->dur <= ge;
  if (i < nf && fits && !fa[i].independent) continue;
  if (fits)
   for (t = grid_at(gs > lo ? gs : lo, anchor, sh->dur); t < hi && t + (int64_t)sh->dur <= ge; t += sh->dur) {
    if (n == cap) return -1;
    au[n] = (struct ub_clip_au){ .t = t, .dur = sh->dur, .data = 0, .len = sh->len, .independent = 1 };
    off[n] = 0;
    sil[n++] = 1;
   }
  if (i == nf) break;
  if (fa[i].t >= lo && fa[i].t < hi) {
   if (n == cap) return -1;
   au[n] = fa[i];
   off[n] = foff[i];
   sil[n++] = 0;
  }
  if (fa[i].t + (int64_t)fa[i].dur > gs) gs = fa[i].t + (int64_t)fa[i].dur;
 }
 return (int)n;
}

/* The reference of the silence AU i when this reader never emitted a description: the first file AU to its right in
 * the segment's list that carries one (the format reads it from the validated bytes: fetched AUs only, [i, fb), and
 * produce fetches ahead for such a reader), else 0. */
static const struct ub_aud_desc *right_ref(const struct ub_bdv_audio *a, const struct ub_aud_plan *p, uint32_t i, uint32_t fb,
                                           uint32_t nau, struct ub_aud_desc *tmp) {
 uint32_t j;
 if (!p) return 0;
 for (j = i + 1u; j < (p->fmt->desc ? fb : nau); j++)
  if (!a->sil[j] && (!p->fmt->desc || plan_desc(p, a->au[j].data, a->au[j].len, tmp)))
   return p->fmt->desc ? (const struct ub_aud_desc *)tmp : &p->ref_desc;
 return 0;
}

/* A TrueHD AU is 40 or 80 samples on a 75-tick grid. Only uncommitted
 * starts can change length. A cold decoder needs a file major or a
 * silence restart, even if the request starts inside an EP. */
static int64_t thd_slot(int64_t t) {
 return t<0 ? -(int64_t)ub_clip_div(-t,75,NULL) : (int64_t)ub_clip_div(t,75,NULL);
}
/* Compute the minimum delay backwards from the next usable restart.
 * A hidden or unreachable target never needs more than one EP of storage. */
static unsigned thd_lengths(struct ub_bdv_audio *a,unsigned first,unsigned end,int64_t delay,unsigned nf,const struct ub_aud_reader *rd) {
 const struct ub_aud_desc *d=&rd->fmt.ref;
 unsigned spa=rd->fmt.fs==4 ? 80 : 40, rate=ub_thd_rate(d), minor=ub_thd_minor(d->d[20]>>4);
 unsigned major_cost=ub_clip_div(128*d->len+rate-1,rate,NULL), minor_cost=ub_clip_div(128*minor+rate-1,rate,NULL);
 struct ub_aud_timing t=a->staged->timing;
 for (unsigned i=first;i<end;) {
  struct ub_clip_au *au=a->au+i;
  int64_t slot=thd_slot(au->t-delay);
  int cont=t.valid && slot==t.next;
  unsigned top=cont ? t.room : 65535;
  if (!a->sil[i] && ((cont && !t.silence) ||
      (au->independent && (!cont || (t.span>=8 && au->lead<=top))))) {
   t=(struct ub_aud_timing){slot+1,au->lead+spa-ub_clip_div(128*au->len+rate-1,rate,NULL),1,0,0,au->lead};
   i++;
   continue;
  }
  unsigned phase=cont && t.silence ? t.span&127 : 0;
  if (!phase && top<major_cost && a->staged->eof && au->t-delay>=a->staged->eof) return i;
  unsigned j=ub_clip_au_first(a->fau,nf,au->t+75), count=end-i, goal=major_cost, cut=~0u;
  for (;j<nf;j++) {
   unsigned k=thd_slot(a->fau[j].t-au->t);
   /* A file major 1-7 AUs after a silent major ends that silent cycle
    * 8 AUs before the file major (majors 121-127 apart, still legal). */
   if (a->fau[j].independent && (((phase+k-1)&127)>=7 || k>=8)) {
    if (((phase+k-1)&127)<7) cut=k-8;
    count=k; goal=a->fau[j].lead; break;
   }
  }
  /* A complete cycle must also reach the following silent restart. */
  if (j==nf) count+=(-(phase+count))&127;
  unsigned need=goal;
  for (unsigned k=count;k--;) {
   unsigned cost=((k>=cut ? k-cut : phase+k)&127) ? minor_cost : major_cost;
   need=cost+(need>spa ? need-spa : 0);
   /* The player's decoder refuses an AU whose delay is under one AU
    * (AVCORE MlpDec compare 0x86aa16, one image in 1.82 and 1.85). */
   if (need<spa) need=spa;
   if (i+k<end) a->au[i+k].lead=need>65535 ? 65535 : need;
  }
  unsigned climb=need>top || need>65535;
  for (unsigned k=0;k<count && i<end;k++,i++) {
   au=a->au+i;
   unsigned sub=(k>=cut ? k-cut : phase+k)&127, cost=sub ? minor_cost : major_cost;
   unsigned lead=climb ? top : au->lead;
   if (lead>65535) lead=65535;
   if (cont && lead+65535<t.delay+spa) lead=spa;
   au->lead=lead; au->len=sub ? minor : d->len; a->sil[i]=1;
   top=lead+spa>=cost ? lead+spa-cost : 0;
   t=(struct ub_aud_timing){++slot,top,1,1,sub+1,lead};
   cont=1;
  }
 }
 return end;
}

/* Build silence AUs in [ia, ib) on Loader 1's thread. Like the pack buffer, rd->next belongs to this
 * read until the chunk copy succeeds. Only then publish it to rd->desc. The file AUs there are
 * validated (prepared); each sets the description the decoder will have (its own, or the plan's). A silence AU copies the last one, else the first file AU to its right that carries one,
 * else the answered format's reference. One frame per reference: -1 when it cannot be built or is not the planned
 * length (the structure the placement assumed). */
static int silence_bytes(struct ub_bdv_audio *a, struct ub_aud_reader *rd, const struct ub_aud_plan *p, uint32_t ia, uint32_t ib,
                         uint32_t fb, uint32_t nau, const struct ub_aud_sil *sh) {
 struct ub_aud_desc *tmp = &a->sil_desc[0], *built = &a->sil_desc[1];
 const struct ub_aud_desc *ref;
 uint8_t *frame = 0;
 uint32_t i, used = 0, len;
 for (i = ia; i < ib; i++) {
  if (rd->fmt.ref.gen==UB_AUD_GEN_THD) {
   struct ub_clip_au *au=a->au+i;
   struct ub_aud_timing *t=&a->staged->timing;
   int64_t slot=thd_slot(au->t-rd->d90);
   int cont=t->valid && t->next==slot;
   unsigned spa=rd->fmt.fs==4 ? 80 : 40, rate=ub_thd_rate(&rd->fmt.ref);
   struct ub_thd_fifo *q=&a->staged->fifo;
   if (!cont) q->bytes=q->count=q->head=0;
   if (ub_thd_push(q,au->len,au->lead,spa,rate)) return -1;
   uint32_t pos=(uint32_t)slot*spa+rd->fmt.grid.output;
   struct ub_thd_grid time={pos-au->lead,pos};
   if (a->sil[i]) {
    ref=rd->next_ok ? &rd->next : right_ref(a,p,i,fb,nau,tmp);
    if (!ref) ref=&rd->fmt.ref;
    if (au->len>UB_AUD_SIL_BUF-used ||
        ub_thd_silence(ref,time,a->silbuf+used,au->len)) return -1;
    au->data=a->silbuf+used;
    used+=au->len;
   } else {
    struct ub_thd_frame f;
    if (ub_thd_read(au->data,au->len,rd->fmt.substreams,1,&f) || f.time.input!=time.input ||
        f.major!=au->independent || (f.major && f.time.output!=time.output) ||
        ((!cont || t->silence) && !f.major)) return -1;
    if (f.major) {
     if (!plan_desc(p,au->data,au->len,&rd->next)) return -1;
     rd->next_ok=1;
    }
   }
   unsigned span=a->sil[i] ? (au->len==rd->fmt.ref.len ? 1u : t->span+1u) : 0;
   *t=(struct ub_aud_timing){slot+1,au->lead+spa-q->cost,1,a->sil[i],span,au->lead};
   continue;
  }
  if (!a->sil[i]) {
   if (!p->fmt->desc) { rd->next = p->ref_desc; rd->next_ok = 1; }
   else if (plan_desc(p, a->au[i].data, a->au[i].len, tmp)) { rd->next = *tmp; rd->next_ok = 1; }
   continue;
  }
  ref = rd->next_ok ? &rd->next : right_ref(a, p, i, fb, nau, tmp);
  if (!ref) ref = &rd->fmt.ref;
  if (!frame || !desc_same(built, ref)) {
   if (ub_aud_silence_au(ref, 0, a->silbuf + used, UB_AUD_SIL_BUF - used, &len) || len != sh->len) return -1;
   *built = *ref;
   frame = a->silbuf + used;
   used += len;
  }
  a->au[i].data = frame;
 }
 return 0;
}

/* A damaged AU of p at file time t (prepare +1; Loader 1's thread), charged to the plan's history under aud_mtx by the
 * shared rule (ub_ai_damage_charge). 1 when the limit is now broken: the plan fails. */
static int damaged(struct ub_bdv_audio *a, struct ub_aud_plan *p, int64_t t) {
 int over;
 LOCK(a);
 over = !ub_ai_damage_charge(&p->bad, t);
 UNLOCK(a);
 return over;
}

/* The file AUs a damaged AU's re-plan muted (rd->cor_lo..cor_hi) whose time [t0, t1) (timeline) the chunk's units
 * consume: fetched into buf (room bytes) and verified still, so a burst counts each damaged AU (Loader 1's thread;
 * a->fau is free once the segment is placed). The damaged AU itself (at cor_lo) was verified where it was found.
 * FETCH_OK, FETCH_FAIL above the plan's damage limit, or a fetch's own answer. */
static int muted(struct ub_bdv_audio *a, struct ub_aud_reader *rd, struct ub_aud_plan *p, int64_t d90, int64_t t0,
                 int64_t t1, uint8_t *buf, uint64_t room) {
 int64_t lo = t0 > rd->cor_lo ? t0 : rd->cor_lo + 1, hi = t1 < rd->cor_hi ? t1 : rd->cor_hi;
 if (lo>=hi || !p->fmt->prepare) return FETCH_OK;
 int c,rc=locate(a,rd,p,lo-d90,hi-d90,lo,0,&c);
 if (rc) return rc;
 if (c==UB_AUD_AUS_LATER) return FETCH_OK;
 if (c<0) return FETCH_FAIL;
 /* FILL can cover many more AUs than a chunk of their originals.
  * Keep played bytes intact and verify whole AUs in bounded batches. */
 for (int i=0; i<c;) {
  uint64_t from=a->fau_off[i], to=from;
  int end=i;
  while (end<c) {
   uint64_t next=a->fau_off[end]+a->fau[end].len;
   if (next<from || next-from>room) break;
   to=next; end++;
  }
  if (end==i) return FETCH_FAIL;
  gather(p,from,(uint32_t)(to-from),buf);
  for (;i<end;i++) {
   int check=p->fmt->prepare(p,buf+(a->fau_off[i]-from),a->fau[i].len);
   if (check<0 || (check>0 && damaged(a,p,a->fau[i].t))) return FETCH_FAIL;
  }
 }
 return FETCH_OK;
}

/* Keep any started AU exactly where it was. A failed plan can change
 * the untouched list, including its lengths, but cannot move the floor
 * back into an already emitted null packet. */
static int resume_plan(struct ub_bdv_audio *a, const struct ub_clip_geom *g, struct ub_clip_seg *sg,
                       const struct ub_clip_stream *st, const struct ub_aud_front *f, uint32_t n, uint32_t u, int64_t delay, uint32_t nf,const struct ub_aud_reader *rd) {
 uint32_t floor = 0, cc = 0, tail = 0;
 const struct ub_clip_hint *hint = NULL;
 int thd=st->stream_type==0x83;
 if (f || (thd && u>sg->u0)) {
  int64_t next;
  if (f) {
   floor = f->ord; cc = f->cc; tail = f->tail;
   next=f->next_time;
  } else {
   floor=ub_clip_ord(g,sg,u);
   next=2*(int64_t)(g->f+UB_CLIP_LEAD-g->lead)+
        (int64_t)ub_clip_div((uint64_t)u*2*UB_CLIP_UNIT45_DEN+UB_CLIP_UNIT45_NUM-1,UB_CLIP_UNIT45_NUM,NULL);
  }
  uint32_t first = ub_clip_au_first(a->au+tail,n,next);
  n -= first;
  for (uint32_t i = tail; first && i < n+tail; i++) {
   a->au[i] = a->au[first+i]; a->au_off[i] = a->au_off[first+i]; a->sil[i] = a->sil[first+i];
  }
  if (tail) {
   a->au[0] = f->au; a->place[0] = f->place; a->au_off[0] = 0; a->sil[0] = 0;
   uint32_t remaining = f->place.ord+f->place.m-floor;
   floor += remaining;
   cc = (cc+remaining) & 15u;
  }
  if (f && n<=UB_AUD_HINT_MAX && n == f->hints) hint = f->hint;
 }
 if (thd && n) n=thd_lengths(a,tail,tail+n,delay,nf,rd)-tail;
 for (uint32_t i = tail; i < tail+n; i++)
  if (!a->au[i].len || a->au[i].len > UB_AUD_CARRY_MAX) return -1;
 /* continuity padding stays best effort, as in the segment's first plan (ts.h cc_padded): a resumed segment is
  * never refused where a fresh plan of it would have been accepted */
 int placed = ub_clip_seg_suffix(g,sg,a->au+tail,n,st,0,a->place+tail,floor,cc,hint);
 if (placed < 0 || (placed && thd)) return -1;
 /* a silence AU the segment has no room for is a FILL that cannot be built (-2): a live plan fails, a failed plan's
  * pass keeps only this segment's tail, then nulls to its EP boundary (produce). A left-out file AU stays the plan's
  * own omission (ts.h ub_clip_seg_plan). */
 for (uint32_t i = tail; placed && i < tail+n; i++)
  if (!a->place[i].m && a->sil[i]) return -2;
 sg->total += tail; sg->n += tail;
 return 0;
}

/* Loader 1 stages into its spare arena slot. No pointer to a worker
 * buffer, silence buffer or earlier frontier survives here. */
static void stage_front(struct ub_bdv_audio *a, const struct ub_aud_reader *rd,
                        const struct ub_clip_geom *g, const struct ub_clip_seg *sg,
                        const struct ub_aud_front *old, uint32_t u, uint32_t stop, int blocked, int *fed) {
 struct ub_aud_front *f = a->staged;
 uint32_t lo = ub_clip_ord(g,sg,u), end = ub_clip_ord(g,sg,stop);
 f->valid = stop < sg->u1 || rd->fmt.ref.gen==UB_AUD_GEN_THD;
 f->allocation = rd->alloc_gen;
 f->segment = sg->s; f->unit = stop; f->ord = end; f->blocked = blocked;
 f->cc = old ? old->cc : 0;
 f->next_time = old ? old->next_time : sg->lo;
 f->tail = f->genuine = f->hints = 0;
 for (uint32_t i = 0; i < sg->total; i++) {
  const struct ub_clip_place *p = a->place+i;
  const struct ub_clip_au *au = a->au+i;
  if (p->ord >= end) {
   /* a hint that cannot hold the placement exactly is no hint: the suffix is placed again from the floor */
   if (f->hints>=UB_AUD_HINT_MAX || p->ord > 0xffffu || p->part[0].m > 0xffu || p->part[1].m > 0xffu) { f->hints = UB_AUD_HINT_MAX+1u; continue; }
   struct ub_clip_hint *h = f->hint+f->hints++;
   h->time = (uint32_t)(au->t-sg->lo); h->ord = (uint16_t)p->ord;
   h->m[0] = (uint8_t)p->part[0].m; h->m[1] = (uint8_t)p->part[1].m;
   continue;
  }
  /* left out by the plan (m 0, ord at the previous end): no packet, so neither the counter nor the proof moves */
  if (!p->m) { f->next_time = au->t+au->dur; continue; }
  uint32_t last = p->ord+p->m;
  int carried = !i && old && old->tail;
  int genuine = carried ? old->genuine && !rd->orphan : !a->sil[i] && p->ord >= lo;
  f->next_time = au->t+au->dur;
  f->cc = (p->cc+(last > end ? end : last)-p->ord) & 15u;
  if (last <= end) {
   if (genuine) *fed = 1;
  } else {
   f->tail = 1; f->genuine = genuine;
   f->place = *p; f->au = *au;
   memcpy(f->bytes,au->data,au->len);
   f->au.data = f->bytes;
  }
 }
}

/* Units [u0, u0 + n) of clip g into a->pack (Loader 1's thread, no stock mutex held): FILL of the reader's format, with
 * plan p's AUs (p 0: no data, silence on the whole timeline). Segments are planned on the timeline (file time plus the
 * delay, d90 0 for the packer: the same PTS, and silence before the file's start has a time >= 0). A damaged AU
 * (prepare +1) re-plans its segment: it and every later file AU of the segment are silence (rd->cor_lo, cor_hi), in this
 * chunk, the segment's later chunks and the neighbouring segments' windows, so each decides the same gaps; units an
 * earlier chunk committed keep their bytes. */
static int produce(struct ub_bdv_audio *a, struct ub_aud_reader *rd, const struct ub_clip_geom *g,
                   struct ub_aud_plan *p, int64_t d90, uint32_t u0, uint32_t n, int *fed, int empty) {
 const struct ub_clip_stream *st = &rd->fmt.st;
 struct ub_aud_sil sh;
 uint32_t u = u0, end = u0 + n;
 int thd=rd->fmt.ref.gen==UB_AUD_GEN_THD;
 unsigned edge=thd ? UB_THD_EDGE : UB_AUD_FILL_EDGE;
 if (empty || ub_aud_silence_shape(&rd->fmt.ref,&sh) || (!sh.repeat && !thd)) sh.dur=0;
 a->staged->timing=rd->front->valid ? rd->front->timing : (struct ub_aud_timing){0};
 if (thd && rd->front->valid) a->staged->fifo=rd->front->fifo;
 a->staged->valid = 0;
 *fed = 0;
 /* the chunk starts from the committed description */
 rd->next_ok = rd->desc_ok;
 if (rd->desc_ok) rd->next = rd->desc;
 while (u < end) {
  struct ub_clip_seg sg;
  uint32_t s, ia, ib, fb, i, stop, nau, nf = 0, whole, nsil = 0;
  int c;
  if (u >= g->units) { a->staged->valid = 0; nulls(g, st, u, end - u, a->pack + UB_CLIP_UNIT_BYTES * (u - u0)); break; }
  s = ub_clip_seg_of_unit(g, u);
  ub_clip_seg_of(g, s, 0, &sg);
  stop = sg.u1 < end ? sg.u1 : end;
  const struct ub_aud_front *old = rd->front;
  if (!old->valid || old->unit != u || old->segment != s) old = NULL;
  uint32_t tail = old && old->tail;
  int blocked = empty || (old && old->blocked);
  int later = old && old->later;
  if (p && !later) {
   int64_t lo=sg.lo-edge-d90, hi=sg.hi-d90;
   int64_t t=sg.lo+(int64_t)ub_clip_div((uint64_t)(u-sg.u0)*2u*UB_CLIP_UNIT45_DEN,UB_CLIP_UNIT45_NUM,0);
   int rc=locate(a,rd,p,lo,hi+edge,t,(uint32_t)(sg.hi-t),&c);
   if (rc) return rc;
   /* A committed silence choice holds through this EP, even if the
    * next chunk is requested after the units came. */
   if (c==UB_AUD_AUS_LATER) {   /* Log once per EP when a reader commits silence. */
    ub_log_line("bdv","audio late reserve=%u gen=%u through90=%llu",rd->r,rd->gen,(unsigned long long)hi);
    later=1; c=0;
   }
   if (c < 0) return FETCH_FAIL;
   nf = (uint32_t)c;
   for (i = 0; i < nf; i++) a->fau[i].t += d90;
   /* the re-planned rest of a segment with a damaged AU: a gap (the window keeps the AUs around it in order) */
   if (rd->cor_lo < rd->cor_hi) {
    uint32_t k = 0;
    for (i = 0; i < nf; i++)
     if (a->fau[i].t < rd->cor_lo || a->fau[i].t >= rd->cor_hi) { a->fau[k] = a->fau[i]; a->fau_off[k++] = a->fau_off[i]; }
    nf = k;
   }
  }
  c = blocked ? 0 : fill(a->fau, a->fau_off, nf, sg.lo, sg.hi, d90, &sh,
                         a->au+tail, a->au_off+tail, a->sil+tail, UB_AUD_SEG_AUS-tail);
  if (thd) { LOCK(a); a->staged->eof=p ? p->end : 0; UNLOCK(a); }
  int planned = c < 0 ? -1 : resume_plan(a,g,&sg,st,old,(uint32_t)c,u,d90,nf,rd);
  /* the failed plan's silence does not fit this EP segment: its tail, then nulls to this EP boundary only; the next
   * segment, in this copy or a later one, plans FILL again */
  if (planned == -2 && !p) { blocked = 1; planned = resume_plan(a,g,&sg,st,old,0,u,d90,0,rd); }
  if (planned) return FETCH_FAIL;
  nau = sg.total;
  ub_clip_seg_aus_in(g, &sg, a->place, u, stop, &ia, &ib, &whole);
  if (tail && !ia) ia = 1;  /* its bytes and description already belong to this reader */
  {
   /* the bytes of exactly the file AUs these units carry: one span of the file, fetched in worker-sized pieces. A
    * reader that never emitted a description and has silence here also fetches the segment's later file AUs (as far
    * as the staging holds them), so its silence copies the first one to the right that carries a description
    * whatever the chunk's bounds; those bytes are validated and not emitted. */
   uint64_t lo = UINT64_MAX, hi = 0;
   fb = ib;
   for (i = ia; i < ib; i++) nsil += a->sil[i];
   if (p && p->fmt->desc && !rd->next_ok && nsil) {
    fb = nau;
    if (thd) {
     fb=ib;
     while (fb<nau && a->sil[fb]) fb++;
     if (fb<nau) fb++;
    }
   }
   for (i = ia; i < fb; i++) {
    uint64_t l2 = a->au_off[i] < lo ? a->au_off[i] : lo, h2 = a->au_off[i] + a->au[i].len > hi ? a->au_off[i] + a->au[i].len : hi;
    if (a->sil[i]) continue;
    if (i >= ib && h2 - l2 > UB_AUD_STAGING) { fb = i; break; }
    lo = l2;
    hi = h2;
   }
   if (lo < hi) {
    if (hi - lo > UB_AUD_STAGING) return FETCH_FAIL;
    gather(p,lo,(uint32_t)(hi-lo),a->staging);
    for (i = ia; i < fb; i++) {
     int pr;
     if (a->sil[i]) continue;
     a->au[i].data = a->staging + (a->au_off[i] - lo);
     /* fetched for this request only, so each AU is prepared exactly once */
     pr = p->fmt->prepare ? p->fmt->prepare(p, a->staging + (a->au_off[i] - lo), a->au[i].len) : 0;
     if (pr < 0) return FETCH_FAIL;
     if (pr > 0) break;
    }
    if (i < fb) {
    /* Replace damaged AU i and the rest of its segment with silence from the committed frontier.
      * Exceeding the damage limit fails the plan. Keep serving silence until the controller restores disc audio. */
     if (damaged(a, p, a->au[i].t - d90)) return FETCH_FAIL;
     rd->cor_lo = a->au[i].t;
     rd->cor_hi = sg.hi;
     continue;
    }
   }
   if (p && rd->cor_lo < rd->cor_hi && ia < ib) {
    uint64_t used = lo < hi ? hi - lo : 0;
    int rc = muted(a, rd, p, d90, a->au[ia].t, ib < nau ? a->au[ib].t : sg.hi, a->staging + used, UB_AUD_STAGING - used);
    if (rc != FETCH_OK) return rc;
   }
  }
  if (silence_bytes(a, rd, p, ia, ib, fb, nau, &sh)) return FETCH_FAIL;
  for (i = tail; i < nau; i++)
   if (i < ia || i >= ib) a->au[i].data = 0;
  stage_front(a,rd,g,&sg,old,u,stop,blocked,fed);
  a->staged->later=later;
  for (; u < stop; u++) ub_clip_unit(g, &sg, u, a->au, a->place, st, 0, a->pack + UB_CLIP_UNIT_BYTES * (u - u0));
 }
 return FETCH_OK;
}

/* Limit the wait for AVBuf space per chunk (Loader 1's thread; the call's own state). */
struct f1 { uint8_t on, seen; uint32_t lo, tick, ticks; uint64_t acc, w0, wt; };
/* One more busy answer: 1 when the bound is reached (audio.h, UB_AUD_F1_*). */
static int f1_busy(struct ub_bdv_audio *a, struct f1 *b) {
 uint64_t t = now(a);
 uint32_t lo, tick;
 if (!b->on) { b->on = 1; b->w0 = t; }
 /* no clock record yet: the bound never fires (a stop, close or cancel still ends the wait) */
 if (a->stock->title_clock(&lo, &tick)) return 0;
 if (!b->seen) { b->seen = 1; b->lo = lo; b->tick = tick; b->wt = b->w0 = t; return 0; }
 if (tick != b->tick) {
  uint32_t dt = lo - b->lo;                    /* modulo 2^32: a backward step is a large advance */
  uint64_t dw = t - b->wt;
  if (dt) {
   if (a->stock->pce_state() == UB_AUD_PCE_PLAY && dt <= UB_AUD_F1_STEP45 && 4ull * dt <= 225ull * dw + 45000ull) {
    b->acc += dt;
    b->ticks++;
   } else {
    b->w0 = t;
    b->acc = 0;
    b->ticks = 0;
   }
  }
  b->lo = lo;
  b->tick = tick;
  b->wt = t;
 }
 return b->acc >= UB_AUD_F1_ACC45 && b->ticks >= UB_AUD_F1_TICKS && t - b->w0 >= UB_AUD_F1_WALL_MS;
}

/* FsAvRead for our handle, on Loader 1's thread with the loader mutex held at entry and at return.
 *
 * Stock's CacheRead (0x1460a4) asks for any whole span of cache segments: a first read after a seek or a short
 * PlayItem spans 2-3 segments, a trick-play read 7-9; its only bound is free segments * 0xc0000. So the request is
 * served in chunks split at absolute 4096-packet boundaries (no copy crosses a segment), each produced into the one
 * pack buffer and committed exactly as one segment: its own ticket, 2 s deadline and park check, and the check under
 * both stock mutexes before its copy. Between chunks both stock mutexes are released, as FsAvRead releases them across
 * its wait, so a cancel or a free lands there and the next check sees it. Stock gets rc 0 and *ret = size only after
 * the last chunk. On terminal copy failure CacheRead (1.82/1.85, 0x1460a4) substitutes the requested length
 * for ERROR, leaving a false cache hit. PARTIAL preserves the committed byte count and reaches the event
 * wait via 0x132d32. A short in-flight chunk never advances c.
 *
 * Answers (stock's reactions, 1.82 = 1.85): ABORT 0xa0040002 makes LoaderReadMedia re-dispatch the same request at
 * once (0x132d0c -> 0x132558 -> sched_yield 0x1325ec), so reserve it for a cancel, a reader
 * or session close, a changed AVBuf or the end of a park. Other errors stop Loader 1 until its next event (running := 0,
 * 0x132d32). Keep ERROR for invalid requests. Busy waits with both mutexes released until progress,
 * cancellation or a confirmed decoder failure. */
uint32_t ub_aud_read(struct ub_bdv_audio *a, uint32_t n, uint32_t handle, uint32_t size, uint32_t seq, uint32_t unit,
                     uint64_t *ret, int held_loader) {
 const struct ub_aud_stock *s = a->stock;
 struct ub_aud_reader *rd;
 struct ub_aud_plan *p = 0;
 struct ub_clip_geom g;
 uint32_t ticket = 0, units, part, c, c0, end, rc = 0;
 uint64_t deadline = 0;
 int fed = 0, wake_ctl = 0, bound = 0;
 *ret = 0;
 /* our clips live on Loader 1, read by CacheRead with the loader mutex held (0x1460a4); anything else would make
  * us wait holding a stock lock we cannot release */
 if (n != 1u || !held_loader) return UB_AUD_ERROR;
 s->lock(s->reader_mutex(n));
 LOCK(a);
 rd = reader_of(a, handle);
 units = (uint32_t)ub_clip_div(size, UB_CLIP_UNIT_BYTES, &part);
 if (!rd || rd->h6 != UB_AUD_H6_IDLE || !size || size > UB_AUD_READ_MAX || part || (unit & (UB_CLIP_UNIT_PACKETS - 1u)) ||
     geom_locked(a, rd->load, rd->k, &g)) {
  UNLOCK(a);
  s->unlock(s->reader_mutex(n));
  return UB_AUD_ERROR;
 }
 c0 = c = unit >> 5;
 end = c + units;
 rd->h6 = UB_AUD_H6_BUSY;
 uint32_t serving_id = a->host.facts.serving;
 struct ub_aud_feed *f = &a->host.feed;
 rd->cancelled = 0;                          /* from here a cancel holds for every chunk of the request */
 rd->avbuf = s->avbuf_id(n);
 rd->alloc_gen = a->alloc_gen;
 if (rd->front->valid && (rd->front->unit != c || rd->front->allocation != rd->alloc_gen)) rd->front->valid = 0;
 if (rd->data && rd->plan && rd->plan->res.mem) {
  p = rd->plan;
  p->ref++;                         /* held for this request: the reader's own reference may go with a close */
 }
 for (;;) {
  /* chunk [c, ce): up to the next 4096-packet boundary (aud_mtx, reader and loader mutex held here) */
  uint32_t ce = (c + UB_AUD_SEG_UNITS) & ~(UB_AUD_SEG_UNITS - 1u), cn, avbuf;
  uint64_t done = 0;
  int parked, use, out = UB_AUD_OUT_ABORT, ok, cfed = 0, crc = 0;
  struct f1 busy = { 0 };
  if (ce > end) ce = end;
  cn = ce - c;
  ticket = ++rd->ticket;
  /* a continuation only for the binding this reader opened: a fresh load or a rebinding since (bgen, under aud_mtx,
   * before every chunk, so one landing during a copy ends it at the next chunk) is a discontinuity */
  if (rd->front->valid && rd->gen != a->bgen[rd->r]) rd->front->valid = 0;
  deadline = now(a) + UB_AUD_DEADLINE_MS;
  f->item = rd->k; f->unit = c;
  parked = a->closing || rd->close_pending || s->type8();
  /* a plan that failed, or a load stock closed, gives silence from this chunk on */
  use = !parked && p && !p->failed && !p->muted && a->load[rd->load].state == UB_AUD_LOAD_LIVE;
  UNLOCK(a);
  s->unlock(s->reader_mutex(n));
  s->unlock(s->loader_mutex(n));

  if (parked) park(a, rd, deadline);
  else {
   int r = use ? produce(a, rd, &g, p, rd->d90, c, cn, &cfed, 0) : FETCH_FAIL;
   if (r == FETCH_OK) out = UB_AUD_OUT_DATA;
   else if (r == FETCH_FAIL) {
    if (use) {
     /* a read error, a changed stick or the deadline: this plan serves silence from now on (FILL at once) */
     LOCK(a);
     ub_ah_changed(&a->host);
     p->failed = 1;
     UNLOCK(a);
     ub_aud_wake(a->ctl_fd);
    }
    /* silence of the reader's format from the next AU none of whose bytes committed, the carried tail first; if
     * that cannot be built, the empty pass: the tail, then nulls to the EP boundary (no file access, generator or
     * new AU, so it cannot fail for a valid frontier). Plain nulls stay the last resort and drop the frontier. */
    if (produce(a, rd, &g, 0, rd->d90, c, cn, &cfed, 0) != FETCH_OK &&
        produce(a, rd, &g, 0, rd->d90, c, cn, &cfed, 1) != FETCH_OK) {
     a->staged->valid = 0;
     nulls(&g, &rd->fmt.st, c, cn, a->pack);
    }
    cfed = 0;
    out = UB_AUD_OUT_NULLS;
   } else if (r == FETCH_PARK) park(a, rd, deadline);
  }

  s->lock(s->loader_mutex(n));
  s->lock(s->reader_mutex(n));
  uint32_t retry_ms = UB_AUD_COPY_RETRY_MS;
  for (;;) {
   /* consumed before the check: a stop after it wakes the busy wait below */
   drain(rd->wake_fd);
   LOCK(a);
   if (p && p->res.read) {                       /* packed: the ring belongs to the worker again */
    p->res.read = 0;
    if (p->muted || p->failed) ub_aud_wake(a->w.wake_fd);
   }
   avbuf = s->avbuf_id(n);
   /* the commit: under loader and reader mutex, so no cancel (0x1049ac) or free (0x103694) can come between this
    * check and the copy's return */
   ok = (out == UB_AUD_OUT_DATA || out == UB_AUD_OUT_NULLS) && !rd->cancelled && !a->closing && !rd->close_pending &&
        rd->alloc_gen == a->alloc_gen && rd->avbuf == avbuf && avbuf != 0xffffffffu;
   UNLOCK(a);
   if (!ok) { rc = UB_AUD_ABORT; break; }
   crc = s->copy(a->pack, avbuf, seq, c << 5, cn * UB_CLIP_UNIT_BYTES, &done);
   __atomic_store_n(&a->host.copy_rc, crc, __ATOMIC_RELAXED), __atomic_store_n(&a->host.copy_at, now(a), __ATOMIC_RELAXED);   /* for the log */
   if (!crc && done == cn * UB_CLIP_UNIT_BYTES) {
    struct ub_aud_front *previous = rd->front;
    rd->front = a->staged;
    a->staged = previous;
    rd->orphan = 0;
    /* the decoder has the chunk: its last description is the reader's now */
    if (rd->next_ok) { rd->desc = rd->next; rd->desc_ok = 1; }
    break;
   }
   /* libsdl refused a parameter or copied short: never reported as read, and not the file's fault (the plan stays) */
   if (crc != UB_AUD_SDL_BUSY) { rc = UB_AUD_PARTIAL; break; }
   /* The integrated controller decides decoder progress even without
    * another copy. Standalone readers retain their bounded wait. */
   if (!ub_ah_running(&a->host) && f1_busy(a, &busy)) { rc = UB_AUD_PARTIAL; bound = 1; break; }
   /* Wait with both mutexes released as in stock FsAvRead (0x104210). Cancel, reader close or API_Close wakes us. */
   s->unlock(s->reader_mutex(n));
   s->unlock(s->loader_mutex(n));
   s->wait(rd->wake_fd, retry_ms);
   retry_ms = retry_ms < UB_AUD_COPY_MAX_MS/2u ? retry_ms*2u : UB_AUD_COPY_MAX_MS;
   s->lock(s->loader_mutex(n));
   s->lock(s->reader_mutex(n));
  }
  if (rc) break;
  if (out == UB_AUD_OUT_DATA && cfed) fed = 1;
  c = ce;
  if (c >= end) break;
  LOCK(a);
 }
 if (!rc) *ret = size;
 else {
  if (rc == UB_AUD_PARTIAL) *ret = (uint64_t)(c - c0) * UB_CLIP_UNIT_BYTES;
  if (c != c0) rd->orphan = 1;  /* preserve the bytes, withhold proof */
 }
 LOCK(a);
 f->unit = c;
 if (!f->first && c != c0) f->first = (uint32_t)now(a) - f->start;
 struct ub_aud_facts *facts = &a->host.facts;
 if (!rc && !rd->cancelled && !rd->close_pending && !a->closing && serving_id == facts->serving &&
     rd->serve && rd->load == a->cur && rd->load < a->n_loads && rd->gen == a->bgen[rd->r] &&
     facts->gen == rd->gen && facts->stream == a->last_start_index+1 &&
     facts->stream == a->load[rd->load].n_d+rd->r+1u && facts->allocation == rd->alloc_gen &&
     facts->start == a->start_seq && rd->alloc_gen == a->alloc_gen) {
  facts->copied++;
  if (fed) facts->fed = ticket;
 }
 /* A whole file AU may span several successful contiguous copies.
  * A failed request never contributes its committed prefix as proof. */
 if (!rc && fed && rd->gen == a->bgen[rd->r] && a->ev.fed_gen[rd->r] != rd->gen) {   /* never for a replaced binding */
  a->ev.fed_gen[rd->r] = rd->gen;
 }
 /* If the standalone wait expires, fail the plan so subsequent requests receive silence. */
 if (bound && p && !p->failed) { ub_ah_changed(&a->host); p->failed = 1; wake_ctl = 1; }
 ub_aud_plan_put_locked(a, p);
 rd->h6 = UB_AUD_H6_IDLE;
 if (rd->close_pending) close_slot(a, rd);
 /* an unsettled Off waits for no read of ours in flight: this exit may be what it waits for */
 if (off_pending(a)) wake_ctl = 1;
 UNLOCK(a);
 s->unlock(s->reader_mutex(n));
 if (wake_ctl) ub_aud_wake(a->ctl_fd);
 return rc;
}

/* ---------------------------------------------------------------- the controller's side */

/* r may get a new binding (aud_mtx held). The reserve stock last started stays pinned until a start call for another
 * index: a seek's reopen of it must keep serving what it served. A reserve with an open reader keeps its binding:
 * stock may reuse that element at its next start without an open (0x12feac). */
static int rebindable(struct ub_bdv_audio *a, uint32_t r, uint32_t announced) {
 return r < UB_CLIP_RESERVES && reserve_of(a, announced) != r && !a->open_count[r] && a->starting_slot != r &&
        a->pending_target != r && !(a->held.on && a->held.r == r) &&
        !(a->cur != UB_AUD_NONE && a->last_start_index == a->load[a->cur].n_d + r);
}

/* A rebind needs stock's AVL change state IDLE: a deferred or requested change could still make the reserve current
 * (AVL_ChangeStreamId stores the request, 0x1190e0 defers it on bit 25). The snapshot is taken before aud_mtx (stock's
 * order is AVL mutex -> aud_mtx) and only for a requested rebind; an IDLE one also ends a hold (aud_mtx held after). */
static int rebind_idle(struct ub_bdv_audio *a, int idle) {
 if (idle) a->held.on = 0;
 return idle;
}

static uint32_t bind_locked(struct ub_bdv_audio *a, uint32_t r, struct ub_aud_plan *plan, int32_t delay_ms) {
 ub_ah_changed(&a->host);
 if (plan) plan->ref++;
 ub_aud_plan_put_locked(a, a->bind[r].plan);
 a->bind[r].plan = plan;
 a->bind[r].delay_ms = delay_ms;
 return ++a->bgen[r];
}

#ifdef UB_HOST_TEST
/* Host-test seams over rebindable and bind_locked: the controller binds through ub_ah_bind. */
int ub_aud_rebind(struct ub_bdv_audio *a, uint32_t r, uint32_t announced, struct ub_aud_plan *plan, int32_t delay_ms,
                  uint32_t *gen) {
 int rc = -1, idle = a->stock->avl_state() == UB_BDV_AVL_IDLE;
 LOCK(a);
 expire_start(a);
 if (rebind_idle(a, idle) && rebindable(a, r, announced)) {
  *gen = bind_locked(a, r, plan, delay_ms);
  rc = 0;
 }
 UNLOCK(a);
 return rc;
}

/* Alternation: Loader 1's open elements all belong to the SubPath it started last (0x12ff98 closes every element first
 * when its target is not open), so after a switch at most one reserve holds open readers and the other is free. */
int ub_aud_rebind_free(struct ub_bdv_audio *a, uint32_t announced, struct ub_aud_plan *plan, int32_t delay_ms, uint32_t *r,
                       uint32_t *gen) {
 uint32_t i;
 int rc = -1, idle = a->stock->avl_state() == UB_BDV_AVL_IDLE;
 LOCK(a);
 expire_start(a);
 for (i = 0; i < UB_CLIP_RESERVES && rc && rebind_idle(a, idle); i++)
  if (rebindable(a, i, announced)) {
   *gen = bind_locked(a, i, plan, delay_ms);
   *r = i;
   rc = 0;
  }
 UNLOCK(a);
 return rc;
}
#endif

void ub_aud_set_inject(struct ub_bdv_audio *a, int on) { __atomic_store_n(&a->inject, (uint8_t)(on != 0), __ATOMIC_RELEASE); }

/* ---------------------------------------------------------------- settlement */

static uint32_t begin_locked(struct ub_bdv_audio *a, uint32_t r, uint32_t gen, uint32_t idx, uint32_t k) {
 uint32_t id;
 if (a->att.id != a->att.settled || (r != UB_AUD_NONE && (r >= UB_CLIP_RESERVES || gen != a->bgen[r]))) return 0;
 id = a->att.id + 1u ? a->att.id + 1u : 1u;
 /* a pick's target index is its reserve's in the load current now (the one the attempt is made for) */
 if (r != UB_AUD_NONE) idx = a->cur != UB_AUD_NONE ? a->load[a->cur].n_d + r : UB_AUD_NONE;
 /* an attempt that names no stream could never be selected nor settled: none begins */
 if (idx == UB_AUD_NONE) return 0;
 a->att = (struct ub_aud_attempt){ .id = id, .settled = a->att.settled, .r = r, .gen = r == UB_AUD_NONE ? UB_AUD_NONE : gen,
                                   .idx = idx, .k = k, .epoch = a->cur_epoch, .begun_at = now(a),
                                   .mm_id = a->cur != UB_AUD_NONE ? a->load[a->cur].mm_id : 0u };
 a->pending_target = r;
 /* evidence counts from here on, before the return too (the AVL thread may run the change before the select
  * returns); nothing recorded for an earlier attempt or before this begin is this attempt's */
 clear_evidence(a);
 return id;
}

uint32_t ub_aud_attempt_begin(struct ub_bdv_audio *a, uint32_t r, uint32_t gen, uint32_t idx, uint32_t k) {
 uint32_t id;
 if (!__atomic_load_n(&a->ready, __ATOMIC_ACQUIRE)) return 0;
 LOCK(a);
 id = begin_locked(a, r, gen, idx, k);
 UNLOCK(a);
 return id;
}

/* Commit the two representations of an admitted plan together. The
 * controller id never doubles as a native binding generation. */
int ub_ah_bind(struct ub_bdv_audio *a, const struct ub_ac_effect *e, struct ub_aud_plan *p, uint32_t ticket) {
 struct ub_aud_host *h = &a->host;
 struct ub_ac *c = &h->core;
 uint32_t r = e->stream-c->load.discs-1u;
 if (!h->selection || e->op != AC_BIND || !p || r >= UB_CLIP_RESERVES || !ticket ||
     c->a.ticket != ticket || !ub_ah_back(h) || c->a.stage != AC_POSITION || e->serial != c->serial ||
     c->a.id != e->attempt || e->binding != c->a.id || a->stock->avl_state() != UB_BDV_AVL_IDLE) return 0;
 LOCK(a);
 expire_start(a);
 int ok = a->cur < a->n_loads && a->cur_epoch == c->load.epoch && !a->closing &&
          a->load[a->cur].mm_id == c->load.mm && h->observed == h->facts.version &&
          ub_aud_position(p,h)==1 && p->media_gen == c->load.h.media && p->size == h->waiting.size &&
          a->bgen[r] < UINT32_MAX-1 && a->att.id == a->att.settled &&
          rebind_idle(a,1) && rebindable(a,r,h->facts.announced-1u);
 if (ok) {
  h->binding_gen[r] = bind_locked(a,r,p,0);
  h->native_attempt = begin_locked(a,r,h->binding_gen[r],UB_AUD_NONE,UB_AUD_NONE);
  h->dispatch_attempt = e->attempt;
  c->bound[r] = (struct ub_ac_plan){.binding=e->binding,.revision=c->a.revision,
                                  .back=ub_ah_back(h),.eligible=1,.end=ub_aud_end(p)};
  c->a.stream = e->stream;
  c->a.binding = e->binding;
  c->a.stage = AC_SELECT;
 }
 UNLOCK(a);
 return ok;
}

/* The controller alone decides every return, through teardown too. */
int ub_aud_fence_holds(struct ub_bdv_audio *a, const struct ub_aud_fence *f, uint32_t mm_open) {
 return __atomic_load_n(&a->cur_epoch, __ATOMIC_ACQUIRE) == f->epoch && (!f->mm_id || f->mm_id == mm_open);
}

void ub_aud_attempt_returned(struct ub_bdv_audio *a, uint32_t id, uint32_t rc) {
 if (!__atomic_load_n(&a->ready, __ATOMIC_ACQUIRE)) return;
 LOCK(a);
 if (id && id == a->att.id && id != a->att.settled && !a->att.returned) {
  a->att.returned = rc ? UB_AUD_RET_REFUSED : UB_AUD_RET_ACCEPTED;
  a->att.ret_at = a->att.at = now(a);
  /* Count deferred playback time from the select's return. */
  a->att.def_seen = !a->stock->title_clock(&a->att.def_lo, &a->att.def_tick);
 }
 UNLOCK(a);
}

/* An attempt's end, with or without a receipt (aud_mtx held). */
static void end_attempt(struct ub_bdv_audio *a) {
 a->att.settled = a->att.id;
 a->pending_target = UB_AUD_NONE;
 clear_evidence(a);
}

void ub_aud_attempt_drop(struct ub_bdv_audio *a, uint32_t id) {
 if (!__atomic_load_n(&a->ready, __ATOMIC_ACQUIRE)) return;
 LOCK(a);
 if (id && id == a->att.id && id != a->att.settled && !a->att.returned) end_attempt(a);
 UNLOCK(a);
}

static int ours_open(const struct ub_bdv_audio *a) { return a->open_count[0] || a->open_count[1]; }

/* The Off's completion (aud_mtx held). Stock's Off (0x115ebc) makes the disc stream current through the getter
 * (disc_start) and stops Loader 1 without closing our elements: state 8 under its mutex, then 4 (0x1325c4). Loader 1
 * reads only in 0x10/0x40, and every way back into them stores 0x10 under its mutex before a read of ours is admitted
 * (which takes aud_mtx), while a restart's START or open of ours voids disc_start first. So this sample, taken under
 * aud_mtx, either precedes every read of ours since the stop or sees the restart. Nothing of ours may be in flight. */
static int off_done(struct ub_bdv_audio *a) {
 uint32_t i, st;
 if (!a->ev.disc_start || __atomic_load_n(&a->host.facts.refused, __ATOMIC_ACQUIRE)) return 0;
 for (i = 0; i < UB_AUD_READERS; i++)
  if (a->rd[i].open && a->rd[i].h6 != UB_AUD_H6_IDLE) return 0;
 if (!ours_open(a)) return 1;
 st = a->stock->loader_state(1);
 return st != UB_AUD_L1_STARTING && st != UB_AUD_L1_READING;
}

/* The attempt settles with outcome and reason (aud_mtx held): one receipt, then it is over. */
static void settle(struct ub_bdv_audio *a, uint8_t outcome, uint8_t reason, struct ub_aud_receipt *o) {
 const struct ub_aud_attempt *t = &a->att;
 *o = (struct ub_aud_receipt){ .kind = UB_AUD_RCPT_SETTLED, .outcome = outcome, .reason = reason,
                               .id = t->id, .r = t->r, .gen = t->gen, .k = UB_AUD_NONE };
 if (outcome == UB_AUD_SETTLE_OK && t->r != UB_AUD_NONE) {
  /* a select within the last 2 s of PlayItem k starts at k + 1 (0x0fec90 skips k): the receipt says so */
  o->k = a->ev.start_k;
  o->next_part = t->k != UB_AUD_NONE && o->k != UB_AUD_NONE && o->k > t->k;
 }
 /* stock may still make an expired deferral current: its reserve stays out of every rebind until a snapshot reads IDLE */
 if (reason == UB_AUD_RSN_DEFERRED_TOO_LONG && t->r != UB_AUD_NONE)
  a->held = (__typeof__(a->held)){ .id = t->id, .r = t->r, .gen = t->gen, .on = 1 };
 end_attempt(a);
}

static void soon(uint64_t *wake_at, uint64_t t) { if (t < *wake_at) *wake_at = t; }

/* Deferral limit (aud_mtx held): 30 s of title time after the return, counting advancing records only and at most 2 s
 * per step (a pause stands, a jump counts as 2 s); wall time while no record was ever seen. */
static int defer_expired(struct ub_bdv_audio *a, uint64_t at) {
 struct ub_aud_attempt *t = &a->att;
 uint32_t lo, tick;
 if (!a->stock->title_clock(&lo, &tick)) {
  if (!t->def_seen) {
   t->def_seen = 1;
   t->def_lo = lo;
   t->def_tick = tick;
  } else if (tick != t->def_tick) {
   int32_t dt = (int32_t)(lo - t->def_lo);
   if (dt > 0) t->def_acc += (uint32_t)dt > UB_AUD_F1_STEP45 ? UB_AUD_F1_STEP45 : (uint32_t)dt;
   t->def_lo = lo;
   t->def_tick = tick;
  }
 }
 return t->def_seen ? t->def_acc >= UB_AUD_DEFER_CAP45 : expired(at, t->ret_at, UB_AUD_DEFER_CAP_MS);
}

/* The WEDGED latch (aud_mtx held): set when start calls of one index came with gaps under 1 s for 10 s of wall time,
 * the last one under 1 s ago, no START of ours since (ub_aud_start ends the run) and 0xb3a590 bit 28 set (relaxed: the
 * dispatcher holds the AVL mutex through the whole change loop); cleared when bit 28 reads clear. While set the gate
 * refuses every Helper MM request. 1: set now; 2: cleared now. */
static int wedge_judge(struct ub_bdv_audio *a, uint64_t at, uint64_t *wake_at) {
 if (a->wedge.latched) {
  if (a->stock->avl_running()) { soon(wake_at, at + UB_AUD_WEDGE_POLL_MS); return 0; }
  a->wedge.latched = 0;
  a->wedge.idx = UB_AUD_NONE;
  a->stock->set_wedged(0);
  return 2;
 }
 if (a->wedge.idx == UB_AUD_NONE || at < a->wedge.last || at - a->wedge.last >= UB_AUD_WEDGE_GAP_MS ||
     a->wedge.last - a->wedge.first < UB_AUD_WEDGE_MS || !a->stock->avl_running())
  return 0;
 a->wedge.latched = 1;
 a->stock->set_wedged(1);
 soon(wake_at, at + UB_AUD_WEDGE_POLL_MS);
 return 1;
}

/* The completion of the unsettled attempt (aud_mtx held). */
static int completed(struct ub_bdv_audio *a) { return a->att.r != UB_AUD_NONE ? a->ev.started : off_done(a); }

int ub_aud_judge(struct ub_bdv_audio *a, uint32_t announced, struct ub_aud_receipt *out, uint64_t *wake_at) {
 struct ub_aud_attempt *t = &a->att;
 uint64_t at;
 uint32_t cand = 0, late_r = UB_AUD_NONE, w_idx;
 int got = 0, w;
 enum ub_bdv_avl rx;
 *wake_at = UINT64_MAX;
 if (!__atomic_load_n(&a->ready, __ATOMIC_ACQUIRE)) return 0;
 LOCK(a);
 at = now(a);
 w_idx = a->wedge.idx;
 w = wedge_judge(a, at, wake_at);
 if (t->id != t->settled) {
  /* the completion is tested before the deadline's outcome: the controller's pass at the deadline (its poll wakes
   * there) takes what the hooks recorded by then */
  if (t->ended) { settle(a, UB_AUD_SETTLE_FAILED_START, t->ended, out); got = 1; }
  else if (!t->returned) {
   /* When the gate refuses a select, retry Off. A pick expires BUSY 2 s after it began. */
   if (t->refused && t->r != UB_AUD_NONE && expired(at, t->begun_at, UB_AUD_DEADLINE_MS)) {
    settle(a, UB_AUD_SETTLE_FAILED_START, UB_AUD_RSN_BUSY, out);
    got = 1;
   } else if (t->refused) {
    if (t->r == UB_AUD_NONE || at < t->retry_at) soon(wake_at, t->retry_at);
    if (t->r != UB_AUD_NONE) soon(wake_at, t->begun_at + UB_AUD_DEADLINE_MS);
   }
  } else if (t->returned == UB_AUD_RET_REFUSED) { settle(a, UB_AUD_SETTLE_REFUSED, UB_AUD_RSN_NONE, out); got = 1; }
  else if (completed(a)) { settle(a, UB_AUD_SETTLE_OK, UB_AUD_RSN_NONE, out); got = 1; }
  else if (t->called || t->epoch != a->cur_epoch) {
   /* Use the rolling deadline once stock starts the change or the attempt's load is replaced. */
   uint64_t due = attempt_due(a);
   if (at >= due) {
    settle(a, announced != t->idx ? UB_AUD_SETTLE_MOVED : UB_AUD_SETTLE_FAILED_START, UB_AUD_RSN_NONE, out);
    got = 1;
   } else soon(wake_at, due);
  } else if (defer_expired(a, at)) {
   /* The change may still be pending in stock. Expiry must never trigger a restore. */
   settle(a, UB_AUD_SETTLE_FAILED_START, UB_AUD_RSN_DEFERRED_TOO_LONG, out);
   got = 1;
  } else if ((rx = a->stock->avl_relaxed()) != UB_BDV_AVL_IDLE) {
   t->deferred |= rx != UB_BDV_AVL_UNKNOWN;               /* Only an idle reading needs confirmation. */
   soon(wake_at, at + UB_AUD_DEFER_POLL_MS);
  } else {
   cand = t->id;                                          /* Confirm IDLE under the AVL mutex before settling. */
  }
 }
 if (a->held.late == 1) { a->held.late = 2; late_r = a->held.r; }
 UNLOCK(a);
 if (cand) {
  /* the snapshot takes the AVL mutex by trylock: never with aud_mtx held (stock's order is AVL mutex -> aud_mtx) */
  enum ub_bdv_avl st = a->stock->avl_state();
  LOCK(a);
  at = now(a);
  /* settled only if nothing changed meanwhile: the same attempt, still without a start call or completion */
  if (t->id == cand && t->id != t->settled && t->returned == UB_AUD_RET_ACCEPTED && !t->called && t->epoch == a->cur_epoch &&
      !completed(a)) {
   if (st == UB_BDV_AVL_IDLE) {
    settle(a, announced != t->idx ? UB_AUD_SETTLE_MOVED : UB_AUD_SETTLE_FAILED_START, UB_AUD_RSN_NONE, out);
    got = 1;
   } else {                                           /* Recheck UNKNOWN on the next pass. */
    t->deferred |= st != UB_BDV_AVL_UNKNOWN;
    soon(wake_at, at + UB_AUD_DEFER_POLL_MS);
   }
  } else soon(wake_at, at);                               /* changed meanwhile: judge again at once */
  UNLOCK(a);
 }
 if (w == 1) ub_log_line("bdv", "audio: WEDGED: start calls of index %u for 10 s with the change loop running; no Helper select",
                         (unsigned)w_idx);
 if (w == 2) ub_log_line("bdv", "audio: WEDGED cleared (the change loop ended)");
 if (late_r != UB_AUD_NONE) ub_log_line("bdv", "audio: reserve %u started after its pick expired deferred", (unsigned)late_r);
 return got;
}


int ub_aud_select(struct ub_bdv_audio *a, uint32_t id) {
 uint32_t stream, rc = 0;
 struct ub_aud_fence f;
 int sel;
 if (!__atomic_load_n(&a->ready, __ATOMIC_ACQUIRE)) return UB_AUD_SEL_ENDED;
 LOCK(a);
 if (!a->host.selection || (ub_ah_running(&a->host) && (id != a->host.native_attempt ||
                          !__atomic_load_n(&a->host.permit, __ATOMIC_SEQ_CST))) ||
     !id || id != a->att.id || id == a->att.settled || a->att.returned || a->att.ended || a->att.idx == UB_AUD_NONE) {
  UNLOCK(a);
  return UB_AUD_SEL_ENDED;
 }
 stream = a->att.idx + 1u;
 /* its index belongs to the load it was made for: after a playlist change (a retry behind a closed gate can outlive
  * one) it is never selected, it ends FAILED_START STALE. An Off or return while WEDGED: a terminal receipt now,
  * never a retry until the gate opens. */
 if (a->att.epoch != a->cur_epoch || (a->att.r == UB_AUD_NONE && a->wedge.latched)) {
  a->att.ended = a->att.epoch != a->cur_epoch ? UB_AUD_RSN_STALE : UB_AUD_RSN_BUSY_WEDGED;
  UNLOCK(a);
  ub_aud_wake(a->ctl_fd);
  return UB_AUD_SEL_ENDED;
 }
 if (a->att.r != UB_AUD_NONE && a->att.refused && now(a) < a->att.retry_at) {
  UNLOCK(a);
  return UB_AUD_SEL_BUSY;
 }
 f = (struct ub_aud_fence){ a->att.epoch, a->att.mm_id };
 UNLOCK(a);
 /* no lock held: the gate takes MMEX and the AVL mutex by trylock only, and nothing of ours is held across the call;
  * with MMEX held it checks the fence again just before the request (a reload or a native selection meanwhile) */
 sel = a->stock->select(stream, &f, &rc);
 if (sel == UB_AUD_SEL_SPEED) return sel;   /* no native attempt or Busy charge */
 if (sel > 0) {
  LOCK(a);
  if (id == a->att.id && id != a->att.settled && !a->att.returned) a->att.ended = UB_AUD_RSN_STALE;
  UNLOCK(a);
  ub_aud_wake(a->ctl_fd);
  return UB_AUD_SEL_ENDED;
 }
 if (sel) {
  LOCK(a);
  if (id == a->att.id && id != a->att.settled && !a->att.returned) {
   a->att.refused = 1;
   a->att.retry_at = now(a) + UB_AUD_SEL_RETRY_MS;
  }
  UNLOCK(a);
  return UB_AUD_SEL_BUSY;
 }
 ub_aud_attempt_returned(a, id, rc);
 return UB_AUD_SEL_DONE;
}

/* ---------------------------------------------------------------- API_Close */

void ub_aud_close_enter(struct ub_bdv_audio *a) {
 uint32_t i;
 if (!__atomic_load_n(&a->ready, __ATOMIC_ACQUIRE) && !ub_ah_running(&a->host)) return;
 LOCK(a);
 ub_ah_changed(&a->host);
 a->closing = 1;
 if (a->ready) for (i = 0; i < UB_AUD_READERS; i++) ub_aud_wake(a->rd[i].wake_fd);
 UNLOCK(a);
}

void ub_aud_close_leave(struct ub_bdv_audio *a, uint32_t mm_id, uint32_t rc) {
 uint32_t l;
 if (!__atomic_load_n(&a->ready, __ATOMIC_ACQUIRE) && !ub_ah_running(&a->host)) return;
 LOCK(a);
 if (!a->ready && rc != UB_AUD_E_PAR) fresh_marks(a);
 /* stock returns E_PAR without closing when the id is not the open one (0x66e9c): the loads stay */
 if (rc != UB_AUD_E_PAR)
  for (l = 0; l < a->n_loads; l++)
   if (a->load[l].state == UB_AUD_LOAD_LIVE && a->load[l].mm_id == mm_id) {
    a->load[l].state = UB_AUD_LOAD_DEAD;
    if (a->cur == l) { a->cur = UB_AUD_NONE; fresh_marks(a); }
   }
 a->closing = 0;
 ub_aud_wake(a->ctl_fd);
 UNLOCK(a);
}

/* ---------------------------------------------------------------- the disc */

void ub_aud_disc_post(struct ub_bdv_audio *a) {
 LOCK(a);
 a->disc_known = 0;
 if (!++a->disc_want) a->disc_want = 1;
 UNLOCK(a);
 ub_aud_wake(a->w.wake_fd);
}

int ub_aud_disc_known(struct ub_bdv_audio *a) {
 int known;
 LOCK(a);
 known = a->disc_known;
 UNLOCK(a);
 return known;
}

uint32_t ub_aud_disc_wanted(struct ub_bdv_audio *a) {
 uint32_t e;
 LOCK(a);
 e = a->disc_want != a->disc_done ? a->disc_want : 0;
 UNLOCK(a);
 return e;
}

void ub_aud_disc_answer(struct ub_bdv_audio *a, uint32_t epoch, const uint8_t *present, const char *id) {
 int applied;
 LOCK(a);
 applied = epoch == a->disc_want;
 if (applied) {
  a->disc_done = epoch;
  /* a new epoch: names of an earlier disc's loads no longer resolve */
  a->disc = epoch;
  a->disc_known = present != 0;
  if (present) memcpy(a->present, present, sizeof a->present);
  a->disc_id[0] = 0;
  if (id && strlen(id) == 32u) memcpy(a->disc_id, id, 33);
 }
 UNLOCK(a);
 if (applied) ub_aud_wake(a->ctl_fd);
}

int ub_aud_disc_id(struct ub_bdv_audio *a, char id[33]) {
 int known;
 LOCK(a);
 /* only the newest MM open's answer: an id of an earlier disc never stands for this one */
 known = a->disc_done == a->disc_want && a->disc_id[0];
 if (known) memcpy(id, a->disc_id, 33);
 UNLOCK(a);
 return known;
}
