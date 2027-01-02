#define _GNU_SOURCE
#include "features/subtitles/helper/opensubtitles.h"
#include "generated/build_info.h"

#include "features/subtitles/helper/http.h"

#define JSMN_STATIC
#include "lib/jsmn/jsmn.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define UB_OS_TOKEN_MAX 8192u
#define UB_OS_LOGIN_TOKEN_BYTES 900u
#define UB_OS_CREDENTIAL_MAX 256u
#define UB_OS_API_HOST "api.opensubtitles.com"

static int response_message_fd(int fd,char *out,size_t cap);
static void api_http_error(int fd,const char *request,int status,char *err,size_t err_cap);

static int parse_json(const char *json, size_t len, jsmntok_t *tokens, unsigned cap, int *count) {
 jsmn_parser parser;
 if (!json || !len || len > UB_OS_SEARCH_BODY_MAX) return -1;
 jsmn_init(&parser);
 *count = jsmn_parse(&parser, json, len, tokens, cap);
 return *count < 1 ? -1 : 0;
}

static int token_after(const jsmntok_t *tokens, int count, int at) {
 int end;
 if (at < 0 || at >= count) return count;
 end = tokens[at].end;
 for (at++; at < count && tokens[at].start < end; at++) {}
 return at;
}

static int token_is(const char *json, const jsmntok_t *token, const char *text) {
 size_t n = strlen(text);
 return token->type == JSMN_STRING && token->end >= token->start &&
        (size_t)(token->end - token->start) == n && !memcmp(json + token->start, text, n);
}

static int object_value(const char *json, const jsmntok_t *tokens, int count, int object, const char *key) {
 int at;
 if (object < 0 || object >= count || tokens[object].type != JSMN_OBJECT) return -1;
 at = object + 1;
 while (at < count && tokens[at].start < tokens[object].end) {
  int value = at + 1;
  if (value >= count) return -1;
  if (token_is(json, &tokens[at], key)) return value;
  at = token_after(tokens, count, value);
 }
 return -1;
}

static int hex4(const char *s, uint32_t *value) {
 uint32_t v = 0;
 for (unsigned i = 0; i < 4; i++) {
  unsigned char c = (unsigned char)s[i];
  unsigned d;
  if (c >= '0' && c <= '9') d = c - '0';
  else if (c >= 'a' && c <= 'f') d = c - 'a' + 10u;
  else if (c >= 'A' && c <= 'F') d = c - 'A' + 10u;
  else return -1;
  v = (v << 4) | d;
 }
 *value = v;
 return 0;
}

static int append_utf8(char *out, size_t cap, size_t *used, uint32_t cp) {
 unsigned char bytes[4];
 unsigned n;
 if (!cp || cp < 0x20 || (cp >= 0x7f && cp < 0xa0)) cp = ' ';
 if (cp <= 0x7f) { bytes[0] = (unsigned char)cp; n = 1; }
 else if (cp <= 0x7ff) {
  bytes[0] = (unsigned char)(0xc0 | (cp >> 6));
  bytes[1] = (unsigned char)(0x80 | (cp & 0x3f)); n = 2;
 } else if (cp <= 0xffff) {
  bytes[0] = (unsigned char)(0xe0 | (cp >> 12));
  bytes[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3f));
  bytes[2] = (unsigned char)(0x80 | (cp & 0x3f)); n = 3;
 } else if (cp <= 0x10ffff) {
  bytes[0] = (unsigned char)(0xf0 | (cp >> 18));
  bytes[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3f));
  bytes[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3f));
  bytes[3] = (unsigned char)(0x80 | (cp & 0x3f)); n = 4;
 } else return -1;
 if (*used + n >= cap) return 1;
 memcpy(out + *used, bytes, n);
 *used += n;
 return 0;
}

