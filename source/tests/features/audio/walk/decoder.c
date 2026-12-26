/* The decoder child as it is, with the player's decoding cost added: WALK_DEC ms of CPU per second of sound. */
#define _GNU_SOURCE
#include <time.h>
#include <stdlib.h>
#include <libavcodec/avcodec.h>
static double owe;
static int cost = -1;
static int slow_receive(AVCodecContext *c, AVFrame *f) {
 int rc = avcodec_receive_frame(c, f);
 if (cost < 0) cost = getenv("WALK_DEC") ? atoi(getenv("WALK_DEC")) : 120;
 if (rc >= 0 && cost && f->sample_rate) {
  owe += 1e6 * cost * f->nb_samples / f->sample_rate;
  if (owe > 2e6) {
   struct timespec t = {(time_t)(owe / 1e9), (long)((long long)owe % 1000000000)};
   nanosleep(&t, 0);
   owe = 0;
  }
 }
 return rc;
}
#define avcodec_receive_frame slow_receive
#define ub_flac_start product_flac_start
#include "features/audio/decoder/decoder.c"
int walk_source(int fd) {
 struct decoder *d = calloc(1, sizeof *d);
 d->bus.fd = fd;
 int rc = serve(d);
 dispose(d);
 return rc ? 0 : 72;
}
