/* SFTP version 3 (draft-ietf-secsh-filexfer-02) as tools/sftp/ub-sftp-ufs.c speaks it: one bounded cursor
 * for every field it reads, one builder for every packet it sends. Pure, no I/O; big-endian per the draft. */
#ifndef UB_SFTP_WIRE_H
#define UB_SFTP_WIRE_H
#include <stddef.h>
#include <stdint.h>

enum {
 SSH_FXP_INIT = 1, SSH_FXP_VERSION = 2, SSH_FXP_OPEN = 3, SSH_FXP_CLOSE = 4, SSH_FXP_READ = 5, SSH_FXP_WRITE = 6,
 SSH_FXP_LSTAT = 7, SSH_FXP_FSTAT = 8, SSH_FXP_SETSTAT = 9, SSH_FXP_FSETSTAT = 10, SSH_FXP_OPENDIR = 11,
 SSH_FXP_READDIR = 12, SSH_FXP_REMOVE = 13, SSH_FXP_MKDIR = 14, SSH_FXP_RMDIR = 15, SSH_FXP_REALPATH = 16,
 SSH_FXP_STAT = 17, SSH_FXP_RENAME = 18, SSH_FXP_READLINK = 19, SSH_FXP_SYMLINK = 20,
 SSH_FXP_STATUS = 101, SSH_FXP_HANDLE = 102, SSH_FXP_DATA = 103, SSH_FXP_NAME = 104, SSH_FXP_ATTRS = 105,
 SSH_FXP_EXTENDED = 200
};
enum {
 SSH_FX_OK = 0, SSH_FX_EOF = 1, SSH_FX_NO_SUCH_FILE = 2, SSH_FX_PERMISSION_DENIED = 3, SSH_FX_FAILURE = 4,
 SSH_FX_BAD_MESSAGE = 5, SSH_FX_NO_CONNECTION = 6, SSH_FX_CONNECTION_LOST = 7, SSH_FX_OP_UNSUPPORTED = 8
};
enum { SSH_FXF_READ = 1, SSH_FXF_WRITE = 2, SSH_FXF_APPEND = 4, SSH_FXF_CREAT = 8, SSH_FXF_TRUNC = 16, SSH_FXF_EXCL = 32 };
enum { SSH_FILEXFER_ATTR_SIZE = 1, SSH_FILEXFER_ATTR_UIDGID = 2, SSH_FILEXFER_ATTR_PERMISSIONS = 4,
       SSH_FILEXFER_ATTR_ACMODTIME = 8, SSH_FILEXFER_ATTR_EXTENDED = 0x80000000u };
#define UB_SW_PACKET_MAX 262144u   /* the largest packet taken (a WRITE of 256 KiB less its header) */
#define UB_SW_DATA_MAX 32768u      /* the most a READ answers with (a shorter answer is valid) */

/* ---- reading -------------------------------------------------------------------------------------------- */
struct ub_sw_cur { const uint8_t *p; uint32_t n, at; int bad; };
static inline void ub_sw_cur_init(struct ub_sw_cur *c, const uint8_t *p, uint32_t n) { c->p = p; c->n = n; c->at = 0; c->bad = 0; }
static inline int ub_sw_need(struct ub_sw_cur *c, uint32_t k) { if (c->bad || k > c->n - c->at) { c->bad = 1; return 0; } return 1; }
static inline uint8_t ub_sw_u8(struct ub_sw_cur *c) { return ub_sw_need(c, 1) ? c->p[c->at++] : 0; }
static inline uint32_t ub_sw_u32(struct ub_sw_cur *c) {
 uint32_t v;
 if (!ub_sw_need(c, 4)) return 0;
 v = (uint32_t)c->p[c->at] << 24 | (uint32_t)c->p[c->at + 1] << 16 | (uint32_t)c->p[c->at + 2] << 8 | c->p[c->at + 3];
 c->at += 4; return v;
}
static inline uint64_t ub_sw_u64(struct ub_sw_cur *c) { uint64_t h = ub_sw_u32(c); return h << 32 | ub_sw_u32(c); }
/* A string: its bytes (borrowed) and length; 0 and bad when it runs past the packet. */
static inline const uint8_t *ub_sw_str(struct ub_sw_cur *c, uint32_t *len) {
 uint32_t k = ub_sw_u32(c);
 const uint8_t *s;
 if (!ub_sw_need(c, k)) { *len = 0; return 0; }
 s = c->p + c->at; c->at += k; *len = k; return s;
}
/* Attributes: what the server uses (size when given; the flags); the rest skipped within bounds. */
struct ub_sw_attrs { uint32_t flags; uint64_t size; };
static inline void ub_sw_attrs(struct ub_sw_cur *c, struct ub_sw_attrs *a) {
 a->flags = ub_sw_u32(c); a->size = 0;
 if (a->flags & SSH_FILEXFER_ATTR_SIZE) a->size = ub_sw_u64(c);
 if (a->flags & SSH_FILEXFER_ATTR_UIDGID) { (void)ub_sw_u32(c); (void)ub_sw_u32(c); }
 if (a->flags & SSH_FILEXFER_ATTR_PERMISSIONS) (void)ub_sw_u32(c);
 if (a->flags & SSH_FILEXFER_ATTR_ACMODTIME) { (void)ub_sw_u32(c); (void)ub_sw_u32(c); }
 if (a->flags & SSH_FILEXFER_ATTR_EXTENDED) {
  uint32_t n = ub_sw_u32(c), l;
  for (uint32_t i = 0; i < n && !c->bad; i++) { (void)ub_sw_str(c, &l); (void)ub_sw_str(c, &l); }
 }
}

/* ---- writing -------------------------------------------------------------------------------------------- */
struct ub_sw_out { uint8_t *b; uint32_t cap, n; int bad; };
static inline void ub_sw_begin(struct ub_sw_out *o, uint8_t *b, uint32_t cap, uint8_t type) {
 o->b = b; o->cap = cap; o->n = 0; o->bad = cap < 5;
 if (!o->bad) { o->n = 4; o->b[o->n++] = type; }
}
static inline void ub_sw_put(struct ub_sw_out *o, const void *p, uint32_t k) {
 if (o->bad || k > o->cap - o->n) { o->bad = 1; return; }
 for (uint32_t i = 0; i < k; i++) o->b[o->n + i] = ((const uint8_t *)p)[i];
 o->n += k;
}
static inline void ub_sw_put_u32(struct ub_sw_out *o, uint32_t v) { uint8_t b[4] = {(uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v}; ub_sw_put(o, b, 4); }
static inline void ub_sw_put_u64(struct ub_sw_out *o, uint64_t v) { ub_sw_put_u32(o, (uint32_t)(v >> 32)); ub_sw_put_u32(o, (uint32_t)v); }
static inline void ub_sw_put_str(struct ub_sw_out *o, const void *s, uint32_t k) { ub_sw_put_u32(o, k); ub_sw_put(o, s, k); }
/* The packet's length prefix; 0 and the whole packet length, or -1 when it did not fit. */
static inline int ub_sw_end(struct ub_sw_out *o, uint32_t *len) {
 uint32_t body;
 if (o->bad) return -1;
 body = o->n - 4;
 o->b[0] = (uint8_t)(body >> 24); o->b[1] = (uint8_t)(body >> 16); o->b[2] = (uint8_t)(body >> 8); o->b[3] = (uint8_t)body;
 *len = o->n;
 return 0;
}
#endif
