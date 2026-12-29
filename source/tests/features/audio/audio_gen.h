/* Audio stream writers for the format and packer tests (cbr_test.c, clip_test.c): frames written from the formats'
 * published layouts with the test's own CRC and parity code (ATSC A/52 and Annex E, ETSI TS 102 114 core and
 * extension substream, the TrueHD access unit and major sync, ADTS, RIFF/WAVE, Sony Wave64), never by the code under
 * test. Payload bytes are pseudo-random from gen_rng. Test code only. */
#ifndef UB_TEST_AUDIO_GEN_H
#define UB_TEST_AUDIO_GEN_H
#include <stdint.h>
#include <string.h>

static uint32_t gen_rng = 99;   /* reset by a test that needs fixed bytes */
static uint32_t gen_hdr_bits;   /* the bits of syncinfo and BSI the last E-AC-3 frame written has */
static uint8_t rnd8(void) { gen_rng ^= gen_rng << 13; gen_rng ^= gen_rng >> 17; gen_rng ^= gen_rng << 5; return (uint8_t)gen_rng; }
static void put_bits(uint8_t *p, uint32_t pos, uint32_t n, uint32_t v) {
 uint32_t i;
 for (i = 0; i < n; i++) {
  uint32_t b = pos + i, bit = v >> (n - 1u - i) & 1u;
  p[b >> 3] = (uint8_t)((p[b >> 3] & ~(0x80u >> (b & 7u))) | bit << (7u - (b & 7u)));
 }
}
static void fill(uint8_t *p, uint32_t n) { uint32_t i; for (i = 0; i < n; i++) p[i] = rnd8(); }

/* CRCs, most significant bit first, no final xor: the test's own */
static uint32_t crc_n(const uint8_t *p, uint32_t n, uint32_t poly, uint32_t width, uint32_t init) {
 uint32_t c = init, i, k, top = 1u << (width - 1u), mask = (1u << width) - 1u;
 for (i = 0; i < n; i++) { c ^= (uint32_t)p[i] << (width - 8u); for (k = 0; k < 8; k++) c = c & top ? ((c << 1) ^ poly) & mask : (c << 1) & mask; }
 return c;
}
static uint32_t crc16(const uint8_t *p, uint32_t n) { return crc_n(p, n, 0x8005, 16, 0); }
/* p[at], p[at + 1] such that crc16(p + from, to - from) == 0, solved over GF(2) (the CRC is linear in those bits) */
static void crc_solve(uint8_t *p, uint32_t from, uint32_t to, uint32_t at) {
 uint32_t base, col[16], row[16], i, r, x = 0;
 p[at] = p[at + 1] = 0;
 base = crc16(p + from, to - from);
 for (i = 0; i < 16; i++) { p[at] = (uint8_t)((1u << i) >> 8); p[at + 1] = (uint8_t)(1u << i); col[i] = crc16(p + from, to - from) ^ base; }
 for (r = 0; r < 16; r++) { row[r] = (base >> r & 1u) << 16; for (i = 0; i < 16; i++) row[r] |= (col[i] >> r & 1u) << i; }
 for (i = 0; i < 16; i++) {                 /* Gauss-Jordan on unknown i */
  uint32_t piv = 16, t;
  for (r = i; r < 16; r++) if (row[r] >> i & 1u) { piv = r; break; }
  if (piv == 16) continue;
  t = row[i]; row[i] = row[piv]; row[piv] = t;
  for (r = 0; r < 16; r++) if (r != i && (row[r] >> i & 1u)) row[r] ^= row[i];
 }
 for (i = 0; i < 16; i++) x |= (row[i] >> 16 & 1u) << i;
 p[at] = (uint8_t)(x >> 8); p[at + 1] = (uint8_t)x;
}
static void crc_end(uint8_t *p, uint32_t from, uint32_t to) {   /* the last two bytes of [from, to): residue 0 */
 uint32_t c = crc16(p + from, to - from - 2u);
 p[to - 2u] = (uint8_t)(c >> 8); p[to - 1u] = (uint8_t)c;
}
/* AC-3: crc1 (bytes 2-3) zeroes the first 5/8 of the frame after the sync word, crc2 (the last two) the whole */
static void ac3_crcs(uint8_t *p, uint32_t bytes) {
 uint32_t w = bytes >> 1, n58 = 2u * ((w >> 1) + (w >> 3));
 crc_solve(p, 2, n58, 2);
 crc_end(p, 2, bytes);
}

