/* ThirdGear launcher: a small https client on mbedTLS, for the update check and the download. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/platform_time.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "fetch.h"

int mbedtls_hardware_poll(void *data, unsigned char *out, size_t len, size_t *olen) {
    size_t k = 0;
    (void)data;
    while (k < len) { ssize_t n = getrandom(out + k, len - k, 0); if (n < 0) { if (errno == EINTR) continue; return -1; } k += (size_t)n; }
    *olen = len;
    return 0;
}
mbedtls_ms_time_t mbedtls_ms_time(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (mbedtls_ms_time_t)t.tv_sec * 1000 + t.tv_nsec / 1000000; }

#define IDLE_MS 20000
typedef struct { int fd; mbedtls_ssl_context ssl; mbedtls_ssl_config conf; mbedtls_x509_crt ca; mbedtls_ctr_drbg_context rng; mbedtls_entropy_context ent; int tls; } Conn;

static int wait_fd(int fd, short ev, int ms) { struct pollfd p = {fd, ev, 0}; int r; do r = poll(&p, 1, ms); while (r < 0 && errno == EINTR); return r > 0; }
static int bio_send(void *c, const unsigned char *p, size_t n) { ssize_t r = send(((Conn *)c)->fd, p, n, MSG_NOSIGNAL); return r >= 0 ? (int)r : errno == EAGAIN || errno == EINTR ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_SSL_INTERNAL_ERROR; }
static int bio_recv(void *c, unsigned char *p, size_t n) { ssize_t r = recv(((Conn *)c)->fd, p, n, 0); return r >= 0 ? (int)r : errno == EAGAIN || errno == EINTR ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_SSL_INTERNAL_ERROR; }

static int dial(const char *host, const char *port) {
    struct addrinfo h, *a = NULL, *i;
    int fd = -1;
    memset(&h, 0, sizeof h); h.ai_socktype = SOCK_STREAM; h.ai_family = AF_UNSPEC; h.ai_flags = AI_ADDRCONFIG;
    if (getaddrinfo(host, port, &h, &a)) return -1;
    for (i = a; i; i = i->ai_next) {
        int e = 0; socklen_t l = sizeof e;
        fd = socket(i->ai_family, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (fd < 0) continue;
        if (!connect(fd, i->ai_addr, i->ai_addrlen) || (errno == EINPROGRESS && wait_fd(fd, POLLOUT, 6000) && !getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &l) && !e)) break;
        close(fd); fd = -1;
    }
    freeaddrinfo(a);
    return fd;
}

static int c_read(Conn *c, void *p, size_t n) {          /* bytes, 0 at the end, -1 */
    for (;;) {
        int r = mbedtls_ssl_read(&c->ssl, (unsigned char *)p, n);
        if (r >= 0) return r;
        if (r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
        if (r == MBEDTLS_ERR_SSL_WANT_READ) { if (!wait_fd(c->fd, POLLIN, IDLE_MS)) return -1; }
        else if (r == MBEDTLS_ERR_SSL_WANT_WRITE) { if (!wait_fd(c->fd, POLLOUT, IDLE_MS)) return -1; }
        else return -1;
    }
}
static int c_write(Conn *c, const char *p, size_t n) {
    while (n) {
        int r = mbedtls_ssl_write(&c->ssl, (const unsigned char *)p, n);
        if (r > 0) { p += r; n -= (size_t)r; }
        else if (r == MBEDTLS_ERR_SSL_WANT_READ) { if (!wait_fd(c->fd, POLLIN, IDLE_MS)) return 0; }
        else if (r == MBEDTLS_ERR_SSL_WANT_WRITE) { if (!wait_fd(c->fd, POLLOUT, IDLE_MS)) return 0; }
        else return 0;
    }
    return 1;
}

static int load_ca(mbedtls_x509_crt *ca) {               /* the system's list, wherever this one keeps it */
    const char *at[] = {getenv("SSL_CERT_FILE"), "/etc/ssl/certs/ca-certificates.crt", "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",
                        "/etc/pki/tls/certs/ca-bundle.crt", "/etc/ssl/ca-bundle.pem", "/etc/ssl/cert.pem"};
    size_t i;
    for (i = 0; i < sizeof at / sizeof at[0]; i++) {
        FILE *f = at[i] ? fopen(at[i], "rb") : NULL;
        struct stat s;
        unsigned char *b;
        int ok = 0;
        if (!f) continue;
        if (!fstat(fileno(f), &s) && s.st_size > 0 && s.st_size < 16 << 20 && (b = (unsigned char *)malloc((size_t)s.st_size + 1))) {
            size_t n = fread(b, 1, (size_t)s.st_size, f);
            b[n] = 0;
            ok = mbedtls_x509_crt_parse(ca, b, n + 1) >= 0 && ca->version;     /* > 0: some were not understood, the rest count */
            if (!ok) ok = ca->version != 0;
            free(b);
        }
        fclose(f);
        if (ok) return 1;
    }
    return 0;
}

