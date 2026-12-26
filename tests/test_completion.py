"""Document-aware editing through the real keyboard, renderer and compiler."""

from tests.support import (
    CTRL_DOWN, DELETE, DOWN, END, HOME, LEFT, PAGE_DOWN, RIGHT, SHIFT_DOWN,
    SHIFT_LEFT, UP, ProjectTest, ctrl,
)
from tests.test_documents import article


class CompletionTests(ProjectTest):
    required_tools = ("pdflatex", "zip", "xvfb-run", "Xvfb", "xauth", "xsel")

    def test_nested_identical_names_and_backspace(self):
        editor = self.edit("\\begin{a}\n\\begin{a}\n\\end{a}\n\\end{a}\n")
        editor.press(END, LEFT, "*")
        self.assertEqual(editor.lines[:4], [
            r"\begin{a*}", r"\begin{a}", r"\end{a}", r"\end{a*}"])
        editor.press(ctrl("h"), ctrl("h"), "outer")
        self.assertEqual(editor.lines[:4], [
            r"\begin{outer}", r"\begin{a}", r"\end{a}", r"\end{outer}"])

    def test_same_line_pairs_and_edit_inside_name(self):
        # A closing command before the edited opening must be ignored.
        prefix = r"\begin{a}\end{a}\begin{"
        suffix = r"}\begin{x}\end{x}\end{xy}"
        editor = self.edit(prefix + "xy" + suffix + "\n")
        editor.press(*([RIGHT] * (len(prefix) + 1)), "z")
        self.assertEqual(editor.lines[0], prefix + "xzy" + suffix.replace("xy", "xzy"))
        editor.press(ctrl("h"))
        self.assertEqual(editor.lines[0], prefix + "xy" + suffix)

    def test_rename_selected_name_keeps_nested_pair(self):
        editor = self.edit("\\begin{ab}\n\\begin{x}\\end{x}\n\\end{ab}\n")
        editor.press(END, LEFT, SHIFT_LEFT, SHIFT_LEFT, DELETE, "outer")
        self.assertEqual(editor.lines[:3], [
            r"\begin{outer}", r"\begin{x}\end{x}", r"\end{outer}"])

    def test_ignore_commented_escaped_and_literal_closers(self):
        lines = [
            r"\begin{a}", r"% \end{a}", r"\\end{a}", r"\verb|\end{a}|",
            r"\begin{verbatim}", r"\end{a}", r"\end{verbatim}",
            r"\% \end{a} % \end{a}",
        ]
        editor = self.edit("\n".join(lines) + "\n")
        editor.press(END, LEFT, "*")
        lines[0] = r"\begin{a*}"
        lines[-1] = r"\% \end{a*} % \end{a}"
        self.assertEqual(editor.lines[:len(lines)], lines)

    def test_unmatched_and_ambiguous_pairs_are_left_alone(self):
        for inner in [r"\begin{x}", r"\end{x}", r"\begin{unfinished", r"\end{\name}"]:
            with self.subTest(inner=inner):
                editor = self.edit("\\begin{a}\n" + inner + "\n\\end{a}\n")
                editor.press(END, LEFT, "*")
                self.assertEqual(editor.lines[:3], [r"\begin{a*}", inner, r"\end{a}"])
                editor.quit(ctrl("t") + "q")

    def test_navigation_drops_hint_and_tab_uses_new_position(self):
        for key in [END, RIGHT, LEFT, DOWN, PAGE_DOWN, SHIFT_LEFT]:
            with self.subTest(key=key):
                editor = self.edit(" tail\nother\n" + "more\n" * 20)
                editor.press(r"\xr")
                self.assertIn("xrightarrow", editor.message)
                editor.press(key)
                self.assertNotIn("autocomplete", editor.message)
                editor.press("\t")
                self.assertNotIn("xrightarrow", "".join(editor.lines))
                editor.quit(ctrl("t") + "q")

    def test_tab_recomputes_candidate_on_different_line(self):
        editor = self.edit("\n\\fr\n")
        editor.press(r"\xr", DOWN)
        self.assertIn("frac", editor.message)
        editor.press("\t", "1")
        self.assertEqual(editor.lines[:2], [r"\xr", r"\frac{1}{}"])

    def test_existing_arguments_are_not_duplicated(self):
        editor = self.edit("{one}{two}\n")
        editor.press(r"\fr", "\t")
        self.assertEqual(editor.lines[0], r"\frac{one}{two}")
        self.assertNotIn("autocomplete", editor.message)

    def test_no_completion_in_comments_escaped_text_or_verbatim(self):
        editor = self.edit("% \\xr\n\\\\xr\n\\begin{verbatim*}\n\\xr\n\\end{verbatim*}\n")
        editor.press(END, "\t", DOWN, END, "\t", DOWN, DOWN, END, "\t")
        self.assertEqual(editor.lines[:4], ["% \\xr ", "\\\\xr ", r"\begin{verbatim*}", "\\xr "])

    def test_standard_and_package_commands_and_templates(self):
        editor = self.edit("\n\n\n")
        editor.press(r"\em", "\t", "x", DOWN, r"\inc", "\t", "y",
                     DOWN, r"\includes", "\t", "z")
        for i, command in enumerate([r"\emph{x}", r"\includegraphics{y}", r"\includesvg{z}"]):
            self.assertEqual(editor.lines[i], command)
            self.assertIn("\x1b[36m" + command.split("{")[0], editor.raw[i])
            self.assertNotIn("\x1b[31m", editor.raw[i])

    def test_definition_forms_and_uses(self):
        definitions = [
            r"\newcommand*{\applefoo}[1]{#1}", r"\renewcommand \bananafoo {}",
            r"\providecommand{\cherryfoo}{}", r"\DeclareMathOperator*{\datefoo}{d}",
            r"\def\elderfoo#1{#1}", r"\NewDocumentCommand{\figfoo}{m}{#1}",
        ]
        names = ["applefoo", "bananafoo", "cherryfoo", "datefoo", "elderfoo", "figfoo"]
        editor = self.edit("\n".join(definitions) + "\n" +
                           " ".join("\\" + name for name in names) + "\n")
        for name in names:
            self.assertIn("\x1b[36m\\" + name, editor.raw[6])
        editor.press(*([DOWN] * 6), END, " ", r"\elder", "\t")
        self.assertTrue(editor.lines[6].endswith(r" \elderfoo"))

    def test_local_definition_takes_priority_over_builtin_prefix(self):
        editor = self.edit("\\def\\foo{}\n\n")
        editor.press(DOWN, r"\fo", "\t")
        self.assertEqual(editor.lines[1], r"\foo")

    def test_live_definition_rename_and_removal_update_existing_uses(self):
        editor = self.edit("\n\\myfoo \\mybar\n")
        editor.press(r"\newcommand{\myfoo}{}")
        self.assertIn("\x1b[36m\\myfoo", editor.raw[1])
        editor.press(LEFT, LEFT, LEFT, ctrl("h") * 3, "bar")
        self.assertNotIn("\x1b[36m\\myfoo", editor.raw[1])
        self.assertIn("\x1b[36m\\mybar", editor.raw[1])
        editor.press(HOME, SHIFT_DOWN, DELETE)
        self.assertEqual(editor.lines[0], r"\myfoo \mybar")
        self.assertNotIn("\x1b[36m", editor.raw[0])
        editor.press(END, " ", r"\myb", "\t")
        self.assertTrue(editor.lines[0].endswith("\\myb "))

    def test_duplicate_definitions_survive_one_deletion_and_row_swap(self):
        editor = self.edit("\\def\\myfoo{}\n\\def\\myfoo{}\n\\myfoo\n")
        editor.press(SHIFT_DOWN, DELETE, CTRL_DOWN)
        self.assertIn("\x1b[36m\\myfoo", editor.raw[0])
        editor.press(HOME, "%")
        self.assertNotIn("\x1b[36m", editor.raw[0])
        editor.press(ctrl("h"))
        self.assertIn("\x1b[36m\\myfoo", editor.raw[0])

    def test_pasted_multiline_declarations_ignore_comments_and_literal_text(self):
        block = ("\\newcommand% description\n  {\\mycmd}{}\n% \\def\\fakea{}\n"
                 "\\begin{verbatim}\n\\def\\fakeb{}\n\\end{verbatim}\n")
        editor = self.edit("\\mycmd \\fakea \\fakeb\n", clipboard=block)
        editor.press(ctrl("v"))
        self.assertIn("\x1b[36m\\mycmd", editor.raw[6])
        self.assertNotIn("\x1b[36m\\fake", editor.raw[6])
        editor.press(UP, UP, UP, HOME, "%")
        self.assertIn("\x1b[36m\\fakeb", editor.raw[6])
        editor.press(ctrl("h"))
        self.assertNotIn("\x1b[36m\\fakeb", editor.raw[6])

    def test_personal_snippet_is_literal_and_places_cursor(self):
        config = self.cwd / ".config" / "TeX-edit"
        config.mkdir(parents=True)
        (config / "commands").write_text("# My commands\npersonal{|}{}\nmyplain\n")
        editor = self.edit("\n\\myplain\n")
        self.assertIn("\x1b[36m\\myplain", editor.raw[1])
        editor.press(r"\pers", "\t", "a")
        self.assertEqual(editor.lines[0], r"\personal{a}{}")

    def test_only_confirmed_commands_are_red_and_edits_clear_diagnostics(self):
        editor = self.edit(article(r"A \misspelledcmd and $x \badmacro y$."))
        self.assertNotIn("\x1b[31m", editor.raw[2])
        editor.press(ctrl("s"))
        for name in [r"\misspelledcmd", r"\badmacro"]:
            self.assertIn("\x1b[31m" + name, editor.raw[2])
        editor.quit()
        editor = self.open_editor("note.pdf")
        self.assertIn("\x1b[31m\\misspelledcmd", editor.raw[2])
        editor.press("%")
        self.assertNotIn("\x1b[31m", editor.raw[2])
        self.assertIn("\x1b[32m$x \\badmacro y$", editor.raw[2])
        editor.press(ctrl("e"))
        self.assertNotIn("\x1b[31m", editor.raw[2])

    def test_undefined_command_after_unicode_diagnostic(self):
        log = ("! LaTeX Error: Unicode character 漢 (U+6F22)\n"
               "l.1 漢\n! Undefined control sequence.\nl.2 \\other\n")
        editor = self.edit("漢\n\\other\n", log=log)
        self.assertIn("\x1b[31m\\other", editor.raw[1])

    def test_log_mismatch_does_not_invent_error_locations(self):
        editor = self.edit("\\maybe\n", log="! Undefined control sequence.\nl.1 \\other\n")
        self.assertNotIn("\x1b[31m", editor.raw[0])

    def test_completion_and_matching_across_two_hundred_thousand_rows(self):
        source = "\\begin{outer}\n" + "x\n" * 200_000 + "\\end{outer}\n\\def\\remotecommand{}\n"
        editor = self.edit(source)
        editor.press(END, LEFT, "*", DOWN, END, " ", r"\remo", "\t")
        self.assertEqual(editor.lines[:2], [r"\begin{outer*}", r"x \remotecommand"])
        # Many cursor moves should use cached tokens, not whole-document checks.
        for _ in range(50):
            editor.press(HOME, END)
        self.assertIn("2/200003", editor.status)
        editor.quit(ctrl("t") + "q")
