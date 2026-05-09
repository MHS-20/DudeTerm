#define _XOPEN_SOURCE 600
#define _DEFAULT_SOURCE
#include <X11/Xft/Xft.h>
#include <X11/Xlib.h>
#include <ctype.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <termios.h>
#include <unistd.h>
#define SHELL "/bin/bash"

/* --- Zoom levels: bitmap fonts from small to large --- */
#define ZOOM_DEFAULT 2
#define ZOOM_MIN 0
#define ZOOM_MAX 5

static const char *zoom_fonts[] = {
    "monospace:size=8",  "monospace:size=10", "monospace:size=12",
    "monospace:size=14", "monospace:size=18", "monospace:size=24",
};

static int current_font = 1;

struct PTY {
  int master, slave;
};

struct X11 {
  int fd;
  Display *dpy;
  int screen;
  Window root;

  Window termwin;
  GC termgc; // graphic context
  unsigned long col_fg, col_bg;
  int w, h;

  XftFont *xfont;
  XftDraw *xdraw;
  XftColor col_xft_fg;

  int font_width;
  int font_height;
  int zoom_level;

  char *buf; // grid
  int buf_w, buf_h;
  int buf_x, buf_y;
};

bool term_set_size(struct PTY *pty, struct X11 *x11) {
  struct winsize ws = {
      .ws_col = x11->buf_w,
      .ws_row = x11->buf_h,
  };

  // sets the terminal window size
  if (ioctl(pty->master, TIOCSWINSZ, &ws) == -1) {
    perror("ioctl(TIOCSWINSZ)");
    return false;
  }

  return true;
}

bool pt_pair(struct PTY *pty) {
  char *slave_name;

  // open master
  pty->master = posix_openpt(O_RDWR | O_NOCTTY);
  if (pty->master == -1) {
    perror("posix_openpt");
    return false;
  }

  if (grantpt(pty->master) == -1) {
    perror("grantpt");
    return false;
  }

  if (unlockpt(pty->master) == -1) {
    perror("grantpt");
    return false;
  }

  slave_name = ptsname(pty->master);
  if (slave_name == NULL) {
    perror("ptsname");
    return false;
  }

  // open slave
  pty->slave = open(slave_name, O_RDWR | O_NOCTTY);
  if (pty->slave == -1) {
    perror("open(slave_name)");
    return false;
  }

  return true;
}

/* Load a bitmap font for the given zoom level, update font metrics. */
bool x11_set_font(struct X11 *x11, int zoom_level) {
  if (zoom_level < ZOOM_MIN || zoom_level > ZOOM_MAX)
    return false;

  XftFont *new_font =
      XftFontOpenName(x11->dpy, x11->screen, zoom_fonts[zoom_level]);
  if (!new_font) {
    fprintf(stderr, "Could not load font: %s\n", zoom_fonts[zoom_level]);
    return false;
  }

  if (x11->xfont)
    XftFontClose(x11->dpy, x11->xfont);

  x11->xfont = new_font;
  x11->font_width = new_font->max_advance_width;
  x11->font_height = new_font->ascent + new_font->descent;
  x11->zoom_level = zoom_level;

  return true;
}

bool x11_resize(struct X11 *x11, struct PTY *pty, int new_w, int new_h) {
  // Compute new grid dimensions in characters
  int new_buf_w = new_w / x11->font_width;
  int new_buf_h = new_h / x11->font_height;

  if (new_buf_w < 1)
    new_buf_w = 1;
  if (new_buf_h < 1)
    new_buf_h = 1;

  if (new_buf_w == x11->buf_w && new_buf_h == x11->buf_h)
    return true; // nothing changed

  // Allocate new buffer, zeroed out
  char *new_buf = calloc(new_buf_w * new_buf_h, 1);
  if (!new_buf) {
    perror("calloc");
    return false;
  }

  // Copy old content, clipping to new dimensions
  int copy_h = x11->buf_h < new_buf_h ? x11->buf_h : new_buf_h;
  int copy_w = x11->buf_w < new_buf_w ? x11->buf_w : new_buf_w;
  for (int y = 0; y < copy_h; y++)
    memcpy(&new_buf[y * new_buf_w], &x11->buf[y * x11->buf_w], copy_w);

  free(x11->buf);
  x11->buf = new_buf;
  x11->buf_w = new_buf_w;
  x11->buf_h = new_buf_h;
  x11->w = new_w;
  x11->h = new_h;

  // Clamp cursor inside new buffer
  if (x11->buf_x >= x11->buf_w)
    x11->buf_x = x11->buf_w - 1;
  if (x11->buf_y >= x11->buf_h)
    x11->buf_y = x11->buf_h - 1;

  // Notify the PTY/shell of new size
  return term_set_size(pty, x11);
}

