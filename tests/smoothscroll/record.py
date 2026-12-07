#!/usr/bin/env python3
#
# Records terminal sessions of real applications for tst_smoothscroll.
#
# Each scenario runs an application (tmux, vim, less, a shell) in a
# pseudo terminal of a fixed size, types keys into it and records the
# output with timestamps. Before each key press the scenario tells what
# should be detected as scrolled until the next key press:
#
#   "expect": null       not checked
#   "expect": []         nothing may scroll
#   "expect": [area...]  rectangles may only be detected inside the areas,
#                        and their shifts must add up to the area's
#                        "shift": a number of lines, "document" to compute
#                        the shift from where the session's "document" is
#                        shown in the area before and after, or null to
#                        allow any shift.
#
# Usage: record.py [scenario...]   (default: all scenarios)
# The recordings are written to the recordings directory next to this
# script. The environment of the applications is minimal and does not
# depend on the user's configuration.

import base64
import fcntl
import json
import os
import random
import select
import struct
import subprocess
import sys
import tempfile
import termios
import time

LINES = 24
COLUMNS = 80
HERE = os.path.dirname(os.path.abspath(__file__))
OUTPUT = os.path.join(HERE, "recordings")

CTRL_B = b"\x02"
CTRL_D = b"\x04"
CTRL_E = b"\x05"
CTRL_F = b"\x06"
CTRL_U = b"\x15"
CTRL_Y = b"\x19"
ESC = b"\x1b"


class Session:
    def __init__(self, argv, home, lines=LINES, columns=COLUMNS):
        self.lines = lines
        self.columns = columns
        self.home = home
        self.events = []
        master, slave = os.openpty()
        fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", lines, columns, 0, 0))
        env = {
            "HOME": home,
            "PATH": "/usr/bin:/bin",
            "TERM": "xterm",
            "LANG": "C.UTF-8",
            "LC_ALL": "C.UTF-8",
            "PS1": "$ ",
            "HISTFILE": "/dev/null",
            "LESSHISTFILE": "-",
            "SHELL": "/bin/bash",
        }
        self.process = subprocess.Popen(
            argv, stdin=slave, stdout=slave, stderr=slave, env=env, cwd=home,
            start_new_session=True, close_fds=True,
            preexec_fn=lambda: fcntl.ioctl(0, termios.TIOCSCTTY, 0))
        os.close(slave)
        self.fd = master
        self.start = time.monotonic()

    def now(self):
        return round((time.monotonic() - self.start) * 1000, 2)

    def pump(self, quiet=0.4, timeout=6.0):
        """Records output until there has been none for 'quiet' seconds."""
        end = time.monotonic() + timeout
        last = time.monotonic()
        while time.monotonic() < end and time.monotonic() - last < quiet:
            ready, _, _ = select.select([self.fd], [], [], 0.02)
            if not ready:
                continue
            try:
                data = os.read(self.fd, 65536)
            except OSError:
                return
            if not data:
                return
            self.events.append({"t": self.now(), "out": base64.b64encode(data).decode()})
            last = time.monotonic()

    def press(self, keys, action, expect=None, quiet=0.4):
        self.events.append({"t": self.now(), "action": action, "expect": expect})
        os.write(self.fd, keys)
        self.pump(quiet)

    def type(self, text, action=None):
        """Types a command, which must not scroll anything."""
        for ch in text:
            self.press(ch.encode(), action or "type %r" % text, [], quiet=0.05)
        self.pump(0.3)

    def close(self):
        try:
            self.process.kill()
        except ProcessLookupError:
            pass
        self.process.wait()
        os.close(self.fd)

    def save(self, name, description, document=None):
        session = {
            "description": description,
            "lines": self.lines,
            "columns": self.columns,
            "events": self.events,
        }
        if document:
            with open(document) as f:
                session["document"] = f.read().splitlines()
        os.makedirs(OUTPUT, exist_ok=True)
        path = os.path.join(OUTPUT, name + ".json")
        with open(path, "w") as f:
            json.dump(session, f, indent=0)
            f.write("\n")
        print("wrote %s: %d events" % (path, len(self.events)))


def area(shift, top=0, bottom=LINES - 1, left=0, right=COLUMNS - 1):
    return {"shift": shift, "top": top, "bottom": bottom, "left": left, "right": right}


