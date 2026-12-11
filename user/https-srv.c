/* https-srv: rulswtest's HTTPS server (ticket 0102), a Linux program, static: on each PORT (127.0.0.1) TLS with
   that port's certificate and key, and to any request one page: "rainyday https ok PORT". It says each
   connection's outcome on stderr (a handshake refused: the client did not trust it).
     https-srv PORT CERT KEY [PORT CERT KEY...] */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define MAXP 4

/* (Debian's static libcrypto refers to jitterentropy, its optional "JITTER" seed source, whose static library
   is not installed: here it says it is not there; OpenSSL seeds from getrandom as it does by default) */
struct rand_data;
unsigned int jent_version(void) { return 0; }
int jent_entropy_init_ex(unsigned int osr, unsigned int flags) { (void)osr, (void)flags; return -1; }
struct rand_data *jent_entropy_collector_alloc(unsigned int osr, unsigned int flags) { (void)osr, (void)flags; return 0; }
void jent_entropy_collector_free(struct rand_data *e) { (void)e; }
long jent_read_entropy(struct rand_data *e, char *d, size_t n) { (void)e, (void)d, (void)n; return -1; }

int main(int argc, char **argv)
{
    int n = (argc - 1) / 3, port[MAXP];
    SSL_CTX *ctx[MAXP];
    struct pollfd pf[MAXP];
    if (n < 1 || n > MAXP || (argc - 1) % 3) {
        fprintf(stderr, "usage: https-srv PORT CERT KEY [PORT CERT KEY...]\n");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    for (int i = 0; i < n; i++) {
        port[i] = atoi(argv[1 + 3 * i]);
        ctx[i] = SSL_CTX_new(TLS_server_method());
        if (!ctx[i] || SSL_CTX_use_certificate_chain_file(ctx[i], argv[2 + 3 * i]) != 1 ||
            SSL_CTX_use_PrivateKey_file(ctx[i], argv[3 + 3 * i], SSL_FILETYPE_PEM) != 1) {
            ERR_print_errors_fp(stderr);
            return 1;
        }
        int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;
        struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port[i]) };
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        if (bind(s, (struct sockaddr *)&a, sizeof a) || listen(s, 8)) {
            perror("https-srv: bind");
            return 1;
        }
        pf[i] = (struct pollfd){ .fd = s, .events = POLLIN };
    }
    fprintf(stderr, "https-srv: listening\n");
    for (;;) {
        if (poll(pf, (nfds_t)n, -1) < 0)
            continue;
        for (int i = 0; i < n; i++) {
            if (!(pf[i].revents & POLLIN))
                continue;
            int c = accept(pf[i].fd, 0, 0);
            if (c < 0)
                continue;
            struct timeval tv = { 10, 0 };
            setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
            SSL *s = SSL_new(ctx[i]);
            SSL_set_fd(s, c);
            if (SSL_accept(s) != 1) {
                unsigned long e = ERR_get_error();
                fprintf(stderr, "https-srv: %d: handshake refused (%s)\n", port[i], e ? ERR_reason_error_string(e) : "closed");
                ERR_clear_error();
            } else {
                char req[4096];
                int r = SSL_read(s, req, sizeof req - 1), len;
                req[r > 0 ? r : 0] = 0;
                char body[64], resp[512];
                snprintf(body, sizeof body, "rainyday https ok %d\n", port[i]);
                len = snprintf(resp, sizeof resp, "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: %zu\r\n"
                               "Connection: close\r\n\r\n%s", strlen(body), body);
                SSL_write(s, resp, len);
                fprintf(stderr, "https-srv: %d: %s, %s: %.*s\n", port[i], SSL_get_version(s), SSL_get_cipher(s),
                        (int)strcspn(req, "\r\n"), req);
                SSL_shutdown(s);
            }
            SSL_free(s);
            close(c);
        }
    }
}
