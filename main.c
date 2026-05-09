#include "dudeterm.h"

#include <X11/keysym.h>
#include <stdio.h>
#include <sys/select.h>
#include <unistd.h>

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
  case XK_Up:    write(pty->master, "\x1b[A", 3); return;
  case XK_Down:  write(pty->master, "\x1b[B", 3); return;
  case XK_Right: write(pty->master, "\x1b[C", 3); return;
  case XK_Left:  write(pty->master, "\x1b[D", 3); return;
  case XK_Delete:    write(pty->master, "\x1b[3~", 4); return;
  case XK_BackSpace: write(pty->master, "\x7f", 1);    return;
  case XK_Home:  write(pty->master, "\x1b[H", 3); return;
  case XK_End:   write(pty->master, "\x1b[F", 3); return;
  }

  for (i = 0; i < num; i++)
    write(pty->master, &buf[i], 1);
}

int run(struct PTY *pty, struct X11 *x11) {
  int maxfd;
  fd_set readable;
  XEvent ev;
  bool just_wrapped = false;
  bool need_redraw  = false;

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
      pty->rbuf_r = 0;
      ssize_t n = read(pty->master, pty->rbuf, PTY_RBUF_SIZE);
      if (n <= 0) {
        fprintf(stderr, "Nothing to read from child: ");
        perror(NULL);
        return 1;
      }
      pty->rbuf_w = (int)n;
      while (pty->rbuf_r < pty->rbuf_w) {
        char c = pty->rbuf[pty->rbuf_r++];
        vt_process_byte(x11, pty, c, &just_wrapped);
      }
      need_redraw = true;
    }

    if (FD_ISSET(x11->fd, &readable)) {
      while (XPending(x11->dpy)) {
        XNextEvent(x11->dpy, &ev);
        switch (ev.type) {
        case Expose:
          need_redraw = true;
          break;
        case KeyPress:
          x11_key(&ev.xkey, pty, x11);
          break;
        case ButtonPress: {
          XButtonEvent *be = &ev.xbutton;
          if (be->state & ControlMask) {
            if (be->button == Button4) x11_zoom(x11, pty, +1);
            else if (be->button == Button5) x11_zoom(x11, pty, -1);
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
          need_redraw = true;
          break;
        }
        }
      }
    }

    if (need_redraw) {
      x11_redraw(x11);
      need_redraw = false;
    }
  }

  return 0;
}

int main(void) {
  struct PTY pty;
  struct X11 x11 = {0};

  if (!x11_setup(&x11))  return 1;
  if (!pt_pair(&pty))    return 1;
  if (!term_set_size(&pty, &x11)) return 1;
  if (!spawn(&pty))      return 1;

  return run(&pty, &x11);
}
