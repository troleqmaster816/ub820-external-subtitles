/* Qualification keys for the native layouts. */
#ifndef UB_AUDIO_FORMAT_FRAME_H
#define UB_AUDIO_FORMAT_FRAME_H
#include <stdint.h>
struct ub_aud_struct {
 uint8_t coding;
 union {
  uint8_t lpcm[4]; /* four-byte BD header */
  uint8_t thd[4];  /* substreams, reserved, reserved, double rate/mono */
  uint8_t xll[4];  /* core arrangement, LFE, channel sets, PCM bits */
  uint8_t dts[5];  /* blocks, arrangement, sample rate code, LFE, extension (1 XCh, 2 X96, HRA channel count) */
  uint8_t eac3[5]; /* numblkscod, bsid, acmod, lfeon, JOC or dependent */
  uint8_t ac3[4];  /* fscod/frmsizecod, bsid, acmod, lfeon */
 } u;
 uint16_t speakers; /* ExSS presentation, independent of remapping metadata */
 uint8_t depth;
};

static inline int ub_aud_key_same(const struct ub_aud_struct *a,const struct ub_aud_struct *b) {
 if (a->coding!=b->coding) return 0;
 if ((a->coding==0x85 || a->coding==0x86) &&
     (a->speakers!=b->speakers || a->depth!=b->depth)) return 0;
 if (a->coding==0x81) return a->u.ac3[2]==b->u.ac3[2] && a->u.ac3[3]==b->u.ac3[3];
 unsigned n=a->coding==0x80 || a->coding==0x83 || a->coding==0x86 ? 4 : 5;
 for (unsigned i=0;i<n;i++) if (a->u.dts[i]!=b->u.dts[i]) return 0;
 return 1;
}

enum { UB_DTS_TICKS = 960, UB_DTS_HEADER = 13 };

enum {
 UB_AUD_FRAME_OK = 0,
 UB_AUD_FRAME_BAD = -1,                        /* not a whole AU of this coding (sync, sizes, an unknown shape) */
 UB_AUD_FRAME_CORRUPT = 1                      /* framed, but one of its own integrity fields fails */
};

struct ub_aud_dd_frame {
 uint16_t bytes;
 uint16_t chanmap;                             /* a dependent E-AC-3 frame's chanmap; 0 without chanmape */
 uint8_t bsid, strmtyp, numblkscod, acmod, lfeon;
 /* Silence copies syncinfo and BSI, including addbsi. */
 uint16_t group_bit; /* convsync in a short independent DD+ frame, zero otherwise */
 uint16_t hdr_bits, joc_bit; /* zero when ec3_extension_type_a is absent or clear */
};

#define UB_AUD_DD_FRAMES 2u
struct ub_dd {
 uint8_t n;
 struct ub_aud_dd_frame f[UB_AUD_DD_FRAMES];
};
enum { UB_DD_DEPENDENT=2, UB_DD_PAIR=3 }; /* distinct from the independent frame's JOC bit */
unsigned ub_ac3_bytes(unsigned code,unsigned fs);
unsigned ub_dd_bytes(const uint8_t *p, unsigned n);
int ub_dd_read(const uint8_t *p, unsigned n, struct ub_aud_struct *key, struct ub_dd *dd);
int ub_dts_key(const uint8_t *p, struct ub_aud_struct *key);
/* ExSS names pairs once. Bit 3 (LFE) is separate from the full-band core mode. */
static inline unsigned ub_dts_bed(unsigned mode) {
 static const uint8_t mask[]={1,0,2,2,2,3,0x12,0x13,6,7};
 return mode<sizeof mask ? mask[mode] : 0;
}
static inline unsigned ub_dts_presentation(unsigned mode,unsigned lfe) {
 return lfe || mode>4 ? 6 : mode ? 3 : 1;
}
unsigned ub_dts_speakers(unsigned mask);
static inline int ub_dts_hd(const uint8_t *p) {
 return p[0]==0x64 && p[1]==0x58 && p[2]==0x20 && p[3]==0x25;
}
int ub_dts_check(const uint8_t *p, unsigned n, struct ub_aud_struct *key);
enum { UB_XG_HS = 256 };
uint16_t ub_xg_crc(const uint8_t *p, uint32_t n);
struct ub_aud_xll_set {
 uint32_t mask;
 uint16_t start, static_end;
 uint8_t channels;
};
#define UB_AUD_XLL_SETS 2u
enum { UB_EXSS_NO_LEVEL = 32, UB_EXSS_LTRT = 0x1000 };
struct ub_aud_xll {
 struct ub_aud_xll_set set[UB_AUD_XLL_SETS];
 uint16_t hs, pos_xll, core, offset, asset_pos, id_pos, xbr, xxch, speakers;
 uint8_t sets, mask_bits, rate, channels, depth, fragment, xch;
 uint8_t dialogue; /* the asset's own dialogue level, dB below full; UB_EXSS_NO_LEVEL when it states none */
};
/* Narrow ExSS. Size needs the core and at most UB_XG_HS bytes of header. */
unsigned ub_exss(const uint8_t *core,const uint8_t *ex,struct ub_aud_xll *h);
uint32_t ub_xg_size(const uint8_t *core, const uint8_t *ex);
int ub_xg_read(const uint8_t *au, uint32_t len, struct ub_aud_struct *key, struct ub_aud_xll *h);
enum { UB_AC3_TICKS=2880, UB_THD_TICKS=75, UB_THD_SPAN=128, UB_THD_EDGE=204*75, UB_THD_MAX=8190 };
struct ub_thd_fifo {
 uint16_t len[2048], head, count, delay, cost;
 uint32_t bytes;
};
int ub_thd_push(struct ub_thd_fifo *q,unsigned bytes,unsigned delay,unsigned spa,unsigned pdr);
struct ub_thd_grid { uint16_t input, output; };
struct ub_thd_frame {
 struct ub_thd_grid time;
 uint16_t off[3], pdr;
 uint8_t sub, major, fs, mono;
};
uint32_t ub_thd_size(const uint8_t *p);
int ub_thd_read(const uint8_t *p, uint32_t len, unsigned sub, int headers, struct ub_thd_frame *out);
uint8_t ub_aud_thd_crc(const uint8_t *sd, uint32_t bits);
uint32_t ub_aud_crc(const uint8_t *p, uint32_t n, uint32_t poly, uint32_t width, uint32_t init);
#endif
