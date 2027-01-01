#ifndef FETCH_H
#define FETCH_H
#include <stdio.h>
/* One https GET, in the calling thread. Returns the HTTP status, or -1 with a reason in err.
 * Certificates are checked against the system's own list. location gets where a redirect points. */
typedef struct Fetch {
    const char *url;
    FILE *to;                                     /* the body goes here (a 200 only), or */
    char *buf; size_t cap, len;                   /* here, always ended with a 0 */
    int (*progress)(void *u, long long got, long long all);      /* 0 stops it */
    void *user;
    char location[2048], err[200];
} Fetch;
int fetch(Fetch *f);
int fetch_follow(Fetch *f, int (*allowed)(const char *url));       /* follows redirects to allowed places */
#endif