/* Change zoom by delta steps; re-fit grid to current window size. */
void x11_zoom(struct X11 *x11, struct PTY *pty, int delta) {
  int new_level = x11->zoom_level + delta;
  if (new_level < ZOOM_MIN || new_level > ZOOM_MAX)
    return;

  if (!x11_set_font(x11, new_level))
    return;

  // Refit the character grid to the existing window dimensions
  x11_resize(x11, pty, x11->w, x11->h);
}

void x11_key(XKeyEvent *ev, struct PTY *pty, struct X11 *x11) {
  char buf[32];
  int i, num;
  KeySym ksym;

  num = XLookupString(ev, buf, sizeof buf, &ksym, 0);

  bool ctrl = (ev->state & ControlMask);

  /* Zoom shortcuts: Ctrl+Plus / Ctrl+Equal = zoom in
                     Ctrl+Minus             = zoom out
                     Ctrl+0                 = reset zoom   */
  if (ctrl) {
    if (ksym == XK_equal || ksym == XK_plus) {
      x11_zoom(x11, pty, +1);
      return;
    }
    if (ksym == XK_minus) {
      x11_zoom(x11, pty, -1);
      return;
    }
    if (ksym == XK_0) {
      x11_zoom(x11, pty, ZOOM_DEFAULT - x11->zoom_level);
      return;
    }
  }

  switch (ksym) {
  case XK_Up:
    write(pty->master, "\x1b[A", 3);
    return;
  case XK_Down:
    write(pty->master, "\x1b[B", 3);
    return;
  case XK_Right:
    write(pty->master, "\x1b[C", 3);
    return;
  case XK_Left:
    write(pty->master, "\x1b[D", 3);
    return;
  case XK_Delete:
    write(pty->master, "\x1b[3~", 4);
    return;
  case XK_BackSpace:
    write(pty->master, "\x7f", 1);
    return;
  case XK_Home:
    write(pty->master, "\x1b[H", 3);
    return;
  case XK_End:
    write(pty->master, "\x1b[F", 3);
    return;
  }

  for (i = 0; i < num; i++)
    write(pty->master, &buf[i], 1);
}

void x11_redraw(struct X11 *x11) {
  int x, y;
  char buf[1];

  // clear window
  XSetForeground(x11->dpy, x11->termgc, x11->col_bg);
  XFillRectangle(x11->dpy, x11->termwin, x11->termgc, 0, 0, x11->w, x11->h);

  XSetForeground(x11->dpy, x11->termgc, x11->col_fg);
  for (y = 0; y < x11->buf_h; y++) {
    for (x = 0; x < x11->buf_w; x++) {
      buf[0] = x11->buf[y * x11->buf_w + x];
      if (!iscntrl(buf[0])) {
        // draw one character
        XftDrawString8(
            x11->xdraw, &x11->col_xft_fg, x11->xfont, x * x11->font_width,
            y * x11->font_height + x11->xfont->ascent, (FcChar8 *)buf, 1);
      }
    }
  }
  // draw cursor
  XSetForeground(x11->dpy, x11->termgc, x11->col_fg);
  XFillRectangle(x11->dpy, x11->termwin, x11->termgc,
                 x11->buf_x * x11->font_width, x11->buf_y * x11->font_height,
                 x11->font_width, x11->font_height);

  XSync(x11->dpy, False);
}