static int json_string(const char *json, const jsmntok_t *token, char *out, size_t cap) {
 size_t used = 0;
 int truncated = 0;
 if (token->type != JSMN_STRING || token->start < 0 || token->end < token->start || !cap) return -1;
 for (int i = token->start; i < token->end; i++) {
  unsigned char c = (unsigned char)json[i];
  uint32_t cp = c;
  if (c >= 0x80) {
   unsigned n = c >= 0xf0 ? 4u : c >= 0xe0 ? 3u : c >= 0xc2 ? 2u : 0u;
   uint32_t min = n == 2 ? 0x80u : n == 3 ? 0x800u : n == 4 ? 0x10000u : 0u;
   if (!n || (size_t)(token->end - i) < n) return -1;
   for (unsigned j = 1; j < n; j++) if (((unsigned char)json[i + (int)j] & 0xc0) != 0x80) return -1;
   cp = c & (n == 2 ? 0x1fu : n == 3 ? 0x0fu : 0x07u);
   for (unsigned j = 1; j < n; j++) cp = (cp << 6) | ((unsigned char)json[i + (int)j] & 0x3fu);
   if (cp < min || cp > 0x10ffffu || (cp >= 0xd800u && cp <= 0xdfffu)) return -1;
   if (!truncated) {
    if (used + n >= cap) truncated = 1;
    else { memcpy(out + used, json + i, n); used += n; }
   }
   i += (int)n - 1;
   continue;
  }
  if (c == '\\') {
   if (++i >= token->end) return -1;
   switch (json[i]) {
   case '"': cp = '"'; break;
   case '\\': cp = '\\'; break;
   case '/': cp = '/'; break;
   case 'b': cp = ' '; break;
   case 'f': case 'n': case 'r': case 't': cp = ' '; break;
   case 'u': {
    uint32_t hi;
    if (i + 4 >= token->end || hex4(json + i + 1, &hi)) return -1;
    i += 4;
    if (hi >= 0xd800 && hi <= 0xdbff) {
     uint32_t lo;
     if (i + 6 >= token->end || json[i + 1] != '\\' || json[i + 2] != 'u' ||
         hex4(json + i + 3, &lo) || lo < 0xdc00 || lo > 0xdfff) return -1;
     cp = 0x10000 + ((hi - 0xd800) << 10) + (lo - 0xdc00);
     i += 6;
    } else if (hi >= 0xdc00 && hi <= 0xdfff) return -1;
    else cp = hi;
    break;
   }
   default: return -1;
   }
  }
  if (!truncated) {
   int rc = append_utf8(out, cap, &used, cp);
   if (rc < 0) return -1;
   if (rc > 0) truncated = 1;
  }
 }
 out[used] = 0;
 return 0;
}

static int object_string(const char *json, const jsmntok_t *tokens, int count,
                         int object, const char *key, char *out, size_t cap) {
 int value = object_value(json, tokens, count, object, key);
 return value < 0 ? -1 : json_string(json, &tokens[value], out, cap);
}

static int token_u32(const char *json, const jsmntok_t *token, uint32_t *out) {
 uint32_t value = 0;
 if (token->type != JSMN_PRIMITIVE || token->start < 0 || token->end <= token->start) return -1;
 for (int i = token->start; i < token->end; i++) {
  unsigned char c = (unsigned char)json[i];
  if (c < '0' || c > '9' || value > (INT32_MAX - (c - '0')) / 10u) return -1;
  value = value * 10u + (uint32_t)(c - '0');
 }
 if (!value) return -1;
 *out = value;
 return 0;
}

