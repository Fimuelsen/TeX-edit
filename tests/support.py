"""Build the real editor and run each test in a disposable project directory."""

import errno
import fcntl
import os
from pathlib import Path
import pty
import re
import select
import shutil
import signal
import struct
import subprocess
import tempfile
import termios
import time
import unittest
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parents[1]


def stage(source, destination):
    # The editor and the shell tools hard-code both paths. Keep them short
    # (fixed-size command buffers) and relative to each child's private cwd.
    text = source.read_text()
    text = text.replace("/usr/local/src/TeX-edit", "install")
    text = text.replace("/tmp/TeX-edit", "work")
    destination.write_text(text)


def executable(path, body):
    path.write_text("#!/bin/bash\n" + body + "\n")
    path.chmod(0o700)


class ProjectTest(unittest.TestCase):
    required_tools = ()

    @classmethod
    def setUpClass(cls):
        missing = [name for name in ("make", "unzip", *cls.required_tools)
                   if not shutil.which(name)]
        if missing:
            raise RuntimeError(f"Missing test tools: {', '.join(missing)}. See README.md.")

        build = tempfile.TemporaryDirectory()
        cls.addClassCleanup(build.cleanup)
        cls.bin = Path(build.name).resolve()
        for name in ("Makefile", "utf8.h", "tex_tokens.h", "tex_commands.h",
                     "tex_environments.h", "autocomplete.h", "shortcuts.h",
                     "history.h", "editing.h", "search.h"):
            shutil.copyfile(ROOT / name, cls.bin / name)
        stage(ROOT / "TeX-editor.cpp", cls.bin / "TeX-editor.cpp")
        subprocess.run(["make", "-s", "TeX-edit"], cwd=cls.bin, check=True)

        for name in ("TeX-edit-make", "TeX-edit-compile", "TeX-edit-extractPDF"):
            stage(ROOT / "tools" / name, cls.bin / name)
            (cls.bin / name).chmod(0o700)

        # Keep GUI requests observable without opening windows.
        executable(cls.bin / "xdg-open", 'printf "%s\\n" "$@" >> viewer.args')
        # Stand in for a successful SVG export as well as recording both calls.
        executable(cls.bin / "inkscape", r'''
printf "%s\n" "$@" >> inkscape.args
if [[ $1 == --actions=* ]]; then
    name=${1#*;export-filename:}
    printf '<svg/>' > "${name%;export-do}"
fi''')
        # An erroneous document must never leave pdfTeX waiting for input.
        executable(cls.bin / "pdflatex", '''
if [[ $1 == --shell-escape ]]; then shift; fi
exec "$REAL_PDFLATEX" -no-shell-escape -interaction=nonstopmode "$@" </dev/null''')

    def setUp(self):
        project = tempfile.TemporaryDirectory()
        self.addCleanup(project.cleanup)
        self.cwd = Path(project.name).resolve()
        install = self.cwd / "install"
        install.mkdir()
        (install / "polyglot").symlink_to(ROOT / "polyglot", target_is_directory=True)
        self.template = install / "template.pdf"
        shutil.copyfile(ROOT / "tools/template.pdf", self.template)
        self.env = dict(
            os.environ, HOME=str(self.cwd), XDG_CACHE_HOME=str(self.cwd),
            XDG_CONFIG_HOME=str(self.cwd / ".config"),
            TMPDIR=str(self.cwd), PYTHONDONTWRITEBYTECODE="1",
            REAL_PDFLATEX=shutil.which("pdflatex") or "",
            PATH=str(self.bin) + os.pathsep + os.environ["PATH"],
        )
        self.env.pop("DISPLAY", None)
        self.env.pop("XAUTHORITY", None)

    def command(self, *args, stdin="", allowed=(0,)):
        result = subprocess.run(args, cwd=self.cwd, env=self.env, input=stdin,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, timeout=30)
        self.assertIn(result.returncode, allowed, (args, result.stdout[-2000:]))
        return result.stdout

    def open_editor(self, *args, clipboard=False):
        cmd = [str(self.bin / "TeX-edit"), *args]
        if isinstance(clipboard, str):
            # Seed X11 from a separate process, preserving the exact line endings.
            (self.cwd / "clipboard.txt").write_bytes(clipboard.encode())
            cmd = ["sh", "-c", 'xsel --clipboard --input < clipboard.txt && exec "$@"',
                   "sh", *cmd]
            clipboard = True
        if clipboard:
            cmd = ["xvfb-run", "-a", *cmd]
        editor = Editor(cmd, self.cwd, self.env)
        self.addCleanup(editor.close)
        editor.refresh()
        return editor

    def edit(self, source, log="", clipboard=False):
        # For editing alone, only the ZIP view of a document is needed.
        with ZipFile(self.cwd / "note.pdf", "w") as archive:
            archive.writestr("main.tex", source)
            archive.writestr("main.log", log)
            archive.writestr("figurenames.dat", "")
        return self.open_editor("note.pdf", clipboard=clipboard)


