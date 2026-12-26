/* The Dropbear Ed25519 host key file: its one codec, for every Helper server that runs Dropbear
 * ([ssh] checks the key it reads or dropbearkey made; [sftp] composes its key from a stored seed).
 * Each server owns its own key; this is only the format. Pure, no I/O. */
#ifndef UB_PLATFORM_SSH_HOSTKEY_H
#define UB_PLATFORM_SSH_HOSTKEY_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "platform/ssh/ed25519_pub.h"
#include "platform/os/sha256.h"

/* Dropbear's ed25519 private key file (buf_put_ed25519_priv_key): string
 * "ssh-ed25519", uint32 64, the 32-byte seed, the 32-byte public key. */
#define UB_HOSTKEY_BYTES 83
#define UB_HOSTKEY_FP 51 /* "SHA256:" + 43 base64 characters + NUL */

/* NULL when k[0..n) is a Dropbear ed25519 private key whose public half
 * belongs to its private half (pub receives it); otherwise why not. */
static inline const char *ub_hostkey_check(const unsigned char *k,size_t n,unsigned char pub[32]){
 static const unsigned char head[19]={0,0,0,11,'s','s','h','-','e','d','2','5','5','1','9',0,0,0,64};
 unsigned char derived[32];
 if(n!=UB_HOSTKEY_BYTES)return "wrong size";
 if(memcmp(k,head,sizeof head))return "not a Dropbear ed25519 key";
 ub_ed25519_public(k+19,derived);
 if(memcmp(derived,k+51,32))return "public half does not match the private key";
 memcpy(pub,k+51,32);
 return 0;
}
/* OpenSSH/Dropbear style: SHA256 of the public key blob, unpadded base64. */
static inline void ub_hostkey_fingerprint(const unsigned char pub[32],char out[UB_HOSTKEY_FP]){
 static const char b64[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
 unsigned char blob[51]={0,0,0,11,'s','s','h','-','e','d','2','5','5','1','9',0,0,0,32},digest[33];
 struct ub_sha256 s;char hex[65];unsigned i,o=7;
 memcpy(blob+19,pub,32);
 ub_sha256_init(&s);ub_sha256_feed(&s,blob,sizeof blob);ub_sha256_end(&s,hex);
 for(i=0;i<8;i++){
  digest[4*i]=(unsigned char)(s.h[i]>>24);digest[4*i+1]=(unsigned char)(s.h[i]>>16);
  digest[4*i+2]=(unsigned char)(s.h[i]>>8);digest[4*i+3]=(unsigned char)s.h[i];
 }
 digest[32]=0;
 memcpy(out,"SHA256:",7);
 /* 11 groups write out[7..50]; the 44th character stands for padding only
  * and is replaced by the terminator. */
 for(i=0;i<33;i+=3){
  unsigned v=(unsigned)digest[i]<<16|(unsigned)digest[i+1]<<8|digest[i+2];
  out[o++]=b64[v>>18&63];out[o++]=b64[v>>12&63];out[o++]=b64[v>>6&63];out[o++]=b64[v&63];
 }
 out[UB_HOSTKEY_FP-1]=0;
}
/* The 83-byte Dropbear key file of a 32-byte seed: the public half from the seed (ub_ed25519_public,
 * checked against RFC 8032 by the shared test), so ub_hostkey_check accepts what this makes. */
static inline void ub_hostkey_compose(const unsigned char seed[32], unsigned char out[UB_HOSTKEY_BYTES]) {
 static const unsigned char head[19] = {0,0,0,11,'s','s','h','-','e','d','2','5','5','1','9',0,0,0,64};
 memcpy(out, head, sizeof head);
 memcpy(out + 19, seed, 32);
 ub_ed25519_public(seed, out + 51);
}
#endif
