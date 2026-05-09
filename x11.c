#include "dudeterm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *zoom_fonts[] = {
    "monospace:size=8",  "monospace:size=10", "monospace:size=12",
    "monospace:size=14", "monospace:size=18", "monospace:size=24",
};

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
  int new_buf_w = new_w / x11->font_width;
  int new_buf_h = new_h / x11->font_height;

  if (new_buf_w < 1) new_buf_w = 1;
  if (new_buf_h < 1) new_buf_h = 1;

  if (new_buf_w == x11->buf_w && new_buf_h == x11->buf_h)
    return true;

  char *new_buf = calloc(new_buf_w * new_buf_h, 1);
  if (!new_buf) {
    perror("calloc");
    return false;
  }
  bool *new_dirty = malloc(new_buf_w * new_buf_h * sizeof(bool));
  if (!new_dirty) { perror("malloc"); free(new_buf); return false; }
  memset(new_dirty, 1, new_buf_w * new_buf_h * sizeof(bool));

  int copy_h = x11->buf_h < new_buf_h ? x11->buf_h : new_buf_h;
  int copy_w = x11->buf_w < new_buf_w ? x11->buf_w : new_buf_w;
  for (int y = 0; y < copy_h; y++)
    memcpy(&new_buf[y * new_buf_w], &x11->buf[y * x11->buf_w], copy_w);

  free(x11->buf);
  free(x11->dirty);
  x11->buf = new_buf;
  x11->dirty = new_dirty;
  x11->buf_w = new_buf_w;
  x11->buf_h = new_buf_h;
  x11->w = new_w;
  x11->h = new_h;

  if (x11->buf_x >= x11->buf_w) x11->buf_x = x11->buf_w - 1;
  if (x11->buf_y >= x11->buf_h) x11->buf_y = x11->buf_h - 1;

  return term_set_size(pty, x11);
}

void x11_zoom(struct X11 *x11, struct PTY *pty, int delta) {
  int new_level = x11->zoom_level + delta;
  if (new_level < ZOOM_MIN || new_level > ZOOM_MAX)
    return;

  if (!x11_set_font(x11, new_level))
    return;

  x11_resize(x11, pty, x11->w, x11->h);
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
  x11->dirty = malloc(x11->buf_w * x11->buf_h * sizeof(bool));
  if (!x11->dirty) { perror("malloc"); return false; }
  memset(x11->dirty, 1, x11->buf_w * x11->buf_h * sizeof(bool));
  x11->last_cx = 0; x11->last_cy = 0;

  x11->termwin = XCreateWindow(
      x11->dpy, x11->root, 0, 0, 640, 400, 0,
      DefaultDepth(x11->dpy, x11->screen), CopyFromParent,
      DefaultVisual(x11->dpy, x11->screen), CWBackPixmap | CWEventMask, &wa);
  XStoreName(x11->dpy, x11->termwin, "dudeterm");
  XMapWindow(x11->dpy, x11->termwin);
  x11->termgc = XCreateGC(x11->dpy, x11->termwin, 0, NULL);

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
