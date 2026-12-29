/* Native LPCM geometry and coded audio qualification, integrity and silence. */
#define UB_CASE_TEST "cbr_test"
#include "tests/ub_test_case.h"
#include "platform/os/sha256.h"
#include "features/audio/format/cbr.h"
#include "features/audio/format/frame.h"
#include "features/audio/format/qual.h"
#include "features/audio/format/silence.h"
#include "tests/features/audio/audio_gen.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static void check_failed(void) {
 failures++;
 if (getenv("UB820_TEST_FAILFAST")) exit(1);
}
#define CHECK(c) do { if (!(c)) { printf("FAIL cbr_test %s:%d: %s\n", __FILE__, __LINE__, #c); check_failed(); } } while (0)
#define CHECKF(c, ...) do { if (!(c)) { printf("FAIL cbr_test %s:%d: %s: ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); printf("\n"); check_failed(); } } while (0)

static uint8_t file[1u << 20];
static int probe(uint32_t size, struct ub_aud_cbr *c) { return ub_aud_cbr_probe(file, size < UB_AUD_PROBE_BYTES ? size : UB_AUD_PROBE_BYTES, size, c); }

/* the file's sample s of channel ch (sb bytes, little-endian) as BD carries it at position p */
static void cbr_lpcm(void) {
 static const uint8_t bd6[6] = { 0, 1, 2, 4, 5, 3 }, bd8[8] = { 0, 1, 2, 6, 4, 5, 7, 3 };
 static uint8_t au[24000], want[24000];
 struct ub_aud_cbr c;
 uint32_t n, f, p, k;
 /* stereo 16-bit 48 kHz, plain PCM, a data size field of 0 (the data runs to the end) */
 n = wav(file, 2, 48000, 16, 0, 0, 960u * 50u + 7u, 0);
 CHECK(probe(n, &c) == 0 && c.kind == UB_AUD_F_LPCM && c.coding == 0x80 && c.presentation == 3 && c.fs == 1);
 CHECK(c.au_bytes == 960 && c.au_ticks == 450 && c.count == 50 && c.data_off == 12u + 12u + 24u + 8u);
 CHECK(c.st.sid == 0xbd && c.st.priv_len == 4 && c.st.priv[0] == 0x03 && c.st.priv[1] == 0xc0 && c.st.priv[2] == 0x31 && c.st.priv[3] == 0x40);
 memcpy(au, file + c.data_off, 960);
 CHECK(!ub_aud_cbr_prepare(&c, au) && au[0] == file[c.data_off + 1] && au[1] == file[c.data_off] && au[2] == file[c.data_off + 3]);
 /* 5.1 24-bit 96 kHz EXTENSIBLE (back surrounds), a data field shorter than the file */
 n = wav(file, 6, 96000, 24, 1, 0x3f, 8640u * 20u, 8640u * 10u);
 CHECK(probe(n, &c) == 0 && c.presentation == 6 && c.fs == 4 && c.au_bytes == 8640 && c.count == 10);
 CHECK(c.st.priv[2] == (9u << 4 | 4u) && c.st.priv[3] == 0xc0);
 memcpy(au, file + c.data_off, 8640);
 for (f = 0; f < 480; f++)
  for (p = 0; p < 6; p++)
   for (k = 0; k < 3; k++) want[f * 18u + p * 3u + k] = file[c.data_off + f * 18u + bd6[p] * 3u + (2u - k)];
 CHECK(!ub_aud_cbr_prepare(&c, au) && !memcmp(au, want, 8640));
 /* 7.1 16-bit 48 kHz in Wave64 */
 n = w64(file, 8, 48000, 16, 0x63f, 3840u * 12u + 100u);
 CHECK(probe(n, &c) == 0 && c.presentation == 6 && c.au_bytes == 3840 && c.count == 12 && c.st.priv[2] == (11u << 4 | 1u));
 memcpy(au, file + c.data_off, 3840);
 for (f = 0; f < 240; f++)
  for (p = 0; p < 8; p++)
   for (k = 0; k < 2; k++) want[f * 16u + p * 2u + k] = file[c.data_off + f * 16u + bd8[p] * 2u + (1u - k)];
 CHECK(!ub_aud_cbr_prepare(&c, au) && !memcmp(au, want, 3840));
 /* what BD primary LPCM lacks */
 n = wav(file, 2, 44100, 16, 0, 0, 40000, 40000);
 CHECK(probe(n, &c) == UB_AUD_CBR_UNSUPPORTED);
 n = wav(file, 3, 48000, 16, 0, 0, 40000, 40000);
 CHECK(probe(n, &c) == UB_AUD_CBR_UNSUPPORTED);
 n = wav(file, 8, 192000, 24, 1, 0x63f, 40000, 40000);
 CHECK(probe(n, &c) == UB_AUD_CBR_UNSUPPORTED);
 n = wav(file, 6, 48000, 16, 1, 0x63f, 40000, 40000);                 /* a 7.1 mask on six channels */
 CHECK(probe(n, &c) == UB_AUD_CBR_UNSUPPORTED);
 n = wav(file, 2, 48000, 16, 0, 0, 40000, 40000);
 le16(file + 12u + 12u + 8u, 3);                                       /* IEEE float */
 CHECK(probe(n, &c) == UB_AUD_CBR_UNSUPPORTED);
}

static void cbr_aus(void) {
 struct ub_aud_cbr c;
 struct ub_clip_au au[8];
 uint64_t off[8];
 uint32_t n;
 n = wav(file,2,48000,16,0,0,9600,9600);
 CHECK(probe(n,&c)==0 && c.count==10);
 CHECK(ub_aud_cbr_aus(&c,-100,451,au,off,8)==2 && au[0].t==0 && au[1].t==450 && off[1]==c.data_off+960);
 CHECK(ub_aud_cbr_aus(&c,1,901,au,off,8)==2 && au[0].t==450 && au[1].t==900);
 CHECK(ub_aud_cbr_aus(&c,450,450,au,off,8)==0 && ub_aud_cbr_aus(&c,-9000,0,au,off,8)==0);
 CHECK(ub_aud_cbr_aus(&c,3600,5000,au,off,8)==2 && au[1].t==4050 && au[1].len==960 && au[1].dur==450);
 CHECK(ub_aud_cbr_aus(&c,0,5000,au,off,8)==-1 && ub_aud_cbr_off(&c,9)==c.data_off+8640);
}
/* A RIFF WAV over 4 GiB written without RF64 (ffmpeg's default): its data size is the true size mod 2^32. The
 * whole film plays; a trailing chunk after the data still ends it. */
static void cbr_wav_wrapped_size(void) {
 static uint8_t h[65536];
 struct ub_aud_cbr c;
 uint64_t data = 6220800000ull;                         /* 2 h of 5.1 24-bit 48 kHz (864,000 B/s) */
 memset(h, 0, sizeof h);
 memcpy(h, "RIFF", 4); le32(h + 4, (uint32_t)(44 + data - 8)); memcpy(h + 8, "WAVE", 4);
 memcpy(h + 12, "fmt ", 4); le32(h + 16, 16);
 le16(h + 20, 1); le16(h + 22, 6); le32(h + 24, 48000); le32(h + 28, 864000); le16(h + 32, 18); le16(h + 34, 24);
 memcpy(h + 36, "data", 4); le32(h + 40, (uint32_t)data);
 CHECK(ub_aud_cbr_probe(h, sizeof h, 44 + data, &c) == 0 && c.count * c.au_bytes == data);
 /* Even a low word smaller than one frame can describe whole frames. */
 data=UINT64_C(4294967296)+14; le32(h+4,(uint32_t)(36+data)); le32(h+40,(uint32_t)data);
 CHECK(!ub_aud_cbr_probe(h,sizeof h,44+data,&c) && c.count==data/4320);
 /* under 4 GiB with a LIST chunk after the data: the data's own size */
 le32(h + 40, 864000u * 60u);
 CHECK(ub_aud_cbr_probe(h, sizeof h, 44 + 864000ull * 60u + 5000u, &c) == 0 && c.count * c.au_bytes == 864000ull * 60u);
}