def write_repetitive_code(path, functions=60):
    """C code in which only the first two lines of each function are unique."""
    with open(path, "w") as f:
        for i in range(functions):
            f.write("int function_%d(int value)\n{\n" % i)
            f.write("    int result = value * %d + 3;\n" % i)
            f.write("    if (result > 100)\n        result -= 42;\n")
            f.write("    return result;\n}\n\n")


def write_code(path, functions=40):
    """C code with mostly unique lines, and some common ones."""
    rng = random.Random(5)
    verbs = ["parse", "render", "update", "scroll", "draw", "compute", "load", "store"]
    nouns = ["line", "cell", "image", "window", "screen", "cursor", "region", "token"]
    fields = ["top", "bottom", "left", "right", "count", "flags", "width", "height"]
    with open(path, "w") as f:
        for i in range(functions):
            noun = nouns[i % len(nouns)]
            f.write("static int %s_%s_%d(struct %s *%s, int count)\n{\n"
                    % (verbs[i % len(verbs)], noun, i, noun, noun))
            f.write("    int total = 0;\n")
            for _ in range(rng.randint(2, 5)):
                kind = rng.random()
                field = rng.choice(fields)
                if kind < 0.35:
                    f.write("    %s->%s += %d;\n" % (noun, field, rng.randint(1, 999)))
                elif kind < 0.6:
                    f.write("    if (%s->%s > %d) {\n" % (noun, field, rng.randint(1, 999)))
                    f.write("        %s->%s = %d;\n" % (noun, rng.choice(fields), rng.randint(1, 999)))
                    f.write("        return -1;\n    }\n")
                elif kind < 0.8:
                    f.write("    for (int k = 0; k < count; ++k)\n        total += k;\n")
                else:
                    f.write("    %s_%s(%s, count - %d);\n" % (rng.choice(verbs), rng.choice(nouns), noun, rng.randint(1, 9)))
            f.write("    return total;\n}\n\n")


# -- tmux --

TMUX_CONF = """
set -g status-left "[test] "
set -g status-right ""
set -g escape-time 0
set -g default-command "env PS1='$ ' bash --norc --noprofile"
"""


