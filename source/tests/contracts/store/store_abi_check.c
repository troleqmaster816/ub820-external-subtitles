/* The store contract's frozen headers (platform/store/{store.h,store_wire.h,ufs_abi.h}): layouts and golden bytes;
 * write_gate.h: the lists' rules, keyed on the generated storage_sets.h.
 * Run by tests/run_tests.py: host unit store_abi_check (sanitizers), static for ARM under qemu (job store_headers). */
#include "platform/store/store.h"
#include "platform/store/write_gate.h"
#include "platform/store/storage_sets.h"
#include "lib/subtext/include/ub_subtext_looks.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void record_golden(void) {
 /* token 0x11223344, n 2, op 1, P_REPLACE_INTENT before R1, rc -1, aux 0x00010000 */
 static const uint8_t want[16] = {0x44,0x33,0x22,0x11, 2,1,6,23, 0xff,0xff,0xff,0xff, 0,0,1,0};
 struct ub_ufs_record r = {0x11223344u, 2, 1, UB_UFS_P_REPLACE_INTENT, UB_UFS_C_RENAME_R1, -1, 0x10000u}, g;
 uint8_t b[17];
 b[0] = 0xAA;   /* decode from an odd address too */
 ub_ufs_record_put(b + 1, &r);
 CHECK(!memcmp(b + 1, want, 16));
 CHECK(ub_ufs_record_get(b + 1, 0x11223344u, &g) == 0 && !memcmp(&g, &r, sizeof r));
 CHECK(ub_ufs_record_get(b + 1, 0x11223345u, &g) == -1);         /* another run's token */
 b[1 + 6] = 0; CHECK(ub_ufs_record_get(b + 1, 0x11223344u, &g) == -1);   /* phase 0 */
 b[1 + 6] = 6; b[1 + 7] = UB_UFS_C_COUNT; CHECK(ub_ufs_record_get(b + 1, 0x11223344u, &g) == -1);
}

static void media_golden(void) {
 struct ub_ufs_media m = {3u, 0u, UB_UFS_ID_HOST | UB_UFS_ID_VOLUME, 7u, 2048u, 0x01020304u, 120176640ull,
                          UB_UFS_FS_FAT32, {0, 0, 0}, 0u}, g;
 uint8_t b[33], back[32];
 char hex[65];
 ub_ufs_media_put(b + 1, &m);
 ub_ufs_hex_put(hex, b + 1);
 hex[64] = 0;
 CHECK(!strcmp(hex, "03000003" "07000000" "00080000" "04030201" "00c0290700000000" "01000000" "00000000"));
 CHECK(ub_ufs_hex_get(back, hex) == 0 && !memcmp(back, b + 1, 32));
 ub_ufs_media_get(back, &g);
 CHECK(!memcmp(&g, &m, sizeof m));
 hex[5] = 'G'; CHECK(ub_ufs_hex_get(back, hex) == -1);
 CHECK(ub_ufs_media_readable(&m) && ub_ufs_media_verifiable(&m) && ub_ufs_media_same(&m, &m));
 g = m; g.host_no = 8;  CHECK(!ub_ufs_media_same(&m, &g));                   /* re-plugged, even the same stick */
 g = m; g.vbr_digest ^= 1; CHECK(!ub_ufs_media_same(&m, &g));               /* another volume */
 g = m; g.flags = UB_UFS_ID_HOST; g.vbr_digest = 0; g.vol_lba = 0; g.fs = UB_UFS_FS_NONE; /* no supported volume */
 CHECK(ub_ufs_media_readable(&g) && !ub_ufs_media_verifiable(&g));          /* readable, never verified */
 CHECK(UB_STORE_M_NONE == 0 && UB_STORE_M_AMBIGUOUS == 1 && UB_STORE_M_UNREADABLE == 2 &&
       UB_STORE_M_READABLE == 3 && UB_STORE_M_VERIFIED == 4);
 g = m; g.flags = UB_UFS_ID_VOLUME; g.host_no = 0; CHECK(ub_ufs_media_readable(&g)); /* host link unparsable: still readable */
 g = m; g.fs = UB_UFS_FS_NONE; CHECK(!ub_ufs_media_readable(&g));           /* flag and fs must agree */
 /* exFAT is value 2 (additive, the layout unchanged): verifiable, never the same identity as FAT32 */
 CHECK(UB_UFS_FS_NONE == 0 && UB_UFS_FS_FAT32 == 1 && UB_UFS_FS_EXFAT == 2);
 g = m; g.fs = UB_UFS_FS_EXFAT; CHECK(ub_ufs_media_verifiable(&g) && !ub_ufs_media_same(&m, &g));
 ub_ufs_media_put(b + 1, &g); ub_ufs_hex_put(hex, b + 1); hex[64] = 0;
 CHECK(!strcmp(hex, "03000003" "07000000" "00080000" "04030201" "00c0290700000000" "02000000" "00000000"));
 g = m; g.fs = 3; CHECK(ub_ufs_media_verifiable(&g));                        /* 3..255 reserved: carried, refused by the grammar */
 g = m; g.disk = 5; CHECK(!ub_ufs_media_readable(&g));
 g = m; g.reserved32 = 1; CHECK(!ub_ufs_media_readable(&g));
 g = m; g.reserved8[1] = 1; CHECK(!ub_ufs_media_readable(&g));
 CHECK(ub_ufs_op_writes(UB_UFS_OP_WRITE) && ub_ufs_op_writes(UB_UFS_OP_MKDIR) && !ub_ufs_op_writes(UB_UFS_OP_LOAD) &&
       !ub_ufs_op_writes(UB_UFS_OP_READ) && !ub_ufs_op_writes(UB_UFS_OP_PROBE));
}

