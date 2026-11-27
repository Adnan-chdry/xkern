#!/usr/bin/env python3
"""kmenuconfig - ncurses editor for XKERN kernel + sysrc/initrd options.

Reads include/kernel.config, osfmk/sysrc/units.list,
osfmk/sysrc/config/plugins.list and osfmk/sysrc/initrd.apps.  Space toggles
0/1 options, Enter edits a value, 's' saves, 'b' rebuilds the customized
initrd and 'i' rebuilds the whole ISO.
"""

import curses
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
KCONFIG = ROOT / "include/kernel.config"
UNITS = ROOT / "osfmk/sysrc/units.list"
PLUGINS = ROOT / "osfmk/sysrc/config/plugins.list"
APPS = ROOT / "osfmk/sysrc/initrd.apps"
BUILD_SCRIPT = ROOT / "scripts/build_initramfs.sh"

PAGES = ["Kernel", "Sysrc Units", "Sysrc Plugins", "Initrd Apps"]


class Entry:
    def __init__(self, kind, name, value, line, section="", toggleable=True):
        self.kind = kind
        self.name = name
        self.value = str(value)
        self.line = line
        self.section = section
        self.toggleable = toggleable

    @property
    def on(self):
        return self.value.strip() in ("1", "true", "yes")

    @property
    def marker(self):
        if not self.toggleable:
            return "  "
        return "[*]" if self.on else "[ ]"


class State:
    def __init__(self):
        self.lines = {}
        self.entries = {}
        self.cursor = {page: 0 for page in PAGES}
        self.page = 0
        self.msg = "SPACE toggle  ENTER edit  Tab next  s save  b initrd  i iso  q quit"
        self.dirty = False


def read_lines(path):
    text = path.read_text(encoding="utf-8")
    lines = text.split("\n")
    if lines and lines[-1] == "":
        lines.pop()
    return lines


def write_lines(path, lines):
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")


def section_from(lines, upto):
    section = ""
    for line in lines[:upto]:
        s = line.strip()
        if not s:
            continue
        if s.startswith("/*") or s.startswith("#"):
            s = s.strip("/*# ").strip()
            if s and not s.startswith("define"):
                section = s[:52]
    return section


def load_kernel(state):
    lines = read_lines(KCONFIG)
    state.lines["kernel"] = lines
    entries = []
    define_re = re.compile(r"^\s*#define\s+([A-Za-z_][A-Za-z0-9_]*)\s+(.*)$")
    for i, line in enumerate(lines):
        m = define_re.match(line)
        if not m:
            continue
        name, rest = m.group(1), m.group(2)
        if "/*" in rest:
            rest = rest.split("/*", 1)[0]
        value = rest.strip()
        entries.append(Entry("kernel", name, value, i,
                             section_from(lines, i),
                             toggleable=value in ("0", "1")))
    state.entries[PAGES[0]] = entries


def load_units(state):
    lines = read_lines(UNITS)
    state.lines["units"] = lines
    entries = []
    for i, line in enumerate(lines):
        s = line.strip()
        enabled = True
        if s.startswith("#"):
            enabled = False
            s = s[1:].strip()
        if s.endswith(".service") and not any(c in s for c in " \t="):
            entries.append(Entry("unit", s, "1" if enabled else "0", i,
                                 "sysrc units"))
    state.entries[PAGES[1]] = entries


def load_kv(path, key, page, state, section):
    lines = read_lines(path)
    state.lines[key] = lines
    entries = []
    for i, line in enumerate(lines):
        s = line.strip()
        if not s or s.startswith("#") or "=" not in s:
            continue
        name, value = s.split("=", 1)
        name = name.strip()
        if not re.match(r"^[A-Za-z_][A-Za-z0-9_]*$", name):
            continue
        entries.append(Entry(key, name, value.strip(), i, section))
    state.entries[page] = entries


def load_all(state):
    load_kernel(state)
    load_units(state)
    load_kv(PLUGINS, "plugins", PAGES[2], state, "sysrc plugins")
    load_kv(APPS, "apps", PAGES[3], state, "initrd bundles")


