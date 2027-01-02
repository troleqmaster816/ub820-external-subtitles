#define _GNU_SOURCE
#include "features/subtitles/helper/time_sync.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define NTP_PORT "123"
#define NTP_EPOCH_OFFSET 2208988800u
#define NTP_MIN_UNIX 1704067200u
#define NTP_MAX_UNIX 2085978496u
#define NTP_SAMPLES 3u
#define NTP_PACKET_BYTES 48u
#define NTP_AGREEMENT_NS 5000000000ull

static void set_error(char *err, size_t cap, const char *message) {
 if (err && cap) snprintf(err, cap, "%s", message);
}

static uint32_t get_be32(const uint8_t *p) {
 return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void put_be32(uint8_t *p, uint32_t value) {
 p[0] = (uint8_t)(value >> 24);
 p[1] = (uint8_t)(value >> 16);
 p[2] = (uint8_t)(value >> 8);
 p[3] = (uint8_t)value;
}

int ub_os_ntp_decode(const uint8_t *packet, size_t len, const uint8_t expected_origin[8],
                     struct timespec *server_time) {
 uint32_t ntp_sec, fraction;
 uint8_t version, mode, leap;
 if (!packet || len < NTP_PACKET_BYTES || !expected_origin || !server_time) return -1;
 leap = (uint8_t)(packet[0] >> 6);
 version = (uint8_t)((packet[0] >> 3) & 7u);
 mode = (uint8_t)(packet[0] & 7u);
 if (leap == 3u || (version != 3u && version != 4u) || mode != 4u ||
     !packet[1] || packet[1] > 15u || memcmp(packet + 24, expected_origin, 8)) return -1;
 ntp_sec = get_be32(packet + 40);
 fraction = get_be32(packet + 44);
 if (ntp_sec < NTP_EPOCH_OFFSET) return -1;
 ntp_sec -= NTP_EPOCH_OFFSET;
 if (ntp_sec < NTP_MIN_UNIX || ntp_sec >= NTP_MAX_UNIX) return -1;
 server_time->tv_sec = (time_t)ntp_sec;
 server_time->tv_nsec = (long)(((uint64_t)fraction * 1000000000ull) >> 32);
 return 0;
}

static int make_request(uint8_t packet[NTP_PACKET_BYTES]) {
 struct timespec now;
 uint64_t ntp_sec;
 if (clock_gettime(CLOCK_REALTIME, &now) || now.tv_sec < 0 || now.tv_nsec < 0 ||
     now.tv_nsec >= 1000000000L) return -1;
 memset(packet, 0, NTP_PACKET_BYTES);
 packet[0] = 0x23u;
 ntp_sec = (uint64_t)now.tv_sec + NTP_EPOCH_OFFSET;
 put_be32(packet + 40, (uint32_t)ntp_sec);
 put_be32(packet + 44, (uint32_t)(((uint64_t)now.tv_nsec << 32) / 1000000000ull));
 return 0;
}

static int query_host(const char *host, struct timespec *sample) {
 struct addrinfo hints, *addresses = 0, *address;
 struct timeval timeout = {1, 250000};
 uint8_t request[NTP_PACKET_BYTES], response[NTP_PACKET_BYTES];
 struct timespec start, finish;
 unsigned tried = 0;
 int rc = -1;
 memset(&hints, 0, sizeof hints);
 hints.ai_family = AF_UNSPEC;
 hints.ai_socktype = SOCK_DGRAM;
 hints.ai_protocol = IPPROTO_UDP;
 if (getaddrinfo(host, NTP_PORT, &hints, &addresses)) return -1;
 if (make_request(request)) goto done;
 for (address = addresses; address && tried < 2u; address = address->ai_next) {
  int fd;
  ssize_t received;
  tried++;
  fd = socket(address->ai_family, SOCK_DGRAM, IPPROTO_UDP);
  if (fd < 0) continue;
  if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) ||
      setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout) ||
      connect(fd, address->ai_addr, address->ai_addrlen) ||
      clock_gettime(CLOCK_MONOTONIC, &start) ||
      send(fd, request, sizeof request, 0) != (ssize_t)sizeof request) {
   close(fd);
   continue;
  }
  received = recv(fd, response, sizeof response, 0);
  if (received == (ssize_t)sizeof response && !clock_gettime(CLOCK_MONOTONIC, &finish) &&
      !ub_os_ntp_decode(response, (size_t)received, request + 40, sample)) {
   int64_t elapsed_sec = (int64_t)finish.tv_sec - (int64_t)start.tv_sec;
   int64_t elapsed_nsec = (int64_t)finish.tv_nsec - (int64_t)start.tv_nsec;
   int64_t elapsed_ns;
   if (elapsed_nsec < 0) { elapsed_sec--; elapsed_nsec += 1000000000ll; }
   elapsed_ns = elapsed_sec * 1000000000ll + elapsed_nsec;
   if (elapsed_ns >= 0 && elapsed_ns <= 2500000000ll) {
    uint64_t half_ns = (uint64_t)elapsed_ns / 2u;
    sample->tv_nsec += (long)half_ns;
    sample->tv_sec += sample->tv_nsec / 1000000000L;
    sample->tv_nsec %= 1000000000L;
    rc = 0;
   }
  }
  close(fd);
  if (!rc) break;
 }
