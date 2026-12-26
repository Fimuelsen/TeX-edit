"""Exercise the shortcut registry through a PTY, including actual saves and X11."""

from zipfile import ZipFile, is_zipfile

from tests.support import (
    CTRL_DOWN, DELETE, DOWN, END, HOME, LEFT, PAGE_DOWN, RIGHT, SELECT_RIGHT,
    SHIFT_DOWN, SHIFT_LEFT, SHIFT_RIGHT, SHIFT_UP, UP, ProjectTest, ctrl,
)
from tests.test_documents import article

PREFIX, UNDO, REDO = ctrl("t"), ctrl("z"), ctrl("y")
ESC = "\x1b"
F1, F3, PREV, BACKTAB = b"\x1bOP", b"\x1bOR", b"\x1b[1;2R", b"\x1b[Z"


class ShortcutTests(ProjectTest):
    required_tools = ("pdflatex", "pdftotext", "zip", "xvfb-run", "Xvfb", "xauth", "xsel")

    def test_ctrl_q_confirms_and_prefix_force_quit_discards(self):
        e = self.edit("old\n")
        original = (self.cwd / "note.pdf").read_bytes()
        e.press(END, " new", ctrl("p"))
        self.assertIn("Reserved", e.message)
        for key in ["n", ESC, "\r"]:
            e.press(ctrl("q"))
            self.assertIn("unsaved changes", e.message)
            e.press(key)
            self.assertEqual(e.lines[0], "old new")
        e.quit(PREFIX + "Q")
        self.assertEqual((self.cwd / "note.pdf").read_bytes(), original)

    def test_prefix_help_reservations_and_unknown_input_are_nonediting(self):
        e = self.edit("abc\n")
        e.press(F1)
        self.assertIn("Ctrl+Q", "".join(e.lines))
        e.press(PAGE_DOWN, END)
        self.assertIn("Spelling language", "".join(e.lines))
        e.press(ESC, PREFIX, ESC, PREFIX, "?", ESC)
        for key in [b"\x1b[18~", b"\x1b[18;2~", b"\x1b[19~", b"\x1b[1;6H",
                    PREFIX + "g", PREFIX + "w", ctrl("n"), ctrl("w")]:
            e.press(key)
            self.assertIn("Reserved", e.message)
        e.press(b"\x1b[123;8~", PREFIX, "!")
        self.assertEqual(e.lines[0], "abc")
        self.assertNotIn("(modified)", e.status)
        e.quit()

    def test_word_grouping_extended_redo_and_branching(self):
        e = self.edit("\n")
        e.press("smørrebrød", UNDO)
        self.assertEqual(e.lines[0], "")
        self.assertNotIn("(modified)", e.status)
        for redo in [REDO, b"\x1b[122;6u", b"\x1b[27;6;90~"]:
            e.press(redo)
            self.assertEqual(e.lines[0], "smørrebrød")
            e.press(UNDO)
        e.press("new", REDO)
        self.assertEqual(e.lines[0], "new")
        self.assertIn("Nothing to redo", e.message)
        e.press(LEFT, "x", UNDO)
        self.assertEqual(e.cursor, (1, 3))

    def test_save_checkpoint_and_redo_across_save(self):
        e = self.edit(article("a"))
        e.press(DOWN, DOWN, END, "bc", ctrl("s"), "d", UNDO)
        self.assertEqual(e.lines[2], "abc")
        self.assertNotIn("(modified)", e.status)
        e.press(UNDO)
        self.assertIn("(modified)", e.status)
        e.press(REDO)
        self.assertNotIn("(modified)", e.status)
        e.press(UNDO, "other")
        self.assertIn("(modified)", e.status)
        e.press(REDO)
        self.assertIn("Nothing to redo", e.message)

    def test_mirrored_typing_and_completion_are_each_single_edits(self):
        e = self.edit("\n")
        e.press(r"\be", "\t", "equation", UNDO)
        self.assertEqual(e.lines[:3], [r"\begin{}", " ", r"\end{}"])
        e.press(UNDO)
        self.assertEqual(e.lines[:2], [r"\be", "~"])
        e.press(REDO, REDO)
        self.assertEqual(e.lines[2], r"\end{equation}")
        e.press("*", UNDO)
        self.assertEqual(e.lines[0], r"\begin{equation}")
        self.assertEqual(e.lines[2], r"\end{equation}")

    def test_multiline_cut_restores_backwards_selection_and_cursor(self):
        e = self.edit("one\ntwo\nthree\n", clipboard=True)
        e.press(DOWN, DOWN, SHIFT_UP, SHIFT_UP, ctrl("x"))
        self.assertEqual(e.lines[0], "three")
        e.press(UNDO)
        self.assertEqual(e.lines[:3], ["one", "two", "three"])
        self.assertEqual(e.cursor, (1, 1))
        self.assertIn("\x1b[7m", e.raw[1])
        e.press(REDO)
        self.assertEqual(e.lines[0], "three")

    def test_bulk_paste_undo_redo_and_virtual_eof(self):
        e = self.edit("body\n" + "x\n"*200_000, clipboard="new\n"*4000)
        e.press(ctrl("v"), UNDO)
        self.assertEqual(e.lines[0], "body")
        self.assertIn("1/200001", e.status)
        e.press(REDO)
        self.assertIn("4001/204001", e.status)
        e.press(UNDO)
        e.quit()
        e = self.edit("")
        e.press("hello", "\r", UNDO, UNDO)
        self.assertIn("0 lines", e.status)
        e.press(REDO, REDO)
        self.assertEqual(e.lines[:3], ["hello", "", "~"])

    def test_split_join_and_swap_undo(self):
        e = self.edit("abcd\ndef\n")
        e.press(RIGHT, RIGHT, "\r", CTRL_DOWN)
        self.assertEqual(e.lines[:3], ["ab", "def", "cd"])
        e.press(UNDO, UNDO)
        self.assertEqual(e.lines[:2], ["abcd", "def"])
        e.press(END, DELETE, UNDO)
        self.assertEqual(e.lines[:2], ["abcd", "def"])
        e.press(REDO)
        self.assertEqual(e.lines[0], "abcddef")

    def test_select_all_toggle_and_restore(self):
        e = self.edit("first\nsecond\n")
        e.press(ctrl("a"), DELETE)
        self.assertIn("0 lines", e.status)
        e.press(UNDO)
        self.assertIn("\x1b[7m", e.raw[0])
        e.press(ESC)
        self.assertNotIn("\x1b[7m", e.raw[0])
        self.assertNotIn("(modified)", e.status)

    def test_indentation_comment_layers_and_exclusive_last_line(self):
        e = self.edit("  one\n\t% two\nlast\n")
        e.press(SHIFT_DOWN, SHIFT_DOWN, PREFIX, "c")
        self.assertEqual(e.lines[:3], ["  % one", " % % two", "last"])
        e.press("\t")
        self.assertEqual(e.lines[:3], ["   % one", "  % % two", "last"])
        e.press(BACKTAB, PREFIX, "u")
        self.assertEqual(e.lines[:3], ["  one", " % two", "last"])
        e.press(UNDO)
        self.assertIn("\x1b[7m", e.raw[1])
        e.press("\x1f", b"\x1b[47;5u")
        self.assertEqual(e.lines[:2], ["  % one", " % % two"])
        e.press(ESC, PREFIX, "c")
        self.assertEqual(e.lines[2], "% last")

    def test_incremental_find_cancel_f3_and_goto(self):
        e = self.edit("æ foo\nbar\nfoo foo\n")
        e.press(RIGHT, ctrl("f"), "foo")
        self.assertIn("1/3", e.message)
        self.assertIn("\x1b[4m", e.raw[2])
        e.press(DOWN)
        self.assertEqual(e.cursor, (3, 1))
        e.press(UP, ESC)
        self.assertEqual(e.cursor, (1, 2))
        e.press(ctrl("f"), "foox", UNDO, "\r", F3, F3)
        self.assertEqual(e.cursor, (3, 5))
        e.press(b"\x1b[13~")
        self.assertEqual(e.cursor, (1, 3))
        e.press(PREV)
        self.assertEqual(e.cursor, (3, 5))
        e.press(ctrl("g"), "9\r")
        self.assertIn("existing", e.message)
        e.press(ctrl("h"), "2\r")
        self.assertEqual(e.cursor, (2, 1))
        e.quit()

    def test_replace_all_literal_and_undo(self):
        e = self.edit("\\foo \\foo\n\\foo!\n")
        e.press(ctrl("r"), r"\foo", "\r", r"\longer", "\r", "a")
        self.assertEqual(e.lines[:2], [r"\longer \longer", r"\longer!"])
        e.press(UNDO)
        self.assertEqual(e.lines[:2], [r"\foo \foo", r"\foo!"])
        self.assertNotIn("(modified)", e.status)
        e.press(REDO)
        self.assertEqual(e.lines[1], r"\longer!")

    def test_replace_interactive_skip_wrap_empty_and_escape(self):
        e = self.edit("xx xx xx\n")
        e.press(RIGHT, RIGHT, ctrl("f"), "xx", ctrl("r"), "\r", "ééé\r", "y")
        self.assertEqual(e.lines[0], "xx ééé xx")
        e.press("n", "a")
        self.assertEqual(e.lines[0], "ééé ééé xx")
        e.press(UNDO, ctrl("r"), "xx\r\r", "a")
        self.assertEqual(e.lines[0], "  ")
        e.press(UNDO, ctrl("r"), "xx\rZ\r", ESC)
        self.assertEqual(e.lines[0], "xx xx xx")
        self.assertEqual(e.cursor, (1, 3))
        self.assertNotIn("(modified)", e.status)
        e.press(ctrl("r"), "xx\rZ\r", "y", ESC)
        self.assertEqual(e.lines[0], "xx Z xx")
        e.press(UNDO)
        self.assertEqual(e.lines[0], "xx xx xx")

    def test_replace_all_unicode_and_grapheme_boundaries(self):
        e = self.edit("e\u0301 é e\n" + "é" * 50_000 + "\n")
        e.press(ctrl("r"), "e\rx\ra")
        self.assertEqual(e.lines[0], "e\u0301 é x")
        e.press(UNDO, ctrl("r"), "é\rA", UNDO, REDO, "\ra")
        self.assertIn("Replaced 50001.", e.message)
        e.press(HOME, UP)
        self.assertEqual(e.lines[0], "e\u0301 A e")
        self.assertTrue(e.lines[1].startswith("AAAA"))
        e.press(UNDO)
        self.assertTrue(e.lines[1].startswith("éééé"))
        e.quit()

    def test_wrappers_math_toggles_and_placeholders(self):
        cases = [(ctrl("b"), "textbf"), (ctrl("u"), "underline"), (PREFIX+"i", "textit"),
                 (PREFIX+"l", "label"), (PREFIX+"f", "ref"), (PREFIX+"a", "cite")]
        e = self.edit("word\n")
        for key, name in cases:
            e.press(SELECT_RIGHT, key)
            self.assertEqual(e.lines[0], "\\" + name + "{word}")
            e.press(UNDO, ESC, HOME, key, "x")
            self.assertEqual(e.lines[0], "\\" + name + "{x}word")
            e.press(UNDO, UNDO)
        e.press(SELECT_RIGHT, PREFIX, "m")
        self.assertEqual(e.lines[0], r"\(word\)")
        e.press(PREFIX, "m", PREFIX, "d")
        self.assertEqual(e.lines[0], r"\[word\]")
        e.press(PREFIX, "d")
        self.assertEqual(e.lines[0], "word")

    def test_surround_jump_and_rename_nested(self):
        e = self.edit("a\nb\nlast\n")
        e.press(SHIFT_DOWN, SHIFT_DOWN, PREFIX, "b", "align*\r")
        self.assertEqual(e.lines[:5], [r"\begin{align*}", "    a", "    b", r"\end{align*}", "last"])
        e.press(UNDO)
        self.assertEqual(e.lines[:3], ["a", "b", "last"])
        e.press(REDO, PREFIX, "j")
        self.assertEqual(e.cursor, (4, 1))
        e.press(PREFIX, "j")
        self.assertEqual(e.cursor, (1, 1))
        e.press(PREFIX, "r", "equation\r")
        self.assertEqual(e.lines[3], r"\end{equation}")
        self.assertIn("\x1b[32m", e.raw[1])
        e.press(UNDO)
        self.assertEqual(e.lines[0], r"\begin{align*}")

    def test_math_toggle_inside_multiline_pair_skips_commented_closer(self):
        e = self.edit("\\[a % \\]\nb\\]\n")
        e.press(DOWN, RIGHT, PREFIX, "d")
        self.assertEqual(e.lines[:2], ["a % \\]", "b"])
        self.assertEqual(e.cursor, (2, 2))
        e.press(UNDO)
        self.assertEqual(e.lines[:2], ["\\[a % \\]", "b\\]"])
        e.press(END, PREFIX, "m", "x", PREFIX, "m")
        self.assertEqual(e.lines[1], "b\\]x")

    def test_figure_history_controls_pending_imports(self):
        e = self.edit(article("body"))
        e.press(DOWN, DOWN, END, "% ", ctrl("k"), "plot.svg\r", UNDO, ctrl("s"))
        self.assertEqual(e.lines[2], "body% ")
        with ZipFile(self.cwd / "note.pdf") as archive:
            self.assertNotIn("plot.svg", archive.namelist())
        e.press(REDO, ctrl("s"))
        with ZipFile(self.cwd / "note.pdf") as archive:
            self.assertIn("plot.svg", archive.namelist())
        e.press(UNDO, ctrl("s"))
        with ZipFile(self.cwd / "note.pdf") as archive:
            self.assertIn("plot.svg", archive.namelist())
            self.assertNotIn(b"includesvg", archive.read("main.tex"))
        e.quit()

    def test_save_as_cancel_and_failure_keep_original_path_and_history(self):
        existing = self.cwd / "other.pdf"
        existing.write_bytes(b"untouched")
        e = self.edit(article("body"))
        e.press(DOWN, DOWN, END, "x", PREFIX, "s", "other.pdf\rn")
        self.assertEqual(existing.read_bytes(), b"untouched")
        e.press(PREFIX, "s", "missing/other.pdf\r")
        self.assertIn("note.pdf", e.status)
        self.assertIn("(modified)", e.status)
        e.press(UNDO)
        self.assertNotIn("(modified)", e.status)
        e.press(REDO, ctrl("s"))
        with ZipFile(self.cwd / "note.pdf") as archive:
            self.assertEqual(archive.read("main.tex"), article("bodyx").encode())
        e.quit()

    def test_same_line_environment_rename_and_malformed_input(self):
        e = self.edit("\\begin{a}\\begin{b}x\\end{b}\\end{a}\n")
        e.press(PREFIX, "r", "outer\r")
        self.assertEqual(e.lines[0], r"\begin{outer}\begin{b}x\end{b}\end{outer}")
        e.press(UNDO, PREFIX, "j")
        self.assertEqual(e.cursor[1], len(r"\begin{a}\begin{b}x\end{b}") + 1)
        e.press(HOME, DELETE, PREFIX, "j")
        self.assertIn("No matching", e.message)

    def test_save_as_preserves_embedded_figures_and_exports_saved_version(self):
        src = self.cwd / "note.pdf"
        e = self.edit(article("saved"))
        e.quit()
        with ZipFile(src, "a") as archive:
            archive.writestr("plot.svg", "<svg/>")
        original = src.read_bytes()
        e = self.open_editor("note.pdf")
        e.press(DOWN, DOWN, END, " copy", PREFIX, "s", "New copy.pdf\r")
        self.assertIn("New copy.pdf", e.status)
        self.assertEqual(src.read_bytes(), original)
        with ZipFile(self.cwd / "New copy.pdf") as archive:
            self.assertEqual(archive.read("plot.svg"), b"<svg/>")
            self.assertEqual(archive.read("main.tex"), article("saved copy").encode())
        e.press(" unsaved", PREFIX, "e")
        exported = "New copy(PDF-only).pdf"
        self.assertFalse(is_zipfile(self.cwd / exported))
        text = self.command("pdftotext", exported, "-")
        self.assertIn("saved copy", text)
        self.assertNotIn("unsaved", text)
        self.assertIn("(modified)", e.status)
        e.press(PREFIX, "e")
        self.assertIn("Overwrite", e.message)
        e.press("n")
        with ZipFile(self.cwd / "other.pdf", "w") as archive:
            archive.writestr("unrelated.svg", "<svg/>")
        e.press(PREFIX, "s", "other.pdf\ry")
        self.assertIn("other.pdf", e.status)
        with ZipFile(self.cwd / "other.pdf") as archive:
            self.assertEqual(archive.read("plot.svg"), b"<svg/>")
            self.assertNotIn("unrelated.svg", archive.namelist())
            self.assertEqual(archive.read("main.tex"), article("saved copy unsaved").encode())
        self.assertEqual(src.read_bytes(), original)
        e.quit()
