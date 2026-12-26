/* One empty RAM root shared by the two unprivileged parsers. */
#ifndef UB_CHILD_JAIL_H
#define UB_CHILD_JAIL_H
#define UB_CHILD_JAIL_PARENT "/tmp/.ub820_fonts"
#define UB_CHILD_JAIL_NAME "jail"
#define UB_CHILD_JAIL UB_CHILD_JAIL_PARENT "/" UB_CHILD_JAIL_NAME
#include <dirent.h>
#include <errno.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
/* An audio child can start independently of font discovery. The
 * shared root is never populated, and a conflicting object is fatal. */
static inline int ub_child_prepare_jail(void) {
 struct stat parent,root;
 if (mkdir(UB_CHILD_JAIL_PARENT,0700) && errno!=EEXIST) return -1;
 int fd=open(UB_CHILD_JAIL_PARENT,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 if (fd<0) return -1;
 int bad=fstat(fd,&parent) || parent.st_uid!=geteuid() || (parent.st_mode&07777)!=0700 ||
         (mkdirat(fd,UB_CHILD_JAIL_NAME,0500) && errno!=EEXIST) ||
         fstatat(fd,UB_CHILD_JAIL_NAME,&root,AT_SYMLINK_NOFOLLOW) || !S_ISDIR(root.st_mode) ||
         root.st_uid!=geteuid() || (root.st_mode&07777)!=0500;
 if (close(fd) || bad) return -1;
 DIR *dir=opendir(UB_CHILD_JAIL);
 if (!dir) return -1;
 struct dirent *entry;
 errno=0;
 while ((entry=readdir(dir))) {
  if (strcmp(entry->d_name,".") && strcmp(entry->d_name,"..")) { bad=1; break; }
 }
 if (errno) bad=1;
 return closedir(dir) || bad ? -1 : 0;
}
static inline int ub_child_enter_jail(int (*change_root)(const char *),int (*change_dir)(const char *)) {
 return change_root(UB_CHILD_JAIL) || change_dir("/");
}
#endif
