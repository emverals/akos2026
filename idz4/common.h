#ifndef COMMON_H
#define COMMON_H
#include <stddef.h>
#define MAXT 16
#define MAXW 20
#define LINE 8192
#define QUEUE 262144
typedef struct {
  int team, x, y, hp, range;
} Tank;
typedef struct {
  int w, h, n, damage, accuracy, hit_delay, limit, order, strategy, tick;
  char map[MAXW * MAXW + 1];
  Tank t[MAXT];
} World;
int visible(const World *w, int a, int b);
void pack(const World *w, char *out, size_t size);
int unpack(World *w, const char *s);
int connect_to(const char *addr, const char *port);
int send_line(int fd, const char *line);
#endif
