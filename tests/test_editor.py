"""Regression tests at the keyboard and terminal boundary."""

from zipfile import ZipFile

from tests.support import (
    CTRL_DOWN, CTRL_LEFT, CTRL_RIGHT, CTRL_UP, DELETE, DOWN, END, HOME, LEFT,
    PAGE_DOWN, PAGE_UP, RIGHT, SELECT_LEFT, SELECT_RIGHT, SHIFT_DOWN,
    SHIFT_LEFT, SHIFT_RIGHT, SHIFT_UP, UP, ProjectTest, ctrl,
)


class EditorTests(ProjectTest):
    required_tools = ("xvfb-run", "Xvfb", "xauth", "xsel")

    def test_new_filename_copies_and_opens_bundled_template(self):
        editor = self.open_editor("new.pdf")
        self.assertEqual((self.cwd / "new.pdf").read_bytes(), self.template.read_bytes())
        with ZipFile(self.template) as archive:
            source = archive.read("main.tex").decode().splitlines()
        self.assertTrue(source[0].startswith(r"\documentclass"))
        self.assertEqual(editor.lines[:3], source[:3])
        self.assertIn(f"new.pdf - {len(source)} lines", editor.status)
        self.assertNotIn("(modified)", editor.status)
        editor.quit()

    def test_unnamed_save_can_be_cancelled_without_losing_edits(self):
        editor = self.open_editor()
        self.assertIn("[No Name]", editor.status)
        self.assertIn(r"\documentclass", editor.lines[0])
        editor.press("%", ctrl("s"), "discard.pdf")
        self.assertIn("Save as: discard.pdf", editor.message)
        editor.press("\x1b")
        self.assertIn("Save aborted", editor.message)
        self.assertIn("(modified)", editor.status)
        self.assertTrue(editor.lines[0].startswith("%"))
        self.assertFalse((self.cwd / "discard.pdf").exists())

    def test_quit_warns_and_force_quit_leaves_original_untouched(self):
        editor = self.edit("original\n")
        original = (self.cwd / "note.pdf").read_bytes()
        editor.press(END, " changed", ctrl("q"))
        self.assertIn("unsaved changes", editor.message)
        self.assertIn("[y/N]", editor.message)
        self.assertEqual(editor.lines[0], "original changed")
        editor.quit("y")
        self.assertEqual((self.cwd / "note.pdf").read_bytes(), original)

    def test_insert_delete_split_and_join(self):
        editor = self.edit("abcd\r\nnext\r\n")
        editor.press(RIGHT, RIGHT, "\r")
        self.assertEqual(editor.lines[:3], ["ab", "cd", "next"])
        self.assertEqual(editor.cursor, (2, 1))
        editor.press("\x7f", DELETE, "C")
        self.assertEqual(editor.lines[:2], ["abCd", "next"])
        editor.press(END, LEFT, ctrl("h"), HOME, ctrl("h"))
        self.assertEqual(editor.lines[0], "abd")
        self.assertEqual(editor.cursor, (1, 1))

    def test_cursor_wraps_and_clamps_to_shorter_lines(self):
        editor = self.edit("long\nxy\n")
        editor.press(END, RIGHT)
        self.assertEqual(editor.cursor, (2, 1))
        editor.press(LEFT)
        self.assertEqual(editor.cursor, (1, 5))
        editor.press(DOWN)
        self.assertEqual(editor.cursor, (2, 3))
        editor.press(UP, HOME, LEFT)
        self.assertEqual(editor.cursor, (1, 1))
        self.assertNotIn("(modified)", editor.status)

    def test_word_navigation_and_line_swapping(self):
        editor = self.edit("one   two\nlast\n")
        editor.press(CTRL_RIGHT)
        self.assertEqual(editor.cursor, (1, 4))
        editor.press(CTRL_RIGHT)
        self.assertEqual(editor.cursor, (1, 10))
        editor.press(CTRL_LEFT)
        self.assertEqual(editor.cursor, (1, 7))
        self.assertNotIn("(modified)", editor.status)
        editor.press(CTRL_DOWN)
        self.assertEqual(editor.lines[:2], ["last", "one   two"])
        self.assertEqual(editor.cursor, (2, 7))
        self.assertIn("(modified)", editor.status)
        editor.press(CTRL_UP)
        self.assertEqual(editor.lines[:2], ["one   two", "last"])
        self.assertEqual(editor.cursor, (1, 7))

    def test_page_keys_scroll_by_the_visible_height(self):
        editor = self.edit("".join(f"row {i}\n" for i in range(1, 41)))
        # The 12-row terminal fits ten text rows plus two status rows.
        editor.press(PAGE_DOWN)
        self.assertEqual(editor.lines[0], "row 11")
        self.assertIn("20/40", editor.status)
        editor.press(PAGE_UP)
        self.assertEqual(editor.lines[0], "row 1")
        self.assertEqual(editor.cursor, (1, 1))

    def test_resize_keeps_cursor_and_end_of_long_line_visible(self):
        line = "start" + "a" * 120 + "tail"
        editor = self.edit(line + "\n")
        editor.press(END)
        self.assertEqual(editor.cursor, (1, 96))
        editor.resize(8, 40)
        self.assertEqual(len(editor.lines), 8)
        self.assertEqual(editor.cursor, (1, 40))
        self.assertEqual(editor.lines[0], line[-39:])
        editor.press(HOME)
        self.assertEqual(editor.lines[0], line[:40])

    def test_select_shrink_clear_and_delete(self):
        editor = self.edit("abcd\n")
        editor.press(SHIFT_RIGHT, SHIFT_RIGHT, SHIFT_LEFT)
        self.assertIn("\x1b[7ma\x1b[m", editor.raw[0])
        self.assertNotIn("\x1b[7mb", editor.raw[0])
        editor.press(ctrl("d"))
        self.assertNotIn("\x1b[7m", editor.raw[0])
        editor.press(SHIFT_RIGHT, ctrl("h"))
        self.assertEqual(editor.lines[0], "acd")
        editor.press(END, SHIFT_LEFT, SHIFT_LEFT, DELETE)
        self.assertEqual(editor.lines[0], "a")

    def test_word_selection_in_both_directions(self):
        editor = self.edit("one two three\n")
        editor.press(SELECT_RIGHT, ctrl("h"))
        self.assertEqual(editor.lines[0], " two three")
        editor.press(END, SELECT_LEFT, ctrl("h"))
        self.assertEqual(editor.lines[0], " two ")

    def test_vertical_selection_includes_newline(self):
        editor = self.edit("abc\ndef\nghi\n")
        editor.press(RIGHT, SHIFT_DOWN, ctrl("h"))
        self.assertEqual(editor.lines[:2], ["aef", "ghi"])
        editor.press(DOWN, SHIFT_UP, ctrl("h"))
        self.assertEqual(editor.lines[0], "ahi")
        self.assertEqual(editor.cursor, (1, 2))

    def test_paste_from_external_clipboard_keeps_line_feed_after_backslash(self):
        first = "This is some code, \\"
        second = "this is some more code."
        editor = self.edit("\n", clipboard=first + "\n" + second)
        editor.press(ctrl("v"))
        self.assertEqual(editor.lines[:2], [first, second])
        self.assertEqual(editor.cursor, (2, len(second) + 1))
        editor.quit(ctrl("t") + "q")

    def test_paste_mixed_line_endings_keeps_blank_and_trailing_lines(self):
        editor = self.edit("[]\n", clipboard="one\r\n\r\ntwo\rthree\n")
        editor.press(RIGHT, ctrl("v"))
        self.assertEqual(editor.lines[:5], ["[one", "", "two", "three", "]"])
        self.assertEqual(editor.cursor, (5, 1))
        editor.quit(ctrl("t") + "q")

    def test_paste_updates_math_on_inserted_and_following_rows(self):
        editor = self.edit("ab\nnext\n$\nafter\n", clipboard="c\n$\nx")
        editor.press(RIGHT, ctrl("v"))
        self.assertEqual(editor.lines[:6], ["ac", "$", "xb", "next", "$", "after"])
        self.assertEqual(editor.cursor, (3, 2))
        self.assertIn("\x1b[32mxb", editor.raw[2])
        self.assertIn("\x1b[32mnext", editor.raw[3])
        self.assertNotIn("\x1b[32m", editor.raw[5])
        editor.quit(ctrl("t") + "q")

    def test_paste_at_virtual_eof(self):
        editor = self.edit("first\n", clipboard="\n\n")
        editor.press(DOWN, ctrl("v"))
        self.assertIn("3 lines", editor.status)
        self.assertEqual(editor.cursor, (4, 1))
        editor.press("x")
        self.assertEqual(editor.lines[:4], ["first", "", "", "x"])
        editor.quit(ctrl("t") + "q")

    def test_multiline_copy_paste_adds_no_extra_newline(self):
        editor = self.edit("one\ntwo\n>\n", clipboard=True)
        editor.press(SHIFT_DOWN, SELECT_RIGHT, ctrl("c"), DOWN, END, ctrl("v"))
        self.assertEqual(editor.lines[:4], ["one", "two", ">one", "two"])
        self.assertEqual(editor.cursor, (4, 4))
        editor.quit(ctrl("t") + "q")

    def test_clipboard_copy_cut_paste_in_private_x_server(self):
        editor = self.edit("don't \\alpha\n", clipboard=True)
        editor.press(ctrl("c"))
        self.assertIn("Nothing to copy", editor.message)
        editor.press(SELECT_RIGHT, ctrl("c"), END, " ", ctrl("v"))
        self.assertEqual(editor.lines[0], "don't \\alpha don't")
        editor.press(HOME, CTRL_RIGHT, RIGHT, SELECT_RIGHT, ctrl("x"))
        self.assertEqual(editor.lines[0], "don't  don't")
        # A second cut with no selection must leave the clipboard intact.
        editor.press(ctrl("x"))
        self.assertEqual(editor.lines[0], "don't  don't")
        editor.press(END, " ", ctrl("v"))
        self.assertEqual(editor.lines[0], "don't  don't \\alpha")
        editor.quit(ctrl("t") + "q")

    def test_tab_completes_arrow_with_cursor_inside_argument(self):
        editor = self.edit("\n")
        editor.press(r"\xr")
        self.assertIn("xrightarrow", editor.message)
        editor.press("\t", "f")
        self.assertEqual(editor.lines[0], r"\xrightarrow{f}")

    def test_fraction_completion_and_literal_tab(self):
        editor = self.edit("\n")
        editor.press("A\t", r"\fr", "\t1", RIGHT, RIGHT, "2")
        self.assertEqual(editor.lines[0], r"A \frac{1}{2}")

    def test_tab_leaves_unrecognised_command_and_plain_text_alone(self):
        editor = self.edit("\n")
        editor.press("xr\t", r"\notacommand", "\t!")
        self.assertEqual(editor.lines[0], r"xr \notacommand !")

    def test_environment_name_mirrors_typing_and_backspace(self):
        editor = self.edit("\n")
        editor.press(r"\be", "\t", "align*")
        self.assertEqual(editor.lines[0], r"\begin{align*}")
        self.assertEqual(editor.lines[2], r"\end{align*}")
        editor.press(ctrl("h"))
        self.assertEqual(editor.lines[0], r"\begin{align}")
        self.assertEqual(editor.lines[2], r"\end{align}")

    def test_danish_characters_stay_utf8(self):
        editor = self.edit("\n")
        editor.press("ÆØÅæøå")
        self.assertEqual(editor.lines[0], "ÆØÅæøå")

    def test_highlighting_distinguishes_math_commands_arguments_and_unknowns(self):
        editor = self.edit(r"plain $x+1$ done \textbf{yes} \typo" + "\n")
        self.assertIn("\x1b[32m$x+1$\x1b[39m done", editor.raw[0])
        self.assertIn("\x1b[36m\\textbf\x1b[35m{\x1b[33myes", editor.raw[0])
        self.assertIn("\x1b[39m \\typo", editor.raw[0])

    def test_latex_math_delimiters_and_contents_are_green(self):
        editor = self.edit(r"before \(x+\alpha\) middle \[y=2\] after $z$" + "\n")
        for formula, following in [(r"\(x+\alpha\)", " middle"),
                                   (r"\[y=2\]", " after"), ("$z$", "")]:
            self.assertIn("\x1b[32m" + formula + "\x1b[39m" + following, editor.raw[0])

    def test_latex_math_propagates_through_edits_until_matching_close(self):
        for opening, closing in [(r"\[", r"\]"), (r"\(", r"\)")]:
            with self.subTest(opening=opening):
                editor = self.edit(f"{opening}\nx % {closing}\ny\n{closing} done\nplain\n")
                self.assertIn("\x1b[32my", editor.raw[2])
                self.assertIn("\x1b[32m" + closing + "\x1b[39m done", editor.raw[3])
                self.assertNotIn("\x1b[32m", editor.raw[4])
                editor.press(DELETE)
                self.assertNotIn("\x1b[32m", editor.raw[2])
                editor.press("\\", DOWN, DOWN, DOWN, HOME, DELETE)
                self.assertIn("\x1b[32mplain", editor.raw[4])
                editor.press("\\")
                self.assertNotIn("\x1b[32m", editor.raw[4])
                editor.quit(ctrl("t") + "q")

    def test_escaped_literal_and_mismatched_math_delimiters(self):
        editor = self.edit(r"\\[4pt] \\( \verb|\[| % \(" + "\n" +
                           r"plain \[a\)b\] end" + "\n")
        self.assertNotIn("\x1b[32m", editor.raw[0])
        self.assertIn("plain \x1b[32m\\[a\\)b\\]\x1b[39m end", editor.raw[1])

    def test_math_environment_registry(self):
        names = ["equation", "align", "alignat", "flalign", "gather", "multline", "eqnarray"]
        for name in names + [n + "*" for n in names] + ["math", "displaymath"]:
            with self.subTest(name=name):
                args = "{2}" if name.startswith("alignat") else ""
                editor = self.edit(f"before \\begin{{{name}}}{args}x+y\n"
                                   f"z=\\alpha\\end{{{name}}} after\nplain\n")
                self.assertIn("\x1b[32mx+y", editor.raw[0])
                self.assertIn("\x1b[32mz=\\alpha\x1b[36m\\end", editor.raw[1])
                self.assertIn("\x1b[39m after", editor.raw[1])
                self.assertNotIn("\x1b[32m", editor.raw[2])
                editor.quit()

    def test_nested_math_requires_matching_end(self):
        editor = self.edit(
            "\\begin{equation}\n\\begin{split}\na\\end{split}b\n"
            "\\begin{gather*}\n\\end{gather}\n\\end{gather*}\n"
            "c\\end{equation} done\n")
        self.assertIn("\x1b[32ma", editor.raw[2])
        self.assertIn("\x1b[32mb", editor.raw[2])
        self.assertIn("\x1b[32mc", editor.raw[6])
        self.assertIn("\x1b[39m done", editor.raw[6])

    def test_math_environment_ignores_literals_comments_and_similar_names(self):
        editor = self.edit(
            "% \\begin{equation}\n\\verb|\\begin{math}|\n"
            "\\begin{verbatim}\n\\begin{displaymath}\n\\end{verbatim}\n"
            "\\begin{equations}plain\\end{equations}\n"
            "\\begin{equation}x % \\end{equation}\ny\\end{equation} done\n")
        for line in editor.raw[:6]:
            self.assertNotIn("\x1b[32m", line)
        self.assertIn("\x1b[32my", editor.raw[7])
        self.assertIn("\x1b[39m done", editor.raw[7])

    def test_math_environment_rehighlight_after_renaming_and_removing_close(self):
        editor = self.edit("\\begin{equation}\nx\n\\end{equation}\nafter\n")
        editor.press(END, LEFT, "s")
        self.assertNotIn("\x1b[32m", editor.raw[1])
        editor.press(ctrl("h"), "*")
        self.assertIn("\x1b[32mx", editor.raw[1])
        self.assertNotIn("\x1b[32m", editor.raw[3])
        editor.press(DOWN, DOWN, HOME, DELETE)
        self.assertIn("\x1b[32mafter", editor.raw[3])
        editor.press("\\")
        self.assertNotIn("\x1b[32m", editor.raw[3])

    def test_multiline_math_colours_propagate_and_stop(self):
        editor = self.edit("$$\nx+y\n$$\nplain\n\\begin{align*}\ny=z\n\\end{align*}\nend\n")
        self.assertIn("\x1b[32mx+y", editor.raw[1])
        self.assertNotIn("\x1b[32m", editor.raw[3])
        self.assertIn("\x1b[32my=z", editor.raw[5])
        self.assertNotIn("\x1b[32m", editor.raw[7])
        editor.press(DELETE, DELETE)
        self.assertNotIn("\x1b[32m", editor.raw[1])

    def test_log_view_skips_preamble_steps_and_returns_to_editing(self):
        editor = self.edit("line\n", log="preamble\n! Undefined control sequence.\nl.7 \\bad\n")
        editor.press(ctrl("l"))
        self.assertIn("! Undefined control sequence", editor.message)
        editor.press(" ")
        self.assertIn(r"l.7 \bad", editor.message)
        editor.press("\r", "x")
        self.assertEqual(editor.lines[0], "xline")

    def test_viewer_and_figure_shortcuts(self):
        editor = self.edit("\n")
        editor.press(ctrl("o"))
        self.assertEqual((self.cwd / "viewer.args").read_text().splitlines(), ["note.pdf"])
        editor.press(ctrl("k"))
        self.assertIn("Name of figure", editor.message)
        editor.press("plot.svg\r")
        self.assertEqual(editor.lines[0], r"\includesvg{plot.svg}")
        create, opened = (self.cwd / "inkscape.args").read_text().splitlines()
        self.assertIn("export-filename:plot.svg;export-do", create)
        self.assertEqual(opened, "plot.svg")

    def test_word_navigation_alone_keeps_document_clean(self):
        editor = self.edit("one two\n")
        editor.press(CTRL_RIGHT)
        self.assertEqual(editor.cursor, (1, 4))
        self.assertNotIn("(modified)", editor.status)
        editor.press(CTRL_LEFT)
        self.assertEqual(editor.cursor, (1, 1))
        self.assertEqual(editor.lines[0], "one two")
        self.assertNotIn("(modified)", editor.status)
        editor.press(END, CTRL_RIGHT, CTRL_LEFT)
        self.assertEqual(editor.cursor, (1, 5))
        self.assertNotIn("(modified)", editor.status)
        editor.quit()

    def test_word_navigation_preserves_unsaved_changes(self):
        editor = self.edit("one two\n")
        editor.press(END, " three", CTRL_LEFT)
        self.assertIn("(modified)", editor.status)
        editor.press(CTRL_RIGHT, ctrl("q"))
        self.assertIn("unsaved changes", editor.message)
        self.assertEqual(editor.lines[0], "one two three")

    def test_cut_without_selection_preserves_text(self):
        editor = self.edit("keep\nnext\n")
        editor.press(END, ctrl("x"))
        self.assertEqual(editor.lines[:2], ["keep", "next"])
        self.assertEqual(editor.cursor, (1, 5))
        self.assertIn("Nothing to cut", editor.message)
        # Backspace at the start of a line would join it to the previous one.
        editor.press(DOWN, HOME, ctrl("x"))
        self.assertEqual(editor.lines[:2], ["keep", "next"])
        self.assertEqual(editor.cursor, (2, 1))
        self.assertNotIn("(modified)", editor.status)
        editor.quit()
