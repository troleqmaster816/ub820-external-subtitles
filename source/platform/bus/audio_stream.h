/* Internal stop-and-wait media records on the authenticated engage handoff.
 * One reverse input call at a time while the forward call is suspended. */
#ifndef UB_AUDIO_STREAM_H
#define UB_AUDIO_STREAM_H
#include "platform/bus/sys.h"
#include "platform/bus/frame.h"

enum { AS_PROBE=10, AS_PCM=12, AS_CODED=14, AS_INPUT=16, AS_MAX=61592, AS_PART=61440 };
/* CODED: lo, hi, room, AU ticks, cold. Each part states offset, first PTS,
 * flags, packet count and byte count. The last part of a timed run ends
 * with a 16-bit length per packet. One second at 480 ticks plus seek slack. */
enum { AS_CODED_REQUEST=23, AS_CODED_HEADER=16, AS_PACKETS=192, AS_CHUNK=AS_PART-2*AS_PACKETS,
       AS_LAST=1, AS_EOF=2, AS_GAP=4, AS_TIMED=8 };
struct ub_stream {
 int fd;
 uint32_t seq, input;
 uint8_t bytes[AS_MAX];
};
static inline uint64_t as_u64(const uint8_t *p) {
 return ub_bus_get32(p) | (uint64_t)ub_bus_get32(p+4)<<32;
}
static inline void as_put(uint8_t *p,uint64_t x) {
 ub_bus_put32(p,x); ub_bus_put32(p+4,x>>32);
}
static inline int as_connect(uint64_t birth) {
 struct sockaddr_un a={.sun_family=AF_UNIX};
 struct ub_bus_peer peer;
 int fd=socket(AF_UNIX,SOCK_SEQPACKET|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
 if (fd<0) return -1;
 if (ub_bus_run_path(a.sun_path,UB_BUS_SVC_ENGAGE,".sock") || connect(fd,(struct sockaddr *)&a,sizeof a) ||
     !(ub_bus_peer_roles(fd,&peer)&UB_BUS_ROLE_BIT(UB_BUS_ROLE_ENGAGE)) || peer.birth!=birth) {
  close(fd); return -1;
 }
 return fd;
}
static inline unsigned as_ack(uint8_t *p) {
 struct ub_bus_hello_ack ack={ub_bus_build_id(),1,UB_BUS_SESSION_NEW,0,0};
 uint8_t body[16];
 ub_bus_hello_ack_put(body,&ack);
 return ub_bus_frame_put(p,UB_BUS_K_HELLO_ACK,UB_BUS_D_DONE,0,0,0,0,body,sizeof body);
}
static inline unsigned as_pack(struct ub_stream *s,unsigned kind,unsigned n) {
 struct ub_bus_hdr h={0x4e4c4255u,1,1,kind,0,0,n,kind>=AS_INPUT?s->input:s->seq,0,0};
 ub_bus_hdr_put(s->bytes,&h);
 return n+24;
}
static inline int as_match(struct ub_stream *s,unsigned len,unsigned kind) {
 struct ub_bus_hdr h;
 if (len<24 || len>AS_MAX) return 0;
 ub_bus_hdr_get(s->bytes,&h);
 return h.magic==0x4e4c4255u && h.major==1 && h.minor==1 && h.kind==kind && !h.disp && !h.op &&
        !h.result && !h.aux && h.body_len==len-24 && h.seq && h.seq==(kind>=AS_INPUT?s->input:s->seq);
}
/* With no control buffer the kernel disposes of passed fds. Reject the record too. */
static inline int as_receive(struct ub_stream *s) {
 struct iovec v={s->bytes,sizeof s->bytes};
 struct msghdr m={.msg_iov=&v,.msg_iovlen=1};
 ssize_t n;
 do n=ub_bus_recvmsg(s->fd,&m,0); while(n<0 && errno==EINTR);
 if (n<0 && (errno==EAGAIN || errno==EWOULDBLOCK)) return 0;
 if (n<0 || (m.msg_flags&(MSG_TRUNC|MSG_CTRUNC))) return -1;
 return n==0 ? -2 : (int)n; /* orderly EOF */
}
#endif
