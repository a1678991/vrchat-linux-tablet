// SPDX-License-Identifier: GPL-2.0
// (because of lx_width.h and the kernel's table in it. /usr/share/licenses/README says so)
// A line editor. The line stays in one row and moves sideways when it is longer than the terminal.
#include "screen.h"
#include "zone.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
typedef uint16_t u16; typedef uint32_t u32;
#define ARRAY_SIZE(a) (sizeof(a) / sizeof(*(a)))
#include "lx_width.h"
#include "lualine.h"
enum { MOST = 4000, KEEP = 64 };
static char text[MOST + 8], *kept[KEEP];
static int length, cursor, lines;

static int after(int i) { do i++; while (i < length && (text[i] & 0xc0) == 0x80); return i; }
static int back(int i) { do i--; while (i > 0 && (text[i] & 0xc0) == 0x80); return i; }
static int width(int from, int to) { // columns
    int w = 0;
    for (int i = from; i < to; i = after(i)) {
        unsigned char c = text[i]; u32 u = c < 0x80 ? c : c < 0xe0 ? c & 31 : c < 0xf0 ? c & 15 : c & 7;
        for (int j = i + 1, e = after(i); j < e; j++) u = u << 6 | (text[j] & 0x3f);
        w += lx_width(u);
    }
    return w;
}
static void draw(const char *prompt) {
    static int from; int room = columns - 1 - strlen(prompt), to;
    if (from > cursor) from = cursor;
    while (width(from, cursor) > room) from = after(from);
    while (from && width(back(from), length) <= room) from = back(from);
    for (to = from; to < length && width(from, after(to)) <= room; ) to = after(to);
    put("\r"); put(prompt);
    char end = text[to]; text[to] = 0; put(text + from); text[to] = end;
    put("\033[K\r\033["); number(strlen(prompt) + width(from, cursor), 1, ' '); put("C"); flush();
}
static void insert(const char *s, int n) {
    if (length + n > MOST) return;
    memmove(text + cursor + n, text + cursor, length - cursor + 1);
    memcpy(text + cursor, s, n);
    cursor += n; length += n;
}
static void drop(int from, int to) { memmove(text + from, text + to, length - to + 1); length -= to - from; cursor = from; }
static void recall(const char *s) { strcpy(text, s); cursor = length = strlen(text); }

__attribute__((constructor)) static void zone(void) { visitors_zone(); } // for os.date

char *line_read(const char *prompt) {
    fflush(stdout);
    if (!isatty(0)) { char *r = fgets(text, MOST, stdin); if (r) r[strcspn(r, "\n")] = 0; return r; }
    int at_line = lines, k;
    static char draft[MOST + 8];
    tcgetattr(0, &before);
    struct termios raw = before; raw.c_lflag &= ~(ICANON | ECHO | ISIG); tcsetattr(0, TCSANOW, &raw);
    signal(SIGWINCH, on_size); measure();
    recall(""); draw(prompt);
    while ((k = key(-1)) != '\r' && k != '\n') {
        char c = k;
        if (k == 'q' && ctrl_c) { ctrl_c = false; cursor = length; draw(prompt); put(width(0, length) + (int)strlen(prompt) + 2 < columns ? "^C\r\n" : "\r\n"); recall(""); at_line = lines;
            if (prompt[1] == '>') { flush(); tcsetattr(0, TCSANOW, &before); return 0; } // in the middle of a statement: give all of it up
        }
        else if (k == 4 && !length) { put("\r\n"); flush(); tcsetattr(0, TCSANOW, &before); return 0; }
        else if (k == LEFT || k == 2) cursor = cursor ? back(cursor) : 0;
        else if ((k == RIGHT || k == 6) && cursor < length) cursor = after(cursor);
        else if (k == HOME || k == 1) cursor = 0;
        else if (k == END || k == 5) cursor = length;
        else if ((k == 127 || k == 8) && cursor) drop(back(cursor), cursor);
        else if ((k == DELETE || k == 4) && cursor < length) drop(cursor, after(cursor));
        else if (k == 21) drop(0, cursor);
        else if (k == 11) text[length = cursor] = 0;
        else if (k == 23) { int i = cursor; while (i && text[i - 1] == ' ') i--; while (i && text[i - 1] != ' ') i--; drop(i, cursor); }
        else if (k == 12) put("\033[H\033[2J");
        else if (k == UP && at_line > 0 && at_line > lines - KEEP) { if (at_line == lines) strcpy(draft, text); recall(kept[--at_line % KEEP]); }
        else if (k == DOWN && at_line < lines) { at_line++; recall(at_line == lines ? draft : kept[at_line % KEEP]); }
        else if (k == '\t') insert("  ", 2);
        else if (k < 256 && (k & 0xff) >= 32 && k != 127) {
            insert(&c, 1);
            if (waiting()) continue; // the rest of a character, or a paste: draw once
        } else if (k != SIZE) continue;
        draw(prompt);
    }
    cursor = length; draw(prompt); put("\r\n"); flush();
    tcsetattr(0, TCSANOW, &before);
    if (length && (!lines || strcmp(text, kept[(lines - 1) % KEEP]))) { free(kept[lines % KEEP]); kept[lines++ % KEEP] = strdup(text); }
    return text;
}
