"""Reproduce open issues in disposable documents using the real editor."""

import os
import resource
import shutil
import unittest
from zipfile import ZipFile

from tests.support import (
    DOWN, END, HOME, LEFT, RIGHT, SELECT_RIGHT, SHIFT_DOWN, SHIFT_LEFT,
    SHIFT_RIGHT, ProjectTest, ctrl, executable,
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

    def test_03_failed_clipboard_write_keeps_selected_text(self):
        # ProjectTest removes DISPLAY unless we request a private X server.
        editor = self.edit("keep this\n")
        editor.press(SELECT_RIGHT, ctrl("c"))
        self.assertIn("Copy failed", editor.message)
        before = editor.raw[0], editor.cursor
        editor.press(ctrl("x"))
        self.assertIn("Copy failed", editor.message)
        self.assertEqual(editor.lines[0], "keep this")
        self.assertEqual((editor.raw[0], editor.cursor), before)
        self.assertNotIn("(modified)", editor.status)
        editor.quit()

    def test_03_cut_checks_clipboard_exit_status_before_deleting(self):
        # A clipboard program can read the entire selection and still fail.
        executable(self.cwd / "xsel", "cat > selection.txt\nexit 1")
        self.env["PATH"] = str(self.cwd) + os.pathsep + self.env["PATH"]
        editor = self.edit("first\nsecond\n")
        editor.press("X", HOME, SHIFT_DOWN, SELECT_RIGHT, ctrl("x"))
        self.assertEqual((self.cwd / "selection.txt").read_bytes(), b"Xfirst\nsecond")
        self.assertIn("Copy failed", editor.message)
        self.assertEqual(editor.lines[:2], ["Xfirst", "second"])
        self.assertIn("(modified)", editor.status)
        editor.quit(ctrl("p"))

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

    def test_04_bulk_paste_near_top_of_long_document(self):
        # Exceeds a typical pipe buffer. Shifting the 200,000 following
        # rows for each newline would also make this redraw very slow.
        editor = self.long_document(clipboard="line of TeX here\n" * 8192 + "last")
        editor.press(RIGHT, ctrl("v"))
        self.assertIn("8195/208196", editor.status)
        self.assertEqual(editor.lines[editor.cursor[0] - 1], "lastody")
        self.assertEqual(editor.cursor[1], 5)
        editor.press(DOWN)
        self.assertEqual(editor.lines[editor.cursor[0] - 1], "x")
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
        self.assertIn("Save", editor.message)
        self.assertIn("Ctrl-S", editor.message)
        self.assertIn("Ctrl-" + key.upper(), editor.message)
        self.assertFalse((self.cwd / "viewer.args").exists())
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

    def test_06_escape_cancels_figure_prompt(self):
        editor = self.edit("Draft\n")
        editor.press(ctrl("k"))
        self.assertIn("Name of figure", editor.message)
        editor.press("partial", "\x1b")
        self.assertIn("cancelled", editor.message)
        self.assertEqual(editor.lines[0], "Draft")
        self.assertEqual(editor.cursor, (1, 1))
        self.assertNotIn("(modified)", editor.status)
        self.assertFalse((self.cwd / "inkscape.args").exists())
        editor.quit()

    def test_07_invalid_name_never_queues_a_figure_or_blocks_saving(self):
        editor = self.edit(article("Draft\n% "))
        editor.press(DOWN, DOWN, DOWN, END, ctrl("k"), "plot\r")
        self.assertIn(".svg", editor.message)
        self.assertFalse((self.cwd / "inkscape.args").exists())
        self.assertEqual(editor.lines[3], "% ")
        self.assertNotIn("(modified)", editor.status)
        editor.press("\x1b", "corrected", ctrl("s"))
        self.assertEqual(self.saved_source(), article("Draft\n% corrected").encode())
        self.assertNotIn("(modified)", editor.status)
        editor.quit()

    def test_07_explains_invalid_names_before_starting_inkscape(self):
        editor = self.edit("Draft\n")
        for name, hint in [
                ("", "name"), (".svg", "name"), ("plot.pdf", ".svg"),
                ("sub/plot.svg", "path"), ("sub\\plot.svg", "path"),
                ("-plot.svg", "start"), ("bad;name.svg", "letters"),
                ("x" * 252 + ".svg", "255")]:
            with self.subTest(name=name):
                editor.press(ctrl("k"), name, "\r")
                self.assertIn(hint, editor.message.lower())
                self.assertFalse((self.cwd / "inkscape.args").exists())
                editor.press("\x1b")
                self.assertEqual(editor.lines[0], "Draft")
                self.assertNotIn("(modified)", editor.status)
        editor.quit()

    def test_07_correct_name_in_prompt_then_embed_svg(self):
        # A comment lets us check the archive without an Inkscape installation.
        editor = self.edit(article("Draft\n% "))
        editor.press(DOWN, DOWN, DOWN, END, ctrl("k"), "Plot 1_v-2\r")
        self.assertIn(".svg", editor.message)
        editor.press(".SvG\r")
        name = "Plot 1_v-2.svg"
        create, opened = (self.cwd / "inkscape.args").read_text().splitlines()
        self.assertIn("export-filename:" + name + ";export-do", create)
        self.assertEqual(opened, name)
        self.assertEqual(editor.lines[3], r"% \includesvg{Plot 1_v-2.svg}")
        editor.press(ctrl("s"))
        editor.quit()
        with ZipFile(self.cwd / "note.pdf") as archive:
            self.assertEqual(archive.read(name), b"<svg/>")
            self.assertEqual(archive.read("figurenames.dat"), (name + "\n").encode())

    def test_07_failed_export_never_inserts_or_queues_an_svg(self):
        executable(self.cwd / "inkscape", "exit 0")  # No file produced.
        self.env["PATH"] = str(self.cwd) + os.pathsep + self.env["PATH"]
        editor = self.edit(article("Draft"))
        editor.press(DOWN, DOWN, END, ctrl("k"), "plot.svg\r")
        self.assertIn("could not create", editor.message)
        self.assertEqual(editor.lines[2], "Draft")
        self.assertNotIn("(modified)", editor.status)
        editor.press(" revised", ctrl("s"))
        editor.quit()
        self.assertEqual(self.saved_source(), article("Draft revised").encode())

    @staticmethod
    def clipboard_block():
        # 100 distinct 71-byte lines trigger an incremental transfer in xsel.
        return "".join(f"% {i:03d} " + "x" * 64 + "\n" for i in range(100))

    def test_08_paste_entire_large_external_selection(self):
        block = self.clipboard_block()
        editor = self.edit(article("Body"), clipboard=block)
        editor.press(DOWN, DOWN, ctrl("v"), ctrl("s"))
        editor.quit(ctrl("p"))
        self.assertEqual(self.saved_source(), article(block + "Body").encode())

    def test_08_copy_and_paste_entire_large_selection_in_editor(self):
        block = self.clipboard_block()
        editor = self.edit(article(block + "Body"), clipboard=True)
        editor.press(DOWN, DOWN, *([SHIFT_DOWN] * block.count("\n")), ctrl("c"))
        self.assertIn("Copy successful", editor.message)
        editor.press(ctrl("d"), ctrl("v"), ctrl("s"))
        editor.quit(ctrl("p"))
        self.assertEqual(self.saved_source(), article(block + block + "Body").encode())

    def test_08_failed_or_invalid_paste_leaves_document_unchanged(self):
        self.env["PATH"] = str(self.cwd) + os.pathsep + self.env["PATH"]
        editor = self.edit("keep me\n")
        editor.press(RIGHT)
        for script, message in [
            ("printf partial; exit 1", "Paste failed"),
            (r"printf 'partial\377'", "not valid UTF-8"),
            (r"printf 'partial\000rest'", "Paste failed"),
            ("exit 0", "Nothing to paste"),
        ]:
            with self.subTest(script=script):
                executable(self.cwd / "xsel", script)
                editor.press(ctrl("v"))
                self.assertIn(message, editor.message)
                self.assertEqual(editor.lines[0], "keep me")
                self.assertEqual(editor.cursor, (1, 2))
                self.assertNotIn("(modified)", editor.status)
        editor.quit()

    def test_11_pasted_tab_does_not_trigger_autocomplete(self):
        expression = "\\frac\t{1}{2}"
        editor = self.edit(article("$$"), clipboard=expression)
        editor.press(DOWN, DOWN, RIGHT, ctrl("v"), ctrl("s"))
        editor.quit(ctrl("p"))
        # Tabs and spaces look identical on screen. Check the stored bytes.
        self.assertEqual(self.saved_source(), article("$" + expression + "$").encode())

    def test_11_pasting_tabs_clears_a_pending_completion(self):
        editor = self.edit(article("Draft % "), clipboard="\t\t")
        editor.press(DOWN, DOWN, END, r"\xr", ctrl("v"), "\t", "name", ctrl("s"))
        editor.quit(ctrl("p"))
        self.assertEqual(self.saved_source(), article("Draft % \\xr\t\t\tname").encode())

    def test_11_manual_tab_after_pasted_prefix_still_completes(self):
        editor = self.edit("\n", clipboard=r"\xr")
        editor.press(ctrl("v"))
        self.assertEqual(editor.lines[0], r"\xr")
        editor.press("\t", "f")
        self.assertEqual(editor.lines[0], r"\xrightarrow{f}")
        editor.quit(ctrl("p"))

    def test_11_copy_paste_preserves_the_original_tab_byte(self):
        editor = self.edit(article("A\tB\nC"), clipboard=True)
        editor.press(DOWN, DOWN, END, SHIFT_LEFT, SHIFT_LEFT, SHIFT_LEFT, ctrl("c"))
        editor.press(DOWN, END, ctrl("v"), ctrl("s"))
        editor.quit(ctrl("p"))
        self.assertEqual(self.saved_source(), article("A\tB\nCA\tB").encode())

    @known_bug
    def test_12_renaming_outer_environment_preserves_inner_pair(self):
        editor = self.edit("\\begin{figure}\n\\begin{center}\n\\end{center}\n\\end{figure}\n")
        editor.press(END, LEFT, "*")
        self.assertEqual(editor.lines[:4], [
            r"\begin{figure*}", r"\begin{center}", r"\end{center}", r"\end{figure*}",
        ])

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

    def test_15_save_reports_undefined_control_sequence(self):
        editor = self.edit(article(r"A \misspelledcommand here."))
        editor.press(ctrl("s"))
        error = "! Undefined control sequence."
        with ZipFile(self.cwd / "note.pdf") as archive:
            self.assertIn(error.encode(), archive.read("main.log"))
        self.assertIn(error, editor.message)
