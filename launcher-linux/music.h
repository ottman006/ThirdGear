#ifndef MUSIC_H
#define MUSIC_H
#include <stddef.h>
int music_start(void);
void music_stop(void);
void music_play(int kind, const char *what, const char *title);   /* 1: a game track's path without .mus; 2: a folder; 0: nothing */
void music_next(void);
void music_volume(float v);
void music_on(int on, int ms);
int music_silent(void);
void music_name(char *out, size_t n);
int music_folder_has_songs(const char *dir);
int music_dump(const char *base, const char *file, int sec);
#endif