/* Only the complete native units before the physical cut are readable.
 * RIFF's streaming sentinels still run to the end. */
static void cbr_wav_truncated(void) {
 struct ub_aud_cbr c;
 uint32_t n;
 n = wav(file, 2, 48000, 16, 0, 0, 960u * 2u, 960u * 10u);            /* declares 10 AUs, holds 2 */
 CHECK(!probe(n, &c) && c.count==2);
 CHECK(probe(n-961, &c)==UB_AUD_CBR_SHORT);
 n = wav(file, 2, 48000, 16, 0, 0, 960u * 10u + 5u, 960u * 10u + 5u);
 CHECK(!probe(n - 965u, &c) && c.count==9 && probe(n, &c) == 0 && c.count == 10);
 n = wav(file, 2, 48000, 16, 0, 0, 960u * 5u, 0xffffffffu);
 CHECK(probe(n, &c) == 0 && c.count == 5);
 n = w64(file, 2, 48000, 16, 0x3, 960u * 6u);
 CHECK(probe(n, &c) == 0 && c.count == 6 && !probe(n - 960u, &c) && c.count==5);
}

/* A Wave64 chunk whose 64-bit size would send the walk back to an earlier chunk: refused, never a loop. */
static void cbr_w64_size_wrap(void) {
 static const uint8_t riff[16] = { 'r', 'i', 'f', 'f', 0x2e, 0x91, 0xcf, 0x11, 0xa5, 0xd6, 0x28, 0xdb, 0x04, 0xc1, 0, 0 };
 static uint8_t h[4096];
 struct ub_aud_cbr c;
 memset(h, 0, sizeof h);
 memcpy(h, riff, 16); le64(h + 16, sizeof h);
 memcpy(h + 24, "wave", 4); memcpy(h + 28, w64_tail, 12);
 w64_chunk(h + 40, "junk", 0);                                         /* A at 40: empty, the next at 64 */
 w64_chunk(h + 64, "junk", 0);
 le64(h + 80, (uint64_t)0 - 24u);                                      /* B at 64: 64 + 24 + size wraps to 40 */
 CHECK(ub_aud_cbr_probe(h, sizeof h, 1u << 20, &c) == UB_AUD_CBR_UNKNOWN);
}

/* A Wave64 fmt chunk whose 64-bit size wraps body + len back below the probe's end: refused, nothing read past
 * the probed bytes (the buffer is exactly the probe, so ASan sees any overread). */
static void cbr_w64_fmt_size_wrap(void) {
 static const uint8_t riff[16] = { 'r', 'i', 'f', 'f', 0x2e, 0x91, 0xcf, 0x11, 0xa5, 0xd6, 0x28, 0xdb, 0x04, 0xc1, 0, 0 };
 uint8_t *h = calloc(1, 64);
 struct ub_aud_cbr c;
 CHECK(h != 0);
 if (!h) return;
 memcpy(h, riff, 16); le64(h + 16, 64);
 memcpy(h + 24, "wave", 4); memcpy(h + 28, w64_tail, 12);
 memcpy(h + 40, "fmt ", 4); memcpy(h + 44, w64_tail, 12);
 le64(h + 56, 0xffffffffffffffd8ull);                                  /* len 2^64 - 64 at body 64 */
 CHECK(ub_aud_cbr_probe(h, 64, 64, &c) == UB_AUD_CBR_SHORT);
 free(h);
}

static void ac3_native(void) {
 struct ub_aud_cbr c;
 struct ub_aud_tuple tuple;
 uint32_t n = ac3(file,30,0,3,1);
 memcpy(file+n,file,n);
 CHECK(probe(n*2,&c)==0);
 CHECK(c.au_bytes==1792 && c.au_ticks==2880 && !c.count && !c.data_off);
 CHECK(c.st.stream_type==0x81 && c.st.sid==0xfd && c.st.ext==0x71 && !c.st.split);
 ub_aud_cbr_tuple(&c,&tuple);
 CHECK(ub_aud_qual_find(&tuple,NULL));
 tuple.presentation = 3;
 CHECK(!ub_aud_qual_find(&tuple,NULL));
 CHECK(!probe(n*2-1,&c)); /* truncation is checked by the index */
 CHECK(ub_aud_cbr_probe(file,n,UINT64_MAX/1792*1792,&c)!=0);
 CHECK(ub_aud_cbr_probe(file,n-1,n*2,&c)!=0);
 CHECK(!probe(ac3(file,30,0,3,0),&c) && c.presentation==6);
 CHECK(probe(ac3(file,30,0,7,1),&c)==0);
 CHECK(!probe(ac3(file,28,0,3,1),&c));
 /* Keep both remainders valid so only the sampling rate refuses this frame. */
 ac3(file,30,1,3,1);
 ac3_crcs(file,n);
 CHECK(probe(n,&c)!=0);
 ac3(file,30,0,3,1);
 file[5]=16<<3;
 ac3_crcs(file,n);
 CHECK(probe(n,&c)!=0);
 ac3(file,30,0,3,1);
 ac3(file+n,30,0,2,1);
 CHECK(!probe(2*n,&c) && !ub_aud_coded(&c,file+n,n));
}

/* Reproduce the independently decoded silence for the 3/0.1 test stream. */
static void ac3_reference(void) {
 uint8_t out[1792];
 struct ub_aud_desc d;
 struct ub_aud_struct s = {.coding=0x81,.u.ac3={30,8,3,1}};
 uint32_t len = 0;
 struct ub_sha256 hash;
 char hex[65];
 ac3(file,30,0,3,1);
 memcpy(file+4,(uint8_t[]){0x1e,0x40,0x6f,0xe1,0x03},5);
 ac3_crcs(file,1792);
 CHECK(!ub_aud_silence_ref(UB_AUD_GEN_AC3,&s,file,1792,&d));
 CHECK(!ub_aud_silence_au(&d,0,out,sizeof out,&len) && len==sizeof out);
 ub_sha256_init(&hash);
 ub_sha256_feed(&hash,out,sizeof out);
 ub_sha256_end(&hash,hex);
 CHECK(!strcmp(hex,"d08e08dbc63515501ea101fdb7e1e37ceefc92e30541eaaf1b1e8a8bbd4a65ba"));
}

static void ac3_integrity(void) {
 struct ub_aud_cbr c;
 uint32_t n = ac3(file,30,0,3,1);
 CHECK(!probe(n,&c));
 uint8_t original[1792];
 memcpy(original,file,n);
 CHECK(!ub_aud_cbr_prepare(&c,file) && !memcmp(original,file,n));
 file[0] ^= 1;
 CHECK(ub_aud_cbr_prepare(&c,file)==1);
 file[0] ^= 1;
 file[6] ^= 4;
 CHECK(ub_aud_cbr_prepare(&c,file)==1);
 file[4] ^= 64; /* different rate after repairing the CRC */
 ac3_crcs(file,n);
 CHECK(ub_aud_cbr_prepare(&c,file)==-1);
 memcpy(file,original,n);
 file[n-1] ^= 1;
 CHECK(ub_aud_cbr_prepare(&c,file)==1 && probe(n,&c)!=0);
}

static void ac3_silence(void) {
 uint8_t out[1792];
 uint32_t len = 0;
 struct ub_aud_desc d;
 struct ub_aud_struct shape = {.coding=0x81,.u.ac3={30,8,3,1}};
 ac3(file,30,0,3,1);
 /* All five optional fields and a 64-byte addbsi ending off-byte. */
 unsigned pos=59;
 const unsigned widths[]={8,8,7,14,14};
 for (int i=0; i<5; i++) {
  if (i==3) pos+=2;
  put_bits(file,pos,1,1);
  pos+=1+widths[i];
 }
 put_bits(file,pos,7,127);
 pos+=7+512;
 ac3_crcs(file,1792);
 CHECK(dd_header(file,1792,0x81)==pos);
 for (unsigned n=0; n<(pos+7)/8; n++) CHECK(!dd_header(file,n,0x81));
 CHECK(!ub_aud_silence_ref(UB_AUD_GEN_AC3,&shape,file,1792,&d));
 CHECK(ub_aud_silence_au(&d,0,out,sizeof out-1,&len)<0);
 CHECK(!ub_aud_silence_au(&d,0,out,sizeof out,&len) && len==1792);
 CHECK(!crc16(out+2,1118) && !crc16(out+2,1790));
 for (unsigned i=32; i<pos; i++) CHECK(!((file[i/8]^out[i/8]) & (128u>>(i%8))));
 CHECK(dd_header(out,len,0x81) && memcmp(file,out,len));
 d.len--;
 CHECK(ub_aud_silence_au(&d,0,out,sizeof out,&len)<0);
}

