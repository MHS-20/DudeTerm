# DudeTerm

A minimal terminal emulator for X11, written in C from scratch. No ncurses,
no VTE, no toolkit — just Xlib, Xft, and a PTY.

## Building

```sh
make
```

Requires: `libx11`, `libxft`, `libfontconfig` (development headers).

On Debian/Ubuntu:

```sh
sudo apt install libx11-dev libxft-dev libfontconfig1-dev
```

## Running

```sh
make run
```

By default spawns `/bin/bash` in a new PTY. Change the `SHELL` define in `dudeterm.h` to
use a different shell.

## Features

### Display

- Renders text via **Xft** (antialiased, font-config fonts)
- Default font: `monospace`, configurable via the `zoom_fonts[]` array
- Solid block **cursor** tracking the current position
- Transparent handling of the **autowrap** flag (no double newline on wrap)

### Colours

- Full **xterm 256-colour palette**:
  - Indices 0–7: standard ANSI colours (gnome-terminal defaults)
  - Indices 8–15: bright/intense variants
  - Indices 16–231: 6×6×6 RGB colour cube
  - Indices 232–255: 24-step greyscale ramp
- **SGR attributes** (`ESC [ ... m`):

  | Code | Effect |
  |------|--------|
  | `0` | Reset all attributes |
  | `1` | Bold |
  | `7` | Reverse video |
  | `22` | Normal intensity (clear bold) |
  | `27` | Clear reverse |
  | `30–37` | Set foreground (standard colours) |
  | `38;5;n` | Set foreground (256-colour) |
  | `38;2;r;g;b` | Set foreground (24-bit, mapped to nearest cube index) |
  | `39` | Default foreground |
  | `40–47` | Set background (standard colours) |
  | `48;5;n` | Set background (256-colour) |
  | `48;2;r;g;b` | Set background (24-bit, mapped to nearest cube index) |
  | `49` | Default background |
  | `90–97` | Set foreground (bright colours) |
  | `100–107` | Set background (bright colours) |

- Per-cell foreground and background stored in the grid; colours survive
  scrolling and resizing
- Tools like `htop`, `ls --color`, `git diff`, `vim`, and coloured shell
  prompts all render correctly

### Keyboard input

- Printable ASCII forwarded directly to the PTY
- **Arrow keys**: `↑ ↓ ← →` (`ESC [ A/B/C/D`)
- **Delete**: `ESC [ 3 ~`
- **Backspace**: `DEL` (0x7F)
- **Home / End**: `ESC [ H` / `ESC [ F`
- **SS3 arrow keys** (numpad / application mode): `ESC O A/B/C/D`
- **Ctrl+key** combinations forwarded as-is

### Zoom

- Six font sizes (zoom levels 0–5), cycling through 8 / 10 / 12 / 14 / 18 / 24 pt
- **Keyboard**: `Ctrl+Plus` / `Ctrl+Equal` to zoom in, `Ctrl+Minus` to zoom out, `Ctrl+0` to reset
- **Mouse**: `Ctrl+Scroll wheel` (Button4 / Button5)
- Resizing recalculates the grid and notifies the PTY via `TIOCSWINSZ`

### Resize

- Responds to `ConfigureNotify` events; grid columns and rows recomputed from
  window dimensions and current font metrics
- PTY is notified of the new size so applications (e.g. `vim`, `htop`) reflow
  correctly
- Content is preserved up to the new dimensions; new cells initialised to blank

### VT / escape sequence support

#### CSI sequences (`ESC [`)

| Sequence | Function |
|----------|----------|
| `ESC [ A` | Cursor up |
| `ESC [ B` | Cursor down |
| `ESC [ C` | Cursor right |
| `ESC [ D` | Cursor left |
| `ESC [ H` / `ESC [ f` | Cursor position (row; col) |
| `ESC [ d` | Cursor absolute row |
| `ESC [ J` | Erase display (modes 0, 1, 2, 3) |
| `ESC [ K` | Erase to end of line |
| `ESC [ X` | Erase n characters |
| `ESC [ P` | Delete n characters |
| `ESC [ @` | Insert n blank characters |
| `ESC [ m` | SGR (colours and attributes — see above) |
| `ESC [ h` / `ESC [ l` | Private mode set/reset (parsed, ignored) |
| `ESC [ r` | Set scrolling region (parsed, ignored) |

#### Other sequences

| Sequence | Function |
|----------|----------|
| `ESC M` | Reverse index (scroll down) |
| `ESC O A/B/C/D` | SS3 cursor keys |
| `ESC ] … BEL/ST` | OSC (parsed and consumed, not acted on) |
| `ESC ( )` | Character set designation (consumed, ignored) |

#### Control characters

| Byte | Function |
|------|----------|
| `0x08` / `0x7F` | Backspace |
| `0x09` | Tab (next 8-column tab stop) |
| `0x0A` | Line feed |
| `0x0D` | Carriage return |
| `0x07` | BEL (consumed, silent) |
| `0x0E` / `0x0F` | Shift-out / shift-in (consumed, ignored) |

### Performance

- **Batch PTY reads**: up to 4096 bytes consumed per `select()` wakeup
- **Single redraw per event loop iteration**: `x11_redraw` fires at most once
  per `select()` return regardless of how many bytes or X events arrived
- **Dirty-cell rendering**: only cells whose content changed since the last
  redraw are erased and repainted; unchanged cells are skipped entirely

## Source layout

| File | Responsibility |
|------|---------------|
| `dudeterm.h` | Shared types (`Cell`, `Pen`, `PTY`, `X11`), constants, prototypes |
| `main.c` | Event loop (`select`), keyboard handler, `main()` |
| `pty.c` | PTY creation (`posix_openpt`), `fork`/`exec`, `TIOCSWINSZ`, `pty_getc()` |
| `x11.c` | Window creation, Xft font management, 256-colour palette, resize/zoom |
| `vt.c` | VT/ANSI byte processor, SGR parser, `x11_redraw()` |

## Known limitations / not yet implemented

- No scrollback buffer — output that scrolls off the top is gone
- No UTF-8 / multibyte character support (single-byte cells only)
- No italic, underline, strikethrough, or blink attributes
- No alternate screen buffer (`smcup`/`rmcup`) — full-screen apps like `vim`
  write directly to the primary screen
- OSC sequences (window title changes, colour queries) are consumed but not acted on
- Scrolling region (`ESC [ r`) is parsed but not enforced
- 24-bit true colour is approximated to the nearest 6×6×6 cube entry

## Configuration

All compile-time options live in `dudeterm.h`:

| Define | Default | Meaning |
|--------|---------|---------|
| `SHELL` | `/bin/bash` | Shell to spawn |
| `ZOOM_DEFAULT` | `2` | Initial zoom level (0–5) |
| `ZOOM_MIN` | `0` | Minimum zoom level |
| `ZOOM_MAX` | `5` | Maximum zoom level |
| `PTY_RBUF_SIZE` | `4096` | PTY read-ahead buffer size (bytes) |

Font sizes for each zoom level are in the `zoom_fonts[]` array in `x11.c`.
Default fg/bg colours (`#aaaaaa` on `#000000`) are set in `x11_setup()` and
`palette_init()`.
