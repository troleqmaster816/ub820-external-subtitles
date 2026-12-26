/* Stock libavd 1.82 and 1.85. Only ch0 PID enables from the BD
 * start, change, restart and STCSQ paths are candidates. Both the
 * 0x2918a20c and 0x29189cf0 tail calls preserve their caller's LR. */
#include <stdint.h>


enum { FILTER = 0x40022600u, CODEC = 0x40023110u, BIT18 = 0x40000u };
#define SUBSTREAM 0xe0000000u
#define PID_MASK 0x1fff0000u

int (*ub_original_audio_write)(uint32_t, uint32_t, uint32_t, uint32_t);

#ifndef UB_FILTER_READ
#define UB_FILTER_READ(addr) (*(volatile const uint32_t *)(uintptr_t)(addr))
#endif

static int enable_site(uintptr_t lr, uint32_t mask) {
 if (mask == 0x10)
  return lr == 0x29163ad3 || lr == 0x29146335 || lr == 0x2914ab8b || lr == 0x29166a43;
 return mask == (PID_MASK | 0x10) && (lr == 0x29166bd3 || lr == 0x2918abc9);
}

/* Bit zero of the port words routes the primary audio decoder.
 * A simultaneous or secondary route cannot identify the reserve. */
static int audio_port(void) {
 uint32_t main = UB_FILTER_READ(0x400220c8u) & 1u;
 uint32_t sub = UB_FILTER_READ(0x400236c8u) & 1u;
 if (main == sub || ((UB_FILTER_READ(0x400220ccu) | UB_FILTER_READ(0x400236ccu)) & 1u)) return -1;
 return (int)sub;
}

static int audio_enable(uintptr_t lr, uint32_t id, uint32_t reg, uint32_t mask, uint32_t value) {
 if (id != 1 || reg != FILTER || !(value & 0x10) || !enable_site(lr,mask))
  return ub_original_audio_write(id,reg,mask,value);

 uint32_t filter = UB_FILTER_READ(FILTER);
 uint32_t type = UB_FILTER_READ(CODEC);
 uint32_t codec = type & 63u;
 /* DD+ uses native priority and decoder policy on both ports. */
 if (codec == 21) return ub_original_audio_write(id,reg,mask,value);
 uint32_t pid = ((mask & PID_MASK) ? value : filter) & PID_MASK;
 int port = audio_port();
 int coded = codec == 18 || codec == 20;
 /* Stock libavd 1.82/1.85 0x2914193c..0x291420ac selects TrueHD
  * 110 or 101. Retain the field, clearing only inherited E-AC-3 bit 18. */
 int thd = (codec == 7 && filter >> 29 == 6) || (!codec && filter >> 29 == 5);
 int reserve = (coded || (thd && (type & BIT18))) && pid == 0x11000000u;
 int bd = coded && (UB_FILTER_READ(0x40022260u) & 0xf0f0fu) == 0x300u;
 if (port < 0 && (reserve || bd || (type & BIT18))) return -1;
 if (port < 0 || (port == 1 && !reserve)) return ub_original_audio_write(id,reg,mask,value);

 /* Only the BD TS parser uses 111 for these disc codecs. The other
  * disc fields, including AC-3 and LPCM, keep stock's selection. */
 uint32_t field = filter & SUBSTREAM;
 if (port == 1 && coded) field = 0;
 else if (bd) field = SUBSTREAM;

 /* A non-DD+ enable can inherit bit 18 when setup is skipped. */
 if ((filter & SUBSTREAM) != field || (type & BIT18)) {
  if (filter & 0x10) return -1;
  if ((filter & SUBSTREAM) != field &&
      (ub_original_audio_write(id,FILTER,SUBSTREAM,field) ||
       (UB_FILTER_READ(FILTER) & SUBSTREAM) != field)) return -1;
  if ((type & BIT18) && (ub_original_audio_write(id,CODEC,BIT18,0) ||
                         (UB_FILTER_READ(CODEC) & BIT18))) return -1;
 }
 /* Recheck the live route even for combined PID+enable writes. The
  * new PID in that case belongs to this call, not the old register. */
 uint32_t live = UB_FILTER_READ(FILTER);
 if (audio_port() != port || (UB_FILTER_READ(CODEC) & (BIT18 | 63u)) != codec ||
     (live & SUBSTREAM) != field || ((live ^ filter) & (PID_MASK | 0x10))) return -1;
 return ub_original_audio_write(id,reg,mask,value);
}

int ub_hook_audio_write(uint32_t id, uint32_t reg, uint32_t mask, uint32_t value) {
 return audio_enable((uintptr_t)__builtin_return_address(0),id,reg,mask,value);
}
