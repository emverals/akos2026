#define _POSIX_C_SOURCE 200809L
#include "common.h"
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static volatile sig_atomic_t stop_flag;
static void on_sig(int s) { (void)s; stop_flag = 1; }
/* Ответ танка на OBS/ACT: вычисляем видимых и выбираем цель/шаг. */
static void answer_tank(Client *c, const char *line, int id, char *msg) {
  int act = line[0] == 'A', focus = -1;
  const char *p = line + 4;
  if (act) {
    focus = (int)strtol(p, (char **)&p, 10);
    while (*p == ' ')
      p++;
  }
  World w = {0};
  if (unpack(&w, p) || id >= w.n || w.t[id].hp <= 0)
    return;
  unsigned seen = 0;
  for (int j = 0; j < w.n; j++)
    if (visible(&w, id, j))
      seen |= 1u << j;
  int target = -1, dx = 0, dy = 0;
  if (!act) {
    snprintf(msg, LINE, "OBS %d %u", w.tick, seen);
  } else {
    for (int j = 0; j < w.n; j++)
      if (seen & (1u << j)) {
        target = j;
        break;
      }
    if (focus >= 0 && focus < w.n && (seen & (1u << focus)))
      target = focus;
    if (w.strategy && target < 0) {
      int nearest = -1, best = 10000;
      for (int j = 0; j < w.n; j++)
        if (w.t[j].hp > 0 && w.t[j].team != w.t[id].team) {
          int d = abs(w.t[j].x - w.t[id].x) + abs(w.t[j].y - w.t[id].y);
          if (d < best) {
            best = d;
            nearest = j;
          }
        }
      if (nearest >= 0) {
        int x = w.t[nearest].x - w.t[id].x, y = w.t[nearest].y - w.t[id].y;
        if (x)
          dx = (x > 0) - (x < 0);
        else
          dy = (y > 0) - (y < 0);
      }
    }
    snprintf(msg, LINE, "ACT %d %d %d %d", w.tick, target, dx, dy);
  }
  printf("Ответ: %s\n", msg);
  fflush(stdout);
  udp_send(c->fd, msg);
}
/* Ответ координатора: первый видимый противник. */
static void answer_coord(Client *c, const char *line, char *msg) {
  int tick;
  unsigned seen;
  if (sscanf(line + 6, "%d %u", &tick, &seen) != 2)
    return;
  int target = -1;
  for (int j = 0; j < MAXT; j++)
    if (seen & (1u << j)) {
      target = j;
      break;
    }
  snprintf(msg, LINE, "COORD %d %d", tick, target);
  printf("Ответ: %s\n", msg);
  fflush(stdout);
  udp_send(c->fd, msg);
}
int main(int argc, char **argv) {
  if (argc != 5) {
    fprintf(stderr, "usage: participant address port tank|coordinator id\n");
    return 1;
  }
  int is_tank = !strcmp(argv[3], "tank");
  if (!is_tank && strcmp(argv[3], "coordinator"))
    return 1;
  char *end;
  long id = strtol(argv[4], &end, 10);
  if (!*argv[4] || *end || id < 0 || id >= MAXT)
    return 1;
  char hello[64];
  snprintf(hello, sizeof hello, "HELLO %c %ld", is_tank ? 'T' : 'C', id);
  Client c;
  if (client_init(&c, argv[1], argv[2], hello)) {
    perror("socket");
    return 1;
  }
  struct sigaction sa = {.sa_handler = on_sig};
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGTERM, &sa, NULL);
  char msg[LINE], line[LINE];
  int ended = 0;
  while (!stop_flag && !ended) {
    if (client_tick(&c) < 0)
      break;
    struct pollfd p = {.fd = c.fd, .events = POLLIN};
    if (poll(&p, 1, 50) <= 0 || !(p.revents & POLLIN))
      continue;
    if (udp_recv(c.fd, line, sizeof line) < 0)
      continue;
    c.last_rx = ms_now();
    if (!strcmp(line, "PONG"))
      continue;
    if (!strncmp(line, "WELCOME", 7)) {
      c.welcome = 1;
      continue;
    }
    if (!strncmp(line, "REJECT", 6)) {
      printf("%s\n", line);
      fflush(stdout);
      close(c.fd);
      return 1;
    }
    if (!strncmp(line, "END", 3)) {
      printf("%s\n", line);
      fflush(stdout);
      udp_send(c.fd, "ACK");
      ended = 1;
      break;
    }
    if (!c.welcome)
      continue;
    if (!strncmp(line, "OBS ", 4))
      puts("Задание: наблюдение");
    else if (!strncmp(line, "ACT ", 4))
      puts("Задание: выбор действия");
    else
      printf("%s\n", line);
    fflush(stdout);
    if (is_tank && (!strncmp(line, "OBS ", 4) || !strncmp(line, "ACT ", 4)))
      answer_tank(&c, line, (int)id, msg);
    else if (!is_tank && !strncmp(line, "COORD ", 6))
      answer_coord(&c, line, msg);
  }
  if (stop_flag) {
    udp_send(c.fd, "BYE");
    close(c.fd);
    return 0;
  }
  close(c.fd);
  if (!ended) {
    fprintf(stderr, "Связь с сервером потеряна\n");
    return 1;
  }
  return 0;
}
