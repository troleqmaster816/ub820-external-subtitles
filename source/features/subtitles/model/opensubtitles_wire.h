#ifndef UB_OPENSUBTITLES_WIRE_H
#define UB_OPENSUBTITLES_WIRE_H

#include <stdint.h>
#include <string.h>
#include "platform/bus/bus.h"
#include "features/subtitles/helper/opensubtitles.h"

#define UB_OS_REPLY_VERSION     1u
#define UB_OS_REPLY_HEADER      4u
#define UB_OS_REPLY_ERROR_MARKER 0xffu
#define UB_OS_ERROR_MESSAGE_BYTES 256u
#define UB_OS_WIRE_RELEASE_BYTES 56u
#define UB_OS_WIRE_FILENAME_BYTES 48u
#define UB_OS_REPLY_ROW         (4u + UB_OS_LANGUAGE_BYTES + UB_OS_WIRE_RELEASE_BYTES + UB_OS_WIRE_FILENAME_BYTES)
#define UB_OS_REPLY_MAX         (UB_OS_REPLY_HEADER + UB_OS_RESULTS_MAX * UB_OS_REPLY_ROW)
#define UB_OS_REPLY_ERROR_MAX   (UB_OS_REPLY_HEADER + UB_OS_ERROR_MESSAGE_BYTES)
_Static_assert(UB_OS_REPLY_MAX <= UB_BUS_BODY_MAX, "OpenSubtitles result reply must fit one bus frame");
#define UB_OS_LANG_PAGE_SIZE    32u
/* Language reply header: version, row count, page index, total rows, default language code (padded). */
#define UB_OS_LANG_REPLY_HEADER (4u + UB_OS_LANGUAGE_BYTES)
#define UB_OS_LANG_REPLY_ROW    (UB_OS_LANGUAGE_BYTES + UB_OS_LANGUAGE_NAME_BYTES)
#define UB_OS_LANG_REPLY_MAX    (UB_OS_LANG_REPLY_HEADER + UB_OS_LANG_PAGE_SIZE * UB_OS_LANG_REPLY_ROW)
#define UB_OS_E_EXISTS         -3001
#define UB_OS_E_STORAGE        -3002
#define UB_OS_E_DOWNLOAD       -3003
#define UB_OS_E_API_KEY        -3004
#define UB_OS_E_TOO_LARGE      -3005
#define UB_OS_E_NETWORK        -3006
#define UB_OS_E_TIME           -3007
#define UB_OS_E_AUTH           -3008
#define UB_OS_E_QUOTA          -3009
#define UB_OS_SEARCH_HEADER      2u
#define UB_OS_SEARCH_REQUEST_MAX (UB_OS_SEARCH_HEADER + UB_OS_LANGUAGE_BYTES + UB_OS_TITLE_BYTES)

static inline uint16_t ub_os_error_reply_put(uint8_t *out,size_t cap,const char *message){
 size_t len;
 if(!out||!message||!(len=strnlen(message,UB_OS_ERROR_MESSAGE_BYTES))||
    len>=UB_OS_ERROR_MESSAGE_BYTES||cap<UB_OS_REPLY_HEADER+len+1u)return 0;
 out[0]=UB_OS_REPLY_VERSION;out[1]=UB_OS_REPLY_ERROR_MARKER;out[2]=out[3]=0;
 memcpy(out+UB_OS_REPLY_HEADER,message,len+1u);
 return (uint16_t)(UB_OS_REPLY_HEADER+len+1u);
}

static inline void ub_os_reply_text_put(uint8_t *out,size_t cap,const char *text){
 size_t len;
 if(!out||!cap)return;
 memset(out,0,cap);
 if(!text)return;
 len=strnlen(text,cap);
 if(len>=cap)len=cap-1u;
 while(len&&(((unsigned char)text[len]&0xc0u)==0x80u))len--;
 memcpy(out,text,len);
}

static inline int ub_os_error_reply_get(const uint8_t *body,uint16_t len,char *message,size_t cap){
 size_t text_len;
 if(!body||len<UB_OS_REPLY_HEADER||body[0]!=UB_OS_REPLY_VERSION||
    body[1]!=UB_OS_REPLY_ERROR_MARKER)return 0;
 if(!message||!cap||body[2]||body[3]||len<=UB_OS_REPLY_HEADER||
    len>UB_OS_REPLY_ERROR_MAX||body[len-1])return -1;
 text_len=len-UB_OS_REPLY_HEADER-1u;
 if(!text_len||text_len>=cap||memchr(body+UB_OS_REPLY_HEADER,0,text_len))return -1;
 memcpy(message,body+UB_OS_REPLY_HEADER,text_len);
 message[text_len]=0;
 return 1;
}

