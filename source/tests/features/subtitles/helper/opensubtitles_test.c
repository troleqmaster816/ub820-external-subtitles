#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "features/subtitles/helper/opensubtitles.h"
#include "features/subtitles/helper/http.h"
#include "features/subtitles/helper/time_sync.h"
#include "features/subtitles/model/opensubtitles_wire.h"
#include "platform/store/ufs_abi.h"
#include "generated/build_info.h"

static void put_be32(uint8_t *p, uint32_t value) {
 p[0] = (uint8_t)(value >> 24);
 p[1] = (uint8_t)(value >> 16);
 p[2] = (uint8_t)(value >> 8);
 p[3] = (uint8_t)value;
}

static int mock_http;
static int mock_status;
static const char *mock_error;
static const char *expected_host = "api.opensubtitles.com";
static const char *expected_method;
static const char *expected_path;
static const char *expected_header;
static const char *mock_response_body;
static const char *mock_api_error_body;
static unsigned mock_download_phase;
static int mock_auth_flow;
static int mock_get_status;
static const char *mock_get_error;
static const char mock_login_response[]="{\"token\":\"jwt_test_token\"}";
static const char mock_download_link_response[]=
 "{\"link\":\"https://dl.opensubtitles.com/en/download/test.srt\"}";

int ub_http_request(const struct ub_http_req *req, int *status, char *err, size_t errlen) {
 assert(req);
 assert(!strcmp(req->port, "443"));
 if(!strcmp(req->host,"api.opensubtitles.com"))
  assert(strstr(req->extra_headers,"User-Agent: UB820 Helper v" UB_HELPER_VERSION));
 if(mock_auth_flow){
  if(mock_download_phase==0){
   assert(!strcmp(req->host,"api.opensubtitles.com"));
   assert(!strcmp(req->method,"POST")&&!strcmp(req->path,"/api/v1/login"));
   assert(strstr(req->extra_headers,"Api-Key: test-key"));
   assert(strstr(req->extra_headers,"Content-Type: application/json"));
   assert(strstr((const char *)req->body,"\"username\":\"opensub_user\""));
   assert(strstr((const char *)req->body,"\"password\":\"p\\\"ss\\\\word#\""));
   assert(req->out_fd>=0);
   assert(write(req->out_fd,mock_login_response,sizeof mock_login_response-1u)==
          (ssize_t)(sizeof mock_login_response-1u));
  }else if(mock_download_phase==1){
   assert(!strcmp(req->host,"api.opensubtitles.com"));
   assert(!strcmp(req->method,"POST")&&!strcmp(req->path,"/api/v1/download"));
   assert(strstr(req->extra_headers,"Api-Key: test-key"));
   assert(strstr(req->extra_headers,"Authorization: Bearer jwt_test_token"));
   assert(req->out_fd>=0);
   assert(write(req->out_fd,mock_download_link_response,sizeof mock_download_link_response-1u)==
          (ssize_t)(sizeof mock_download_link_response-1u));
  }else{
   assert(mock_download_phase==2);
   assert(!strcmp(req->host,"dl.opensubtitles.com"));
   assert(!strcmp(req->method,"GET")&&!strcmp(req->path,"/en/download/test.srt"));
  }
  mock_download_phase++;
 } else if(mock_api_error_body){
  assert(!strcmp(req->host,"api.opensubtitles.com"));
  assert(!strcmp(req->method,"GET"));
  assert(req->out_fd>=0);
  assert(write(req->out_fd,mock_api_error_body,strlen(mock_api_error_body))==
         (ssize_t)strlen(mock_api_error_body));
 } else if (mock_response_body) {
  if (!mock_download_phase) {
   assert(!strcmp(req->host, "api.opensubtitles.com"));
   assert(!strcmp(req->method, "POST"));
   assert(!strcmp(req->path, "/api/v1/download"));
   assert(strstr(req->extra_headers, "Api-Key: test-key"));
   assert(req->out_fd >= 0);
   assert(write(req->out_fd, mock_response_body, strlen(mock_response_body)) ==
          (ssize_t)strlen(mock_response_body));
  } else {
   assert(mock_download_phase == 1);
   assert(!strcmp(req->host, "dl.opensubtitles.com"));
   assert(!strcmp(req->method, "GET"));
   assert(!strcmp(req->path, "/en/download/test.srt"));
  }
  mock_download_phase++;
 } else {
  assert(!strcmp(req->host, expected_host));
  if (expected_method) assert(!strcmp(req->method, expected_method));
  if (expected_path) assert(!strcmp(req->path, expected_path));
  if (expected_header) assert(strstr(req->extra_headers, expected_header));
 }
 if(mock_response_body&&mock_download_phase==2&&(mock_get_error||mock_get_status)){
  *status=mock_get_status;
  if(errlen)snprintf(err,errlen,"%s",mock_get_error?mock_get_error:"");
  return mock_get_error?-1:0;
 }
 *status = mock_status;
 if (errlen) snprintf(err, errlen, "%s", mock_error ? mock_error : "");
 return mock_http;
}

