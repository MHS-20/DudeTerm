#define _XOPEN_SOURCE 600
#define _DEFAULT_SOURCE
#include <X11/Xlib.h>
#include <X11/Xutil.h>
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
#define SHELL "/bin/dash"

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

  XFontStruct *xfont;
  int font_width, font_height;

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

void x11_key(XKeyEvent *ev, struct PTY *pty) {
  char buf[32];
  int i, num;
  KeySym ksym;

  num = XLookupString(ev, buf, sizeof buf, &ksym, 0);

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
        XDrawString(x11->dpy, x11->termwin, x11->termgc, x * x11->font_width,
                    y * x11->font_height + x11->xfont->ascent, buf, 1);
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

bool x11_resize(struct X11 *x11, struct PTY *pty, int new_w, int new_h) {
  // Compute new grid dimensions in characters
  int new_buf_w = new_w / x11->font_width;
  int new_buf_h = new_h / x11->font_height;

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

bool x11_setup(struct X11 *x11) {
  Colormap cmap;
  XColor color;
  XSetWindowAttributes wa = {
      .background_pixmap = ParentRelative,
      .event_mask =
          KeyPressMask | KeyReleaseMask | ExposureMask | StructureNotifyMask,
  };

  x11->dpy = XOpenDisplay(NULL);
  if (x11->dpy == NULL) {
    fprintf(stderr, "Cannot open display\n");
    return false;
  }

  x11->screen = DefaultScreen(x11->dpy);
  x11->root = RootWindow(x11->dpy, x11->screen);
  x11->fd = ConnectionNumber(x11->dpy);

  x11->xfont = XLoadQueryFont(x11->dpy, "fixed");
  if (x11->xfont == NULL) {
    fprintf(stderr, "Could not load font\n");
    return false;
  }
  x11->font_width = XTextWidth(x11->xfont, "m", 1);
  x11->font_height = x11->xfont->ascent + x11->xfont->descent;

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

  x11->w = x11->buf_w * x11->font_width;
  x11->h = x11->buf_h * x11->font_height;

  x11->termwin = XCreateWindow(
      x11->dpy, x11->root, 0, 0, x11->w, x11->h, 0,
      DefaultDepth(x11->dpy, x11->screen), CopyFromParent,
      DefaultVisual(x11->dpy, x11->screen), CWBackPixmap | CWEventMask, &wa);
  XStoreName(x11->dpy, x11->termwin, "eduterm");
  XMapWindow(x11->dpy, x11->termwin);
  x11->termgc = XCreateGC(x11->dpy, x11->termwin, 0, NULL);

  XSync(x11->dpy, False);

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
        perror("child read");
        return 1;
      }

      // Start of escape sequence
      if (buf[0] == '\x1b') {
        char seq[16];
        int slen = 0;
        seq[slen++] = '\x1b';

        // read the '[' or 'O'
        if (read(pty->master, &seq[slen], 1) > 0) {
          slen++;
          // read until we hit the final byte (a letter or ~)
          while (slen < (int)sizeof(seq) - 1) {
            if (read(pty->master, &seq[slen], 1) <= 0)
              break;
            char c = seq[slen++];
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '~')
              break;
          }
        }

        // Now interpret the sequence
        if (seq[1] == '[') {
          if (seq[2] == 'A' && x11->buf_y > 0)
            x11->buf_y--; // up
          else if (seq[2] == 'B' && x11->buf_y < x11->buf_h - 1)
            x11->buf_y++; // down
          else if (seq[2] == 'C' && x11->buf_x < x11->buf_w - 1)
            x11->buf_x++; // right
          else if (seq[2] == 'D' && x11->buf_x > 0)
            x11->buf_x--;           // left
          else if (seq[2] == 'K') { // erase to end of line
            memset(&x11->buf[x11->buf_y * x11->buf_w + x11->buf_x], 0,
                   x11->buf_w - x11->buf_x);
          } else if (seq[2] == '2' && seq[3] == 'J') { // clear screen
            memset(x11->buf, 0, x11->buf_w * x11->buf_h);
            x11->buf_x = x11->buf_y = 0;
          } else if (seq[2] == 'H') { // cursor home
            x11->buf_x = x11->buf_y = 0;
          }
        }

      } else if (buf[0] == '\x08' || buf[0] == '\x7f') {
        // Backspace: move left and clear
        if (x11->buf_x > 0) {
          x11->buf_x--;
          x11->buf[x11->buf_y * x11->buf_w + x11->buf_x] = 0;
        }

      } else if (buf[0] == '\r') {
        x11->buf_x = 0;

      } else if (buf[0] == '\n') {
        if (!just_wrapped) {
          x11->buf_y++;
          just_wrapped = false;
        }

      } else {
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

      // scroll if needed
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
          x11_key(&ev.xkey, pty);
          break;
        case ConfigureNotify: {
          XConfigureEvent *ce = &ev.xconfigure;
          if (ce->width != x11->w || ce->height != x11->h) {
            if (!x11_resize(x11, pty, ce->width, ce->height)) {
              fprintf(stderr, "resize failed\n");
              return 1;
            }
            x11_redraw(x11);
          }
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
  struct X11 x11;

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
