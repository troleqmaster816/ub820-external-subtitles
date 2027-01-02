/* Blu-ray metadata title, with ISO 9660/Joliet and UDF volume-label fallback. */
#include "disc_title.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define UB_DISC_MOUNTS "/proc/mounts"
#define UB_DISC_SCAN 64u
#define UB_DISC_SECTOR 2048u
#define UB_BD_XML_MAX (64u * 1024u)
#define UB_BD_TITLE_MAX 256u

static int read_all(int fd, unsigned char *buf, size_t len, off_t off){
 size_t done=0;
 while(done<len){
  ssize_t n;
  do n=pread(fd,buf+done,len-done,off+(off_t)done); while(n<0&&errno==EINTR);
  if(n<=0)return -1;
  done+=(size_t)n;
 }
 return 0;
}

static int xml_space(unsigned char c){
 return c==' '||c=='\t'||c=='\r'||c=='\n';
}

static int xml_append_codepoint(char *out,size_t cap,size_t *used,uint32_t cp){
 unsigned char bytes[4];size_t n;
 if(cp==' '||cp=='\t'||cp=='\r'||cp=='\n')cp=' ';
 if(cp<0x20||cp==0x7f||(cp>=0xd800&&cp<=0xdfff)||cp>0x10ffff)return -1;
 if(cp<0x80){bytes[0]=(unsigned char)cp;n=1;}
 else if(cp<0x800){bytes[0]=(unsigned char)(0xc0|(cp>>6));bytes[1]=(unsigned char)(0x80|(cp&0x3f));n=2;}
 else if(cp<0x10000){bytes[0]=(unsigned char)(0xe0|(cp>>12));bytes[1]=(unsigned char)(0x80|((cp>>6)&0x3f));bytes[2]=(unsigned char)(0x80|(cp&0x3f));n=3;}
 else{bytes[0]=(unsigned char)(0xf0|(cp>>18));bytes[1]=(unsigned char)(0x80|((cp>>12)&0x3f));bytes[2]=(unsigned char)(0x80|((cp>>6)&0x3f));bytes[3]=(unsigned char)(0x80|(cp&0x3f));n=4;}
 if(*used+n>=cap)return -1;
 memcpy(out+*used,bytes,n);*used+=n;return 0;
}

static int xml_entity(const char *s,size_t n,uint32_t *cp){
 if(n==3&&!memcmp(s,"amp",3)){*cp='&';return 0;}
 if(n==2&&!memcmp(s,"lt",2)){*cp='<';return 0;}
 if(n==2&&!memcmp(s,"gt",2)){*cp='>';return 0;}
 if(n==4&&!memcmp(s,"quot",4)){*cp='"';return 0;}
 if(n==4&&!memcmp(s,"apos",4)){*cp='\'';return 0;}
 if(n<2||s[0]!='#')return -1;
 {
  unsigned base=10;size_t i=1;uint32_t value=0;
  if(i<n&&(s[i]=='x'||s[i]=='X')){base=16;i++;}
  if(i==n)return -1;
  for(;i<n;i++){
   unsigned char c=(unsigned char)s[i];unsigned digit;
   if(c>='0'&&c<='9')digit=(unsigned)(c-'0');
   else if(base==16&&c>='a'&&c<='f')digit=(unsigned)(c-'a'+10);
   else if(base==16&&c>='A'&&c<='F')digit=(unsigned)(c-'A'+10);
   else return -1;
   if(digit>=base||value>(0x10ffffu-digit)/base)return -1;
   value=value*base+digit;
  }
  *cp=value;return 0;
 }
}

static int xml_text(const char *s,size_t n,char *out,size_t cap){
 size_t used=0;
 for(size_t i=0;i<n;){
  if(s[i]=='&'){
   size_t end=i+1;uint32_t cp;
   while(end<n&&s[end]!=';'&&end-i<=16)end++;
   if(end==n||s[end]!=';'||xml_entity(s+i+1,end-i-1,&cp)||xml_append_codepoint(out,cap,&used,cp))return -1;
   i=end+1;
  }else{
   unsigned char c=(unsigned char)s[i++];
   if(c=='<')return -1;
   if(c<0x20&&!xml_space(c))return -1;
   if(c=='\t'||c=='\r'||c=='\n')c=' ';
   if(used+1>=cap)return -1;
   out[used++]=(char)c;
  }
 }
 while(used&&xml_space((unsigned char)out[used-1]))used--;
 {
  size_t start=0;
  while(start<used&&xml_space((unsigned char)out[start]))start++;
  if(start){memmove(out,out+start,used-start);used-=start;}
 }
 if(!used)return -1;
 out[used]=0;return 0;
}

