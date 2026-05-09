#include "dudeterm.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Current pen (SGR state) — reset to defaults on startup */
static Pen pen = { .fg = COLOR_DEFAULT, .bg = COLOR_DEFAULT, .attr = 0 };

/* ---- cell helpers -------------------------------------------------------- */

static inline XftColor *cell_fg(struct X11 *x11, const Cell *c) {
  unsigned short idx = (c->attr & ATTR_REVERSE) ? c->bg : c->fg;
  return &x11->palette[idx == COLOR_DEFAULT ? 256 : idx];
}

static inline XftColor *cell_bg_xft(struct X11 *x11, const Cell *c) {
  unsigned short idx = (c->attr & ATTR_REVERSE) ? c->fg : c->bg;
  return &x11->palette[idx == COLOR_DEFAULT ? 257 : idx];
}

static inline unsigned long cell_bg_pixel(struct X11 *x11, const Cell *c) {
  /* For XFillRectangle we need an X pixel value.
     We derive it from the XftColor's pixel field. */
  return cell_bg_xft(x11, c)->pixel;
}

/* Write a cell at (cx,cy) with current pen; mark dirty if changed. */
static inline void cell_set(struct X11 *x11, int cx, int cy, char ch) {
  int idx = cy * x11->buf_w + cx;
  Cell *c = &x11->buf[idx];
  if (c->ch != ch || c->fg != pen.fg || c->bg != pen.bg || c->attr != pen.attr) {
    c->ch   = ch;
    c->fg   = pen.fg;
    c->bg   = pen.bg;
    c->attr = pen.attr;
    x11->dirty[idx] = true;
  }
}

/* Clear cells in [from, from+count) to blank with current pen bg. */
static void cells_clear_range(struct X11 *x11, int from, int count) {
  for (int i = 0; i < count; i++) {
    int idx = from + i;
    Cell *c = &x11->buf[idx];
    if (c->ch != 0 || c->fg != pen.fg || c->bg != pen.bg || c->attr != 0) {
      c->ch   = 0;
      c->fg   = pen.fg;
      c->bg   = pen.bg;
      c->attr = 0;
      x11->dirty[idx] = true;
    }
  }
}

/* Clear entire buffer — also resets dirty (full repaint). */
static void cells_clear_all(struct X11 *x11) {
  int total = x11->buf_w * x11->buf_h;
  for (int i = 0; i < total; i++) {
    x11->buf[i].ch   = 0;
    x11->buf[i].fg   = COLOR_DEFAULT;
    x11->buf[i].bg   = COLOR_DEFAULT;
    x11->buf[i].attr = 0;
  }
  memset(x11->dirty, 1, total * sizeof(bool));
}

/* ---- SGR parser ---------------------------------------------------------- */

/* Parse a semicolon-separated SGR parameter string (e.g. "1;32;40") and
   update the global pen.  Handles:
     0        reset
     1        bold
     7        reverse
     22       normal intensity (clear bold)
     27       clear reverse
     30-37    fg standard colours
     38;5;n   fg 256-colour
     39        fg default
     40-47    bg standard colours
     48;5;n   bg 256-colour
     49        bg default
     90-97    fg bright
     100-107  bg bright                                                      */