static void dts_native(void) {
 static const uint8_t header[]={0x7f,0xfe,0x80,1,0xfc,0x3c,0x7d,0xb2,0x37,0,1,0x38,0};
 struct ub_aud_cbr c;
 struct ub_aud_tuple tuple;
 struct ub_aud_desc d;
 struct ub_aud_sil sh;
 uint8_t out[2012];
 uint32_t len=0;
 memset(file,0x33,4024);
 memcpy(file,header,13);
 memcpy(file+2012,header,13);
 CHECK(!probe(4024,&c));
 CHECK(c.kind==UB_AUD_F_DTS && c.au_bytes==2012 && c.au_ticks==960 && !c.count);
 CHECK(c.st.stream_type==0x82 && c.st.sid==0xfd && c.st.ext==0x71 && !c.st.split);
 ub_aud_cbr_tuple(&c,&tuple);
 const struct ub_aud_qual *q=ub_aud_qual_find(&tuple,NULL);
 CHECK(q && q->gen==5);
 tuple.structure.u.dts[1]=6;
 CHECK(!ub_aud_qual_find(&tuple,NULL));
 CHECK(!ub_aud_silence_ref(5,&c.structure,file,2012,&d));
 CHECK(!ub_aud_silence_shape(&d,&sh) && sh.len==2012 && sh.dur==960 && sh.span==960);
 CHECK(ub_aud_silence_au(&d,0,out,sizeof out-1,&len)<0);
 CHECK(!ub_aud_silence_au(&d,0,out,sizeof out,&len) && len==sizeof out);
 struct ub_sha256 hash;
 char hex[65];
 ub_sha256_init(&hash);
 ub_sha256_feed(&hash,out,sizeof out);
 ub_sha256_end(&hash,hex);
 CHECK(!strcmp(hex,"cea6e2c86f071e279fa5865c1fe8417595b4f9f1d4c9543d3f340d2fc3d45c28"));
 CHECK(!ub_aud_cbr_prepare(&c,file) && !memcmp(file,file+2012,2012));
 for (unsigned i=0;i<13;i++) {
  file[2012+i]^=1;
  CHECKF((ub_aud_cbr_prepare(&c,file+2012)<0)==(i<8),"byte %u",i);
  struct ub_aud_cbr tail;
  CHECK(ub_aud_cbr_probe(file,2013+i,4024,&tail)==(i<8 ? UB_AUD_CBR_SHORT : UB_AUD_CBR_OK));
  file[2012+i]^=1;
 }
 d.d[12]^=1;
 CHECK(!ub_aud_silence_shape(&d,&sh));
 CHECK(!probe(4023,&c) && ub_aud_cbr_probe(file,2011,4024,&c)!=0);
}

static void ec3_native(void) {
 struct ub_aud_cbr c;
 struct ub_aud_tuple t;
 uint32_t n=eac3(file,0,0,1280,3,7,1);
 memcpy(file+n,file,n);
 CHECK(!probe(n*2,&c));
 CHECK(c.kind==UB_AUD_F_EAC3 && !c.count && c.au_ticks==2880 && c.au_bytes==2560);
 CHECK(c.st.stream_type==0x84 && c.st.sid==0xfd && c.st.ext==0x72 && !c.st.split && !c.st.ext2);
 ub_aud_cbr_tuple(&c,&t);
 const struct ub_aud_qual *q=ub_aud_qual_find(&t,NULL);
 CHECK(q && q->gen==3);
 t.ext=0x71;
 CHECK(!ub_aud_qual_find(&t,NULL));
 CHECK(!ub_aud_cbr_prepare(&c,file) && !memcmp(file,file+n,n));
 for (unsigned i=0; i<7; i++) CHECK(!dd_header(file,i,0x84));
 for (unsigned i=0; i<45; i++) {

  memcpy(file+n,file,n);
  file[n+i/8]^=0x80>>(i%8);
  crc_end(file+n,2,n);
  struct ub_aud_cbr bad;
  CHECK(!probe(n*2,&bad) || i==17);
  CHECK((ub_aud_cbr_prepare(&c,file+n)==0)==(i==39)); /* 5.1 to 5.0 is a valid join */
 }
 memcpy(file+n,file,n); /* isolate truncation from the last header mutation */
 CHECK(probe(n-1,&c)!=0 && !probe(n*2-1,&c) && ub_aud_cbr_probe(file,n-1,n*2,&c)!=0);
 CHECK(ub_aud_cbr_probe(file,n,UINT64_MAX/2560*2560,&c)!=0);
 CHECK(probe(eac3(file,1,0,1280,3,7,1),&c)!=0);
 CHECK(probe(eac3(file,0,1,1280,3,7,1),&c)!=0);
 CHECK(!probe(eac3x(file,0,0,1280,3,7,1,16,-1,1,31),&c));
 struct ub_aud_desc d;
 CHECK(!ub_aud_silence_ref(3,&c.structure,file,n,&d)); /* no payload scan for FILL */
}

static void ec3_silence(void) {
 uint32_t n=eac3x(file,0,0,1280,3,7,1,16,-1,-1,31), len=0;
 uint8_t out[2560];
 struct ub_aud_cbr c;
 struct ub_aud_desc d;
 CHECK(!probe(n,&c));
 CHECK(!ub_aud_silence_ref(3,&c.structure,file,n,&d) && d.len==17);
 CHECK(ub_aud_silence_au(&d,0,out,sizeof out-1,&len)<0);
 CHECK(!ub_aud_silence_au(&d,0,out,sizeof out,&len) && len==n && !crc16(out+2,n-2));
 struct ub_sha256 hash;
 char hex[65];
 ub_sha256_init(&hash);
 ub_sha256_feed(&hash,out,n);
 ub_sha256_end(&hash,hex);
 CHECK(!strcmp(hex,"09dd8c9aef0d18356553daa708ea8eafe5516ba86969b35f7fe0ae4d3a23cad4"));
 d.len--;
 CHECK(ub_aud_silence_au(&d,0,out,sizeof out,&len)<0);
 file[2000]^=1;
 CHECK(ub_aud_cbr_prepare(&c,file)==1 && ub_aud_silence_ref(3,&c.structure,file,n,&d)<0);
 CHECK(probe(n,&c)!=0);
}

