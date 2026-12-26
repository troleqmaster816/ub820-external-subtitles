/* External audio in apl_bdv: the output facts (audio_sink.h). No '/' or '%' (payload code). */
#include "hosts/bdv/audio_sink.h"
#include "platform/log/log.h"

/* librpc, libhdmi and libeep exports (apl_bdv needs all three). Each thread has its own RPC session (librpc 0x28202fb0),
 * so the worker opens one beside stock's, as stock's own short query does (apl_bdv 0x5e7d4). */
uint32_t RPC_start(uint32_t id, uint32_t server, uint32_t *session);
void RPC_end(uint32_t session);
uint32_t RPC_set_APIcall_timeout(uint32_t unused, int ms);
uint32_t __HDMI_TxOpen(int *fd, const char *file, int line);
uint32_t __HDMI_TxClose(int fd, const char *file, int line);
uint32_t __HDMI_TxGetSinkAudioInfo(int fd, void *table, const char *file, int line);
uint32_t __HDMI_TxGetSinkStatus(int fd, void *status, const char *file, int line);
uint32_t EEP_read(void *buf, uint32_t len, uint32_t at);

#define SINK_WORDS 0x57u                 /* the table is 0x15c bytes (hdmi_tx 0x3e060) */
#define SINK_UNPLUGGED 0x8809u           /* no hot-plug on either port */
#define SINK_NO_EDID 0x8805u             /* no readable EDID on either port; stock takes it as no sink (mocserver 0x25c2c) */
#define SINK_WAIT_MS 2000                /* a call without a limit waits for ever (librpc 0x282028fc) */

/* hdmi_tx copies its table from memory. The first step that fails ends the query, and what was opened closes. */
void ub_aud_sink_ask(struct ub_aud_sink *s) {
 uint32_t table[SINK_WORDS] = {0}, session = 0, unread = 1;
 uint8_t status[8] = {0};                 /* bits 0 and 1 of its first two bytes: both ports carry a sink (mocserver 0x25c2c) */
 int fd = -1;
 uint32_t rc = RPC_start(0, 0, &session);
 if (!rc) {
  rc = RPC_set_APIcall_timeout(0, SINK_WAIT_MS);
  if (!rc) rc = __HDMI_TxOpen(&fd, "ub820", 0);
  if (!rc) {
   rc = __HDMI_TxGetSinkAudioInfo(fd, table, "ub820", 0);
   if (!rc) unread = __HDMI_TxGetSinkStatus(fd, status, "ub820", 0);
   (void)__HDMI_TxClose(fd, "ub820", 0);
  }
  RPC_end(session);
 }
 struct ub_aud_sink was = *s;
 if (!rc) *s = (struct ub_aud_sink){ table[0], table[0x39], table[0x4d], UB_SINK_VALID, unread ? s->ports : 1 + ((status[0] & status[1] & 3) == 3) };
 else if ((rc == SINK_UNPLUGGED || rc == SINK_NO_EDID) && s->state != UB_SINK_VALID) s->state = UB_SINK_NONE;
 if (was.state != s->state || was.word != s->word || was.ddp != s->ddp || was.truehd != s->truehd || was.ports != s->ports || (rc && s->state == UB_SINK_UNKNOWN))
  ub_log_line("bdv", "audio sink state=%u word=%08x ddp=%x truehd=%x ports=%u rc=%x", s->state, s->word, s->ddp, s->truehd, s->ports, rc);
}

/* 1 or 2 bytes of the player's Setup, as mocserver takes them at its start (0x2f9b0); Setup writes both. -1: unread. */
static int setting(uint32_t at, uint32_t bytes) {
 uint16_t v = 0;
 return EEP_read(&v, bytes, at) ? -1 : v;
}
/* Word bits (mocserver 0x23490, 0x215a0): 2 and 7 PCM 5.1 and 7.1, 8 AC-3, 17 TrueHD. Setup: "Dolby" on PCM, HDMI audio off
 * and analogue multi channel as below. With a sink on both ports stock sends only PCM unless 0x76e2 has bit 0x100
 * (0x25c2c). Anything unread: as the player does it. */
unsigned ub_aud_sink_form(const struct ub_aud_sink *s) {
 if (s->state != UB_SINK_VALID || s->word & (1u << 2 | 1u << 7) || !(s->word >> 8 & 1) || !s->ports) return 0;
 if (setting(0x7397, 1) || setting(0x70f0, 1)) return 0;
 int multi = setting(0x7111, 1), sub = s->ports == 2 ? setting(0x76e2, 2) : 0x100;
 if (multi < 0 || multi == 1 || sub < 0 || !(sub & 0x100)) return 0;
 return s->word >> 17 & 1 ? UB_FORM_STEREO : UB_FORM_STEREO|UB_FORM_TV;
}
int ub_aud_sink_takes(const struct ub_aud_sink *s, const struct ub_aud_stock *stock, unsigned coding, unsigned fs, const char **why) {
 /* secondary audio on: stock decodes the track itself and sends AC-3 5.1 or PCM */
 *why = "stock mixes";
 if (stock->mixes()) return 1;
 /* "Dolby" set to PCM: the player decodes DD+ and TrueHD for every output (attribute 0x25, mocserver 0xa6508, 0x50acc) */
 int v = setting(0x7397, 1);
 *why = v < 0 ? "setting unread" : "Setup decodes Dolby";
 if (v) return 1;
 /* analogue multi channel turns HDMI audio off and plays every channel of the original (attribute 0xf4) */
 v = setting(0x7111, 1);
 *why = v < 0 ? "setting unread" : "analogue multi channel";
 if (v < 0 || v == 1) return 1;
 /* HDMI audio off (attribute 0x3f): what is left are optical and two analogue channels */
 v = setting(0x70f0, 1);
 *why = v < 0 ? "setting unread" : "HDMI audio off";
 if (v) return v < 0;
 /* the format's bit and its sample rate, as mocserver decides it (0x23490, rate bits 0xdec70) */
 *why = "sink table";
 if (s->state == UB_SINK_VALID)
  return coding == 0x83 ? s->word >> 17 & 1 && s->truehd & (fs == 4 ? 0x10u : 4u) : s->word >> 15 & 1 && s->ddp & 4u;
 *why = s->state == UB_SINK_NONE ? "no sink" : "no answer";
 return s->state != UB_SINK_NONE;
}