/* an AC-3 frame (A/52): 48 kHz unless fscod, frmsizecod, bsid 8, acmod, lfeon after the mix levels; valid CRCs */
static const uint32_t kbps[19] = { 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640 };
static uint32_t ac3(uint8_t *p, uint32_t code, uint32_t fscod, uint32_t acmod, uint32_t lfe) {
 uint32_t bytes = kbps[code >> 1] * 4u, pos = 51;
 fill(p, bytes);
 p[0] = 0x0b; p[1] = 0x77;
 p[4] = (uint8_t)(fscod << 6 | code);
 p[5] = 8u << 3;
 put_bits(p, 48, 3, acmod);
 if ((acmod & 1u) && acmod != 1u) pos += 2;
 if (acmod & 4u) pos += 2;
 if (acmod == 2u) pos += 2;
 put_bits(p, pos, 1, lfe);
 if (!fscod) ac3_crcs(p, bytes);
 return bytes;
}
/* an E-AC-3 frame: strmtyp, substreamid, frmsiz (words - 1), fscod 48 kHz, numblkscod, acmod, lfeon, bsid; a BSI of
 * dialnorm dn, no compression, a dependent frame's chanmap (chanmap < 0: chanmape 0), no mixing or informational
 * metadata, convsync, then addbsi with ec3_extension_type_a = joc (joc < 0: no addbsi); a valid CRC */