/* A plain 5.1 core needs coefficients for the extra centre, but not for a rear pair. */
static void xg_channels(void) {
 struct ub_aud_xll h;
 unsigned n=xg_frame(file,0);
 uint8_t *e=file+2012;
 CHECK(ub_exss(file,e,&h)==n && h.channels==8);
 put_bits(e,130,8,8); put_bits(e,144,16,0x41f);
 CHECK(!ub_exss(file,e,&h));
 /* Padding between an odd-sized core and the HD part prevents a native split. */
 struct ub_aud_cbr c;
 memmove(e+4,e,n-2012); memset(e,0,4); put_bits(file,46,14,2012);
 CHECK(probe(n+4,&c)==UB_AUD_CBR_UNSUPPORTED && ub_xg_check(file,n+4)<0);
 for (unsigned mix=0;mix<=1;mix++) {
  n=xg_frame(file,12*mix);
  put_bits(e,130,8,6); put_bits(e,144,16,0x1f); xll_sum(e+5,127);
  uint8_t *q=e+132+27; /* second set: one channel after the 5.1 bed */
  if (mix) { /* Make room for 108 bits of mixing coefficients before NAVI. */
   memmove(q+24,q+11,13); q[24]=1; xll_sum(q+24,6);
  }
  memset(q,0,11+13*mix);
  put_bits(q,0,10,10+13*mix); put_bits(q,15,5,23); put_bits(q,20,5,23); put_bits(q,25,4,12);
  put_bits(q,34,2,mix ? 2 : 1); put_bits(q,35+mix,1,1);
  put_bits(q,36+109*mix,20,0x80040);
  xll_sum(q,11+13*mix);
  CHECK(ub_xg_size(file,e)==n && (ub_xg_check(file,n)==0)==mix);
 }
}
static void xg_headers(void) {
 uint8_t *a=file+1, *ex=a+2012, *p=ex+132;
 unsigned n=xg_frame(a,8);
 CHECK(ub_xg_size(a,ex)==n && !ub_xg_check(a,n));
 struct ub_aud_struct initial,changed;
 struct ub_aud_xll header;
 CHECK(!ub_xg_read(a,n,&initial,&header));
 ex[4]=0xa5; /* User bits precede the protected part of the header. */
 CHECK(!ub_xg_read(a,n,&changed,&header) && ub_aud_key_same(&initial,&changed));
 put_bits(ex,144,16,0x84b); /* same channel count, different speaker positions */
 xll_sum(ex+5,127);
 CHECK(ub_xg_read(a,n,&changed,&header) || !ub_aud_key_same(&initial,&changed));
 xg_frame(a,8);
 for (unsigned i=0; i<n; i++) CHECK(ub_xg_check(a,i)!=0);
 CHECK(ub_xg_check(a,n+1)!=0);
 uint8_t short_au[2012];
 memcpy(short_au,a,sizeof short_au);
 CHECK(ub_xg_check(short_au,sizeof short_au)<0);
 CHECK(ub_xg_check(a,UINT32_MAX)<0);
 for (unsigned i=0; i<13; i++) {
  a[i]^=1; CHECKF((ub_xg_check(a,n)<0)==(i<8),"core %u",i); a[i]^=1;
 }
 /* Exercise each checksum independently, then repair it to isolate
  * the structural checks, including the field and length boundaries. */
 const unsigned starts[]={5,136,144,159,170}, sizes[]={127,8,15,11,6};
 for (unsigned i=0;i<5;i++) {
  uint8_t *q=ex+starts[i]+sizes[i]-1;
  *q^=1; CHECK(ub_xg_check(a,n)==1); *q^=1;
 }
 /* Valid, internally consistent ExSS sizes for a different AU.
  * The inner XLL size and NAVI still match the supplied buffer. */
 put_bits(ex,51,16,195); put_bits(ex,90,16,63); put_bits(ex,979,16,63);
 xll_sum(ex+5,127);
 CHECK(ub_xg_size(a,ex)==n+4 && ub_xg_check(a,n)<0);
 const unsigned bad_ex[]={0,40,42,50,59,68,73,79,89,101,108,119,124,128,134,139,145,160,169,259,264,963,978,992,995,1005,1012,1023,1032};
 for (unsigned i=0; i<sizeof bad_ex/sizeof *bad_ex; i++) {
  unsigned b=bad_ex[i];
  xg_frame(a,8);
  ex[b/8]^=0x80>>(b%8); xll_sum(ex+5,127);
  CHECKF((ub_xg_check(a,n)!=0)==(b!=139 && b!=995 && b!=1005 && b!=1023 && b!=1032),"bit %u",b);
 }
 xg_frame(a,8); p[5]^=0x10; /* declared CRC moved by one byte */
 CHECK(ub_xg_check(a,n)!=0);
 xg_frame(a,8); put_bits(p,67,5,23); xll_sum(p+4,8);
 CHECK(ub_xg_check(a,n)==1); /* 24-bit entries move the NAVI CRC */
 const unsigned bad_common[]={32,44,50,58,62,66,72,74,78};
 for (unsigned i=0; i<sizeof bad_common/sizeof *bad_common; i++) {
  unsigned b=bad_common[i];
  xg_frame(a,8);
  p[b/8]^=0x80>>(b%8); xll_sum(p+4,8);
  CHECKF((ub_xg_check(a,n)<0)==(b!=72),"bit %u",b);
 }
 for (unsigned k=0;k<2;k++) {
  uint8_t *q=p+(k ? 27 : 12);
  for (unsigned bit=10;bit<(k ? 57u : 61u);bit++) {
   if (bit>=14 && bit<(k ? 16u : 20u)) continue;
   xg_frame(a,8);
   q[bit/8]^=0x80>>(bit%8); xll_sum(q,k ? 11 : 15);
   unsigned quality=bit-(k ? 16 : 20);
   CHECKF((ub_xg_check(a,n)<0)==(quality>=5 || quality==1),"set %u bit %u",k,bit);
  }
  xg_frame(a,8); put_bits(q,0,10,1023); CHECK(ub_xg_check(a,n)<0);
  xg_frame(a,8); put_bits(q,k ? 58 : 62,4,15); xll_sum(q,k ? 11 : 15); CHECK(ub_xg_check(a,n)<0);
 }
 xg_frame(a,8); put_bits(p+12,61,4,15); xll_sum(p+12,15); CHECK(ub_xg_check(a,n)<0);
 xg_frame(a,8); put_bits(p,59,8,0x36); put_bits(p,67,5,12); xll_sum(p+4,8);
 CHECK(ub_xg_check(a,n)<0); /* 28 NAVI bytes would overrun the remaining 22 */
 xg_frame(a,8); p[38]=0; xll_sum(p+38,6); CHECK(ub_xg_check(a,n)<0);
 xg_frame(a,8); p[38]=255; xll_sum(p+38,6); CHECK(ub_xg_check(a,n)<0);
}

static void xg_silence(void) {
 struct ub_aud_struct shape={.coding=0x86,.u.xll={9,2,2,24},.speakers=0x40f};
 struct ub_aud_desc d;
 struct ub_aud_sil sh;
 unsigned n=xg_frame(file,12);
 CHECK(!ub_aud_silence_ref(6,&shape,file,n,&d));
 CHECK(d.len==13+9+132+10+9); /* core, compact map, ExSS, two sets */
 CHECK(!ub_aud_silence_shape(&d,&sh) && sh.len==2196 && sh.dur==960 && sh.span==960);
 uint8_t out[2196];
 uint32_t len=0;
 CHECK(ub_aud_silence_au(&d,0,out,sizeof out-1,&len)<0);
 CHECK(!ub_aud_silence_au(&d,0,out,sizeof out,&len) && len==2196 && !ub_xg_check(out,len));
 CHECK(!memcmp(out,file,13) && out[13]==0x18 && out[2144+14]>>4==15);
 CHECK(!memcmp(out+2012+15,file+2012+15,105));
 CHECK(!memcmp(out+2144+38,(uint8_t[]){1,1,0,0},4));
 CHECK(out[2144+13]==0x97 && out[2144+28]==0x87); /* counts and full channels */
 CHECK(out[2144+44]==0x80 && out[2144+46]==0x80 && out[2144+48]==0x80 && out[2144+49]==0x80);
 put_bits(d.d+15,0,16,130*8); /* within output capacity but would overwrite the ExSS CRC */
 CHECK(ub_aud_silence_shape(&d,&sh)<0);
 put_bits(d.d+15,0,16,979); d.len--; CHECK(ub_aud_silence_shape(&d,&sh)<0);
}

static void peak_headers(void) {
 const unsigned lengths[]={10392,14488,32664,32668,32668,32768};
 for (unsigned i=0;i<6;i++) {
  unsigned n=lengths[i], width=i<2 ? 14 : i==2 ? 15 : i==5 ? 32 : 16;
  unsigned hs=(74+width+7)/8+2+(i==3 ? 5 : 0);
  xg_peak(file,n,width,width,hs);
  CHECK(!ub_xg_check(file,n));
 }
 uint8_t *p=file+2144;
 /* A 32-bit NAVI addition must never wrap into a plausible end. */
 memset(p+42,0xff,4);
 xll_sum(p+42,18);
 CHECK(ub_xg_check(file,32768)<0);
 xg_peak(file,32668,16,16,14);
 put_bits(p,36,8,12); xll_sum(p+4,9);
 CHECK(ub_xg_check(file,32668)<0);
}

