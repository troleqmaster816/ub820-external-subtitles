/* Helper checks the disc's movie playlist (.mpls) before adding two audio reserves.
 * The stock parser in 1.82 and 1.85 accepts the resulting playlist in emulation
 * (tests/features/audio/clip_stock_test.py).
 *
 * Every PlayItem's STN is padded to the largest disc count n_d with unselectable
 * entries for the first reserve. The two reserves at n_d + 1 and n_d + 2 each name an appended
 * SubPath of type 5 (ids m, m + 1, m = the disc's SubPath count) with one SubPlayItem per PlayItem on
 * that PlayItem's own time axis. Everything else is the disc's bytes: AppInfo, PlayItems, the disc's
 * entries and SubPaths, PlayListMarks and ExtensionData (whose addresses are relative to itself);
 * only lengths, counts and the two start addresses after the PlayList change. */
#ifndef UB_AUDIO_CLIP_MPLS_H
#define UB_AUDIO_CLIP_MPLS_H
#include <stdint.h>
#include "features/audio/clip/geometry.h"

#define UB_CLIP_PI_MAX 255u                /* a SubPath's SubPlayItem count is one byte */
#define UB_CLIP_SPI_POOL 510u              /* stock 0x100194: SubPlayItem records per playlist (pool 0x90cce0) */
#define UB_CLIP_AUDIO_MAX 32u              /* stock 0xf4f84: primary audio streams per STN */
#define UB_CLIP_MPLS_MAX 0x96000u          /* stock 0xdad30 reads at most 614,400 bytes of a playlist */
#define UB_CLIP_RESERVES 2u
#define UB_CLIP_PID 0x1100u                /* the reserve's elementary stream PID in its clip */
#define UB_CLIP_PMT_PID 0x0100u
#define UB_CLIP_PCR_PID 0x1001u
#define UB_CLIP_NAME_FIRST 90000u          /* clip names Helper allocates: 90000..99999 */
#define UB_CLIP_NAME_LAST 99999u
/* The reserves are declared TrueHD (stock reserves decoder 1 at load, 0x100c6c) as 2.0 at 48 kHz
 * (stock's auto-selection never prefers them over the disc's audio, 0x0aaf60), language "und". */
#define UB_CLIP_DECL_CODING 0x83u
#define UB_CLIP_DECL_PRESENTATION 3u
#define UB_CLIP_DECL_FS 1u
#define UB_CLIP_DECL_LANG "und"

/* Why a playlist is not served (the disc's audio then plays as stock). */
enum ub_clip_refusal {
 UB_CLIP_OK = 0,
 UB_CLIP_R_MALFORMED,    /* not a playlist this grammar reads completely and consistently */
 UB_CLIP_R_SUBPATH,      /* a disc SubPath of type 2, 4, 5, 6, 8 or 9 */
 UB_CLIP_R_EXT,          /* 3D/SS extension data */
 UB_CLIP_R_PI_AUDIO,     /* primary count changes within a seamless range */
 UB_CLIP_R_AUDIO_FULL,   /* n_d > 30: no room for the two reserves */
 UB_CLIP_R_PI_COUNT,     /* more than 255 PlayItems, or the SubPlayItem pool would overflow */
 UB_CLIP_R_PI_STILL,     /* a PlayItem with still_mode != 0 */
 UB_CLIP_R_PI_GEOM,      /* a PlayItem with IN >= OUT */
 UB_CLIP_R_SIZE,         /* the composed playlist would not fit stock's limits */
 /* No PlayItem lists a primary disc audio stream (n_d = 0). Only the reserves would be available.
  * Stock selection (0x0aaf60 -> 0x0a9e8c, 1.82 and 1.85) falls back to the first decodable stream.
  * With Helper, the first reserve can become current while unbound. Whether stock treats its declared
  * TrueHD 2.0 format as decodable is unknown. Ranking the reserves below disc streams only helps
  * when a disc stream exists. */
 UB_CLIP_R_NO_AUDIO,
 UB_CLIP_R_END           /* the first code after the playlist's own reasons (a caller numbers its own from here) */
};

