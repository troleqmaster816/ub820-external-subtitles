/* The file: "UBAM" 2, then rows to its exact end: disc 16, edition 16, size 8, head SHA-256 32,
 * companion SHA-256 32 (zero: verified absence), track token 8, settings 12 (validated by ub_ai_valid), route 1,
 * flags 1, path length 2, path, then with flag 4 the 56-byte track description. "UBAM" 1 (no flag 4) is read
 * as it is and written as 2. Key: disc, edition, token, path. A disc's rows stay together, newest
 * first: the newest edit's disc, the other edited discs by recency, then the rest in base order; at
 * most 16 rows a disc, and whole discs only within 61440 bytes. */
#include "platform/supervisor/audmem.h"
#include <string.h>

#define LIMIT 61440u
#define EDITS (sizeof ((struct ub_am *)0)->edit / sizeof ((struct ub_am *)0)->edit[0])
#define NONE UINT32_MAX
static const uint8_t magic[5] = {'U','B','A','M',2};

static int same_path(const uint8_t *a, const uint8_t *b) {
 return !memcmp(a+126,b+126,2) && !memcmp(a+UB_AM_ROW,b+UB_AM_ROW,ub_bus_get16(a+126));
}
static int same_key(const uint8_t *a, const uint8_t *b) {
 return !memcmp(a,b,32) && !memcmp(a+104,b+104,8) && same_path(a,b);
}
static unsigned row_ok(const uint8_t *r, uint32_t n, unsigned version) {
 unsigned len = n < UB_AM_ROW ? 0 : ub_am_bytes(r), k = 0;
 while (len && k < 16 && !r[k]) k++;
 if (!len || k == 16 || ub_bus_get16(r+126)-1u >= UB_AI_PATH_MAX || len > n || !r[124] || r[124] > 2 ||
     r[125] > (version==1?3:7) || !ub_ai_valid(r+112) || !ub_ufs_exact_path(r+UB_AM_ROW,ub_bus_get16(r+126))) return 0;
 if (r[125]&UB_AM_DESC) {
  struct ub_ai_tracks list={.n=1};
  memcpy(list.row[0],r+len-56,56);
  if (memcmp(r+104,list.row[0],8) || !ub_ai_tracks_valid(&list)) return 0;
 }
 return len;
}
/* The whole file or nothing: unknown, truncated, duplicate or doubly automatic rows refuse it.
 * Only a verified absence or a verified empty file is an empty memory. */
static int parse(const uint8_t *b, uint32_t n, int source) {
 if (source == UB_STORE_SRC_ABSENT || (source == UB_STORE_SRC_TARGET && !n)) return !n;   /* an empty file is empty */
 if ((source != UB_STORE_SRC_TARGET && source != UB_STORE_SRC_OLD) || n < 5 || memcmp(b,magic,4) || (b[4]!=1 && b[4]!=2)) return 0;
 for (uint32_t i = 5, len; i < n; i += len) {
  if (!(len = row_ok(b+i,n-i,b[4]))) return 0;
  for (uint32_t j = 5; j < i; j += ub_am_bytes(b+j))
   if (same_key(b+j,b+i) || (!memcmp(b+j,b+i,32) && (b[j+125] & b[i+125] & UB_AM_AUTO))) return 0;
 }
 return 1;
}
/* What the edits from index from do to row r: 1 remove it, 2 clear its auto flag. */
static int newer(const struct ub_am *m, unsigned from, unsigned count, const uint8_t *r) {
 int out = 0;
 for (unsigned i = from; i < count; i++)
  if (!memcmp(m->edit[i].row,r,32))
   out |= 2 | (m->edit[i].kind == UB_AM_FORGET || (m->edit[i].kind == UB_AM_PICK && same_key(m->edit[i].row,r)));
 return out;
}
/* disc's surviving rows after the first count edits: its picks newest first, then its base rows. */
static uint32_t emit(const struct ub_am *m, unsigned count, const uint8_t *b, uint32_t n,
                     const uint8_t *disc, uint8_t *out, uint32_t at, uint32_t cap) {
 uint32_t from = at, j = 5, len;
 for (unsigned i = count, rows = 0; rows < 16 && (i || j < n);) {
  int ed = i > 0, fate = 0;
  const uint8_t *r = ed ? m->edit[--i].row : b+j;
  if (!ed) j += ub_am_bytes(r);
  if ((ed && m->edit[i].kind != UB_AM_PICK) || memcmp(r,disc,16) || ((fate = newer(m,ed ? i+1 : 0,count,r)) & 1)) continue;
  if (at+(len = ub_am_bytes(r)) > cap) return NONE;
  memcpy(out+at,r,len);
  if (fate & 2) out[at+125] &= (uint8_t)~UB_AM_AUTO;
  at += len; rows++;
 }
 return at-from;
}

