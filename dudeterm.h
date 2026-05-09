#ifndef DUDETERM_H
#define DUDETERM_H

#define _XOPEN_SOURCE 600
#define _DEFAULT_SOURCE

#include <X11/Xft/Xft.h>
#include <X11/Xlib.h>
#include <stdbool.h>
#include <stdint.h>

#define SHELL "/bin/bash"

/* --- Zoom levels --- */
#define ZOOM_DEFAULT 2
#define ZOOM_MIN 0
#define ZOOM_MAX 5

extern const char *zoom_fonts[];

#define PTY_RBUF_SIZE 4096

struct PTY {
  int master, slave;

  /* read-ahead buffer: main.c batch-reads here; pty_getc() drains it */
  char rbuf[PTY_RBUF_SIZE];
  int  rbuf_r; /* read  position */
  int  rbuf_w; /* write position */
};

/* Terminal cell attributes */
#define ATTR_BOLD    (1 << 0)
#define ATTR_REVERSE (1 << 1)

/* Sentinel meaning "use terminal default colour" */
#define COLOR_DEFAULT 256

typedef struct {
  char ch;
  unsigned short fg;   /* 0-255 palette index, or COLOR_DEFAULT */
  unsigned short bg;
  unsigned char  attr; /* ATTR_* bitmask */
} Cell;

/* Current SGR pen state (lives in vt.c as a static) */
typedef struct {
  unsigned short fg, bg;
  unsigned char  attr;
} Pen;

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

  /* 256-colour palette (indices 0-255) + 2 default slots (256=fg, 257=bg) */
  XftColor palette[258];

  int font_width;
  int font_height;
  int zoom_level;

  Cell *buf;   /* grid */
  bool *dirty; /* one flag per cell; set when cell content changes */
  int buf_w, buf_h;
  int buf_x, buf_y;
  int last_cx, last_cy; /* cursor position from last redraw */
};

/* pty.c */
bool pt_pair(struct PTY *pty);
bool term_set_size(struct PTY *pty, struct X11 *x11);
bool spawn(struct PTY *pty);
ssize_t pty_getc(struct PTY *pty, char *out); /* read one byte, buffer-aware */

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
