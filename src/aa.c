// ascii-anything: any image/video ffmpeg can read -> terminal cells, in real time.
// build: make
// use:   ./aa movie.mp4 [-m half|quad|ascii] [-c cols] [-r rows] [-f fps] [-t tolerance] [--bench]
//
// 4 stages:  DECODE (ffmpeg) -> CELLS (pixels to glyph+colours) -> DIFF (skip unchanged) -> WRITE
#define _GNU_SOURCE
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

typedef struct { uint8_t glyph, fg[3], bg[3], hasbg; } Cell;   // the engine's only currency
enum { HALF, QUAD, ASCII };
static const int PW[] = {1, 2, 4}, PH[] = {2, 2, 8};           // source pixels per cell
static const char *QUADS[16] = {" ","▘","▝","▀","▖","▌","▞","▛","▗","▚","▐","▜","▄","▙","▟","█"};
static const char RAMP[] = " .`:-~=+*coaP#%@";                 // dark -> bright
static volatile sig_atomic_t stop;
static void on_sig(int s) { (void)s; stop = 1; }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static int lum(const uint8_t *p) { return (p[0] * 54 + p[1] * 183 + p[2] * 19) >> 8; }

// ---------- CELLS: one function per look ----------
static void cell_half(const uint8_t *px, int stride, Cell *c) {
    c->glyph = 3; c->hasbg = 1;                                 // upper half block
    memcpy(c->fg, px, 3); memcpy(c->bg, px + stride, 3);
}
// try all 8 ways to split a 2x2 block into two flat colours, keep the least wrong
static void cell_quad(const uint8_t *px, int stride, Cell *c) {
    const uint8_t *p[4] = {px, px + 3, px + stride, px + stride + 3};
    int sum[3] = {0}; for (int i = 0; i < 4; i++) for (int k = 0; k < 3; k++) sum[k] += p[i][k];
    int best = 0; float bs = -1;
    for (int m = 1; m <= 8; m++) {                              // m=8 is the complement of 7
        int n = __builtin_popcount(m); float s = 0;
        for (int k = 0; k < 3; k++) {
            int a = 0; for (int i = 0; i < 4; i++) if (m >> i & 1) a += p[i][k];
            int b = sum[k] - a; s += (float)a * a / n + (float)b * b / (4 - n);
        }
        if (s > bs) bs = s, best = m;
    }
    int n = __builtin_popcount(best);
    for (int k = 0; k < 3; k++) {
        int a = 0; for (int i = 0; i < 4; i++) if (best >> i & 1) a += p[i][k];
        c->fg[k] = a / n; c->bg[k] = (sum[k] - a) / (4 - n);
    }
    c->glyph = best; c->hasbg = 1;
}
// real characters: strong edge -> line along it, otherwise brightness -> density
static void cell_ascii(const uint8_t *px, int stride, Cell *c) {
    int L[8][4], sum[3] = {0}, tot = 0;
    for (int y = 0; y < 8; y++) for (int x = 0; x < 4; x++) {
        const uint8_t *p = px + y * stride + x * 3;
        for (int k = 0; k < 3; k++) sum[k] += p[k];
        tot += L[y][x] = lum(p);
    }
    int gx = 0, gy = 0;
    for (int y = 0; y < 8; y++) gx += L[y][2] + L[y][3] - L[y][0] - L[y][1];
    for (int x = 0; x < 4; x++) gy += L[4][x]+L[5][x]+L[6][x]+L[7][x] - L[0][x]-L[1][x]-L[2][x]-L[3][x];
    int mean = tot / 32, g = abs(gx) + abs(gy);
    c->hasbg = 0; memset(c->bg, 0, 3);
    if (g > 16 * 48) {
        int ax = abs(gx), ay = abs(gy);
        c->glyph = ax > 2 * ay ? '|' : ay > 2 * ax ? '-' : (gx > 0) == (gy > 0) ? '/' : '\\';
    } else c->glyph = RAMP[mean * 15 / 255];
    int mx = sum[0] > sum[1] ? sum[0] : sum[1]; if (sum[2] > mx) mx = sum[2];
    float want = 80 + 175 * sqrtf(mean / 255.f), gain = mx ? want * 32 / mx : 0; // glyph is thin: lift the ink
    for (int k = 0; k < 3; k++) { float v = sum[k] * gain / 32; c->fg[k] = v > 255 ? 255 : v; }
}

