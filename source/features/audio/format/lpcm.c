/* The native LPCM rule (cbr.h): which WAV and Wave64 variants apl_bdv plays as BD LPCM. One copy: apl_bdv packs a
 * native plan by it, engage routes every variant it refuses to the decoder. Payload code: no '/' or '%'. */
#include "features/audio/format/cbr.h"
#include "features/audio/format/qual.h"
#include "features/audio/format/wav.h"
#include <string.h>

int ub_aud_lpcm_fmt(const struct ub_wav_pcm *f, struct ub_aud_cbr *c) {
 static const uint8_t o2[8] = { 0, 1 }, o6[8] = { 0, 1, 2, 4, 5, 3 }, o8[8] = { 0, 1, 2, 6, 4, 5, 7, 3 };
 uint32_t ch=f->channels, rate=f->rate, depth=f->container_bits, mask=f->mask, spa, code;
 uint32_t sb=depth>>3;
 if (f->floating || f->valid_bits!=depth || (depth!=16 && depth!=24)) return UB_AUD_CBR_UNSUPPORTED;
 if (ch==1 && (!mask || mask==4)) code=1;
 else if (ch == 2u && (!mask || mask == 0x3u)) { memcpy(c->order, o2, 8); code = 3; }
 else if (ch == 6u && (!mask || mask == 0x3fu || mask == 0x60fu)) { memcpy(c->order, o6, 8); code = 9; }
 else if (ch == 8u && (!mask || mask == 0x63fu)) { memcpy(c->order, o8, 8); code = 11; }
 else return UB_AUD_CBR_UNSUPPORTED;
 if (rate == 48000u) { spa = 240; c->fs = 1; }
 else if (rate == 96000u) { spa = 480; c->fs = 4; }
 else if (rate == 192000u && ch <= 6u) { spa = 960; c->fs = 5; }
 else return UB_AUD_CBR_UNSUPPORTED;
 c->kind = UB_AUD_F_LPCM;
 c->coding = 0x80;
 c->presentation = ch==1 ? 1 : ch==2 ? 3 : 6;
 c->channels = (uint8_t)ch;
 c->sample_bytes = (uint8_t)sb;
 c->au_bytes = spa * ch * sb;                   /* 5 ms per AU */
 c->au_ticks = 450;
 uint32_t wire=ch==1 ? 2*c->au_bytes : c->au_bytes;
 c->st = (struct ub_clip_stream){ .stream_type = 0x80, .sid = 0xbd, .priv_len = 4,
                                  .priv = { (uint8_t)(wire >> 8), (uint8_t)wire, (uint8_t)(code << 4 | c->fs),
                                            (uint8_t)((sb == 2u ? 1u : 3u) << 6) } };
 return UB_AUD_CBR_OK;
}

int ub_aud_lpcm_native(const struct ub_wav_pcm *f) {
 struct ub_aud_cbr c;
 struct ub_aud_tuple t;
 memset(&c, 0, sizeof c);
 if (ub_aud_lpcm_fmt(f, &c)) return 0;
 if (f->cut) {
  uint32_t tail;
  ub_clip_div(f->data_bytes,c.au_bytes,&tail);
  if (tail) return 0;   /* the decoder pads a partial 5 ms unit */
 }
 /* the admission's second half (qual.h): a native LPCM tuple also needs its qualified entry */
 ub_aud_tuple_make(&t, c.coding, &c.st, c.fs, c.presentation, (uint8_t)(c.sample_bytes << 3), &c.structure);
 return ub_aud_qual_find(&t, NULL) != NULL;
}

int ub_aud_wav_decoded(const uint8_t *head, uint32_t n, uint64_t size) {
 struct ub_wav_walk w = {.size = size};
 enum ub_wav_result status = ub_wav_step(&w, head, n);
 return status == UB_WAV_MORE || (status == UB_WAV_OK && (w.pcm.channels > 2 || !ub_aud_lpcm_native(&w.pcm)));
}