static size_t skip_xml_markup(const char *xml,size_t len,size_t at){
 size_t i=at;
 if(i+4<=len&&!memcmp(xml+i,"<!--",4)){
  for(i+=4;i+3<=len;i++)if(!memcmp(xml+i,"-->",3))return i+3;
  return len;
 }
 if(i+2<=len&&!memcmp(xml+i,"<?",2)){
  for(i+=2;i+2<=len;i++)if(!memcmp(xml+i,"?>",2))return i+2;
  return len;
 }
 if(i+2<=len&&!memcmp(xml+i,"<!",2)){
  unsigned bracket=0;char quote=0;
  for(i+=2;i<len;i++){
   char c=xml[i];
   if(quote){if(c==quote)quote=0;continue;}
   if(c=='\''||c=='"'){quote=c;continue;}
   if(c=='[')bracket++;
   else if(c==']'&&bracket)bracket--;
   else if(c=='>'&&!bracket)return i+1;
  }
  return len;
 }
 return at;
}

int ub_bd_metadata_title(const char *xml,size_t len,char *out,size_t size){
 static const char open[]="<di:name",close[]="</di:name";
 char title[UB_BD_TITLE_MAX];size_t i=0;
 if(!xml||!out||!size||memchr(xml,0,len))return -1;
 while(i<len){
  size_t name_end,tag_end,content_end;
  if(xml[i]!='<'){i++;continue;}
  if(i+4<=len&&!memcmp(xml+i,"<!--",4)){i=skip_xml_markup(xml,len,i);continue;}
  if(i+2<=len&&(xml[i+1]=='!'||xml[i+1]=='?')){i=skip_xml_markup(xml,len,i);continue;}
  if(i+sizeof open-1>len||memcmp(xml+i,open,sizeof open-1)||
     (i+sizeof open-1<len&&xml[i+sizeof open-1]!='>'&&xml[i+sizeof open-1]!='/'&&
      !xml_space((unsigned char)xml[i+sizeof open-1]))){i++;continue;}
  name_end=i+sizeof open-1;tag_end=name_end;
  {
   char quote=0;
   for(;tag_end<len;tag_end++){
    char c=xml[tag_end];
    if(quote){if(c==quote)quote=0;continue;}
    if(c=='\''||c=='"'){quote=c;continue;}
    if(c=='>')break;
   }
  }
  if(tag_end==len)return -1;
  {
   size_t before=tag_end;
   while(before>name_end&&xml_space((unsigned char)xml[before-1]))before--;
   if(before>name_end&&xml[before-1]=='/'){i=tag_end+1;continue;}
  }
  content_end=tag_end+1;
  while(content_end+sizeof close-1<=len){
   if(xml[content_end]=='<'&&
      !memcmp(xml+content_end,close,sizeof close-1)&&
      (content_end+sizeof close-1==len||xml[content_end+sizeof close-1]=='>'||
       xml_space((unsigned char)xml[content_end+sizeof close-1])))break;
   content_end++;
  }
  if(content_end+sizeof close-1>len)return -1;
  {
   size_t close_end=content_end+sizeof close-1;
   while(close_end<len&&xml_space((unsigned char)xml[close_end]))close_end++;
   if(close_end==len||xml[close_end]!='>')return -1;
  }
  if(!xml_text(xml+tag_end+1,content_end-tag_end-1,title,sizeof title)&&strlen(title)<size){
   memcpy(out,title,strlen(title)+1);return 0;
  }
  i=content_end+sizeof close-1;
 }
 return -1;
}

static int bdmt_name(const char *name){
 size_t n=strlen(name);
 return n>9&&!strncasecmp(name,"bdmt_",5)&&!strcasecmp(name+n-4,".xml");
}

static int metadata_file_title(int dirfd,const char *name,char *out,size_t size){
 char xml[UB_BD_XML_MAX+1],title[UB_BD_TITLE_MAX];
 struct stat st;size_t used=0;int fd=openat(dirfd,name,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
 if(fd<0)return -1;
 if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_size<=0||(uint64_t)st.st_size>UB_BD_XML_MAX){close(fd);return -1;}
 while(used<(size_t)st.st_size){
  ssize_t n=read(fd,xml+used,(size_t)st.st_size-used);
  if(n<0&&errno==EINTR)continue;
  if(n<=0){close(fd);return -1;}
  used+=(size_t)n;
 }
 close(fd);xml[used]=0;
 if(ub_bd_metadata_title(xml,used,title,sizeof title)||strlen(title)>=size)return -1;
 memcpy(out,title,strlen(title)+1);return 0;
}

