/* Run the same grammar against independent muxers, hand-built edge
 * cases and the native LPCM probe. Deliberately unaligned input. */
#include "features/audio/format/wav.h"
#include "features/audio/format/cbr.h"
#include "tests/features/audio/audio_gen.h"
#define UB_CASE_TEST "wav_test"
#include "tests/ub_test_case.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL wav_test: case %s: %d %s\n",ub_case_now,__LINE__,#x); exit(1); } } while (0)
static uint8_t storage[200001];
static uint8_t *const buf=storage+1;
static struct ub_wav_walk w;
static struct ub_aud_cbr c;
static const char **files;
static int parse(unsigned n) {
 w=(struct ub_wav_walk){.size=n};
 return ub_wav_step(&w,buf,n);
}
static void wav_real(void) {
 for (unsigned i=0;i<2;++i) {
  FILE *fp=fopen(files[i],"rb");
  CHECK(fp);
  size_t n=fread(buf,1,200000,fp);
  CHECK(n && feof(fp) && !fclose(fp));
  CHECK(parse(n)==UB_WAV_OK && w.wave64==i && w.pcm.channels==2 && w.pcm.rate==48000);
  CHECK(w.pcm.floating==!i && w.pcm.container_bits==(i ? 24:32) && w.pcm.valid_bits==w.pcm.container_bits);
  CHECK(w.pcm.data_bytes==4800u*(i ? 6:8) && w.pcm.data_off+w.pcm.data_bytes<=n);
  CHECK(ub_aud_cbr_probe(buf,n,n,&c)==(i ? UB_AUD_CBR_OK:UB_AUD_CBR_UNSUPPORTED));
  if (i) CHECK(c.count==20 && c.data_off==w.pcm.data_off);
  struct ub_wav_pcm pcm=w.pcm;
  w=(struct ub_wav_walk){.size=n};
  int rc;
  do {
   uint64_t pos=w.at;
   CHECK(pos<n);
   rc=ub_wav_step(&w,buf+pos,n-pos<64 ? n-pos:64);
   CHECK(w.at>pos || rc==UB_WAV_OK);
  } while (rc==UB_WAV_MORE);
  CHECK(rc==UB_WAV_OK && w.pcm.data_off==pcm.data_off && w.pcm.data_bytes==pcm.data_bytes);
 }
}
static void wav_any_pcm(void) {
 for (unsigned ch=1;ch<=8;ch++) for (unsigned bits=8;bits<=32;bits+=8) {
  unsigned n=wav(buf,ch,ch==1 ? 8000:192000,bits,0,0,1024,1024);
  CHECK(parse(n)==UB_WAV_OK && !w.pcm.floating && w.pcm.container_bits==bits && w.pcm.channels==ch);
 }
 for (unsigned bits=32;bits<=64;bits+=32) {
  unsigned n=wav(buf,1,44100,bits,0,0,1024,1024);
  le16(buf+32,3);
  CHECK(parse(n)==UB_WAV_OK && w.pcm.floating && w.pcm.valid_bits==bits && w.pcm.rate==44100);
 }
 unsigned n=wav(buf,2,48000,24,0,0,1440,1440);
 le16(buf+46,20);
 CHECK(parse(n)==UB_WAV_OK && w.pcm.valid_bits==20 && w.pcm.container_bits==24);
 CHECK(ub_aud_cbr_probe(buf,n,n,&c)==UB_AUD_CBR_UNSUPPORTED);
 le16(buf+32,3); CHECK(parse(n)==UB_WAV_UNSUPPORTED);
}
static void wav_junk(void) {
 for (unsigned wide=0;wide<=1;wide++) {
  unsigned n=wide ? w64(buf,2,48000,16,3,1920):wav(buf,2,48000,16,0,0,1920,1920);
  unsigned at=wide ? 72:24, skip=131072;
  memmove(buf+at+skip,buf+at,n-at);
  memset(buf+at,0x55,skip);
  n+=skip;
  if (wide) { le64(buf+16,n); le64(buf+56,24+5+skip); }
  else { le32(buf+4,n-8); le32(buf+16,3+skip); }
  w=(struct ub_wav_walk){.size=n};
  CHECK(ub_wav_step(&w,buf,65536)==UB_WAV_MORE && w.at==at+skip);
  CHECK(ub_wav_step(&w,buf+w.at,n-w.at)==UB_WAV_OK && w.pcm.data_off==n-1920 && w.pcm.data_bytes==1920);
  CHECK(ub_aud_cbr_probe(buf,n,n,&c)==UB_AUD_CBR_OK && c.count==2 && c.data_off==n-1920);
 }
 /* Only the data header lies past the first window. */
 unsigned n=wav(buf,2,48000,16,0,0,960,960);
 memmove(buf+48+70010,buf+48,n-48);
 memcpy(buf+48,"LIST",4); le32(buf+52,70001); n+=70010; le32(buf+4,n-8);
 w=(struct ub_wav_walk){.size=n};
 CHECK(ub_wav_step(&w,buf,65536)==UB_WAV_MORE && w.at==70058 && w.pcm.rate==48000);
 CHECK(ub_wav_step(&w,buf+w.at,8)==UB_WAV_OK && w.pcm.data_bytes==960);
}
static void wav_extensible(void) {
 unsigned n=wav(buf,6,48000,24,1,0x60f,4320,4320);
 le16(buf+50,20);
 CHECK(parse(n)==UB_WAV_OK && w.pcm.valid_bits==20 && w.pcm.mask==0x60f);
 CHECK(ub_aud_cbr_probe(buf,n,n,&c)==UB_AUD_CBR_UNSUPPORTED);
 le16(buf+50,7); CHECK(parse(n)==UB_WAV_UNSUPPORTED);
 le16(buf+50,25); CHECK(parse(n)==UB_WAV_UNSUPPORTED);
 le16(buf+50,24); le16(buf+48,23); CHECK(parse(n)==UB_WAV_UNSUPPORTED);
 le16(buf+48,21); CHECK(parse(n)==UB_WAV_UNSUPPORTED);
 le16(buf+48,22); buf[71]^=1; CHECK(parse(n)==UB_WAV_UNSUPPORTED);
 buf[71]^=1; le32(buf+52,3); CHECK(parse(n)==UB_WAV_UNSUPPORTED);
 n=wav(buf,2,96000,64,1,3,3840,3840); le16(buf+56,3);
 CHECK(parse(n)==UB_WAV_OK && w.pcm.floating && w.pcm.valid_bits==64);
}
static void wav_compat(void) {
 unsigned n=wav(buf,2,48000,16,0,0,1920,1920);
 for (unsigned i=0;i<2;++i) {
  le32(buf+40,i ? 176400:0);
  CHECK(parse(n)==UB_WAV_OK && w.pcm.rate==48000);
  CHECK(!ub_aud_cbr_probe(buf,n,n,&c) && c.au_bytes==960 && c.count==2);
 }
 le32(buf+40,192000);
 memmove(buf+50,buf+48,n-48); n+=2; le32(buf+4,n-8);
 le32(buf+28,18); le16(buf+48,22);
 CHECK(parse(n)==UB_WAV_OK && !ub_aud_cbr_probe(buf,n,n,&c) && c.data_off==58 && c.count==2);
 n=wav(buf,2,48000,16,0,0,1920,1920);
 memmove(buf+72,buf+48,n-48); memcpy(buf+48,buf+24,24); n+=24; le32(buf+4,n-8);
 CHECK(parse(n)==UB_WAV_OK && !ub_aud_cbr_probe(buf,n,n,&c) && c.data_off==80 && c.count==2);
 le32(buf+60,96000); le32(buf+64,384000);
 CHECK(parse(n)==UB_WAV_OK && w.pcm.rate==48000 && !ub_aud_cbr_probe(buf,n,n,&c) && c.count==2);
 le32(buf+52,n);
 CHECK(parse(n)!=UB_WAV_OK); /* even a skipped duplicate must fit */
}
static void wav_refusals(void) {
 unsigned n=wav(buf,2,48000,16,0,0,1920,1920);
 memcpy(buf+24,"data",4);
 CHECK(parse(n)==UB_WAV_UNKNOWN);
 n=wav(buf,2,48000,16,0,0,1920,1920);
 memmove(buf+50,buf+48,n-48); n+=2; le32(buf+4,n-8); le32(buf+28,17); le16(buf+48,0);
 CHECK(parse(n)==UB_WAV_UNSUPPORTED);
 n=wav(buf,2,7999,16,0,0,1920,1920);
 CHECK(parse(n)==UB_WAV_UNSUPPORTED);
 n=wav(buf,9,48000,16,0,0,1920,1920);
 CHECK(parse(n)==UB_WAV_UNSUPPORTED);
}
static void wav_bounds(void) {
 unsigned n=wav(buf,2,48000,16,0,0,1920,1920);
 unsigned off=n-1920;
 for (unsigned i=0;i<off+4;++i) CHECK(parse(i)!=UB_WAV_OK);
 for (unsigned i=4;i<1920;++i) {
  CHECK(parse(off+i)==UB_WAV_OK && w.pcm.data_bytes==(i&~3u));
  CHECK(ub_aud_wav_decoded(buf,off+i,off+i)==((i&~3u)!=960));
 }
 CHECK(!ub_aud_wav_decoded(buf,n,n));
 CHECK(parse(n)==UB_WAV_OK);
 le16(buf+44,8); CHECK(parse(n)==UB_WAV_UNSUPPORTED);
 le16(buf+44,4);
 le32(buf+40,192000); le16(buf+34,0); CHECK(parse(n)==UB_WAV_UNSUPPORTED);
 le16(buf+34,2); le32(buf+36,192001); CHECK(parse(n)==UB_WAV_UNSUPPORTED);
 n=w64(buf,2,48000,16,3,1920);
 CHECK(parse(n-1)==UB_WAV_OK && w.pcm.data_bytes==1916 && ub_aud_wav_decoded(buf,n-1,n-1));
 CHECK(parse(n-960)==UB_WAV_OK && !ub_aud_wav_decoded(buf,n-960,n-960));
 CHECK(parse(n-1917)==UB_WAV_SHORT);
 le64(buf+56,UINT64_MAX); CHECK(parse(n)==UB_WAV_UNKNOWN);
 le64(buf+56,23); CHECK(parse(n)==UB_WAV_UNKNOWN);
 n=wav(buf,2,48000,16,0,0,960,960);
 le32(buf+16,UINT32_MAX); CHECK(parse(n)==UB_WAV_UNKNOWN);
}
/* The native rule's answer on FFmpeg's own files (lpcm.c): 48 kHz float WAV and 44.1 kHz 16-bit WAV and 44.1 kHz float
 * W64 go to the decoder, 48 kHz 24-bit W64 stays native */