static uint32_t freeze(void *user) {
 struct ub_am *m = user;
 m->frozen = m->count;
 m->credit = m->count ? m->edit[m->count-1].h : (struct ub_ai_scope){0};
 return m->mark = ub_ledger_freeze(&m->ledger,NULL,NULL);
}
static int compose(void *user, uint32_t mark, const uint8_t *b, uint32_t n, int source,
                   uint8_t *out, uint32_t cap, uint32_t *used) {
 struct ub_am *m = user;
 const uint8_t *order[EDITS];
 unsigned discs = 0, i, d;
 uint32_t at = 5, k, p;
 if (!mark || mark != m->mark || cap < LIMIT || !parse(b,n,source)) return -1;
 for (i = m->frozen; i--;) {
  for (d = 0; d < discs && memcmp(order[d],m->edit[i].row,16); d++) {}
  if (d == discs) order[discs++] = m->edit[i].row;
 }
 memcpy(out,magic,5);
 for (i = 0; i < discs && (k = emit(m,m->frozen,b,n,order[i],out,at,LIMIT)) != NONE; i++) at += k;
 for (uint32_t j = 5; i == discs && j < n; j += ub_am_bytes(b+j)) {
  for (d = 0; d < discs && memcmp(order[d],b+j,16); d++) {}
  for (p = 5; p < j && memcmp(b+p,b+j,16); p += ub_am_bytes(b+p)) {}
  if (d < discs || p < j) continue;
  if ((k = emit(m,m->frozen,b,n,b+j,out,at,LIMIT)) == NONE) break;
  at += k;
 }
 *used = at;
 return source == UB_STORE_SRC_TARGET && n == at && !memcmp(b,out,n);
}

void ub_am_init(struct ub_am *m) {
 memset(m,0,sizeof *m);
 ub_ledger_init(&m->ledger,&m->unit,1);
 m->domain = (struct ub_store_domain){.id=UB_STORE_D_AUDMEM,.kind=UB_STORE_K_OVERLAY,.target=UB_UFS_STICK_PREFIX "sub/ub820_audio.cfg",
                                      .max_bytes=sizeof m->base,.user=m,.freeze=freeze,.compose=compose};
}

unsigned ub_am_row(uint8_t *r, const struct ub_ai_topic *t, const uint8_t sync[32], uint64_t token, uint8_t flags,
                   const uint8_t *known) {
 memcpy(r,t->h.disc,16); memcpy(r+16,t->h.edition,16);
 ub_bus_put32(r+32,(uint32_t)t->size); ub_bus_put32(r+36,(uint32_t)(t->size>>32));
 memcpy(r+40,t->digest,32); memcpy(r+72,sync,32);
 ub_bus_put32(r+104,(uint32_t)token); ub_bus_put32(r+108,(uint32_t)(token>>32));
 memcpy(r+112,t->edit.v,12); r[119] = t->pcm; r[125] = flags;
 r[124] = t->objects&UB_AI_AUTO_PCM ? 2 : t->route;   /* the viewer's choice, never the PCM Helper chose for it */
 ub_bus_put16(r+126,t->length); memcpy(r+UB_AM_ROW,t->path,t->length);
 /* the description is only ever the row of this very token: a parser refuses any other */
 for (unsigned j=0;j<t->tracks.n;j++) if (ub_ai_token(t->tracks.row[j])==token) known=t->tracks.row[j];
 if (token && known && ub_ai_token(known)==token) { r[125]|=UB_AM_DESC; memcpy(r+UB_AM_ROW+t->length,known,56); }
 return ub_am_bytes(r);
}

/* An unfrozen edit the new one covers goes: the same key picked again, Off again, or Forget of the
 * disc and edition. A frozen prefix is its job's. */