static void thd_headers(void) {
 uint8_t *p=file+1;
 struct ub_thd_frame f;
 unsigned n=thd_frame(p,0,4,36,7);
 CHECK(ub_thd_size(p)==n && !ub_thd_read(p,n,0,0,&f) && f.major && f.sub==4);
 for (unsigned i=0;i<n;i++) CHECK(ub_thd_read(p,i,0,0,&f)<0);
 CHECK(ub_thd_read(p,n,3,0,&f)<0);
 p[23]^=1; CHECK(ub_thd_read(p,n,0,0,&f)==1); p[23]^=1;
 p[0]^=16; CHECK(ub_thd_read(p,n,0,0,&f)==1); p[0]^=16;
 p[n-3]^=1; CHECK(ub_thd_read(p,n,0,0,&f)==1); p[n-3]^=1;
 p[44+2]^=1; thd_fix_body(p+44,36);
 CHECK(ub_thd_read(p,n,0,0,&f)==1);
 n=thd_frame(p,0,4,36,7);
 put_bits(p+4,112,16,0x8000|6214); thd_fix_major(p+4,32);
 CHECK(ub_thd_read(p,n,0,0,&f)<0);
 n=thd_frame(p,1,4,2000,0);
 CHECK(n==8012 && !ub_thd_read(p,n,4,0,&f) && !f.major);
 CHECK(ub_thd_read(p,n,0,0,&f)<0);
 p[4]^=0x40; CHECK(ub_thd_read(p,n,4,0,&f)<0);
}
static void thd_silence(void) {
 for (unsigned sub=3;sub<=4;sub++) {
  unsigned n=thd_frame(file,128,sub,36,20);
  struct ub_aud_struct shape={.coding=0x83,.u.thd={sub,sub==4 ? 3 : 0,sub==4 ? 32 : 28}};
  struct ub_aud_desc ref;
  struct ub_aud_sil sh;
  struct ub_thd_frame f;
  CHECK(!ub_aud_silence_ref(UB_AUD_GEN_THD,&shape,file,n,&ref));
  CHECK(!ub_aud_silence_shape(&ref,&sh) && !sh.repeat && sh.len==120 && sh.dur==75 && sh.span==9600);
  uint8_t au[120];
  struct ub_thd_grid t={65510,14};
  uint32_t len;
  CHECK(ub_aud_silence_au(&ref,0,au,120,&len)<0);
  CHECK(ub_thd_silence(&ref,t,au,119)<0);
  CHECK(!ub_thd_silence(&ref,t,au,120) && !ub_thd_read(au,120,0,0,&f));
  CHECK(f.sub==3 && f.time.input==65510 && f.time.output==14 && au[23]==1);
  if (sub==3) CHECK(!memcmp(au+4,file+4,28));
  CHECK(!ub_thd_silence(&ref,t,au,22) && !ub_thd_read(au,22,3,0,&f) && !f.major);
 }
}

static void variant_fill(struct ub_aud_cbr *c) {
 struct ub_aud_tuple t;
 struct ub_aud_desc ref;
 struct ub_aud_sil sh;
 uint8_t out[12000];
 unsigned n;
 ub_aud_cbr_tuple(c,&t);
 const struct ub_aud_qual *q=ub_aud_qual_find(&t,NULL);
 CHECK(q);
 if (!q) return;
 CHECK(!ub_aud_silence_ref(q->gen,&c->structure,file,c->au_bytes,&ref));
 CHECK(!ub_aud_silence_shape(&ref,&sh) && sh.len==c->au_bytes && sh.dur==c->au_ticks);
 CHECK(!ub_aud_silence_au(&ref,0,out,sizeof out,&n) && n==c->au_bytes);
 CHECK(!ub_aud_cbr_prepare(c,out));
}

static void pcm_variants(void) {
 struct ub_aud_cbr c;
 for (unsigned ch=1;ch<=8;ch+=ch==1 ? 1 : ch==2 ? 4 : 2)
  for (unsigned rate=48000;rate<=(ch==2 ? 192000u : 96000u);rate*=2)
   for (unsigned bits=16;bits<=24;bits+=8) {
    unsigned bytes=ch*(rate/200)*(bits/8);
    CHECK(!probe(wav(file,ch,rate,bits,0,0,bytes,bytes),&c));
    CHECK(c.au_bytes==bytes && c.au_ticks==450);
    if (ch==1) CHECK(c.presentation==1 && c.st.priv[2]>>4==1 && c.st.priv[0]*256u+c.st.priv[1]==2*bytes);
    variant_fill(&c);
   }
}
static void mono_dd(void) {
 struct ub_aud_cbr c;
 for (unsigned code=12;code<=36;code+=2) {
  unsigned n=ac3(file,code,0,1,0);
  CHECK(!probe(n,&c) && c.presentation==1 && c.coding==0x81 && ub_aud_channels(&c)==1);
  variant_fill(&c);
 }
 CHECK(!probe(eac3(file,0,0,384,3,1,0),&c) && c.presentation==1 && c.coding==0x84);
 variant_fill(&c);
 CHECK(!probe(ac3(file,20,0,1,1),&c) && c.presentation==6);
 CHECK(probe(ac3(file,20,0,0,0),&c)!=0);
 CHECK(!probe(ac3(file,12,0,2,0),&c) && ub_aud_channels(&c)==2);
}

static void mono_dts(void) {
 static const uint8_t mono[]={0x7f,0xfe,0x80,1,0xfc,0x3c,0x1f,0xf0,0x35,0x40,9,0x3b,0x80};
 static const uint8_t x96[]={0x7f,0xfe,0x80,1,0xfc,0x3c,0x7d,0xc2,0x77,0,0x5d,0x3b,0x80};
 struct ub_aud_cbr c;
 memcpy(file,mono,13);
 CHECK(!probe(512,&c) && c.presentation==1 && c.au_bytes==512 && ub_aud_channels(&c)==1);
 variant_fill(&c);
 put_bits(file,60,6,1);
 CHECK(probe(512,&c)!=0); /* A+B */
 struct ub_aud_desc d={.coding=0x82,.gen=UB_AUD_GEN_DTS,.len=13};
 memcpy(d.d,x96,13);
 unsigned len=0;
 CHECK(!ub_aud_silence_au(&d,0,file,2013,&len) && len==2013);
 CHECK(!probe(2013,&c) && c.fs==4 && c.presentation==6);
 variant_fill(&c);
 struct ub_sha256 hash;
 char hex[65];
 ub_sha256_init(&hash); ub_sha256_feed(&hash,file,len); ub_sha256_end(&hash,hex);
 CHECK(!strcmp(hex,"c8a54adeb25fa992e44372f7e87bb42ad5c9f7de3639cc88a496172b33643bd8"));
 file[1768]^=1; CHECK(probe(2013,&c)!=0);
}