static void commit_header(void) {
 struct ub_store_commit_hdr h = {{UB_STORE_D_SUBMEM, 41u}, {0x01020304u, 0x05060708u, 9u, 0u}, UB_STORE_NOW, 8u, 0u}, g;
 static const uint8_t want[32] = {2,0,0,0, 41,0,0,0, 4,3,2,1, 8,7,6,5, 9,0,0,0, 0,0,0,0, 1,0, 8,0, 0,0,0,0};
 uint8_t b[1 + 40];
 ub_store_commit_hdr_put(b + 1, &h);
 CHECK(!memcmp(b + 1, want, 32));
 CHECK(ub_store_commit_hdr_get(b + 1, 40, UB_STORE_D_SUBMEM, &g) == 0 && !memcmp(&g, &h, sizeof h));
 CHECK(ub_store_commit_hdr_get(b + 1, 39, UB_STORE_D_SUBMEM, &g) == UB_STORE_R_HEADER);   /* delta_len */
 CHECK(ub_store_commit_hdr_get(b + 1, 40, UB_STORE_D_ENCODINGS, &g) == UB_STORE_R_DOMAIN); /* wrong op */
 CHECK(ub_store_commit_hdr_get(b + 1, 31, UB_STORE_D_SUBMEM, &g) == UB_STORE_R_HEADER);
 b[1 + 16] = 0; CHECK(ub_store_commit_hdr_get(b + 1, 40, UB_STORE_D_SUBMEM, &g) == UB_STORE_R_MEDIA); /* half none */
 memset(b + 1 + 8, 0, 16); CHECK(ub_store_commit_hdr_get(b + 1, 40, UB_STORE_D_SUBMEM, &g) == 0);     /* none ok */
 b[1 + 4] = 0; CHECK(ub_store_commit_hdr_get(b + 1, 40, UB_STORE_D_SUBMEM, &g) == UB_STORE_R_SEQ);    /* seq 0 */
 b[1 + 4] = 41; b[1 + 24] = 2; CHECK(ub_store_commit_hdr_get(b + 1, 40, UB_STORE_D_SUBMEM, &g) == UB_STORE_R_HEADER);
 b[1 + 24] = 1; b[1 + 31] = 1; CHECK(ub_store_commit_hdr_get(b + 1, 40, UB_STORE_D_SUBMEM, &g) == UB_STORE_R_HEADER);
}