class Tmux:
    def __init__(self, home, *split):
        self.socket = os.path.join(home, "tmux.sock")
        conf = os.path.join(home, "tmux.conf")
        with open(conf, "w") as f:
            f.write(TMUX_CONF)
        self.session = Session(["tmux", "-S", self.socket, "-f", conf, "new-session", "-c", home], home)
        self.session.pump(1.0)
        if split:
            self.command(None, "split-window", *split)
            self.session.pump(1.0)

    def command(self, action, *args):
        if action:
            self.session.events.append({"t": self.session.now(), "action": action, "expect": []})
        subprocess.run(["tmux", "-S", self.socket] + list(args), check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.session.pump(0.5)

    def panes(self):
        out = subprocess.run(["tmux", "-S", self.socket, "list-panes", "-F",
                              "#{pane_left} #{pane_top} #{pane_right} #{pane_bottom}"],
                             check=True, capture_output=True, text=True).stdout
        return [tuple(int(v) for v in line.split()) for line in out.splitlines()]

    def select(self, pane):
        self.command("select pane %d" % pane, "select-pane", "-t", ":.%d" % pane)

    def run(self, command, expect):
        self.session.type(command)
        self.session.press(b"\r", "run %r" % command, expect, quiet=0.6)

    def close(self):
        subprocess.run(["tmux", "-S", self.socket, "kill-server"],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.session.close()


def pane_area(pane, shift):
    left, top, right, bottom = pane
    return area(shift, top, bottom, left, right)


def tmux_session(home, name, description, split):
    for f in ("a", "b", "c"):
        open(os.path.join(home, f), "w").close()
    tmux = Tmux(home, *split)
    s = tmux.session
    first, second = tmux.panes()

    # Fill the panes: the first one with numbers, the second one with the
    # same command again and again.
    tmux.select(0)
    tmux.run("seq 100", None)
    tmux.select(1)
    for _ in range(12):
        tmux.run("ls", None)

    # The second pane shows "$ ls" and "a  b  c" over and over. Running ls
    # again scrolls by two lines, which looks like nothing moved.
    tmux.run("ls", [pane_area(second, None)])
    tmux.run("seq 3", [pane_area(second, 4)])
    tmux.run("echo one", [pane_area(second, 2)])

    tmux.select(0)
    tmux.run("seq 5", [pane_area(first, 6)])
    tmux.run("echo hello", [pane_area(first, 2)])
    tmux.run("seq 8", [pane_area(first, 9)])
    # the same output again: the lines moved, but they look the same
    tmux.run("seq 8", [pane_area(first, None)])
    # more output than fits in the pane
    tmux.run("seq 30", [pane_area(first, None)])
    tmux.run("clear", [])
    tmux.run("ls", [])

    tmux.close()
    s.save(name, description)


def tmux_side_by_side(home):
    tmux_session(home, "tmux-side-by-side",
                 "tmux with two panes side by side, which tmux has to redraw to scroll",
                 ["-h"])


def tmux_stacked(home):
    tmux_session(home, "tmux-stacked",
                 "tmux with two panes on top of each other, which tmux scrolls with scroll regions",
                 ["-v"])


# -- vim --

def vim_session(home, name, description, extra_args, window, write=write_code):
    code = os.path.join(home, "code.c")
    write(code)
    with open(os.path.join(home, "other.c"), "w") as f:
        for i in range(30):
            f.write("static const char *other_%d = \"text\";\n" % i)
    s = Session(["vim", "-u", "NONE", "-i", "NONE", "-N", "-n"] + extra_args + ["code.c"], home)
    s.pump(1.5)
    top, bottom, left, right = window
    moved = area("document", top, bottom, left, right)

    s.press(CTRL_E, "ctrl-e", [moved])
    s.press(CTRL_E, "ctrl-e", [moved])
    s.press(CTRL_Y, "ctrl-y", [moved])
    s.press(b"j", "j", [])
    s.press(CTRL_D, "ctrl-d", [moved])
    s.press(CTRL_U, "ctrl-u", [moved])
    for _ in range(4):
        s.press(CTRL_F, "ctrl-f", [moved])
    s.press(CTRL_B, "ctrl-b", [moved])
    s.press(CTRL_B, "ctrl-b", [moved])
    s.press(b"5" + CTRL_E, "5 ctrl-e", [moved])
    s.press(b"G", "G", [moved])
    s.press(CTRL_B, "ctrl-b", [moved])
    s.press(b"gg", "gg", [moved])
    s.press(b":q!\r", "quit", None)
    s.close()
    s.save(name, description, code)


def vim_single(home):
    vim_session(home, "vim", "vim with one window", [], (0, LINES - 2, 0, COLUMNS - 1))


def vim_repetitive(home):
    vim_session(home, "vim-repetitive", "vim showing text which repeats every eight lines",
                [], (0, LINES - 2, 0, COLUMNS - 1), write_repetitive_code)


def vim_vertical_split(home):
    # The left window shows other.c, the right one code.c with line
    # numbers relative to the cursor. The windows are separated by a column
    # of | characters, and the right one is scrolled.
    vim_session(home, "vim-vsplit", "vim with two windows side by side",
                ["-c", "vsplit other.c", "-c", "wincmd l", "-c", "set relativenumber nowrap"],
                (0, LINES - 3, COLUMNS // 2, COLUMNS - 1))


def vim_relative_number(home):
    vim_session(home, "vim-relativenumber", "vim with line numbers relative to the cursor",
                ["-c", "set relativenumber"], (0, LINES - 2, 0, COLUMNS - 1))


# -- emacs --

def write_prose(path, paragraphs=40):
    """Paragraphs of short lines separated by blank lines, like a commit
    message or a mail."""
    rng = random.Random(7)
    words = ["scroll", "window", "line", "text", "moved", "detect", "screen", "border",
             "redraw", "column", "editor", "pane", "anchor", "image", "terminal", "page"]
    with open(path, "w") as f:
        for p in range(paragraphs):
            for k in range(rng.randint(1, 5)):
                text = " ".join(rng.choice(words) for _ in range(rng.randint(2, 4)))
                f.write("    %d.%d %s\n" % (p, k, text))
            f.write("\n")


def write_sparse(path):
    """Generated blocks of text with a lot of blank lines and boxes between
    them, like the screen of an interactive program."""
    rng = random.Random(11)
    words = ["alpha", "bravo", "delta", "echo", "golf", "hotel", "kilo", "lima",
             "oscar", "papa", "quebec", "sierra", "tango", "victor", "yankee", "zulu"]

    def phrase(count):
        return " ".join(rng.choice(words) for _ in range(count))

    with open(path, "w") as f:
        f.write(" %s\n\n" % phrase(3))
        f.write("\u256d" + "\u2500" * 30 + "\n\u2502\n\u2502  %s\n\u2502\n" % phrase(2))
        f.write("\u2570" + "\u2500" * 30 + "\n\n")
        for _ in range(3):
            f.write(" * %s\n\n" % phrase(rng.randint(2, 4)))
        f.write("\n" * 8)
        f.write(" %s\n" % phrase(2) + "\u2500" * 30 + "\n> %s\n" % phrase(1))


def emacs_side_by_side(home):
    # Emacs scrolls the lines of a window on the right, which are next to
    # blank lines of the window on the left, by deleting and inserting lines
    # of the full width, and then redraws the left window in its old place.
    lines, columns = 30, 100
    write_sparse(os.path.join(home, "left.txt"))
    document = os.path.join(home, "right.txt")
    write_prose(document)
    s = Session(["emacs", "-nw", "-Q", "--eval",
                 '(progn (setq inhibit-startup-screen t) (menu-bar-mode -1) (find-file "left.txt")'
                 ' (split-window-right) (other-window 1) (find-file "right.txt"))'],
                home, lines, columns)
    s.pump(2.0)
    moved = area("document", 0, lines - 3, columns // 2, columns - 1)
    for _ in range(4):
        s.press(CTRL_U + b"1" + b"\x16", "C-u 1 C-v", [moved])
    s.press(CTRL_U + b"3" + b"\x16", "C-u 3 C-v", [moved])
    s.press(CTRL_U + b"1" + ESC + b"v", "C-u 1 M-v", [moved])
    s.press(CTRL_U + b"2" + ESC + b"v", "C-u 2 M-v", [moved])
    s.press(b"\x16", "C-v", [moved])
    s.press(ESC + b"v", "M-v", [moved])
    for _ in range(3):
        s.press(CTRL_U + b"1" + b"\x16", "C-u 1 C-v", [moved])
    s.press(b"\x18\x03", "quit", None)
    s.close()
    s.save("emacs-side-by-side", "emacs with two windows side by side, the left one mostly blank", document)


def write_log(path, commits=30):
    """Commit messages with headers which repeat, like the output of git log."""
    rng = random.Random(3)
    words = ["update", "branch", "detect", "scroll", "window", "line", "region", "smooth",
             "editor", "pager", "move", "text"]
    with open(path, "w") as f:
        for c in range(commits):
            f.write("commit %040x\nAuthor: A. Writer <writer@example.org>\nDate:   day %d\n\n" % (rng.getrandbits(160), c))
            f.write("    %s\n\n" % " ".join(rng.choice(words) for _ in range(4)).capitalize())
            for _ in range(rng.randint(1, 6)):
                f.write("    %s\n" % " ".join(rng.choice(words) for _ in range(rng.randint(5, 10))))
            f.write("\n")


def emacs_terminals_side_by_side(home):
    # less runs in terminal windows of Emacs side by side, showing the same
    # text. Emacs moves lines of the full width to wherever the same text is
    # needed, which is often in the scrolled window at another distance, and
    # redraws the rest.
    lines, columns = 46, 172
    document = os.path.join(home, "log.txt")
    write_log(document)
    s = Session(["emacs", "-nw", "-Q", "--eval",
                 '(progn (setq inhibit-startup-screen t) (menu-bar-mode -1) (ansi-term "/bin/bash" "left")'
                 ' (split-window-right) (other-window 1) (ansi-term "/bin/bash" "right"))'],
                home, lines, columns)
    s.pump(3.0)
    s.type("less log.txt")
    s.press(b"\r", "less in the right window", None, quiet=1.0)
    s.press(b"\x18o", "C-x o", None)
    s.type("less log.txt")
    s.press(b"\r", "less in the left window", None, quiet=1.0)
    s.press(b"G7k", "G7k in the left window", None, quiet=1.0)
    s.press(b"\x18o", "C-x o", None)
    moved = area("document", 0, lines - 4, columns // 2, columns - 1)
    for keys in [b"j"] * 6 + [b"k"] * 3 + [b"d", b"u"] + [b"j"] * 3 + [b"5j", b"4k"]:
        s.press(keys, keys.decode(), [moved])
    s.close()
    s.save("emacs-terminals-side-by-side", "less in Emacs terminal windows side by side", document)


def write_git_log(path, commits=60):
    """One-line commit messages by one author, so that the headers repeat
    every six lines, like the output of git log."""
    rng = random.Random(5)
    words = ["update", "branch", "detect", "scroll", "window", "line", "region", "smooth",
             "editor", "pager", "move", "text", "fix", "add", "frame", "shader"]
    days = ["Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"]
    with open(path, "w") as f:
        for c in range(commits):
            f.write("commit %040x\nAuthor: A. Writer <writer@example.org>\n" % rng.getrandbits(160))
            f.write("Date:   %s Dec %d %02d:%02d:%02d 2025 +0100\n\n" % (
                days[(commits - c) % 7], 1 + (commits - c) // 3,
                rng.randint(0, 23), rng.randint(0, 59), rng.randint(0, 59)))
            f.write("    %s.\n\n" % " ".join(rng.choice(words) for _ in range(rng.randint(3, 7))).capitalize())


def emacs_terminal_paging(home):
    # less pages through a log in an Emacs terminal window, next to a text
    # window. Paging forward replaces the whole page, but the repeated
    # headers of the log match at many distances. Emacs also shows the
    # terminal while less is still writing the page, so that the page
    # really scrolls in a few steps.
    lines, columns = 46, 172
    document = os.path.join(home, "log.txt")
    write_git_log(document)
    write_prose(os.path.join(home, "notes.txt"))
    s = Session(["emacs", "-nw", "-Q", "--eval",
                 '(progn (setq inhibit-startup-screen t) (menu-bar-mode -1) (ansi-term "/bin/bash" "left")'
                 ' (split-window-right) (other-window 1) (find-file "notes.txt") (other-window 1))'],
                home, lines, columns)
    s.pump(3.0)
    s.type("less log.txt")
    s.press(b"\r", "less in the left window", None, quiet=1.0)
    moved = area("document", 0, lines - 4, 0, columns // 2 - 2)
    for keys in [b" "] * 4 + [b"b"] * 2 + [b"j"] * 2 + [b"d", b"u"]:
        s.press(keys, "space" if keys == b" " else keys.decode(), [moved])
    s.close()
    s.save("emacs-terminal-paging", "less paging through a log in an Emacs terminal window", document)


# -- less --

def less_session(home):
    code = os.path.join(home, "code.c")
    write_code(code)
    s = Session(["less", "code.c"], home)
    s.pump(1.0)
    moved = area("document", 0, LINES - 2)
    s.press(b"j", "j", [moved])
    s.press(b"j", "j", [moved])
    s.press(b"k", "k", [moved])
    s.press(b"d", "d", [moved])
    s.press(b"u", "u", [moved])
    s.press(b" ", "space", [moved])
    s.press(b"b", "b", [moved])
    s.press(b"5j", "5j", [moved])
    s.press(b"G", "G", [moved])
    s.press(b"g", "g", [moved])
    s.press(b"q", "quit", None)
    s.close()
    s.save("less", "less paging through a file", code)


# -- shell --

def shell_session(home):
    s = Session(["bash", "--norc", "--noprofile"], home)
    s.pump(0.5)
    s.type("seq 100")
    s.press(b"\r", "run 'seq 100'", None)
    s.type("seq 5")
    s.press(b"\r", "run 'seq 5'", [area(6)])
    s.type("echo hi")
    s.press(b"\r", "run 'echo hi'", [area(2)])
    s.type("clear")
    s.press(b"\r", "run 'clear'", [])
    s.type("exit")
    s.press(b"\r", "exit", None)
    s.close()
    s.save("shell", "bash printing output at the bottom of the screen")


SCENARIOS = {
    "tmux-side-by-side": tmux_side_by_side,
    "tmux-stacked": tmux_stacked,
    "vim": vim_single,
    "vim-repetitive": vim_repetitive,
    "vim-vsplit": vim_vertical_split,
    "vim-relativenumber": vim_relative_number,
    "emacs-side-by-side": emacs_side_by_side,
    "emacs-terminals-side-by-side": emacs_terminals_side_by_side,
    "emacs-terminal-paging": emacs_terminal_paging,
    "less": less_session,
    "shell": shell_session,
}


def main():
    names = sys.argv[1:] or list(SCENARIOS)
    for name in names:
        with tempfile.TemporaryDirectory(prefix="smoothscroll-") as home:
            SCENARIOS[name](home)


if __name__ == "__main__":
    main()