static int connect_tls(Conn *c, const char *host, const char *port, char *err, size_t en) {
    const char *px = getenv("https_proxy") ? getenv("https_proxy") : getenv("HTTPS_PROXY");
    char ph[256], pp[8] = "80";
    if (px && !strncmp(px, "http://", 7) && !strchr(px, '@') && sscanf(px + 7, "%255[^:/]:%7[0-9]", ph, pp) >= 1) {
        char q[700]; size_t n = 0;
        c->fd = dial(ph, pp);
        if (c->fd >= 0) {
            snprintf(q, sizeof q, "CONNECT %s:%s HTTP/1.1\r\nHost: %s:%s\r\n\r\n", host, port, host, port);
            if (send(c->fd, q, strlen(q), MSG_NOSIGNAL) != (ssize_t)strlen(q)) n = sizeof q;
            while (n < sizeof q - 1) {
                if (!wait_fd(c->fd, POLLIN, IDLE_MS) || recv(c->fd, q + n, 1, 0) != 1) { n = sizeof q; break; }
                q[++n] = 0;
                if (n >= 4 && !memcmp(q + n - 4, "\r\n\r\n", 4)) break;
            }
            if (n >= sizeof q - 1 || strncmp(q + 8, " 200", 4)) { close(c->fd); c->fd = -1; }
        }
    } else c->fd = dial(host, port);
    if (c->fd < 0) { snprintf(err, en, "No connection to %s.", host); return 0; }
    c->tls = 1;
    mbedtls_ssl_init(&c->ssl); mbedtls_ssl_config_init(&c->conf); mbedtls_x509_crt_init(&c->ca); mbedtls_ctr_drbg_init(&c->rng); mbedtls_entropy_init(&c->ent);
    if (!load_ca(&c->ca)) { snprintf(err, en, "This system's list of trusted certificates was not found."); return 0; }
    if (mbedtls_ctr_drbg_seed(&c->rng, mbedtls_entropy_func, &c->ent, (const unsigned char *)"thirdgear", 9) ||
        mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT)) { snprintf(err, en, "A secure connection could not be prepared."); return 0; }
    mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&c->conf, &c->ca, NULL);
    mbedtls_ssl_conf_rng(&c->conf, mbedtls_ctr_drbg_random, &c->rng);
    if (mbedtls_ssl_setup(&c->ssl, &c->conf) || mbedtls_ssl_set_hostname(&c->ssl, host)) { snprintf(err, en, "A secure connection could not be prepared."); return 0; }
    mbedtls_ssl_set_bio(&c->ssl, c, bio_send, bio_recv, NULL);
    for (;;) {
        int r = mbedtls_ssl_handshake(&c->ssl);
        if (!r) return 1;
        if (r == MBEDTLS_ERR_SSL_WANT_READ && wait_fd(c->fd, POLLIN, IDLE_MS)) continue;
        if (r == MBEDTLS_ERR_SSL_WANT_WRITE && wait_fd(c->fd, POLLOUT, IDLE_MS)) continue;
        snprintf(err, en, r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED ? "The certificate of %s is not trusted." : "No secure connection to %s.", host);
        return 0;
    }
}
static void hang_up(Conn *c) {
    if (c->tls) { mbedtls_ssl_free(&c->ssl); mbedtls_ssl_config_free(&c->conf); mbedtls_x509_crt_free(&c->ca); mbedtls_ctr_drbg_free(&c->rng); mbedtls_entropy_free(&c->ent); }
    if (c->fd >= 0) close(c->fd);
}

static int give(Fetch *f, const char *p, size_t n) {
    if (f->to) return fwrite(p, 1, n, f->to) == n;
    if (f->buf) { if (f->len + n >= f->cap) return 0; memcpy(f->buf + f->len, p, n); f->len += n; f->buf[f->len] = 0; }
    return 1;
}

