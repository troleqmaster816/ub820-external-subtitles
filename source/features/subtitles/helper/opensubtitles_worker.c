#include "http.h"
#include "opensubtitles.h"
#include "opensubtitles_worker.h"
#include "features/subtitles/helper/time_sync.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int read_request(struct ub_os_worker_request *request){
 unsigned char *p=(unsigned char *)request;
 size_t left=sizeof(*request);
 while(left){
  ssize_t n=read(STDIN_FILENO,p,left);
  if(n<0&&errno==EINTR)continue;
  if(n<=0)return -1;
  p+=(size_t)n;left-=(size_t)n;
 }
 return 0;
}

static int write_all(int fd,const void *data,size_t len){
 const unsigned char *p=data;
 while(len){
  ssize_t n=write(fd,p,len);
  if(n<0&&errno==EINTR)continue;
  if(n<=0)return -1;
  p+=n;len-=(size_t)n;
 }
 return 0;
}

static int fail(const char *message){
 size_t len=strlen(message);
 if(ftruncate(STDOUT_FILENO,0)||lseek(STDOUT_FILENO,0,SEEK_SET)<0)return 1;
 if(write_all(STDOUT_FILENO,message,len)||write_all(STDOUT_FILENO,"\n",1))return 1;
 return 1;
}

static int perform_request(const struct ub_os_worker_request *request, char *err, size_t errlen){
 switch(request->operation){
 case UB_OS_WORKER_SEARCH:
  return ub_os_search(request->api_key,request->title,request->language,STDOUT_FILENO,err,errlen);
 case UB_OS_WORKER_LANGUAGES:
  return ub_os_languages(request->api_key,STDOUT_FILENO,err,errlen);
 case UB_OS_WORKER_DOWNLOAD:
  return ub_os_download(request->api_key,request->username,request->password,
                        request->file_id,STDOUT_FILENO,err,errlen);
 default:
  snprintf(err,errlen,"unknown OpenSubtitles worker operation");return -1;
 }
}

int main(int argc,char **argv){
 struct ub_os_worker_request request;
 char err[256]={0},sync_error[256]={0};
 int rc;

 if(argc==2&&!strcmp(argv[1],"--selftest")){
  if(ub_http_selftest(err,sizeof(err))){fprintf(stderr,"libcurl self-test failed: %s\n",err);ub_http_cleanup();return 1;}
  ub_http_cleanup();
  return 0;
 }
 if(argc!=1||read_request(&request)||request.magic!=UB_OS_WORKER_MAGIC||
    request.reserved[0]||request.reserved[1]||request.reserved[2]||
    !memchr(request.api_key,0,sizeof(request.api_key))||!request.api_key[0]||
    !memchr(request.title,0,sizeof(request.title))||
    !memchr(request.language,0,sizeof(request.language))||
    !memchr(request.username,0,sizeof(request.username))||
    !memchr(request.password,0,sizeof(request.password)))
  return fail("invalid OpenSubtitles worker request");

 if(request.operation==UB_OS_WORKER_SEARCH&&(!request.title[0]||!request.language[0]))
  return fail("invalid search request");
 if(request.operation==UB_OS_WORKER_DOWNLOAD&&!request.file_id)return fail("invalid download request");
 if(request.operation<UB_OS_WORKER_SEARCH||request.operation>UB_OS_WORKER_DOWNLOAD)
  return fail("unknown OpenSubtitles worker operation");
 if(ub_os_time_sync_if_needed(err,sizeof err)){ub_http_cleanup();return fail(err);}
 rc=perform_request(&request,err,sizeof err);
 if(rc&&ub_os_tls_time_error(err)){
  if(ub_os_time_sync_now(sync_error,sizeof sync_error)){
   ub_http_cleanup();return fail(sync_error[0]?sync_error:"NTP_TIME_SYNC_FAILED: could not set player time");
  }
  err[0]=0;
  rc=perform_request(&request,err,sizeof err);
 }
 if(rc){ub_http_cleanup();return fail(err[0]?err:"OpenSubtitles request failed");}
 ub_http_cleanup();
 return 0;
}