int main(void) {
 uint8_t ntp_packet[48]={0},ntp_origin[8]={1,2,3,4,5,6,7,8};
 struct timespec ntp_time;
 static const char response[] =
  "{\"data\":["
  "{\"attributes\":{\"language\":\"sv\",\"release\":\"Fil\\u00e4m\",\"files\":[{\"file_id\":123,\"file_name\":\"film.srt\"}]}},"
  "{\"attributes\":{\"language\":\"sv\",\"release\":\"Malm\xc3\xb6\",\"files\":[{\"file_id\":124,\"file_name\":\"malmo.srt\"}]}},"
  "{\"attributes\":{\"language\":\"en\",\"release\":\"\",\"feature_details\":{\"title\":\"Film\"},\"files\":[{\"file_id\":123,\"file_name\":\"duplicate.srt\"}]}},"
  "{\"attributes\":{\"language\":\"en\",\"release\":\"Valid release\",\"files\":[{\"file_id\":2147483648,\"file_name\":\"too-large.srt\"}]}}]}";
 static const char languages_json[] =
  "{\"data\":[{\"language_code\":\"sv\",\"language_name\":\"Swedish\"},"
  "{\"language_code\":\"en\",\"language_name\":\"English\"},"
  "{\"language_code\":\"sv\",\"language_name\":\"Duplicate\"}]}";
 struct ub_os_result results[UB_OS_RESULTS_MAX];
 struct ub_os_language languages[UB_OS_LANGUAGES_MAX], page[UB_OS_LANG_PAGE_SIZE];
 char filename[UB_OS_FILENAME_COMPONENT_BYTES];
 char destination[UB_UFS_PATH_MAX + 1u];
 char many_results[4096];
 size_t many_results_used;
 unsigned count = 0;
 unsigned reply_count=0;
 unsigned lang_count = 0, page_count = 0, pages = 0, total_languages = 0;
 char default_language[UB_OS_LANGUAGE_BYTES];
 struct ub_os_result roundtrip[UB_OS_RESULTS_MAX];
 uint8_t lang_reply[UB_OS_LANG_REPLY_MAX],search_reply[UB_OS_REPLY_MAX];
 uint16_t lang_reply_len,search_reply_len;
 ntp_packet[0]=0x24;
 ntp_packet[1]=2;
 memcpy(ntp_packet+24,ntp_origin,sizeof ntp_origin);
 put_be32(ntp_packet+40,3976214400u);
 put_be32(ntp_packet+44,0x80000000u);
 assert(!ub_os_ntp_decode(ntp_packet,sizeof ntp_packet,ntp_origin,&ntp_time));
 assert(ntp_time.tv_sec==1767225600 && ntp_time.tv_nsec==500000000L);
 assert(ub_os_ntp_decode(ntp_packet,sizeof ntp_packet-1u,ntp_origin,&ntp_time));
 ntp_packet[24]^=1u;
 assert(ub_os_ntp_decode(ntp_packet,sizeof ntp_packet,ntp_origin,&ntp_time));
 ntp_packet[24]^=1u;
 ntp_packet[0]=0xe4;
 assert(ub_os_ntp_decode(ntp_packet,sizeof ntp_packet,ntp_origin,&ntp_time));
 ntp_packet[0]=0x24;
 ntp_packet[1]=0;
 assert(ub_os_ntp_decode(ntp_packet,sizeof ntp_packet,ntp_origin,&ntp_time));
 ntp_packet[1]=2;
 put_be32(ntp_packet+40,0);
 assert(ub_os_ntp_decode(ntp_packet,sizeof ntp_packet,ntp_origin,&ntp_time));
 put_be32(ntp_packet+40,3976214400u);
 assert(!ub_os_tls_time_error("certificate verify failed"));
 assert(ub_os_tls_time_error("certificate is not yet valid"));
 assert(ub_os_tls_time_error("certificate has expired"));
 assert(!ub_os_search_parse(response, strlen(response), results, UB_OS_RESULTS_MAX, &count));
 assert(count == 2);
 assert(results[0].file_id == 123);
 assert(!strcmp(results[0].language, "sv"));
 assert(!strcmp(results[0].release, "Fil\xc3\xa4m"));
 assert(!strcmp(results[0].file_name, "film.srt"));
 assert(results[1].file_id == 124);
 assert(!strcmp(results[1].release, "Malm\xc3\xb6"));
 many_results_used=(size_t)snprintf(many_results,sizeof many_results,"{\"data\":[");
 assert(many_results_used<sizeof many_results);
 for(unsigned i=0;i<12;i++){
  int n=snprintf(many_results+many_results_used,sizeof many_results-many_results_used,
                 "%s{\"attributes\":{\"language\":\"sv\",\"release\":\"Release %u\","
                 "\"files\":[{\"file_id\":%u,\"file_name\":\"file%u.srt\"}]}}",
                 i?",":"",i,100u+i,i);
  assert(n>0&&(size_t)n<sizeof many_results-many_results_used);
  many_results_used+=(size_t)n;
 }
 assert(many_results_used+2u<=sizeof many_results);
 memcpy(many_results+many_results_used,"]}",3u);
 many_results_used+=2u;
 assert(!ub_os_search_parse(many_results,many_results_used,results,UB_OS_RESULTS_MAX,&count));
 assert(count==12);
 for(unsigned i=0;i<UB_OS_RESULTS_MAX;i++){
  results[i].file_id=1000u+i;strcpy(results[i].language,"sv");
  memset(results[i].release,'r',sizeof results[i].release-1u);
  results[i].release[sizeof results[i].release-1u]=0;
  memset(results[i].file_name,'f',sizeof results[i].file_name-1u);
  results[i].file_name[sizeof results[i].file_name-1u]=0;
 }
 search_reply_len=ub_os_reply_put(search_reply,results,UB_OS_RESULTS_MAX);
 assert(search_reply_len==UB_OS_REPLY_MAX&&search_reply_len<=UB_BUS_BODY_MAX);
 assert(!ub_os_reply_get(search_reply,search_reply_len,roundtrip,UB_OS_RESULTS_MAX,&reply_count));
 assert(reply_count==UB_OS_RESULTS_MAX&&roundtrip[31].file_id==1031u);
 assert(strlen(roundtrip[0].release)==UB_OS_WIRE_RELEASE_BYTES-1u);
 assert(strlen(roundtrip[0].file_name)==UB_OS_WIRE_FILENAME_BYTES-1u);
 assert(!ub_os_make_filename(filename, sizeof filename, "Film Name/Release?.srt", 123));
 assert(!strcmp(filename, "ub820_subtitle_123_Film_Name_Release_.srt"));
 assert(snprintf(destination, sizeof destination, UB_UFS_STICK_PREFIX "sub/%s", filename) > 0);
 assert(ub_ufs_stick_path_ok(UB_UFS_OP_WRITE, destination));
 assert(ub_ufs_downloaded_subtitle(destination));
 assert(ub_ufs_read_max(destination) == UB_UFS_USER_FILE_MAX);
 assert(!ub_os_make_filename(filename, sizeof filename, "Film.Release.srt", 124));
 assert(!strcmp(filename, "ub820_subtitle_124_Film.Release.srt"));
 assert(snprintf(destination, sizeof destination, UB_UFS_STICK_PREFIX "sub/%s", filename) > 0);
 assert(ub_ufs_downloaded_subtitle(destination));
 assert(!ub_os_make_filename(filename, sizeof filename, "Film.SRT", 456));
 assert(!strcmp(filename, "ub820_subtitle_456_Film.srt"));
 assert(!ub_os_make_filename(filename, sizeof filename, "", 789));
 assert(!strcmp(filename, "ub820_subtitle_789_subtitle.srt"));

 assert(!ub_os_languages_parse(languages_json, strlen(languages_json), languages,
                               UB_OS_LANGUAGES_MAX, &lang_count));
 assert(lang_count == 2);
 assert(!strcmp(languages[0].code, "sv") && !strcmp(languages[1].name, "English"));
 lang_reply_len = ub_os_lang_reply_put(lang_reply, 0, languages, lang_count, lang_count, "sv");
 assert(lang_reply_len == UB_OS_LANG_REPLY_HEADER + lang_count * UB_OS_LANG_REPLY_ROW);
 assert(!ub_os_lang_reply_get(lang_reply, lang_reply_len, 0, page, UB_OS_LANG_PAGE_SIZE,
                              &page_count, &pages, &total_languages, default_language, sizeof default_language));
 assert(page_count == 2 && pages == 1 && total_languages == 2 && !strcmp(page[0].name, "Swedish"));
 assert(!strcmp(default_language, "sv"));
 for (unsigned i = 0; i < 90; i++) {
  strcpy(languages[i].code, "sv");
  snprintf(languages[i].name, sizeof languages[i].name, "Language %u", i);
 }
 lang_reply_len = ub_os_lang_reply_put(lang_reply, 2, languages, 90, 90, "sv");
 assert(lang_reply_len == UB_OS_LANG_REPLY_HEADER + 26u * UB_OS_LANG_REPLY_ROW);
 assert(!ub_os_lang_reply_get(lang_reply, lang_reply_len, 2, page, UB_OS_LANG_PAGE_SIZE,
                              &page_count, &pages, &total_languages, default_language, sizeof default_language));
 assert(page_count == 26 && pages == 3 && total_languages == 90);
 assert(!ub_os_lang_reply_put(lang_reply, 3, languages, 90, 90, "sv"));

 expected_path = "/api/v1/subtitles?languages=sv&query=film%20%26%20%CE%A5&type=movie";
 expected_header = "Api-Key: test-key";
 mock_http = 0;
 mock_status = 200;
 char err[128];
 assert(!ub_os_search("test-key", "Film & \xce\xa5", "sv", -1, err, sizeof err));

 expected_path = "/api/v1/infos/languages";
 mock_http = -1;
 mock_status = 0;
 mock_error = "connect/DNS failed";
 assert(ub_os_languages("test-key", -1, err, sizeof err));
 assert(!strcmp(err, "connect/DNS failed"));
 mock_http = 0;
 mock_status = 401;
 mock_error = 0;
 assert(ub_os_languages("test-key", -1, err, sizeof err));
 assert(!strcmp(err, "OpenSubtitles language list returned HTTP 401"));
 FILE *api_error_response=tmpfile();
 assert(api_error_response);
 expected_method="GET";
 expected_path="/api/v1/subtitles?languages=sv&query=film%20%26%20%CE%A5&type=movie";
 mock_api_error_body="{\"message\":\"Unsupported language code\"}";
 mock_status=400;
 assert(ub_os_search("test-key","Film & \xce\xa5","sv",fileno(api_error_response),err,sizeof err));
 assert(strstr(err,"OpenSubtitles search returned HTTP 400: Unsupported language code"));
 fclose(api_error_response);
 api_error_response=tmpfile();
 assert(api_error_response);
 expected_path="/api/v1/infos/languages";
 assert(ub_os_languages("test-key",fileno(api_error_response),err,sizeof err));
 assert(strstr(err,"OpenSubtitles language list returned HTTP 400: Unsupported language code"));
 fclose(api_error_response);
 mock_api_error_body=0;
 mock_status=200;
 expected_method = "POST";
 expected_path = "/api/v1/download";
 expected_header = "Api-Key: test-key";
 mock_response_body = "{\"link\":\"https://dl.opensubtitles.com/en/download/test.srt\"}";
 mock_download_phase = 0;
 mock_http = 0;
 mock_status = 200;
 mock_error = 0;
 assert(!ub_os_download("test-key",0,0,123,-1,err,sizeof err));
 assert(mock_download_phase==2);
 mock_download_phase=0;mock_get_error="SSL certificate has expired";
 assert(ub_os_download("test-key",0,0,123,-1,err,sizeof err));
 assert(!strcmp(err,mock_get_error)&&ub_os_tls_time_error(err));
 mock_download_phase=0;mock_get_error=0;mock_get_status=404;
 assert(ub_os_download("test-key",0,0,123,-1,err,sizeof err));
 assert(!strcmp(err,"OpenSubtitles subtitle download returned HTTP 404"));
 mock_get_status=0;
 mock_response_body = 0;
 mock_auth_flow=1;mock_download_phase=0;mock_status=200;
 assert(!ub_os_download("test-key","opensub_user","p\"ss\\word#",123,-1,err,sizeof err));
 assert(mock_download_phase==3);
 mock_download_phase=0;
 assert(ub_os_download("test-key","opensub_user",0,123,-1,err,sizeof err));
 assert(!strcmp(err,"OpenSubtitles username and password must both be set"));
 assert(mock_download_phase==0);
 mock_download_phase=0;mock_status=401;
 assert(ub_os_download("test-key","opensub_user","p\"ss\\word#",123,-1,err,sizeof err));
 assert(!strcmp(err,"OpenSubtitles account login returned HTTP 401"));
 mock_auth_flow=0;
 mock_http = -1;
 mock_status = 0;
 mock_error = "TLS write failed";
 assert(ub_os_download("test-key",0,0,123,-1,err,sizeof err));
 assert(!strcmp(err, "TLS write failed"));
 mock_http = 0;
 mock_status = 401;
 mock_error = 0;
 assert(ub_os_download("test-key",0,0,123,-1,err,sizeof err));
 assert(!strcmp(err, "OpenSubtitles download API returned HTTP 401"));
 mock_response_body="{\"requests\":6,\"remaining\":-1,\"message\":\"You have downloaded your allowed 5 subtitles for 24h.Your quota will be renewed in 03 hours and 38 minutes (2026-12-30 23:59:59 UTC) ts=1798662118\",\"reset_time\":\"03 hours and 38 minutes\",\"reset_time_utc\":\"2026-12-30T23:59:59.000Z\"}";
 mock_download_phase=0;
 mock_status=429;
 assert(ub_os_download("test-key",0,0,123,-1,err,sizeof err));
 assert(strstr(err,"OpenSubtitles anonymous download quota reached:"));
 assert(strstr(err,"You have downloaded your allowed 5 subtitles for 24h."));
 mock_response_body=0;
 expected_method = 0;
 expected_path = 0;
 expected_header = 0;

 assert(ub_os_search_parse("{\"data\":[]", 10, results, UB_OS_RESULTS_MAX, &count));
 assert(ub_os_search_parse(response, strlen(response), results, 0, &count));
 assert(ub_os_search_parse(response, strlen(response), results, UB_OS_RESULTS_MAX + 1u, &count));
 return 0;
}