static int copy_result(const char *json, const jsmntok_t *tokens, int count, int row,
                       struct ub_os_result *out) {
 int attrs = object_value(json, tokens, count, row, "attributes");
 int files = object_value(json, tokens, count, attrs, "files");
 int first_file;
 int id;
 if (attrs < 0 || files < 0 || tokens[files].type != JSMN_ARRAY || files + 1 >= count) return -1;
 first_file = files + 1;
 if (tokens[first_file].type != JSMN_OBJECT) return -1;
 id = object_value(json, tokens, count, first_file, "file_id");
 if (id < 0 || token_u32(json, &tokens[id], &out->file_id) ||
     object_string(json, tokens, count, attrs, "language", out->language, sizeof out->language) ||
     object_string(json, tokens, count, first_file, "file_name", out->file_name, sizeof out->file_name)) return -1;
 if (object_string(json, tokens, count, attrs, "release", out->release, sizeof out->release) ||
     !out->release[0]) {
  int details = object_value(json, tokens, count, attrs, "feature_details");
  if (details < 0 || object_string(json, tokens, count, details, "title", out->release, sizeof out->release))
   snprintf(out->release, sizeof out->release, "%s", out->file_name);
 }
 return 0;
}

int ub_os_search_parse(const char *json, size_t json_len, struct ub_os_result *results,
                       unsigned results_cap, unsigned *count) {
 static jsmntok_t tokens[UB_OS_TOKEN_MAX];
 int token_count, data, at;
 unsigned used = 0;
 if (count) *count = 0;
 if (!results || !count || !results_cap || results_cap > UB_OS_RESULTS_MAX ||
     parse_json(json, json_len, tokens, UB_OS_TOKEN_MAX, &token_count) ||
     tokens[0].type != JSMN_OBJECT) return -1;
 data = object_value(json, tokens, token_count, 0, "data");
 if (data < 0 || tokens[data].type != JSMN_ARRAY) return -1;
 at = data + 1;
 while (at < token_count && tokens[at].start < tokens[data].end && used < results_cap) {
  struct ub_os_result candidate;
  int duplicate = 0;
  memset(&candidate, 0, sizeof candidate);
  if (tokens[at].type == JSMN_OBJECT && !copy_result(json, tokens, token_count, at, &candidate)) {
   for (unsigned i = 0; i < used; i++) if (results[i].file_id == candidate.file_id) duplicate = 1;
   if (!duplicate) results[used++] = candidate;
  }
  at = token_after(tokens, token_count, at);
 }
 *count = used;
 return 0;
}

static int language_code_ok(const char *language);

int ub_os_languages_parse(const char *json, size_t json_len, struct ub_os_language *languages,
                          unsigned languages_cap, unsigned *count) {
 static jsmntok_t tokens[UB_OS_TOKEN_MAX];
 int token_count, data, at;
 unsigned used = 0;
 if (count) *count = 0;
 if (!languages || !count || !languages_cap || languages_cap > UB_OS_LANGUAGES_MAX ||
     !json || json_len > UB_OS_LANGUAGES_BODY_MAX ||
     parse_json(json, json_len, tokens, UB_OS_TOKEN_MAX, &token_count) ||
     tokens[0].type != JSMN_OBJECT) return -1;
 data = object_value(json, tokens, token_count, 0, "data");
 if (data < 0 || tokens[data].type != JSMN_ARRAY) return -1;
 at = data + 1;
 while (at < token_count && tokens[at].start < tokens[data].end && used < languages_cap) {
  struct ub_os_language item;
  int duplicate = 0;
  memset(&item, 0, sizeof item);
  if (tokens[at].type == JSMN_OBJECT &&
      !object_string(json, tokens, token_count, at, "language_code", item.code, sizeof item.code) &&
      !object_string(json, tokens, token_count, at, "language_name", item.name, sizeof item.name) &&
      language_code_ok(item.code) && item.name[0]) {
   for (unsigned i = 0; i < used; i++) if (!strcmp(languages[i].code, item.code)) duplicate = 1;
   if (!duplicate) languages[used++] = item;
  }
  at = token_after(tokens, token_count, at);
 }
 *count = used;
 return used ? 0 : -1;
}

static void set_error(char *err, size_t cap, const char *message) {
 if (err && cap) snprintf(err, cap, "%s", message);
}