static int bluray_metadata_title(const char *root,char *out,size_t size){
 char path[512];DIR *dir;struct dirent *entry;int dfd,found=-1;
 int n=snprintf(path,sizeof path,"%s/BDMV/META/DL",root);
 if(n<0||(size_t)n>=sizeof path||!(dir=opendir(path)))return -1;
 dfd=dirfd(dir);
 if(metadata_file_title(dfd,"bdmt_eng.xml",out,size)==0){closedir(dir);return 0;}
 while((entry=readdir(dir))){
  if(!bdmt_name(entry->d_name)||!strcasecmp(entry->d_name,"bdmt_eng.xml"))continue;
  if(metadata_file_title(dfd,entry->d_name,out,size)==0){found=0;break;}
 }
 closedir(dir);return found;
}

/* The device backing an exact mount point. /proc/mounts escapes spaces in the
 * device/mount fields as \040; the disc mounts used here have none. */
static int device_for_root(const char *root, char *dev, size_t size){
 char text[8192],*save=0;int fd=-1,rc=-1;ssize_t n;
 fd=open(UB_DISC_MOUNTS,O_RDONLY|O_CLOEXEC);
 if(fd<0)return -1;
 n=read(fd,text,sizeof text-1);
 close(fd);
 if(n<=0||n==(ssize_t)sizeof text-1)return -1;
 text[n]=0;
 for(char *p=strtok_r(text,"\n",&save);p;p=strtok_r(0,"\n",&save)){
  char dev2[256],mnt[512],type[32];
  if(sscanf(p,"%255s %511s %31s",dev2,mnt,type)!=3)continue;
  if((strcmp(type,"udf")&&strcmp(type,"iso9660"))||strcmp(mnt,root))continue;
  if(strlen(dev2)<size){memcpy(dev,dev2,strlen(dev2)+1);rc=0;}
  break;
 }
 return rc;
}

static int label_copy(char *out,size_t size,const unsigned char *s,size_t n){
 size_t i,start=0,stop=n;
 if(!out||!size)return -1;
 while(start<stop&&s[start]==' ')start++;
 while(stop>start&&s[stop-1]==' ')stop--;
 if(stop<=start)return -1;
 for(i=start;i<stop;i++){
  unsigned char c=s[i];
  if(c=='\0')c='?';
  else if(c<0x20)c=(c=='\t')?' ':'?';
  else if(c>0x7e)c='?';
  if(i-start+1>=size)break;
  out[i-start]=c;
 }
 if(i==start)return -1;
 out[i-start]=0;
 return 0;
}

int ub_iso_volume_label(const unsigned char *sector,char *out,size_t size){
 size_t n;
 if(!sector||!out||!size)return -1;
 if((sector[0]!=1&&sector[0]!=2)||memcmp(sector+1,"CD001",5)||sector[6]!=1)return -1;
 n=sector[0]==1?32u:64u;
 if(sector[0]==1)return label_copy(out,size,sector+40,n);
 {
  size_t used=0;
  for(size_t i=0;i<32;i++){
   uint32_t cp=((uint32_t)sector[40+i*2]<<8)|sector[41+i*2];
   if(cp==' '||cp==0)break;
   if(cp<0x20||cp==0x7f)cp='?';
   if(cp<0x80){
    if(used+1>=size)break;
    out[used++]=(char)cp;
   }else if(cp<0x800){
    if(used+2>=size)break;
    out[used++]=(char)(0xc0|(cp>>6));
    out[used++]=(char)(0x80|(cp&0x3f));
   }else{
    if(used+3>=size)break;
    out[used++]=(char)(0xe0|(cp>>12));
    out[used++]=(char)(0x80|((cp>>6)&0x3f));
    out[used++]=(char)(0x80|(cp&0x3f));
   }
  }
  if(!used)return -1;
  out[used]=0;
  return 0;
 }
}

