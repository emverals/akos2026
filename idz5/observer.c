#define _POSIX_C_SOURCE 200809L
#include "common.h"
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
/* Буквы A-P показывают ID живых танков, # обозначает препятствие. */
static void display_field(FILE *out, const World *w) {
  fprintf(out, "Поле, такт %d (A-P: ID 0-15, #: препятствие):\n", w->tick);
  for (int y = 0; y < w->h; y++) {
    for (int x = 0; x < w->w; x++) {
      char symbol = w->map[y * w->w + x];
      for (int i = 0; i < w->n; i++)
        if (w->t[i].hp > 0 && w->t[i].x == x && w->t[i].y == y)
          symbol = (char)('A' + i);
      fprintf(out, "%c ", symbol);
    }
    fputc('\n', out);
  }
  for (int i = 0; i < w->n; i++)
    fprintf(out, "%c: сторона %d, HP %d\n", 'A' + i, w->t[i].team, w->t[i].hp);
  fflush(out);
}
static volatile sig_atomic_t stop_flag;
static void on_sig(int s) { (void)s; stop_flag = 1; }
int main(int argc, char **argv) {
  if (argc < 3 || argc > 4) {
    fprintf(stderr, "usage: observer address port [logfile]\n");
    return 1;
  }
  FILE *log = NULL;
  if (argc == 4 && !(log = fopen(argv[3], "w"))) {
    perror("log");
    return 1;
  }
  Client c;
  if (client_init(&c, argv[1], argv[2], "HELLO O 0")) {
    perror("socket");
    if (log)
      fclose(log);
    return 1;
  }
  struct sigaction sa = {.sa_handler = on_sig};
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGTERM, &sa, NULL);
  char line[LINE];
  int ended = 0, log_error = 0;
  /* last_tick: последний показанный такт, last_was_field: чем он показан. */
  int last_tick = -1, last_was_field = 0;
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
      fputs(line, stdout);
      fputc('\n', stdout);
      fflush(stdout);
      break;
    }
    const char *state = NULL;
    int is_field = 0;
    if (!strncmp(line, "SNAPSHOT ", 9))
      state = line + 9;
    else if (!strncmp(line, "FIELD ", 6)) {
      state = line + 6;
      is_field = 1;
    }
    World world = {0};
    if (state) {
      /* Разбор ровно один раз; устаревшие и повторные кадры отбрасываем
       * целиком, вместе с сырой строкой в stdout и журнале. */
      if (unpack(&world, state))
        continue;
      if (world.tick < last_tick ||
          (world.tick == last_tick && (last_was_field || !is_field)))
        continue;
      /* Только после проверки: этот кадр будет показан. */
      last_tick = world.tick;
      last_was_field = is_field;
    }
    fputs(line, stdout);
    fputc('\n', stdout);
    fflush(stdout);
    if (log) {
      if (fputs(line, log) == EOF || fputc('\n', log) == EOF ||
          fflush(log) == EOF) {
        perror("Ошибка записи журнала");
        log_error = 1;
        break;
      }
    }
    if (!strncmp(line, "END", 3)) {
      udp_send(c.fd, "ACK");
      ended = 1;
      break;
    }
    if (state) {
      display_field(stdout, &world);
      if (log) {
        display_field(log, &world);
        if (ferror(log)) {
          perror("Ошибка записи журнала");
          log_error = 1;
          break;
        }
      }
    }
  }
  if (stop_flag) {
    udp_send(c.fd, "BYE");
    close(c.fd);
    if (log)
      fclose(log);
    return 0;
  }
  close(c.fd);
  if (log && fclose(log) == EOF) {
    if (!log_error)
      perror("Ошибка закрытия журнала");
    log_error = 1;
  }
  if (log_error)
    return 1;
  if (!ended) {
    fprintf(stderr, "Связь с сервером потеряна\n");
    return 1;
  }
  return 0;
}
