#include "dudeterm.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

void x11_redraw(struct X11 *x11) {
  int x, y;
  char buf[1];

  /* Mark old cursor cell dirty so it gets repainted without the cursor block */
  x11->dirty[x11->last_cy * x11->buf_w + x11->last_cx] = true;

  for (y = 0; y < x11->buf_h; y++) {
    for (x = 0; x < x11->buf_w; x++) {
      int idx = y * x11->buf_w + x;
      if (!x11->dirty[idx])
        continue;
      x11->dirty[idx] = false;

      /* erase cell */
      XSetForeground(x11->dpy, x11->termgc, x11->col_bg);
      XFillRectangle(x11->dpy, x11->termwin, x11->termgc,
                     x * x11->font_width, y * x11->font_height,
                     x11->font_width, x11->font_height);

      buf[0] = x11->buf[idx];
      if (!iscntrl(buf[0])) {
        XftDrawString8(
            x11->xdraw, &x11->col_xft_fg, x11->xfont, x * x11->font_width,
            y * x11->font_height + x11->xfont->ascent, (FcChar8 *)buf, 1);
      }
    }
  }

  /* draw cursor */
  XSetForeground(x11->dpy, x11->termgc, x11->col_fg);
  XFillRectangle(x11->dpy, x11->termwin, x11->termgc,
                 x11->buf_x * x11->font_width, x11->buf_y * x11->font_height,
                 x11->font_width, x11->font_height);
  x11->last_cx = x11->buf_x;
  x11->last_cy = x11->buf_y;

  XSync(x11->dpy, False);
}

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
        memset(&x11->buf[x11->buf_y * x11->buf_w + x11->buf_x], 0,
               x11->buf_w - x11->buf_x);
        memset(&x11->dirty[x11->buf_y * x11->buf_w + x11->buf_x], 1,
               (x11->buf_w - x11->buf_x) * sizeof(bool));

      } else if (final == 'J') {
        /* erase display: \x1b[J or \x1b[0J = below, \x1b[2J = all */
        int mode = 0;
        sscanf(&seq[2], "%d", &mode);
        if (mode == 2 || mode == 3) {
          memset(x11->buf, 0, x11->buf_w * x11->buf_h);
          x11->buf_x = x11->buf_y = 0;
        } else if (mode == 0) {
          memset(&x11->buf[x11->buf_y * x11->buf_w + x11->buf_x], 0,
                 x11->buf_w * x11->buf_h -
                     (x11->buf_y * x11->buf_w + x11->buf_x));
        } else if (mode == 1) {
          memset(x11->buf, 0, x11->buf_y * x11->buf_w + x11->buf_x);
        }
        memset(x11->dirty, 1, x11->buf_w * x11->buf_h * sizeof(bool));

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
        int rest = x11->buf_w - x11->buf_x - n;
        if (rest > 0)
          memmove(&x11->buf[x11->buf_y * x11->buf_w + x11->buf_x],
                  &x11->buf[x11->buf_y * x11->buf_w + x11->buf_x + n], rest);
        memset(&x11->buf[x11->buf_y * x11->buf_w + x11->buf_w - n], 0, n);

      } else if (final == '@') {
        /* insert blank characters: \x1b[n@ */
        int n = 1;
        sscanf(&seq[2], "%d", &n);
        int rest = x11->buf_w - x11->buf_x - n;
        if (rest > 0)
          memmove(&x11->buf[x11->buf_y * x11->buf_w + x11->buf_x + n],
                  &x11->buf[x11->buf_y * x11->buf_w + x11->buf_x], rest);
        memset(&x11->buf[x11->buf_y * x11->buf_w + x11->buf_x], ' ', n);

      } else if (final == 'm') {
        /* SGR: colors/attributes — ignore (no color support yet) */

      } else if (final == 'h' || final == 'l') {
        /* private mode set/reset — ignore */

      } else if (final == 'r') {
        /* set scrolling region — ignore for now */

      } else if (final == 'X') {
        /* erase n characters */
        int n = 1;
        sscanf(&seq[2], "%d", &n);
        if (x11->buf_x + n > x11->buf_w) n = x11->buf_w - x11->buf_x;
        memset(&x11->buf[x11->buf_y * x11->buf_w + x11->buf_x], 0, n);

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
                x11->buf_w * (x11->buf_h - 1));
        memset(x11->buf, 0, x11->buf_w);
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
      x11->buf[idx] = 0;
      x11->dirty[idx] = true;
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
      x11->buf[x11->buf_y * x11->buf_w + x11->buf_x++] = ' ';

  } else if (c == '\x07') {
    /* BEL — ignore (could call XBell here) */

  } else if (c == '\x0f' || c == '\x0e') {
    /* shift in/out character set — ignore */

  } else {
    /* normal printable character */
    if (c >= 0x20) {
      int idx = x11->buf_y * x11->buf_w + x11->buf_x;
      if (x11->buf[idx] != c) { x11->buf[idx] = c; x11->dirty[idx] = true; }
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
    memmove(x11->buf, &x11->buf[x11->buf_w], x11->buf_w * (x11->buf_h - 1));
    x11->buf_y = x11->buf_h - 1;
    memset(&x11->buf[x11->buf_y * x11->buf_w], 0, x11->buf_w);
    memset(x11->dirty, 1, x11->buf_w * x11->buf_h * sizeof(bool));
  }
}
