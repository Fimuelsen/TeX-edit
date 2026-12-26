# TeX-edit - A TeX Editor in Your Terminal
TeX-edit is a quick and dirty terminal based TeX editor for Linux. It is tested to work on Ubuntu.

## How to use
To open a TeX-edit compatible pdf file with the TeX-editor, open a terminal and do 
```
TeX-edit filename.pdf
```
TeX-edit creates a missing document from the standard template. If it cannot
read `main.tex` from an existing document, it stops before opening the editor
so an empty buffer cannot replace your source.

Quote paths containing spaces in the terminal, for example

```sh
TeX-edit "Class notes/Week 1.pdf"
```

If you start TeX-edit without a filename, Ctrl+S asks where to save. Type the
path directly, without shell quotes. If a regular file already exists there,
press **y** or **Y** to replace the entire file, including its embedded source
and figures. Enter, Escape or any other key cancels the save and keeps your
draft open. Press Ctrl+S again to choose a different name. Subsequent saves
update the named document without asking again.

To extract a pure PDF file from a TeX-edit-pdf file do 
```
TeX-edit-extractPDF filename.pdf
```
To recompile a TeX-edit-pdf file without opening the TeX-editor do 
```
TeX-edit-compile filename.pdf
```
To make a TeX-edit compatible pdf file out of a 'main.tex' and a 'main.pdf' file in the working directory do 
```
TeX-edit-make filename.pdf
```

### Commands

Press **F1** or **Ctrl+T ?** to open the shortcut list. Use the arrow keys,
Page Up/Down or Home/End to scroll, and Esc to return to the document.
For a two-key shortcut such as **Ctrl+T S**, press Ctrl+T, release both
keys, then press S. Either case works. Esc cancels the prefix.

#### Documents

| Shortcut | Action |
| --- | --- |
| Ctrl+S | Save and compile |
| Ctrl+T S | Save As, carrying over embedded figures and switching to the new file on success |
| Ctrl+O | Open the saved PDF in the default viewer |
| Ctrl+E | Recompile the saved source |
| Ctrl+L | View the saved compiler log |
| Ctrl+T E | Export a standalone PDF from the saved source, e.g. `note(PDF-only).pdf` |
| Ctrl+K | Create an SVG, insert its `\includesvg` command and open it in Inkscape |
| Ctrl+Q | Quit. If there are unsaved changes, press Y to discard them. Any other key cancels |
| Ctrl+T Q | **Quit immediately and discard unsaved changes without a prompt** |

Save a new file before viewing, recompiling, reading the log or exporting.
These commands leave later edits in the editor. Save As and export ask
before overwriting an existing file.

#### Editing and navigation

| Shortcut | Action |
| --- | --- |
| Ctrl+Z | Undo |
| Ctrl+Y or Ctrl+Shift+Z | Redo |
| Ctrl+A | Select all |
| Esc or Ctrl+D | Clear the selection |
| Ctrl+C / Ctrl+X / Ctrl+V | Copy / cut / paste |
| Backspace or Ctrl+H / Delete | Delete the selection, or one character backward / forward |
| Shift+Arrows | Extend the selection |
| Ctrl+Left / Right | Move by word |
| Ctrl+Shift+Left / Right | Select by word |
| Ctrl+Up / Down | Swap the current line with its neighbour |
| Home / End | Move to the start / end of the line |
| Page Up / Down | Move by page |
| Ctrl+G | Go to a line, counting from 1 |
| Ctrl+T C / Ctrl+T U | Comment / uncomment lines |
| Ctrl+/ | Toggle comments |
| Tab | Indent selected lines, otherwise autocomplete or insert a tab |
| Shift+Tab | Remove one leading tab or up to four spaces |

**Terminal support.** Some terminals send the same code for Ctrl+Shift+Z and
Ctrl+Z. Use Ctrl+Y for reliable redo. TeX-edit also accepts distinct redo
keys from terminals supporting CSI-u or xterm modifyOtherKeys. If Ctrl+/
is unavailable, use Ctrl+T C and Ctrl+T U.

