/* RIFF/WAVE, RF64 and Sony Wave64. One forward walk for a contiguous probe
 * and for a reader that can fetch later headers. No I/O or allocation. */
#ifndef UB_AUDIO_FORMAT_WAV_H
#define UB_AUDIO_FORMAT_WAV_H
#include <stdint.h>
#include "features/audio/clip/geometry.h"
static inline int ub_wav_same(const uint8_t *a, const void *b, unsigned n) {
 const uint8_t *p=b;
 for (unsigned i=0; i<n; ++i) if (a[i]!=p[i]) return 0;
 return 1;
}

static inline int ub_wav_riff(const uint8_t *p) {
 return ub_wav_same(p,"RIFF",4) || ub_wav_same(p,"RF64",4);
}
enum ub_wav_result { UB_WAV_OK, UB_WAV_UNKNOWN, UB_WAV_UNSUPPORTED, UB_WAV_SHORT, UB_WAV_MORE };
struct ub_wav_pcm {
 uint64_t data_off, data_bytes;
 uint32_t rate, mask;
 uint8_t channels, container_bits, valid_bits, floating, cut;
};
struct ub_wav_walk {
 uint64_t size, at, rf64_bytes;
 struct ub_wav_pcm pcm;
 uint8_t wave64;
};
static inline uint32_t ub_wav_u16(const uint8_t *p) { return p[0] | (uint32_t)p[1]<<8; }
static inline uint32_t ub_wav_u32(const uint8_t *p) { return ub_wav_u16(p) | ub_wav_u16(p+2)<<16; }
static inline uint64_t ub_wav_u64(const uint8_t *p) { return ub_wav_u32(p) | (uint64_t)ub_wav_u32(p+4)<<32; }
static inline int ub_wav_id(const uint8_t *p, const char *name, int wave64) {
 static const uint8_t tail[12] = {0xf3,0xac,0xd3,0x11,0x8c,0xd1,0,0xc0,0x4f,0x8e,0xdb,0x8a};
 return ub_wav_same(p,name,4) && (!wave64 || ub_wav_same(p+4,tail,12));
}
static inline int ub_wav_fmt(struct ub_wav_pcm *o, const uint8_t *p, uint64_t n) {
 static const uint8_t tail[14] = {0,0,0,0,0x10,0,0x80,0,0,0xaa,0,0x38,0x9b,0x71};
 if (n<16) return 0;
 uint32_t tag=ub_wav_u16(p), ch=ub_wav_u16(p+2), rate=ub_wav_u32(p+4);
 uint32_t align=ub_wav_u16(p+12), bits=ub_wav_u16(p+14), valid=bits, mask=0;
 if (n==17) return 0;
 if (tag==0xfffe) {
  if (n<40 || ub_wav_u16(p+16)<22 || ub_wav_u16(p+16)>n-18 || !ub_wav_same(p+26,tail,14)) return 0;
  tag=ub_wav_u16(p+24); valid=ub_wav_u16(p+18); mask=ub_wav_u32(p+20);
  if (valid<8 || valid>bits || (bits & 7)) return 0;
  if (mask) {
   unsigned set=0;
   for (uint32_t v=mask; v; v &= v-1) ++set;
   if (set!=ch) return 0;
  }
 }
 if (tag==3) {
  if ((bits!=32 && bits!=64) || valid!=bits) return 0;
 } else if (tag!=1 || bits<8 || bits>32) return 0;
 /* PCM byte rate follows from sample rate and block alignment. Some
  * writers leave the redundant average field zero or stale. */
 uint32_t bytes=(bits+7)>>3;
 if (!ch || ch>8 || rate<8000 || rate>192000 || align!=ch*bytes) return 0;
 *o=(struct ub_wav_pcm){.rate=rate,.channels=ch,.mask=mask,.container_bits=bytes*8,
                         .valid_bits=valid,.floating=tag==3};
 return 1;
}

/* Start with {.size=file_size}. Supply a window at walk.at, normally
 * min(64, remaining) bytes or more. MORE requests a new window at the
 * returned at, including a split chunk header. Consume pcm only on OK.
 * Each nonterminal chunk advances past its header even for zero length. */