static int api_headers(const char *api_key, const char *bearer, char *headers, size_t cap, int json) {
 int n;
 if (!api_key || !api_key[0]) return -1;
 n = snprintf(headers, cap, "Api-Key: %s\r\nUser-Agent: UB820 Helper v%s\r\nAccept: application/json\r\n%s%s%s%s",
              api_key, UB_HELPER_VERSION,
              json ? "Content-Type: application/json\r\n" : "",
              bearer && bearer[0] ? "Authorization: Bearer " : "",
              bearer && bearer[0] ? bearer : "",
              bearer && bearer[0] ? "\r\n" : "");
 return n < 0 || (size_t)n >= cap ? -1 : 0;
}

static int json_append_string(char *out,size_t cap,size_t *used,const char *value){
 size_t len;
 if(!out||!used||!value||!(len=strnlen(value,UB_OS_CREDENTIAL_MAX+1u))||
    len>UB_OS_CREDENTIAL_MAX||*used>=cap)return -1;
 out[(*used)++]='"';
 for(size_t i=0;i<len;i++){
  unsigned char c=(unsigned char)value[i];
  if(c<0x20u||c==0x7fu)return -1;
  if(c=='"'||c=='\\'){
   if(*used+2u>=cap)return -1;
   out[(*used)++]='\\';out[(*used)++]=(char)c;
  }else{
   if(*used+1u>=cap)return -1;
   out[(*used)++]=(char)c;
  }
 }
 if(*used+1u>=cap)return -1;
 out[(*used)++]='"';out[*used]=0;
 return 0;
}

static int opensubtitles_login(const char *api_key,const char *username,const char *password,
                               char *token,size_t token_cap,char *err,size_t err_cap){
 static jsmntok_t tokens[2048];
 struct ub_http_req req={0};
 char headers[416],body[1200];
 FILE *tmp;
 size_t used=0,got;
 int status=0,token_count,n;
 long response_len;
 if(!username||!username[0]||!password||!password[0]){
  set_error(err,err_cap,"OpenSubtitles username and password must both be set");
  return -1;
 }
 if(api_headers(api_key,0,headers,sizeof headers,1)||
    json_append_string(body,sizeof body,&used,username)){
  set_error(err,err_cap,"OpenSubtitles account credentials are invalid");
  return -1;
 }
 n=snprintf(body+used,sizeof body-used,",\"password\":");
 if(n<0||(size_t)n>=sizeof body-used){set_error(err,err_cap,"OpenSubtitles login request is too large");return -1;}
 used+=(size_t)n;
 if(json_append_string(body,sizeof body,&used,password)||used+2u>sizeof body){
  set_error(err,err_cap,"OpenSubtitles account credentials are invalid");
  return -1;
 }
 body[used++]='}';body[used]=0;
 {
  char prefixed[1200];
  n=snprintf(prefixed,sizeof prefixed,"{\"username\":%s",body);
  if(n<0||(size_t)n>=sizeof prefixed){set_error(err,err_cap,"OpenSubtitles login request is too large");return -1;}
  memcpy(body,prefixed,(size_t)n+1u);
 }
 if(!(tmp=tmpfile())){set_error(err,err_cap,"Cannot prepare the OpenSubtitles login request");return -1;}
 req.method="POST";req.host=UB_OS_API_HOST;req.port="443";req.path="/api/v1/login";
 req.extra_headers=headers;req.body=(const unsigned char *)body;req.body_len=strlen(body);
 req.out_fd=fileno(tmp);req.timeout_ms=15000;req.max_body=64u*1024u;req.max_redirects=2;
 if(ub_http_request(&req,&status,err,err_cap)){fclose(tmp);return -1;}
 if(status!=200){
  fclose(tmp);
  if(err&&err_cap)snprintf(err,err_cap,"OpenSubtitles account login returned HTTP %d",status);
  return -1;
 }
 if(fseek(tmp,0,SEEK_END)||(response_len=ftell(tmp))<=0||
    response_len>64L*1024L||fseek(tmp,0,SEEK_SET)){
  fclose(tmp);set_error(err,err_cap,"OpenSubtitles returned an invalid login response");return -1;
 }
 got=(size_t)response_len;
 {
  char *json=malloc(got+1u);
  if(!json){fclose(tmp);set_error(err,err_cap,"Not enough memory for the OpenSubtitles login response");return -1;}
  if(fread(json,1,got,tmp)!=got){
   free(json);fclose(tmp);set_error(err,err_cap,"Incomplete OpenSubtitles login response");return -1;
  }
  fclose(tmp);json[got]=0;
  if(parse_json(json,got,tokens,sizeof tokens/sizeof tokens[0],&token_count)||
     object_string(json,tokens,token_count,0,"token",token,token_cap)){
   free(json);set_error(err,err_cap,"OpenSubtitles returned an invalid login token");return -1;
  }
  free(json);
 }
 for(size_t i=0;token[i];i++){
  unsigned char c=(unsigned char)token[i];
  if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||
       c=='.'||c=='_'||c=='-')){
   token[0]=0;set_error(err,err_cap,"OpenSubtitles returned an invalid login token");return -1;
  }
 }
 if(!token[0]){set_error(err,err_cap,"OpenSubtitles returned an empty login token");return -1;}
 return 0;
}

