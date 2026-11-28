#define _POSIX_C_SOURCE 200809L
#include "common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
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
  int fd = connect_to(argv[1], argv[2]);
  if (fd < 0) {
    perror("connect");
    return 1;
  }
  char msg[LINE];
  snprintf(msg, sizeof msg, "HELLO %c %ld\n", is_tank ? 'T' : 'C', id);
  send_line(fd, msg);
  FILE *f = fdopen(fd, "r");
  if (!f)
    return 1;
  char line[LINE];
  int ended = 0;
  while (fgets(line, sizeof line, f)) {
    line[strcspn(line, "\n")] = 0;
    if (!strncmp(line, "OBS ", 4))
      puts("Задание: наблюдение");
    else if (!strncmp(line, "ACT ", 4))
      puts("Задание: выбор действия");
    else
      printf("%s\n", line);
    fflush(stdout);
    if (!strncmp(line, "END ", 4)) {
      ended = 1;
      break;
    }
    if (!strncmp(line, "REJECT ", 7)) {
      fclose(f);
      return 1;
    }
    if (is_tank && (!strncmp(line, "OBS ", 4) || !strncmp(line, "ACT ", 4))) {
      int act = line[0] == 'A', focus = -1;
      char *p = line + 4;
      if (act) {
        focus = (int)strtol(p, &p, 10);
        while (*p == ' ')
          p++;
      }
      World w = {0};
      if (unpack(&w, p) || id >= w.n || w.t[id].hp <= 0)
        continue;
      unsigned seen = 0;
      for (int j = 0; j < w.n; j++)
        if (visible(&w, (int)id, j))
          seen |= 1u << j;
      if (!act)
        snprintf(msg, sizeof msg, "OBS %d %u\n", w.tick, seen);
      else {
        int target = -1;
        for (int j = 0; j < w.n; j++)
          if (seen & (1u << j)) {
            target = j;
            break;
          }
        if (focus >= 0 && focus < w.n && (seen & (1u << focus)))
          target = focus;
        int dx = 0, dy = 0;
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
        snprintf(msg, sizeof msg, "ACT %d %d %d %d\n", w.tick, target, dx, dy);
      }
      printf("Ответ: %s", msg);
      fflush(stdout);
      if (send_line(fd, msg))
        break;
    } else if (!is_tank && !strncmp(line, "COORD ", 6)) {
      int tick;
      unsigned seen;
      if (sscanf(line + 6, "%d %u", &tick, &seen) == 2) {
        int target = -1;
        for (int j = 0; j < MAXT; j++)
          if (seen & (1u << j)) {
            target = j;
            break;
          }
        snprintf(msg, sizeof msg, "COORD %d %d\n", tick, target);
        if (send_line(fd, msg))
          break;
      }
    }
  }
  fclose(f);
  if (!ended) {
    fprintf(stderr, "Связь с сервером потеряна\n");
    return 1;
  }
  return 0;
}
