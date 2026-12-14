#ifndef COMMON_H
#define COMMON_H
#include <stddef.h>
#include <netinet/in.h>
#define MAXT 16
#define MAXW 20
#define LINE 8192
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
long long ms_now(void);
/* Общая клиентская сессия: регистрация и такт протокола. */
typedef struct {
  int fd;
  struct sockaddr_in srv;
  int welcome;
  long long last_rx, next_hello, next_ping;
  char hello[64];
} Client;
int client_init(Client *c, const char *addr, const char *port,
                const char *hello);
int client_tick(Client *c);
int udp_dial(const char *addr, const char *port, struct sockaddr_in *srv);
int udp_send(int fd, const char *line);
int udp_recv(int fd, char *buf, int size);
#endif
