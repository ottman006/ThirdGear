/* What ray tracing needs from the game: the whole track and the cars in three dimensions, and the lights. */
#ifndef RTSCENE_H
#define RTSCENE_H
#include <stdint.h>

#define RT_CARS 24
#define RT_LIGHTS 48

/* Triangles in metres. The first nopaque are solid; the rest have holes: attr has for each its corners' places in its
 * texture (0..65535 for 0..1, u | v << 16) and which mask of 64 x 64 bits says where it is solid. */
typedef struct RtMesh {
    uint32_t ntri, nopaque, nmask;
    float *pos;                          /* 9 a triangle */
    uint32_t *attr;                      /* 4 a triangle */
    uint32_t *mask;                      /* 128 words each */
} RtMesh;

typedef struct RtLight { float pos[3], range, color[3], spot, dir[3], wide, side[3], size; } RtLight;      /* spot 0: all around; else light within the cosine wide. side: from the middle to each of two lamps; size: how large each is */

typedef struct RtScene {
    int track;                           /* changes when the track does; 0: none */
    int ncar;
    struct { int mesh; float m[12]; } car[RT_CARS];           /* rows: world = m * (x, y, z, 1) */
    int nlight;
    RtLight light[RT_LIGHTS];
    float sun[3]; int night, rain;
} RtScene;

/* On the game's thread. mesh(id, m) is called once for each new mesh, id 0 the track, and takes its memory. */
void rtscene_now(RtScene *s, void (*mesh)(int id, RtMesh *m));
void rtscene_free(RtMesh *m);
/* for tests: reads a track, 0 when it is not one */
int rtscene_track(const char *frd, const char *qfs, RtMesh *m);
#endif