done:
 freeaddrinfo(addresses);
 return rc;
}

static uint64_t to_ns(const struct timespec *t) {
 return (uint64_t)t->tv_sec * 1000000000ull + (uint64_t)t->tv_nsec;
}

int ub_os_time_sync_now(char *err, size_t err_cap) {
 static const char *const hosts[NTP_SAMPLES] = {
  "0.pool.ntp.org", "1.pool.ntp.org", "time.cloudflare.com"
 };
 struct timespec samples[NTP_SAMPLES];
 unsigned count = 0, best_a = 0, best_b = 0;
 uint64_t best_delta = UINT64_MAX;
 for (unsigned i = 0; i < NTP_SAMPLES; i++)
  if (!query_host(hosts[i], &samples[count])) count++;
 if (count < 2u) {
  set_error(err, err_cap, "NTP_TIME_SYNC_FAILED: the player could not reach enough time servers");
  return -1;
 }
 for (unsigned i = 0; i < count; i++)for (unsigned j = i + 1u; j < count; j++) {
  uint64_t a = to_ns(&samples[i]), b = to_ns(&samples[j]);
  uint64_t delta = a > b ? a - b : b - a;
  if (delta < best_delta) { best_delta = delta; best_a = i; best_b = j; }
 }
 if (best_delta > NTP_AGREEMENT_NS) {
  set_error(err, err_cap, "NTP_TIME_SYNC_FAILED: time servers did not agree");
  return -1;
 }
 {
  uint64_t a = to_ns(&samples[best_a]), b = to_ns(&samples[best_b]);
  uint64_t midpoint = a / 2u + b / 2u + (a % 2u + b % 2u) / 2u;
  struct timespec target = {(time_t)(midpoint / 1000000000ull),
                            (long)(midpoint % 1000000000ull)};
  if (clock_settime(CLOCK_REALTIME, &target)) {
   set_error(err, err_cap, "NTP_TIME_SYNC_FAILED: the player did not permit setting its clock");
   return -1;
  }
 }
 return 0;
}

int ub_os_time_sync_if_needed(char *err, size_t err_cap) {
 struct timespec now;
 if (!clock_gettime(CLOCK_REALTIME, &now) &&
     now.tv_sec >= (time_t)NTP_MIN_UNIX && now.tv_sec < (time_t)NTP_MAX_UNIX) return 0;
 return ub_os_time_sync_now(err, err_cap);
}

int ub_os_tls_time_error(const char *err) {
 return err && (strstr(err, "certificate is not yet valid") ||
                strstr(err, "certificate has expired"));
}