static void sgr_apply(const char *params) {
  /* Tokenise on ';' */
  int p[32];
  int np = 0;

  /* Parse all integer tokens */
  const char *s = params;
  while (*s && np < 32) {
    p[np++] = (*s >= '0' && *s <= '9') ? (int)strtol(s, (char **)&s, 10) : 0;
    if (*s == ';') s++;
    else break;
  }
  if (np == 0) { p[0] = 0; np = 1; } /* bare ESC[m = reset */

  for (int i = 0; i < np; i++) {
    int v = p[i];
    if (v == 0) {
      pen.fg   = COLOR_DEFAULT;
      pen.bg   = COLOR_DEFAULT;
      pen.attr = 0;
    } else if (v == 1) {
      pen.attr |= ATTR_BOLD;
    } else if (v == 7) {
      pen.attr |= ATTR_REVERSE;
    } else if (v == 22) {
      pen.attr &= ~ATTR_BOLD;
    } else if (v == 27) {
      pen.attr &= ~ATTR_REVERSE;
    } else if (v >= 30 && v <= 37) {
      pen.fg = (unsigned short)(v - 30);
    } else if (v == 38 && i + 2 < np && p[i+1] == 5) {
      pen.fg = (unsigned short)p[i+2]; i += 2;
    } else if (v == 38 && i + 4 < np && p[i+1] == 2) {
      /* 24-bit: map to nearest 256-colour cube (approximate) */
      int r = p[i+2], g = p[i+3], b = p[i+4]; i += 4;
      /* Use the 6x6x6 cube: index = 16 + 36*ri + 6*gi + bi */
      int ri = (r * 5 + 127) / 255;
      int gi = (g * 5 + 127) / 255;
      int bi = (b * 5 + 127) / 255;
      pen.fg = (unsigned short)(16 + 36*ri + 6*gi + bi);
    } else if (v == 39) {
      pen.fg = COLOR_DEFAULT;
    } else if (v >= 40 && v <= 47) {
      pen.bg = (unsigned short)(v - 40);
    } else if (v == 48 && i + 2 < np && p[i+1] == 5) {
      pen.bg = (unsigned short)p[i+2]; i += 2;
    } else if (v == 48 && i + 4 < np && p[i+1] == 2) {
      int r = p[i+2], g = p[i+3], b = p[i+4]; i += 4;
      int ri = (r * 5 + 127) / 255;
      int gi = (g * 5 + 127) / 255;
      int bi = (b * 5 + 127) / 255;
      pen.bg = (unsigned short)(16 + 36*ri + 6*gi + bi);
    } else if (v == 49) {
      pen.bg = COLOR_DEFAULT;
    } else if (v >= 90 && v <= 97) {
      pen.fg = (unsigned short)(v - 90 + 8); /* bright fg */
    } else if (v >= 100 && v <= 107) {
      pen.bg = (unsigned short)(v - 100 + 8); /* bright bg */
    }
  }
}

/* ---- redraw ------------------------------------------------------------- */

void x11_redraw(struct X11 *x11) {
  /* Mark old cursor cell dirty so it gets repainted without the cursor block */
  x11->dirty[x11->last_cy * x11->buf_w + x11->last_cx] = true;

  for (int y = 0; y < x11->buf_h; y++) {
    for (int x = 0; x < x11->buf_w; x++) {
      int idx = y * x11->buf_w + x;
      if (!x11->dirty[idx])
        continue;
      x11->dirty[idx] = false;

      Cell *c = &x11->buf[idx];

      /* Fill cell background */
      unsigned long bgpix = cell_bg_pixel(x11, c);
      XSetForeground(x11->dpy, x11->termgc, bgpix);
      XFillRectangle(x11->dpy, x11->termwin, x11->termgc,
                     x * x11->font_width, y * x11->font_height,
                     x11->font_width, x11->font_height);

      /* Draw character */
      if (c->ch && !iscntrl((unsigned char)c->ch)) {
        XftDrawString8(x11->xdraw, cell_fg(x11, c), x11->xfont,
                       x * x11->font_width,
                       y * x11->font_height + x11->xfont->ascent,
                       (FcChar8 *)&c->ch, 1);
      }
    }
  }

  /* Draw cursor */
  XSetForeground(x11->dpy, x11->termgc, x11->col_fg);
  XFillRectangle(x11->dpy, x11->termwin, x11->termgc,
                 x11->buf_x * x11->font_width,
                 x11->buf_y * x11->font_height,
                 x11->font_width, x11->font_height);
  x11->last_cx = x11->buf_x;
  x11->last_cy = x11->buf_y;

  XSync(x11->dpy, False);
}

/* ---- VT byte processor -------------------------------------------------- */