static int url_encode_title(const char *title, char *out, size_t cap) {
 static const char hex[] = "0123456789ABCDEF";
 size_t used = 0;
 if (!title || !title[0] || strnlen(title, UB_OS_TITLE_BYTES) >= UB_OS_TITLE_BYTES || !cap) return -1;
 for (size_t i = 0; title[i]; i++) {
  unsigned char c = (unsigned char)title[i];
  if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + ('a' - 'A'));
  if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
      c == '-' || c == '_' || c == '.' || c == '~') {
   if (used + 1 >= cap) return -1;
   out[used++] = (char)c;
  } else {
   if (used + 3 >= cap) return -1;
   out[used++] = '%'; out[used++] = hex[c >> 4]; out[used++] = hex[c & 15];
  }
 }
 out[used] = 0;
 return 0;
}

static int language_code_ok(const char *language) {
 size_t n;
 if (!language || !(n = strnlen(language, UB_OS_LANGUAGE_BYTES)) || n >= UB_OS_LANGUAGE_BYTES) return 0;
 for (size_t i = 0; i < n; i++) {
  unsigned char c = (unsigned char)language[i];
  if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return 0;
 }
 return 1;
}

int ub_os_search(const char *api_key, const char *title, const char *language, int out_fd,
                 char *err, size_t err_cap) {
 struct ub_http_req req = {0};
 char headers[416], encoded[UB_OS_TITLE_BYTES * 3u], path[512];
 int status = 0, path_len;
 if (!language_code_ok(language) || api_headers(api_key,0,headers,sizeof headers,0) ||
     url_encode_title(title, encoded, sizeof encoded) ||
     (path_len = snprintf(path, sizeof path, "/api/v1/subtitles?languages=%s&query=%s&type=movie",
                          language, encoded)) < 0 ||
     path_len >= (int)sizeof path) {
  set_error(err, err_cap, "API key or search title is invalid");
  return -1;
 }
 req.method = "GET"; req.host = UB_OS_API_HOST; req.port = "443"; req.path = path;
 req.extra_headers = headers; req.out_fd = out_fd; req.timeout_ms = 15000;
 req.max_body = UB_OS_SEARCH_BODY_MAX; req.max_redirects = 2;
 if (ub_http_request(&req, &status, err, err_cap)) return -1;
 if (status != 200) {
  api_http_error(out_fd,"search",status,err,err_cap);
  return -1;
 }
 return 0;
}