static uint32_t eac3x(uint8_t *p, uint32_t strmtyp, uint32_t sub, uint32_t words, uint32_t numblk, uint32_t acmod, uint32_t lfe,
                      uint32_t bsid, int32_t chanmap, int32_t joc, uint32_t dn) {
 uint32_t pos = 45, nblk = numblk == 3u ? 6u : numblk + 1u;
 fill(p, words * 2u);
 p[0] = 0x0b; p[1] = 0x77;
 put_bits(p, 16, 2, strmtyp); put_bits(p, 18, 3, sub); put_bits(p, 21, 11, words - 1u);
 put_bits(p, 32, 2, 0); put_bits(p, 34, 2, numblk); put_bits(p, 36, 3, acmod); put_bits(p, 39, 1, lfe);
 put_bits(p, 40, 5, bsid);
 put_bits(p, pos, 5, dn); pos += 5; put_bits(p, pos++, 1, 0);
 if (!acmod) { put_bits(p, pos, 5, dn); pos += 5; put_bits(p, pos++, 1, 0); }
 if (strmtyp == 1u) { put_bits(p, pos++, 1, chanmap >= 0); if (chanmap >= 0) { put_bits(p, pos, 16, (uint32_t)chanmap); pos += 16; } }
 put_bits(p, pos++, 1, 0); put_bits(p, pos++, 1, 0);           /* mixmdate, infomdate */
 if (strmtyp == 0u && nblk != 6u) put_bits(p, pos++, 1, 0);    /* convsync */
 put_bits(p, pos++, 1, joc >= 0);
 if (joc >= 0) { put_bits(p, pos, 6, 0); pos += 6; put_bits(p, pos, 8, (uint32_t)joc & 1u); pos += 8; }
 gen_hdr_bits = pos;
 crc_end(p, 2, words * 2u);
 return words * 2u;
}
static uint32_t eac3(uint8_t *p, uint32_t strmtyp, uint32_t sub, uint32_t words, uint32_t numblk, uint32_t acmod, uint32_t lfe) {
 return eac3x(p, strmtyp, sub, words, numblk, acmod, lfe, 16, strmtyp == 1u ? 0x0200 : -1, -1, 27);
}
/* a DTS core frame (big-endian 16-bit words) */
static uint32_t dts(uint8_t *p, uint32_t nblks, uint32_t fsize, uint32_t amode, uint32_t sfreq, uint32_t lff) {
 fill(p, fsize);
 p[0] = 0x7f; p[1] = 0xfe; p[2] = 0x80; p[3] = 0x01;
 put_bits(p, 32, 1, 1); put_bits(p, 33, 5, 31); put_bits(p, 38, 1, 0); put_bits(p, 39, 7, nblks - 1u);
 put_bits(p, 46, 14, fsize - 1u); put_bits(p, 60, 6, amode); put_bits(p, 66, 4, sfreq); put_bits(p, 70, 5, 24);
 put_bits(p, 85, 2, lff);
 return fsize;
}
/* A reference for the silence writer. Keep the packer's golden DTS fixture bytes unchanged. */
static uint32_t dtsb(uint8_t *p, uint32_t nblks, uint32_t fsize, uint32_t amode, uint32_t lff, uint32_t dynf, uint32_t aspf) {
 dts(p, nblks, fsize, amode, 13, lff);
 put_bits(p, 75, 10, 0);
 put_bits(p, 76, 1, dynf);
 put_bits(p, 84, 1, aspf);
 put_bits(p, 95, 3, 6);                                       /* 24-bit PCM */
 return fsize;
}
static void le16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void le32(uint8_t *p, uint32_t v) { le16(p, v); le16(p + 2, v >> 16); }
static void le64(uint8_t *p, uint64_t v) { le32(p, (uint32_t)v); le32(p + 4, (uint32_t)(v >> 32)); }
/* a WAV file: fmt (PCM, or EXTENSIBLE with mask when ext), a JUNK chunk of odd length, data; returns its size */
static uint32_t wav(uint8_t *p, uint32_t ch, uint32_t rate, uint32_t bits, int ext, uint32_t mask, uint32_t data, uint32_t data_field) {
 static const uint8_t guid[16] = { 1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71 };
 uint32_t at = 12, fl = ext ? 40u : 16u;
 memcpy(p, "RIFF", 4); memcpy(p + 8, "WAVE", 4);
 memcpy(p + at, "JUNK", 4); le32(p + at + 4, 3); at += 8 + 4;          /* odd: one pad byte */
 memcpy(p + at, "fmt ", 4); le32(p + at + 4, fl);
 le16(p + at + 8, ext ? 0xfffe : 1); le16(p + at + 10, ch); le32(p + at + 12, rate);
 le32(p + at + 16, rate * ch * (bits >> 3)); le16(p + at + 20, ch * (bits >> 3)); le16(p + at + 22, bits);
 if (ext) { le16(p + at + 24, 22); le16(p + at + 26, bits); le32(p + at + 28, mask); memcpy(p + at + 32, guid, 16); }
 at += 8 + fl;
 memcpy(p + at, "data", 4); le32(p + at + 4, data_field); at += 8;
 fill(p + at, data);
 le32(p + 4, at + data - 8);
 return at + data;
}
/* RF64 with a 28-byte ds64 and virtual PCM data. Return the data offset. */
static uint32_t rf64_head(uint8_t *p, unsigned ch, uint64_t bytes) {
 uint32_t n=36+wav(p+36,ch,48000,16,0,0,0,UINT32_MAX);
 memcpy(p,"RF64",4); le32(p+4,UINT32_MAX); memcpy(p+8,"WAVEds64",8); le32(p+16,28);
 le64(p+20,n-8+bytes); le64(p+28,bytes); le64(p+36,bytes/(2*ch)); le32(p+44,0);
 return n;
}
static const uint8_t w64_tail[12] = { 0xf3, 0xac, 0xd3, 0x11, 0x8c, 0xd1, 0x00, 0xc0, 0x4f, 0x8e, 0xdb, 0x8a };
static uint32_t w64_chunk(uint8_t *p, const char *id, uint64_t body) { memcpy(p, id, 4); memcpy(p + 4, w64_tail, 12); le64(p + 16, body + 24u); return 24; }
/* a Wave64 file: riff, wave, a 'junk' chunk of 5 bytes (padded to 8), fmt (EXTENSIBLE), data */
static uint32_t w64(uint8_t *p, uint32_t ch, uint32_t rate, uint32_t bits, uint32_t mask, uint32_t data) {
 static const uint8_t riff[16] = { 'r', 'i', 'f', 'f', 0x2e, 0x91, 0xcf, 0x11, 0xa5, 0xd6, 0x28, 0xdb, 0x04, 0xc1, 0, 0 };
 static const uint8_t guid[16] = { 1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71 };
 uint32_t at = 40;
 memcpy(p, riff, 16); memcpy(p + 24, "wave", 4); memcpy(p + 28, w64_tail, 12);
 at += w64_chunk(p + at, "junk", 5); at += 8;
 at += w64_chunk(p + at, "fmt ", 40);
 le16(p + at, 0xfffe); le16(p + at + 2, ch); le32(p + at + 4, rate); le32(p + at + 8, rate * ch * (bits >> 3));
 le16(p + at + 12, ch * (bits >> 3)); le16(p + at + 14, bits); le16(p + at + 16, 22); le16(p + at + 18, bits);
 le32(p + at + 20, mask); memcpy(p + at + 24, guid, 16); at += 40;
 at += w64_chunk(p + at, "data", data);
 fill(p + at, data);
 le64(p + 16, at + data);
 return at + data;
}
static uint32_t adts(uint8_t *p, uint32_t len, uint32_t profile, uint32_t sf, uint32_t ch, uint32_t blocks) {
 fill(p, len);
 p[0] = 0xff; p[1] = 0xf1;                                   /* MPEG-4, layer 0, no CRC */
 p[2] = (uint8_t)(profile << 6 | sf << 2 | ch >> 2);
 p[3] = (uint8_t)((ch & 3u) << 6 | len >> 11);
 p[4] = (uint8_t)(len >> 3); p[5] = (uint8_t)((len & 7u) << 5 | 0x1f); p[6] = (uint8_t)(0xfc | blocks);
 return len;
}

