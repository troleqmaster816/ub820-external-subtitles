/* Stick names and their aliases on FAT: the exact names of a file n (any case), n.old, the two parking
 * families DFAT's replacing rename makes (stem(n).tpD, n.tpD), and every 8.3 short name that may stand for
 * one of them (a name without a valid long name). One copy for the store's tool (tools/ufs/ufs3.c: presence)
 * and the SFTP server (tools/sftp: names that must stay hidden or read-only). Pure, freestanding (no libc). */
#ifndef UB_UFS_NAMES_H
#define UB_UFS_NAMES_H
static inline unsigned ub_un_slen(const char *s) { unsigned n = 0; while (s[n]) n++; return n; }
static inline char ub_un_upper(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }
static inline int ub_un_same_name(const char *a, const char *b) { while (*a && ub_un_upper(*a) == ub_un_upper(*b)) { a++; b++; } return !*a && !*b; }
static inline const char *ub_un_extension(const char *s) { const char *dot = 0; for (; *s; s++) if (*s == '.') dot = s + 1; return dot ? dot : s; }
static inline int ub_un_same_ext(const char *a, const char *b) { for (int i = 0; i < 3; i++) { if (ub_un_upper(a[i]) != ub_un_upper(b[i])) return 0; if (!a[i]) return 1; } return 1; }
static inline int ub_un_is_tp(const char *e) { return ub_un_upper(e[0]) == 'T' && ub_un_upper(e[1]) == 'P' && e[2] >= '0' && e[2] <= '9' && !e[3]; }
static inline int ub_un_short_stem(const char *entry, const char *name, const char *end) {
 unsigned n = 0;
 while (name < end && n < 8) { char c = *name++; if (c == '.' || c == ' ') continue; if (ub_un_upper(entry[n]) != ub_un_upper(c)) return 0; n++; }
 return n && entry[n] == '.';
}
static inline int ub_un_hex_digit(char c) { c = ub_un_upper(c); return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'); }
static inline int ub_un_tail_alias(const char *entry, const char *name, const char *end) {
 char stem[16]; unsigned n = 0, t, k, j, p;
 for (const char *c = name; c < end && n < sizeof stem; c++) if (*c != '.' && *c != ' ') stem[n++] = ub_un_upper(*c);
 for (t = 0; entry[t] && entry[t] != '.' && entry[t] != '~'; t++) {}
 if (!t || entry[t] != '~' || entry[t + 1] < '1' || entry[t + 1] > '9') return 0;
 for (k = t + 1; entry[k] >= '0' && entry[k] <= '9'; k++) {}
 if ((entry[k] && entry[k] != '.') || k > 8) return 0;
 for (j = 0; j < t && j < n && ub_un_upper(entry[j]) == stem[j]; j++) {}
 if (j == t) return 1;
 if (!j || t > 6) return 0;
 for (p = j < 2 ? j : 2; p < t && ub_un_hex_digit(entry[p]); p++) {}
 return p == t && t - (j < 2 ? j : 2) <= 4;
}
static inline int ub_un_short_83(const char *entry) {
 unsigned stem = 0, ext = 0, dots = 0;
 for (; *entry; entry++) { if (*entry == '.') { if (++dots > 1) return 0; continue; } if (dots) ext++; else stem++; }
 return stem >= 1 && stem <= 8 && ext <= 3;
}
enum { UB_UN_TARGET = 1, UB_UN_PREVIOUS = 2, UB_UN_PARKED = 4 };
/* The exact names (any case): n (UB_UN_TARGET), n.old (UB_UN_PREVIOUS) and both parking families of DFAT's
 * replacing rename: stem(n).tpD, stem cut at n's last '.', and n.tpD (UB_UN_PARKED). */
static inline int ub_un_exact_names(const char *entry, const char *name) {
 const char *a = entry, *b = name, *dot = 0;
 if (ub_un_same_name(entry, name)) return UB_UN_TARGET;
 while (*b && ub_un_upper(*a) == ub_un_upper(*b)) { a++; b++; }
 if (!*b && ub_un_same_name(a, ".old")) return UB_UN_PREVIOUS;
 if (!*b && a[0] == '.' && ub_un_is_tp(a + 1)) return UB_UN_PARKED;                  /* n.tpD (also "foo.cfg.old" parked) */
 for (b = name; *b; b++) if (*b == '.') dot = b;
 if (dot) {
  unsigned k = (unsigned)(dot - name), j;
  for (j = 0; j < k && entry[j] && ub_un_upper(entry[j]) == ub_un_upper(name[j]); j++) {}
  if (j == k && entry[k] == '.' && ub_un_is_tp(entry + k + 1)) return UB_UN_PARKED;  /* stem(n).tpD */
 }
 return 0;
}
/* The bits a listed name may stand for: the exact names, and for a short name (an entry without a
 * valid long name) every 8.3 alias it may be of n, n.old or a parking name. */
static inline int ub_un_matching_names(const char *entry, const char *name) {
 const char *e, *dot = 0;
 int exact = ub_un_exact_names(entry, name);
 if (exact) return exact;
 for (e = name; *e; e++) if (*e == '.') dot = e;
 if (!ub_un_short_83(entry) || ub_un_upper(entry[0]) != ub_un_upper(name[0])) return 0;
 e = ub_un_extension(entry);
 const char *stem_end = dot ? dot : name + ub_un_slen(name);
 int base = ub_un_tail_alias(entry, name, stem_end) || ub_un_short_stem(entry, name, stem_end);
 int backup = ub_un_tail_alias(entry, name, name + ub_un_slen(name)) || ub_un_short_stem(entry, name, name + ub_un_slen(name));
 return (base && ub_un_same_ext(e, ub_un_extension(name)) ? UB_UN_TARGET : 0) | (backup && ub_un_same_ext(e, "OLD") ? UB_UN_PREVIOUS : 0) |
        (base && ub_un_is_tp(e) ? UB_UN_PARKED : 0) | (backup && ub_un_is_tp(e) ? UB_UN_PARKED : 0);
}
#endif