bool x11_setup(struct X11 *x11) {
  Colormap cmap;
  XColor color;
  XSetWindowAttributes wa = {
      .background_pixmap = ParentRelative,
      .event_mask = KeyPressMask | KeyReleaseMask | ExposureMask |
                    StructureNotifyMask | ButtonPressMask,
  };

  x11->dpy = XOpenDisplay(NULL);
  if (x11->dpy == NULL) {
    fprintf(stderr, "Cannot open display\n");
    return false;
  }

  x11->screen = DefaultScreen(x11->dpy);
  x11->root = RootWindow(x11->dpy, x11->screen);
  x11->fd = ConnectionNumber(x11->dpy);

  cmap = DefaultColormap(x11->dpy, x11->screen);

  if (!XAllocNamedColor(x11->dpy, cmap, "#000000", &color, &color)) {
    fprintf(stderr, "Could not load bg color\n");
    return false;
  }
  x11->col_bg = color.pixel;

  if (!XAllocNamedColor(x11->dpy, cmap, "#aaaaaa", &color, &color)) {
    fprintf(stderr, "Could not load fg color\n");
    return false;
  }
  x11->col_fg = color.pixel;

  x11->buf_w = 80;
  x11->buf_h = 25;
  x11->buf_x = 0;
  x11->buf_y = 0;
  x11->buf = calloc(x11->buf_w * x11->buf_h, 1);
  if (x11->buf == NULL) {
    perror("calloc");
    return false;
  }

  x11->termwin = XCreateWindow(
      x11->dpy, x11->root, 0, 0, 640, 400, 0,
      DefaultDepth(x11->dpy, x11->screen), CopyFromParent,
      DefaultVisual(x11->dpy, x11->screen), CWBackPixmap | CWEventMask, &wa);
  XStoreName(x11->dpy, x11->termwin, "dudeterm");
  XMapWindow(x11->dpy, x11->termwin);
  x11->termgc = XCreateGC(x11->dpy, x11->termwin, 0, NULL);

  /* Load the default font now that termgc exists */
  x11->xfont = NULL;
  x11->zoom_level = ZOOM_DEFAULT;
  if (!x11_set_font(x11, ZOOM_DEFAULT)) {
    fprintf(stderr, "Could not load font: %s\n", zoom_fonts[ZOOM_DEFAULT]);
    return false;
  }

  x11->w = x11->buf_w * x11->font_width;
  x11->h = x11->buf_h * x11->font_height;
  XResizeWindow(x11->dpy, x11->termwin, x11->w, x11->h);

  XSync(x11->dpy, False);

  XRenderColor render_fg = {
      .red = 0xaaaa, .green = 0xaaaa, .blue = 0xaaaa, .alpha = 0xffff};
  if (!XftColorAllocValue(x11->dpy, DefaultVisual(x11->dpy, x11->screen),
                          DefaultColormap(x11->dpy, x11->screen), &render_fg,
                          &x11->col_xft_fg)) {
    fprintf(stderr, "Could not allocate Xft fg color\n");
    return false;
  }

  x11->xdraw = XftDrawCreate(x11->dpy, x11->termwin,
                             DefaultVisual(x11->dpy, x11->screen),
                             DefaultColormap(x11->dpy, x11->screen));
  if (!x11->xdraw) {
    fprintf(stderr, "Could not create XftDraw\n");
    return false;
  }

  return true;
}

bool spawn(struct PTY *pty) {
  pid_t p;
  char *env[] = {"TERM=xterm", NULL};

  p = fork();
  if (p == 0) {
    close(pty->master);

    // Create a new session, become leader
    setsid();
    if (ioctl(pty->slave, TIOCSCTTY, NULL) == -1) {
      perror("ioctl(TIOCSCTTY)");
      return false;
    }

    dup2(pty->slave, 0);
    dup2(pty->slave, 1);
    dup2(pty->slave, 2);
    close(pty->slave);

    struct termios t;
    tcgetattr(pty->slave, &t);
    cfmakeraw(&t);
    t.c_oflag |= OPOST;
    tcsetattr(pty->slave, TCSANOW, &t);

    execle(SHELL, "-" SHELL, (char *)NULL, env);
    return false;
  } else if (p > 0) {
    close(pty->slave);
    return true;
  }

  perror("fork");
  return false;
}