static void ma_variants(void) {
 for (unsigned i=0;i<5;i++) {
  unsigned ch=i==0 ? 1 : i==3 ? 6 : 2, depth=i==1 ? 16 : 24;
  unsigned n=small_ma(file,ch,depth), split=n-72;
  if (i==3) { /* 96/24 core under a 96 kHz asset */
   file[10]|=0x50; put_bits(file+split,159,12,0x205); xll_sum(file+split+5,27);
  }
  if (i==4) { /* Lt/Rt representation instead of a speaker map */
   uint8_t *e=file+split;
   put_bits(file,60,6,4); memset(e+17,0,13); put_bits(e,136,2,1);
   put_bits(e,139,3,2); put_bits(e,146,12,0x201); put_bits(e,158,16,39); put_bits(e,174,1,1);
   xll_sum(e+5,27); put_bits(e+44,34,7,0); xll_sum(e+44,15);
  }
  struct ub_aud_struct key;
  struct ub_aud_xll x;
  CHECK(!ub_xg_read(file,n,&key,&x) && x.depth==depth && x.channels==ch && x.core==split);
  struct ub_aud_desc d;
  uint8_t sil[2300];
  unsigned size=0;
  CHECK(!ub_aud_silence_ref(6,&key,file,n,&d));
  CHECK(!ub_aud_silence_au(&d,0,sil,sizeof sil,&size) && !ub_xg_check(sil,size));
  CHECK(!memcmp(file,sil,13) && size>split+32);
  if (i==3) {
   unsigned dsync=8*((split-242)&~3u)+48+6+30+45+60+250+16+250;
   CHECK(sil[(dsync>>3)+1]==255);
  }
  if (i==1) { /* A stereo MA track followed by a split 7.1 unit at the same rate and split. */
   struct ub_aud_cbr c={.coding=0x86,.fs=1,.st={.sid=0xfd,.ext=0x71,.ext2=0x72,.split=2012},.structure=key};
   unsigned bytes=xg_frame(file,0);
   put_bits(file+2012,995,1,0); xll_sum(file+2017,127);
   CHECK(!ub_xg_read(file,bytes,&key,&x) && x.fragment && x.core==c.st.split && ub_aud_goes_on(&c,&key));
  }
  if (split==1024 && i!=4) {
   CHECK((sil[split+26]&0xe0)==0x20 && !(file[split+26]&0xe0));
   uint8_t *e=file+split;
   put_bits(e,51,16,963); put_bits(e,90,16,931); put_bits(e,165,16,931);
   put_bits(e,191,1,1); put_bits(e,192,16,928);
   put_bits(e+32,928*8,32,0x41a29547); xll_sum(e+5,27);
   CHECK(!ub_xg_check(file,split+964));
   CHECK(ub_aud_silence_ref(6,&key,file,split+964,&d)<0);
   put_bits(e,192,16,929); xll_sum(e+5,27);
   CHECK(ub_xg_check(file,split+964)<0);
  }
 }
}

static void small_thd(void) {
 for (unsigned i=0;i<3;i++) {
  unsigned sub=i==1 ? 1 : 2, n=thd_frame(file,0,sub,36,0);
  put_bits(file+4,32,32,i==0 ? 0x00c10002 : i==1 ? 0x00008001 : 0x1007800f);
  put_bits(file+4,112,16,1500); thd_fix_major(file+4,28);
  if (sub==2) {
   uint8_t *sd=file+36+36;
   if (!i) { put_bits(sd,32,12,0x210); put_bits(sd,115,6,0); }
   else put_bits(sd,0,16,0xf1ea);
   thd_fix_restart(sd,i ? 6 : 1); thd_fix_body(sd,36);
  }
  struct ub_aud_struct key={.coding=0x83,.u.thd={sub,0,28,i==0 ? 2 : i==1 ? 0 : 1}};
  struct ub_aud_desc ref;
  CHECK(!ub_aud_silence_ref(7,&key,file,n,&ref));
  CHECK(ref.len==(i==0 ? 80 : i==1 ? 58 : 90));
  struct ub_thd_frame s;
  CHECK(!ub_thd_read(ref.d,ref.len,sub,0,&s) && s.mono==!i && s.fs==(i==2 ? 4 : 1));
  CHECK(!ub_thd_silence(&ref,s.time,file,i==1 ? 10 : 16));
  CHECK(!ub_thd_read(file,i==1 ? 10 : 16,sub,0,&s));
 }
}

static void stereo_ec3(void) {
 for (unsigned big=0;big<2;big++) {
  unsigned n=eac3x(file,0,0,big ? 768 : 384,3,2,0,16,-1,-1,big ? 31 : 27);
  /* Compression on both, plus per-block mix config at 192 kb/s. */
  put_bits(file,50,9,big ? 0x1ff : 0x1f6);
  put_bits(file,59,29,big ? 0 : 0x10471ca0);
  crc_end(file,2,n);
  struct ub_aud_cbr c;
  CHECK(!probe(n,&c) && c.presentation==3 && c.au_ticks==2880 && c.au_bytes==n);
  CHECK(c.st.sid==0xfd && c.st.ext==0x72 && !c.st.split && !c.st.ext2);
  struct ub_aud_desc d;
  uint8_t out[1536];
  unsigned len=0;
  CHECK(!ub_aud_silence_ref(3,&c.structure,file,n,&d));
  CHECK(!ub_aud_silence_au(&d,0,out,sizeof out,&len) && len==n && !ub_aud_cbr_prepare(&c,out));
  struct ub_sha256 hash;
  char hex[65];
  ub_sha256_init(&hash); ub_sha256_feed(&hash,out,n); ub_sha256_end(&hash,hex);
  CHECK(!strcmp(hex,big ? "69dfcde3b4e3d8e32b16c4e868061aee7d00ee1edffe45c0a5ca3f1461ca02d3" :
                         "46a89aa1d6a7e9b03f13eae8e26fe3dbbf8644d1d997af874728993c79ffdfcd"));
 }
 CHECK(probe(eac3(file,0,0,640,3,2,0),&(struct ub_aud_cbr){0})==0);
}

static void hra_51(void) {
 struct ub_aud_desc d=extension_ref(file,1);
 d.len=22+28;
 d.d[14]=28; d.d[16]=166; d.d[17]=1;
 uint8_t *e=d.d+22;
 memset(e,0,28);
 put_bits(e,0,32,0x64582025); put_bits(e,43,8,27);
 put_bits(e,67,23,0x600202);  put_bits(e,106,9,9);
 put_bits(e,121,5,23); put_bits(e,126,4,12); put_bits(e,130,8,5);
 put_bits(e,138,12,0xa78); put_bits(e,150,16,0x21);
 put_bits(e,186,1,1);
 unsigned n=0;
 CHECK(!ub_aud_silence_au(&d,0,file,4024,&n) && n==2064);
 struct ub_aud_cbr c;
 CHECK(!probe(n,&c) && c.coding==0x85 && c.structure.u.dts[4]==6);
 CHECK(c.st.ext==0x71 && c.st.ext2==0x72 && c.st.split==2012);
 variant_fill(&c);
 CHECK(ub_xg_crc(file+2017,23)==0 && ub_xg_crc(file+2044,10)==0);
 file[2053]^=1; CHECK(ub_aud_cbr_prepare(&c,file)==1);
 put_bits(file+2040,40,14,1970); xll_sum(file+2044,10);
 CHECK(ub_aud_cbr_prepare(&c,file)<0);
}