int ub_am_stage(struct ub_am *m, uint8_t kind, const struct ub_ai_scope *h, const uint8_t *row) {
 __typeof__(m->edit[0]) e = {.h=*h,.kind=kind};
 unsigned k = m->frozen;
 if (kind == UB_AM_PICK) memcpy(e.row,row,ub_am_bytes(row));
 else { memcpy(e.row,h->disc,16); memcpy(e.row+16,h->edition,16); }
 for (unsigned i = m->frozen; i < m->count; i++)
  if (memcmp(m->edit[i].row,e.row,32) ||
      (kind != UB_AM_FORGET && (kind != m->edit[i].kind || (kind == UB_AM_PICK && !same_key(m->edit[i].row,e.row)))))
   m->edit[k++] = m->edit[i];
 if ((m->count = k) == EDITS) { m->lost |= kind != UB_AM_PICK; return 0; }   /* an unrecorded Off: no automatic start this boot */
 m->edit[m->count++] = e;
 ub_ledger_stage(&m->ledger,0,h->rev);
 return 1;
}

/* Edits of another medium never reach this one's file. */
static void retire(struct ub_am *m, unsigned from) {
 unsigned k = from;
 for (unsigned i = from; i < m->count; i++) if (m->edit[i].h.media == m->media) m->edit[k++] = m->edit[i];
 m->count = k;
}
int ub_am_event(struct ub_am *m, const struct ub_store_event *ev, const struct ub_ai_scope *current) {
 uint32_t n = ev->u.view.n, gen = ev->u.view.media_gen, mark = ev->u.settled.mark;
 int credit = 0;
 if (ev->domain != UB_STORE_D_AUDMEM) return 0;
 if (ev->kind == UB_STORE_EV_DOMAIN_VIEWED) {
  m->valid = gen && ev->verified && n <= sizeof m->base && parse(ev->u.view.bytes,n,ev->source);
  m->length = m->valid ? n : 0;
  if (m->valid) memcpy(m->base,ev->u.view.bytes,n);
  if (gen) { m->media = gen; retire(m,m->mark ? m->frozen : 0); }
  return 0;
 }
 if (ev->kind != UB_STORE_EV_DOMAIN_SETTLED) return 0;
 ub_ledger_settled(&m->ledger,mark,ev->u.settled.saved,ev->u.settled.reason,ev->u.settled.media_gen);
 if (!mark || mark != m->mark) return 0;
 if (ev->u.settled.saved == UB_STORE_SAVED) {
  /* The newest change of current's revision only: a newer pending edit keeps it unsaved. */
  credit = m->frozen && m->count == m->frozen && ub_ai_same_load(&m->credit,current) && m->credit.rev == current->rev &&
           m->credit.media == current->media && ev->u.settled.media_gen == current->media;
  m->count -= m->frozen;
  memmove(m->edit,m->edit+m->frozen,m->count*sizeof m->edit[0]);
 }
 m->mark = m->frozen = 0;
 retire(m,0);
 return credit;
}

int ub_am_ignored(struct ub_am *m, const struct ub_ai_scope *h, const uint8_t *like) {
 if (!m->valid || !h->media || h->media != m->media) return 0;
 uint32_t n = emit(m,m->count,m->base,m->length,h->disc,m->work,0,sizeof m->work);
 for (uint32_t j = 0; n != NONE && j < n; j += ub_am_bytes(m->work+j)) {
  const uint8_t *r = m->work+j;
  if (!memcmp(r+16,h->edition,16) && same_path(r,like) && !memcmp(r+32,like+32,72) && (r[120]&4)) return 1;
 }
 return 0;
}
const uint8_t *ub_am_find(struct ub_am *m, const struct ub_ai_scope *h, const uint8_t *like, int any_track) {
 return ub_am_restore(m,h,like,any_track,NULL);
}
const uint8_t *ub_am_restore(struct ub_am *m, const struct ub_ai_scope *h, const uint8_t *like, int any_track, uint8_t *reset) {
 if (!m->valid || !h->media || h->media != m->media || (!like && !any_track && m->lost)) return NULL;
 uint32_t n = emit(m,m->count,m->base,m->length,h->disc,m->work,0,sizeof m->work);
 int changed=0, matched=0;
 for (uint32_t j = 0; n != NONE && j < n; j += ub_am_bytes(m->work+j)) {
  const uint8_t *r = m->work+j;
  if (memcmp(r+16,h->edition,16)) continue;
  if (!like) { if (any_track || (r[125]&UB_AM_AUTO)) return r; continue; }
  if (!same_path(r,like)) continue;
  if (memcmp(r+32,like+32,72)) { changed=1; continue; }
  matched=1;
  if (any_track ? !(r[125]&UB_AM_MULTI) : !memcmp(r+104,like+104,8)) return r;
 }
 if (reset) *reset=changed && !matched;
 return NULL;
}
