#define _POSIX_C_SOURCE 200809L
#include "common.h"
#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
int visible(const World *w, int a, int b) {
  const Tank *p = &w->t[a], *q = &w->t[b];
  if (a == b || p->hp <= 0 || q->hp <= 0 || p->team == q->team)
    return 0;
  int dx = (q->x > p->x) - (q->x < p->x), dy = (q->y > p->y) - (q->y < p->y);
  if (dx && dy)
    return 0;
  int dist = abs(q->x - p->x) + abs(q->y - p->y);
  if (dist > p->range)
    return 0;
  for (int k = 1; k <= dist; k++) {
    int x = p->x + dx * k, y = p->y + dy * k;
    if (w->map[y * w->w + x] == '#')
      return 0;
    for (int j = 0; j < w->n; j++)
      if (j != a && w->t[j].hp > 0 && w->t[j].x == x && w->t[j].y == y)
        return j == b;
  }
  return 0;
}
void pack(const World *w, char *out, size_t size) {
  int n = snprintf(out, size, "%d %d %d %d %d %s", w->tick, w->w, w->h, w->n,
                   w->strategy, w->map);
  if (n < 0 || (size_t)n >= size)
    return;
  for (int i = 0; i < w->n; i++) {
    int k = snprintf(out + n, size - (size_t)n, " %d,%d,%d,%d,%d", w->t[i].team,
                     w->t[i].x, w->t[i].y, w->t[i].hp, w->t[i].range);
    if (k < 0 || (size_t)k >= size - (size_t)n)
      return;
    n += k;
  }
}
/* Проверяем границы снимка до обращения к карте. */
static int number(const char **input, char separator, int *value) {
  char *end;
  errno = 0;
  long n = strtol(*input, &end, 10);
  if (end == *input || errno || n < INT_MIN || n > INT_MAX || *end != separator)
    return 0;
  *value = (int)n;
  *input = end + (separator != 0);
  return 1;
}
int unpack(World *w, const char *s) {
  char buf[LINE];
  if (strlen(s) >= sizeof buf)
    return -1;
  strcpy(buf, s);
  char *save = NULL, *tok = strtok_r(buf, " \r\n", &save);
  int vals[5];
  for (int i = 0; i < 5; i++) {
    const char *p = tok;
    if (!tok || !number(&p, 0, &vals[i]))
      return -1;
    tok = strtok_r(NULL, " \r\n", &save);
  }
  w->tick = vals[0];
  w->w = vals[1];
  w->h = vals[2];
  w->n = vals[3];
  w->strategy = vals[4];
  if (!tok || w->tick < 0 || w->w < 1 || w->h < 1 || w->w > MAXW ||
      w->h > MAXW || w->n < 1 || w->n > MAXT || w->strategy < 0 ||
      w->strategy > 1 || strlen(tok) != (size_t)(w->w * w->h))
    return -1;
  for (int i = 0; i < w->w * w->h; i++)
    if (tok[i] != '.' && tok[i] != '#')
      return -1;
  strcpy(w->map, tok);
  for (int i = 0; i < w->n; i++) {
    tok = strtok_r(NULL, " \r\n", &save);
    if (!tok)
      return -1;
    const char *p = tok;
    Tank *t = &w->t[i];
    if (!number(&p, ',', &t->team) || !number(&p, ',', &t->x) ||
        !number(&p, ',', &t->y) || !number(&p, ',', &t->hp) ||
        !number(&p, 0, &t->range) || t->team < 0 || t->team > 1 || t->x < 0 ||
        t->x >= w->w || t->y < 0 || t->y >= w->h || t->hp < 0 ||
        t->hp > 100000 || t->range < 1 || t->range > MAXW * 2)
      return -1;
  }
  return strtok_r(NULL, " \r\n", &save) ? -1 : 0;
}
#include <time.h>
/* Монотонные миллисекунды для таймеров протокола. */
long long ms_now(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static int parse_addr(const char *addr, const char *port,
                      struct sockaddr_in *a) {
  char *end;
  long p = strtol(port, &end, 10);
  a->sin_family = AF_INET;
  a->sin_port = htons((unsigned short)p);
  if (*end || p < 1 || p > 65535)
    return -1;
  return inet_pton(AF_INET, addr, &a->sin_addr) == 1 ? 0 : -1;
}
int udp_dial(const char *addr, const char *port, struct sockaddr_in *srv) {
  if (parse_addr(addr, port, srv))
    return -1;
  int fd = socket(AF_INET, SOCK_DGRAM, 0);
  if (fd < 0)
    return -1;
  /* connect фильтрует датаграммы чужих источников. */
  if (connect(fd, (void *)srv, sizeof *srv) < 0) {
    close(fd);
    return -1;
  }
  return fd;
}
/* Ровно одна строка с LF на датаграмму. */
int udp_send(int fd, const char *line) {
  char buf[LINE];
  int n = snprintf(buf, sizeof buf, "%s\n", line);
  if (n < 0 || n >= (int)sizeof buf || send(fd, buf, (size_t)n, 0) != n)
    return -1;
  return 0;
}
/* Отбрасываем усечённые датаграммы, NUL и несколько строк. */
int udp_recv(int fd, char *buf, int size) {
  ssize_t n = recv(fd, buf, (size_t)size, 0);
  if (n < 1 || n >= size || buf[n - 1] != '\n' || memchr(buf, 0, (size_t)n))
    return -1;
  buf[n - 1] = 0;
  if (memchr(buf, '\n', (size_t)n - 1))
    return -1;
  return (int)n - 1;
}
int client_init(Client *c, const char *addr, const char *port,
                const char *hello) {
  memset(c, 0, sizeof *c);
  snprintf(c->hello, sizeof c->hello, "%s", hello);
  c->fd = udp_dial(addr, port, &c->srv);
  if (c->fd < 0)
    return -1;
  c->welcome = 0;
  c->last_rx = ms_now();
  c->next_hello = c->last_rx;
  c->next_ping = c->last_rx + 400;
  return 0;
}
/* HELLO каждые 250 мс до WELCOME, PING каждые 400 мс. */
/* ECONNREFUSED от подключенного UDP не завершает клиента: сервер
   мог ещё не подняться, повторяем до общего таймаута. */
static int keep_sending(int fd, const char *line) {
  if (udp_send(fd, line) == 0)
    return 0;
  return errno == ECONNREFUSED ? 0 : -1;
}
int client_tick(Client *c) {
  long long now = ms_now();
  /* Считываем и сбрасываем ошибку сокета через SO_ERROR,
     иначе poll будет возвращать POLLERR при каждой итерации. */
  int pending = 0;
  socklen_t len = sizeof pending;
  if (getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &pending, &len) < 0)
    return -1;
  if (pending != 0 && pending != ECONNREFUSED)
    return -1;
  if (!c->welcome && now >= c->next_hello) {
    if (keep_sending(c->fd, c->hello) < 0)
      return -1;
    c->next_hello = now + 250;
  }
  if (c->welcome && now >= c->next_ping) {
    if (keep_sending(c->fd, "PING") < 0)
      return -1;
    c->next_ping = now + 400;
  }
  if (c->welcome && now - c->last_rx > 1600)
    c->welcome = 0;
  return now - c->last_rx > 4000 ? -1 : 0;
}
