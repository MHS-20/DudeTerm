#define _XOPEN_SOURCE 600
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
  GC termgc;
  unsigned long col_fg, col_bg;
  int w, h;

  XFontStruct *xfont;
  int font_width, font_height;

  char *buf;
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
