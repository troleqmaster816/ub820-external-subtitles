#ifndef UB_OPENSUBTITLES_WORKER_H
#define UB_OPENSUBTITLES_WORKER_H

#include <stdint.h>

#define UB_OS_WORKER_MAGIC 0x3157534fu
#define UB_OS_WORKER_API_KEY_BYTES 257u
#define UB_OS_WORKER_CREDENTIAL_BYTES 257u

enum {
 UB_OS_WORKER_SEARCH = 1,
 UB_OS_WORKER_LANGUAGES,
 UB_OS_WORKER_DOWNLOAD
};

struct ub_os_worker_request {
 uint32_t magic;
 uint8_t operation;
 uint8_t reserved[3];
 uint32_t file_id;
 char api_key[UB_OS_WORKER_API_KEY_BYTES];
 char title[128];
 char language[16];
 char username[UB_OS_WORKER_CREDENTIAL_BYTES];
 char password[UB_OS_WORKER_CREDENTIAL_BYTES];
};
_Static_assert(sizeof(struct ub_os_worker_request)==928u,
               "OpenSubtitles worker request layout changed");

#endif