**History.** Continuous typing in a word forms one undo step. A paste, cut,
completion, line swap, block edit, environment rename or replacement session
also takes one step, including any mirrored edits. Undo and redo restore the
cursor and selection. Saving marks the current history position as clean.
Making a new edit after undo clears the redo branch. History lasts for this
editing session. Undo leaves saved files, external figures and the clipboard
alone.

Copy preserves the exact selection. Cut only removes it after a successful
copy. Paste inserts literal text, preserving tabs, blank lines and line breaks
(LF, CRLF or CR). A pasted tab never triggers autocomplete.

Line commands operate on the selected lines or the current line. A selection
ending at column zero excludes that last line. Comment inserts `% ` after
indentation. Uncomment removes one comment layer. Toggle removes a layer
if all selected lines are commented, otherwise it adds one to every line.
Tab indents with a literal tab, displayed as one space.

#### Find and replace

| Shortcut | Action |
| --- | --- |
| Ctrl+F | Find as you type |
| F3 / Shift+F3 | Next / previous match, wrapping at the ends |
| Ctrl+R | Find and replace, or switch modes while searching |

Search is literal and case-sensitive. Matches stay within one line and
respect Unicode character boundaries. Use Up/Down to preview matches,
Enter to select one or Esc to restore the previous cursor, selection and
view. During input, undo and redo apply to the active search field.

For replacement, enter the search text, press Enter, type the replacement
and press Enter again. Tab switches fields. Leave the replacement empty to
delete matches. Press Y to replace, N to skip, A to replace all remaining
matches, or Esc to stop. Confirmed edits are kept until you undo them.

#### LaTeX

| Shortcut | Action |
| --- | --- |
| Ctrl+B / Ctrl+U / Ctrl+T I | Wrap with `\textbf{}` / `\underline{}` / `\textit{}` |
| Ctrl+T M / Ctrl+T D | Toggle inline `\(…\)` / display `\[…\]` math |
| Ctrl+T B | Prompt for an environment, surround the selection and indent the body |
| Ctrl+T J | Jump to the matching `\end` or back to `\begin` |
| Ctrl+T R | Rename both ends of the innermost matching environment |
| Ctrl+T L / Ctrl+T F / Ctrl+T A | Insert `\label{}` / `\ref{}` / `\cite{}` |

With no selection, a wrapper places the cursor inside its empty argument.
With a selection, the enclosed text stays selected. Repeat a math shortcut
to remove its delimiters. Environment commands use the same LaTeX tokens
as highlighting, so commented examples and literal text are ignored.

#### Reserved shortcuts

F1 also shows planned commands. Reserved keys leave the document unchanged.

| Shortcut | Planned action |
| --- | --- |
| Ctrl+P / Ctrl+N / Ctrl+W | Command palette / new / close document |
| Ctrl+T O / Ctrl+T X | Open document / export source |
| Ctrl+Backspace / Ctrl+Delete | Delete previous / next word |
| Ctrl+Home / Ctrl+End | Move to document start / end |
| Shift+Home / Shift+End | Select to line start / end |
| Ctrl+Shift+Home / Ctrl+Shift+End | Select to document start / end |
| Ctrl+T W / Ctrl+T G | Spelling settings / language |
| F7 / Shift+F7 | Spellcheck / change language |
| F8 / Shift+F8 | Next / previous spelling error |
| F2 / F4 / F5 / F6 | Rename symbol / diagnostics / build / viewer |
| F9 / F10 / F11 / F12 | Outline / command menu / distraction-free editing / go to definition |

### Word navigation
The first step matters when the cursor is one character from a word boundary.
In these examples, `|` marks the cursor.

| Shortcut | Before | After |
| --- | --- | --- |
| Ctrl+Right | `o\|ne two` | `one\| two` |
| Ctrl+Right | `on\|e two` | `one two\|` |
| Ctrl+Left | `one tw\|o` | `one \|two` |
| Ctrl+Left | `one t\|wo` | `\|one two` |