int fetch(Fetch *f) {
    Conn c;
    char host[256], port[8] = "443", *h, *line, *end, q[3000];
    const char *path, *u = f->url;
    size_t n = 0;
    int status = -1, r, chunked = 0;
    long long all = -1, got = 0, left = 0;
    f->location[0] = f->err[0] = 0; f->len = 0; if (f->buf) f->buf[0] = 0;
    memset(&c, 0, sizeof c); c.fd = -1;
    if (strncmp(u, "https://", 8) || sscanf(u + 8, "%255[^:/]:%7[0-9]", host, port) < 1) { snprintf(f->err, sizeof f->err, "Not a secure address."); return -1; }
    for (path = u; *path; path++) if ((unsigned char)*path <= ' ' || *path == 127) { snprintf(f->err, sizeof f->err, "Not a proper address."); return -1; }
    if (!(path = strchr(u + 8, '/'))) path = "/";
    h = (char *)malloc(65536);
    if (!h || !connect_tls(&c, host, port, f->err, sizeof f->err)) { hang_up(&c); free(h); return -1; }
    snprintf(q, sizeof q, "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: ThirdGear\r\nAccept: */*\r\nConnection: close\r\n\r\n", path, host);
    if (strlen(q) >= sizeof q - 1 || !c_write(&c, q, strlen(q))) goto broken;
    for (;;) {                                           /* the headers, and perhaps the start of the body */
        if (n >= 65535 || (r = c_read(&c, h + n, 65535 - n)) <= 0) goto broken;
        n += (size_t)r; h[n] = 0;
        if ((end = strstr(h, "\r\n\r\n"))) break;
    }
    if (sscanf(h, "HTTP/1.%*c %d", &r) != 1) goto broken;
    *end = 0; end += 4; n -= (size_t)(end - h);
    for (line = strstr(h, "\r\n"); line; line = strstr(line, "\r\n")) {
        line += 2;
        if (!strncasecmp(line, "Content-Length:", 15)) all = atoll(line + 15);
        else if (!strncasecmp(line, "Transfer-Encoding: chunked", 26)) chunked = 1;
        else if (!strncasecmp(line, "Location:", 9)) { line += 9; while (*line == ' ') line++; snprintf(f->location, sizeof f->location, "%.*s", (int)strcspn(line, "\r\n"), line); }
    }
    if (r != 200) { hang_up(&c); free(h); return r; }
    if (!chunked) {
        memmove(h, end, n);
        for (;;) {
            if (all >= 0 && got + (long long)n > all) n = (size_t)(all - got);
            if (n && !give(f, h, n)) { snprintf(f->err, sizeof f->err, "It could not be saved. Is the drive full?"); goto out; }
            got += (long long)n;
            if (f->progress && !f->progress(f->user, got, all)) { snprintf(f->err, sizeof f->err, "Stopped."); goto out; }
            if (all >= 0 && got >= all) break;
            if ((r = c_read(&c, h, 65535)) < 0) goto broken;
            if (!r) { if (all >= 0) goto broken; break; }
            n = (size_t)r;
        }
        status = 200;
    } else {
        char sz[40]; int k = 0, state = 0;               /* 0 a size line, 1 data, 2 the line end after it */
        memmove(h, end, n);
        for (;;) {
            size_t i = 0;
            while (i < n) {
                if (state == 1) {
                    size_t m = n - i; if ((long long)m > left) m = (size_t)left;
                    if (!give(f, h + i, m)) { snprintf(f->err, sizeof f->err, "It could not be saved."); goto out; }
                    i += m; left -= (long long)m; got += (long long)m; if (!left) state = 2;
                } else if (state == 2) { if (h[i++] == '\n') state = 0; }
                else if (h[i] == '\n') { i++; sz[k] = 0; k = 0; left = strtoll(sz, NULL, 16); if (left <= 0) { status = 200; goto out; } state = 1; }
                else { if (k < 39) sz[k++] = h[i]; i++; }
            }
            if (f->progress && !f->progress(f->user, got, -1)) { snprintf(f->err, sizeof f->err, "Stopped."); goto out; }
            if ((r = c_read(&c, h, 65535)) <= 0) goto broken;
            n = (size_t)r;
        }
    }
    goto out;
broken:
    snprintf(f->err, sizeof f->err, "The connection to %s broke off.", host);
out:
    hang_up(&c); free(h);
    return status;
}

int fetch_follow(Fetch *f, int (*allowed)(const char *)) {
    static _Thread_local char at[2048];
    int k, r = -1;
    for (k = 0; k < 6; k++) {
        if (!allowed(f->url)) { snprintf(f->err, sizeof f->err, "The download pointed somewhere unexpected, so it was stopped."); return -1; }
        r = fetch(f);
        if (!(r == 301 || r == 302 || r == 303 || r == 307 || r == 308) || !f->location[0]) return r;
        snprintf(at, sizeof at, "%s", f->location);
        f->url = at;
    }
    return r;
}
