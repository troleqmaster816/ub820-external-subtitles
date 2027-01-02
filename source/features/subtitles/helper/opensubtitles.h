#ifndef UB_OPENSUBTITLES_H
#define UB_OPENSUBTITLES_H

#include <stddef.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define UB_OS_RESULTS_MAX 32u
#define UB_OS_TITLE_BYTES 128u
#define UB_OS_LANGUAGE_BYTES 16u
#define UB_OS_LANGUAGE_NAME_BYTES 48u
#define UB_OS_LANGUAGES_MAX 96u
#define UB_OS_LANGUAGES_BODY_MAX (64u * 1024u)
#define UB_OS_RELEASE_BYTES 112u
#define UB_OS_FILENAME_BYTES 96u
#define UB_OS_FILENAME_COMPONENT_BYTES 65u
#define UB_OS_SEARCH_BODY_MAX (256u * 1024u)
#define UB_OS_SUBTITLE_MAX (8u * 1024u * 1024u)

struct ub_os_result {
 uint32_t file_id;
 char language[UB_OS_LANGUAGE_BYTES];
 char release[UB_OS_RELEASE_BYTES];
 char file_name[UB_OS_FILENAME_BYTES];
};
struct ub_os_language {
 char code[UB_OS_LANGUAGE_BYTES];
 char name[UB_OS_LANGUAGE_NAME_BYTES];
};

static inline int ub_os_make_filename(char *out, size_t cap, const char *source, uint32_t file_id) {
 char stem[35];
 size_t len, used = 0;
 int n;
 if (!out || !cap || !source || !file_id) return -1;
 len = strnlen(source, UB_OS_TITLE_BYTES);
 if (len >= UB_OS_TITLE_BYTES) return -1;
 if (len >= 4 && source[len - 4] == '.' &&
     (source[len - 3] == 's' || source[len - 3] == 'S') &&
     (source[len - 2] == 'r' || source[len - 2] == 'R') &&
     (source[len - 1] == 't' || source[len - 1] == 'T')) len -= 4;
 else if (len >= 4 && source[len - 4] == '.' &&
          (source[len - 3] == 't' || source[len - 3] == 'T') &&
          (source[len - 2] == 'x' || source[len - 2] == 'X') &&
          (source[len - 1] == 't' || source[len - 1] == 'T')) {
  len -= 4;
 }
 for (size_t i = 0; i < len && used < sizeof stem - 1u; i++) {
  unsigned char c = (unsigned char)source[i];
  if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) c = '_';
  if (!used && c == '.') c = '_';
  stem[used++] = (char)c;
 }
 while (used && stem[used - 1u] == '.') stem[used - 1u] = '_';
 if (!used) {
  memcpy(stem, "subtitle", sizeof "subtitle" - 1u);
  used = sizeof "subtitle" - 1u;
 }
 stem[used] = 0;
 n = snprintf(out, cap, "ub820_subtitle_%u_%s.srt", (unsigned)file_id, stem);
 return n < 0 || (size_t)n >= cap ? -1 : 0;
}

/* Parse the bounded JSON returned by GET /subtitles. 0 on success. */
int ub_os_search_parse(const char *json, size_t json_len, struct ub_os_result *results,
                       unsigned results_cap, unsigned *count);
int ub_os_languages_parse(const char *json, size_t json_len, struct ub_os_language *languages,
                          unsigned languages_cap, unsigned *count);

/* Perform one OpenSubtitles API request. These functions are run by a worker process. */
int ub_os_search(const char *api_key, const char *title, const char *language, int out_fd,
                 char *err, size_t err_cap);
int ub_os_languages(const char *api_key, int out_fd, char *err, size_t err_cap);
int ub_os_download(const char *api_key, const char *username, const char *password,
                   uint32_t file_id, int out_fd, char *err, size_t err_cap);

#endif