Both shortcuts skip runs of spaces. At the end of a line, Ctrl+Right can
continue onto the next line. At the start of a line, Ctrl+Left can continue
onto the previous line.

## Features
TeX-edit comes with autocomplete and syntax highlighting to speed up your typesetting and 
reduce the time spent debugging.

### UTF-8 editing

Use a UTF-8 terminal. Type or paste text such as **æøå ÆØÅ**, **café** or
**東京** directly. TeX-edit keeps the original UTF-8 bytes in `main.tex`.
It leaves existing TeX commands such as `{\ae}` unchanged.

Left, Right, Backspace, Delete and Shift selection operate on whole grapheme
clusters. For example, a letter with a combining accent takes one step.
Vertical movement and scrolling use terminal columns. Most CJK characters
take two columns. Some terminals display emoji sequences differently.

The editor still uses pdfLaTeX. The document's packages and fonts determine
which characters appear in the PDF. If pdfLaTeX rejects `π`, Ctrl-S and
Ctrl-E can report `pdfLaTeX: unsupported π (U+03C0) on line 4.` Use Ctrl-L
to inspect the saved log. For a mathematical pi, write `\pi` in math mode.
A successful save preserves the source even if the PDF omits a character.

### Autocomplete

Type a backslash and at least two letters. The message bar shows a suggestion
when one is available. With no selection, Tab checks the command at the current cursor and inserts
the remaining text. With no match it inserts a literal tab. For example, type
`\xr` and press Tab to get `\xrightarrow{}` with the cursor inside the braces.
If an argument already follows the prefix, Tab completes just the name.

![Arrow completion](example1.svg)

Type `\be` and press Tab to insert a matching `\begin{}` and `\end{}`.
Typing or deleting characters inside the opening name updates its closing
name, including when environments with the same name are nested. The editor
checks the pair before editing and leaves the closing name alone when it
encounters mismatched or incomplete boundaries. It expects literal names
with braces on the same line as the command. Matching and completion skip
comments, inline `\verb` text and `verbatim` or `verbatim*` contents.

![Environment completion](example2.svg)

### Custom commands

TeX-edit indexes common declarations in `main.tex` as you edit. For example,
after adding `\newcommand{\myvector}[1]{\mathbf{#1}}`, typing `\myv` and pressing
Tab completes the name `\myvector`. This also works for `\renewcommand`,
`\providecommand`, `\DeclareMathOperator`, `\def` and `\NewDocumentCommand`.
The index covers the whole document. It does not evaluate macro expansions,
scope, conditional branches, or imported files.

For personal snippets, create `~/.config/TeX-edit/commands` (or
`$XDG_CONFIG_HOME/TeX-edit/commands` if set) before launching the editor.
Use one command per line, with an optional leading backslash. For example,

```text
# Complete the name only
myvector
# Insert two arguments and place the cursor inside the first
myfraction{|}{}
```

Names use ASCII letters. The optional suffix accepts printable ASCII and
one `|` cursor marker. Tab checks personal snippets first, then document definitions,
then built-in templates.
These settings stay on your machine and do not define macros for LaTeX.

### Highlighting and diagnostics

Recognized commands, including `\emph`, `\includegraphics` and `\includesvg`,
appear in cyan outside math. Inline math (`$...$` or `\(...\)`) and display
math (`$$...$$` or `\[...\]`) are green, including the delimiters. Highlighting
continues across lines until the matching delimiter.

The bodies of `equation`, `align`, `alignat`, `flalign`, `gather`, `multline` and
`eqnarray` are green, including their starred variants. The same applies to
`math` and `displaymath`. Each matching `\end{...}` restores the surrounding
highlighting, even when environments are nested.

Comments are dimmed. Commands missing from the index use the ordinary text
color. A recognized package command may still need a `\usepackage` declaration.