static uint32_t par8(const uint8_t *p, uint32_t n) { uint32_t x = 0, i; for (i = 0; i < n; i++) x ^= p[i]; return x; }
static void thd_fix_restart(uint8_t *sd, uint32_t channels) {
 uint32_t bits = 115u + 6u * channels, n = bits >> 3, i, c;
 uint8_t first = sd[0] & 63u;
 c = crc_n(&first, 1, 0x1d, 8, 0);
 c = crc_n(sd + 1, n - 2u, 0x1d, 8, c) ^ sd[n - 1u];
 for (i = n * 8u; i < bits; i++) {
  c <<= 1;
  if (c & 256u) c ^= 0x11du;
  c ^= sd[n] >> (7u - (i & 7u)) & 1u;
 }
 put_bits(sd, bits, 8, c);
}
static void thd_fix_body(uint8_t *sd, uint32_t n) {
 sd[n - 2u] = (uint8_t)(par8(sd, n - 2u) ^ 0xa9u);
 sd[n - 1u] = (uint8_t)(crc_n(sd, n - 3u, 0x63, 8, 0x3c) ^ sd[n - 3u]);
}
static void thd_fix_major(uint8_t *ms, uint32_t hs) {
 uint32_t x = crc_n(ms, hs - 4u, 0x2d, 16, 0);
 x = ((x >> 8 | x << 8) & 0xffffu) ^ (ms[hs - 4u] | (uint32_t)ms[hs - 3u] << 8);
 ms[hs - 2u] = (uint8_t)x; ms[hs - 1u] = (uint8_t)(x >> 8);
}
/* an AU: a major sync (major; ext words of extension) or none, nsub substreams of sublen bytes each with their parity
 * and CRC, an extra directory word on substream 0 when extra; meta: a presentation metadata byte (19) */
static uint32_t thd(uint8_t *p, int major, uint32_t nsub, uint32_t sublen, uint32_t ext, int extra, uint8_t meta) {
 uint32_t hs = major ? 28u + (ext ? 2u + 2u * ext : 0u) : 0u, dir = 2u * nsub + (extra ? 2u : 0u), len = 4u + hs + dir + nsub * sublen, k, j, x;
 uint8_t *ms = p + 4, *d = p + 4 + hs, *sd = d + dir;
 fill(p, len);
 if (major) {
  ms[0] = 0xf8; ms[1] = 0x72; ms[2] = 0x6f; ms[3] = 0xba; ms[4] = 0x00; ms[5] = 0x17; ms[6] = 0x80; ms[7] = 0x4f;
  ms[8] = 0xb7; ms[9] = 0x52; ms[16] = (uint8_t)(nsub << 4 | 3u); ms[19] = meta;
  ms[25] = (uint8_t)((ms[25] & 0xfe) | (ext ? 1u : 0u));
  if (ext) ms[26] = (uint8_t)(ext << 4 | (ms[26] & 0x0f));
  if (nsub <= 3) ms[16] &= 0xfcu;
  thd_fix_major(ms, hs);
 }
 for (k = 0, j = 0; k < nsub; k++) {
  uint32_t w = (uint32_t)(!major) << 14 | 1u << 13 | ((k + 1u) * sublen >> 1), e = k == 0 && extra;
  d[j] = (uint8_t)((w | e << 15) >> 8); d[j + 1] = (uint8_t)w; j += e ? 4u : 2u;
  if (major && k < 3u && sublen >= 24) {
   uint8_t *r = sd + k * sublen;
   uint32_t i, channels = k == 0 ? 2 : k == 1 ? 6 : 8;
   put_bits(r, 0, 16, k ? 0xf1eb : 0xf1ea);
   put_bits(r, 16, 16, 0x1234);
   put_bits(r, 32, 4, k == 0 ? 0 : k == 1 ? 2 : 6);
   put_bits(r, 36, 8, 17u * (channels - 1u));
   put_bits(r, 91, 8, 0x91u + k);
   for (i = 0; i < channels; i++) put_bits(r, 115u + 6u * i, 6, i);
   thd_fix_restart(r, channels);
  }
  thd_fix_body(sd + k * sublen, sublen);
 }
 p[0] = (uint8_t)((len >> 1) >> 8 & 0x0fu); p[1] = (uint8_t)(len >> 1);
 x = par8(p, 4) ^ par8(d, dir);
 p[0] |= (uint8_t)(((0xfu ^ x ^ (x >> 4)) & 0xfu) << 4);    /* the check nibble */
 return len;
}

