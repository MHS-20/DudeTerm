#include "dudeterm.h"

#include <fcntl.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <termios.h>
#include <unistd.h>

bool term_set_size(struct PTY *pty, struct X11 *x11) {
  struct winsize ws = {
      .ws_col = x11->buf_w,
      .ws_row = x11->buf_h,
  };

  if (ioctl(pty->master, TIOCSWINSZ, &ws) == -1) {
    perror("ioctl(TIOCSWINSZ)");
    return false;
  }

  return true;
}

bool pt_pair(struct PTY *pty) {
  char *slave_name;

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
    perror("unlockpt");
    return false;
  }

  slave_name = ptsname(pty->master);
  if (slave_name == NULL) {
    perror("ptsname");
    return false;
  }

  pty->slave = open(slave_name, O_RDWR | O_NOCTTY);
  if (pty->slave == -1) {
    perror("open(slave_name)");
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

/* Drain one byte from the read-ahead buffer; if empty, read directly. */
ssize_t pty_getc(struct PTY *pty, char *out) {
  if (pty->rbuf_r < pty->rbuf_w) {
    *out = pty->rbuf[pty->rbuf_r++];
    return 1;
  }
  return read(pty->master, out, 1);
}
