#define _GNU_SOURCE
#include "http.h"
#include "opensubtitles_ca.h"

#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define UB_OS_CA_TEMPLATE "/tmp/ub820_opensubtitles_root_XXXXXX"
#define UB_OS_FIRMWARE_CA_FILE "/usr/dtvrec/data/vc/vieracast_cacert.pem"
#define UB_OS_FIRMWARE_CA_MAX (2u*1024u*1024u)
#define UB_HTTP_URL_BYTES 4096u
#define UB_HTTP_HOST_BYTES 256u
#define UB_HTTP_PORT_BYTES 16u
#define UB_HTTP_PATH_BYTES 2048u
#define UB_HTTP_HEADERS_BYTES 2048u

struct ub_http_body {
 int fd;
 size_t used;
 size_t limit;
 int failure;
};

static int curl_ready;
static int ca_ready;
static char ca_file[64];

static void set_error(char *err,size_t cap,const char *message){
 if(cap)snprintf(err,cap,"%s",message);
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

static int append_firmware_ca(int out_fd){
 unsigned char buffer[8192];
 size_t total=0;
 int fd=open(UB_OS_FIRMWARE_CA_FILE,O_RDONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
 if(fd<0)return -1;
 for(;;){
  ssize_t n=read(fd,buffer,sizeof(buffer));
  if(n<0&&errno==EINTR)continue;
  if(n<0||(n==0&&!total)){close(fd);return -1;}
  if(!n)break;
  if((size_t)n>UB_OS_FIRMWARE_CA_MAX-total){close(fd);return -1;}
  if(write_all(out_fd,buffer,(size_t)n)){close(fd);return -1;}
  total+=(size_t)n;
 }
 return close(fd);
}

static int prepare_curl(char *err,size_t err_cap){
 CURLcode rc;
 int fd;
 char template[]=UB_OS_CA_TEMPLATE;
 if(!curl_ready){
  rc=curl_global_init(CURL_GLOBAL_DEFAULT);
  if(rc!=CURLE_OK){set_error(err,err_cap,curl_easy_strerror(rc));return -1;}
  curl_ready=1;
 }
 if(ca_ready)return 0;
 fd=mkstemp(template);
 if(fd<0){set_error(err,err_cap,"cannot create OpenSubtitles CA file");return -1;}
 if(fchmod(fd,0600)||append_firmware_ca(fd)||write_all(fd,"\n",1)||
    write_all(fd,ub_os_root_ca,sizeof(ub_os_root_ca)-1)){
  int saved=errno;
  (void)close(fd);(void)unlink(template);errno=saved;
  set_error(err,err_cap,"cannot write OpenSubtitles CA file");return -1;
 }
 if(close(fd)){(void)unlink(template);set_error(err,err_cap,"cannot close OpenSubtitles CA file");return -1;}
 snprintf(ca_file,sizeof(ca_file),"%s",template);
 ca_ready=1;
 return 0;
}

static size_t receive_body(char *ptr,size_t size,size_t count,void *opaque){
 struct ub_http_body *body=opaque;
 size_t n;
 if(size&&count>SIZE_MAX/size)return 0;
 n=size*count;
 if(n>body->limit-body->used){body->failure=1;return 0;}
 if(body->fd>=0&&write_all(body->fd,ptr,n)){body->failure=2;return 0;}
 body->used+=n;
 return n;
}

struct ub_http_headers {
 char location[UB_HTTP_URL_BYTES];
};

static size_t receive_header(char *ptr,size_t size,size_t count,void *opaque){
 struct ub_http_headers *headers=opaque;
 size_t n,begin,end,colon;
 if(size&&count>SIZE_MAX/size)return 0;
 n=size*count;
 if(n>=5&&!strncasecmp(ptr,"HTTP/",5)){headers->location[0]=0;return n;}
 colon=0;
 while(colon<n&&ptr[colon]!=':')colon++;
 if(colon==n||colon!=8||strncasecmp(ptr,"Location",8))return n;
 begin=colon+1;
 while(begin<n&&(ptr[begin]==' '||ptr[begin]=='\t'))begin++;
 end=n;
 while(end>begin&&(ptr[end-1]=='\r'||ptr[end-1]=='\n'||ptr[end-1]==' '||ptr[end-1]=='\t'))end--;
 if(end-begin>=sizeof(headers->location))return n;
 memcpy(headers->location,ptr+begin,end-begin);
 headers->location[end-begin]=0;
 return n;
}

static int copy_part(char *out,size_t cap,const char *s,size_t n){
 if(n>=cap)return -1;
 memcpy(out,s,n);out[n]=0;return 0;
}

static int resolve_url(const char *base_host,const char *base_port,const char *base_path,
                       const char *location,char *host,size_t host_cap,
                       char *port,size_t port_cap,char *path,size_t path_cap){
 const char *authority,*authority_end,*slash,*query,*fragment,*last_slash;
 size_t authority_len,host_len;
 if(!strncmp(location,"https://",8)){
  authority=location+8;
  authority_end=strpbrk(authority,"/?#");
  if(!authority_end)authority_end=location+strlen(location);
  authority_len=(size_t)(authority_end-authority);
  if(!authority_len||memchr(authority,'@',authority_len))return -1;
  if(authority[0]=='['){
   const char *close=memchr(authority,']',authority_len);
   if(!close)return -1;
   host_len=(size_t)(close-authority+1);
   if(copy_part(host,host_cap,authority,host_len))return -1;
   if(host_len<authority_len){
    if(authority[host_len]!=':'||copy_part(port,port_cap,authority+host_len+1,authority_len-host_len-1))return -1;
   }else if(copy_part(port,port_cap,"443",3))return -1;
  }else{
   const char *colon=memchr(authority,':',authority_len);
   host_len=colon?(size_t)(colon-authority):authority_len;
   if(!host_len||copy_part(host,host_cap,authority,host_len))return -1;
   if(colon){
    if(copy_part(port,port_cap,colon+1,authority_len-host_len-1))return -1;
   }else if(copy_part(port,port_cap,"443",3))return -1;
  }
  slash=authority_end;
  fragment=strchr(slash,'#');
  if(fragment){
   size_t n=(size_t)(fragment-slash);
   if(!n)n=1,slash="/";
   else if(slash[0]=='?'){
    if(n+1>=path_cap)return -1;
    path[0]='/';memcpy(path+1,slash,n);path[n+1]=0;return 0;
   }
   return copy_part(path,path_cap,slash,n);
  }
  if(!*slash)return copy_part(path,path_cap,"/",1);
  if(slash[0]=='?'){
   size_t n=strlen(slash);
   if(n+1>=path_cap)return -1;
   path[0]='/';memcpy(path+1,slash,n+1);return 0;
  }
  return copy_part(path,path_cap,slash,strlen(slash));
 }
 if(!strncmp(location,"http://",7)||strchr(location,'#'))return -1;
 if(copy_part(host,host_cap,base_host,strlen(base_host))||
    copy_part(port,port_cap,base_port,strlen(base_port)))return -1;
 if(location[0]=='/'&&location[1]=='/')return -1;
 if(location[0]=='/'){
  return copy_part(path,path_cap,location,strlen(location));
 }
 if(location[0]=='?'){
  query=strchr(base_path,'?');
  slash=query?query:base_path+strlen(base_path);
  if(copy_part(path,path_cap,base_path,(size_t)(slash-base_path)))return -1;
  if(strlen(path)+strlen(location)>=path_cap)return -1;
  strcat(path,location);return 0;
 }
 last_slash=strrchr(base_path,'/');
 if(!last_slash)return -1;
 if(copy_part(path,path_cap,base_path,(size_t)(last_slash-base_path+1)))return -1;
 if(strlen(path)+strlen(location)>=path_cap)return -1;
 strcat(path,location);
 return 0;
}

static int filtered_headers(const char *raw,char *out,size_t cap){
 const char *p=raw;
 size_t used=0;
 out[0]=0;
 while(p&&*p){
  const char *end=strstr(p,"\r\n");
  size_t n=end?(size_t)(end-p):strlen(p);
  const char *colon=memchr(p,':',n);
  if(!colon||colon==p)return -1;
  if(!((size_t)(colon-p)==7&&!strncasecmp(p,"Api-Key",7))&&
     !((size_t)(colon-p)==6&&!strncasecmp(p,"Cookie",6))&&
     !((size_t)(colon-p)==13&&!strncasecmp(p,"Authorization",13))&&
     !((size_t)(colon-p)==19&&!strncasecmp(p,"Proxy-Authorization",19))){
   if(n+2>=cap-used)return -1;
   memcpy(out+used,p,n);used+=n;
   out[used++]='\r';out[used++]='\n';out[used]=0;
  }
  if(!end)break;
  p=end+2;
 }
 return 0;
}

static int make_header_list(const char *raw,struct curl_slist **list){
 const char *p=raw;
 while(p&&*p){
  const char *end=strstr(p,"\r\n");
  size_t n=end?(size_t)(end-p):strlen(p);
  char line[1024];
  struct curl_slist *next;
  if(!n||n>=sizeof(line)||!memchr(p,':',n))return -1;
  memcpy(line,p,n);line[n]=0;
  next=curl_slist_append(*list,line);
  if(!next)return -1;
  *list=next;
  if(!end)break;
  p=end+2;
 }
 return 0;
}

static int reset_output(int fd){
 if(fd<0)return 0;
 return ftruncate(fd,0)||lseek(fd,0,SEEK_SET)<0?-1:0;
}

int ub_http_selftest(char *err,size_t err_cap){
 const curl_version_info_data *version;
 if(!err||!err_cap)return -1;
 err[0]=0;
 if(prepare_curl(err,err_cap))return -1;
 version=curl_version_info(CURLVERSION_NOW);
 if(!version||version->version_num!=LIBCURL_VERSION_NUM){
  set_error(err,err_cap,"firmware libcurl version does not match the build headers");
  return -1;
 }
 return 0;
}

void ub_http_cleanup(void){
 if(curl_ready)curl_global_cleanup();
 if(ca_file[0])unlink(ca_file);
 curl_ready=0;ca_ready=0;ca_file[0]=0;
}

int ub_http_request(const struct ub_http_req *req,int *status,char *err,size_t err_cap){
 CURL *curl=0;
 CURLcode rc;
 struct ub_http_body body;
 struct ub_http_headers response_headers;
 char host[UB_HTTP_HOST_BYTES],port[UB_HTTP_PORT_BYTES],path[UB_HTTP_PATH_BYTES];
 char next_host[UB_HTTP_HOST_BYTES],next_port[UB_HTTP_PORT_BYTES],next_path[UB_HTTP_PATH_BYTES];
 char filtered[UB_HTTP_HEADERS_BYTES],url[UB_HTTP_URL_BYTES];
 char curl_error[CURL_ERROR_SIZE];
 const char *method,*raw_headers;
 const unsigned char *post_body;
 size_t post_len,max_body;
 long response_status=0;int url_len;
 int redirects=0,result=-1;

 if(status)*status=0;
 if(err&&err_cap)err[0]=0;
 if(!req||!status||!err||!err_cap||!req->host||!req->port||!req->path||
    (strcmp(req->method,"GET")&&strcmp(req->method,"POST"))||
    (req->body_len&&!req->body)||req->body_len>(size_t)LONG_MAX){
  set_error(err,err_cap,"invalid HTTP request");return -1;
 }
 if(prepare_curl(err,err_cap))return -1;
 if(req->path[0]!='/'||
    copy_part(host,sizeof(host),req->host,strlen(req->host))||
    copy_part(port,sizeof(port),req->port,strlen(req->port))||
    copy_part(path,sizeof(path),req->path,strlen(req->path))){
  set_error(err,err_cap,"HTTP request URL is too long");return -1;
 }
 method=req->method;post_body=req->body;post_len=req->body_len;
 raw_headers=req->extra_headers;
 max_body=req->max_body?req->max_body:UB_HTTP_MAX_BODY;
 curl=curl_easy_init();
 if(!curl){set_error(err,err_cap,"cannot create libcurl request");return -1;}
 for(;;){
  struct curl_slist *active_headers=0;
  memset(&body,0,sizeof(body));body.fd=req->out_fd;body.limit=max_body;
  curl_error[0]=0;
  response_headers.location[0]=0;
  if(reset_output(req->out_fd)){set_error(err,err_cap,"cannot reset HTTP response file");goto done;}
  if(make_header_list(raw_headers,&active_headers)){
   curl_slist_free_all(active_headers);set_error(err,err_cap,"invalid HTTP request header");goto done;
  }
  url_len=snprintf(url,sizeof(url),"https://%s%s%s%s",host,
                   strcmp(port,"443")?":":"",strcmp(port,"443")?port:"",path);
  if(url_len<0||url_len>=(int)sizeof(url)){
   curl_slist_free_all(active_headers);set_error(err,err_cap,"HTTP request URL is too long");goto done;
  }
  (void)curl_easy_reset(curl);
#define SETOPT(option,value) do { \
  rc=curl_easy_setopt(curl,(option),(value)); \
  if(rc!=CURLE_OK){curl_slist_free_all(active_headers);set_error(err,err_cap,curl_easy_strerror(rc));goto done;} \
 } while(0)
  SETOPT(CURLOPT_URL,url);
  SETOPT(CURLOPT_HTTP_VERSION,(long)CURL_HTTP_VERSION_1_1);
  SETOPT(CURLOPT_PROTOCOLS,(long)CURLPROTO_HTTPS);
  SETOPT(CURLOPT_REDIR_PROTOCOLS,(long)CURLPROTO_HTTPS);
  SETOPT(CURLOPT_SSL_VERIFYPEER,1L);
  SETOPT(CURLOPT_SSL_VERIFYHOST,2L);
  SETOPT(CURLOPT_CAINFO,ca_file);
  SETOPT(CURLOPT_ERRORBUFFER,curl_error);
  SETOPT(CURLOPT_NOSIGNAL,1L);
  SETOPT(CURLOPT_USERAGENT,"UB820-External-Subtitles/1.0");
  SETOPT(CURLOPT_ACCEPT_ENCODING,"identity");
  SETOPT(CURLOPT_TIMEOUT_MS,(long)(req->timeout_ms?req->timeout_ms:15000u));
  SETOPT(CURLOPT_CONNECTTIMEOUT_MS,(long)(req->timeout_ms&&req->timeout_ms<10000u?req->timeout_ms:10000u));
  SETOPT(CURLOPT_WRITEFUNCTION,receive_body);
  SETOPT(CURLOPT_WRITEDATA,&body);
  SETOPT(CURLOPT_HEADERFUNCTION,receive_header);
  SETOPT(CURLOPT_HEADERDATA,&response_headers);
  SETOPT(CURLOPT_HTTPHEADER,active_headers);
  if(!strcmp(method,"POST")){
   SETOPT(CURLOPT_POST,1L);
   SETOPT(CURLOPT_POSTFIELDS,(const char *)(post_body?post_body:(const unsigned char *)""));
   SETOPT(CURLOPT_POSTFIELDSIZE,(long)post_len);
  }else SETOPT(CURLOPT_HTTPGET,1L);
  rc=curl_easy_perform(curl);
  if(rc==CURLE_OK)rc=curl_easy_getinfo(curl,CURLINFO_RESPONSE_CODE,&response_status);
  curl_slist_free_all(active_headers);
  if(rc!=CURLE_OK){
   if(body.failure==1)set_error(err,err_cap,"HTTP response body exceeds limit");
   else if(body.failure==2)set_error(err,err_cap,"cannot write HTTP response body");
   else set_error(err,err_cap,curl_error[0]?curl_error:curl_easy_strerror(rc));
   goto done;
  }
  *status=(int)response_status;
  if(response_status!=301&&response_status!=302&&response_status!=303&&
     response_status!=307&&response_status!=308){result=0;goto done;}
  if(redirects>=req->max_redirects||!response_headers.location[0]){
   set_error(err,err_cap,"HTTPS redirect limit reached or Location missing");goto done;
  }
  if(resolve_url(host,port,path,response_headers.location,next_host,sizeof(next_host),
                 next_port,sizeof(next_port),next_path,sizeof(next_path))){
   set_error(err,err_cap,"invalid or non-HTTPS redirect");goto done;
  }
  if(strcmp(host,next_host)||strcmp(port,next_port)){
   if(filtered_headers(raw_headers,filtered,sizeof(filtered))){
    set_error(err,err_cap,"cannot filter redirect headers");goto done;
   }
   raw_headers=filtered;
  }
  if(response_status==303||((response_status==301||response_status==302)&&!strcmp(method,"POST"))){
   method="GET";post_body=0;post_len=0;
  }
  snprintf(host,sizeof(host),"%s",next_host);
  snprintf(port,sizeof(port),"%s",next_port);
  snprintf(path,sizeof(path),"%s",next_path);
  redirects++;
 }
done:
 curl_easy_cleanup(curl);
 return result;
}
