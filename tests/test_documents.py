"""Exercise the actual PDF/ZIP workflow with pdfLaTeX and the bundled merger."""

from zipfile import ZipFile, is_zipfile

from tests.support import DOWN, END, ProjectTest, ctrl


def article(body):
    return "\\documentclass{article}\n\\begin{document}\n" + body + "\n\\end{document}\n"


class DocumentTests(ProjectTest):
    required_tools = ("pdflatex", "pdftotext", "zip")

    def prepare_inputs(self, printed="Original", source=None):
        # A stale PDF makes a recompile distinguishable from a file copy.
        tex = self.cwd / "main.tex"
        tex.write_text(article(printed))
        self.command("pdflatex", "main.tex")
        if source is not None:
            tex.write_text(article(source))
        (self.cwd / "figurenames.dat").write_bytes(b"")

    def assert_document(self, filename, source, printed):
        path = self.cwd / filename
        self.assertTrue(path.read_bytes().startswith(b"%PDF-"))
        self.assertIn(printed, self.command("pdftotext", filename, "-"))
        with ZipFile(path) as archive:
            self.assertIsNone(archive.testzip())
            self.assertEqual(archive.read("main.tex"), source.encode())
            self.assertIn(b"pdfTeX", archive.read("main.log"))
            self.assertTrue(archive.read("main.aux"))
            self.assertIn("figurenames.dat", archive.namelist())

    def test_make_edit_save_quit_reopen_and_save_again(self):
        self.prepare_inputs()
        self.command("TeX-edit-make", "book.pdf")
        self.assert_document("book.pdf", article("Original"), "Original")

        editor = self.open_editor("book.pdf")
        self.assertEqual(editor.lines[2], "Original")
        editor.press(DOWN, DOWN, END, "\tchapter", ctrl("s"))
        self.assertIn("Compiled", editor.message)
        self.assertNotIn("(modified)", editor.status)
        editor.quit()
        self.assert_document("book.pdf", article("Original\tchapter"), "Original chapter")

        reopened = self.open_editor("book.pdf")
        self.assertEqual(reopened.lines[2], "Original chapter")
        reopened.press(DOWN, DOWN, END, " two", ctrl("s"))
        reopened.quit()
        self.assert_document("book.pdf", article("Original\tchapter two"), "Original chapter two")

    def test_01_spaced_path_is_one_argument_to_document_tools(self):
        folder = self.cwd / "Class notes"
        folder.mkdir()
        name = "Class notes/Friday's draft.pdf"
        self.prepare_inputs(printed="Before", source="After")
        self.command("TeX-edit-make", name)
        editor = self.open_editor(name)
        self.assertEqual(editor.lines[2], "After")
        editor.press(ctrl("e"))
        self.assert_document(name, article("After"), "After")
        editor.press(ctrl("l"))
        self.assertIn("No compile errors", editor.message)
        editor.press(ctrl("o"))
        self.assertEqual((self.cwd / "viewer.args").read_text().splitlines(), [name])
        editor.press(DOWN, DOWN, END, " edits", ctrl("s"))
        editor.quit()
        self.assert_document(name, article("After edits"), "After edits")
        reopened = self.open_editor(name)
        self.assertEqual(reopened.lines[2], "After edits")
        reopened.quit()
        self.command("TeX-edit-extractPDF", name)
        extracted = "Class notes/Friday's draft(PDF-only).pdf"
        self.assertIn("After edits", self.command("pdftotext", extracted, "-"))

    def test_01_failed_extraction_never_opens_a_blank_buffer(self):
        path = self.cwd / "Missing source.pdf"
        with ZipFile(path, "w") as archive:
            archive.writestr("main.log", "no source")
        original = path.read_bytes()
        with self.assertRaisesRegex(AssertionError, r"status 1.*main\.tex"):
            self.open_editor(path.name)
        self.assertEqual(path.read_bytes(), original)

    def test_new_document_from_bundled_template_compiles(self):
        with ZipFile(self.template) as archive:
            lines = archive.read("main.tex").decode().splitlines()
        body = lines.index(r"\begin{document}") + 1
        editor = self.open_editor("fresh copy.pdf")
        editor.press(*([DOWN] * body), "FreshDocument\r", ctrl("s"))
        editor.quit()
        lines.insert(body, "FreshDocument")
        self.assert_document("fresh copy.pdf", "\n".join(lines) + "\n", "FreshDocument")

    def test_first_save_prompts_for_name_and_creates_readable_document(self):
        # Keep this fixture independent of optional packages in the default preamble.
        with ZipFile(self.template, "w") as archive:
            archive.writestr("main.tex", article("Draft"))
        editor = self.open_editor()
        editor.press(DOWN, DOWN, END, " text", ctrl("s"))
        self.assertIn("Save as", editor.message)
        editor.press("paper.pdx", "\x7f", "f\r")
        self.assertIn("paper.pdf", editor.status)
        editor.quit()
        self.assert_document("paper.pdf", article("Draft text"), "Draft text")

    def unnamed_draft(self):
        target = self.cwd / "Old notes.pdf"
        target.write_bytes(self.template.read_bytes())
        with ZipFile(self.template, "w") as archive:
            archive.writestr("main.tex", article("New"))
        editor = self.open_editor()
        editor.press(DOWN, DOWN, END, " draft")
        return editor, target

    def test_02_declining_overwrite_keeps_draft_for_another_filename(self):
        editor, target = self.unnamed_draft()
        original = target.read_bytes()
        for answer in ("n", "\x1b", "\r"):
            editor.press(ctrl("s"), target.name, "\r")
            self.assertIn("Overwrite", editor.message)
            self.assertIn(target.name, editor.message)
            self.assertEqual(target.read_bytes(), original)
            editor.press(answer)
            self.assertEqual(target.read_bytes(), original)
            self.assertIn("[No Name]", editor.status)
            self.assertIn("(modified)", editor.status)
            self.assertEqual(editor.lines[2], "New draft")
        editor.press(ctrl("s"), "Other notes.pdf\r")
        editor.quit()
        self.assert_document("Other notes.pdf", article("New draft"), "New draft")
        self.assertEqual(target.read_bytes(), original)

    def test_02_confirmed_overwrite_only_prompts_on_first_save(self):
        editor, target = self.unnamed_draft()
        editor.press(ctrl("s"), target.name, "\r")
        self.assertIn("Overwrite", editor.message)
        editor.press("y")
        self.assert_document(target.name, article("New draft"), "New draft")
        self.assertIn(target.name, editor.status)
        self.assertNotIn("(modified)", editor.status)
        editor.press(" revised", ctrl("s"))
        editor.quit()
        self.assert_document(target.name, article("New draft revised"), "New draft revised")

    def test_02_failed_replacement_preserves_original_and_unsaved_draft(self):
        editor, target = self.unnamed_draft()
        original = target.read_bytes()
        editor.press("%", ctrl("k"), "missing.svg\r")
        (self.cwd / "missing.svg").unlink()
        editor.press(ctrl("s"), target.name, "\r")
        self.assertIn("Overwrite", editor.message)
        editor.press("Y")
        self.assertIn("Save failed", editor.message)
        self.assertEqual(target.read_bytes(), original)
        self.assertIn("[No Name]", editor.status)
        self.assertIn("(modified)", editor.status)
        self.assertIn(r"\includesvg{missing.svg}", editor.lines[2])

    def test_02_new_mode_cannot_replace_a_file_that_already_exists(self):
        # Another process can create this path after the editor checked it.
        target = self.cwd / "Existing.pdf"
        original = self.template.read_bytes()
        target.write_bytes(original)
        self.command("TeX-edit-compile", "--new", target.name, "",
                     stdin=article("Draft"), allowed=(1,))
        self.assertEqual(target.read_bytes(), original)

    def test_save_shows_error_context_and_keeps_source_for_repair(self):
        source = article("bad_subscript")
        editor = self.edit(source)
        editor.press(ctrl("s"))
        self.assertIn("! Missing $ inserted.", editor.message)
        self.assertIn("<inserted text>", editor.message)
        with ZipFile(self.cwd / "note.pdf") as archive:
            self.assertEqual(archive.read("main.tex"), source.encode())
            self.assertIn(b"! Missing $ inserted.", archive.read("main.log"))
        editor.press(ctrl("l"))
        self.assertIn("! Missing $ inserted.", editor.message)
        editor.press("\r")

    def test_save_shows_latex_warning(self):
        editor = self.edit(article(r"See \ref{unknown}."))
        editor.press(ctrl("s"))
        self.assertIn("LaTeX Warning:", editor.message)
        self.assertIn("unknown", editor.message)

    def test_compile_refreshes_pdf_from_archived_tex(self):
        self.prepare_inputs(source="Rebuilt")
        self.command("TeX-edit-make", "book.pdf")
        self.assert_document("book.pdf", article("Rebuilt"), "Original")
        self.command("TeX-edit-compile", "book.pdf")
        self.assert_document("book.pdf", article("Rebuilt"), "Rebuilt")

    def test_ctrl_e_compiles_saved_source_and_keeps_unsaved_edits(self):
        self.prepare_inputs(source="Saved")
        self.command("TeX-edit-make", "book.pdf")
        editor = self.open_editor("book.pdf")
        editor.press(DOWN, DOWN, END, " unsaved", ctrl("e"))
        self.assertEqual(editor.lines[2], "Saved unsaved")
        self.assertIn("(modified)", editor.status)
        self.assert_document("book.pdf", article("Saved"), "Saved")
        editor.press(ctrl("l"))
        self.assertIn("No compile errors", editor.message)

    def test_extract_writes_pure_pdf_beside_unchanged_original(self):
        self.prepare_inputs()
        self.command("TeX-edit-make", "book.v2.pdf")
        original = (self.cwd / "book.v2.pdf").read_bytes()
        self.command("TeX-edit-extractPDF", "book.v2.pdf")
        name = "book.v2(PDF-only).pdf"
        self.assertIn("Original", self.command("pdftotext", name, "-"))
        self.assertFalse(is_zipfile(self.cwd / name))
        self.assertEqual((self.cwd / "book.v2.pdf").read_bytes(), original)

    def test_make_with_just_the_two_documented_inputs(self):
        self.prepare_inputs()
        for name in ("main.log", "main.aux", "figurenames.dat"):
            (self.cwd / name).unlink()
        # The script's final rm returns nonzero for the missing optional files.
        self.command("TeX-edit-make", "tiny.pdf", allowed=(0, 1))
        self.assertIn("Original", self.command("pdftotext", "tiny.pdf", "-"))
        with ZipFile(self.cwd / "tiny.pdf") as archive:
            self.assertEqual(archive.read("main.tex"), article("Original").encode())

    def test_make_declining_overwrite_preserves_inputs_and_target(self):
        self.prepare_inputs()
        target = self.cwd / "existing.pdf"
        target.write_bytes(b"keep this")
        output = self.command("TeX-edit-make", target.name, stdin="n")
        self.assertIn("already exists", output)
        self.assertEqual(target.read_bytes(), b"keep this")
        self.assertEqual((self.cwd / "main.tex").read_text(), article("Original"))

    def test_make_silent_overwrite(self):
        self.prepare_inputs()
        (self.cwd / "existing file.pdf").write_bytes(b"old")
        self.assertEqual(self.command("TeX-edit-make", "-s", "existing file.pdf"), "")
        self.assert_document("existing file.pdf", article("Original"), "Original")

    def test_tools_report_missing_inputs_without_creating_output(self):
        for tool in ("TeX-edit-compile", "TeX-edit-extractPDF"):
            with self.subTest(tool=tool):
                output = self.command(tool, "missing.pdf", allowed=(0, 1))
                self.assertIn("Incorrect filename", output)
                self.assertIn("missing.pdf", output)
        output = self.command("TeX-edit-make", "missing.pdf", allowed=(0, 1))
        self.assertIn("main.tex is required", output)
        (self.cwd / "main.tex").write_text(article("Keep"))
        output = self.command("TeX-edit-make", "missing.pdf", allowed=(0, 1))
        self.assertIn("main.pdf is required", output)
        self.assertEqual(list(self.cwd.glob("*.pdf")), [])

    def make_with_figure(self):
        self.prepare_inputs()
        with ZipFile(self.cwd / "main.zip", "w") as archive:
            archive.write(self.cwd / "main.tex", "main.tex")
            archive.writestr("figurenames.dat", "plot.svg\n")
            archive.writestr("plot.svg", b"<svg/>")
            # A second, unlisted file must also survive the round trip.
            archive.writestr("images/other plot.SVG", b"<svg><g/></svg>")
        self.command("python3", "install/polyglot/truepolyglot", "pdfzip",
                     "--pdffile", "main.pdf", "--zipfile", "main.zip", "book.pdf")
        self.assert_figure()

    def assert_figure(self):
        with ZipFile(self.cwd / "book.pdf") as archive:
            self.assertEqual(archive.read("figurenames.dat"), b"plot.svg\n")
            self.assertIn("plot.svg", archive.namelist())
            self.assertEqual(archive.read("plot.svg"), b"<svg/>")
            self.assertEqual(archive.read("images/other plot.SVG"), b"<svg><g/></svg>")

    def test_save_preserves_embedded_figure(self):
        self.make_with_figure()
        editor = self.open_editor("book.pdf")
        editor.press(DOWN, DOWN, END, " changed", ctrl("s"))
        self.assert_document("book.pdf", article("Original changed"), "Original changed")
        self.assert_figure()

    def test_compile_preserves_embedded_figure(self):
        self.make_with_figure()
        self.command("TeX-edit-compile", "book.pdf")
        self.assert_document("book.pdf", article("Original"), "Original")
        self.assert_figure()

    def test_repeated_save_and_recompile_preserve_figures(self):
        self.make_with_figure()
        editor = self.open_editor("book.pdf")
        editor.press(DOWN, DOWN, END, " one", ctrl("s"), " two", ctrl("s"))
        editor.quit()
        self.command("TeX-edit-compile", "book.pdf")
        self.assert_document("book.pdf", article("Original one two"), "Original one two")
        self.assert_figure()

    def test_missing_new_figure_keeps_document_and_allows_retry(self):
        self.make_with_figure()
        original = (self.cwd / "book.pdf").read_bytes()
        editor = self.open_editor("book.pdf")
        # Comment the inclusion so this test does not require Inkscape.
        editor.press(DOWN, DOWN, END, "%", ctrl("k"), "new.svg\r")
        (self.cwd / "new.svg").unlink()
        editor.press(ctrl("s"))
        self.assertIn("Save failed", editor.message)
        self.assertIn("(modified)", editor.status)
        self.assertEqual((self.cwd / "book.pdf").read_bytes(), original)
        (self.cwd / "new.svg").write_bytes(b"<svg></svg>")
        editor.press(ctrl("s"))
        editor.quit()
        with ZipFile(self.cwd / "book.pdf") as archive:
            self.assertEqual(archive.read("plot.svg"), b"<svg/>")
            self.assertEqual(archive.read("new.svg"), b"<svg></svg>")
            self.assertEqual(archive.read("figurenames.dat"), b"plot.svg\nnew.svg\n")