int run(struct PTY *pty, struct X11 *x11) {
  int i, maxfd;
  fd_set readable;
  XEvent ev;
  char buf[1];
  bool just_wrapped = false;

  maxfd = pty->master > x11->fd ? pty->master : x11->fd;

  for (;;) {
    FD_ZERO(&readable);
    FD_SET(pty->master, &readable);
    FD_SET(x11->fd, &readable);

    if (select(maxfd + 1, &readable, NULL, NULL, NULL) == -1) {
      perror("select");
      return 1;
    }

    if (FD_ISSET(pty->master, &readable)) {
      if (read(pty->master, buf, 1) <= 0) {
        fprintf(stderr, "Nothing to read from child: ");
        perror(NULL);
        return 1;
      }

      if (buf[0] == '\x1b') {
        // --- escape sequence ---
        char seq[64];
        int slen = 0;
        seq[slen++] = '\x1b';

        if (read(pty->master, &seq[slen], 1) > 0) {
          slen++;
          if (seq[1] == '[' || seq[1] == '(' || seq[1] == ')' ||
              seq[1] == 'O') {
            while (slen < (int)sizeof(seq) - 1) {
              if (read(pty->master, &seq[slen], 1) <= 0)
                break;
              char c = seq[slen++];
              // CSI final byte is in range 0x40-0x7E
              if (c >= 0x40 && c <= 0x7e)
                break;
            }
          } else if (seq[1] == ']') {
            // OSC sequence: read until BEL (\x07) or ST (\x1b\\)
            char osc[256];
            int olen = 0;
            while (olen < (int)sizeof(osc) - 1) {
              char c;
              if (read(pty->master, &c, 1) <= 0)
                break;
              if (c == '\x07')
                break;           // BEL terminates
              if (c == '\x1b') { // ESC \ (ST) terminates
                char next;
                read(pty->master, &next, 1);
                break;
              }
              osc[olen++] = c;
            }
            osc[olen] = '\0';
            // Could parse osc here for title setting via XStoreName, for now
            // ignore
          }
        }

        if (seq[1] == '[') {
          char final = seq[slen - 1];

          if (final == 'A') {
            // cursor up
            if (x11->buf_y > 0)
              x11->buf_y--;

          } else if (final == 'B') {
            // cursor down
            if (x11->buf_y < x11->buf_h - 1)
              x11->buf_y++;

          } else if (final == 'C') {
            // cursor right
            if (x11->buf_x < x11->buf_w - 1)
              x11->buf_x++;

          } else if (final == 'D') {
            // cursor left
            if (x11->buf_x > 0)
              x11->buf_x--;

          } else if (final == 'K') {
            // erase to end of line
            memset(&x11->buf[x11->buf_y * x11->buf_w + x11->buf_x], 0,
                   x11->buf_w - x11->buf_x);

          } else if (final == 'J') {
            // erase display: \x1b[J or \x1b[0J = below, \x1b[2J = all
            int mode = 0;
            sscanf(&seq[2], "%d", &mode);
            if (mode == 2 || mode == 3) {
              memset(x11->buf, 0, x11->buf_w * x11->buf_h);
              x11->buf_x = x11->buf_y = 0;
            } else if (mode == 0) {
              // clear from cursor to end of screen
              memset(&x11->buf[x11->buf_y * x11->buf_w + x11->buf_x], 0,
                     x11->buf_w * x11->buf_h -
                         (x11->buf_y * x11->buf_w + x11->buf_x));
            } else if (mode == 1) {
              // clear from beginning to cursor
              memset(x11->buf, 0, x11->buf_y * x11->buf_w + x11->buf_x);
            }

          } else if (final == 'H' || final == 'f') {
            // cursor position: \x1b[row;colH (1-based, default 1;1)
            int row = 1, col = 1;
            sscanf(&seq[2], "%d;%d", &row, &col);
            x11->buf_y = (row > 0 ? row - 1 : 0);
            x11->buf_x = (col > 0 ? col - 1 : 0);
            if (x11->buf_y >= x11->buf_h)
              x11->buf_y = x11->buf_h - 1;
            if (x11->buf_x >= x11->buf_w)
              x11->buf_x = x11->buf_w - 1;

          } else if (final == 'P') {
            // delete characters: \x1b[nP
            int n = 1;
            sscanf(&seq[2], "%d", &n);
            int rest = x11->buf_w - x11->buf_x - n;
            if (rest > 0)
              memmove(&x11->buf[x11->buf_y * x11->buf_w + x11->buf_x],
                      &x11->buf[x11->buf_y * x11->buf_w + x11->buf_x + n],
                      rest);
            memset(&x11->buf[x11->buf_y * x11->buf_w + x11->buf_w - n], 0, n);

          } else if (final == '@') {
            // insert blank characters: \x1b[n@
            int n = 1;
            sscanf(&seq[2], "%d", &n);
            int rest = x11->buf_w - x11->buf_x - n;
            if (rest > 0)
              memmove(&x11->buf[x11->buf_y * x11->buf_w + x11->buf_x + n],
                      &x11->buf[x11->buf_y * x11->buf_w + x11->buf_x], rest);
            memset(&x11->buf[x11->buf_y * x11->buf_w + x11->buf_x], ' ', n);

          } else if (final == 'm') {
            // SGR: colors/attributes — ignore (no color support yet)

          } else if (final == 'h' || final == 'l') {
            // private mode set/reset (e.g. \x1b[?25h cursor visible) — ignore

          } else if (final == 'r') {
            // set scrolling region — ignore for now

          } else if (final == 'X') {
            // erase n characters
            int n = 1;
            sscanf(&seq[2], "%d", &n);
            if (x11->buf_x + n > x11->buf_w)
              n = x11->buf_w - x11->buf_x;
            memset(&x11->buf[x11->buf_y * x11->buf_w + x11->buf_x], 0, n);

          } else if (final == 'd') {
            // move cursor to absolute row: \x1b[nD
            int row = 1;
            sscanf(&seq[2], "%d", &row);
            x11->buf_y = (row > 0 ? row - 1 : 0);
            if (x11->buf_y >= x11->buf_h)
              x11->buf_y = x11->buf_h - 1;
          }

        } else if (seq[1] == 'O') {
          // SS3 sequences (numpad / function keys in some terminals)
          char final = seq[2];
          if (final == 'A' && x11->buf_y > 0)
            x11->buf_y--;
          else if (final == 'B' && x11->buf_y < x11->buf_h - 1)
            x11->buf_y++;
          else if (final == 'C' && x11->buf_x < x11->buf_w - 1)
            x11->buf_x++;
          else if (final == 'D' && x11->buf_x > 0)
            x11->buf_x--;

        } else if (seq[1] == 'M') {
          // reverse index: scroll down if at top
          if (x11->buf_y == 0) {
            memmove(&x11->buf[x11->buf_w], x11->buf,
                    x11->buf_w * (x11->buf_h - 1));
            memset(x11->buf, 0, x11->buf_w);
          } else {
            x11->buf_y--;
          }
        }

      } else if (buf[0] == '\x08' || buf[0] == '\x7f') {
        // backspace
        if (x11->buf_x > 0) {
          x11->buf_x--;
          x11->buf[x11->buf_y * x11->buf_w + x11->buf_x] = 0;
        }

      } else if (buf[0] == '\r') {
        x11->buf_x = 0;

      } else if (buf[0] == '\n') {
        if (!just_wrapped) {
          x11->buf_y++;
        }
        just_wrapped = false;

      } else if (buf[0] == '\t') {
        // tab: advance to next 8-column tab stop
        int tab = ((x11->buf_x / 8) + 1) * 8;
        if (tab >= x11->buf_w)
          tab = x11->buf_w - 1;
        while (x11->buf_x < tab)
          x11->buf[x11->buf_y * x11->buf_w + x11->buf_x++] = ' ';

      } else if (buf[0] == '\x07') {
        // BEL — ignore (could call XBell here)

      } else if (buf[0] == '\x0f' || buf[0] == '\x0e') {
        // shift in/out character set — ignore

      } else {
        // normal printable character
        if (buf[0] >= 0x20) {
          x11->buf[x11->buf_y * x11->buf_w + x11->buf_x] = buf[0];
          x11->buf_x++;
          if (x11->buf_x >= x11->buf_w) {
            x11->buf_x = 0;
            x11->buf_y++;
            just_wrapped = true;
          } else {
            just_wrapped = false;
          }
        }
      }

      // scroll if cursor went past last line
      if (x11->buf_y >= x11->buf_h) {
        memmove(x11->buf, &x11->buf[x11->buf_w], x11->buf_w * (x11->buf_h - 1));
        x11->buf_y = x11->buf_h - 1;
        memset(&x11->buf[x11->buf_y * x11->buf_w], 0, x11->buf_w);
      }

      x11_redraw(x11);
    }

    if (FD_ISSET(x11->fd, &readable)) {
      while (XPending(x11->dpy)) {
        XNextEvent(x11->dpy, &ev);
        switch (ev.type) {
        case Expose:
          x11_redraw(x11);
          break;
        case KeyPress:
          x11_key(&ev.xkey, pty, x11);
          break;
        case ButtonPress: {
          /* Ctrl+scroll wheel: Button4 = scroll up (zoom in),
                                Button5 = scroll down (zoom out) */
          XButtonEvent *be = &ev.xbutton;
          if (be->state & ControlMask) {
            if (be->button == Button4)
              x11_zoom(x11, pty, +1);
            else if (be->button == Button5)
              x11_zoom(x11, pty, -1);
            x11_redraw(x11);
          }
          break;
        }
        case ConfigureNotify: {
          XConfigureEvent *ce = &ev.xconfigure;
          if (ce->width != x11->w || ce->height != x11->h) {
            if (!x11_resize(x11, pty, ce->width, ce->height)) {
              fprintf(stderr, "resize failed\n");
              return 1;
            }
          }
          x11_redraw(x11);
          break;
        }
        }
      }
    }
  }

  return 0;
}

int main() {
  struct PTY pty;
  struct X11 x11 = {0};

  if (!x11_setup(&x11))
    return 1;

  if (!pt_pair(&pty))
    return 1;

  if (!term_set_size(&pty, &x11))
    return 1;

  if (!spawn(&pty))
    return 1;

  return run(&pty, &x11);
}