/* Coreless 48 kHz frame. Independent checksums with a varying input
 * lead and wraparound in both timing words. */
static unsigned thd_frame(uint8_t *p,unsigned i,unsigned sub,unsigned bytes,unsigned lead) {
 int major=!(i&127);
 unsigned n=thd(p,major,sub,bytes,sub==4,0,i>>7);
 unsigned hs=major ? (sub==4 ? 32 : 28) : 0;
 uint8_t *dir=p+4+hs;
 put_bits(p,16,16,65496+i*40-lead);
 if (major) {
  if (sub==2) put_bits(p+4,32,32,0x0007800f);
  put_bits(p+4,112,16,0x8000|6000);
  thd_fix_major(p+4,hs);
  for (unsigned k=0;k<sub && k<3;k++) {
   uint8_t *sd=dir+2*sub+k*bytes;
   put_bits(sd,16,16,i*40);
   thd_fix_restart(sd,k==0 ? 2 : k==1 ? 6 : 8);
   thd_fix_body(sd,bytes);
  }
 }
 p[0]&=15;
 unsigned x=par8(p,4)^par8(dir,2*sub);
 p[0]|=(uint8_t)((15^x^(x>>4))<<4);
 return n;
}

/* an extension substream of one asset (static fields, one presentation), header type wide, a payload of body bytes;
 * returns its size (nuExtSSFsize) */
static uint32_t exss_header(uint8_t *x, uint32_t wide, uint32_t body, uint32_t nch, uint32_t spk, uint32_t mask,
                            uint32_t header_bytes) {
 uint32_t pos = 32, hs, n, desc, sb = wide ? 20u : 16u;
 memset(x, 0, header_bytes ? header_bytes : 512u);
 x[0] = 0x64; x[1] = 0x58; x[2] = 0x20; x[3] = 0x25;
 pos += 8 + 2;                                               /* user bits, index 0 */
 put_bits(x, pos++, 1, wide);
 pos += wide ? 12u : 8u;                                     /* header size: written below */
 pos += sb;                                                  /* substream size: written below */
 put_bits(x, pos++, 1, 1);                                   /* static fields */
 pos += 2 + 3 + 1;                                           /* reference clock, frame duration, no timecode */
 put_bits(x, pos, 3, 0); pos += 3; put_bits(x, pos, 3, 0); pos += 3;   /* one presentation, one asset */
 put_bits(x, pos++, 1, 1);                                   /* active substream mask (index 0) */
 put_bits(x, pos, 8, 1); pos += 8;                           /* active asset mask */
 put_bits(x, pos++, 1, 0);                                   /* no mixing metadata */
 put_bits(x, pos, sb, body - 1u); pos += sb;                 /* the asset's size */
 desc = pos;
 put_bits(x, pos, 9, 40); pos += 9; pos += 3;                /* descriptor size, index 0 */
 pos += 3;                                                   /* no type, language, text */
 put_bits(x, pos, 5, 23); pos += 5;                          /* 24 bit */
 put_bits(x, pos, 4, 12); pos += 4;                          /* 48 kHz max */
 put_bits(x, pos, 8, nch - 1u); pos += 8;
 put_bits(x, pos++, 1, 1);                                   /* one to one */
 if (nch > 2u) pos++;
 if (nch > 6u) pos++;
 put_bits(x, pos++, 1, 1); put_bits(x, pos, 2, 3); pos += 2; put_bits(x, pos, 16, spk); pos += 16;
 pos += 3;                                                   /* no remap sets */
 pos += 2;                                                   /* no DRC, no dialnorm */
 put_bits(x, pos, 2, 0); pos += 2; put_bits(x, pos, 12, mask); pos += 12;   /* coding mode 0, its components */
 if (mask & 0x200u) {
  put_bits(x, pos, sb, body - 1u); pos += sb;
  put_bits(x, pos++, 1, header_bytes != 0);
  if (header_bytes) {
   pos += 4;
   put_bits(x, pos, 5, 31); pos += 5 + 32 + sb;             /* delay and sync offset zero */
   put_bits(x, pos, 3, 5); pos += 3;                         /* hd_stream_id */
  }
 }
 if (header_bytes) put_bits(x, desc, 9, ((pos - desc + 7u) >> 3) - 1u);
 hs = header_bytes ? header_bytes : ((pos + 7u) >> 3) + 2u + 3u;
 n = hs + body;
 put_bits(x, 43, wide ? 12u : 8u, hs - 1u);
 put_bits(x, 43 + (wide ? 12u : 8u), sb, n - 1u);
 if (!header_bytes) fill(x + hs, body);                       /* opaque payload of the PES golden fixture */
 { uint32_t c = crc_n(x + 5, hs - 7u, 0x1021, 16, 0xffff); x[hs - 2u] = (uint8_t)(c >> 8); x[hs - 1u] = (uint8_t)c; }
 return n;
}

