/* The stock side of the stock oracle (exfat_stock_oracle.py): drives the player's own libufs.so (a firmware
 * extract) under qemu-arm against a disk image standing in for /dev/dtvrec/rtsc/uma. No Helper code runs.
 * Steps, in argv order, each printing one line "<step> ... rc=<hex>" (or its fields):
 *   seed <n>         the byte pattern of later writes and reads: byte k is (k * 7 + n) & 0xff (default 3)
 *   mkdir <dir>      UFS_MkDir
 *   write <name> <n> UFS_Open (create, truncate), UFS_Write of n pattern bytes, UFS_Close
 *   read <name>      UFS_Stat, then the whole file through UFS_Open/UFS_Read/UFS_Close; pattern mismatches
 *   rename <a> <b>   UFS_Rename (also over an existing <b>)
 *   unlink <name>    UFS_Unlink
 *   list <dir>       UFS_OpenDir/ReadDir/CloseDir ("" = the root): each name as hex with its length
 * The mount is the player's: UFS_Init, then UFS_Mount as devc_usb calls CUFS_Mount (type 0x1000001, sixth
 * argument 7: devc_usb 0x1247e, 1.82 = 1.85, confirmed), then UFS_GetMediaInfo. Nothing is unmounted: the
 * image is what a pull right after the last step would leave. Built by exfat_stock_oracle.py with the
 * extract's libc 2.20. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern int UFS_Init(void);
extern int UFS_Mount(const char *dev, const char *mnt, uint32_t type, uint32_t flags, uint32_t p5, int p6);
extern int UFS_Open(const char *path, uint32_t flags, uint32_t mode, uint32_t *h);
extern int UFS_Read(uint32_t h, void *buf, uint64_t n, uint64_t *done);
extern int UFS_Write(uint32_t h, const void *buf, uint64_t n, uint64_t *done);
extern int UFS_Close(uint32_t h);
extern int UFS_Stat(const char *path, void *st);
extern int UFS_Rename(const char *a, const char *b);
extern int UFS_Unlink(const char *path);
extern int UFS_GetMediaInfo(const char *path, void *out);
extern int UFS_MkDir(const char *path, uint32_t mode);
extern int UFS_OpenDir(const char *path, uint32_t *h);
extern int UFS_ReadDir(uint32_t h, void *entry, void **result);
extern int UFS_CloseDir(uint32_t h);
static uint8_t buf[2u << 20];
int main(int argc, char **argv) {
 char path[300], to[300];
 unsigned seed = 3;
 int rc = UFS_Init();
 printf("init rc=%x\n", (unsigned)rc);
 if (rc) return 1;
 rc = UFS_Mount("/dev/dtvrec/rtsc/uma", "/mnt/usb", 0x1000001u, 0, 0, 7);
 printf("mount rc=%x\n", (unsigned)rc);
 if (rc) return 1;
 { static uint8_t mi[1024]; printf("mediainfo rc=%x\n", (unsigned)UFS_GetMediaInfo("/mnt/usb", mi)); }
 for (int i = 1; i < argc; i++) {
  if (!strcmp(argv[i], "seed") && i + 1 < argc) {
   seed = (unsigned)strtoul(argv[++i], 0, 0);
  } else if (!strcmp(argv[i], "mkdir") && i + 1 < argc) {
   snprintf(path, sizeof path, "/mnt/usb/%s", argv[++i]);
   printf("mkdir %s rc=%x\n", path, (unsigned)UFS_MkDir(path, 0700));
  } else if (!strcmp(argv[i], "write") && i + 2 < argc) {
   uint32_t h = 0;
   uint64_t done = 0, n = strtoull(argv[i + 2], 0, 0);
   int o, w, c;
   snprintf(path, sizeof path, "/mnt/usb/%s", argv[i + 1]);
   if (n > sizeof buf) n = sizeof buf;
   for (uint64_t k = 0; k < n; k++) buf[k] = (uint8_t)(k * 7u + seed);
   o = UFS_Open(path, 0x241 /* O_WRONLY|O_CREAT|O_TRUNC */, 0666, &h);
   w = o ? -1 : UFS_Write(h, buf, n, &done);
   c = o ? -1 : UFS_Close(h);
   printf("write %s open=%x write=%x done=%llu close=%x\n", path, (unsigned)o, (unsigned)w, (unsigned long long)done, (unsigned)c);
   i += 2;
  } else if (!strcmp(argv[i], "read") && i + 1 < argc) {
   uint32_t h = 0;
   uint64_t done = 0, size;
   static uint8_t st[104];
   unsigned bad = 0;
   int s, o, r, c;
   snprintf(path, sizeof path, "/mnt/usb/%s", argv[++i]);
   s = UFS_Stat(path, st);
   memcpy(&size, st + 0x30, 8);
   o = UFS_Open(path, 0, 0, &h);
   r = o ? -1 : UFS_Read(h, buf, sizeof buf, &done);
   c = o ? -1 : UFS_Close(h);
   for (uint64_t k = 0; k < done; k++) bad += buf[k] != (uint8_t)(k * 7u + seed);
   printf("read %s stat=%x size=%llu open=%x read=%x done=%llu close=%x mismatches=%u\n", path, (unsigned)s,
          (unsigned long long)size, (unsigned)o, (unsigned)r, (unsigned long long)done, (unsigned)c, bad);
  } else if (!strcmp(argv[i], "rename") && i + 2 < argc) {
   snprintf(path, sizeof path, "/mnt/usb/%s", argv[i + 1]);
   snprintf(to, sizeof to, "/mnt/usb/%s", argv[i + 2]);
   printf("rename %s %s rc=%x\n", path, to, (unsigned)UFS_Rename(path, to));
   i += 2;
  } else if (!strcmp(argv[i], "unlink") && i + 1 < argc) {
   snprintf(path, sizeof path, "/mnt/usb/%s", argv[++i]);
   printf("unlink %s rc=%x\n", path, (unsigned)UFS_Unlink(path));
  } else if (!strcmp(argv[i], "list") && i + 1 < argc) {
   uint32_t h = 0;
   static unsigned char rec[0x120];
   void *res;
   int o;
   i++;
   snprintf(path, sizeof path, argv[i][0] ? "/mnt/usb/%s" : "/mnt/usb", argv[i]);
   o = UFS_OpenDir(path, &h);
   printf("list %s open=%x\n", path, (unsigned)o);
   for (int n = 0; !o && n < 64; n++) {
    int r;
    memset(rec, 0xAA, sizeof rec); res = 0;
    r = UFS_ReadDir(h, rec, &res);
    if (r || !res) { printf(" readdir=%x end\n", (unsigned)r); break; }
    {
     unsigned len = rec[8] | rec[9] << 8;
     printf(" name len=%u type=%u ", len, rec[10]);
     for (unsigned k = 0; k < len && k < 0x115; k++) printf("%02x", rec[11 + k]);
     printf("\n");
    }
   }
   if (!o) printf(" closedir=%x\n", (unsigned)UFS_CloseDir(h));
  } else {
   printf("unknown step %s\n", argv[i]);
   return 2;
  }
 }
 fflush(stdout);
 return 0;
}