void vt_process_byte(struct X11 *x11, struct PTY *pty, char c,
                     bool *just_wrapped) {
  if (c == '\x1b') {
    /* --- escape sequence --- */
    char seq[64];
    int slen = 0;
    seq[slen++] = '\x1b';

    if (pty_getc(pty, &seq[slen]) > 0) {
      slen++;
      if (seq[1] == '[' || seq[1] == '(' || seq[1] == ')' || seq[1] == 'O') {
        while (slen < (int)sizeof(seq) - 1) {
          if (pty_getc(pty, &seq[slen]) <= 0)
            break;
          char ch = seq[slen++];
          /* CSI final byte is in range 0x40-0x7E */
          if (ch >= 0x40 && ch <= 0x7e)
            break;
        }
      } else if (seq[1] == ']') {
        /* OSC sequence: read until BEL (\x07) or ST (\x1b\) */
        char osc[256];
        int olen = 0;
        while (olen < (int)sizeof(osc) - 1) {
          char ch;
          if (pty_getc(pty, &ch) <= 0)
            break;
          if (ch == '\x07')
            break; /* BEL terminates */
          if (ch == '\x1b') {
            char next;
            pty_getc(pty, &next); /* consume the \ of ST */
            break;
          }
          osc[olen++] = ch;
        }
        osc[olen] = '\0';
        /* Could parse osc here for title setting via XStoreName; ignore for now */
      }
    }

    if (seq[1] == '[') {
      char final = seq[slen - 1];

      if (final == 'A') {
        /* cursor up */
        if (x11->buf_y > 0) x11->buf_y--;

      } else if (final == 'B') {
        /* cursor down */
        if (x11->buf_y < x11->buf_h - 1) x11->buf_y++;

      } else if (final == 'C') {
        /* cursor right */
        if (x11->buf_x < x11->buf_w - 1) x11->buf_x++;

      } else if (final == 'D') {
        /* cursor left */
        if (x11->buf_x > 0) x11->buf_x--;

      } else if (final == 'K') {
        /* erase to end of line */
        int from = x11->buf_y * x11->buf_w + x11->buf_x;
        cells_clear_range(x11, from, x11->buf_w - x11->buf_x);

      } else if (final == 'J') {
        /* erase display: \x1b[J or \x1b[0J = below, \x1b[2J = all */
        int mode = 0;
        sscanf(&seq[2], "%d", &mode);
        if (mode == 2 || mode == 3) {
          cells_clear_all(x11);
          x11->buf_x = x11->buf_y = 0;
        } else if (mode == 0) {
          int from = x11->buf_y * x11->buf_w + x11->buf_x;
          cells_clear_range(x11, from,
                            x11->buf_w * x11->buf_h - from);
        } else if (mode == 1) {
          cells_clear_range(x11, 0,
                            x11->buf_y * x11->buf_w + x11->buf_x);
        }

      } else if (final == 'H' || final == 'f') {
        /* cursor position: \x1b[row;colH (1-based, default 1;1) */
        int row = 1, col = 1;
        sscanf(&seq[2], "%d;%d", &row, &col);
        x11->buf_y = (row > 0 ? row - 1 : 0);
        x11->buf_x = (col > 0 ? col - 1 : 0);
        if (x11->buf_y >= x11->buf_h) x11->buf_y = x11->buf_h - 1;
        if (x11->buf_x >= x11->buf_w) x11->buf_x = x11->buf_w - 1;

      } else if (final == 'P') {
        /* delete characters: \x1b[nP */
        int n = 1;
        sscanf(&seq[2], "%d", &n);
        int base = x11->buf_y * x11->buf_w;
        int rest = x11->buf_w - x11->buf_x - n;
        if (rest > 0)
          memmove(&x11->buf[base + x11->buf_x],
                  &x11->buf[base + x11->buf_x + n],
                  rest * sizeof(Cell));
        cells_clear_range(x11, base + x11->buf_w - n, n);
        memset(&x11->dirty[base + x11->buf_x], 1,
               (x11->buf_w - x11->buf_x) * sizeof(bool));

      } else if (final == '@') {
        /* insert blank characters: \x1b[n@ */
        int n = 1;
        sscanf(&seq[2], "%d", &n);
        int base = x11->buf_y * x11->buf_w;
        int rest = x11->buf_w - x11->buf_x - n;
        if (rest > 0)
          memmove(&x11->buf[base + x11->buf_x + n],
                  &x11->buf[base + x11->buf_x],
                  rest * sizeof(Cell));
        cells_clear_range(x11, base + x11->buf_x, n);
        memset(&x11->dirty[base + x11->buf_x], 1,
               (x11->buf_w - x11->buf_x) * sizeof(bool));

      } else if (final == 'm') {
        /* SGR: parse and apply colour/attribute codes */
        sgr_apply(&seq[2]);

      } else if (final == 'h' || final == 'l') {
        /* private mode set/reset — ignore */

      } else if (final == 'r') {
        /* set scrolling region — ignore for now */

      } else if (final == 'X') {
        /* erase n characters */
        int n = 1;
        sscanf(&seq[2], "%d", &n);
        if (x11->buf_x + n > x11->buf_w) n = x11->buf_w - x11->buf_x;
        cells_clear_range(x11, x11->buf_y * x11->buf_w + x11->buf_x, n);

      } else if (final == 'd') {
        /* move cursor to absolute row: \x1b[nd */
        int row = 1;
        sscanf(&seq[2], "%d", &row);
        x11->buf_y = (row > 0 ? row - 1 : 0);
        if (x11->buf_y >= x11->buf_h) x11->buf_y = x11->buf_h - 1;
      }

    } else if (seq[1] == 'O') {
      /* SS3 sequences (numpad / function keys) */
      char final = seq[2];
      if (final == 'A' && x11->buf_y > 0) x11->buf_y--;
      else if (final == 'B' && x11->buf_y < x11->buf_h - 1) x11->buf_y++;
      else if (final == 'C' && x11->buf_x < x11->buf_w - 1) x11->buf_x++;
      else if (final == 'D' && x11->buf_x > 0) x11->buf_x--;

    } else if (seq[1] == 'M') {
      /* reverse index: scroll down if at top */
      if (x11->buf_y == 0) {
        memmove(&x11->buf[x11->buf_w], x11->buf,
                x11->buf_w * (x11->buf_h - 1) * sizeof(Cell));
        cells_clear_range(x11, 0, x11->buf_w);
        memset(x11->dirty, 1, x11->buf_w * x11->buf_h * sizeof(bool));
      } else {
        x11->buf_y--;
      }
    }

  } else if (c == '\x08' || c == '\x7f') {
    /* backspace */
    if (x11->buf_x > 0) {
      x11->buf_x--;
      int idx = x11->buf_y * x11->buf_w + x11->buf_x;
      x11->buf[idx].ch = 0;
      x11->dirty[idx]  = true;
    }

  } else if (c == '\r') {
    x11->buf_x = 0;

  } else if (c == '\n') {
    if (!*just_wrapped)
      x11->buf_y++;
    *just_wrapped = false;

  } else if (c == '\t') {
    /* tab: advance to next 8-column tab stop */
    int tab = ((x11->buf_x / 8) + 1) * 8;
    if (tab >= x11->buf_w) tab = x11->buf_w - 1;
    while (x11->buf_x < tab)
      cell_set(x11, x11->buf_x++, x11->buf_y, ' ');

  } else if (c == '\x07') {
    /* BEL — ignore (could call XBell here) */

  } else if (c == '\x0f' || c == '\x0e') {
    /* shift in/out character set — ignore */

  } else {
    /* normal printable character */
    if ((unsigned char)c >= 0x20) {
      cell_set(x11, x11->buf_x, x11->buf_y, c);
      x11->buf_x++;
      if (x11->buf_x >= x11->buf_w) {
        x11->buf_x = 0;
        x11->buf_y++;
        *just_wrapped = true;
      } else {
        *just_wrapped = false;
      }
    }
  }

  /* scroll if cursor went past last line */
  if (x11->buf_y >= x11->buf_h) {
    memmove(x11->buf, &x11->buf[x11->buf_w],
            x11->buf_w * (x11->buf_h - 1) * sizeof(Cell));
    x11->buf_y = x11->buf_h - 1;
    cells_clear_range(x11, x11->buf_y * x11->buf_w, x11->buf_w);
    memset(x11->dirty, 1, x11->buf_w * x11->buf_h * sizeof(bool));
  }
}