// ---------- DIFF + WRITE ----------
static char *num(char *o, int v) {
    if (v >= 100) *o++ = '0' + v / 100;
    if (v >= 10) *o++ = '0' + v / 10 % 10;
    *o++ = '0' + v % 10; return o;
}
static char *rgb(char *o, int which, const uint8_t *c) {
    o = num(o, which); memcpy(o, ";2;", 3); o += 3;
    o = num(o, c[0]); *o++ = ';'; o = num(o, c[1]); *o++ = ';'; return num(o, c[2]);
}
static int dist(const uint8_t *a, const uint8_t *b) {             // worst channel difference
    int m = 0; for (int k = 0; k < 3; k++) { int d = abs(a[k] - b[k]); if (d > m) m = d; } return m;
}
// How different does the cell LOOK? Compare painted quadrants, not glyph ids, so
// "left half red on blue" and "right half blue on red" count as the same picture.
static int cell_err(const Cell *a, const Cell *b, int mode) {
    if (mode == ASCII) {
        if (a->glyph == ' ' && b->glyph == ' ') return 0;
        int d = dist(a->fg, b->fg); return a->glyph == b->glyph ? d : d + 40;
    }
    int m = 0;
    for (int i = 0; i < 4; i++) {
        int d = dist(a->glyph >> i & 1 ? a->fg : a->bg, b->glyph >> i & 1 ? b->fg : b->bg);
        if (d > m) m = d;
    }
    return m;
}
typedef struct { uint8_t fg[3], bg[3]; int hf, hb; } Pen;        // colours active in the terminal
static int ndig(int v) { return v >= 100 ? 3 : v >= 10 ? 2 : 1; }
static int rgb_cost(const uint8_t *c) { return 8 + ndig(c[0]) + ndig(c[1]) + ndig(c[2]); }
// Cheapest way to draw a cell with the pen we already hold. Sets *c to what is really drawn.
static void pick(Cell *c, const Pen *p, int tol, int mode) {
    if (mode == ASCII) { if (p->hf && (c->glyph == ' ' || dist(c->fg, p->fg) <= tol)) memcpy(c->fg, p->fg, 3); return; }
    Cell opt[4]; int slack[4] = {tol, tol, tol / 2, tol / 2}, n = 0,  best = 0, bc = 1 << 30;
    opt[n++] = *c;                                               // as is
    Cell sw = *c; sw.glyph = 15 - c->glyph; memcpy(sw.fg, c->bg, 3); memcpy(sw.bg, c->fg, 3); opt[n++] = sw; // inverted
    if (dist(c->fg, c->bg) <= tol) {                             // flat cell: one colour is enough
        Cell f = *c; for (int k = 0; k < 3; k++) f.fg[k] = f.bg[k] = (c->fg[k] + c->bg[k]) / 2;
        f.glyph = 0; if (p->hf) memcpy(f.fg, p->fg, 3); 
        opt[n++] = f;                                            // space, paints only bg
        f.glyph = 15; for (int k = 0; k < 3; k++) f.fg[k] = (c->fg[k] + c->bg[k]) / 2;
        if (p->hb) memcpy(f.bg, p->bg, 3);
        opt[n++] = f;                                            // full block, paints only fg
    }
    for (int i = 0; i < n; i++) {
        Cell *o = &opt[i]; int cost = o->glyph ? 3 : 1;
        if (p->hf && dist(o->fg, p->fg) <= slack[i]) memcpy(o->fg, p->fg, 3); else if (o->glyph) cost += rgb_cost(o->fg);
        if (p->hb && dist(o->bg, p->bg) <= slack[i]) memcpy(o->bg, p->bg, 3); else if (o->glyph != 15) cost += rgb_cost(o->bg);
        if (cost < bc) bc = cost, best = i;
    }
    *c = opt[best];
}
// `shown` = what the terminal really holds, so error can never pile up unseen.
// `budget` = bytes we may spend (0 = no limit): worst-looking cells first, the rest wait and gain priority.
static char *emit(char *o, const Cell *cur, Cell *shown, uint8_t *age, int W, int H, int tol, int full, int mode, int budget) {
    static float per_cell = 20; int hist[1024] = {0}, N = W * H, cut = 0, sent = 0;
    static uint16_t *pri; if (!pri) pri = malloc(N * sizeof *pri);
    char *start = o;
    for (int i = 0; i < N; i++) {
        int e = full ? 1023 : cell_err(&cur[i], &shown[i], mode);
        if (e <= tol) { pri[i] = 0; age[i] = 0; continue; }
        e += e * age[i] / 2; pri[i] = e > 1023 ? 1023 : e; hist[pri[i]]++;
    }
    if (budget && !full) {
        int room = budget / per_cell; cut = 1023;
        while (cut > 0 && (room -= hist[cut]) > 0) cut--;
    }
    Pen p = {0};
    memcpy(o, "\x1b[?2026h", 8); o += 8;                         // synchronized update: no tearing
    for (int y = 0; y < H; y++) {
        int at = -1;
        for (int x = 0; x < W; x++) {
            int i = y * W + x; if (!pri[i]) continue;
            if (pri[i] < cut) { if (age[i] < 250) age[i]++; continue; }
            Cell c = cur[i]; pick(&c, &p, full ? 0 : tol, mode);
            if (at < 0) { *o++ = 27; *o++ = '['; o = num(o, y + 1); *o++ = ';'; o = num(o, x + 1); *o++ = 'H'; }
            else if (at != x) { *o++ = 27; *o++ = '['; if (x - at > 1) o = num(o, x - at); *o++ = 'C'; } // short hop
            int nf = (mode == ASCII ? c.glyph != ' ' : c.glyph != 0) && (!p.hf || memcmp(p.fg, c.fg, 3));
            int nb = c.hasbg && c.glyph != 15 && (!p.hb || memcmp(p.bg, c.bg, 3));
            if (nf || nb) {
                *o++ = 27; *o++ = '[';
                if (nf) { o = rgb(o, 38, c.fg); memcpy(p.fg, c.fg, 3); p.hf = 1; }
                if (nf && nb) *o++ = ';';
                if (nb) { o = rgb(o, 48, c.bg); memcpy(p.bg, c.bg, 3); p.hb = 1; }
                *o++ = 'm';
            }
            if (mode == ASCII) *o++ = c.glyph;
            else { const char *g = QUADS[c.glyph]; while (*g) *o++ = *g++; }
            shown[i] = c; age[i] = 0; at = x + 1; sent++;
        }
    }
    if (sent > 50 && !full) per_cell = per_cell * .7f + .3f * (o - start) / sent;
    memcpy(o, "\x1b[0m\x1b[?2026l", 12); return o + 12;
}
// ---------- WIRE: our own protocol, for receivers that are not terminals (play.html)
// [u32 length][deflate( u16 W, u16 H, u8 mode, motion vectors, changed-cell bitmap, glyph plane, 6 colour planes )]
// Codec ideas borrowed: PREDICT each block from the last picture (motion), send only cells the prediction got wrong,
// store values as differences from their neighbour, then entropy-code. `ref` mirrors the receiver's picture exactly.
enum { BC = 8 };                                                 // block = 8x8 cells
static size_t emit_wire(uint8_t *out, size_t cap, const uint8_t *px, const Cell *cur, uint8_t *ref, int W, int H, int tol, int full, int mode, int motion) {
    static uint8_t *raw, *pred; static Cell *snd; int pw = PW[mode], w = W * pw, h = H * 2, st = w * 3, N = W * H, n = 0;
    if (!raw) { raw = malloc(16 + N * 10); pred = malloc(st * h); snd = malloc(N * sizeof *snd); }
    raw[0] = W; raw[1] = W >> 8; raw[2] = H; raw[3] = H >> 8; raw[4] = mode; uint8_t *o = raw + 5;
    for (int by = 0; by < h; by += BC * 2) for (int bx = 0; bx < w; bx += BC * pw) {
        int bw = w - bx < BC * pw ? w - bx : BC * pw, bh = h - by < BC * 2 ? h - by : BC * 2, mx = 0, my = 0; unsigned best = ~0u;
        for (int pass = 0; pass < 2 && !full; pass++) for (int dy = -7; dy <= 7; dy++) for (int dx = -7; dx <= 7; dx++) {
            if ((pass == 0) != (!dx && !dy)) continue;           // try "did not move" first
            if (pass && (!motion || best < (unsigned)(bw * bh * 3))) goto found;
            if (bx + dx < 0 || by + dy < 0 || bx + dx + bw > w || by + dy + bh > h) continue;
            unsigned sad = pass ? 64 : 0;                        // moving must earn its keep
            for (int y = 0; y < bh && sad < best; y++) {
                const uint8_t *a = px + (by + y) * st + bx * 3, *b = ref + (by + dy + y) * st + (bx + dx) * 3;
                unsigned r = 0; for (int i = 0; i < bw * 3; i++) r += abs(a[i] - b[i]); sad += r;
            }
            if (sad < best) best = sad, mx = dx, my = dy;
        }
        found: *o++ = mx + 8; *o++ = my + 8;
        for (int y = 0; y < bh; y++) memcpy(pred + (by + y) * st + bx * 3, ref + (by + my + y) * st + (bx + mx) * 3, bw * 3);
    }
    uint8_t *map = o; o += (N + 7) / 8; memset(map, 0, (N + 7) / 8);
    for (int i = 0; i < N; i++) {
        int off = i / W * 2 * st + i % W * pw * 3, e = full ? 999 : 0;
        for (int y = 0; y < 2; y++) for (int x = 0; x < pw; x++) { int d = dist(px + off + y * st + x * 3, pred + off + y * st + x * 3); if (d > e) e = d; }
        Cell c = cur[i]; for (int k = 0; k < 3; k++) c.fg[k] = (c.fg[k] & 252) | 2, c.bg[k] = (c.bg[k] & 252) | 2;
        if (e <= tol) continue;
        int e2 = 0;                                              // a cell has 2 colours: only send if it beats the prediction
        for (int q = 0; q < 4; q++) if (pw == 2 || !(q & 1)) { int d = dist(px + off + (q >> 1) * st + (q & 1) * 3, c.glyph >> q & 1 ? c.fg : c.bg); if (d > e2) e2 = d; }
        if (e2 >= e) continue;
        map[i >> 3] |= 1 << (i & 7); snd[n++] = c;
        for (int q = 0; q < 4; q++) if (pw == 2 || !(q & 1)) memcpy(pred + off + (q >> 1) * st + (q & 1) * 3, c.glyph >> q & 1 ? c.fg : c.bg, 3);
    }
    memcpy(ref, pred, st * h);
    for (int j = 0; j < n; j++) *o++ = snd[j].glyph;
    for (int k = 0; k < 6; k++) { uint8_t p = 2; for (int j = 0; j < n; j++) { uint8_t v = k < 3 ? snd[j].fg[k] : snd[j].bg[k - 3]; *o++ = (uint8_t)(v - p) >> 2; p = v; } }
    uLongf z = cap - 4; compress2(out + 4, &z, raw, o - raw, 1);
    for (int k = 0; k < 4; k++) out[k] = z >> (8 * k);
    return z + 4;
}
// ---------- FEEDBACK: ask the terminal "where is your cursor?" after each frame.
// It answers only once it has worked through everything before the question.
static int tty = -1; static struct termios saved;
static void tty_open(void) {
    if (!isatty(1) || (tty = open("/dev/tty", O_RDWR)) < 0) return;
    tcgetattr(tty, &saved); struct termios r = saved; r.c_lflag &= ~(ICANON | ECHO); tcsetattr(tty, TCSANOW, &r);
}
static int wait_ack(int ms) {                                    // 1 = answered
    struct pollfd f = {tty, POLLIN, 0}; char c;
    while (!stop && poll(&f, 1, ms) > 0 && read(tty, &c, 1) == 1) { if (c == 'R') return 1; if (c == 'q') stop = 1; }
    return 0;
}
static int write_all(const char *b, size_t n) {
    while (n) { ssize_t k = write(1, b, n); if (k <= 0) return -1; b += k; n -= k; } return 0;
}

