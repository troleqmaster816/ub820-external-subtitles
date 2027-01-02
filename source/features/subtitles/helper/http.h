#ifndef UB_HTTP_H
#define UB_HTTP_H
#include <stddef.h>
#include <stdint.h>

/* libcurl/OpenSSL HTTPS client for the subtitle worker. It verifies certificate
 * chains and hostnames against the bundled OpenSubtitles root, follows only
 * HTTPS redirects, drops credentials when the host changes, and bounds bodies. */
#define UB_HTTP_MAX_BODY (32u*1024u*1024u)

struct ub_http_req {
 const char *method;       /* "GET" or "POST" */
 const char *host;         /* API host, no scheme */
 const char *port;         /* "443" or a numeric port */
 const char *path;         /* path including the query string */
 const char *extra_headers;/* optional raw headers, each CRLF-terminated */
 const unsigned char *body;
 size_t body_len;
 int out_fd;               /* body destination; -1 discards */
 uint32_t timeout_ms;      /* total request timeout */
 size_t max_body;
 int max_redirects;
};

/* Initialize libcurl and install the bundled CA certificate. */
int ub_http_selftest(char *err, size_t errlen);
void ub_http_cleanup(void);
/* 0: a complete response was received (any HTTP status); -1: transport, TLS,
 * parse, redirect or body-limit error. *status is the final HTTP status. */
int ub_http_request(const struct ub_http_req *req, int *status, char *err, size_t errlen);

#endif