static void dd_refusals(void) {
 struct ub_aud_cbr c;
 CHECK(probe(ac3(file,30,0,0,0),&c)==UB_AUD_CBR_UNSUPPORTED);
 for (unsigned bsid=11;bsid<16;bsid++)
  CHECK(probe(eac3x(file,0,0,1280,3,7,1,bsid,-1,-1,31),&c)==0);
 CHECK(probe(eac3(file,2,0,1280,3,7,1),&c)==UB_AUD_CBR_UNSUPPORTED);
 CHECK(probe(eac3(file,0,0,1280,1,7,1),&c)==0);
 CHECK(probe(eac3(file,0,0,1280,0,7,1),&c)==0);
 unsigned n=eac3(file,0,0,1280,3,7,1);
 file[4]|=0xc0; crc_end(file,2,n);
 CHECK(probe(n,&c)==UB_AUD_CBR_UNSUPPORTED);
}
/* Indexed by mode and LFE, independent of the production masks. A missing row is a test error. */
static void layouts(void) {
 static const char dual[]="two programmes", dd[]="unsupported independent DD+ bed", core[]="unsupported standalone DTS bed";
 static const char *const reason[][20]={
  {dual,dual,"ok","ok","ok","ok","ok","ok","ok","ok","ok","ok","ok","ok","ok","ok"},
  {dual,dual,"ok",dd,"ok",dd,dd,dd,dd,dd,dd,dd,dd,dd,"ok","ok"},
  {"ok",core,dual,dual,"ok","ok","sum/difference","sum/difference",core,core,
   "ok","ok",core,core,"ok","ok","ok",core,"ok","ok"}
 };
 static const unsigned expected[]={14,4,10};
 for (unsigned format=0;format<3;format++) {
  unsigned accepted=0;
  for (unsigned i=0;i<(format==2 ? 20u : 16u);i++) {
   unsigned mode=i>>1,lfe=i&1,n;
   if (!format) n=ac3(file,30,0,mode,lfe);
   else if (format==1) n=eac3(file,0,0,1280,3,mode,lfe);
   else {
    xg_frame(file,0); n=2012;
    put_bits(file,60,6,mode); put_bits(file,85,2,2*lfe);
   }
   struct ub_aud_cbr c;
   const char *why=reason[format][i];
   int ok=!probe(n,&c);
   CHECKF(why && *why && ok==!strcmp(why,"ok"),"family %u mode %u LFE %u: %s",format,mode,lfe,why ? why : "missing row");
   if (ok) { accepted++; variant_fill(&c); }
  }
  CHECK(accepted==expected[format]);
 }
}
static void dd_variants(void) {
 struct ub_aud_cbr c;
 for (unsigned code=20;code<=36;code+=2)
  for (unsigned six=0;six<=1;six++) {
   unsigned n=ac3(file,code,0,six ? 7 : 2,six);
   CHECK(!probe(n,&c) && c.presentation==(six ? 6 : 3) && c.au_bytes==n);
   variant_fill(&c);
  }
 unsigned len=eac3(file,0,0,640,2,7,1), made;
 put_bits(file,53,1,1); crc_end(file,2,len);
 CHECK(!probe(len,&c) && c.au_ticks==1440);
 struct ub_aud_desc d;
 uint8_t out[1280];
 CHECK(!ub_aud_silence_ref(3,&c.structure,file,len,&d));
 CHECK(!ub_aud_silence_au(&d,0,out,sizeof out,&made) && !(out[6]&4) && (file[6]&4));
 variant_fill(&c);
}

static void joc_fill(void) {
 uint8_t original[2560],out[2560];
 struct ub_aud_cbr c;
 struct ub_aud_desc d;
 unsigned n=eac3x(file,0,0,1280,3,7,1,16,-1,1,31), len=0;
 /* A second addbsi byte after the JOC flag must not be changed. */
 put_bits(file,54,6,1);
 put_bits(file,60,16,0xa571);
 memcpy(file+200,(uint8_t[]){0x58,0x38,0,3,0,0x10,0},7);
 crc_end(file,2,n);
 memcpy(original,file,n);
 CHECK(!probe(n,&c) && c.structure.u.eac3[4]==1);
 CHECK(!ub_aud_silence_ref(3,&c.structure,file,n,&d) && d.len==20);
 CHECK(!ub_aud_silence_au(&d,0,out,sizeof out,&len) && len==n);
 CHECK(!memcmp(original,file,n) && !crc16(out+2,n-2));
 for (unsigned i=0;i<76;i++) CHECK(((original[i/8]^out[i/8])>>(7-i%8)&1)==(i==67));
 CHECK(!memcmp(out+200,(uint8_t[7]){0},7));
 struct ub_aud_struct key;
 struct ub_dd dd;
 CHECK(!ub_dd_read(out,n,&key,&dd) && !key.u.eac3[4] && key.u.eac3[2]==7 && key.u.eac3[3]==1);
 CHECK(!ub_aud_cbr_prepare(&c,out)); /* JOC may come and go in an independent stream. */
}
static void standalone_71(void) {
 for (unsigned blocks=0;blocks<=3;blocks+=3) {
  unsigned first=blocks ? 920 : 620, second=blocks ? 616 : 488, n=first+second;
  struct ub_aud_cbr c;
  eac3(file,0,0,first/2,blocks,7,1);
  uint8_t *dep=file+first;
  eac3x(dep,1,0,second/2,blocks,5,0,16,0x1a00,-1,31);
  CHECK(!probe(first,&c) && probe(n-1,&c)!=0);
  memcpy(file+n,file,n);
  CHECK(!ub_aud_cbr_probe(file,n+7,2*n,&c) && !c.count);
  CHECK(!probe(2*n,&c) && c.coding==0x84 && c.au_bytes==n && c.au_ticks==(blocks ? 2880u : 480u));
  CHECK(c.st.sid==0xfd && c.st.ext==0x72 && !c.st.split && !c.st.ext2);
  CHECK(ub_aud_coded(&c,file,first)<0); /* missing dependent */
  CHECK(c.structure.u.eac3[4]==UB_DD_DEPENDENT && ub_aud_cbr_off(&c,1)==n);
  variant_fill(&c);
  dep[second-1]^=1;
  CHECK(ub_aud_cbr_prepare(&c,file)==1);
  /* Each change below has a fresh CRC, so only structure rejects it. */
  for (unsigned i=0;i<8;i++) {
   eac3x(dep,i==0 ? 0 : 1,i==1,second/2-(i==2),i==3 ? 2 : blocks,
         i==4 ? 4 : 5,i==5,16,i==6 ? 0x0200 : 0x1a00,i==7 ? 1 : -1,31);
   CHECK(ub_aud_cbr_prepare(&c,file)<0);
  }
  eac3x(dep,1,0,second/2,blocks,5,0,16,0x1a00,-1,31);
  eac3x(file,0,0,first/2,blocks,7,1,16,-1,1,31);
  CHECK(probe(n,&c)!=0);
 }
}

static void paired_mode(void) {
 struct ub_aud_cbr c;
 struct ub_aud_tuple pair={.coding=0x84,.sid=0xfd,.ext=0x71,.ext2=0x72,.fs=1,.presentation=6,
                           .structure={.coding=0x84,.u.eac3={3,16,5,0}}};
 CHECK(!ub_aud_qual_find(&pair,NULL));
 unsigned n=ac3(file,36,0,7,1);
 file[5]=6<<3;
 ac3_crcs(file,n);
 n+=eac3x(file+n,1,0,2048,3,5,0,16,0x1a00,-1,31);
 CHECK(!probe(n,&c) && c.coding==0x84 && c.st.split==2560 && c.st.ext==0x71 && c.st.ext2==0x72);
 variant_fill(&c);
 eac3x(file+2560,1,0,2048,3,5,0,16,0x1a01,-1,31);
 CHECK(probe(n,&c)!=0);
}

static void dts_variants(void) {
 static const uint8_t stereo[]={0x7f,0xfe,0x80,1,0xfc,0x3c,0x75,0xb0,0xb6,0xc0,1,0x38,0};
 struct ub_aud_cbr c;
 memcpy(file,stereo,13);
 CHECK(!probe(1884,&c) && c.presentation==3 && c.au_bytes==1884 && ub_aud_channels(&c)==2);
 variant_fill(&c);
 for (unsigned lfe=0;lfe<=2;lfe+=2) {
  xg_frame(file,0);
  file[9]=2; file[10]=9+2*lfe;
  CHECK(!probe(2012,&c) && c.structure.u.dts[3]==lfe && ub_aud_channels(&c)==(lfe ? 6 : 5));
  variant_fill(&c);
 }
}
static void dts_extensions(void) {
 for (int hra=0;hra<=2;hra++) {
  struct ub_aud_desc d=extension_ref(file,hra);
  if (hra==2) { d.d[17]=4; put_bits(d.d+22,159,16,0x41); }
  unsigned n=0;
  CHECK(!ub_aud_silence_au(&d,0,file,7168,&n) && n==(hra==2 ? 2084u : hra ? 2108u : 2012u));
  struct ub_sha256 hash;
  char hex[65];
  ub_sha256_init(&hash); ub_sha256_feed(&hash,file,n); ub_sha256_end(&hash,hex);
  if (hra) CHECK(!ub_xg_crc(file+2017,27));
  else CHECK(!strcmp(hex,"568807855942496e59c01d6bcaa385f29191ad1974b1b5c1e28619a0ccdda548"));
  struct ub_aud_cbr c;
  CHECK(!probe(n,&c) && c.coding==d.coding && c.st.split==(hra ? 2012 : 0));
  variant_fill(&c);
  file[hra==2 ? 2044 : hra ? 2068 : 1808]^=1;
  CHECK(probe(n,&c)!=0);
 }
}