static void state_golden(void) {
 struct ub_store_state_hdr h = {0x0a0b0c0du, 0x01u, 3u, UB_STORE_M_VERIFIED, 1, UB_STORE_S_OVERDUE, 1, 77u, 1500u, 0u, UB_HOLD_IO, {.version=3,.flags=2,.fs=1,.disk_sectors=1000,.vbr_digest=3}}, gh;
 struct ub_store_state_dom gd[UB_STORE_D_MAX];
 struct ub_store_state_dom d = {UB_STORE_D_CONFIG, UB_STORE_F_DIRTY | UB_STORE_F_CURRENT, 0, 12u};
 static const uint8_t want[72] = {0x0d,0x0c,0x0b,0x0a, 1,0,0,0, 3,0,0,0, 4,1,3,1, 77,0,0,0, 0xdc,5,0,0, 0,0,0,0, 1,0,0,0,
                                  3,0,0,2, 0,0,0,0, 0,0,0,0, 3,0,0,0, 232,3,0,0, 0,0,0,0, 1,0,0,0, 0,0,0,0,
                                  1,3,0,0, 12,0,0,0};
 uint8_t b[72];
 ub_store_state_hdr_put(b, &h);
 ub_store_state_dom_put(b + 64, &d);
 CHECK(!memcmp(b, want, 72));
 CHECK(ub_store_state_get(b, 72, &gh, gd) == 0 && gh.job_id == 77u && gd[0].view_rev == 12u);
 CHECK(ub_store_state_get(b, 80, &gh, gd) == -1);                /* count says one entry */
 CHECK(gh.write_hold == UB_HOLD_IO && gh.volume.disk_sectors == 1000);
 b[28] = 3; CHECK(ub_store_state_get(b, 72, &gh, gd) == -1); b[28] = 0;
 b[44] = 0; CHECK(ub_store_state_get(b, 72, &gh, gd) == -1); b[44] = 3;
 b[12] = 3; CHECK(ub_store_state_get(b, 72, &gh, gd) == -1);
 b[12] = 5; CHECK(ub_store_state_get(b, 72, &gh, gd) == -1);     /* media state out of range */
 b[12] = 4; b[64] = 0; CHECK(ub_store_state_get(b, 72, &gh, gd) == -1);   /* domain id 0 */
 b[64] = 1; memset(b, 0, 8); CHECK(ub_store_state_get(b, 72, &gh, gd) == -1); /* boot id none */
}

/* write_gate.h: sets unique in each list, every one a set storage_sets.h
 * knows (never 0: no known set), every entry names its run, write => raw, and the counts match the
 * arrays the store's configuration is built from. */
struct gate_entry { uint32_t set; const char *run; };
#define GATE_ENTRY(set, run) {(uint32_t)(set), run},
#define KNOWN_SET(set, digest) (uint32_t)(set),
static int known_set(uint32_t set) {
 static const uint32_t known[] = { UB_STORAGE_SET_DIGESTS(KNOWN_SET) 0 };
 for (unsigned i = 0; known[i]; i++) if (known[i] == set) return 1;
 return 0;
}
static void write_gate(void) {
 static const struct gate_entry raw[] = { UB_STORE_RAW_SETS(GATE_ENTRY) {0, 0} };
 static const struct gate_entry wr[] = { UB_STORE_WRITE_SETS(GATE_ENTRY) {0, 0} };
 static const uint32_t raw_ids[] = { UB_STORE_RAW_SETS(UB_STORE_GATE_ID) 0 };
 static const uint32_t wr_ids[] = { UB_STORE_WRITE_SETS(UB_STORE_GATE_ID) 0 };
 unsigned nraw = (unsigned)(sizeof raw / sizeof raw[0]) - 1u, nwr = (unsigned)(sizeof wr / sizeof wr[0]) - 1u;
 CHECK(nraw == UB_STORE_RAW_SET_COUNT && sizeof raw_ids / sizeof raw_ids[0] == nraw + 1u);
 CHECK(nwr == UB_STORE_WRITE_SET_COUNT && sizeof wr_ids / sizeof wr_ids[0] == nwr + 1u);
 CHECK(!known_set(0) && known_set(1));                 /* 1.82 and 1.85: set 1 (storage_sets.h) */
 for (unsigned i = 0; i < nraw; i++) {
  CHECK(raw[i].run && raw[i].run[0] && raw_ids[i] == raw[i].set && known_set(raw[i].set));
  for (unsigned j = 0; j < i; j++) CHECK(raw[j].set != raw[i].set);
 }
 for (unsigned i = 0; i < nwr; i++) {
  unsigned in_raw = 0;
  CHECK(wr[i].run && wr[i].run[0] && wr_ids[i] == wr[i].set && known_set(wr[i].set));
  for (unsigned j = 0; j < i; j++) CHECK(wr[j].set != wr[i].set);
  for (unsigned j = 0; j < nraw; j++) in_raw |= raw[j].set == wr[i].set;
  CHECK(in_raw);
 }
}