int ub_os_languages(const char *api_key, int out_fd, char *err, size_t err_cap) {
 struct ub_http_req req = {0};
 char headers[416];
 int status = 0;
 if (api_headers(api_key,0,headers,sizeof headers,0)) {
  set_error(err, err_cap, "API key is invalid");
  return -1;
 }
 req.method = "GET"; req.host = UB_OS_API_HOST; req.port = "443"; req.path = "/api/v1/infos/languages";
 req.extra_headers = headers; req.out_fd = out_fd; req.timeout_ms = 15000;
 req.max_body = UB_OS_LANGUAGES_BODY_MAX; req.max_redirects = 2;
 if (ub_http_request(&req, &status, err, err_cap)) return -1;
 if (status != 200) {
  api_http_error(out_fd,"language list",status,err,err_cap);
  return -1;
 }
 return 0;
}

static int download_path(const char *url, char *host_out, size_t host_cap,
                         char *path, size_t cap) {
 static const char prefix[] = "https://";
 static const char *const allowed_hosts[] = {
  "dl.opensubtitles.com", "www.opensubtitles.com"
 };
 const char *authority, *end;
 size_t authority_len, path_len;
 if (strncmp(url, prefix, sizeof prefix - 1)) return -1;
 authority = url + sizeof prefix - 1;
 end = strpbrk(authority, "/?#");
 if (!end || *end != '/') return -1;
 authority_len = (size_t)(end - authority);
 for (size_t i = 0; i < sizeof allowed_hosts / sizeof allowed_hosts[0]; i++) {
  size_t host_len = strlen(allowed_hosts[i]);
  if ((authority_len == host_len && !memcmp(authority, allowed_hosts[i], host_len)) ||
      (authority_len == host_len + 4u && !memcmp(authority, allowed_hosts[i], host_len) &&
       !memcmp(authority + host_len, ":443", 4))) {
   if (host_len >= host_cap) return -1;
   memcpy(host_out, allowed_hosts[i], host_len + 1u);
   path_len = strlen(end);
   if (path_len >= cap || memchr(end, '#', path_len)) return -1;
   memcpy(path, end, path_len + 1u);
   return 0;
  }
 }
 return -1;
}

static int response_message(FILE *response,char *out,size_t cap){
 static jsmntok_t tokens[2048];
 long len;
 size_t got;
 int count,rc=-1;
 char *json;
 if(fseek(response,0,SEEK_END)||(len=ftell(response))<=0||
    len>64L*1024L||fseek(response,0,SEEK_SET))return -1;
 got=(size_t)len;
 json=malloc(got+1u);
 if(!json)return -1;
 if(fread(json,1,got,response)==got){
  json[got]=0;
  if(!parse_json(json,got,tokens,sizeof tokens/sizeof tokens[0],&count))
   rc=object_string(json,tokens,count,0,"message",out,cap);
 }
 free(json);
 if(fseek(response,0,SEEK_SET))return -1;
 return rc;
}

static int response_message_fd(int fd,char *out,size_t cap){
 int copy=dup(fd);
 FILE *response;
 int rc;
 if(copy<0)return -1;
 response=fdopen(copy,"r");
 if(!response){close(copy);return -1;}
 rc=response_message(response,out,cap);
 fclose(response);
 return rc;
}

static void api_http_error(int fd,const char *request,int status,char *err,size_t err_cap){
 char message[192]={0};
 if(!err||!err_cap)return;
 if(!response_message_fd(fd,message,sizeof message)&&message[0])
  snprintf(err,err_cap,"OpenSubtitles %s returned HTTP %d: %s",request,status,message);
 else
  snprintf(err,err_cap,"OpenSubtitles %s returned HTTP %d",request,status);
}

