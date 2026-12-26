"""UTF-8 regression tests through the terminal, X11 and the PDF/ZIP archive."""

import os
import select
from zipfile import ZipFile

from tests.support import (
    CTRL_LEFT, CTRL_RIGHT, DELETE, DOWN, END, HOME, LEFT, RIGHT,
    SELECT_LEFT, SELECT_RIGHT, SHIFT_DOWN, SHIFT_LEFT, SHIFT_RIGHT, UP,
    ProjectTest, ctrl,
)
from tests.test_documents import article


class Utf8Tests(ProjectTest):
    required_tools = ("pdflatex", "zip", "xvfb-run", "Xvfb", "xauth", "xsel")

    def test_fragmented_keyboard_input_waits_for_a_complete_character(self):
        editor = self.edit("\n")
        # A partial scalar must survive even a raw-mode read timeout.
        os.write(editor.master, b"\xf0\x9f")
        self.assertFalse(select.select([editor.master], [], [], 0.2)[0])
        editor.press(b"\x99\x82", "Ϩé€漢")  # U+03E8 used to be the Left key code.
        self.assertEqual(editor.lines[0], "🙂Ϩé€漢")
        self.assertEqual(editor.cursor, (1, 8))

    def test_invalid_key_does_not_change_the_source(self):
        editor = self.edit("keep\n")
        editor.press(b"\xed\xa0\x80")  # Encoded surrogate
        self.assertIn("invalid UTF-8", editor.message)
        self.assertNotIn("(modified)", editor.status)
        editor.press("å")
        self.assertEqual(editor.lines[0], "åkeep")

    def test_grapheme_navigation_and_deletion(self):
        editor = self.edit("\n")
        editor.press("æ漢e\u0301👩‍💻🇩🇰!")
        self.assertEqual(editor.cursor, (1, 10))
        editor.press(LEFT, ctrl("h"), "\x7f")
        self.assertEqual(editor.lines[0], "æ漢e\u0301!")
        self.assertEqual(editor.cursor, (1, 5))
        editor.press(LEFT, DELETE)
        self.assertEqual(editor.lines[0], "æ漢!")
        editor.press(LEFT, DELETE, ctrl("h"))
        self.assertEqual(editor.lines[0], "!")
        self.assertEqual(editor.cursor, (1, 1))

    def test_vertical_movement_measures_cells_and_clamps_before_wide_text(self):
        editor = self.edit("é中x\n1234\nø界z\n")
        editor.press(RIGHT, RIGHT, DOWN)
        self.assertEqual(editor.cursor, (2, 4))
        editor.press(LEFT, DOWN)
        self.assertEqual(editor.cursor, (3, 2))
        editor.press("!", UP, UP, "!")
        self.assertEqual(editor.lines[:3], ["é!中x", "1234", "ø!界z"])

    def test_join_forms_a_single_cluster_without_stranding_the_cursor(self):
        editor = self.edit("åe\n\u0301ø\n")
        editor.press(DOWN, ctrl("h"), "!", LEFT, ctrl("h"))
        self.assertEqual(editor.lines[0], "å!ø")
        self.assertEqual(editor.cursor, (1, 2))

    def test_word_movement_and_backwards_selection(self):
        editor = self.edit("café   東京\n")
        editor.press(CTRL_RIGHT, CTRL_RIGHT)
        self.assertEqual(editor.cursor, (1, 12))
        editor.press(CTRL_LEFT)
        self.assertEqual(editor.cursor, (1, 8))
        editor.press(END, SELECT_LEFT, DELETE, HOME, SELECT_RIGHT, ctrl("h"))
        self.assertEqual(editor.lines[0], "   ")

    def test_highlighting_never_inserts_escapes_inside_a_cluster(self):
        editor = self.edit("$πe\u0301$ \\textbf{漢🙂}\n")
        self.assertIn("\x1b[32m$πe\u0301$", editor.raw[0])
        self.assertIn("\x1b[33m漢🙂", editor.raw[0])
        editor.press(RIGHT, SHIFT_RIGHT, SHIFT_RIGHT)
        self.assertIn("\x1b[7mπ\x1b[m", editor.raw[0])
        self.assertIn("\x1b[7me\u0301\x1b[m", editor.raw[0])
        editor.press(SHIFT_LEFT, DELETE)
        self.assertEqual(editor.lines[0], "$e\u0301$ \\textbf{漢🙂}")

    def test_environment_mirror_edits_whole_graphemes(self):
        editor = self.edit("\n")
        editor.press(r"\be", "\t", "øe\u0301漢")
        self.assertEqual(editor.lines[0], "\\begin{øe\u0301漢}")
        self.assertEqual(editor.lines[2], "\\end{øe\u0301漢}")
        editor.press(ctrl("h"), ctrl("h"))
        self.assertEqual(editor.lines[0], r"\begin{ø}")
        self.assertEqual(editor.lines[2], r"\end{ø}")

    def test_horizontal_clipping_at_both_halves_of_a_wide_glyph(self):
        editor = self.edit("漢øé界\n")
        editor.resize(8, 5)
        self.assertEqual(editor.lines[0], "漢øé")
        editor.press(END)
        self.assertEqual(editor.lines[0], "øé界")
        self.assertEqual(editor.cursor, (1, 5))
        editor.resize(8, 6)
        editor.press(HOME, END)
        self.assertEqual(editor.lines[0], " øé界")
        self.assertEqual(editor.cursor, (1, 6))

    def test_external_paste_and_multiline_copy_cut_in_both_directions(self):
        editor = self.edit(">\n", clipboard="ø界\ne\u0301🙂")
        editor.press(RIGHT, ctrl("v"))
        self.assertEqual(editor.lines[:2], [">ø界", "e\u0301🙂"])
        editor.press(SHIFT_LEFT, SHIFT_LEFT, SHIFT_LEFT, SHIFT_LEFT, ctrl("x"))
        self.assertEqual(editor.lines[0], ">ø")
        editor.press(ctrl("v"))
        self.assertEqual(editor.lines[:2], [">ø界", "e\u0301🙂"])
        editor.press(UP, HOME, RIGHT, SHIFT_DOWN, ctrl("c"), END, ctrl("v"))
        self.assertEqual(editor.lines[:3], [">ø界", "e\u0301🙂ø界", "e\u0301"])
        editor.quit(ctrl("t") + "q")

    def test_danish_text_and_decomposed_comment_round_trip(self):
        body = "ÆØÅ æøå café" + r" {\ae} % " + "e\u0301 π € 漢 🙂"
        editor = self.edit(article(""))
        editor.press(DOWN, DOWN, body, ctrl("s"))
        self.assertIn("Compiled successfully", editor.message)
        editor.quit()
        with ZipFile(self.cwd / "note.pdf") as archive:
            self.assertEqual(archive.read("main.tex"), article(body).encode())
        reopened = self.open_editor("note.pdf")
        self.assertEqual(reopened.lines[2], body)
        reopened.quit()

    def test_clipboard_round_trip_keeps_original_bytes_in_archive(self):
        text = "café naïve π € e\u0301 🇩🇰"
        editor = self.edit(article("Text % "), clipboard=text)
        editor.press(DOWN, DOWN, END, ctrl("v"), SHIFT_LEFT, ctrl("c"),
                     END, " ", ctrl("v"), ctrl("s"))
        editor.quit(ctrl("t") + "q")
        with ZipFile(self.cwd / "note.pdf") as archive:
            expected = article("Text % " + text + " 🇩🇰")
            self.assertEqual(archive.read("main.tex"), expected.encode())

    def test_save_as_prompt_deletes_a_whole_character(self):
        with ZipFile(self.template, "w") as archive:
            archive.writestr("main.tex", article("Draft"))
        editor = self.open_editor()
        editor.press(ctrl("s"), "Åre\u0301", "\x7f", "s.pdf\r")
        self.assertIn("Års.pdf", editor.status)
        editor.quit()
        with ZipFile(self.cwd / "Års.pdf") as archive:
            self.assertEqual(archive.read("main.tex"), article("Draft").encode())

    def test_unsupported_character_takes_priority_over_warning(self):
        source = article("\\ref{unknown}\nBefore π after")
        editor = self.edit(source)
        for key in ("s", "e"):
            editor.press(ctrl(key))
            self.assertIn("unsupported π (U+03C0)", editor.message)
            self.assertIn("line 4", editor.message)
            self.assertNotIn("(modified)", editor.status)
            with ZipFile(self.cwd / "note.pdf") as archive:
                self.assertEqual(archive.read("main.tex"), source.encode())
        editor.press(ctrl("l"))
        self.assertIn("Unicode character π", editor.message)

    def test_missing_font_glyph_does_not_report_success(self):
        editor = self.edit(article(r"Text \char255"))
        editor.press(ctrl("s"))
        self.assertIn("Missing character:", editor.message)
        self.assertIn("font", editor.message)
