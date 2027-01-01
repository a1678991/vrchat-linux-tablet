// What the small programs share. No stdio and no ncurses: a program starts in a third of the rounds, and everything
// it draws leaves in one write, so a visitor never sees half a picture.
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

enum { UP = 256, DOWN, RIGHT, LEFT, HOME, END, DELETE, ESC, SIZE, NOTHING };
static int rows, columns;
static char out[1 << 16];
static unsigned used;
static struct termios before;
static volatile sig_atomic_t resized;

static void flush(void) { for (unsigned i = 0, n; i < used; i += n) if ((int)(n = write(1, out + i, used - i)) <= 0) break; used = 0; }
static void put(const char *s) { // no string here is longer than 512 bytes
    if (used > sizeof(out) - 512) flush();
    char *to = out + used;
    while (*s) *to++ = *s++;
    used = to - out;
}
static void number(unsigned v, int width, char fill) {
    if (used > sizeof(out) - 512) flush();
    if (v < 10 && width < 2) { out[used++] = '0' + v; return; }
    char d[12]; int k = 12;
    do d[--k] = '0' + v % 10; while (v /= 10);
    for (; width > 12 - k; width--) out[used++] = fill;
    while (k < 12) out[used++] = d[k++];
}
static void at(int y, int x) { put("\033["); number(y, 0, 0); put(";"); number(x, 0, 0); put("H"); } // from 1
// Colours of the 256. A program that fills cells sets both at once and only when they change.
static void colours(int fg, int bg) {
    static int f = -2, b = -2;
    if (fg == -2) { f = b = -2; return; } // forget, after put("\033[m")
    if (fg != f) { put("\033["); if (fg < 0) put("39"); else put("38;5;"), number(fg, 0, 0); if (bg == b) put("m"); }
    if (bg != b) { put(fg != f ? ";" : "\033["); if (bg < 0) put("49"); else put("48;5;"), number(bg, 0, 0); put("m"); }
    f = fg; b = bg;
}
static void plain(void) { put("\033[m"); colours(-2, 0); }

static void measure(void) {
    struct winsize w = {24, 80};
    ioctl(1, TIOCGWINSZ, &w);
    rows = w.ws_row; columns = w.ws_col; resized = 0;
}
static void on_size(int s) { (void)s; resized = 1; }
static void start(void) {
    tcgetattr(0, &before);
    struct termios raw = before;
    raw.c_lflag &= ~(ICANON | ECHO | ISIG);
    tcsetattr(0, TCSANOW, &raw);
    struct sigaction a = {.sa_handler = on_size}; // without SA_RESTART, so that poll returns
    sigaction(SIGWINCH, &a, 0);
    measure();
    put("\033[?1049h\033[?25l\033[2J");
}
static int stop(void) {
    put("\033[m\033[?25h\033[?1049l"); flush();
    tcsetattr(0, TCSANOW, &before);
    return 0;
}
// The next key, or NOTHING after ms milliseconds. ms < 0 waits for ever. Ctrl+C reads as q, and sets ctrl_c.
static unsigned char in[64];
static int in_end, in_at;
static bool ctrl_c;
static bool waiting(void) { return in_at < in_end; }
static int key(int ms) {
    if (in_at == in_end) {
        struct pollfd p = {0, POLLIN};
        int r = poll(&p, 1, ms);
        if (resized) { measure(); return SIZE; }
        if (!r) return NOTHING;
        if (r < 0) return NOTHING;
        in_at = 0; in_end = read(0, in, sizeof(in));
        if (in_end <= 0) { in_end = 0; return 'q'; }
    }
    int c = in[in_at++];
    if (c == 3) { ctrl_c = true; return 'q'; }
    if (c != 27) return c;
    if (in_at == in_end) return ESC;
    if (in[in_at] == '[' || in[in_at] == 'O') { // an arrow, or something nobody asked for
        int end = in_at + 1, first = end < in_end ? in[end] : 0;
        while (end < in_end && in[end] < 64) end++;
        int last = end < in_end ? in[end] : 0;
        in_at = end < in_end ? end + 1 : in_end;
        return last >= 'A' && last <= 'D' ? UP + last - 'A' : last == 'H' ? HOME : last == 'F' ? END : last == '~' && first == '3' ? DELETE : NOTHING;
    }
    return ESC;
}
static long long now_us(int clock) { struct timespec t; clock_gettime(clock, &t); return t.tv_sec * 1000000ll + t.tv_nsec / 1000; }
