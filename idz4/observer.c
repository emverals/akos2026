#define _POSIX_C_SOURCE 200809L
#include "common.h"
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
  int fd = connect_to(argv[1], argv[2]);
  if (fd < 0) {
    perror("connect");
    if (log)
      fclose(log);
    return 1;
  }
  send_line(fd, "HELLO O 0\n");
  FILE *f = fdopen(fd, "r");
  if (!f) {
    perror("fdopen");
    close(fd);
    if (log)
      fclose(log);
    return 1;
  }
  char line[LINE];
  int ended = 0, log_error = 0;
  while (fgets(line, sizeof line, f)) {
    fputs(line, stdout);
    fflush(stdout);
    if (log) {
      if (fputs(line, log) == EOF || fflush(log) == EOF) {
        perror("Ошибка записи журнала");
        log_error = 1;
        break;
      }
    }
    const char *state = NULL;
    if (!strncmp(line, "SNAPSHOT ", 9))
      state = line + 9;
    else if (!strncmp(line, "FIELD ", 6))
      state = line + 6;
    if (state) {
      World world = {0};
      if (!unpack(&world, state)) {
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
    if (!strncmp(line, "END ", 4)) {
      ended = 1;
      break;
    }
  }
  fclose(f);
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