struct ub_clip_pi {
 uint32_t in, out;
 uint32_t off;          /* the PlayItem's length field in the file */
 uint32_t stn;          /* its STN_table's length field */
 uint32_t ins;          /* the end of its last primary-audio entry: where the reserves go */
 uint16_t len, stn_len;
 uint8_t cc;            /* connection_condition */
 uint8_t still;         /* still_mode */
 uint8_t rate, n_audio;       /* primary audio entries */
};

struct ub_clip_mpls {
 uint8_t version[4];
 uint32_t size;
 uint32_t pl, pl_end;   /* the PlayList: its length field, the byte after it */
 uint32_t mark, ext;    /* start addresses from the header (ext 0: none) */
 uint32_t sp_end;       /* the end of the disc's last SubPath (== pl_end) */
 uint16_t n_pi, n_sp;
 uint32_t n_spi;        /* the disc's SubPlayItems, all SubPaths */
 uint16_t sp_types;     /* bit t: a disc SubPath of type t (t < 16) */
 uint8_t ext_refused;   /* an extension entry that makes the playlist 3D/SS */
 uint8_t n_max;         /* highest primary count, before the two fixed reserves */
 uint16_t n_fill;       /* missing rows across all parts, at most 255 * 254 */
 uint8_t rate; /* common primary STN code, zero for unknown or mixed */
 uint8_t counts_known, parsed; /* readable header and complete prefix, also on refusal */
 uint8_t too_many_pi;   /* n_pi > UB_CLIP_PI_MAX: pi[] holds none of them */
 struct ub_clip_pi pi[UB_CLIP_PI_MAX];
};

/* One SubPlayItem as the grammar reads and writes it. */
struct ub_clip_spi {
 uint8_t clip[5], codec[4];
 uint8_t cc, multi, stc;
 uint32_t in, out, sync_start;
 uint16_t sync_pi;
};
/* One SubPath (header only) as the grammar reads and writes it. */
struct ub_clip_sp { uint8_t type, repeat, n_spi; };
/* One STN entry (stream_entry + stream_attributes) of an audio stream. */
struct ub_clip_stn_audio {
 uint8_t type, sp, sub_clip;
 uint16_t pid;
 uint8_t coding, presentation, fs;
 uint8_t lang[3];
};

/* Parse the disc's playlist completely (every length, count and address checked against its
 * container). 0, or UB_CLIP_R_MALFORMED; a playlist with more than 255 PlayItems parses with
 * too_many_pi set and no PlayItem recorded. */
int ub_clip_mpls_parse(const uint8_t *b, uint32_t n, struct ub_clip_mpls *m);
/* Return UB_CLIP_OK or the first refusal. Check the PlayItem count and presence of disc audio
 * before checking SubPaths, extensions, stream counts, timing and size.
 * The process checks for enough unused clip names separately. */
int ub_clip_mpls_eligible(const struct ub_clip_mpls *m);
/* The composed playlist's size (it is eligible). */
uint32_t ub_clip_mpls_composed_size(const struct ub_clip_mpls *m);
/* The clip name of reserve r's SubPlayItem k in a load whose 2P names start at first: first + r*P + k. */
uint32_t ub_clip_name(uint32_t first, uint32_t n_pi, uint32_t r, uint32_t k);
/* Compose: src as parsed into m (eligible), the load's names from first (first + 2P - 1 <= 99999).
 * 0 and *out_n, or UB_CLIP_R_SIZE / UB_CLIP_R_MALFORMED. Writes nothing past cap. */
int ub_clip_mpls_compose(const uint8_t *src, const struct ub_clip_mpls *m, uint32_t first, uint8_t *dst,
                         uint32_t cap, uint32_t *out_n);
/* Clip k's geometry for every PlayItem: F_k and the unit base accumulate in PlayItem order (branching
 * playlists map by order, never by clip). 0, or -1 when a PlayItem has IN >= OUT. */
int ub_clip_mpls_geoms(const struct ub_clip_mpls *m, struct ub_clip_geom *g);

/* The grammar's records (one function per structure, reading or writing). */
struct ub_gr;
void ub_clip_gr_spi(struct ub_gr *g, struct ub_clip_spi *s);
void ub_clip_gr_sp_head(struct ub_gr *g, struct ub_clip_sp *s);
void ub_clip_gr_stn_audio(struct ub_gr *g, struct ub_clip_stn_audio *a);
#endif