When pdfLaTeX reports an undefined control sequence, TeX-edit marks the command
red if the log context matches the source line through that command. Truncated
or indirect diagnostics may appear only in the log. Ctrl-L opens the saved
log. Editing clears the marks, and Ctrl-S refreshes them. Ctrl-E compiles the
saved file, so it only updates marks when there are no unsaved changes.

## Saving embedded figures

Add `\usepackage{svg}` to your preamble. Press Ctrl-K and enter a local
filename such as `plot.svg` or `Plot 1_v-2.svg`. TeX-edit creates the figure
in the current directory and inserts the matching `\includesvg{...}` command.

Use a name of up to 255 characters including the `.svg` extension. Uppercase
and lowercase English letters, digits, dots, underscores, hyphens and internal
spaces are allowed. Leave out directory paths. The name cannot start with a
hyphen or space, consist solely of dots before the extension, or have a space
immediately before the extension. TeX-edit uses lowercase `.svg` for newly
created files, matching Inkscape's export behaviour.

If a name is invalid, the prompt explains the problem and keeps your entry
editable. For example, if you entered `plot`, append `.svg` and press Enter
again. Escape cancels without changing the document.

Save As and PDF export rely on the updated `TeX-edit-compile` and
`TeX-edit-extractPDF` helpers. Update the editor and its tools together. For an existing installation, run
the following from the repository root.

```sh
make
sudo install -m 755 TeX-edit tools/TeX-edit-compile tools/TeX-edit-make tools/TeX-edit-extractPDF /usr/local/bin/
```

Each save preserves embedded SVGs, including those absent from the figure
list. If a previous version already lost a figure, restore it from an earlier
document or a separate copy of the SVG.

## Running the regression tests

Run `make test` from the repository root. You can run the tests before installing
TeX-edit. On Ubuntu, install the build and test dependencies with

```sh
sudo apt-get update
sudo apt-get install --no-install-recommends \
  make g++ libutf8proc-dev python3 xauth xsel xvfb zip unzip poppler-utils \
  texlive-latex-extra texlive-pictures
make test
```

GitHub Actions runs the same command on pushes and pull requests. To run
individual groups of regression tests, use

```sh
python3 -B -m unittest -v tests.test_editor tests.test_utf8
python3 -B -m unittest -v tests.test_completion tests.test_shortcuts
python3 -B -m unittest -v tests.test_documents
python3 -B -m unittest -v tests.test_known_bugs
```

### Test environment

The Python 3.8+ standard library drives the compiled editor through a
pseudo-terminal. Tests send key sequences and check the screen, cursor, status
messages and saved files. The clipboard tests use private Xvfb displays.
The tests record calls to Inkscape and the PDF viewer without opening windows.

Each test runs in a temporary directory. The test build redirects the hard-coded
installation and working paths in temporary copies of the editor and shell
tools. It uses the bundled template and merger, real ZIP tools and pdfLaTeX
with shell escape disabled and interactive prompts suppressed. The document
tests check both views of the same file with `pdftotext` and Python's
`zipfile`, then reopen and edit a saved document.

### Testing `TeX-edit-make` with minimal inputs

With only `main.tex` and `main.pdf`, `TeX-edit-make` can create a valid document
and return status 1 when cleaning up absent optional files. That test accepts
either 0 or 1 and verifies the PDF text and embedded source.

## Installing
Run setup.sh to compile the source code and setup the necessary system files. 
```
sudo bash setup.sh
```

### Make Dependencies 
Install a C++17 compiler and the utf8proc development headers before running setup.
``` 
sudo apt install g++ libutf8proc-dev
```

### Runtime Dependencies
- pdflatex (pdfTeX 3.14159265-2.6-1.40.20 (TeX Live 2019/Debian) kpathsea version 6.3.1)
- zip 
- python3 (version 3.8.5)
- xsel for X11 clipboard copy and paste (version 1.2.0 by Conrad Parker)
- touch

## License
THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
IN NO EVENT SHALL THE AUTHORS BE LIABLE FOR ANY CLAIM, DAMAGES OR
OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
OTHER DEALINGS IN THE SOFTWARE.