static int download_link(const char *api_key,const char *bearer,uint32_t file_id,
                         char *path,size_t cap,char *host,size_t host_cap,
                         char *err,size_t err_cap) {
 static jsmntok_t tokens[2048];
 struct ub_http_req req = {0};
 char headers[1600], body[128], link[2048], message[256]={0};
 FILE *tmp;
 int status = 0, token_count, have_message;
 long response_len;
 size_t got;
 if (!file_id || api_headers(api_key,bearer,headers,sizeof headers,1)) {
  set_error(err, err_cap, "API key or file id is invalid");
  return -1;
 }
 int n = snprintf(body, sizeof body, "{\"file_id\":%u,\"sub_format\":\"srt\"}", file_id);
 if (n < 0 || (size_t)n >= sizeof body || !(tmp = tmpfile())) {
  set_error(err, err_cap, "Cannot prepare the OpenSubtitles download request");
  return -1;
 }
 req.method = "POST"; req.host = UB_OS_API_HOST; req.port = "443"; req.path = "/api/v1/download";
 req.extra_headers = headers; req.body = (const unsigned char *)body; req.body_len = (size_t)n;
 req.out_fd = fileno(tmp); req.timeout_ms = 15000; req.max_body = 64u * 1024u; req.max_redirects = 2;
 if (ub_http_request(&req, &status, err, err_cap)) {
  fclose(tmp);
  return -1;
 }
 have_message=!response_message(tmp,message,sizeof message);
 if(have_message&&strstr(message,"You have downloaded your allowed")&&
    strstr(message,"subtitles for 24h")){
  fclose(tmp);
  if(err&&err_cap)snprintf(err,err_cap,"OpenSubtitles anonymous download quota reached: %s",message);
  return -1;
 }
 if (status != 200) {
  fclose(tmp);
  if(err&&err_cap){
   if(have_message)snprintf(err,err_cap,"OpenSubtitles download API returned HTTP %d: %s",status,message);
   else snprintf(err,err_cap,"OpenSubtitles download API returned HTTP %d",status);
  }
  return -1;
 }
 if (fseek(tmp, 0, SEEK_END) || (response_len = ftell(tmp)) <= 0 ||
     response_len > 64L * 1024L || fseek(tmp, 0, SEEK_SET)) {
  fclose(tmp);
  set_error(err, err_cap, "OpenSubtitles returned an invalid download response");
  return -1;
 }
 got = (size_t)response_len;
 char *json = malloc(got + 1);
 if (!json) { fclose(tmp); set_error(err, err_cap, "Not enough memory for the download response"); return -1; }
 if (fread(json, 1, got, tmp) != got) { free(json); fclose(tmp); set_error(err, err_cap, "Incomplete download response"); return -1; }
 fclose(tmp);
 json[got] = 0;
 if (parse_json(json, got, tokens, sizeof tokens / sizeof tokens[0], &token_count) ||
     object_string(json, tokens, token_count, 0, "link", link, sizeof link) ||
     download_path(link, host, host_cap, path, cap)) {
  free(json); set_error(err, err_cap, "OpenSubtitles returned an unsupported download URL"); return -1;
 }
 free(json);
 return 0;
}

int ub_os_download(const char *api_key,const char *username,const char *password,
                   uint32_t file_id,int out_fd,char *err,size_t err_cap) {
 struct ub_http_req req = {0};
 char path[2048],host[64],token[UB_OS_LOGIN_TOKEN_BYTES]={0};
 int status = 0;
 int has_username=username&&username[0],has_password=password&&password[0];
 if(has_username!=has_password){
  set_error(err,err_cap,"OpenSubtitles username and password must both be set");
  return -1;
 }
 if(has_username&&opensubtitles_login(api_key,username,password,token,sizeof token,err,err_cap)){
  memset(token,0,sizeof token);return -1;
 }
 if(download_link(api_key,has_username?token:0,file_id,path,sizeof path,host,sizeof host,err,err_cap)){
  memset(token,0,sizeof token);return -1;
 }
 memset(token,0,sizeof token);
 req.method = "GET"; req.host = host; req.port = "443"; req.path = path;
 req.out_fd = out_fd; req.timeout_ms = 20000;
 req.max_body = UB_OS_SUBTITLE_MAX; req.max_redirects = 2;
 if (ub_http_request(&req, &status, err, err_cap)) return -1;
 if (status != 200) {
  if (err && err_cap)
   snprintf(err, err_cap, "OpenSubtitles subtitle download returned HTTP %d", status);
  return -1;
 }
 return 0;
}