static void get_answer(void) {
 struct ub_store_answer_hdr a = {{0x11u, 0x22u, 3u, 0u}, 9u, 4u, 0u}, g;
 struct ub_store_get_hdr q;
 static const uint8_t qwant[12] = {2,0,0,0, 4,0, 0,0, 'k','e','y','1'};
 uint8_t b[1 + 28];
 ub_store_answer_hdr_put(b + 1, &a);
 CHECK(ub_store_answer_hdr_get(b + 1, 28, &g) == 0 && g.view_rev == 9u && g.value_len == 4u && g.media.media_gen == 3u);
 CHECK(ub_store_answer_hdr_get(b + 1, 27, &g) == -1);
 b[1 + 20] = 0xff; b[1 + 21] = 0xff; CHECK(ub_store_answer_hdr_get(b + 1, 28, &g) == -1);   /* value_len over max */
 ub_store_answer_hdr_put(b + 1, &a);
 b[1 + 8] = 0; CHECK(ub_store_answer_hdr_get(b + 1, 28, &g) == -1);   /* half-none media ref */
 CHECK(ub_store_get_hdr_get(qwant, 12, &q) == 0 && q.domain == 2u && q.key_len == 4u);
 CHECK(ub_store_get_hdr_get(qwant, 11, &q) == -1);
}

/* The leaf name rule over a corpus of bytes (no charset assumed: invalid UTF-8 is a leaf, 0x1a is not) */
static void leaf_corpus(void) {
 char s[300];
 for (unsigned c = 0; c < 256; c++) {
  int want = c >= 0x20 && c != 0x7f && c != '/' && c != '\\';
  s[0] = (char)c;
  CHECK(ub_ufs_leaf_ok(s, 1) == (want && c != '.'));                    /* alone ("." refused) */
  s[0] = 'a'; s[1] = (char)c; s[2] = 'b';
  CHECK(ub_ufs_leaf_ok(s, 3) == want);                                   /* inside a name */
 }
 CHECK(ub_ufs_leaf_ok("..", 2) == 0 && ub_ufs_leaf_ok("...", 3) == 1 && ub_ufs_leaf_ok("._x.ttf", 7) == 1);
 CHECK(ub_ufs_leaf_ok("\xff\xfe\xc3.ttf", 7) == 1);                     /* not UTF-8: still a leaf */
 CHECK(ub_ufs_leaf_ok("Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 g.ttf", 16) == 1);
 CHECK(ub_ufs_leaf_ok("Za\x1a\x1a.ttf", 8) == 0);                       /* CP932's substitute */
 memset(s, 'x', sizeof s);
 CHECK(ub_ufs_leaf_ok(s, 254) == 1 && ub_ufs_leaf_ok(s, 255) == 0 && ub_ufs_leaf_ok(s, 256) == 0 && ub_ufs_leaf_ok(s, 0) == 0);
}
/* The stick-path rule per op (ufs_abi.h): user files only directly in a user folder, by the leaf rule;
 * a list only of a user folder; every other path strict. */
