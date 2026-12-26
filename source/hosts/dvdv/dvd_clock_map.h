/* The DVD title time of the picture on screen, as pure functions (no state, no call): the VOBUs the NV_PCK feed saw
 * and one VPTS sample in, the title time at 90 kHz out. dvd_clock.c runs them; dvd_clock_test.c feeds them the
 * stock-checked vectors and a player's records.
 *
 * Stock facts (1.82 and 1.85: the same bytes and addresses in libnavi_api.so, libavd.so, libavcc.so, avccdd.ko):
 *  - The VPTS word (avccdd Avccdd_Vpts_Get 0x105778, libavcc AVCC_Vpts_Get 0x285d37f8) is the displayed picture's
 *    PTS / 2 (45 kHz) & 0xfffffff0, written by libavd 0x29218e10 as the picture's time plus the shown field's step;
 *    on NTSC (59.94 Hz out) the step is one field, 751 ticks; in every output mode it stays inside the shown
 *    picture, mode 4 (30 Hz out) at most 3003 ticks after the picture's PTS. No correction is applied in any mode.
 *  - The PGC frame rate F (libnavi 0x2a3b1690, written by pgc_table_build 0x2a3771fc) is 25 or 30: 25 when the first
 *    cell's C_PBTM frame byte has bits 7-6 = 01. One time-code frame is 3003 ticks at 90 kHz when F is 30 (1001/30000 s),
 *    3600 when F is 25; never 3000.
 *  - The cell start (libnavi 0x2a376cb0: word n of the table at 0x2a3b1f90 for cell n, 0 for cell 0) holds
 *    seconds in its low half and frames at F in its high half; dvd_pn_chk_state 0x2a371aa8 adds the NV_PCK's
 *    C_ELTM (PCI +0x18, BCD hh mm ss ff, ff's bits 7-6 a rate flag stock masks off: & 0x3f) to it.
 * So a picture's title time is frames * tpf90 + 2 * ((VPTS - VOBU_S_PTM / 2) mod 2^31) at 90 kHz, frames being the
 * VOBU start's cell start plus C_ELTM at F: stock's own composition (its whole frames are floor(T90 / tpf90)). */
#ifndef UB_DVD_CLOCK_MAP_H
#define UB_DVD_CLOCK_MAP_H
#include <stdint.h>

#define DVD_RING 4u   /* VOBUs kept: the shown picture lies in the newest NV_PCK's VOBU or a recent one */
/* One VOBU of the current title: its start (45 kHz), its length (45 kHz), its start's title time in frames at F,
 * ticks per frame at 90 kHz. */
struct dvd_vobu { uint32_t s45,len45,frames,tpf90; };
/* The VOBUs of one title, newest at e[(head + DVD_RING - 1) % DVD_RING]; n of them; ttn: the title they belong to. */
struct dvd_ring { struct dvd_vobu e[DVD_RING]; uint32_t n,head,ttn; };
#define DVD_RING_WORDS (sizeof(struct dvd_ring)/4u)
_Static_assert(sizeof(struct dvd_ring)%4u==0,"the ring is copied as words");

static inline uint32_t dvd_bcd(uint32_t b){return (b>>4&15u)*10u+(b&15u);}
/* ticks per frame at 90 kHz for the PGC rate F; 0 for a rate stock never writes */
static inline uint32_t dvd_tpf90(uint32_t fps){return fps==30u?3003u:fps==25u?3600u:0u;}
/* The VOBU start's title time in frames at F: the cell start (seconds low, frames high) plus C_ELTM (big-endian
 * hh mm ss ff as read from the NV_PCK; the rate flag of ff masked off as stock does). */
static inline uint32_t dvd_vobu_frames(uint32_t fps,uint32_t cell_start,uint32_t eltm){
 uint32_t secs=dvd_bcd(eltm>>24&0xffu)*3600u+dvd_bcd(eltm>>16&0xffu)*60u+dvd_bcd(eltm>>8&0xffu);
 return ((cell_start&0xffffu)+secs)*fps+(cell_start>>16)+dvd_bcd(eltm&0x3fu);
}
/* The title time at 90 kHz of VPTS v in VOBU e. */
static inline uint64_t dvd_t90(const struct dvd_vobu *e,uint32_t v){
 return (uint64_t)e->frames*e->tpf90+2u*(uint64_t)((v-e->s45)&0x7fffffffu);
}
/* The feed's step: one NV_PCK of title ttn (VOBU_S_PTM, VOBU_E_PTM at 90 kHz, frames, tpf90). Another title empties
 * the ring first; the same VOBU again (stock reads each NV_PCK several times) replaces the newest entry. */
static inline void dvd_ring_push(struct dvd_ring *r,uint32_t ttn,uint32_t s_ptm,uint32_t e_ptm,uint32_t frames,uint32_t tpf90){
 struct dvd_vobu v={s_ptm>>1,((e_ptm>>1)-(s_ptm>>1))&0x7fffffffu,frames,tpf90};
 uint32_t last=(r->head+DVD_RING-1u)%DVD_RING;
 if(r->n&&r->ttn!=ttn)r->n=0;
 r->ttn=ttn;
 if(r->n&&r->e[last].s45==v.s45){r->e[last]=v;return;}
 r->e[r->head]=v;r->head=(r->head+1u)%DVD_RING;
 if(r->n<DVD_RING)r->n++;
}
/* The title time of VPTS v: the newest VOBU whose [start, start + length) holds v. 1 with *t90, 0 none holds it
 * (a menu's or another title's picture, a VOBU not read yet): no sample. */
static inline int dvd_ring_map(const struct dvd_ring *r,uint32_t v,uint64_t *t90){
 uint32_t i;
 for(i=0;i<r->n&&i<DVD_RING;i++){
  const struct dvd_vobu *e=&r->e[(r->head+DVD_RING-1u-i)%DVD_RING];
  if(e->tpf90&&((v-e->s45)&0x7fffffffu)<e->len45){*t90=dvd_t90(e,v);return 1;}
 }
 return 0;
}
#endif
