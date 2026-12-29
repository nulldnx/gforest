#define _POSIX_C_SOURCE 200809L

#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

typedef struct { uint8_t r, g, b; } Color;
typedef struct { char ch; uint8_t r, g, b; bool bold; } Cell;

static const Color BG      = { 0x28, 0x28, 0x28 };
static const Color DARK    = { 0x50, 0x49, 0x45 };
static const Color GRAY    = { 0x92, 0x83, 0x74 };
static const Color SAND    = { 0xA8, 0x99, 0x84 };
static const Color CREAM   = { 0xEB, 0xDB, 0xB2 };
static const Color GREEN   = { 0xA9, 0xB6, 0x65 };
static const Color GREEN_D = { 0x6C, 0x78, 0x2E };
static const Color AQUA    = { 0x89, 0xB4, 0x82 };
static const Color YELLOW  = { 0xD8, 0xA6, 0x57 };
static const Color ORANGE  = { 0xE7, 0x8A, 0x4E };
static const Color RED     = { 0xEA, 0x69, 0x62 };
static const Color BROWN   = { 0x7C, 0x50, 0x36 };

static const Color LEAF_COLS[] = {
    { 0xA9, 0xB6, 0x65 }, { 0xD8, 0xA6, 0x57 },
    { 0xE7, 0x8A, 0x4E }, { 0xEA, 0x69, 0x62 },
    { 0x89, 0xB4, 0x82 },
};

typedef struct { int x, h, crown_w, col_idx; float phase; } Tree;
typedef struct { float x, y, speed, phase; Color col; char ch; } Leaf;
typedef struct { float x, y, vx, vy, phase; } Firefly;

#define MAX_TREES 18
#define MAX_LEAVES 55
#define MAX_FIREFLIES 35
#define MAX_STARS 90

static volatile sig_atomic_t g_running = 1;
static volatile sig_atomic_t g_resized = 1;
static struct termios g_old_tty;
static bool g_tty_saved = false;

static void handle_sigint(int s) { (void)s; g_running = 0; }
static void handle_sigwinch(int s) { (void)s; g_resized = 1; }
static void restore_tty(void) {
    if (g_tty_saved) { tcsetattr(STDIN_FILENO, TCSADRAIN, &g_old_tty); g_tty_saved = false; }
    const char *seq = "\033[0m\033[?25h\033[?1049l";
    (void)!write(STDOUT_FILENO, seq, strlen(seq));
}
static double rand_d(void) { return (double)rand() / (double)RAND_MAX; }
static int rand_ri(int lo, int hi) { return hi <= lo ? lo : lo + (rand() % (hi - lo + 1)); }
static void get_term_size(int *cols, int *rows) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        *cols = ws.ws_col; *rows = ws.ws_row;
    } else { *cols = 80; *rows = 24; }
}
static double now_sec(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}
static void put_cell(Cell *fb, int cols, int rows, int x, int y, char ch, Color c, bool bold) {
    if (x < 0 || x >= cols || y < 0 || y >= rows || ch == ' ') return;
    fb[y * cols + x] = (Cell){ ch, c.r, c.g, c.b, bold };
}
typedef struct { char *data; size_t len, cap; } Buf;
static void buf_append(Buf *b, const char *s, size_t n) {
    if (b->len + n + 1 > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 32768;
        while (ncap < b->len + n + 1) ncap *= 2;
        char *p = realloc(b->data, ncap); if (!p) return;
        b->data = p; b->cap = ncap;
    }
    memcpy(b->data + b->len, s, n); b->len += n; b->data[b->len] = '\0';
}