static inline enum ub_wav_result ub_wav_step(struct ub_wav_walk *w, const uint8_t *p, uint32_t n) {
 static const uint8_t riff[16] = {'r','i','f','f',0x2e,0x91,0xcf,0x11,0xa5,0xd6,0x28,0xdb,4,0xc1,0,0};
 uint64_t base=w->at;
 if (!p || base>w->size || n>w->size-base) return UB_WAV_SHORT;
 if (!base) {
  if (n>=12 && ub_wav_riff(p) && ub_wav_same(p+8,"WAVE",4)) {
   w->at=12;
   if (ub_wav_same(p,"RF64",4)) {
    /* EBU Tech 3306: ds64 comes first. Its optional table has
     * twelve bytes per entry. Only the PCM extent is needed. */
    if (n<48) return UB_WAV_SHORT;
    uint32_t len=ub_wav_u32(p+16);
    if (!ub_wav_same(p+12,"ds64",4) || len<28 || (len&1) ||
        len>w->size-20 || (uint64_t)ub_wav_u32(p+44)*12>len-28) return UB_WAV_UNKNOWN;
    w->rf64_bytes=ub_wav_u64(p+28);
    if (!w->rf64_bytes) return UB_WAV_SHORT;
    w->at=20+(uint64_t)len;
   }
  } else if (n>=40 && ub_wav_same(p,riff,16) && ub_wav_id(p+24,"wave",1)) {
   w->wave64=1; w->at=40;
  } else return UB_WAV_UNKNOWN;
 }
 int wide=w->wave64;
 unsigned hdr=wide ? 24:8;
 for (;;) {
  uint64_t off=w->at-base;
  if (hdr>w->size-w->at) return UB_WAV_SHORT;
  if (off>n || hdr>n-off) return UB_WAV_MORE;
  const uint8_t *h=p+(uint32_t)off;
  uint64_t body=w->at+hdr, avail=w->size-body, len=wide ? ub_wav_u64(h+16):ub_wav_u32(h+4);
  if (wide) {
   if (len<hdr) return UB_WAV_UNKNOWN;
   len-=hdr;
  }
  if (ub_wav_id(h,"data",wide)) {
   if (!w->pcm.channels) return UB_WAV_UNKNOWN;
   /* Streaming files can have no patched length. Restore whole lost
    * 4 GiB multiples for writers with a wrapped 32-bit data size. */
   if (w->rf64_bytes) {
    if (len!=UINT32_MAX && len!=w->rf64_bytes) return UB_WAV_UNKNOWN;
    len=w->rf64_bytes;
   } else if (!len || (!wide && len==UINT32_MAX)) len=avail;
   /* A complete data header can outlive an interrupted copy. Only
    * whole interleaved frames that the file really has are playable. */
   uint32_t frame=w->pcm.channels*(w->pcm.container_bits>>3);
   if (len>avail) {
    uint32_t tail;
    ub_clip_div(avail,frame,&tail);
    len=avail-tail;
    w->pcm.cut=1;
   }
   if (!wide && !w->rf64_bytes) len+=(avail-len) & ~UINT64_C(0xffffffff);
   if (len<frame) return UB_WAV_SHORT;
   w->pcm.data_off=body; w->pcm.data_bytes=len;
   return UB_WAV_OK;
  }
  if (ub_wav_id(h,"fmt ",wide) && !w->pcm.channels) {
   if (len>avail) return UB_WAV_SHORT;
   if (len<16) return UB_WAV_UNKNOWN;
   if ((len<40 ? len:40)>n-off-hdr) return UB_WAV_MORE;
   if (!ub_wav_fmt(&w->pcm,h+hdr,len)) return UB_WAV_UNSUPPORTED;
  }
  if (len>avail) return UB_WAV_UNKNOWN;
  uint64_t end=body+len, pad=(0-end) & (wide ? 7u:1u);
  if (pad>w->size-end) return UB_WAV_SHORT;
  w->at=end+pad;
 }
}
#endif