static inline uint16_t ub_os_search_put(uint8_t *out, const char *title, const char *language) {
 size_t tn, ln;
 if (!out || !title || !language ||
     !(tn = strnlen(title, UB_OS_TITLE_BYTES)) || tn >= UB_OS_TITLE_BYTES ||
     !(ln = strnlen(language, UB_OS_LANGUAGE_BYTES)) || ln >= UB_OS_LANGUAGE_BYTES) return 0;
 out[0] = (uint8_t)ln;
 out[1] = (uint8_t)tn;
 memcpy(out + UB_OS_SEARCH_HEADER, language, ln);
 memcpy(out + UB_OS_SEARCH_HEADER + ln, title, tn);
 return (uint16_t)(UB_OS_SEARCH_HEADER + ln + tn);
}

static inline int ub_os_search_get(const uint8_t *body, uint16_t len, char *title, size_t title_cap,
                                   char *language, size_t language_cap) {
 unsigned ln, tn;
 if (!body || !title || !title_cap || !language || !language_cap || len < UB_OS_SEARCH_HEADER) return -1;
 ln = body[0]; tn = body[1];
 if (!ln || ln >= language_cap || ln >= UB_OS_LANGUAGE_BYTES || !tn || tn >= title_cap ||
     tn >= UB_OS_TITLE_BYTES || len != UB_OS_SEARCH_HEADER + ln + tn) return -1;
 memcpy(language, body + UB_OS_SEARCH_HEADER, ln); language[ln] = 0;
 memcpy(title, body + UB_OS_SEARCH_HEADER + ln, tn); title[tn] = 0;
 for (unsigned i = 0; i < ln; i++) {
  unsigned char c = (unsigned char)language[i];
  if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return -1;
 }
 for (unsigned i = 0; i < tn; i++) if (body[UB_OS_SEARCH_HEADER + ln + i] < 0x20) return -1;
 return 0;
}

static inline uint16_t ub_os_reply_put(uint8_t *out, const struct ub_os_result *results, unsigned count) {
 if (!out || (!results && count) || count > UB_OS_RESULTS_MAX) return 0;
 out[0] = UB_OS_REPLY_VERSION;
 out[1] = (uint8_t)count;
 out[2] = out[3] = 0;
 for (unsigned i = 0; i < count; i++) {
  uint8_t *row = out + UB_OS_REPLY_HEADER + i * UB_OS_REPLY_ROW;
  ub_bus_put32(row, results[i].file_id);
  memcpy(row + 4, results[i].language, UB_OS_LANGUAGE_BYTES);
  ub_os_reply_text_put(row + 4 + UB_OS_LANGUAGE_BYTES,UB_OS_WIRE_RELEASE_BYTES,results[i].release);
  ub_os_reply_text_put(row + 4 + UB_OS_LANGUAGE_BYTES + UB_OS_WIRE_RELEASE_BYTES,
                       UB_OS_WIRE_FILENAME_BYTES,results[i].file_name);
 }
 return (uint16_t)(UB_OS_REPLY_HEADER + count * UB_OS_REPLY_ROW);
}

static inline int ub_os_reply_get(const uint8_t *body, uint16_t len, struct ub_os_result *results,
                                  unsigned cap, unsigned *count) {
 unsigned n;
 if (count) *count = 0;
 if (!body || !results || !count || cap > UB_OS_RESULTS_MAX || len < UB_OS_REPLY_HEADER ||
     body[0] != UB_OS_REPLY_VERSION || body[2] || body[3]) return -1;
 n = body[1];
 if (n > cap || len != UB_OS_REPLY_HEADER + n * UB_OS_REPLY_ROW) return -1;
 for (unsigned i = 0; i < n; i++) {
  const uint8_t *row = body + UB_OS_REPLY_HEADER + i * UB_OS_REPLY_ROW;
  memset(&results[i],0,sizeof results[i]);
  results[i].file_id = ub_bus_get32(row);
  memcpy(results[i].language, row + 4, UB_OS_LANGUAGE_BYTES);
  memcpy(results[i].release,row + 4 + UB_OS_LANGUAGE_BYTES,UB_OS_WIRE_RELEASE_BYTES);
  memcpy(results[i].file_name,row + 4 + UB_OS_LANGUAGE_BYTES + UB_OS_WIRE_RELEASE_BYTES,
         UB_OS_WIRE_FILENAME_BYTES);
  results[i].language[UB_OS_LANGUAGE_BYTES - 1u] = 0;
  results[i].release[UB_OS_WIRE_RELEASE_BYTES] = 0;
  results[i].file_name[UB_OS_WIRE_FILENAME_BYTES] = 0;
  if (!results[i].file_id) return -1;
 }
 *count = n;
 return 0;
}

