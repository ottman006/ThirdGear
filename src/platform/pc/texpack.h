/* Texture packs (texpack.c): the game's textures replaced with the player's own pictures. */
#ifndef TEXPACK_H
#define TEXPACK_H
#include <stdint.h>
/* dir: the folder that holds the packs, a folder each; pack: which one ("": none); save: 1 writes every texture that
 * the game uses to dir/Saved from the game */
void texpack_start(const char *dir, const char *pack, int save);
/* the picture for a texture the game gives, as words like argb and for free(); NULL: none */
uint32_t *texpack_find(const uint32_t *argb, uint32_t w, uint32_t h, uint32_t *new_w, uint32_t *new_h);
/* the next smaller level of a picture, for free() */
uint32_t *texpack_half(const uint32_t *argb, uint32_t w, uint32_t h);
#endif