static void stick_paths(void) {
 char p[300];
 CHECK(ub_ufs_stick_path_ok(UB_UFS_OP_READ, "/mnt/usb/sub/fonts/Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 g\xc4\x99\xc5\x9bl\xc4\x85.ttf"));
 CHECK(ub_ufs_stick_path_ok(UB_UFS_OP_READ, "/mnt/usb/sub/fonts/Open Sans, Bold.otf"));
 CHECK(!ub_ufs_stick_path_ok(UB_UFS_OP_READ, "/mnt/usb/sub/Open Sans.otf"));        /* a free leaf elsewhere */
 CHECK(!ub_ufs_stick_path_ok(UB_UFS_OP_READ, "/mnt/usb/ub820/a b.cfg"));
 CHECK(!ub_ufs_stick_path_ok(UB_UFS_OP_READ, "/mnt/usb/sub/fonts/x y/z.ttf"));       /* a free leaf not below one */
 CHECK(!ub_ufs_stick_path_ok(UB_UFS_OP_READ, "/mnt/usb/sub/fonts/a\x1a.ttf"));
 CHECK(!ub_ufs_stick_path_ok(UB_UFS_OP_READ, "/mnt/usb/sub/fonts/"));
 CHECK(!ub_ufs_stick_path_ok(UB_UFS_OP_READ, "/mnt/usb/sub/fonts/.."));
 CHECK(!ub_ufs_stick_path_ok(UB_UFS_OP_LOAD, "/mnt/usb/sub/fonts/a b.ttf"));          /* load: strict only */
 CHECK(!ub_ufs_stick_path_ok(UB_UFS_OP_WRITE, "/mnt/usb/sub/fonts/a.ttf"));            /* never written */
 CHECK(!ub_ufs_stick_path_ok(UB_UFS_OP_MKDIR, "/mnt/usb/sub/fonts"));
 CHECK(ub_ufs_stick_path_ok(UB_UFS_OP_READ, "/mnt/usb/sub/ub820_menu.cfg") && ub_ufs_stick_path_ok(UB_UFS_OP_LOAD, "/mnt/usb/sub/ub820_menu.cfg"));
 CHECK(ub_ufs_stick_path_ok(UB_UFS_OP_WRITE, "/mnt/usb/sub/ub820_menu.cfg") && !ub_ufs_stick_path_ok(UB_UFS_OP_WRITE, "/mnt/usb/sub/menu.cfg"));
 CHECK(ub_ufs_stick_path_ok(UB_UFS_OP_READ, "/mnt/usb/sub/ub820_subtitle_123.srt") &&
       ub_ufs_stick_path_ok(UB_UFS_OP_WRITE, "/mnt/usb/sub/ub820_subtitle_123.srt"));
 CHECK(ub_ufs_stick_path_ok(UB_UFS_OP_LIST, "/mnt/usb/sub/fonts"));
 CHECK(!ub_ufs_stick_path_ok(UB_UFS_OP_LIST, "/mnt/usb/sub") && !ub_ufs_stick_path_ok(UB_UFS_OP_LIST, "/mnt/usb/sub/fonts/") &&
       !ub_ufs_stick_path_ok(UB_UFS_OP_LIST, "/mnt/usb/sub/Fonts") && !ub_ufs_stick_path_ok(UB_UFS_OP_LIST, "/mnt/usb/sub/fonts/x") &&
       !ub_ufs_stick_path_ok(UB_UFS_OP_LIST, "/mnt/usb/ub820") && !ub_ufs_stick_path_ok(UB_UFS_OP_PROBE, "/mnt/usb/sub/fonts"));
 /* the length bound: the whole path within UB_UFS_PATH_MAX - 4 (a leaf ReadDir may have cut never passes) */
 memset(p, 0, sizeof p);
 strcpy(p, "/mnt/usb/sub/fonts/");
 memset(p + 19, 'x', UB_UFS_PATH_MAX - 4 - 19);
 CHECK(ub_ufs_user_file(p) && ub_ufs_read_max(p) == UB_UFS_USER_FILE_MAX);
 p[UB_UFS_PATH_MAX - 4] = 'x';
 CHECK(!ub_ufs_user_file(p) && !ub_ufs_stick_path_ok(UB_UFS_OP_READ, p));
 CHECK(ub_ufs_read_max("/mnt/usb/sub/ub820_menu.cfg") == UB_UFS_FILE_MAX &&
       ub_ufs_read_max("/mnt/usb/sub/ub820_subtitle_123.srt") == UB_UFS_USER_FILE_MAX &&
       ub_ufs_read_max("/mnt/usb/sub/ub820_subtitle_x.srt") == UB_UFS_FILE_MAX &&
       ub_ufs_read_max("/mnt/usb/sub/fonts/a.ttf") == UB_UFS_USER_FILE_MAX);
 CHECK(ub_ufs_ram_path_ok(UB_UFS_RAM_PREFIX "uf.1.0") && !ub_ufs_ram_path_ok(UB_UFS_RAM_PREFIX "a b") && !ub_ufs_ram_path_ok("/tmp/x"));
 CHECK(ub_ufs_op_outputs(UB_UFS_OP_READ) && ub_ufs_op_outputs(UB_UFS_OP_LOAD) && ub_ufs_op_outputs(UB_UFS_OP_LIST) &&
       !ub_ufs_op_outputs(UB_UFS_OP_PROBE) && !ub_ufs_op_outputs(UB_UFS_OP_WRITE) && !ub_ufs_op_outputs(UB_UFS_OP_MKDIR));
 CHECK(!ub_ufs_op_writes(UB_UFS_OP_LIST));
}
/* No user folder is, or is below, an owned destination; the subtitle library's name for the
 * user's fonts folder is the store's user folder. */