static inline uint16_t ub_os_lang_reply_put(uint8_t *out, unsigned page,
                                            const struct ub_os_language *languages,
                                            unsigned count, unsigned total, const char *default_language) {
 unsigned first = page * UB_OS_LANG_PAGE_SIZE;
 unsigned n = first < total ? total - first : 0;
 size_t default_len;
 if (n > UB_OS_LANG_PAGE_SIZE) n = UB_OS_LANG_PAGE_SIZE;
 if (!out || (!languages && n) || !default_language || total > count || total > UB_OS_LANGUAGES_MAX ||
     !(default_len = strnlen(default_language, UB_OS_LANGUAGE_BYTES)) || default_len >= UB_OS_LANGUAGE_BYTES) return 0;
 memset(out, 0, UB_OS_LANG_REPLY_HEADER);
 out[0] = UB_OS_REPLY_VERSION;
 out[1] = (uint8_t)n;
 out[2] = (uint8_t)page;
 out[3] = (uint8_t)total;
 if (total && page >= (total + UB_OS_LANG_PAGE_SIZE - 1u) / UB_OS_LANG_PAGE_SIZE) return 0;
 memcpy(out + 4, default_language, default_len);
 if (first + n > count) return 0;
 for (unsigned i = 0; i < n; i++) {
  uint8_t *row = out + UB_OS_LANG_REPLY_HEADER + i * UB_OS_LANG_REPLY_ROW;
  memcpy(row, languages[first + i].code, UB_OS_LANGUAGE_BYTES);
  memcpy(row + UB_OS_LANGUAGE_BYTES, languages[first + i].name, UB_OS_LANGUAGE_NAME_BYTES);
 }
 return (uint16_t)(UB_OS_LANG_REPLY_HEADER + n * UB_OS_LANG_REPLY_ROW);
}

static inline int ub_os_lang_reply_get(const uint8_t *body, uint16_t len, unsigned expected_page,
                                       struct ub_os_language *languages, unsigned cap, unsigned *count,
                                       unsigned *pages, unsigned *total_out, char *default_language,
                                       size_t default_cap) {
 unsigned n, default_len=0, total;
 if (count) *count = 0;
 if (pages) *pages = 0;
 if (total_out) *total_out = 0;
 if (!body || !languages || !count || !pages || !total_out || !default_language || !default_cap ||
     cap < UB_OS_LANG_PAGE_SIZE ||
     len < UB_OS_LANG_REPLY_HEADER || body[0] != UB_OS_REPLY_VERSION ||
     body[2] != expected_page || body[3] > UB_OS_LANGUAGES_MAX)
  return -1;
 total=body[3];
 while (default_len < UB_OS_LANGUAGE_BYTES && body[4u + default_len]) {
  unsigned char c=body[4u + default_len];
  if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return -1;
  default_len++;
 }
 if (!default_len || default_len >= default_cap) return -1;
 for (unsigned i=default_len;i<UB_OS_LANGUAGE_BYTES;i++) if (body[4u+i]) return -1;
 memcpy(default_language,body+4,default_len);default_language[default_len]=0;
 n = body[1];
 if (n > UB_OS_LANG_PAGE_SIZE || len != UB_OS_LANG_REPLY_HEADER + n * UB_OS_LANG_REPLY_ROW) return -1;
 if (total) {
  unsigned page_count=(total + UB_OS_LANG_PAGE_SIZE - 1u) / UB_OS_LANG_PAGE_SIZE;
  unsigned first=expected_page*UB_OS_LANG_PAGE_SIZE;
  unsigned expected_count=expected_page<page_count?total-first:0;
  if(expected_count>UB_OS_LANG_PAGE_SIZE)expected_count=UB_OS_LANG_PAGE_SIZE;
  if(expected_page>=page_count||n!=expected_count)return -1;
  *pages=page_count;
 } else {
  if(expected_page||n)return -1;
  *pages=0;
 }
 for (unsigned i = 0; i < n; i++) {
  const uint8_t *row = body + UB_OS_LANG_REPLY_HEADER + i * UB_OS_LANG_REPLY_ROW;
  memcpy(languages[i].code, row, UB_OS_LANGUAGE_BYTES);
  memcpy(languages[i].name, row + UB_OS_LANGUAGE_BYTES, UB_OS_LANGUAGE_NAME_BYTES);
  languages[i].code[UB_OS_LANGUAGE_BYTES - 1u] = 0;
  languages[i].name[UB_OS_LANGUAGE_NAME_BYTES - 1u] = 0;
 }
 *count = n;
 *total_out = total;
 return 0;
}

#endif