int main(void) {
    srand((unsigned int)(time(NULL) ^ getpid()));
    struct sigaction sa_i = {0}; sa_i.sa_handler = handle_sigint;
    sigaction(SIGINT, &sa_i, NULL); sigaction(SIGTERM, &sa_i, NULL);
    struct sigaction sa_w = {0}; sa_w.sa_handler = handle_sigwinch;
    sigaction(SIGWINCH, &sa_w, NULL);

    if (tcgetattr(STDIN_FILENO, &g_old_tty) == 0) {
        g_tty_saved = true;
        struct termios raw = g_old_tty;
        raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
        raw.c_cc[VMIN] = 0; raw.c_cc[VTIME] = 0;
        tcsetattr(STDIN_FILENO, TCSADRAIN, &raw);
    }
    atexit(restore_tty);

    char init_seq[128];
    int init_len = snprintf(init_seq, sizeof(init_seq), "\033[?1049h\033[?25l\033[48;2;%u;%u;%um\033[2J\033[H", BG.r, BG.g, BG.b);
    (void)!write(STDOUT_FILENO, init_seq, (size_t)init_len);

    int cols = 80, rows = 24;
    Cell *fb = NULL, *prev_fb = NULL;
    Tree trees[MAX_TREES];
    Leaf leaves[MAX_LEAVES];
    Firefly flies[MAX_FIREFLIES];
    int sx[MAX_STARS], sy[MAX_STARS];
    float sp[MAX_STARS];
    int tree_count = 0, ground_y = 21;
    bool paused = false;
    Buf out = {0};
    double last_time = now_sec(), t_elapsed = 0.0;

    while (g_running) {
        double now = now_sec();
        double dt = now - last_time; if (dt > 0.1) dt = 0.1;
        last_time = now;

        for (;;) {
            fd_set rfds; FD_ZERO(&rfds); FD_SET(STDIN_FILENO, &rfds);
            struct timeval tv = {0, 0};
            if (select(STDIN_FILENO + 1, &rfds, NULL, NULL, &tv) <= 0) break;
            unsigned char ch = 0;
            if (read(STDIN_FILENO, &ch, 1) <= 0) break;
            if (ch == 'q' || ch == 'Q' || ch == 27 || ch == 3) { g_running = 0; break; }
            else if (ch == ' ' || ch == 'p' || ch == 'P') paused = !paused;
            else if (ch == 'r' || ch == 'R') g_resized = 1;
        }
        if (!g_running) break;

        if (g_resized) {
            g_resized = 0;
            get_term_size(&cols, &rows);
            free(fb); free(prev_fb);
            size_t total = (size_t)cols * (size_t)rows;
            fb = calloc(total, sizeof(Cell));
            prev_fb = calloc(total, sizeof(Cell));
            for (size_t i = 0; i < total; i++) prev_fb[i].ch = 0;
            ground_y = rows - 2;

            tree_count = cols / 8;
            if (tree_count > MAX_TREES) tree_count = MAX_TREES;
            if (tree_count < 4) tree_count = 4;
            for (int i = 0; i < tree_count; i++) {
                trees[i].x = rand_ri(3, cols - 4);
                trees[i].h = rand_ri(3, rows > 16 ? 7 : 4);
                trees[i].crown_w = rand_ri(2, 4);
                trees[i].col_idx = rand() % 5;
                trees[i].phase = (float)(rand_d() * 6.28318);
            }
            const char *lch = "*.,~+";
            for (int i = 0; i < MAX_LEAVES; i++) {
                leaves[i].x = (float)(rand_d() * cols);
                leaves[i].y = (float)(rand_d() * ground_y);
                leaves[i].speed = 2.0f + (float)rand_d() * 2.5f;
                leaves[i].phase = (float)(rand_d() * 6.28318);
                leaves[i].col = LEAF_COLS[rand() % 5];
                leaves[i].ch = lch[rand() % 5];
            }
            for (int i = 0; i < MAX_FIREFLIES; i++) {
                flies[i].x = (float)(rand_d() * cols);
                flies[i].y = (float)rand_ri(rows / 3, ground_y - 1);
                flies[i].vx = (float)((rand_d() - 0.5) * 4.5);
                flies[i].vy = (float)((rand_d() - 0.5) * 2.2);
                flies[i].phase = (float)(rand_d() * 6.28318);
            }
            for (int i = 0; i < MAX_STARS; i++) {
                sx[i] = rand_ri(0, cols - 1);
                sy[i] = rand_ri(0, rows > 8 ? rows / 2 : 2);
                sp[i] = (float)(rand_d() * 6.28318);
            }
            char clr[48];
            int clen = snprintf(clr, sizeof(clr), "\033[48;2;%u;%u;%um\033[2J", BG.r, BG.g, BG.b);
            (void)!write(STDOUT_FILENO, clr, (size_t)clen);
        }

        if (!paused && fb && prev_fb) {
            t_elapsed += dt;

            for (int i = 0; i < MAX_LEAVES; i++) {
                Leaf *l = &leaves[i];
                l->y += l->speed * (float)dt;
                l->x += (1.2f + sinf((float)t_elapsed * 2.0f + l->phase) * 2.5f) * (float)dt;
                if (l->x < 0) l->x += (float)cols;
                if (l->x >= cols) l->x -= (float)cols;
                if (l->y >= ground_y) { l->y = (float)rand_ri(0, rows / 4); l->x = (float)(rand_d() * cols); }
            }
            for (int i = 0; i < MAX_FIREFLIES; i++) {
                Firefly *f = &flies[i];
                f->x += f->vx * (float)dt + sinf((float)t_elapsed * 1.4f + f->phase) * (float)dt;
                f->y += f->vy * (float)dt + cosf((float)t_elapsed * 1.1f + f->phase) * (float)(dt * 0.6);
                if (f->x < 1) f->vx = fabsf(f->vx);
                if (f->x > cols - 2) f->vx = -fabsf(f->vx);
                if (f->y < rows / 3) f->vy = fabsf(f->vy);
                if (f->y > ground_y - 1) f->vy = -fabsf(f->vy);
            }

            for (int i = 0; i < cols * rows; i++) fb[i] = (Cell){ ' ', BG.r, BG.g, BG.b, false };

            /* 1. Estrellas coloridas y luna */
            for (int i = 0; i < MAX_STARS; i++) {
                double tw = sin(t_elapsed * 1.8 + sp[i]);
                if (tw < -0.6) continue;
                Color sc = (i % 3 == 0) ? LEAF_COLS[i % 5] : ((tw > 0.35) ? CREAM : GRAY);
                put_cell(fb, cols, rows, sx[i], sy[i], (tw > 0.4 && i % 6 == 0) ? '*' : ((i % 9 == 0) ? '+' : '.'), sc, tw > 0.45);
            }
            if (cols > 18 && rows > 10) {
                put_cell(fb, cols, rows, cols - 10, 2, '(', CREAM, true);
                put_cell(fb, cols, rows, cols - 9,  2, ' ', CREAM, false);
                put_cell(fb, cols, rows, cols - 10, 1, '.', YELLOW, false);
                put_cell(fb, cols, rows, cols - 10, 3, '\'', YELLOW, false);
            }

            /* 2. Árboles otoñales meciendo */
            for (int i = 0; i < tree_count; i++) {
                Tree *tr = &trees[i];
                Color lc = LEAF_COLS[tr->col_idx];
                int sway = (sin(t_elapsed * 1.3 + tr->phase) > 0.55) ? 1 : ((sin(t_elapsed * 1.3 + tr->phase) < -0.55) ? -1 : 0);
                for (int h = 0; h < tr->h; h++) {
                    put_cell(fb, cols, rows, tr->x, ground_y - 1 - h, '|', BROWN, false);
                }
                int cy = ground_y - 1 - tr->h;
                for (int dy = -2; dy <= 1; dy++) {
                    int w = tr->crown_w - abs(dy);
                    if (w < 1) w = 1;
                    for (int dx = -w; dx <= w; dx++) {
                        int tx = tr->x + dx + (dy < 0 ? sway : 0);
                        int ty = cy + dy;
                        char ch = ((dx + dy + i) % 3 == 0) ? '@' : (((dx + i) % 2 == 0) ? '#' : '*');
                        put_cell(fb, cols, rows, tx, ty, ch, (dy == -2) ? CREAM : lc, dy < 0);
                    }
                }
                /* Pequeño búho con ojos parpadeantes en el primer árbol */
                if (i == 0 && cy + 2 < ground_y - 1) {
                    bool blink = ((int)(t_elapsed * 0.7) % 5) == 0;
                    put_cell(fb, cols, rows, tr->x - 1, cy + 2, '(', SAND, false);
                    put_cell(fb, cols, rows, tr->x,     cy + 2, blink ? '-' : 'o', YELLOW, true);
                    put_cell(fb, cols, rows, tr->x + 1, cy + 2, blink ? '-' : 'o', YELLOW, true);
                    put_cell(fb, cols, rows, tr->x + 2, cy + 2, ')', SAND, false);
                }
            }

            /* 3. Suelo con hojas caídas, flores silvestres y pasto */
            for (int x = 0; x < cols; x++) {
                char ch = ((x * 11) % 7 == 0) ? ',' : ((x % 3 == 0) ? '^' : '_');
                Color gc = ((x * 11) % 7 == 0) ? LEAF_COLS[x % 4] : ((x % 3 == 0) ? GREEN : GREEN_D);
                put_cell(fb, cols, rows, x, ground_y, ch, gc, false);
                if (x % 13 == 4) {
                    Color fc = (x % 3 == 0) ? RED : ((x % 3 == 1) ? YELLOW : AQUA);
                    put_cell(fb, cols, rows, x, ground_y - 1, '*', fc, true);
                    put_cell(fb, cols, rows, x, ground_y, '|', GREEN, false);
                }
                if (ground_y + 1 < rows) put_cell(fb, cols, rows, x, ground_y + 1, (x % 5 == 0) ? '.' : ' ', DARK, false);
            }
            /* Setitas rojas/naranjas/crema */
            for (int x = 9; x < cols; x += 22) {
                put_cell(fb, cols, rows, x, ground_y, '|', CREAM, false);
                put_cell(fb, cols, rows, x, ground_y - 1, '^', (x % 3 == 0) ? RED : ((x % 3 == 1) ? ORANGE : CREAM), true);
            }

            /* 4. Hojas cayendo */
            for (int i = 0; i < MAX_LEAVES; i++) {
                put_cell(fb, cols, rows, (int)leaves[i].x, (int)leaves[i].y, leaves[i].ch, leaves[i].col, false);
            }

            /* 5. Luciérnagas parpadeando */
            for (int i = 0; i < MAX_FIREFLIES; i++) {
                double glow = sin(t_elapsed * 3.8 + flies[i].phase);
                if (glow < -0.25) continue;
                put_cell(fb, cols, rows, (int)flies[i].x, (int)flies[i].y,
                         (glow > 0.5) ? '*' : '.', (glow > 0.5) ? CREAM : ((i % 4 == 0) ? AQUA : YELLOW), glow > 0.35);
            }

            /* Render incremental */
            out.len = 0; char tmp[64];
            int lr = -1, lg = -1, lb = -1, lbold = -1;
            int nbg = snprintf(tmp, sizeof(tmp), "\033[48;2;%u;%u;%um", BG.r, BG.g, BG.b);
            buf_append(&out, tmp, (size_t)nbg);
            for (int y = 0; y < rows; y++) {
                for (int x = 0; x < cols; x++) {
                    int idx = y * cols + x;
                    Cell *c = &fb[idx], *p = &prev_fb[idx];
                    if (c->ch == p->ch && c->r == p->r && c->g == p->g && c->b == p->b && c->bold == p->bold) continue;
                    int n = snprintf(tmp, sizeof(tmp), "\033[%d;%dH", y + 1, x + 1);
                    buf_append(&out, tmp, (size_t)n);
                    if (c->r != lr || c->g != lg || c->b != lb || (int)c->bold != lbold) {
                        n = snprintf(tmp, sizeof(tmp), "\033[%d;38;2;%u;%u;%um", c->bold ? 1 : 0, c->r, c->g, c->b);
                        buf_append(&out, tmp, (size_t)n);
                        lr = c->r; lg = c->g; lb = c->b; lbold = (int)c->bold;
                    }
                    buf_append(&out, &c->ch, 1); *p = *c;
                }
            }
            if (out.len > (size_t)nbg) (void)!write(STDOUT_FILENO, out.data, out.len);
        }
        struct timespec ts = { 0, 33000000L };
        nanosleep(&ts, NULL);
    }
    free(fb); free(prev_fb); free(out.data);
    return 0;
}
