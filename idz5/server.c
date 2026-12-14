#define _POSIX_C_SOURCE 200809L
#include "common.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#define MAXC 64
#define IMPACTS (MAXT * 1001)
/* UDP: участник это адрес IP+порт; граница сообщения совпадает с датаграммой. */
typedef struct {
  struct sockaddr_in addr;
  int role, id, ready;
  long long seen; /* момент последней датаграммы, TTL 1600 мс */
  char pending[LINE]; /* неотвеченное задание для повтора */
  long long pfirst, plast;
  char endmsg[LINE]; /* неотправленный END до ACK */
  long long efirst, elast;
} Peer;
typedef struct {
  int due, source, target;
} Impact;
static Peer c[MAXC];
static int sock;
static int finishing;
static World w;
static int phase, waiting[MAXT + 2], got[MAXT + 2], target[MAXT], mx[MAXT],
    my[MAXT], focus[2], shots, hits, kills;
static unsigned seen[MAXT], rng;
static Impact impacts[IMPACTS];
static int impact_count;
static volatile sig_atomic_t stop;
static void sig(int x) {
  (void)x;
  stop = 1;
}
static long long now(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static int same(const struct sockaddr_in *a, const struct sockaddr_in *b) {
  return a->sin_addr.s_addr == b->sin_addr.s_addr && a->sin_port == b->sin_port;
}
static int peer(const struct sockaddr_in *a) {
  for (int i = 0; i < MAXC; i++)
    if (c[i].role && same(&c[i].addr, a))
      return i;
  return -1;
}
static int slot(const struct sockaddr_in *a) {
  int i = peer(a);
  if (i >= 0 || finishing)
    return i >= 0 ? i : -1; /* во время END новые адреса не регистрируются */
  for (i = 0; i < MAXC; i++)
    if (!c[i].role) {
      memset(&c[i], 0, sizeof c[i]);
      c[i].addr = *a;
      c[i].seen = now();
      return i;
    }
  return -1;
}
/* Участник удаляется по TTL или по BYE: ID освобождается. */
static void drop(int i) {
  memset(&c[i], 0, sizeof c[i]);
}
/* Каждая датаграмма есть одна строка с LF; уже имеющийся LF не дублируется. */
static void sendraw(int i, const char *s) {
  char b[LINE];
  size_t n = strlen(s);
  if (n && s[n - 1] == '\n')
    n--;
  if (n + 1 >= sizeof b)
    return;
  memcpy(b, s, n);
  b[n] = '\n';
  sendto(sock, b, n + 1, 0, (void *)&c[i].addr, sizeof c[i].addr);
}
static void sendfmt(int i, const char *fmt, ...) {
  char b[LINE];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  if (n >= 0 && (size_t)n < sizeof b)
    sendraw(i, b);
}
/* Задание запоминается: неотвеченное повторяется каждые 150 мс до 1 с. */
static void assign(int i, const char *s) {
  snprintf(c[i].pending, sizeof c[i].pending, "%s", s);
  c[i].pfirst = c[i].plast = now();
  sendraw(i, s);
}
/* END хранится отдельно: повтор каждые 100 мс до ACK либо 500 мс. */
static void end_send(int i, const char *s) {
  snprintf(c[i].endmsg, sizeof c[i].endmsg, "%s", s);
  c[i].efirst = c[i].elast = now();
  sendraw(i, s);
}
static void event(const char *fmt, ...) {
  char b[LINE];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(b, sizeof b, fmt, ap);
  va_end(ap);
  if (n < 0 || (size_t)n >= sizeof b)
    return;
  for (int i = 0; i < MAXC; i++)
    if (c[i].role == 'O')
      sendraw(i, b); /* FIELD и события доставляются best effort */
}
static void snapshot(int i) {
  char state[LINE - 32];
  pack(&w, state, sizeof state);
  sendfmt(i, "SNAPSHOT %s", state);
}
static int player(int role, int id) {
  for (int i = 0; i < MAXC; i++)
    if (c[i].role == role && c[i].id == id)
      return i;
  return -1;
}
/* Числовые поля кадров разбираются целиком и с проверкой переполнения. */
static int fields(const char *s, const char *prefix, int *values, int count) {
  size_t n = strlen(prefix);
  if (strncmp(s, prefix, n) || s[n] != ' ')
    return 0;
  s += n;
  for (int i = 0; i < count; i++) {
    if (*s != ' ')
      return 0;
    while (*s == ' ')
      s++;
    char *end;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (s == end || errno || v < INT_MIN || v > INT_MAX)
      return 0;
    values[i] = (int)v;
    s = end;
  }
  while (*s == ' ')
    s++;
  return *s == 0;
}
static void message(int i, char *s) {
  Peer *p = &c[i];
  if (!strcmp(s, "PING")) {
    p->seen = now();
    /* Без PONG при недоставленном END клиент ждал бы вечно. */
    if (p->endmsg[0])
      sendraw(i, p->endmsg);
    else
      sendraw(i, "PONG");
    return;
  }
  if (!strcmp(s, "BYE")) {
    printf("Отключение %c %d (BYE)\n", p->role, p->id);
    fflush(stdout);
    drop(i);
    return;
  }
  if (!strcmp(s, "ACK")) {
    /* Запись удаляется только когда END ещё не подтверждён клиентом. */
    if (p->endmsg[0])
      drop(i);
    return;
  }
  if (!strncmp(s, "HELLO ", 6)) {
    char role = s[6];
    int id, parsed[1];
    if (finishing || (role != 'T' && role != 'C' && role != 'O') ||
        !fields(s + 6,
                role == 'T'   ? "T"
                : role == 'C' ? "C"
                              : "O",
                parsed, 1) ||
        (id = parsed[0]) < 0 ||
        (role == 'T' && (id >= w.n || w.t[id].hp <= 0)) ||
        (role == 'C' && id > 1) ||
        ((role == 'T' || role == 'C') && player(role, id) >= 0 &&
         player(role, id) != i) ||
        (p->role && (p->role != role || p->id != id))) {
      /* Некорректный формат, смена роли или роль занята другим адресом: отказ. */
      sendraw(i, "REJECT роль недоступна");
      return;
    }
    int fresh = !p->role;
    /* Повтор HELLO с того же адреса идемпотентен, pending не сбрасывается. */
    p->role = role;
    p->id = id;
    p->seen = now();
    if (fresh) {
      printf("Регистрация %c %d\n", role, id);
      fflush(stdout);
    }
    sendfmt(i, "WELCOME %c %d", role, id);
    if (role == 'O')
      snapshot(i); /* наблюдатель получает состояние при регистрации */
    return;
  }
  if (!p->role) {
    drop(i); /* посторонние кадры от незарегистрированных адресов не храним */
    return;
  }
  p->seen = now();
  int tick, a, b, d, v[4];
  unsigned bits;
  if (p->role == 'T' && phase == 1 && p->ready == phase &&
      fields(s, "OBS", v, 2) &&
      (tick = v[0], bits = (unsigned)v[1], v[1] >= 0) && tick == w.tick &&
      waiting[p->id] && !got[p->id]) {
    unsigned valid = 0;
    for (int j = 0; j < w.n; j++)
      if ((bits & (1u << j)) && visible(&w, p->id, j))
        valid |= 1u << j;
    seen[p->id] = valid;
    got[p->id] = 1;
    p->pending[0] = 0;
    event("OBS %d %d %u наблюдение\n", tick, p->id, valid);
  } else if (p->role == 'C' && phase == 2 && p->ready == phase &&
             fields(s, "COORD", v, 2) && (tick = v[0], a = v[1], 1) &&
             tick == w.tick && waiting[MAXT + p->id] && !got[MAXT + p->id]) {
    unsigned known = 0;
    for (int j = 0; j < w.n; j++)
      if (w.t[j].team == p->id)
        known |= seen[j];
    focus[p->id] = (a >= 0 && a < w.n && (known & (1u << a))) ? a : -1;
    got[MAXT + p->id] = 1;
    p->pending[0] = 0;
    event("FOCUS %d %d %d выбор цели координатором\n", tick, p->id,
          focus[p->id]);
  } else if (p->role == 'T' && phase == 3 && p->ready == phase &&
             fields(s, "ACT", v, 4) &&
             (tick = v[0], a = v[1], b = v[2], d = v[3], 1) && tick == w.tick &&
             waiting[p->id] && !got[p->id]) {
    target[p->id] = (a >= 0 && a < w.n && (seen[p->id] & (1u << a))) ? a : -1;
    if (b >= -1 && b <= 1 && d >= -1 && d <= 1 && abs(b) + abs(d) <= 1) {
      mx[p->id] = b;
      my[p->id] = d;
    }
    got[p->id] = 1;
    p->pending[0] = 0;
    event("INTENT %d %d %d %d %d намерение и цель\n", tick, p->id,
          target[p->id], mx[p->id], my[p->id]);
  }
}
/* poll не блокирует цикл: таймаут короткий, датаграммы вычитываются до конца. */
static void network(int timeout) {
  struct pollfd f = {sock, POLLIN, 0};
  if (poll(&f, 1, timeout) <= 0)
    return;
  for (;;) {
    char b[LINE + 1];
    struct sockaddr_in a;
    socklen_t al = sizeof a;
    ssize_t z = recvfrom(sock, b, sizeof b, MSG_DONTWAIT, (void *)&a, &al);
    if (z < 0)
      return;
    /* Требуется ровно одна строка с LF; усеченные, содержащие NUL
       или несколько LF датаграммы отбрасываются. */
    if (z < 2 || z >= LINE || b[z - 1] != '\n' || memchr(b, '\0', (size_t)z) ||
        memchr(b, '\n', (size_t)z - 1))
      continue;
    b[z - 1] = 0;
    int i = slot(&a);
    if (i >= 0) {
      c[i].seen = now();
      message(i, b);
    }
  }
}
/* Повторы заданий, END и TTL участников. */
static void maintenance(void) {
  long long t = now();
  for (int i = 0; i < MAXC; i++) {
    if (!c[i].role)
      continue;
    if (t - c[i].seen > 1600) {
      printf("Отключение %c %d (таймаут)\n", c[i].role, c[i].id);
      fflush(stdout);
      drop(i);
      continue;
    }
    if (c[i].pending[0] && t - c[i].plast >= 150 && t - c[i].pfirst < 1000) {
      sendraw(i, c[i].pending);
      c[i].plast = t;
    }
    if (c[i].endmsg[0] && t - c[i].elast >= 100 && t - c[i].efirst < 500) {
      sendraw(i, c[i].endmsg);
      c[i].elast = t;
    }
  }
}
static int read_int(FILE *f, int *value) {
  char text[128], *end;
  if (fscanf(f, "%127s", text) != 1)
    return 0;
  errno = 0;
  long n = strtol(text, &end, 10);
  if (errno || *end || n < INT_MIN || n > INT_MAX)
    return 0;
  *value = (int)n;
  return 1;
}
static int scenario(const char *path) {
  FILE *f = fopen(path, "r");
  if (!f)
    return -1;
  int ok = 0;
  char row[128];
  if ((!read_int(f, &w.w) || !read_int(f, &w.h)) || w.w < 1 || w.h < 1 ||
      w.w > MAXW || w.h > MAXW)
    goto done;
  for (int y = 0; y < w.h; y++) {
    if (fscanf(f, "%127s", row) != 1 || (int)strlen(row) != w.w)
      goto done;
    for (int x = 0; x < w.w; x++) {
      if (row[x] != '.' && row[x] != '#')
        goto done;
      w.map[y * w.w + x] = row[x];
    }
  }
  if (!read_int(f, &w.n) || w.n < 2 || w.n > MAXT)
    goto done;
  int teams[2] = {0};
  for (int i = 0; i < w.n; i++) {
    Tank *t = &w.t[i];
    if ((!read_int(f, &t->team) || !read_int(f, &t->x) || !read_int(f, &t->y) ||
         !read_int(f, &t->hp) || !read_int(f, &t->range)) ||
        t->team < 0 || t->team > 1 || t->x < 0 || t->x >= w.w || t->y < 0 ||
        t->y >= w.h || t->hp < 1 || t->hp > 100000 || t->range < 1 ||
        t->range > MAXW * 2 || w.map[t->y * w.w + t->x] == '#')
      goto done;
    for (int j = 0; j < i; j++)
      if (t->x == w.t[j].x && t->y == w.t[j].y)
        goto done;
    teams[t->team]++;
  }
  if (!teams[0] || !teams[1] ||
      (!read_int(f, &w.damage) || !read_int(f, &w.accuracy) ||
       !read_int(f, &w.hit_delay) || !read_int(f, &w.limit) ||
       !read_int(f, &w.order) || !read_int(f, &w.strategy)) ||
      w.damage < 1 || w.damage > 100000 || w.accuracy < 0 || w.accuracy > 100 ||
      w.hit_delay < 0 || w.hit_delay > 1000 || w.limit < 0 ||
      w.limit > 1000000 || w.order < 0 || w.order > 1 || w.strategy < 0 ||
      w.strategy > 1)
    goto done;
  if (fscanf(f, "%127s", row) == 1)
    goto done;
  ok = 1;
done:
  fclose(f);
  return ok ? 0 : -1;
}
static int check(void) {
  for (int i = 0; i < w.n; i++) {
    Tank *t = &w.t[i];
    if (t->hp < 0)
      return 0;
    if (t->hp == 0)
      continue;
    if (t->x < 0 || t->x >= w.w || t->y < 0 || t->y >= w.h ||
        w.map[t->y * w.w + t->x] == '#')
      return 0;
    for (int j = 0; j < i; j++)
      if (w.t[j].hp > 0 && t->x == w.t[j].x && t->y == w.t[j].y)
        return 0;
  }
  return 1;
}
/* Проверка всех заявок по старым позициям исключает обмен и конфликты. */
static void moves(void) {
  int valid[MAXT] = {0};
  for (int i = 0; i < w.n; i++)
    if (w.t[i].hp > 0 && (mx[i] || my[i])) {
      int x = w.t[i].x + mx[i], y = w.t[i].y + my[i];
      valid[i] =
          x >= 0 && x < w.w && y >= 0 && y < w.h && w.map[y * w.w + x] != '#';
      for (int j = 0; j < w.n; j++)
        if (w.t[j].hp > 0 && w.t[j].x == x && w.t[j].y == y)
          valid[i] = 0;
      for (int j = 0; j < w.n; j++)
        if (i != j && w.t[j].hp > 0 && (mx[j] || my[j]) &&
            w.t[j].x + mx[j] == x && w.t[j].y + my[j] == y)
          valid[i] = 0;
      if (!valid[i])
        event("CONFLICT %d %d %d %d конфликт клетки\n", w.tick, i, x, y);
    }
  for (int i = 0; i < w.n; i++)
    if (valid[i]) {
      int x = w.t[i].x, y = w.t[i].y;
      w.t[i].x += mx[i];
      w.t[i].y += my[i];
      event("MOVE %d %d %d %d %d %d перемещение\n", w.tick, i, x, y, w.t[i].x,
            w.t[i].y);
    }
}
static void fire(void) {
  for (int i = 0; i < w.n; i++)
    if (w.t[i].hp > 0 && target[i] >= 0) {
      int j = target[i];
      event("TARGET %d %d %d выбор цели\n", w.tick, i, j);
      if (!visible(&w, i, j)) {
        event("BLOCKED %d %d %d линия закрыта\n", w.tick, i, j);
        continue;
      }
      shots++;
      rng = rng * 1664525u + 1013904223u;
      event("SHOT %d %d %d выстрел\n", w.tick, i, j);
      /* Старшие биты не имеют короткого чередования младшего бита LCG. */
      if ((rng >> 16) % 100u < (unsigned)w.accuracy) {
        if (impact_count < IMPACTS)
          impacts[impact_count++] = (Impact){w.tick + w.hit_delay, i, j};
        else {
          event("ERROR очередь попаданий переполнена\n");
          stop = 1;
        }
      } else
        event("MISS %d %d %d промах\n", w.tick, i, j);
    }
}
/* Сначала суммируем попадания, затем одновременно меняем HP всех целей. */
static void apply_impacts(void) {
  int damage[MAXT] = {0};
  for (int k = 0; k < impact_count;) {
    Impact v = impacts[k];
    if (v.due > w.tick) {
      k++;
      continue;
    }
    impacts[k] = impacts[--impact_count];
    if (w.t[v.target].hp > 0) {
      damage[v.target] += w.damage;
      hits++;
      event("HIT %d %d %d попадание\n", w.tick, v.source, v.target);
    } else
      event("EXPIRED %d %d %d цель уничтожена\n", w.tick, v.source, v.target);
  }
  for (int i = 0; i < w.n; i++)
    if (damage[i]) {
      int old = w.t[i].hp;
      w.t[i].hp = old > damage[i] ? old - damage[i] : 0;
      event("DAMAGE %d %d %d %d повреждение\n", w.tick, i, old, w.t[i].hp);
      if (!w.t[i].hp) {
        kills++;
        event("DESTROY %d уничтожение такт=%d\n", i, w.tick);
        int p = player('T', i);
        if (p >= 0)
          end_send(p, "END destroyed уничтожен");
      }
    }
}
static int complete(void) {
  for (int i = 0; i < MAXT + 2; i++)
    if (waiting[i] && !got[i])
      return 0;
  return 1;
}
/* Фазы: 1 донесения, 2 решение координаторов, 3 намерения танков. */
static void begin_phase(int p) {
  phase = p;
  memset(waiting, 0, sizeof waiting);
  memset(got, 0, sizeof got);
  char state[LINE - 64];
  pack(&w, state, sizeof state);
  if (p == 1 || p == 3) {
    for (int i = 0; i < w.n; i++)
      if (w.t[i].hp > 0) {
        int cidx = player('T', i);
        if (cidx >= 0) {
          waiting[i] = 1;
          c[cidx].ready = p;
          char task[LINE - 32];
          if (p == 1)
            snprintf(task, sizeof task, "OBS %s", state);
          else
            snprintf(task, sizeof task, "ACT %d %s", focus[w.t[i].team], state);
          assign(cidx, task);
        }
      }
  } else {
    for (int t = 0; t < 2; t++) {
      int cidx = player('C', t);
      if (cidx >= 0) {
        unsigned bits = 0;
        for (int i = 0; i < w.n; i++)
          if (w.t[i].team == t)
            bits |= seen[i];
        waiting[MAXT + t] = 1;
        c[cidx].ready = p;
        char task[LINE - 32];
        snprintf(task, sizeof task, "COORD %d %u", w.tick, bits);
        assign(cidx, task);
      }
    }
  }
}
static int parse_num(const char *s, long min, long max, long *v) {
  char *e;
  errno = 0;
  *v = strtol(s, &e, 10);
  return !errno && *s && !*e && *v >= min && *v <= max;
}
int main(int argc, char **argv) {
  if (argc != 6) {
    fprintf(stderr, "usage: server bind_ipv4 port scenario seed delay_ms\n");
    return 1;
  }
  long port, seed, delay;
  if (!parse_num(argv[2], 1, 65535, &port) ||
      !parse_num(argv[4], 0, 2147483647, &seed) ||
      !parse_num(argv[5], 0, 60000, &delay) || scenario(argv[3])) {
    fprintf(stderr, "Некорректные параметры или сценарий\n");
    return 1;
  }
  rng = (unsigned)seed;
  signal(SIGINT, sig);
  signal(SIGTERM, sig);
  signal(SIGPIPE, SIG_IGN);
  sock = socket(AF_INET, SOCK_DGRAM, 0);
  struct sockaddr_in a = {.sin_family = AF_INET,
                          .sin_port = htons((unsigned short)port)};
  if (sock < 0 || inet_pton(AF_INET, argv[1], &a.sin_addr) != 1) {
    fprintf(stderr, "Ошибка адреса\n");
    return 1;
  }
  if (bind(sock, (void *)&a, sizeof a)) {
    perror("bind");
    return 1;
  }
  printf("Сервер ожидает участников на %s:%ld\n", argv[1], port);
  fflush(stdout);
  int started = 0, ended = 0;
  long long deadline = 0;
  const char *reason = "interrupted";
  while (!stop && !ended) {
    network(20);
    maintenance();
    if (!started) {
      int ready = player('C', 0) >= 0 && player('C', 1) >= 0;
      for (int i = 0; i < w.n; i++)
        ready = ready && player('T', i) >= 0;
      if (!ready)
        continue;
      started = 1;
      phase = 0;
      deadline = now();
      event("START бой начался\n");
    }
    /* У отсутствующих или не ответивших участников остаются пассивные действия.
     */
    if (phase == 0 && now() >= deadline) {
      w.tick++;
      memset(seen, 0, sizeof seen);
      for (int i = 0; i < w.n; i++) {
        target[i] = -1;
        mx[i] = my[i] = 0;
      }
      focus[0] = focus[1] = -1;
      begin_phase(1);
      deadline = now() + 1000;
    } else if (phase >= 1 && phase <= 3 && (complete() || now() >= deadline)) {
      if (phase < 3) {
        begin_phase(phase + 1);
        deadline = now() + 1000;
      } else {
        phase = 4;
        if (w.order == 0) {
          fire();
          moves();
        } else {
          moves();
          fire();
        }
        apply_impacts();
        if (!check()) {
          reason = "invariant_error";
          ended = 1;
        }
        char state[LINE - 32];
        pack(&w, state, sizeof state);
        event("FIELD %s\n", state);
        int alive[2] = {0};
        for (int i = 0; i < w.n; i++)
          if (w.t[i].hp > 0)
            alive[w.t[i].team]++;
        if (!alive[0] || !alive[1]) {
          reason =
              !alive[0] && !alive[1] ? "draw" : (!alive[0] ? "team1" : "team0");
          ended = 1;
        } else if (w.limit && w.tick >= w.limit) {
          reason = "limit";
          ended = 1;
        }
        phase = 0;
        deadline = now() + delay;
      }
    }
  }
  if (stop)
    reason = "interrupted";
  /* При завершающей фазе END повторяется до ACK каждого участника или 500 мс. */
  phase = 0;
  char end[LINE];
  snprintf(end, sizeof end,
           "END %s tick=%d shots=%d hits=%d destroyed=%d pending=%d итог",
           reason, w.tick, shots, hits, kills, impact_count);
  finishing = 1;
  long long first = now();
  for (int i = 0; i < MAXC; i++) {
    if (c[i].role) {
      c[i].pending[0] = 0; /* при завершении игровые повторы не нужны */
      end_send(i, end);
    }
  }
  while (now() - first < 500) {
    int need = 0;
    for (int i = 0; i < MAXC; i++)
      if (c[i].role && c[i].endmsg[0])
        need = 1;
    if (!need)
      break;
    network(10);
    maintenance();
  }
  close(sock);
  return !strcmp(reason, "invariant_error") ? 1 : 0;
}
