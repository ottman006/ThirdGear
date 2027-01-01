#ifndef SETUP_H
#define SETUP_H
/* The first start: the game is translated and compiled on the player's computer, from the player's copy. */
typedef struct SetupState {
    int running, done, failed;
    float progress;              /* 0..1 */
    int seconds_left;            /* -1: not known yet */
    char stage[120], error[400];
} SetupState;
int  setup_ready(const char *kit, const char *data);                         /* 1 when nothing is to be done */
void setup_begin(const char *kit, const char *data, const char *log, const char *exe);
void setup_poll(SetupState *out);
void setup_cancel(void);
void setup_lib(char *out, size_t n, const char *data);
#endif