def replace_define(line, name, value):
    m = re.match(r"^(\s*#define\s+" + re.escape(name) + r"\s+)(.*)$", line)
    if not m:
        return line
    rest = m.group(2)
    comment = ""
    if "/*" in rest:
        comment = " " + rest[rest.index("/*"):].strip()
    return m.group(1) + value.strip() + comment


def replace_kv(line, name, value):
    m = re.match(r"^(\s*" + re.escape(name) + r"\s*=\s*)(.*)$", line)
    if not m:
        return line
    rest = m.group(2)
    comment = ""
    if "#" in rest:
        comment = " " + rest[rest.index("#"):].strip()
    return m.group(1) + value.strip() + comment


def save_all(state):
    kernel_lines = state.lines["kernel"]
    for e in state.entries[PAGES[0]]:
        kernel_lines[e.line] = replace_define(kernel_lines[e.line], e.name, e.value)

    unit_lines = state.lines["units"]
    for e in state.entries[PAGES[1]]:
        unit_lines[e.line] = e.name if e.on else "# " + e.name

    plugin_lines = state.lines["plugins"]
    for e in state.entries[PAGES[2]]:
        plugin_lines[e.line] = replace_kv(plugin_lines[e.line], e.name,
                                          "1" if e.on else "0")

    app_lines = state.lines["apps"]
    for e in state.entries[PAGES[3]]:
        app_lines[e.line] = replace_kv(app_lines[e.line], e.name,
                                       "1" if e.on else "0")

    write_lines(KCONFIG, kernel_lines)
    write_lines(UNITS, unit_lines)
    write_lines(PLUGINS, plugin_lines)
    write_lines(APPS, app_lines)

    # Reload so line indexes and parsed values stay in sync with the files.
    load_all(state)
    state.dirty = False
    return True


def run_build(state, iso=False):
    if not save_all(state):
        return
    curses.endwin()
    rc = 1
    try:
        rc = subprocess.call(["make", "iso"] if iso else [str(BUILD_SCRIPT)],
                             cwd=str(ROOT))
    except OSError as exc:
        state.msg = f"build failed: {exc}"
    finally:
        try:
            curses.doupdate()
        except curses.error:
            pass
    if rc == 0:
        state.msg = "ISO rebuilt with current options" if iso else \
                    "initrd rebuilt with current options"
    else:
        state.msg = f"build failed (exit {rc})"


def toggle(state):
    page = PAGES[state.page]
    entries = state.entries[page]
    if not entries:
        return
    e = entries[state.cursor[page]]
    if not e.toggleable:
        state.msg = "use ENTER to edit this value"
        return
    if e.kind == "kernel":
        if e.value.strip() not in ("0", "1"):
            state.msg = "use ENTER to edit this value"
            return
        e.value = "0" if e.value.strip() == "1" else "1"
    else:
        e.value = "0" if e.on else "1"
    state.msg = f"{e.name} = {e.value}"
    state.dirty = True


