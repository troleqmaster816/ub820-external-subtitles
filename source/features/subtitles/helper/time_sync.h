#ifndef UB_OS_TIME_SYNC_H
#define UB_OS_TIME_SYNC_H

#include <stddef.h>
#include <stdint.h>
#include <time.h>

int ub_os_ntp_decode(const uint8_t *packet, size_t len, const uint8_t expected_origin[8],
                     struct timespec *server_time);
int ub_os_time_sync_if_needed(char *err, size_t err_cap);
int ub_os_time_sync_now(char *err, size_t err_cap);
int ub_os_tls_time_error(const char *err);

#endif
