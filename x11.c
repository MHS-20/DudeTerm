#include "dudeterm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *zoom_fonts[] = {
    "monospace:size=8",  "monospace:size=10", "monospace:size=12",
    "monospace:size=14", "monospace:size=18", "monospace:size=24",
};

/* ---- palette ------------------------------------------------------------ */

/* Standard xterm 256-colour palette.
   Indices 0-7:   standard colours
   Indices 8-15:  bright/intense colours
   Indices 16-231: 6x6x6 colour cube
   Indices 232-255: greyscale ramp
   Index 256: default fg (#aaaaaa)
   Index 257: default bg (#000000)                                           */
static void palette_init(struct X11 *x11) {
  Visual   *vis  = DefaultVisual(x11->dpy, x11->screen);
  Colormap  cmap = DefaultColormap(x11->dpy, x11->screen);

  /* Standard 16 colours (matches xterm defaults) */
  static const uint32_t ansi16[16] = {
    0x000000, 0xcc0000, 0x4e9a06, 0xc4a000,
    0x3465a4, 0x75507b, 0x06989a, 0xd3d7cf,
    0x555753, 0xef2929, 0x8ae234, 0xfce94f,
    0x729fcf, 0xad7fa8, 0x34e2e2, 0xeeeeec,
  };

  for (int i = 0; i < 16; i++) {
    uint32_t rgb = ansi16[i];
    XRenderColor rc = {
      .red   = (unsigned short)(((rgb >> 16) & 0xff) * 0x0101),
      .green = (unsigned short)(((rgb >>  8) & 0xff) * 0x0101),
      .blue  = (unsigned short)(((rgb >>  0) & 0xff) * 0x0101),
      .alpha = 0xffff,
    };
    XftColorAllocValue(x11->dpy, vis, cmap, &rc, &x11->palette[i]);
  }

  /* 6x6x6 colour cube: indices 16-231 */
  static const unsigned short cube[6] = {0, 0x5f5f, 0x8787, 0xafaf, 0xd7d7, 0xffff};
  for (int i = 0; i < 216; i++) {
    XRenderColor rc = {
      .red   = cube[(i / 36) % 6],
      .green = cube[(i /  6) % 6],
      .blue  = cube[(i /  1) % 6],
      .alpha = 0xffff,
    };
    XftColorAllocValue(x11->dpy, vis, cmap, &rc, &x11->palette[16 + i]);
  }

  /* Greyscale ramp: indices 232-255 */
  for (int i = 0; i < 24; i++) {
    unsigned short v = (unsigned short)((8 + i * 10) * 0x0101);
    XRenderColor rc = { .red = v, .green = v, .blue = v, .alpha = 0xffff };
    XftColorAllocValue(x11->dpy, vis, cmap, &rc, &x11->palette[232 + i]);
  }

  /* Index 256 = default fg, 257 = default bg */
  XRenderColor dfg = { .red=0xaaaa, .green=0xaaaa, .blue=0xaaaa, .alpha=0xffff };
  XftColorAllocValue(x11->dpy, vis, cmap, &dfg, &x11->palette[256]);
  XRenderColor dbg = { .red=0, .green=0, .blue=0, .alpha=0xffff };
  XftColorAllocValue(x11->dpy, vis, cmap, &dbg, &x11->palette[257]);
}

/* ---- helpers ------------------------------------------------------------ */

/* Zero-initialise a range of cells (ch=0, fg/bg=COLOR_DEFAULT) */
static void cells_clear(Cell *cells, int count) {
  for (int i = 0; i < count; i++) {
    cells[i].ch   = 0;
    cells[i].fg   = COLOR_DEFAULT;
    cells[i].bg   = COLOR_DEFAULT;
    cells[i].attr = 0;
  }
}

/* ---- font ---------------------------------------------------------------- */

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

  x11->xfont       = new_font;
  x11->font_width  = new_font->max_advance_width;
  x11->font_height = new_font->ascent + new_font->descent;
  x11->zoom_level  = zoom_level;

  return true;
}

/* ---- resize ------------------------------------------------------------- */

bool x11_resize(struct X11 *x11, struct PTY *pty, int new_w, int new_h) {
  int new_buf_w = new_w / x11->font_width;
  int new_buf_h = new_h / x11->font_height;

  if (new_buf_w < 1) new_buf_w = 1;
  if (new_buf_h < 1) new_buf_h = 1;

  if (new_buf_w == x11->buf_w && new_buf_h == x11->buf_h)
    return true;

  int new_cells = new_buf_w * new_buf_h;

  Cell *new_buf = malloc(new_cells * sizeof(Cell));
  if (!new_buf) { perror("malloc(buf)"); return false; }
  cells_clear(new_buf, new_cells);

  bool *new_dirty = malloc(new_cells * sizeof(bool));
  if (!new_dirty) { perror("malloc(dirty)"); free(new_buf); return false; }
  memset(new_dirty, 1, new_cells * sizeof(bool));

  int copy_h = x11->buf_h < new_buf_h ? x11->buf_h : new_buf_h;
  int copy_w = x11->buf_w < new_buf_w ? x11->buf_w : new_buf_w;
  for (int y = 0; y < copy_h; y++)
    memcpy(&new_buf[y * new_buf_w], &x11->buf[y * x11->buf_w],
           copy_w * sizeof(Cell));

  free(x11->buf);
  free(x11->dirty);
  x11->buf   = new_buf;
  x11->dirty = new_dirty;
  x11->buf_w = new_buf_w;
  x11->buf_h = new_buf_h;
  x11->w     = new_w;
  x11->h     = new_h;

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

/* ---- setup -------------------------------------------------------------- */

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
  x11->root   = RootWindow(x11->dpy, x11->screen);
  x11->fd     = ConnectionNumber(x11->dpy);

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

  int cells = x11->buf_w * x11->buf_h;
  x11->buf = malloc(cells * sizeof(Cell));
  if (!x11->buf) { perror("malloc(buf)"); return false; }
  cells_clear(x11->buf, cells);

  x11->dirty = malloc(cells * sizeof(bool));
  if (!x11->dirty) { perror("malloc(dirty)"); return false; }
  memset(x11->dirty, 1, cells * sizeof(bool));

  x11->last_cx = 0;
  x11->last_cy = 0;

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

  /* Build the 256-colour palette (+ 2 default slots) */
  palette_init(x11);

  /* col_xft_fg points at palette[256] (default fg) for compatibility */
  x11->col_xft_fg = x11->palette[256];

  x11->xdraw = XftDrawCreate(x11->dpy, x11->termwin,
                             DefaultVisual(x11->dpy, x11->screen),
                             DefaultColormap(x11->dpy, x11->screen));
  if (!x11->xdraw) {
    fprintf(stderr, "Could not create XftDraw\n");
    return false;
  }

  return true;
}