def edit_value(stdscr, state):
    page = PAGES[state.page]
    entries = state.entries[page]
    if not entries:
        return
    e = entries[state.cursor[page]]
    h, w = stdscr.getmaxyx()
    width = min(max(24, w - 6), 78)
    win = curses.newwin(5, width, max(1, h // 2 - 2), max(1, (w - width) // 2))
    win.keypad(True)
    buf = list(e.value)

    def render():
        win.erase()
        win.box()
        title = f" {e.name} "
        win.addnstr(0, 1, title, width - 2, curses.A_BOLD)
        win.addnstr(2, 2, "".join(buf), width - 4)
        win.addnstr(3, 2, "ENTER save   ESC cancel", width - 4, curses.A_DIM)
        win.refresh()

    curses.curs_set(1)
    render()
    cancelled = False
    while True:
        ch = win.getch()
        if ch in (10, 13):
            break
        if ch == 27:
            cancelled = True
            break
        if ch in (8, 127, curses.KEY_BACKSPACE):
            if buf:
                buf.pop()
        elif 32 <= ch < 127:
            buf.append(chr(ch))
        render()
    curses.curs_set(0)
    win.erase()
    win.refresh()
    del win
    stdscr.refresh()

    if not cancelled:
        e.value = "".join(buf).strip()
        if e.kind == "kernel":
            e.toggleable = e.value in ("0", "1")
        state.msg = f"{e.name} = {e.value}"
        state.dirty = True


def draw(stdscr, state):
    stdscr.erase()
    h, w = stdscr.getmaxyx()
    if h < 6 or w < 30:
        stdscr.addstr(0, 0, "terminal too small")
        stdscr.refresh()
        return

    title = "XKERN kmenuconfig - kernel.config + sysrc/initrd"
    stdscr.addnstr(0, 0, title, w - 1, curses.A_BOLD)

    tabs = "  ".join(("[" + p + "]") if i == state.page else p
                     for i, p in enumerate(PAGES))
    stdscr.addnstr(1, 0, tabs, w - 1, curses.A_UNDERLINE)

    page = PAGES[state.page]
    entries = state.entries[page]
    view = max(1, h - 6)
    top = max(0, min(state.cursor[page] - view // 2,
                     max(0, len(entries) - view)))

    for row, e in enumerate(entries[top:top + view]):
        y = 3 + row
        if y >= h - 2:
            break
        last_section = (top + row == 0 or
                        entries[top + row - 1].section != e.section)
        if last_section and e.section:
            stdscr.addnstr(y, 0, "-- " + e.section, w - 1, curses.A_DIM)
            continue
        selected = (top + row == state.cursor[page])
        pointer = ">" if selected else " "
        text = f"{pointer}{e.marker:3} {e.name:<30} {e.value}"
        attr = curses.A_REVERSE if selected else 0
        stdscr.addnstr(y, 0, text, w - 1, attr)

    footer = state.msg + (" *" if state.dirty else "")
    stdscr.addnstr(h - 2, 0, footer, w - 1, curses.A_BOLD)
    stdscr.addnstr(h - 1, 0, "SPACE toggle | ENTER edit | Tab page | "
                              "s save | b initrd | i iso | q quit",
                   w - 1, curses.A_DIM)
    stdscr.refresh()


def main(stdscr):
    curses.curs_set(0)
    stdscr.keypad(True)
    state = State()
    load_all(state)

    while True:
        draw(stdscr, state)
        ch = stdscr.getch()
        page = PAGES[state.page]
        entries = state.entries[page]

        if ch == curses.KEY_RESIZE:
            continue
        if ch == ord("\t"):
            state.page = (state.page + 1) % len(PAGES)
        elif ch in (curses.KEY_RIGHT,):
            state.page = (state.page + 1) % len(PAGES)
        elif ch in (curses.KEY_LEFT,):
            state.page = (state.page - 1) % len(PAGES)
        elif ch in (curses.KEY_DOWN, ord("j")):
            if entries:
                state.cursor[page] = min(state.cursor[page] + 1,
                                         len(entries) - 1)
        elif ch in (curses.KEY_UP, ord("k")):
            if entries:
                state.cursor[page] = max(state.cursor[page] - 1, 0)
        elif ch == ord(" "):
            toggle(state)
        elif ch in (10, 13, curses.KEY_ENTER):
            edit_value(stdscr, state)
        elif ch == ord("s"):
            save_all(state)
            state.msg = "configuration saved"
        elif ch == ord("b"):
            run_build(state, iso=False)
        elif ch == ord("i"):
            run_build(state, iso=True)
        elif ch == ord("?"):
            state.msg = ("Toggle 0/1 options with SPACE; edit any value with "
                         "ENTER. b rebuilds initrd, i rebuilds ISO.")
        elif ch in (ord("q"), 27):
            if state.dirty:
                state.msg = "unsaved changes: press s to save, q again to quit"
                draw(stdscr, state)
                if stdscr.getch() not in (ord("q"), 27):
                    continue
            break


if __name__ == "__main__":
    try:
        curses.wrapper(main)
    except KeyboardInterrupt:
        sys.exit(0)