int main(int ac, char **av) {
    const char *in = 0; int mode = QUAD, W = 0, H = 0, tol = 6, bench = 0, nodiff = 0, budget = 0, psnr = 0, wire = 0, motion = 1, flying = 0; double fps = 30;
    for (int i = 1; i < ac; i++) {
        char *a = av[i], *v = i + 1 < ac ? av[i + 1] : "";
        if (!strcmp(a, "-m")) { mode = v[0] == 'h' ? HALF : v[0] == 'a' ? ASCII : QUAD; i++; }
        else if (!strcmp(a, "-c")) W = atoi(v), i++;
        else if (!strcmp(a, "-r")) H = atoi(v), i++;
        else if (!strcmp(a, "-f")) fps = atof(v), i++;
        else if (!strcmp(a, "-t")) tol = atoi(v), i++;
        else if (!strcmp(a, "--bench")) bench = 1;               // no pacing, no frame drops
        else if (!strcmp(a, "--no-diff")) nodiff = 1;
        else if (!strcmp(a, "-b")) budget = atof(v) * 1000, i++; // fixed KB per frame; default adapts
        else if (!strcmp(a, "--psnr")) psnr = 1;
        else if (!strcmp(a, "--no-motion")) motion = 0;
        else if (!strcmp(a, "--wire")) wire = 1;                 // binary frames on stdout, one 'R' per frame back on stdin
        else in = a;
    }
    if (!in || fps <= 0) { fprintf(stderr, "use: aa FILE [-m half|quad|ascii] [-c cols] [-r rows] [-f fps] [-t tol] [--bench]\n"); return 1; }
    if (wire && mode == ASCII) { fprintf(stderr, "--wire supports half and quad\n"); return 1; }
    struct winsize ws = {0}; ioctl(1, TIOCGWINSZ, &ws);
    if (W <= 0) W = ws.ws_col ? ws.ws_col : 120;
    if (H <= 0) H = ws.ws_row > 1 ? ws.ws_row - 1 : 40;
    if (W > 999) W = 999; 
    if (H > 999) H = 999;
    int w = W * PW[mode], h = H * PH[mode], stride = w * 3;

    // cells are ~1:2, so fit in a 2-units-tall-per-row canvas, then stretch to the sampling grid
    char vf[256], fs[32]; snprintf(fs, sizeof fs, "%g", fps);
    snprintf(vf, sizeof vf, "scale=%d:%d:force_original_aspect_ratio=decrease:flags=area,setsar=1,"
        "pad=%d:%d:(ow-iw)/2:(oh-ih)/2,scale=%d:%d:flags=area", W * 4, H * 8, W * 4, H * 8, w, h);
    int fd[2]; if (pipe(fd)) return 1;
    pid_t pid = fork();
    if (!pid) {
        dup2(fd[1], 1); close(fd[0]); close(fd[1]);
        execlp("ffmpeg", "ffmpeg", "-v", "error", "-nostdin", "-i", in, "-vf", vf, "-r", fs,
               "-f", "rawvideo", "-pix_fmt", "rgb24", "-", (char *)0);
        perror("ffmpeg"); _exit(127);
    }
    close(fd[1]); FILE *src = fdopen(fd[0], "rb");
    struct sigaction sa = {.sa_handler = on_sig}; sigaction(SIGINT, &sa, 0); sigaction(SIGTERM, &sa, 0);

    size_t fb = (size_t)stride * h; uint8_t *px = malloc(fb);
    Cell *cur = calloc(W * H, sizeof *cur), *shown = calloc(W * H, sizeof *shown);
    char *out = malloc((size_t)W * H * 64 + 256);
    uint8_t *age = calloc(W * H, 1); double se = 0, sp = 0, lag = 0, worst = 0;
    uint8_t *ref = calloc(1, fb);
    int adapt = !bench && !budget && !wire; if (adapt) tty_open(); else if (wire && !bench) tty = 0;
    if (!wire) write_all("\x1b[?1049h\x1b[?25l\x1b[2J", 18);
    double t0 = 0, tc = 0, te = 0, tw = 0, bytes = 0; long n = 0, drawn = 0;
    while (!stop && fread(px, 1, fb, src) == fb) {
        if (!n) t0 = now();
        double due = t0 + n++ / fps, a = now();
        if (!bench) {
            if (a > due + 1 / fps && drawn) continue;            // late: drop the frame, never lag
            if (due > a) usleep((due - a) * 1e6);
        }
        a = now();
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            const uint8_t *p = px + y * PH[mode] * stride + x * PW[mode] * 3; Cell *c = &cur[y * W + x];
            if (mode == HALF) cell_half(p, stride, c); else if (mode == QUAD) cell_quad(p, stride, c); else cell_ascii(p, stride, c);
        }
        double b = now(); size_t len = wire ? emit_wire((uint8_t *)out, (size_t)W * H * 64 + 256, px, cur, ref, W, H, tol, !drawn, mode, motion)
            : (size_t)(emit(out, cur, shown, age, W, H, tol, nodiff || !drawn, mode, budget) - out);
        double d = now(); if (write_all(out, len)) break;
        if (wire && !bench) {                                    // up to 4 frames in flight, so network delay costs little
            flying++; while (!stop && flying >= 4) { if (!wait_ack(5000)) { stop = 1; break; } flying--; }
        } else if (tty >= 0) {
            if (write_all("\x1b[6n", 4)) break;
            int ok = wait_ack(drawn ? 1000 : 3000); double took = now() - d;
            if (!ok) { if (!stop && !drawn) { tcsetattr(tty, TCSANOW, &saved); close(tty); tty = -1; } } // terminal can't answer
            if (drawn) {                                         // same rule TCP uses: creep up, back off hard
                if (took > .6 / fps) budget = fmax(2000, (len < (size_t)budget || !budget ? len : (size_t)budget) * fmax(.5, .5 / fps / took));
                else if (budget) budget += 1000 + budget / 20;
            }
            lag += took; if (took > worst) worst = took;
        }
        tw += now() - d; tc += b - a; te += d - b; bytes += len; drawn++;
        if (psnr && mode != ASCII) for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            const Cell *c = &shown[y / 2 * W + x / PW[mode]]; int q = y % 2 * 2 + (mode == QUAD ? x % 2 : 0);
            const uint8_t *g = wire ? ref + y * stride + x * 3 : c->glyph >> q & 1 ? c->fg : c->bg;
            for (int k = 0; k < 3; k++) { double e = g[k] - px[y * stride + x * 3 + k]; se += e * e; } sp += 3;
        }
    }
    double el = now() - t0;
    if (!bench && !stop && n == 1) { getchar(); }                // still image: hold until Enter
    if (!wire) write_all("\x1b[0m\x1b[?25h\x1b[?1049l", 18);
    if (tty > 0) tcsetattr(tty, TCSANOW, &saved);
    fclose(src); kill(pid, SIGTERM); waitpid(pid, 0, 0);
    if (drawn) fprintf(stderr, "%dx%d cells  %ld/%ld frames drawn  %.0f fps overall | per frame: cells %.2f ms, diff %.2f ms, write %.2f ms, %.0f KB\n",
        W, H, drawn, n, n / el, tc / drawn * 1e3, te / drawn * 1e3, tw / drawn * 1e3, bytes / drawn / 1e3);
    if (drawn && lag > 0) fprintf(stderr, "terminal answered in %.1f ms avg, %.1f ms worst | byte budget settled at %.0f KB\n", lag / drawn * 1e3, worst * 1e3, budget / 1e3);
    if (psnr && sp) fprintf(stderr, "psnr %.2f dB\n", 10 * log10(255. * 255 / (se / sp)));
    return drawn ? 0 : 1;
}