static void user_dirs(void) {
 static const char *const dirs[] = {
#define D(d) d,
  UB_UFS_USER_DIRS(D)
#undef D
 };
 static const char *const leaves[] = {"", "/a.ttf", "/ub820_x.cfg", "/subtitle_style.cfg", "/ssh_hostkey", "/x/y"};
 unsigned fonts = 0;
 for (unsigned i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
  for (unsigned k = 0; k < sizeof leaves / sizeof leaves[0]; k++) {
   char p[300];
   snprintf(p, sizeof p, "/mnt/usb/%s%s", dirs[i], leaves[k]);
   CHECK(!ub_ufs_owned(p));
  }
  fonts += !strcmp(dirs[i], UB_ST_USER_FONT_DIR);
 }
 CHECK(fonts == 1);
}
/* The listing codec, golden bytes, round trip, every refusal */
static void listing_codec(void) {
 static uint8_t b[UB_UFS_LIST_HDR + 2 * UB_UFS_LIST_ENTRY + 1];
 uint8_t *l = b + 1;                                                   /* decoded from an odd address */
 struct ub_ufs_list_hdr h = {2u, 0u, 3u, 3u, 1u}, g;
 struct ub_ufs_list_entry e = {0x100000005ull, UB_UFS_LK_FILE, 4u, "a\xc5\xbc" "b"}, d = {0, UB_UFS_LK_DIR, 2u, "\x1a" "x"}, x;
 static const uint8_t hgold[16] = {'U','F','S','L', 1,0, 2,0, 3,0,0,0, 0,3, 1,0};
 const uint32_t n = UB_UFS_LIST_HDR + 2 * UB_UFS_LIST_ENTRY;
 memset(b, 0, sizeof b);
 ub_ufs_list_put_header(l, &h);
 ub_ufs_list_put_entry(l + UB_UFS_LIST_HDR, &e);
 ub_ufs_list_put_entry(l + UB_UFS_LIST_HDR + UB_UFS_LIST_ENTRY, &d);
 CHECK(!memcmp(l, hgold, 16));
 CHECK(l[16] == 5 && l[20] == 1 && l[24] == 1 && l[26] == 4 && l[28] == 'a' && l[29] == 0xc5 && l[32] == 0);
 CHECK(ub_ufs_list_get(l, n, &g) == 0 && g.count == 2 && g.seen == 3 && g.skipped == 3 && g.unusable == 1 && !g.truncated);
 ub_ufs_list_entry(l, 0, &x);
 CHECK(x.size == e.size && x.kind == UB_UFS_LK_FILE && x.name_len == 4 && !memcmp(x.name, e.name, 5));
 ub_ufs_list_entry(l, 1, &x);
 CHECK(x.kind == UB_UFS_LK_DIR && x.name_len == 2 && x.name[0] == 0x1a);
 CHECK(ub_ufs_list_get(l, n - 1, &g) == -1 && ub_ufs_list_get(l, n + 1, &g) == -1);   /* the length */
#define REFUSED(off, val) do { uint8_t keep = l[off]; l[off] = (uint8_t)(val); CHECK(ub_ufs_list_get(l, n, &g) == -1); l[off] = keep; } while (0)
 REFUSED(0, 'u');                                                       /* magic */
 REFUSED(4, 2);                                                         /* version */
 REFUSED(5, 1);
 REFUSED(8, 1);                                                         /* count > seen - unusable */
 REFUSED(12, 2);                                                        /* truncated not 0/1 */
 REFUSED(13, UB_UFS_LIST_SKIPS + 1);
 REFUSED(14, 4);                                                        /* unusable > seen */
 REFUSED(16 + 8, 4);                                                    /* kind 4 */
 REFUSED(16 + 272 + 8, 4);                                              /* kind 4 on a sizeless entry */
 REFUSED(16 + 8, 0);
 REFUSED(16 + 272 + 0, 1);                                              /* a size on a folder */
 REFUSED(16 + 9, 1);                                                    /* reserved */
 REFUSED(16 + 268, 1);
 REFUSED(16 + 271, 1);
 REFUSED(16 + 10, 3);                                                   /* name_len shorter than the name */
 REFUSED(16 + 10, 5);                                                   /* longer */
 REFUSED(16 + 10, 0);
 REFUSED(16 + 13, 0);                                                   /* a NUL inside */
 REFUSED(16 + 12 + 100, 'x');                                           /* padding not NUL */
 REFUSED(16 + 7, 0x80);                                                 /* size > 2^63 */
 REFUSED(16 + 11, 1);                                                   /* name_len 260 */
 l[8] = 4; CHECK(ub_ufs_list_get(l, n, &g) == -1); l[8] = 3;            /* seen 4: one usable left out, not said */
 l[8] = 4; l[12] = 1; CHECK(ub_ufs_list_get(l, n, &g) == 0 && g.truncated); l[8] = 3; l[12] = 0;
 l[8] = 2; l[14] = 0; l[12] = 1; CHECK(ub_ufs_list_get(l, n, &g) == -1); l[8] = 3; l[14] = 1; l[12] = 0;   /* truncated, nothing seen beyond */
 l[16 + 7] = 0x80; l[16] = 0; l[16 + 4] = 0; CHECK(ub_ufs_list_get(l, n, &g) == 0);   /* exactly 2^63 */
 CHECK(ub_ufs_list_get(l, n, &g) == 0);
 {                                                                      /* an empty listing, and the largest */
  static uint8_t big[UB_UFS_LIST_BYTES_MAX];
  struct ub_ufs_list_hdr z = {0u, 0u, 0u, 0u, 0u}, m = {(uint16_t)UB_UFS_LIST_MAX, 1u, 0u, 200u, 0u};
  struct ub_ufs_list_entry f = {7u, UB_UFS_LK_FILE, 1u, "f"};
  ub_ufs_list_put_header(big, &z);
  CHECK(ub_ufs_list_get(big, UB_UFS_LIST_HDR, &g) == 0 && g.count == 0);
  ub_ufs_list_put_header(big, &m);
  for (unsigned i = 0; i < UB_UFS_LIST_MAX; i++) ub_ufs_list_put_entry(big + UB_UFS_LIST_HDR + i * UB_UFS_LIST_ENTRY, &f);
  CHECK(ub_ufs_list_get(big, UB_UFS_LIST_BYTES_MAX, &g) == 0 && g.count == UB_UFS_LIST_MAX && g.truncated && g.seen == 200);
  CHECK(UB_UFS_LIST_BYTES_MAX == 34832u);
  big[6] = (uint8_t)(UB_UFS_LIST_MAX + 1); CHECK(ub_ufs_list_get(big, UB_UFS_LIST_BYTES_MAX, &g) == -1);
 }
#undef REFUSED
}

int main(void) {
 leaf_corpus();
 stick_paths();
 user_dirs();
 listing_codec();
 record_golden();
 media_golden();
 commit_header();
 state_golden();
 get_answer();
 write_gate();
 printf("store_abi_check %s (leaf rule over 0x00-0xff, stick paths per op, user folders not owned, listing codec; record 16 B, media 32 B, commit header 32 B, state %u..%u B, result %u B, store %u B;"
        " write gate: %u raw, %u write)\n",
        fails ? "FAILED" : "passed", (unsigned)UB_STORE_STATE_HDR, (unsigned)UB_STORE_STATE_MAX,
        (unsigned)sizeof(struct ub_store_result), (unsigned)sizeof(struct ub_store),
        UB_STORE_RAW_SET_COUNT, UB_STORE_WRITE_SET_COUNT);
 return fails != 0;
}
