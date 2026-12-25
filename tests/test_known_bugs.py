"""Reproduce open issues in disposable documents using the real editor."""

import os
import resource
import shutil
import unittest
from zipfile import ZipFile

from tests.support import (
    DOWN, END, HOME, LEFT, RIGHT, SELECT_LEFT, SELECT_RIGHT, SHIFT_DOWN,
    SHIFT_RIGHT, ProjectTest, ctrl,
)
from tests.test_documents import article


def known_bug(test):
    """Remove this marker from a test when its bug is fixed."""
    if os.environ.get("TEX_EDIT_STRICT") == "1":
        return test
    return unittest.expectedFailure(test)


class KnownBugTests(ProjectTest):
    required_tools = ("pdflatex", "zip", "xvfb-run", "Xvfb", "xauth", "xsel")

    def saved_source(self, name="note.pdf"):
        with ZipFile(self.cwd / name) as archive:
            return archive.read("main.tex")

    def test_01_save_preserves_source_when_filename_has_spaces(self):
        name = "My Notes.pdf"
        shutil.copyfile(self.template, self.cwd / name)
        original = self.saved_source(name)
        editor = self.open_editor(name)
        first_line = editor.lines[0]
        editor.press(ctrl("s"))
        # A PDF viewer can still show the old pages after main.tex is lost.
        self.assertEqual(self.saved_source(name), original)
        self.assertEqual(first_line, original.decode().splitlines()[0])
        # A failed save could also leave the original archive intact.
        editor.press("% revised\r", ctrl("s"))
        self.assertEqual(self.saved_source(name), b"% revised\n" + original)

    @known_bug
    def test_03_failed_clipboard_write_keeps_selected_text(self):
        # ProjectTest removes DISPLAY unless we request a private X server.
        editor = self.edit("keep this\n")
        editor.press(SELECT_RIGHT, ctrl("c"))
        self.assertIn("Copy failed", editor.message)
        editor.press(ctrl("x"))
        self.assertEqual(editor.lines[0], "keep this")
        self.assertNotIn("(modified)", editor.status)

    def long_document(self, clipboard=False):
        # Short lines keep the fixture small while exercising the
        # same number of following rows as the original large document.
        source = article("Body" + "\nx" * 200_000)
        editor = self.edit(source, clipboard=clipboard)
        editor.press(DOWN, DOWN)
        self.assertIn("3/200004", editor.status)
        self.assertEqual(editor.lines[2], "Body")
        return editor

    def test_04_typing_near_top_of_long_document(self):
        editor = self.long_document()
        editor.press("X")
        self.assertEqual(editor.lines[2], "XBody")
        editor.quit(ctrl("p"))

    def test_04_short_paste_near_top_of_long_document(self):
        editor = self.long_document(clipboard="A short line.")
        editor.press(ctrl("v"))
        self.assertEqual(editor.lines[2], "A short line.Body")
        editor.quit(ctrl("p"))

    def test_04_math_delimiter_can_change_every_following_line(self):
        editor = self.long_document()
        # A generous runner stack can hide recursion. Limit only the editor
        # child in this test, leaving the test runner and shell unchanged.
        if hasattr(resource, "prlimit"):
            pid = editor.process.pid
            soft, hard = resource.prlimit(pid, resource.RLIMIT_STACK)
            limit = 8 * 1024 * 1024
            if soft == resource.RLIM_INFINITY or soft > limit:
                resource.prlimit(pid, resource.RLIMIT_STACK, (limit, hard))

        # Unlike a plain letter, an unmatched dollar changes math mode to EOF.
        editor.press("$")
        self.assertIn("\x1b[32mx", editor.raw[3])
        editor.press(ctrl("h"))
        self.assertNotIn("\x1b[32m", editor.raw[3])
        editor.quit(ctrl("p"))

    def check_unnamed_shortcut(self, key):
        editor = self.open_editor()
        editor.press("% draft")
        before = editor.lines[0]
        editor.press(ctrl(key))
        if "Save as" in editor.message:
            editor.press("\x1b")
        self.assertEqual(editor.lines[0], before)
        self.assertIn("(modified)", editor.status)
        editor.quit(ctrl("p"))

    # Each shortcut needs its own process so one crash cannot mask another.
    def test_05_view_pdf_before_first_save(self):
        self.check_unnamed_shortcut("o")

    def test_05_view_log_before_first_save(self):
        self.check_unnamed_shortcut("l")

    def test_05_compile_before_first_save(self):
        self.check_unnamed_shortcut("e")

    @known_bug
    def test_06_escape_cancels_figure_prompt(self):
        editor = self.edit("Draft\n")
        editor.press(ctrl("k"))
        self.assertIn("Name of figure", editor.message)
        editor.press("\x1b")
        self.assertEqual(editor.lines[0], "Draft")
        self.assertNotIn("(modified)", editor.status)
        self.assertFalse((self.cwd / "inkscape.args").exists())
        editor.quit()

    @known_bug
    def test_07_removing_invalid_figure_allows_later_save(self):
        # Put the reference in a comment so TeX needs no SVG package.
        editor = self.edit(article("Draft\n% "))
        editor.press(DOWN, DOWN, DOWN, END, ctrl("k"), "plot\r")
        (self.cwd / "plot.svg").write_bytes(b"<svg/>")
        # Accept a fix that rejects the extensionless name up front too.
        if "Name of figure" in editor.message:
            editor.press("\x1b")
        elif r"\includesvg" in editor.lines[3]:
            editor.press(ctrl("s"), SELECT_LEFT, ctrl("h"))
        self.assertEqual(editor.lines[3], "% ")
        editor.press("corrected", ctrl("s"))
        self.assertEqual(self.saved_source(), article("Draft\n% corrected").encode())
        self.assertNotIn("(modified)", editor.status)

    @staticmethod
    def clipboard_block():
        # 100 distinct 71-byte lines trigger an incremental transfer in xsel.
        return "".join(f"% {i:03d} " + "x" * 64 + "\n" for i in range(100))

    @known_bug
    def test_08_paste_entire_large_external_selection(self):
        block = self.clipboard_block()
        editor = self.edit(article("Body"), clipboard=block)
        editor.press(DOWN, DOWN, ctrl("v"), ctrl("s"))
        editor.quit(ctrl("p"))
        self.assertEqual(self.saved_source(), article(block + "Body").encode())

    @known_bug
    def test_08_copy_and_paste_entire_large_selection_in_editor(self):
        block = self.clipboard_block()
        editor = self.edit(article(block + "Body"), clipboard=True)
        editor.press(DOWN, DOWN, *([SHIFT_DOWN] * block.count("\n")), ctrl("c"))
        self.assertIn("Copy successful", editor.message)
        editor.press(ctrl("d"), ctrl("v"), ctrl("s"))
        editor.quit(ctrl("p"))
        self.assertEqual(self.saved_source(), article(block + block + "Body").encode())

    @known_bug
    def test_11_pasted_tab_does_not_trigger_autocomplete(self):
        expression = "\\frac\t{1}{2}"
        editor = self.edit(article("$$"), clipboard=expression)
        editor.press(DOWN, DOWN, RIGHT, ctrl("v"), ctrl("s"))
        editor.quit(ctrl("p"))
        # Tabs and spaces look identical on screen. Check the stored bytes.
        self.assertEqual(self.saved_source(), article("$" + expression + "$").encode())

    @known_bug
    def test_12_renaming_outer_environment_preserves_inner_pair(self):
        editor = self.edit("\\begin{figure}\n\\begin{center}\n\\end{center}\n\\end{figure}\n")
        editor.press(END, LEFT, "*")
        self.assertEqual(editor.lines[:4], [
            r"\begin{figure*}", r"\begin{center}", r"\end{center}", r"\end{figure*}",
        ])

    @known_bug
    def test_13_backspace_after_enter_removes_only_the_new_line_break(self):
        editor = self.edit("abc\ndef\n")
        editor.press(RIGHT, SHIFT_RIGHT, SHIFT_RIGHT, "\r")
        self.assertEqual(editor.lines[:3], ["abc", "", "def"])
        after_enter = editor.raw[0]
        editor.press(ctrl("h"))
        self.assertEqual(editor.lines[:2], ["abc", "def"])
        self.assertNotIn("\x1b[7m", after_enter)

    @known_bug
    def test_14_home_cancels_completion_at_previous_position(self):
        editor = self.edit("\n")
        editor.press(r"\xr", HOME, "\t")
        self.assertEqual(editor.lines[0], r" \xr")
        self.assertEqual(editor.cursor, (1, 2))

    @known_bug
    def test_14_enter_cancels_completion_on_previous_line(self):
        editor = self.edit("\n")
        editor.press(r"\xr", "\r", "\t")
        self.assertEqual(editor.lines[:2], [r"\xr", " "])
        self.assertEqual(editor.cursor, (2, 2))

    @known_bug
    def test_15_save_reports_undefined_control_sequence(self):
        editor = self.edit(article(r"A \misspelledcommand here."))
        editor.press(ctrl("s"))
        error = "! Undefined control sequence."
        with ZipFile(self.cwd / "note.pdf") as archive:
            self.assertIn(error.encode(), archive.read("main.log"))
        self.assertIn(error, editor.message)
