#ifndef MEET_H
#define MEET_H
/* Who else has ThirdGear open: on this PC's networks, on Tailscale, and at the friends' addresses. */
typedef struct Found { char name[36], version[16], ip[20]; int playing, far; } Found;      /* far: not on this network */
enum { TS_OFF, TS_NONE, TS_ON };
void meet_start(const char *version);
void meet_set(const char *name, int visible, int tailscale, const char *const *friends, int n);
void meet_playing(int on);
void meet_looking(int on);                               /* the Multiplayer screen is open: look through firewalls too */
void meet_stop(void);                                    /* says goodbye */
int  meet_list(Found *f, int max, int *tailscale, int *tailscale_pcs, int *seconds);
int  meet_friend(const char *address, Found *f);         /* 1 when somebody answers there */
void meet_peers(const char *file);                       /* for the game: who was found, and the addresses that no call reaches by itself */
#endif