static uint32_t exss(uint8_t *x, uint32_t wide, uint32_t body, uint32_t nch, uint32_t spk, uint32_t mask) {
 return exss_header(x, wide, body, nch, spk, mask, 0);
}

static void xll_sum(uint8_t *p, uint32_t n) {
 uint32_t c = crc_n(p, n - 2u, 0x1021, 16, 0xffff);
 put_bits(p, 8u * (n - 2u), 16, c);
}

/* Variants 1 through 5 exercise 5.1, hierarchical downmix with scalable LSBs, three sets, DTS:X and four sets,
 * respectively. The fourth set repeats the third and exceeds the reader limit. The parser tests and independent
 * decoder share the same side information. Each segment sends new linear parameters per channel. */
static uint32_t xll_fixture(uint8_t *x, uint32_t wide, uint32_t variant, uint32_t hs) {
 static const uint32_t masks[] = { 0x3f, 0x60000, 0x180 };
 static const uint8_t adapt[3][6] = { { 2, 0, 3, 0, 1, 0 }, { 0, 4 }, { 0 } };
 uint32_t sets = variant == 1 ? 1 : variant == 3 ? 3 : variant == 5 ? 4 : 2, dm = variant == 2, dx = variant == 4;
 uint32_t log = dm ? 3 : dx ? 1 : 2, segs = 1u << log, pos = 0, at, i, j, k, row, ch, nav, end;
 uint8_t *p = x + hs;
 memset(x, 0, hs + 512u);
#define XPUT(n_, v_) do { put_bits(p, pos, (n_), (v_)); pos += (n_); } while (0)
 XPUT(32, 0x41a29547u); XPUT(4, 0); XPUT(8, 0); XPUT(5, 15); XPUT(16, 0);
 XPUT(4, sets - 1u); XPUT(4, log); XPUT(4, 9u - log); XPUT(5, 11);
 XPUT(2, dm ? 3 : dx ? 0 : 1); XPUT(1, dm); XPUT(5, 18);
 if (dm) XPUT(4, 0);
 at = ((pos + 7u) >> 3) + 2u;
 put_bits(p, 36, 8, at - 1u);
 for (k = 0; k < sets; k++) {
  uint32_t start = at, kk = k > 2u ? 2u : k;
  ch = k ? 2 : 6;
  pos = at * 8u + 10u;
  XPUT(4, ch - 1u); XPUT(ch, k ? 3 : 0); XPUT(5, 23); XPUT(5, 23); XPUT(4, 12); XPUT(4, 0);
  XPUT(1, !k); XPUT(1, dm);
  if (dm) { XPUT(1, 1); if (!k) XPUT(3, 2); }
  XPUT(1, 1);
  if (dm) for (row = 0; row < (k ? 6u : 2u); row++) {
   if (k) XPUT(9, 0x100u | (61u + row));
   for (i = 0; i < ch; i++) XPUT(9, 0x100u | (10u + row + i));
  }
  XPUT(1, 1); XPUT(19, masks[kk]); XPUT(1, k < 2u);
  if (k < 2u) {
   for (i = 0; i < ch; i++) XPUT(k ? 1u : 3u, i ^ 1u);
   for (i = 0; i < ch / 2u; i++) { XPUT(1, 1); XPUT(7, 10u * (i + 1u)); }
  }
  for (i = 0; i < ch; i++) XPUT(4, dx && !k ? 0 : adapt[kk][i]);
  for (i = 0; i < ch; i++) if ((dx && !k) || !adapt[kk][i]) XPUT(2, 2u - kk);
  if (!dx || k) for (i = 0; i < ch; i++) for (j = 0; j < adapt[kk][i]; j++) XPUT(8, 60u - 14u * j);
  if (dm) { pos += 12u + 4u * ch; for (i = 0; i < ch; i++) XPUT(4, 2); }
  at = ((pos + 7u) >> 3) + 2u;
  put_bits(p, start * 8u, 10, at - start - 1u);
  xll_sum(p + start, at - start);
 }
 nav = at;
 pos = nav * 8u;
 end = at = nav + ((segs * sets * 12u + 7u) >> 3) + 2u;
 for (j = 0; j < segs; j++) for (k = 0; k < sets; k++) {
  uint32_t band = ((1u + !!j + (k ? 2u : 6u) * (j ? 6u : 11u) + 7u) >> 3) + (dx ? 0u : 2u);
  XPUT(12, band - 1u);
  if (!dx) xll_sum(p + end, band);
  end += band;
 }
 xll_sum(p + nav, at - nav);
 end = (end + 3u) & ~3u;
 if (dx) { put_bits(p, end * 8u, 32, 0x02000850u); end += 16u; }
 put_bits(p, 49, 16, end - 1u);
 xll_sum(p + 4, 10);                                         /* 14-byte common header */
#undef XPUT
 return exss_header(x, wide, end, variant == 1 ? 6 : 8, variant == 1 ? 0x00f : 0x40f, 0x201, hs);
}