class Editor:
    """One real raw-mode terminal. Synchronize on completed redraws, never sleeps."""

    def __init__(self, cmd, cwd, env):
        self.master, slave = pty.openpty()
        try:
            fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 12, 96, 0, 0))
            self.original_mode = termios.tcgetattr(slave)
            self.process = subprocess.Popen(
                cmd, cwd=cwd, env=env, stdin=slave, stdout=slave, stderr=slave,
                start_new_session=True)
        except OSError:
            os.close(self.master)
            raise
        finally:
            os.close(slave)

    def refresh(self):
        output = bytearray()
        deadline = time.monotonic() + 15
        while not output.endswith(b"\x1b[?25h"):  # cursor visible again
            left = deadline - time.monotonic()
            if left <= 0 or not select.select([self.master], [], [], left)[0]:
                raise AssertionError(f"Timed out waiting for redraw: {output[-400:]!r}")
            try:
                chunk = os.read(self.master, 65536)
            except OSError as exc:
                if exc.errno != errno.EIO:
                    raise
                chunk = b""
            if not chunk:
                status = self.process.wait(timeout=5)
                raise AssertionError(
                    f"Editor exited before redraw (status {status}): {output[-400:]!r}")
            output.extend(chunk)

        screen = output.decode().rsplit("\x1b[H", 1)[-1]
        self.raw = screen.split("\r\n")
        self.lines = [re.sub(r"\x1b\[[\d;?]*[a-zA-Z]", "", row) for row in self.raw]
        self.status, self.message = self.lines[-2:]
        position = re.search(r"\x1b\[(\d+);(\d+)H\x1b\[\?25h$", screen)
        if not position:
            raise AssertionError(f"Missing terminal cursor position: {screen[-200:]!r}")
        self.cursor = tuple(map(int, position.groups()))  # one-based (row, column)

    def press(self, *keys):
        # A bytes value represents one escape sequence, a string is typed text.
        for key in keys:
            strokes = [key] if isinstance(key, bytes) else (c.encode() for c in key)
            for stroke in strokes:
                os.write(self.master, stroke)
                self.refresh()

    def resize(self, rows, columns):
        size = struct.pack("HHHH", rows, columns, 0, 0)
        fcntl.ioctl(self.master, termios.TIOCSWINSZ, size)
        # A detached PTY has no foreground process group to notify.
        self.process.send_signal(signal.SIGWINCH)
        self.refresh()

    def quit(self, key="\x11"):  # Ctrl-Q
        os.write(self.master, key.encode())
        if self.process.wait(timeout=5) != 0:
            raise AssertionError(f"Editor exited with status {self.process.returncode}")
        if termios.tcgetattr(self.master) != self.original_mode:
            raise AssertionError("Terminal mode was not restored on exit")

    def close(self):
        try:
            if self.process.poll() is None:
                os.killpg(self.process.pid, signal.SIGKILL)
                self.process.wait(timeout=5)
        finally:
            os.close(self.master)


def ctrl(letter):
    return chr(ord(letter.upper()) & 0x1f)


def arrows(modifier=b""):
    return [b"\x1b[" + modifier + bytes([c]) for c in b"ABCD"]


UP, DOWN, RIGHT, LEFT = arrows()
SHIFT_UP, SHIFT_DOWN, SHIFT_RIGHT, SHIFT_LEFT = arrows(b"1;2")
CTRL_UP, CTRL_DOWN, CTRL_RIGHT, CTRL_LEFT = arrows(b"1;5")
SELECT_RIGHT, SELECT_LEFT = b"\x1b[1;6C", b"\x1b[1;6D"
HOME, END, DELETE = b"\x1b[H", b"\x1b[F", b"\x1b[3~"
PAGE_UP, PAGE_DOWN = b"\x1b[5~", b"\x1b[6~"
