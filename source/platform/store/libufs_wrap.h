/* The player's libufs.so as Helper's code calls it: one declaration of each function for every caller (the
 * store's tool tools/ufs/ufs3.c, the SFTP server tools/sftp/ub-sftp-ufs.c, the subtitle hosts' gate features/subtitles/host/ufs_gate.c).
 * Stock 1.82 and 1.85 export the same functions: the library's .text, .rodata and .data are identical
 * byte for byte. Types are the ARM EABI's: unsigned int is 32 bits, (unsigned) long long is 64 bits.
 *
 * Every caller keeps the same rule for the result: 0 is success, UB_UFS_ENOENT (ufs_abi.h) is "no such name",
 * any other nonzero value is a failure; the library's codes are negative, so a test for < 0 alone is never used
 * (ufs_abi.h, UFS_Stat). Plain C types only: ufs3.c includes no libc header. */
#ifndef UB_PLATFORM_STORE_LIBUFS_WRAP_H
#define UB_PLATFORM_STORE_LIBUFS_WRAP_H

extern int UFS_Init(void);
extern int UFS_GetMediaInfo(const char *path, void *out);
extern int UFS_Open(const char *path, unsigned int flags, unsigned int mode, unsigned int *handle);
extern int UFS_Read(unsigned int handle, void *buf, unsigned long long size, unsigned long long *done);
extern int UFS_Write(unsigned int handle, const void *buf, unsigned long long size, unsigned long long *done);
extern int UFS_Seek(unsigned int handle, long long offset, int whence, long long *pos);
extern int UFS_Close(unsigned int handle);
extern int UFS_Stat(const char *path, void *st);
extern int UFS_Rename(const char *from, const char *to);
extern int UFS_Unlink(const char *path);
extern int UFS_MkDir(const char *path, unsigned int mode);
extern int UFS_RmDir(const char *path);
extern int UFS_SyncMedia(const char *path);
extern int UFS_OpenDir(const char *path, unsigned int *handle);
extern int UFS_ReadDir(unsigned int handle, void *entry, void **result);
extern int UFS_CloseDir(unsigned int handle);

#endif