static int xg_level = -1;                                    /* the asset's own dialogue level; -1: it states none */
/* XLL frame with a narrow extension header. Synthetic remaps and variable band lengths,
 * with independent checksums on every protected header. */
static uint32_t xg_frame(uint8_t *au, unsigned extra) {
 static const uint8_t core[]={0x7f,0xfe,0x80,1,0xfc,0x3c,0x7d,0xb2,0x77,0,13,59,128};
 static const uint16_t masks[]={0x84b,0x200f,0x2f,0x4f,0x9f,0x11f};
 uint8_t *e=au+2012, *p=e+132;
 memset(au,0,2196+extra);
 memcpy(au,core,sizeof core);
 put_bits(e,0,32,0x64582025); put_bits(e,43,8,131);
 put_bits(e,51,16,183+extra); put_bits(e,67,23,0x600202); put_bits(e,90,16,51+extra);
 unsigned own=xg_level>=0 ? 5 : 0;                            /* the level shifts the asset's later fields */
 put_bits(e,106,9,own ? 115 : 114); put_bits(e,121,5,23); put_bits(e,126,4,12);
 put_bits(e,130,8,7); put_bits(e,138,6,47); put_bits(e,144,16,1039); put_bits(e,160,3,6);
 for (unsigned i=0;i<6;i++) put_bits(e,163+16*i,16,masks[i]);
 unsigned pos=259;
 for (unsigned i=0;i<6;i++) {
  put_bits(e,pos,5,7); pos+=5;
  for (unsigned j=0;j<8;j++) {
   unsigned two=i*8+j<10;
   put_bits(e,pos,8,two ? 3 : 1);
   pos+=13+5*two;
  }
 }
 if (own) { put_bits(e,pos+1,1,1); put_bits(e,pos+2,5,(uint32_t)xg_level); }
 put_bits(e,pos+2+own,14,0x201); put_bits(e,979+own,16,51+extra);
 put_bits(e,995+own,1,1); put_bits(e,1026,1,1);
 xll_sum(e+5,127);
 put_bits(p,0,32,0x41a29547); put_bits(p,36,8,11); put_bits(p,44,5,5);
 put_bits(p,49,6,51+extra); put_bits(p,55,12,0x118); put_bits(p,67,5,7);
 put_bits(p,75,5,18); xll_sum(p+4,8);
 for (unsigned k=0;k<2;k++) {
  uint8_t *q=p+(k ? 27 : 12);
  unsigned ch=k ? 2 : 6, at=14+ch;
  put_bits(q,0,10,k ? 10 : 14); put_bits(q,10,4,ch-1); put_bits(q,14,ch,k ? 3 : 0);
  put_bits(q,at,5,23); put_bits(q,at+5,5,23); put_bits(q,at+10,4,12);
  put_bits(q,at+18,4,k ? 3 : 11); put_bits(q,at+22,19,k ? 0x60000 : 63);
  xll_sum(q,k ? 11 : 15);
 }
 p[38]=(uint8_t)(1+extra); p[39]=1; xll_sum(p+38,6);
 p[44]=p[46+extra]=p[48+extra]=p[49+extra]=0x80;
 return 2196+extra;
}

/* Structural test data. Place the XLL common header, channel sets and
 * navigation table independently of production's size reader. */
static void xg_peak(uint8_t *au,unsigned len,unsigned width,unsigned bits,unsigned hs) {
 uint8_t temp[2196];
 xg_frame(temp,0);
 memcpy(au,temp,2144);
 uint8_t *e=au+2012, *p=au+2144;
 unsigned size=len-2144;
 put_bits(e,51,16,len-2013); put_bits(e,90,16,size-1); put_bits(e,979,16,size-1);
 xll_sum(e+5,127);
 memset(p,0,size);
 put_bits(p,0,32,0x41a29547); put_bits(p,36,8,hs-1); put_bits(p,44,5,width-1);
 put_bits(p,49,width,size-1); put_bits(p,49+width,12,0x118);
 put_bits(p,61+width,5,bits-1); put_bits(p,69+width,5,18);
 xll_sum(p+4,hs-4);
 memcpy(p+hs,temp+2144+12,26);
 unsigned nav=(bits*4+7)/8+2, data=size-hs-26-nav;
 uint8_t *q=p+hs+26;
 put_bits(q,0,bits,data-5); put_bits(q,bits,bits,1);
 xll_sum(q,nav);
}