static int udf_dstring(const unsigned char *s,char *out,size_t size){
 size_t n=(size_t)s[127],used=0;
 unsigned width;
 if(n<2||n>127)return -1;
 if(s[0]==8)width=1;
 else if(s[0]==16&&(n-1)%2==0)width=2;
 else return -1;
 for(size_t i=1;i<n;i+=width){
  uint32_t cp=width==1?s[i]:((uint32_t)s[i]<<8)|s[i+1];
  if(!cp)break;
  if(cp==' '&&!used)continue;
  if(cp>=0xd800&&cp<=0xdbff&&width==2){
   uint32_t low;
   if(i+3>=n)return -1;
   low=((uint32_t)s[i+2]<<8)|s[i+3];
   if(low<0xdc00||low>0xdfff)return -1;
   cp=0x10000u+((cp-0xd800u)<<10)+(low-0xdc00u);i+=2;
  }else if(cp>=0xd800&&cp<=0xdfff)return -1;
  if(cp<0x20||cp==0x7f)cp='?';
  if(cp<0x80){
   if(used+1>=size)break;
   out[used++]=(char)cp;
  }else if(cp<0x800){
   if(used+2>=size)break;
   out[used++]=(char)(0xc0|(cp>>6));
   out[used++]=(char)(0x80|(cp&0x3f));
  }else if(cp<0x10000){
   if(used+3>=size)break;
   out[used++]=(char)(0xe0|(cp>>12));
   out[used++]=(char)(0x80|((cp>>6)&0x3f));
   out[used++]=(char)(0x80|(cp&0x3f));
  }else{
   if(used+4>=size)break;
   out[used++]=(char)(0xf0|(cp>>18));
   out[used++]=(char)(0x80|((cp>>12)&0x3f));
   out[used++]=(char)(0x80|((cp>>6)&0x3f));
   out[used++]=(char)(0x80|(cp&0x3f));
  }
 }
 while(used&&out[used-1]==' ')used--;
 if(!used)return -1;
 out[used]=0;
 return 0;
}

/* The UDF Logical Volume Identifier is a CS0 dstring at byte 84 of an LVD. */
int ub_udf_volume_label(const unsigned char *sector,char *out,size_t size){
 if(!sector||!out||!size)return -1;
 if((unsigned)sector[0]+((unsigned)sector[1]<<8)!=6u)return -1;
 return udf_dstring(sector+84,out,size);
}

int ub_disc_title(const char *root,char *out,size_t size){
 char dev[256];int fd;unsigned char sec[UB_DISC_SECTOR];char iso[256],udf[256];int have_iso=0,have_udf=0;
 if(!root||!out||!size)return -1;
 out[0]=0;
 if(bluray_metadata_title(root,out,size)==0)return 0;
 if(device_for_root(root,dev,sizeof dev)<0)return -1;
 fd=open(dev,O_RDONLY|O_CLOEXEC);
 if(fd<0)return -1;
 if(read_all(fd,sec,sizeof sec,16*UB_DISC_SECTOR)==0){
  if(ub_iso_volume_label(sec,iso,sizeof iso)==0)have_iso=1;
 }
 /* UDF's anchor points to its volume descriptor sequence; an LVD is not
  * located at the ISO 9660 descriptor sectors. */
 if(read_all(fd,sec,sizeof sec,(off_t)256*UB_DISC_SECTOR)==0&&
    (unsigned)sec[0]+((unsigned)sec[1]<<8)==2u){
  uint32_t len=((uint32_t)sec[16]|((uint32_t)sec[17]<<8)|((uint32_t)sec[18]<<16)|((uint32_t)sec[19]<<24))&0x3fffffffu;
  uint32_t loc=(uint32_t)sec[20]|((uint32_t)sec[21]<<8)|((uint32_t)sec[22]<<16)|((uint32_t)sec[23]<<24);
  unsigned count=len/UB_DISC_SECTOR;
  if(count>UB_DISC_SCAN)count=UB_DISC_SCAN;
  if(loc>UINT32_MAX-count)count=0;
  for(unsigned i=0;i<count;i++){
   if(read_all(fd,sec,sizeof sec,(off_t)(loc+i)*UB_DISC_SECTOR)!=0)break;
   if(ub_udf_volume_label(sec,udf,sizeof udf)==0){have_udf=1;break;}
  }
 }
 close(fd);
 if(have_udf)return snprintf(out,size,"%s",udf)>=(int)size?-1:0;
 if(have_iso)return snprintf(out,size,"%s",iso)>=(int)size?-1:0;
 return -1;
}