static void thd_variants(void) {
 for (unsigned sub=2;sub<=3;sub++) {
  unsigned n=thd(file,1,sub,36,0,0,0);
  put_bits(file+4,32,32,sub==2 ? 0x0007800f : 0x1057804f);
  put_bits(file+4,112,16,sub==2 ? 6000 : 3000);
  thd_fix_major(file+4,28);
  struct ub_aud_struct key={.coding=0x83,.u.thd={sub,0,28,sub==3}};
  struct ub_aud_desc ref;
  CHECK(ub_aud_channels(&(struct ub_aud_cbr){.kind=UB_AUD_F_THD,.structure=key})==(sub==2 ? 6 : 8));
  CHECK(!ub_aud_silence_ref(7,&key,file,n,&ref));
  CHECK(ref.len==(sub==2 ? 90 : 120));
  struct ub_thd_frame frame;
  CHECK(!ub_thd_read(ref.d,ref.len,sub,0,&frame) && frame.fs==(sub==2 ? 1 : 4));
  unsigned minor=sub==2 ? 16 : 22;
  CHECK(!ub_thd_silence(&ref,frame.time,file,minor) && !ub_thd_read(file,minor,sub,0,&frame));
 }
}

static void dd_rates(void) {
 struct ub_aud_cbr c;
 const unsigned rates[]={224,256,384,448,768};
 for (unsigned i=0;i<5;i++) for (unsigned ch=2;ch<=8;ch+=ch==2 ? 4 : 2) {
  unsigned n=4*rates[i], tail=ch==8 ? 384 : 0;
  eac3(file,0,0,(n-tail)/2,3,ch==2 ? 2 : 7,ch!=2);
  if (tail) eac3x(file+n-tail,1,0,tail/2,3,5,0,16,0x1a00,-1,31);
  CHECK(!probe(n,&c) && c.au_bytes==n && c.au_ticks==2880);
  variant_fill(&c);
 }
 for (unsigned i=0;i<38;i++) {
  unsigned n=ac3(file,i,0,2,0);
  CHECK(!probe(n,&c) && c.au_bytes==n);
 }
 for (unsigned i=0;i<2;i++) for (unsigned j=0;j<4;j++) {
  unsigned core=ac3(file,i ? 36 : 30,0,7,1);
  unsigned dep=(unsigned[]){1536,2048,3072,4096}[j];
  unsigned n=core+eac3x(file+core,1,0,dep/2,3,5,0,11+j,0x1a00,-1,31);
  memcpy(file+n,file,n);
  CHECK(!probe(n,&c) && c.st.split==core && c.au_bytes==n);
  variant_fill(&c);
  for (unsigned have=1;have<n;have++) {
   CHECK(ub_aud_cbr_probe(file,have,2*n,&c)==UB_AUD_CBR_SHORT);
   CHECK(!ub_aud_cbr_probe(file,n+have,2*n,&c) && c.au_bytes==n && c.st.split==core);
  }
 }
}

static void dts_metadata(void) {
 struct ub_aud_cbr c;
 struct ub_aud_desc d;
 unsigned n=xg_frame(file,0);
 (void)n;
 for (unsigned rate=0;rate<32;rate++) {
  put_bits(file,70,5,rate);
  put_bits(file,100,4,rate);
  CHECK(!probe(2012,&c));
 }
 memmove(file+13,file+11,2);
 file[4]|=2;
 xll_sum(file+4,9);
 CHECK(!probe(2012,&c) && !ub_aud_silence_ref(5,&c.structure,file,2012,&d));
 file[11]^=1;
 CHECK(ub_aud_coded(&c,file,2012)==UB_AUD_FRAME_CORRUPT);
 file[11]^=1;
 CHECK(!(d.d[4]&2) && !memcmp(d.d+11,file+13,2));
 variant_fill(&c);
}

static void xll_cursor(void) {
 for (unsigned width=1;width<=32;width=width==1 ? 2 : width+30) {
  for (unsigned id=0;id<8;id++) {
   unsigned n=small_ma(file,2,24);
   uint8_t *e=file+1024;
   if (width==32) {
    memmove(e+36,e+32,40); memset(e+30,0,6); n+=4;
    put_bits(e,43,8,35); put_bits(e,51,16,75); put_bits(e,106,9,17);
   }
   put_bits(e,186,5,width-1);
   put_bits(e,207+width,3,id);
   xll_sum(e+5,n-1024-45);
   struct ub_aud_struct key;
   struct ub_aud_xll h;
   struct ub_aud_desc d;
   unsigned bytes;
   uint8_t out[2048];
   CHECK(!ub_xg_read(file,n,&key,&h) && h.id_pos==207+width);
   CHECK(!ub_aud_silence_ref(6,&key,file,n,&d) && !ub_aud_silence_au(&d,0,out,sizeof out,&bytes));
   CHECK(!ub_xg_read(out,bytes,&key,&h));
   unsigned bit=209+width;
   CHECK((e[bit/8]^out[1024+bit/8])==(0x80u>>(bit&7)));
   e[5]|=32;
   CHECK(!ub_xg_size(file,e) && ub_xg_check(file,n)!=0);
  }
 }
}

static void thd_metadata(void) {
 struct ub_thd_frame h;
 for (unsigned r=0;r<2;r++) {
  unsigned n=thd_frame(file,0,2,36,0);
  uint8_t *sd=file+72;
  put_bits(file+4,32,32,(r<<28)|0x0057a00f);
  for (unsigned sync=0xf1ea;sync<=0xf1eb;sync++) {
   put_bits(sd,0,16,sync);
   thd_fix_restart(sd,6); thd_fix_body(sd,36);
   for (unsigned over=0;over<2;over++) {
    put_bits(file+4,112,16,(6000>>r)+over);
    thd_fix_major(file+4,28);
    CHECK(ub_thd_read(file,n,0,0,&h)==(over ? UB_AUD_FRAME_BAD : UB_AUD_FRAME_OK));
   }
  }
 }
}

int main(void) {
 UB_CASE(0,dd_rates);
 UB_CASE(0,dts_metadata);
 UB_CASE(0,xll_cursor);
 UB_CASE(0,thd_metadata);
 UB_CASE(0,pcm_variants);
 UB_CASE(0,mono_dd);
 UB_CASE(0,mono_dts);
 UB_CASE(0,ma_variants);
 UB_CASE(0,small_thd);
 UB_CASE(0,stereo_ec3);
 UB_CASE(0,hra_51);
 UB_CASE(0,dd_refusals);
 UB_CASE(0,layouts);
 UB_CASE(0,dd_variants);
 UB_CASE(0,joc_fill);
 UB_CASE(0,standalone_71);
 UB_CASE(0,paired_mode);
 UB_CASE(0,dts_variants);
 UB_CASE(0,dts_extensions);
 UB_CASE(0,thd_variants);
 UB_CASE(0,thd_headers);
 UB_CASE(0,thd_silence);
 UB_CASE(0,peak_headers);
 UB_CASE(0,xg_headers);
 UB_CASE(0,xg_channels);
 UB_CASE(0,xg_silence);
 UB_CASE(0,ec3_native);
 UB_CASE(0,ec3_silence);
 UB_CASE(0,dts_native);
 UB_CASE(0,ac3_reference);
 UB_CASE(0,ac3_integrity);
 UB_CASE(0,ac3_silence);
 UB_CASE(0,ac3_native);
 UB_CASE(0,cbr_lpcm);
 UB_CASE(0,cbr_aus);
 UB_CASE(0,cbr_wav_wrapped_size);
 UB_CASE(0,cbr_wav_truncated);
 UB_CASE(0,cbr_w64_size_wrap);
 UB_CASE(0,cbr_w64_fmt_size_wrap);
 if (ub_case_finish() || failures) return 1;
 puts("cbr_test passed");
 return 0;
}