/* One-set MA with a narrow 32-byte ExSS. Choose a stereo asset
 * with a 14-bit PCM set in 16-bit storage to test varying precision. */
static unsigned small_ma(uint8_t *au,unsigned ch,unsigned depth) {
 unsigned split=ch==1 ? 512 : ch==2 && depth==24 ? 1024 : 2012;
 unsigned mb=ch==1 ? 1 : ch==2 ? 3 : 6, rate=ch==6 ? 13 : 12;
 unsigned pos=ch==6 ? 171 : 165;
 uint8_t *e=au+split,*p=e+32,*q=p+12;
 memset(au,0,split+72);
 put_bits(au,0,32,0x7ffe8001); put_bits(au,32,16,0xfc3c);
 put_bits(au,48,32,ch==1 ? 0x1ff03540 : ch==6 ? 0x7db27700 : depth==16 ? 0x7db0b700 : 0x3ff0b5e0);
 put_bits(au,80,24,ch==6 ? 0x0d3b85 : depth==16 ? 0x093a00 : 0x093b80);
 put_bits(e,0,32,0x64582025); put_bits(e,43,8,31); put_bits(e,51,16,71);
 put_bits(e,67,23,0x600202); put_bits(e,90,16,39); put_bits(e,106,9,ch==6 ? 14 : 13);
 put_bits(e,121,5,depth-1); put_bits(e,126,4,rate); put_bits(e,130,8,ch-1);
 put_bits(e,138,pos-154,ch==1 ? 0x608 : ch==2 ? 0x610 : 0x14f09);
 put_bits(e,pos-16,16,ch==6 ? 0x4201 : 0x201); put_bits(e,pos,16,39);
 put_bits(e,pos+16,30,split==1024 || ch==6 ? 0x30000000 : 0x20000000);
 xll_sum(e+5,27);
 put_bits(p,0,32,0x41a29547); put_bits(p,36,8,11); put_bits(p,44,5,5); put_bits(p,49,6,39);
 put_bits(p,59,4,1); put_bits(p,63,4,rate-4); put_bits(p,67,5,7); put_bits(p,75,5,mb-1);
 xll_sum(p+4,8);
 put_bits(q,0,10,14); put_bits(q,10,4,ch-1);
 put_bits(q,14+ch,5,depth==16 ? 13 : 23); put_bits(q,19+ch,5,depth-1); put_bits(q,24+ch,4,rate);
 put_bits(q,32+ch,4,11); put_bits(q,36+ch,mb,ch==1 ? 1 : ch==2 ? 6 : 63);
 xll_sum(q,15);
 p[27]=7; xll_sum(p+27,4);
 return split+72;
}

#ifdef UB_AUDIO_FORMAT_SILENCE_H
static int ub_xg_check(const uint8_t *p,unsigned n) {
 struct ub_aud_struct key;
 struct ub_aud_xll x;
 return ub_xg_read(p,n,&key,&x);
}
static unsigned dd_header(const uint8_t *p,unsigned n,unsigned coding) {
 struct ub_aud_struct key;
 struct ub_dd dd;
 return !ub_dd_read(p,n,&key,&dd) && key.coding==coding ? dd.f[0].hdr_bits : 0;
}
static struct ub_aud_desc extension_ref(uint8_t *file,int hra) {
  struct ub_aud_desc d={.coding=hra ? 0x85 : 0x82,.gen=UB_AUD_GEN_DTS,.len=hra ? 54 : 13};
  xg_frame(file,0);
  memcpy(d.d,file,13);
  if (!hra) { d.d[10]=29; d.d[12]=64; }
  else {
   uint8_t *e=d.d+22;
   d.d[14]=32; d.d[16]=175; d.d[17]=2; d.d[21]=90;
   put_bits(e,0,32,0x64582025); put_bits(e,43,8,31); put_bits(e,240,16,0);
   put_bits(e,67,23,0x600202); put_bits(e,210,1,1); put_bits(e,106,9,12);
   put_bits(e,121,5,23); put_bits(e,126,4,12); put_bits(e,130,8,7);
   put_bits(e,138,21,0x174258); put_bits(e,159,16,0x61);
  }
  return d;
}
#endif
#endif
