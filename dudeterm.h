#ifndef DUDETERM_H
#define DUDETERM_H

#define _XOPEN_SOURCE 600
#define _DEFAULT_SOURCE

#include <X11/Xft/Xft.h>
#include <X11/Xlib.h>
#include <stdbool.h>

#define SHELL "/bin/bash"

/* --- Zoom levels --- */
#define ZOOM_DEFAULT 2
#define ZOOM_MIN 0
#define ZOOM_MAX 5

extern const char *zoom_fonts[];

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

  XftFont *xfont;
  XftDraw *xdraw;
  XftColor col_xft_fg;

  int font_width;
  int font_height;
  int zoom_level;

  char *buf; /* grid */
  int buf_w, buf_h;
  int buf_x, buf_y;
};

/* pty.c */
bool pt_pair(struct PTY *pty);
bool term_set_size(struct PTY *pty, struct X11 *x11);
bool spawn(struct PTY *pty);

/* x11.c */
bool x11_setup(struct X11 *x11);
bool x11_set_font(struct X11 *x11, int zoom_level);
bool x11_resize(struct X11 *x11, struct PTY *pty, int new_w, int new_h);
void x11_zoom(struct X11 *x11, struct PTY *pty, int delta);

/* vt.c */
void x11_redraw(struct X11 *x11);
void vt_process_byte(struct X11 *x11, struct PTY *pty, char c, bool *just_wrapped);

/* main.c */
void x11_key(XKeyEvent *ev, struct PTY *pty, struct X11 *x11);
int run(struct PTY *pty, struct X11 *x11);

#endif /* DUDETERM_H */