static void wav_decoded(void) {
 static const int want[4]={1,0,1,1};
 for (unsigned i=0;i<4;++i) {
  FILE *fp=fopen(files[i],"rb");
  CHECK(fp);
  size_t n=fread(buf,1,200000,fp);
  CHECK(n && feof(fp) && !fclose(fp));
  CHECK(ub_aud_wav_decoded(buf,n<65536?(uint32_t)n:65536u,n)==want[i]);
  CHECK(parse(n)==UB_WAV_OK && ub_aud_lpcm_native(&w.pcm)==!want[i]);
 }
 CHECK(!ub_aud_wav_decoded((const uint8_t *)"not a riff header at all",24,24));
 /* 192 kHz: the LPCM header allows mono to 5.1, the qualified tuples only stereo: 5.1 and mono go to the decoder */
 uint32_t n=wav(buf,2,192000,24,0,0,5760,5760);
 CHECK(!ub_aud_wav_decoded(buf,n,n));
 CHECK(ub_aud_wav_decoded(buf,20,n)); /* the rest of the header needs another read */
 n=wav(buf,6,192000,24,0,0,17280,17280);
 CHECK(ub_aud_wav_decoded(buf,n,n));
 n=wav(buf,1,192000,16,0,0,1920,1920);
 CHECK(ub_aud_wav_decoded(buf,n,n));
 /* more than two channels always do, native or not: how they go out depends on the TV */
 n=wav(buf,6,48000,24,0,0,4320,4320);
 CHECK(parse(n)==UB_WAV_OK && ub_aud_lpcm_native(&w.pcm) && ub_aud_wav_decoded(buf,n,n));
 /* A trailing chunk belongs to the file but not to the PCM extent. */
 for (unsigned ch=2;ch<=6;ch+=4) {
  uint64_t bytes=UINT64_C(4500000)*480*ch;
  n=rf64_head(buf,ch,bytes);
  if (ch==6) {   /* ds64 with room reserved for another entry */
   memmove(buf+60,buf+48,n-48); n+=12;
   le32(buf+16,40); memset(buf+48,0,12);
  }
  uint64_t size=n+bytes+4096;
  le64(buf+20,size-8);
  CHECK(ub_aud_wav_decoded(buf,n,size)==(ch>2));
  CHECK(!ub_aud_cbr_probe(buf,n,size,&c) && c.data_off==n && c.count==4500000);
  w=(struct ub_wav_walk){.size=size};
  CHECK(ub_wav_step(&w,buf,64)==UB_WAV_MORE && w.at==60);
  CHECK(ub_wav_step(&w,buf+w.at,n-w.at)==UB_WAV_OK && w.pcm.data_bytes==bytes);
  CHECK(!ub_aud_cbr_probe(buf,n,n+bytes-1,&c) && c.count==4499999);
  CHECK(ub_aud_wav_decoded(buf,n,n+bytes-1));
  le32(buf+44,2); CHECK(ub_aud_cbr_probe(buf,n,size,&c)); le32(buf+44,0);
  le32(buf+n-4,1920); CHECK(ub_aud_cbr_probe(buf,n,size,&c)); le32(buf+n-4,UINT32_MAX);
  le64(buf+28,0); CHECK(ub_aud_cbr_probe(buf,n,size,&c)); le64(buf+28,bytes);
  buf[12]='x'; CHECK(ub_aud_cbr_probe(buf,n,size,&c));
 }
}
int main(int argc, const char **argv) {
 if (argc!=5) return 2;
 files=argv+1;
 UB_CASE(0,wav_real); UB_CASE(0,wav_decoded); UB_CASE(0,wav_any_pcm); UB_CASE(0,wav_junk);
 UB_CASE(0,wav_compat); UB_CASE(0,wav_refusals); UB_CASE(0,wav_extensible); UB_CASE(0,wav_bounds);
 if (ub_case_finish() || failures) return 1;
 puts("wav_test passed");
 return 0;
}
