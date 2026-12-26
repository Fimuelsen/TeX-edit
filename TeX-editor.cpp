/*
 * TeX-edit opens a PDF as a ZIP archive and edits its main.tex in memory.
 * The main loop reads a key, updates the document and redraws the terminal.
 * On Ctrl-S, TeX-edit-compile builds a new PDF with the edited source inside.
 */

/*** includes ***/

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>

#include "utf8.h"

/*** defines ***/

#define TEX_EDITOR_VERSION "0.0.1"

// The low five bits of an ASCII letter give its control code (Ctrl-J is LF).
#define CTRL_KEY(k) ((k) & 0x1f)

// Printable keys carry a Unicode scalar. Keep escape sequences outside
// that range so a character such as U+03E8 cannot act as an arrow key.
enum editorKey {
  BACKSPACE = 127,
  ARROW_LEFT = 0x110000,
  ARROW_RIGHT,
  ARROW_UP,
  ARROW_DOWN,
  PAGE_UP,
  PAGE_DOWN,
  HOME_KEY,
  END_KEY,
  DEL_KEY,
  CTRL_ARROW_LEFT,
  CTRL_ARROW_RIGHT,
  CTRL_ARROW_UP,
  CTRL_ARROW_DOWN,
  SHIFT_ARROW_LEFT,
  SHIFT_ARROW_RIGHT,
  SHIFT_ARROW_UP,
  SHIFT_ARROW_DOWN,
  CTRL_SHIFT_ARROW_LEFT,
  CTRL_SHIFT_ARROW_RIGHT,
  INVALID_UTF8
};

enum editorHighlight {
  HL_NORMAL   = 0,
  HL_ERROR   = 1,
  HL_MATH     = 2,
  HL_COMMAND  = 3,
  HL_BRACKET  = 4,
  HL_ARGUMENT = 5,
  HL_ALIGN    = 6
};

/*** data ***/

// Each row owns the source bytes for one line, excluding its line ending.
// editorUpdateRow() expands tabs into render and assigns a syntax category
// in hl to each rendered position. Saving always uses the original chars.
typedef struct erow {
  int idx;
  int size;   // Source length in bytes.
  int rsize;  // Render length in bytes, independent of display width.
  char *chars;
  char *render;
  unsigned char *hl;
  int hl_multiline_math;  // Open math modes inherited by the next row.
} erow;

struct snipp {
  char ** search_words;
  char ** output_words;
  int canAutoComplete;
  int idword;  // Index of the first matching command in both tables.
  int idchr;   // Number of command bytes already typed after the backslash.
  int number_of_words;
};

struct editorConfig {
  // Positions are zero-based. cy == numrows is the empty line past EOF.
  int cx, cy;  // Byte offset within the source line and its row index.
  int rx;      // Cursor column in terminal cells.
  int rowoff;  // First visible document row.
  int coloff;  // First visible rendered column.
  int screenrows;  // Text area, excluding the status and message bars.
  int screencols;
  int numrows;
  size_t rowCapacity;
  erow *row;
  int dirty;       // Nonzero after edits. Loading or saving resets it.
  char *filename;  // Path to the combined PDF, or NULL until the first save.
  char statusmsg[512];
  time_t statusmsg_time;
  struct termios orig_termios;
};

struct editorConfig E;

// A selection is the half-open range between the anchor and the cursor.
// Both endpoints are byte offsets on complete grapheme boundaries.
struct Position {
  int row, byte;
};

static Position anchor;
static bool selecting;

/*** prototypes ***/

void editorProcessKeypress(int c);
void editorSetStatusMessage(const char *fmt, ...);
void editorRefreshScreen();
char *editorPrompt(const char *prompt, const char *(*validate)(const char *) = NULL);
void editorInsertChar(int c);
void editorMoveCursor(int key);
void clearHighlight();

/*** terminal ***/

void die(const char *s) {
  write(STDOUT_FILENO, "\x1b[2J", 4);
  write(STDOUT_FILENO, "\x1b[H", 3);

  perror(s);
  exit(1);
}

void disableRawMode() {
  if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &E.orig_termios) == -1) {
    die("tcsetattr");
  }
}

void enableRawMode() {
  if (tcgetattr(STDIN_FILENO, &E.orig_termios) == -1) {
    die("tcgetattr");
  }
  atexit(disableRawMode);

  // Let the editor handle shortcuts such as Ctrl-C and Ctrl-S itself.
  struct termios raw = E.orig_termios;
  raw.c_iflag &= ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
  raw.c_oflag &= ~(OPOST);
  raw.c_cflag |= (CS8);
  raw.c_lflag &= ~(ECHO | ICANON | IEXTEN | ISIG);
  // Wait through timeouts between UTF-8 bytes. Only escape sequences
  // time out after 0.1 seconds so a lone Escape can cancel a prompt.
  raw.c_cc[VMIN] = 0;
  raw.c_cc[VTIME] = 1;

 if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) == -1) {
   die("tcsetattr");
 }
}

static unsigned char readByte() {
  unsigned char byte;
  while (true) {
    ssize_t n = read(STDIN_FILENO, &byte, 1);
    if (n == 1) break;
    if (n < 0 && errno != EAGAIN && errno != EINTR) die("read");
  }
  return byte;
}

int editorReadKey() {
  static int pending = -1;
  int c = pending >= 0 ? pending : readByte();
  pending = -1;
  if (c >= 128) {
    if (c < 0xc2 || c > 0xf4) return INVALID_UTF8;
    int len = c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
    char bytes[4] = {(char)c};
    for (int i = 1; i < len; ++i) {
      int byte = readByte();
      if ((byte & 0xc0) != 0x80) {
        pending = byte;  // A malformed prefix must not consume the next key.
        return INVALID_UTF8;
      }
      bytes[i] = (char)byte;
    }
    int32_t cp;
    if (utf8::decode(bytes, len, &cp) != len) return INVALID_UTF8;
    return cp;
  }

  if (c == '\x1b') {
    char seq[5];

    if (read(STDIN_FILENO, &seq[0], 1) != 1) return '\x1b';
    if (read(STDIN_FILENO, &seq[1], 1) != 1) return '\x1b';

    if (seq[0] == '[') {
      if (seq[1] >= '0' && seq[1] <= '9') {
        if (read(STDIN_FILENO, &seq[2], 1) != 1) return '\x1b';
        // In sequences like ESC [ 1 ; 5 C, the modifier precedes the
        // direction letter. 2 means Shift, 5 means Ctrl and 6 means both.
        if (seq[2] == ';') {
          if (read(STDIN_FILENO, &seq[3], 1) != 1) return '\x1b';
          if (seq[3] == '5') {
            if (read(STDIN_FILENO, &seq[4], 1) != 1) return '\x1b';
            switch (seq[4]) {
              case 'A': return CTRL_ARROW_UP;
              case 'B': return CTRL_ARROW_DOWN;
              case 'C': return CTRL_ARROW_RIGHT;
              case 'D': return CTRL_ARROW_LEFT;
            }
          }
          if (seq[3] == '2') {
            if (read(STDIN_FILENO, &seq[4], 1) != 1) return '\x1b';
            switch (seq[4]) {
              case 'A': return SHIFT_ARROW_UP;
              case 'B': return SHIFT_ARROW_DOWN;
              case 'C': return SHIFT_ARROW_RIGHT;
              case 'D': return SHIFT_ARROW_LEFT;
            }
          }
          if (seq[3] == '6') {
            if (read(STDIN_FILENO, &seq[4], 1) != 1) return '\x1b';
            switch (seq[4]) {
              case 'A': return ARROW_UP;
              case 'B': return ARROW_DOWN;
              case 'C': return CTRL_SHIFT_ARROW_RIGHT;
              case 'D': return CTRL_SHIFT_ARROW_LEFT;
            }
          }
        }
        if (seq[2] == '~') {
          switch (seq[1]) {
            case '1': return HOME_KEY;
            case '3': return DEL_KEY;
            case '4': return END_KEY;
            case '5': return PAGE_UP;
            case '6': return PAGE_DOWN;
            case '7': return HOME_KEY;
            case '8': return END_KEY;
          }
        }
      } else {
        switch (seq[1]) {
          case 'A': return ARROW_UP;
          case 'B': return ARROW_DOWN;
          case 'C': return ARROW_RIGHT;
          case 'D': return ARROW_LEFT;
          case 'H': return HOME_KEY;
          case 'F': return END_KEY;
        }
      }
    } else if (seq[0] == 'O') {
      switch (seq[1]) {
        case 'H': return HOME_KEY;
        case 'F': return END_KEY;
      }
    }

    return '\x1b';
  } else {
    return c;
  }
}

int getWindowSize(int *rows, int *cols) {
  struct winsize ws;
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == -1 || ws.ws_col == 0) {
    return -1;
  } else {
    *cols = ws.ws_col;
    *rows = ws.ws_row;
    return 0;
  }
}

/*** text selection ***/

void clearHighlight() {
  selecting = false;
}

static bool before(Position a, Position b) {
  return a.row < b.row || (a.row == b.row && a.byte < b.byte);
}

static bool selection(Position &start, Position &end) {
  if (!selecting || (anchor.row == E.cy && anchor.byte == E.cx)) return false;
  Position cursor = {E.cy, E.cx};
  bool forward = before(anchor, cursor);
  start = forward ? anchor : cursor;
  end = forward ? cursor : anchor;
  return true;
}

static bool highlightMark(int row, int byte) {
  Position start, end, here = {row, byte};
  return selection(start, end) && !before(here, start) && before(here, end);
}

/*** snippets and auto-complete ***/

// Add each name and expansion at the same index and update number_of_words.
// Order matters because detectSnippet takes the first prefix match.
// Each output is a sequence of keystrokes. For example, "frac{}{}\x12\x12\x12"
// types both arguments and moves left three times (Ctrl-R) into the numerator.

char * key_commands_search_words[] = {(char*)"Delta", (char*)"Gamma", (char*)"Lambda", (char*)"Omega", (char*)"Phi", (char*)"Pi", (char*)"Psi", (char*)"Sigma", (char*)"Theta", (char*)"Upsilon", (char*)"Xi", (char*)"alpha", (char*)"bar", (char*)"begin", (char*)"beta", (char*)"bigbreak", (char*)"bigcap", (char*)"bigcup", (char*)"bigsqcup", (char*)"cap", (char*)"cdot", (char*)"chi", (char*)"cos", (char*)"cup", (char*)"ddot", (char*)"delta", (char*)"dot", (char*)"emptyset", (char*)"end", (char*)"eta", (char*)"exists", (char*)"forall", (char*)"frac", (char*)"gamma", (char*)"geq", (char*)"hat", (char*)"iiiint", (char*)"iiint", (char*)"iint", (char*)"infty", (char*)"int", (char*)"iota", (char*)"kappa", (char*)"lambda", (char*)"land", (char*)"langle", (char*)"left", (char*)"leq", (char*)"lim", (char*)"limits", (char*)"lor", (char*)"mathbb", (char*)"mathcal", (char*)"mathnormal", (char*)"mathrm", (char*)"mp", (char*)"mu", (char*)"noindent", (char*)"not", (char*)"nu", (char*)"omega", (char*)"overline", (char*)"phi", (char*)"pi", (char*)"pm", (char*)"prod", (char*)"psi", (char*)"quad", (char*)"rangle", (char*)"rho", (char*)"right", (char*)"setminus", (char*)"sigma", (char*)"sin", (char*)"sqcup", (char*)"subseteq", (char*)"subsetneq", (char*)"sum", (char*)"supseteq", (char*)"supsetneq", (char*)"tau", (char*)"text", (char*)"textbf", (char*)"textit", (char*)"theta", (char*)"tilde", (char*)"times", (char*)"upsilon", (char*)"varepsilon", (char*)"varphi", (char*)"vec", (char*)"xi", (char*)"zeta", (char*)"in", (char*)"to", (char*)"iff", (char*)"ldots", (char*)"section", (char*)"documentclass", (char*)"usepackage", (char*)"newtheorem", (char*)"pagestyle", (char*)"fancyhf", (char*)"rhead", (char*)"lhead", (char*)"rfoot", (char*)"today", (char*)"thepage", (char*)"theoremstyle", (char*)"unlhd", (char*)"cong", (char*)"circ", (char*)"mapsto", (char*)"vline", (char*)"item", (char*)"sup", (char*)"inf", (char*)"widehat", (char*)"widetilde", (char*)",", (char*)"xrightarrow", (char*)"oplus", (char*)"otimes", (char*)"bigoplus", (char*)"bigotimes", (char*)"bigwedge", (char*)"arrow", (char*)"sim", (char*)"simeq", (char*)"choose", (char*)"title", (char*)"author", (char*)"maketitle", (char*)"geometry",  (char*)"bibitem",  (char*)"cdots",  (char*)"dots",  (char*)"bullet",  (char*)"subsection",  (char*)"wedge",  (char*)"partial",  (char*)"mathfrak",  (char*)"nabla", (char*)"label", (char*)"ref", (char*)"cite", (char*)"sqrt", (char*)"newenvironment", (char*)"renewcommand", (char*)"innerexercise", (char*)"theinnerexercise", (char*)"endinnerexercise", (char*)"log", (char*)"equiv", NULL };

char * key_commands_output_words[] = {(char*)"Delta", (char*)"Gamma", (char*)"Lambda", (char*)"Omega", (char*)"Phi", (char*)"Pi", (char*)"Psi", (char*)"Sigma", (char*)"Theta", (char*)"Upsilon", (char*)"Xi", (char*)"alpha", (char*)"bar{}\x12", (char*)"begin{}\r \r\\end{}\x12\x12\x12\x12\x12\x12\x12\x12\x12\x12", (char*)"beta", (char*)"bigbreak", (char*)"bigcap", (char*)"bigcup", (char*)"bigsqcup", (char*)"cap", (char*)"cdot", (char*)"chi", (char*)"cos", (char*)"cup", (char*)"ddot", (char*)"delta", (char*)"dot", (char*)"emptyset", (char*)"end{}\x12", (char*)"eta", (char*)"exists", (char*)"forall", (char*)"frac{}{}\x12\x12\x12", (char*)"gamma", (char*)"geq", (char*)"hat{}\x12", (char*)"iiiint", (char*)"iiint", (char*)"iint", (char*)"infty", (char*)"int", (char*)"iota", (char*)"kappa", (char*)"lambda", (char*)"land", (char*)"langle", (char*)"left", (char*)"leq", (char*)"lim", (char*)"limits", (char*)"lor", (char*)"mathbb{}\x12", (char*)"mathcal{}\x12", (char*)"mathnormal{}\x12", (char*)"mathrm{}\x12", (char*)"mp", (char*)"mu", (char*)"noindent", (char*)"not", (char*)"nu", (char*)"omega", (char*)"overline{}\x12", (char*)"phi", (char*)"pi", (char*)"pm", (char*)"prod", (char*)"psi", (char*)"quad", (char*)"rangle", (char*)"rho", (char*)"right", (char*)"setminus", (char*)"sigma", (char*)"sin", (char*)"sqcup", (char*)"subseteq", (char*)"subsetneq", (char*)"sum", (char*)"supseteq", (char*)"supsetneq", (char*)"tau", (char*)"text{}\x12", (char*)"textbf{}\x12", (char*)"textit{}\x12", (char*)"theta", (char*)"tilde{}", (char*)"times", (char*)"upsilon", (char*)"varepsilon", (char*)"varphi", (char*)"vec{}\x12", (char*)"xi", (char*)"zeta",(char*)"in", (char*)"to", (char*)"iff", (char*)"ldots", (char*)"section",  (char*)"documentclass{}", (char*)"usepackage{}", (char*)"newtheorem{}", (char*)"pagestyle{}", (char*)"fancyhf{}", (char*)"rhead{}", (char*)"lhead{}", (char*)"rfoot{}", (char*)"today", (char*)"thepage", (char*)"theoremstyle{}", (char*)"unlhd",  (char*)"cong", (char*)"circ", (char*)"mapsto", (char*)"vline", (char*)"item", (char*)"sup", (char*)"inf", (char*)"widehat{}", (char*)"widetilde{}", (char*)",", (char*)"xrightarrow{}\x12", (char*)"oplus", (char*)"otimes", (char*)"bigoplus", (char*)"bigotimes", (char*)"bigwedge", (char*)"arrow{}{}\x12\x12\x12", (char*)"sim", (char*)"simeq", (char*)"choose", (char*)"title{}\x12", (char*)"author{}\x12", (char*)"maketitle", (char*)"geometry",  (char*)"bibitem{}\x12",  (char*)"cdots",  (char*)"dots", (char*)"bullet",  (char*)"subsection{}\x12",  (char*)"wedge",  (char*)"partial", (char*)"mathfrak{}\x12",  (char*)"nabla", (char*)"label{}\x12", (char*)"ref{}\x12", (char*)"cite{}\x12", (char*)"sqrt{}\x12", (char*)"newenvironment{}\x12", (char*)"renewcommand", (char*)"innerexercise", (char*)"theinnerexercise{}\x12", (char*)"endinnerexercise", (char*)"log", (char*)"equiv", NULL };



struct snipp key_commands = {
  key_commands_search_words,
  key_commands_output_words,
  0,
  0,
  0,
  154, //number of commands.
};

int is_separator(int c) {
  return isspace((unsigned char)c) || c == '\0' || strchr(",.()+-/=~%<>[];", c) != NULL;
}

int is_end_of_word(int c){
  return isspace((unsigned char)c) || c == '\0' || strchr("\\_.,()+-/*=^|~%<>[]:;!$&{}/?", c) != NULL;
}

// Work from a copy of the match. Each simulated keystroke can run
// detectSnippet again and change the global match while we expand it.
void autoComplete(snipp snippet){
  for (size_t i = snippet.idchr; i < strlen(snippet.output_words[snippet.idword]); i++) {
    editorProcessKeypress(snippet.output_words[snippet.idword][i]);
  }
  key_commands.canAutoComplete = 0;
  E.statusmsg_time = time(NULL) - 5;
}

void detectSnippet() {
  key_commands.canAutoComplete = 0;
  // Expire the previous suggestion immediately using the message bar timeout.
  E.statusmsg_time = time(NULL) - 5;
  if (E.cx == 0 || E.cy >= E.numrows) return;
  erow *row = &E.row[E.cy];
  int i = E.cx;

  int len_of_word = 0;

  while (i > 0) {
    i -= 1;
    if (is_end_of_word(row->render[i])) {
      break;
    } else {
      len_of_word++;
    }
  }

  // Offer completion at a word boundary after a backslash and at least
  // two command characters. The backslash is already in the document.
  if (row->render[i] == '\\' && len_of_word > 1 && (is_end_of_word(row->render[E.cx]) || E.cx == row->size)) {
    int found_word = 0;
    int j = 0;
    while(found_word == 0 && j < key_commands.number_of_words) {
      found_word = 1;
      for (int k = 1; k < len_of_word+1; k++) {
        if (row->render[k+i] != key_commands.search_words[j][k-1]) {
          found_word = 0;
          break;
        }
      }
      j++;
    }
    if (found_word) {
      editorSetStatusMessage("Press tab to autocomplete: %s ",key_commands.output_words[j-1]);
      key_commands.canAutoComplete = 1;
      key_commands.idword = j-1;
      key_commands.idchr = len_of_word;
    }
  }
}

/*** syntax highlighting ***/

// Walk backwards so the length of a possible command is known when we
// reach its backslash. Unknown command names override the syntax colour.
void spellRowCheck(erow* row) {
  int i = row->size;

  int len_of_word = 1;
  while (i > 0) {
    i -= 1;
    if (is_end_of_word(row->render[i]) || i == 0) {
      if (row->render[i] == '\\') {
        if (row->render[i+1] == '{' || row->render[i+1] == '}' ||
        (row->render[i+1] == '\\' && !(row->render[i+1] == '\\' && (i > 0 && row->render[i-1] == '\\'))) ||
        (i > 0 && row->render[i-1] == '\\' && !(row->render[i+1] == '\\' && (i > 0 && row->render[i-1] == '\\'))) ) {
      } else {
          int found_word = 0;
          int j = 0;
          while(found_word == 0 && j < key_commands.number_of_words) {
            found_word = 1;
            int k = 1;
            while (!is_end_of_word(row->render[i+k]) && i+k < row->size) {
              if (row->render[k+i] != key_commands.search_words[j][k-1]) {
                found_word = 0;
                break;
              }
              k++;
            }
            // A prefix like \xr is valid while the cursor is still at its
            // end. Once the cursor moves away, require a complete name.
            if (key_commands.search_words[j][k-1] != '\0' && (i+k != E.cx || row != &E.row[E.cy])) {
              found_word = 0;
            }
            j++;
          }
          if (!found_word) {
            for (int k = 0; k < len_of_word; k++) {
              row->hl[i + k] = HL_ERROR;
            }
          }
        }
      }
      len_of_word = 1;
    } else {
      len_of_word++;
    }
  }
}

void spellCheck() {
  for (int i = 0; i < E.numrows; i++) {
    spellRowCheck(&E.row[i]);
  }
}

int is_end_of_command(int c) {
  return isspace((unsigned char)c) || c == '\0' || strchr("_{}()[]%", c) != NULL;
}

int is_bracket(int c) {
    return strchr("[]{}&", c) != NULL;
}

static void highlightRow(erow *row) {
  row->hl = (unsigned char*)realloc(row->hl, row->rsize);
  if (row->rsize) memset(row->hl, HL_NORMAL, row->rsize);

  int in_mathmode = 0;
  int in_displaymode = 0;
  int in_command = 0;
  int in_curly_bracket = 0;
  int in_align = 0;
  int in_align_star = 0;
  // The previous row stores the product of the primes for its open modes.
  // Each divides the product exactly when its mode continues on this row.
  // 2 = align, 3 = align*, 5 = inline math ($), 7 = display math ($$).
  if (row->idx > 0) {
    if (E.row[row->idx - 1].hl_multiline_math % 2 == 0) {
      in_align = 1;
    }
    if (E.row[row->idx - 1].hl_multiline_math % 3 == 0) {
      in_align_star = 1;
    }
    if (E.row[row->idx - 1].hl_multiline_math % 5 == 0) {
      in_mathmode = 1;
    }
    if (E.row[row->idx - 1].hl_multiline_math % 7 == 0) {
      in_displaymode = 1;
    }
  }

  int i = 0;
  while (i < row->rsize) {
    char c = row->render[i];

    if (in_command) {
      if (is_end_of_command(c)) {
        in_command = 0;
      } else {
        row->hl[i] = HL_COMMAND;
      }
    } else if (!in_mathmode && c=='\\') {
      row->hl[i] = HL_COMMAND;
      in_command = 1;
      continue;
    }

    if (in_curly_bracket) {
      if (c == (char)'}') {
        in_curly_bracket -= 1;
      } else {
        row->hl[i] = HL_ARGUMENT;
      }
    } else if (!in_mathmode && c == (char)'{') {
      in_curly_bracket += 1;
    }

    if (in_align) {
      if ( i+10 < row->rsize ) {
        if (row->render[i] == '\\' && row->render[i+1] == 'e' && row->render[i+2] == 'n' &&
            row->render[i+3] == 'd' && row->render[i+4] == '{' && row->render[i+5] == 'a' &&
            row->render[i+6] == 'l' && row->render[i+7] == 'i' && row->render[i+8] == 'g' &&
            row->render[i+9] == 'n' && row->render[i+10] == '}') {
          in_align = 0;
          row->hl[i] = HL_COMMAND;
          row->hl[i+1] = HL_COMMAND;
          row->hl[i+2] = HL_COMMAND;
          row->hl[i+3] = HL_COMMAND;
          row->hl[i+4] = HL_BRACKET;
          row->hl[i+5] = HL_ARGUMENT;
          row->hl[i+6] = HL_ARGUMENT;
          row->hl[i+7] = HL_ARGUMENT;
          row->hl[i+8] = HL_ARGUMENT;
          row->hl[i+9] = HL_ARGUMENT;
          row->hl[i+10] = HL_BRACKET;
          i += 10;
          continue;
        } else {
          row->hl[i] = HL_ALIGN;
        }
      } else {
        /* Color the rest of the row*/
        row->hl[i] = HL_ALIGN;
      }
    } else {
      if (c == (char)'}' && i >= 12) {
        if (row->render[i-1] == 'n' && row->render[i-2] == 'g' && row->render[i-3] == 'i' &&
            row->render[i-4] == 'l' && row->render[i-5] == 'a' && row->render[i-6] == '{' &&
            row->render[i-7] == 'n' && row->render[i-8] == 'i' && row->render[i-9] == 'g' &&
            row->render[i-10] == 'e' && row->render[i-11] == 'b' && row->render[i-12] == (char)'\\') {
          in_align = 1;
        }
      }
    }

    if (in_align_star) {
      if ( i+11 < row->rsize ) {
        if (row->render[i] == '\\' && row->render[i+1] == 'e' && row->render[i+2] == 'n' &&
            row->render[i+3] == 'd' && row->render[i+4] == '{' && row->render[i+5] == 'a' &&
            row->render[i+6] == 'l' && row->render[i+7] == 'i' && row->render[i+8] == 'g' &&
            row->render[i+9] == 'n' && row->render[i+10] == '*' && row->render[i+11] == '}') {
          in_align_star = 0;
          row->hl[i] = HL_COMMAND;
          row->hl[i+1] = HL_COMMAND;
          row->hl[i+2] = HL_COMMAND;
          row->hl[i+3] = HL_COMMAND;
          row->hl[i+4] = HL_BRACKET;
          row->hl[i+5] = HL_ARGUMENT;
          row->hl[i+6] = HL_ARGUMENT;
          row->hl[i+7] = HL_ARGUMENT;
          row->hl[i+8] = HL_ARGUMENT;
          row->hl[i+9] = HL_ARGUMENT;
          row->hl[i+10] = HL_ARGUMENT;
          row->hl[i+11] = HL_BRACKET;
          i += 11;
          continue;
        } else {
          row->hl[i] = HL_ALIGN;
        }
      } else {
        /* Color the rest of the row*/
        row->hl[i] = HL_ALIGN;
      }
    } else {
      if (c == (char)'}' && i >= 13) {
        if (row->render[i-1] == '*' && row->render[i-2] == 'n' && row->render[i-3] == 'g' && row->render[i-4] == 'i' &&
            row->render[i-5] == 'l' && row->render[i-6] == 'a' && row->render[i-7] == '{' &&
            row->render[i-8] == 'n' && row->render[i-9] == 'i' && row->render[i-10] == 'g' &&
            row->render[i-11] == 'e' && row->render[i-12] == 'b' && row->render[i-13] == (char)'\\') {
          in_align_star = 1;
        }
      }
    }

    // Recognise $$ before testing for a single $. Inside display math
    // a lone unescaped dollar is highlighted as an error.
    if (in_displaymode) {
      row->hl[i] = HL_MATH;
      if (c == '\\' && i + 1 < row->rsize) {
        row->hl[i + 1] = HL_MATH;
        i++;
      } else if (c == (char)'$' && (i + 1 < row->rsize && row->render[i+1] == (char)'$')) {
        row->hl[i + 1] = HL_MATH;
        i++;
        in_displaymode = 0;
      } else if (c == (char)'$' && (i + 1 == row->rsize || row->render[i+1] != (char)'$')) {
        row->hl[i] = HL_ERROR;
      }
    } else {
      if (c==(char)'$' && (i + 1 < row->rsize && row->render[i+1] == (char)'$')) {
        if (i == 0 || row->render[i-1] != (char)'\\') {
          row->hl[i] = HL_MATH;
          row->hl[i+1] = HL_MATH;
          i++;
          in_displaymode = 1;
        }
      }
    }

    if (in_mathmode) {
      row->hl[i] = HL_MATH;
      if (c == '\\' && i + 1 < row->rsize) {
        row->hl[i + 1] = HL_MATH;
        i += 1;
      } else if (c == (char)'$') {
        in_mathmode = 0;
      }
    } else if (!in_displaymode){
      if (c==(char)'$' && (i == row->rsize || row->render[i+1] != (char)'$')) {
        if (i == 0 || (row->render[i-1] != (char)'\\' && row->render[i-1] != (char)'$')) {
          row->hl[i] = HL_MATH;
          in_mathmode = 1;
        }
      }
    }

    if (is_bracket(c)) {
      row->hl[i] = HL_BRACKET;
    }

    i++;
  }

  // Each inactive mode contributes 1 to the state carried to the next row.
  row->hl_multiline_math = (6 * in_displaymode + 1)* (4 * in_mathmode + 1)
                            * (1 * in_align + 1) * (2 * in_align_star + 1);
}

// A delimiter can change every following line. Walk forward without
// growing the call stack. Once the outgoing state is unchanged, the next
// row has the same input as before and its highlighting is still valid.
// Always process the entire edited range. Return the first untouched row
// so callers can restore command spelling colours only where needed.
static int editorUpdateSyntax(int start, int lastEdited = -1) {
  for (int i = start; i < E.numrows; ++i) {
    erow *row = &E.row[i];
    int previous = row->hl_multiline_math;
    highlightRow(row);
    if (i >= lastEdited && row->hl_multiline_math == previous) return i + 1;
  }
  return E.numrows;
}

int editorSyntaxToColor(int hl) {
  switch (hl) {
    case HL_ALIGN:
    case HL_MATH: return 32;
    case HL_BRACKET: return 35;
    case HL_COMMAND: return 36;
    case HL_ARGUMENT: return 33;
    case HL_ERROR: return 31;
    default: return 37;
  }
}

/*** row operations ***/

static int cursorColumn() {
  return E.cy < E.numrows ? utf8::columns(E.row[E.cy].chars, E.cx) : 0;
}

static void moveToRow(int target) {
  int col = cursorColumn();
  E.cy = target < 0 ? 0 : target > E.numrows ? E.numrows : target;
  E.cx = E.cy < E.numrows
      ? utf8::byteAtColumn(E.row[E.cy].chars, E.row[E.cy].size, col) : 0;
}

static void snapCursor() {
  if (E.cy < E.numrows) {
    erow *row = &E.row[E.cy];
    E.cx = utf8::ceilBoundary(row->chars, row->size, E.cx);
  }
}

static void renderRow(erow *row) {
  // A tab renders as one space. Byte offsets therefore match in both
  // buffers, even when a glyph occupies multiple bytes or terminal cells.
  free(row->render);
  row->render = (char*)malloc(row->size + 1);
  if (!row->render) die("malloc");
  memcpy(row->render, row->chars, row->size + 1);
  for (int j = 0; j < row->size; ++j)
    if (row->render[j] == '\t') row->render[j] = ' ';
  row->rsize = row->size;
}

void editorUpdateRow(erow *row) {
  renderRow(row);
  editorUpdateSyntax(row->idx);
}

// Reserve and shift the suffix just once, even for a multiline paste.
// The caller must initialise all count rows before highlighting them.
static void openRowGap(int at, int count) {
  if (!count) return;
  int total = E.numrows + count;
  if ((size_t)total > E.rowCapacity) {
    if (!E.rowCapacity) E.rowCapacity = 64;
    while (E.rowCapacity < (size_t)total) E.rowCapacity *= 2;
    E.row = (erow*)realloc(E.row, sizeof(erow) * E.rowCapacity);
    if (!E.row) die("realloc");
  }
  memmove(E.row + at + count, E.row + at, sizeof(erow) * (E.numrows - at));
  E.numrows = total;
  for (int j = at + count; j < total; ++j) E.row[j].idx = j;
}

static erow *newRow(int at, size_t len) {
  erow *row = &E.row[at];
  *row = {};
  row->idx = at;
  row->size = len;
  row->chars = (char*)malloc(len + 1);
  if (!row->chars) die("malloc");
  row->chars[len] = '\0';
  return row;
}

void editorInsertRow(int at, char *s, size_t len) {
  if (at < 0 || at > E.numrows) return;
  openRowGap(at, 1);
  erow *row = newRow(at, len);
  memcpy(row->chars, s, len);
  editorUpdateRow(row);
  E.dirty++;
}

void editorFreeRow(erow *row) {
  free(row->render);
  free(row->chars);
  free(row->hl);
}

void editorDelRow(int at) {
  if (at < 0 || at >= E.numrows) return;
  editorFreeRow(&E.row[at]);
  memmove(&E.row[at], &E.row[at + 1], sizeof(erow) * (E.numrows - at - 1));
  for (int j = at; j < E.numrows - 1; j++) E.row[j].idx--;
  E.numrows--;
  editorUpdateSyntax(at);
  E.dirty++;
}

static void editorRowInsertString(erow *row, int at, const char *text, size_t len) {
  if (at < 0 || at > row->size) at = row->size;
  row->chars = (char*)realloc(row->chars, row->size + len + 1);
  if (!row->chars) die("realloc");
  memmove(row->chars + at + len, row->chars + at, row->size - at + 1);
  memcpy(row->chars + at, text, len);
  row->size += len;
  editorUpdateRow(row);
  E.dirty++;
}

static void eraseBytes(erow *row, int start, int end) {
  memmove(row->chars + start, row->chars + end, row->size - end + 1);
  row->size -= end - start;
  editorUpdateRow(row);
  E.dirty++;
}

/*** editor operations ***/

// Mirror an edit at the end of a \begin name in its \end counterpart.
// Only touch a matching name prefix and a complete character boundary.
static void mirrorEdit(int at, const char *insert, int len) {
  erow *row = &E.row[E.cy];
  if (row->chars[E.cx] != '}') return;
  int i = at;
  while (i > 0 && !is_separator(row->chars[i-1]) && row->chars[i-1] != '\\') --i;
  if (!i || strncmp(row->chars + i - 1, "\\begin{", 7) != 0) return;
  int prefix = at - (i + 6);
  if (prefix < 0) return;
  for (int j = E.cy; j < E.numrows; ++j) {
    erow *other = &E.row[j];
    char *match = strstr(other->chars, "\\end{");
    if (!match) continue;
    int offset = (match - other->chars) + 5 + prefix;
    if (offset >= other->size || memcmp(match + 5, row->chars + i + 6, prefix) ||
        utf8::ceilBoundary(other->chars, other->size, offset) != offset) return;
    if (insert && other->chars[offset] == '}')
      editorRowInsertString(other, offset, insert, len);
    else if (!insert && other->chars[offset] != '}') {
      int end = utf8::next(other->chars, other->size, offset);
      if (other->chars[end] == '}') eraseBytes(other, offset, end);
    }
    return;
  }
}

void editorInsertChar(int c) {
  if (E.cy == E.numrows) editorInsertRow(E.numrows, (char*)"", 0);
  char bytes[4];
  int len = utf8::encode(c, bytes);
  int at = E.cx;
  editorRowInsertString(&E.row[E.cy], at, bytes, len);
  E.cx += len;
  mirrorEdit(at, bytes, len);
  snapCursor();
}

void editorInsertNewline() {
  if (E.cx == 0) {
    editorInsertRow(E.cy, (char*)"", 0);
  } else {
    erow *row = &E.row[E.cy];
    editorInsertRow(E.cy + 1, &row->chars[E.cx], row->size - E.cx);
    // Inserting the suffix can reallocate E.row. Look up the original
    // line again before truncating it at the split point.
    row = &E.row[E.cy];
    row->size = E.cx;
    row->chars[row->size] = '\0';
    editorUpdateRow(row);
  }
  E.cy++;
  E.cx = 0;
}

// Clipboard text and generated TeX are literal data, never keyboard commands.
static void editorInsertText(const char *text) {
  if (!*text) return;
  int start = E.cy;
  bool atEnd = start == E.numrows;
  // Keep the original buffers alive across a possible E.row reallocation.
  erow original = atEnd ? erow{} : E.row[start];
  size_t bytes = strlen(text);
  if (bytes >= (size_t)(INT_MAX - original.size) ||
      bytes >= (size_t)(INT_MAX - E.numrows)) {
    editorSetStatusMessage("Text too large to insert.");
    return;
  }

  int breaks = 0;
  for (const char *p = text; *p; ++p) {
    if (*p == '\r' || *p == '\n') ++breaks;
    if (*p == '\r' && p[1] == '\n') ++p;
  }
  // At virtual EOF, inserting only line breaks leaves the cursor on the
  // virtual line. Once text is inserted, its row can be split as usual.
  int added = breaks;
  if (atEnd && text[strspn(text, "\r\n")]) ++added;
  openRowGap(start, added);
  int last = start + breaks;
  for (int i = start; i <= last && i < E.numrows; ++i) {
    size_t len = strcspn(text, "\r\n");
    int prefix = i == start ? E.cx : 0;
    int suffix = i == last ? original.size - E.cx : 0;
    erow *row = newRow(i, prefix + len + suffix);
    if (prefix) memcpy(row->chars, original.chars, prefix);
    memcpy(row->chars + prefix, text, len);
    if (suffix) memcpy(row->chars + prefix + len, original.chars + E.cx, suffix);
    renderRow(row);
    if (i == last) E.cx = prefix + len;
    text += len;
    if (*text == '\r' && text[1] == '\n') ++text;
    if (*text) ++text;
  }

  // The unchanged suffix previously inherited the original row's state.
  if (!atEnd) E.row[last].hl_multiline_math = original.hl_multiline_math;
  editorFreeRow(&original);
  E.cy = last;
  snapCursor();
  clearHighlight();
  E.dirty++;
  int end = editorUpdateSyntax(start, last);
  for (int i = start; i < end; ++i) spellRowCheck(&E.row[i]);
  editorSetStatusMessage("");
  // Only a subsequent keyboard Tab may accept a suggestion at the new cursor.
  detectSnippet();
}

void editorDelChar() {
  if (E.cy == E.numrows) return;
  if (E.cx == 0 && E.cy == 0) return;
  erow *row = &E.row[E.cy];
  if (E.cx > 0) {
    int end = E.cx;
    E.cx = utf8::previous(row->chars, end);
    eraseBytes(row, E.cx, end);
    mirrorEdit(E.cx, NULL, 0);
  } else {
    E.cx = E.row[E.cy - 1].size;
    editorRowInsertString(&E.row[E.cy - 1], E.cx, row->chars, row->size);
    editorDelRow(E.cy);
    E.cy--;
  }
  snapCursor();
}

// Delete the original byte range in one splice. Repeated Backspace could
// merge combining marks across the cut and then remove unselected text.
static void eraseSelection(Position start, Position end) {
  E.cy = start.row;
  E.cx = start.byte;
  erow *first = &E.row[start.row];
  if (end.row == E.numrows && !start.byte) {
    while (E.numrows > start.row) editorDelRow(E.numrows - 1);
  } else if (start.row == end.row) {
    eraseBytes(first, start.byte, end.byte);
  } else {
    eraseBytes(first, start.byte, first->size);
    if (end.row < E.numrows) {
      erow *last = &E.row[end.row];
      editorRowInsertString(first, start.byte, last->chars + end.byte, last->size - end.byte);
    }
    for (int y = end.row; y > start.row; --y) editorDelRow(y);
  }
  snapCursor();
}

/*** file i/o ***/

// Return the bytes for main.tex, including an LF after each row. The caller
// owns the buffer and must use *buflen because there is no terminating NUL.
char *editorRowsToString(int *buflen) {
  int totlen = 0;
  int j;
  for (j = 0; j < E.numrows; j++)
    totlen += E.row[j].size + 1;
  *buflen = totlen;
  char *buf = (char*)malloc(totlen);
  char *p = buf;
  for (j = 0; j < E.numrows; j++) {
    memcpy(p, E.row[j].chars, E.row[j].size);
    p += E.row[j].size;
    *p = '\n';
    p++;
  }
  return buf;
}

// Only newly created figures need importing. Existing SVGs travel with
// the archive and never have their names interpreted by a shell.
static char *pendingFigures = NULL;

void addFigureName(const char *name) {
  size_t used = pendingFigures ? strlen(pendingFigures) : 0;
  char *names = (char*)realloc(pendingFigures, used + strlen(name) + 2);
  if (!names) die("realloc");
  pendingFigures = names;
  strcpy(names + used, name);
  strcat(names, "\n");
}

// Pass each document path as one argument. No shell interprets the user's
// filename. Keep the child's input and diagnostics off the raw terminal.
template <typename... Args>
static bool runTool(FILE *input, FILE *output, const char *tool, Args... args) {
  pid_t child = fork();
  if (child == -1) return false;
  if (child == 0) {
    int nullfd = open("/dev/null", O_RDWR);
    if (nullfd < 0 ||
        dup2(input ? fileno(input) : nullfd, STDIN_FILENO) == -1 ||
        dup2(output ? fileno(output) : nullfd, STDOUT_FILENO) == -1 ||
        dup2(nullfd, STDERR_FILENO) == -1) _exit(1);
    close(nullfd);
    execlp(tool, tool, args..., (char*)NULL);
    _exit(1);
  }
  int status;
  while (waitpid(child, &status, 0) < 0) {
    if (errno != EINTR) return false;
  }
  return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

// Check unzip's exit status before accepting any bytes. An empty main.tex
// is valid, but a missing or partially extracted one must never be saved.
static FILE *archiveMember(const char *filename, const char *member) {
  FILE *fp = tmpfile();
  if (!fp) return NULL;
  if (!runTool(NULL, fp, "unzip", "-p", "--", filename, member) ||
      fseek(fp, 0, SEEK_SET) != 0) {
    fclose(fp);
    return NULL;
  }
  return fp;
}

static bool editorOpen(const char *filename) {
  const char *templatePath = "/usr/local/src/TeX-edit/template.pdf";
  const char *path = filename ? filename : templatePath;
  struct stat info;
  if (stat(path, &info) == -1) {
    // Never replace a file created between the existence check and cp.
    if (!filename || errno != ENOENT ||
        !runTool(NULL, NULL, "cp", "-nT", "--", templatePath, path) ||
        stat(path, &info) == -1) return false;
  }
  if (!S_ISREG(info.st_mode)) return false;
  FILE *fp = archiveMember(path, "main.tex");
  if (!fp) return false;
  char *line = NULL;
  size_t linecap = 0;
  ssize_t linelen;
  while ((linelen = getline(&line, &linecap, fp)) != -1) {
    while (linelen > 0 && (line[linelen - 1] == '\n' ||
                           line[linelen - 1] == '\r'))
      linelen--;
    editorInsertRow(E.numrows, line, linelen);
  }
  free(line);
  bool complete = feof(fp) && !ferror(fp);
  fclose(fp);
  if (!complete) return false;

  // Without a filename, Ctrl-S must still ask for a destination.
  if (filename) {
    E.filename = strdup(filename);
    if (!E.filename) die("strdup");
    spellCheck();
  }
  E.dirty = 0;
  return true;
}

static void readTeXLog(FILE *fp, bool saved = true);

// Ctrl-E rebuilds the last saved source. Unsaved edits stay in E.row.
void compileOnly() {
  if (!runTool(NULL, NULL, "TeX-edit-compile", E.filename)) {
    editorSetStatusMessage("Recompile failed.");
    return;
  }
  FILE *log = archiveMember(E.filename, "main.log");
  if (log) {
    readTeXLog(log);
    fclose(log);
  } else {
    editorSetStatusMessage("Cannot read main.log.");
  }
}

// Ctrl-L starts at the first TeX error in the archived log. Each key
// advances one line until Enter returns control to the editor.
void viewTeXLog() {
  FILE *fp = archiveMember(E.filename, "main.log");
  if (!fp) {
    editorSetStatusMessage("Cannot read main.log.");
    return;
  }
  char *line = NULL;
  size_t linecap = 0;
  ssize_t linelen;
  while ((linelen = getline(&line, &linecap, fp)) != -1) {
    line[strcspn(line, "\r\n")] = '\0';
    if (line[0] == '!' || !strncmp(line, "Missing character:", 18)) {
      editorSetStatusMessage("%s", line);
      editorRefreshScreen();
      int c = editorReadKey();
      while ((linelen = getline(&line, &linecap, fp)) != -1 && c != 13) {
        line[strcspn(line, "\r\n")] = '\0';
        editorSetStatusMessage("%s", line);
        editorRefreshScreen();
        c = editorReadKey();
      }
      editorSetStatusMessage("");
      free(line);
      fclose(fp);
      return;
    }
  }
  editorSetStatusMessage("No compile errors found.");
  free(line);
  fclose(fp);
  return;
}

// The document's packages and fonts decide what pdfLaTeX can typeset.
// Prefer an actual Unicode error over earlier warnings and include TeX's
// source line if available. A successful archive write can still have errors.
static void readTeXLog(FILE *fp, bool saved) {
  char *line = NULL;
  size_t cap = 0;
  char problem[256] = "", warning[256] = "", unicode[128] = "";
  bool context = false;
  int number = 0;
  while (getline(&line, &cap, fp) != -1) {
    line[strcspn(line, "\r\n")] = '\0';
    if (*unicode) {
      if (sscanf(line, "l.%d", &number) == 1 || line[0] == '!') break;
      continue;
    }
    const char *character = strstr(line, "Unicode character ");
    if (line[0] == '!' && character) {
      snprintf(unicode, sizeof(unicode), "%s", character + strlen("Unicode character "));
    } else if (context) {
      size_t used = strlen(problem);
      snprintf(problem + used, sizeof(problem) - used, " %s", line);
      context = false;
    } else if (!strncmp(line, "Missing character:", 18)) {
      snprintf(problem, sizeof(problem), "%s", line);
    } else if (line[0] == '!' && !*problem) {
      snprintf(problem, sizeof(problem), "%s", line);
      context = !strncmp(line, "! Missing ", 10) || !strncmp(line, "! Extra ", 8) ||
                !strncmp(line, "! Emergency stop.", 17);
    } else if (!*warning && !strncmp(line, "LaTeX Warning:", 14)) {
      snprintf(warning, sizeof(warning), "%s", line);
    }
  }
  free(line);
  const char *prefix = saved ? "" : "Save failed. ";
  if (*unicode && number)
    editorSetStatusMessage("%spdfLaTeX: unsupported %s on line %d.%s",
                           prefix, unicode, number, saved ? " Ctrl-L for log." : "");
  else if (*unicode)
    editorSetStatusMessage("%spdfLaTeX: unsupported %s.", prefix, unicode);
  else if (!saved)
    editorSetStatusMessage("Save failed. Check the compiler, figures and output path.");
  else if (*problem || *warning)
    editorSetStatusMessage("%s", *problem ? problem : warning);
  else
    editorSetStatusMessage("Compiled successfully.");
}

// TeX-edit-compile reads main.tex on stdin and returns main.log on stdout.
// Temporary files let the child write a long log while the parent waits.
// Pass new figure names together in one newline-delimited argument.
static bool saveDocument(const char *filename, const char *mode, FILE *source, FILE *log) {
  int len;
  char *buf = editorRowsToString(&len);
  bool written = fwrite(buf, 1, len, source) == (size_t)len;
  free(buf);
  if (!written || fflush(source) != 0) return false;
  rewind(source);

  // Older installed helpers can return success without compiling anything.
  return runTool(source, log, "TeX-edit-compile", mode, filename,
                 pendingFigures ? pendingFigures : "") &&
         fseek(log, 0, SEEK_END) == 0 && ftell(log) > 0;
}

// Only the first save chooses a destination. Once the document has a
// filename, Ctrl-S updates its archive and keeps the embedded figures.
static const char *firstSaveMode(const char *filename) {
  struct stat info;
  if (lstat(filename, &info) == -1) {
    if (errno == ENOENT) return "--new";
    editorSetStatusMessage("Cannot check the destination. Save aborted.");
    return NULL;
  }
  if (!S_ISREG(info.st_mode)) {
    editorSetStatusMessage("Choose a regular file. Save aborted.");
    return NULL;
  }

  editorSetStatusMessage("Overwrite? [y/N] %s", filename);
  editorRefreshScreen();
  int answer = editorReadKey();
  if (answer == 'y' || answer == 'Y') return "--replace";
  editorSetStatusMessage("Save aborted");
  return NULL;
}

void editorSave() {
  char *filename = E.filename;
  const char *mode = "--save";
  if (!filename) {
    filename = editorPrompt("Save as: %s");
    if (!filename || !*filename) {
      free(filename);
      editorSetStatusMessage("Save aborted");
      return;
    }
    mode = firstSaveMode(filename);
    if (!mode) {
      free(filename);
      return;
    }
  }
  FILE *source = tmpfile();
  FILE *log = tmpfile();
  // A document can be saved even when TeX reports an error. Commit the
  // filename and clear pending edits only after the helper writes the file.
  // On failure, keep the edits and figure names available for a retry.
  if (source && log && saveDocument(filename, mode, source, log)) {
    E.filename = filename;
    free(pendingFigures);
    pendingFigures = NULL;
    E.dirty = 0;
    rewind(log);
    readTeXLog(log);
  } else {
    if (!E.filename) free(filename);
    if (log) {
      rewind(log);
      readTeXLog(log, false);
    } else {
      editorSetStatusMessage("Save failed. Check the compiler, figures and output path.");
    }
  }
  if (source) fclose(source);
  if (log) fclose(log);
}

// The same name goes into Inkscape's action list, a TeX argument and the
// archive. Validate it before creating a file or changing the document.
static const char *figureNameError(const char *name) {
  size_t len = strlen(name);
  if (!len) return "Enter a name such as plot.svg.";
  if (len > NAME_MAX) return "Figure names can have at most 255 characters.";
  if (strpbrk(name, "/\\")) return "Use a filename without a path, e.g. plot.svg.";
  if (name[0] == '-' || name[0] == ' ')
    return "A filename cannot start with a dash or space.";
  if (len < 4 || strcasecmp(name + len - 4, ".svg") != 0)
    return "Use the .svg extension, e.g. plot.svg.";
  if (len == 4 || strspn(name, ". ") >= len - 4)
    return "Add a name before .svg, e.g. plot.svg.";
  if (name[len - 5] == ' ') return "Remove the space before .svg.";
  const char allowed[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._- ";
  if (strspn(name, allowed) != len)
    return "Use letters A-Z/a-z, digits, spaces, dots, hyphens or underscores.";
  return NULL;
}

void openInkscape() {
  char *name = editorPrompt("Name of figure (e.g. plot.svg, Esc cancels): %s", figureNameError);
  if (!name) {
    editorSetStatusMessage("Figure creation cancelled.");
    return;
  }

  // Inkscape writes a lowercase extension even when given e.g. .SVG.
  strcpy(strrchr(name, '.'), ".svg");
  const char format[] = "--actions=file-new:/usr/share/inkscape/templates/LaTeX_Beamer.svg;"
                        "export-filename:%s;export-do";
  char actions[sizeof(format) + NAME_MAX];
  snprintf(actions, sizeof(actions), format, name);
  struct stat info;
  if (!runTool(NULL, NULL, "inkscape", actions) ||
      stat(name, &info) == -1 || !S_ISREG(info.st_mode) || !info.st_size) {
    editorSetStatusMessage("Inkscape could not create the figure.");
    free(name);
    return;
  }

  char reference[sizeof("\\includesvg{}") + NAME_MAX];
  snprintf(reference, sizeof(reference), "\\includesvg{%s}", name);
  editorInsertText(reference);
  addFigureName(name);
  if (!runTool(NULL, NULL, "inkscape", name))
    editorSetStatusMessage("Figure created, but Inkscape could not open it.");
  else
    editorSetStatusMessage("Include \\usepackage{svg} in the preamble to use this figure.");
  free(name);
}

void openPDF() {
  if (!runTool(NULL, NULL, "xdg-open", E.filename))
    editorSetStatusMessage("Cannot open PDF.");
}

/*** append buffer ***/

// Build one terminal frame from text and ANSI escape sequences. ab.len
// counts all bytes sent by write(), including the invisible control codes.
struct abuf {
  char *b;
  int len;
};

#define ABUF_INIT {NULL, 0}

void abAppend(struct abuf *ab, const char *s, int len) {
  char *new_char = (char*)realloc(ab->b, ab->len + len);
  if (new_char == NULL) return;
  memcpy(&new_char[ab->len], s, len);
  ab->b = new_char;
  ab->len += len;
}

void abFree(struct abuf *ab) {
  free(ab->b);
}

/*** output ***/

// Shift the viewport just enough to keep the cursor visible. Use the
// rendered column for horizontal scrolling so tabs count at display width.
void editorScroll() {
  E.rx = cursorColumn();

  if (E.cy < E.rowoff) {
    E.rowoff = E.cy;
  }
  if (E.cy >= E.rowoff + E.screenrows) {
    E.rowoff = E.cy - E.screenrows + 1;
  }
  if (E.rx < E.coloff) {
    E.coloff = E.rx;
  }
  if (E.rx >= E.coloff + E.screencols) {
    E.coloff = E.rx - E.screencols + 1;
  }
}

void editorDrawRows(struct abuf *ab) {
  int y;
  for (y = 0; y < E.screenrows; y++) {
    int filerow = y + E.rowoff;
    if (filerow >= E.numrows) {
      if (E.numrows == 0 && y == E.screenrows / 3) {
        char welcome[80];
        int welcomelen = snprintf(welcome, sizeof(welcome),
          "TeX editor -- version %s", TEX_EDITOR_VERSION);
        if (welcomelen > E.screencols) welcomelen = E.screencols;
        int padding = (E.screencols - welcomelen) / 2;
        if (padding) {
          abAppend(ab, "~", 1);
          padding--;
        }
        while (padding--) abAppend(ab, " ", 1);
        abAppend(ab, welcome, welcomelen);
      } else {
        abAppend(ab, "~", 1);
      }
    } else {
      erow *row = &E.row[filerow];
      int col = 0, currentColor = 39;
      for (int i = 0; i < row->size;) {
        int start = i, width;
        i = utf8::next(row->chars, row->size, start, &width);
        int left = col;
        col += width;
        if (left < E.coloff) {
          // A wide glyph straddling the left edge leaves one blank cell.
          if (col > E.coloff) abAppend(ab, " ", 1);
          continue;
        }
        if (col > E.coloff + E.screencols) break;

        // Syntax is indexed by byte. Emit one style for the whole cluster,
        // never an ANSI escape between its bytes or combining marks.
        int hl = row->hl[start];
        int color = hl == HL_NORMAL ? 39 : editorSyntaxToColor(hl);
        if (color != currentColor) {
          char buf[16];
          int n = snprintf(buf, sizeof(buf), "\x1b[%dm", color);
          abAppend(ab, buf, n);
          currentColor = color;
        }
        const char *text = row->render + start;
        unsigned char c = *text;
        bool control = c < 32 || c == 127;
        bool reverse = control || highlightMark(filerow, start);
        if (reverse) abAppend(ab, "\x1b[7m", 4);
        if (control) {
          char sym = c <= 26 ? '@' + c : '?';
          abAppend(ab, &sym, 1);
        } else if (c >= 128 && i == start + 1) {
          abAppend(ab, "\xef\xbf\xbd", 3);
        } else {
          abAppend(ab, text, i - start);
        }
        if (reverse) {
          abAppend(ab, "\x1b[m", 3);
          currentColor = 39;
        }
      }
      abAppend(ab, "\x1b[39m", 5);
    }

    abAppend(ab, "\x1b[K", 3);
    abAppend(ab, "\r\n", 2);
  }
}

// Filenames and log messages can contain arbitrary or truncated bytes.
// Clip in cells and never send a partial sequence or raw escape to the TTY.
static int appendLabel(struct abuf *ab, const char *s, int limit) {
  int len = strlen(s), col = 0;
  for (int i = 0; i < len;) {
    int width;
    int end = utf8::next(s, len, i, &width);
    if (col + width > limit) break;
    unsigned char c = s[i];
    if (c < 32 || c == 127 || (c >= 128 && end == i + 1))
      abAppend(ab, "?", 1);
    else
      abAppend(ab, s + i, end - i);
    col += width;
    i = end;
  }
  return col;
}

void editorDrawStatusBar(struct abuf *ab) {
  abAppend(ab, "\x1b[7m", 4);
  int len = appendLabel(ab, E.filename ? E.filename : "[No Name]",
                        E.screencols < 20 ? E.screencols : 20);
  char status[80], rstatus[80];
  snprintf(status, sizeof(status), " - %d lines %s", E.numrows,
           E.dirty ? "(modified)" : "");
  len += appendLabel(ab, status, E.screencols - len);
  int rlen = snprintf(rstatus, sizeof(rstatus), "%d/%d", E.cy + 1, E.numrows);
  while (len < E.screencols) {
    if (E.screencols - len == rlen) {
      abAppend(ab, rstatus, rlen);
      break;
    }
    abAppend(ab, " ", 1);
    ++len;
  }
  abAppend(ab, "\x1b[m", 3);
  abAppend(ab, "\r\n", 2);
}

void editorDrawMessageBar(struct abuf *ab) {
  abAppend(ab, "\x1b[K", 3);
  if (time(NULL) - E.statusmsg_time < 5)
    appendLabel(ab, E.statusmsg, E.screencols);
}

void editorRefreshScreen() {

  editorScroll();

  struct abuf ab = ABUF_INIT;

  abAppend(&ab, "\x1b[?25l", 6);
  abAppend(&ab, "\x1b[H", 3);

  editorDrawRows(&ab);
  editorDrawStatusBar(&ab);
  editorDrawMessageBar(&ab);

  // ANSI cursor coordinates start at 1 and are relative to the viewport.
  char buf[32];
  snprintf(buf, sizeof(buf), "\x1b[%d;%dH", (E.cy - E.rowoff) + 1,
                                            (E.rx - E.coloff) + 1);
  abAppend(&ab, buf, strlen(buf));

  abAppend(&ab, "\x1b[?25h", 6);

  write(STDOUT_FILENO, ab.b, ab.len);
  abFree(&ab);
}

void editorSetStatusMessage(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(E.statusmsg, sizeof(E.statusmsg), fmt, ap);
  va_end(ap);
  E.statusmsg_time = time(NULL);
}


/*** input ***/

void editorPaste() {
  // xsel handles X11 incremental transfers. Drain its pipe before waiting
  // for exit, and never insert a partial result from a failed transfer.
  FILE *pipe = popen("exec xsel --clipboard --output -t 5000 "
                     "</dev/null 2>/dev/null", "r");
  if (!pipe) {
    editorSetStatusMessage("Paste failed. Cannot start xsel.");
    return;
  }
  char *text = NULL;
  size_t capacity = 0;
  // NUL is not valid editor input. A complete text selection ends at EOF.
  ssize_t length = getdelim(&text, &capacity, '\0', pipe);
  bool complete = feof(pipe) && !ferror(pipe);
  int status = pclose(pipe);
  if (status != 0 || !complete)
    editorSetStatusMessage("Paste failed. Could not read clipboard text.");
  else if (length <= 0)
    editorSetStatusMessage("Nothing to paste.");
  else if (length > INT_MAX)
    editorSetStatusMessage("Clipboard too large to paste.");
  else if (!utf8::valid(text, length))
    editorSetStatusMessage("Clipboard is not valid UTF-8. Paste cancelled.");
  else
    editorInsertText(text);
  free(text);
}

static bool editorCopy(Position start, Position end) {
  // Stage the selection before launching xsel. If xsel exits early (e.g.
  // without a display), a broken pipe cannot kill the editor mid-cut.
  FILE *input = tmpfile();
  bool copied = false;
  if (input) {
    for (int y = start.row; y <= end.row && y < E.numrows; ++y) {
      erow *row = &E.row[y];
      int from = y == start.row ? start.byte : 0;
      int to = y == end.row ? end.byte : row->size;
      fwrite(row->chars + from, 1, to - from, input);
      if (y < end.row) fputc('\n', input);
    }
    copied = !ferror(input) && fflush(input) == 0 && fseek(input, 0, SEEK_SET) == 0 &&
             runTool(input, NULL, "xsel", "--clipboard", "--input");
    fclose(input);
  }
  editorSetStatusMessage(copied ? "Copy successful." : "Copy failed. Selection kept.");
  return copied;
}

// An invalid answer stays editable. Enter transfers ownership of a valid
// answer to the caller. Escape cancels and returns NULL.
char *editorPrompt(const char *prompt, const char *(*validate)(const char *)) {
  size_t bufsize = 128;
  char *buf = (char*)malloc(bufsize);
  if (!buf) die("malloc");

  size_t buflen = 0;
  buf[0] = '\0';
  const char *error = NULL;

  while (1) {
    if (error) editorSetStatusMessage("%s  %s", error, buf);
    else editorSetStatusMessage(prompt, buf);
    editorRefreshScreen();

    int c = editorReadKey();
    error = NULL;
    if (c == DEL_KEY || c == CTRL_KEY('h') || c == BACKSPACE) {
      buflen = utf8::previous(buf, buflen);
      buf[buflen] = '\0';
    } else if (c == '\x1b') {
      editorSetStatusMessage("");
      free(buf);
      return NULL;
    } else if (c == '\r') {
      if (validate) error = validate(buf);
      if (error) continue;
      editorSetStatusMessage("");
      return buf;
    } else if (c >= 32 && c <= 0x10ffff && c != 127) {
      if (buflen + 4 >= bufsize) {
        bufsize *= 2;
        buf = (char*)realloc(buf, bufsize);
        if (!buf) die("realloc");
      }
      buflen += utf8::encode(c, buf + buflen);
      buf[buflen] = '\0';
    }
  }
}

// Swap the source text while keeping each row's index in place. Rebuild
// both rendered rows because their syntax depends on the preceding line.
void swapRow(int a , int b){
  int tempsize = E.row[a].size;
  char* tempchars = E.row[a].chars;

  E.row[a].size = E.row[b].size;
  E.row[a].chars = (char*)malloc(E.row[b].size + 1);
  memcpy(E.row[a].chars, E.row[b].chars, E.row[b].size);
  E.row[a].chars[E.row[b].size] = '\0';

  E.row[a].rsize = 0;
  E.row[a].render = NULL;
  E.row[a].hl = NULL;
  E.row[a].hl_multiline_math = 0;
  editorUpdateRow(&E.row[a]);

  E.row[b].size = tempsize;
  E.row[b].chars = (char*)malloc(tempsize + 1);
  memcpy(E.row[b].chars, tempchars, tempsize);
  E.row[b].chars[tempsize] = '\0';

  E.row[b].rsize = 0;
  E.row[b].render = NULL;
  E.row[b].hl = NULL;
  E.row[b].hl_multiline_math = 0;
  editorUpdateRow(&E.row[b]);
  E.dirty++;
}

// Shift uses the same grapheme and cell movements as the ordinary arrows.
// At the top and bottom, vertical selection extends to the edge of the text.
void editorShiftMoveCursor(int key) {
  if (!selecting) {
    anchor = {E.cy, E.cx};
    selecting = true;
  }
  switch (key) {
    case SHIFT_ARROW_LEFT: editorMoveCursor(ARROW_LEFT); break;
    case SHIFT_ARROW_RIGHT: editorMoveCursor(ARROW_RIGHT); break;
    case SHIFT_ARROW_UP:
      if (!E.cy) E.cx = 0;
      else editorMoveCursor(ARROW_UP);
      break;
    case SHIFT_ARROW_DOWN:
      if (E.cy + 1 == E.numrows) E.cx = E.row[E.cy].size;
      else editorMoveCursor(ARROW_DOWN);
      break;
  }
}

// The first step may cross a line break. Scan the rest in one forward
// pass so Ctrl-Left need not re-segment a long Unicode line for each key.
static void moveWord(bool right, bool extend) {
  if (extend) editorShiftMoveCursor(right ? SHIFT_ARROW_RIGHT : SHIFT_ARROW_LEFT);
  else editorMoveCursor(right ? ARROW_RIGHT : ARROW_LEFT);
  if (E.cy == E.numrows) return;
  erow *row = &E.row[E.cy];
  if (right) {
    while (E.cx < row->size && row->render[E.cx] == ' ')
      E.cx = utf8::next(row->chars, row->size, E.cx);
    while (E.cx < row->size && row->render[E.cx] != ' ')
      E.cx = utf8::next(row->chars, row->size, E.cx);
  } else {
    int lastWord = 0;
    bool space = true;
    for (int i = 0; i < E.cx; i = utf8::next(row->chars, row->size, i)) {
      if (space && row->render[i] != ' ') lastWord = i;
      space = row->render[i] == ' ';
    }
    E.cx = lastWord;
  }
}

void editorCtrlMoveCursor(int key) {
  switch (key) {
    case CTRL_ARROW_LEFT:
    case CTRL_ARROW_RIGHT:
      moveWord(key == CTRL_ARROW_RIGHT, false);
      detectSnippet();
      break;
    case CTRL_ARROW_UP:
    {
      if (E.cy > 0 && E.cy <= E.numrows) {
        if (E.cy == E.numrows) {
          editorInsertNewline();
          editorMoveCursor(ARROW_UP);
        }

        swapRow(E.cy, E.cy-1);
        E.cy -= 1;
      }
      break;
    }
    case CTRL_ARROW_DOWN:
    {
      if (E.cy < E.numrows) {
        if (E.cy == E.numrows - 1) {
          int ctemp = E.cx;
          E.cx = 0;
          editorInsertNewline();
          E.cx = ctemp;
        } else if (0 <= E.cy){
          swapRow(E.cy, E.cy+1);
          E.cy++;
        }
      }
      break;
    }
    default:
    {
      editorSetStatusMessage("An error has occured. Wrong use of editorCtrlMoveCursor.");
      break;
    }
  }
}

void editorMoveCursor(int key) {
  erow *row = (E.cy >= E.numrows) ? NULL : &E.row[E.cy];
  switch (key) {
    case ARROW_LEFT:
      if (E.cx != 0) {
        E.cx = utf8::previous(row->chars, E.cx);
      } else if (E.cy > 0) {
        E.cy--;
        E.cx = E.row[E.cy].size;
      }
      break;
    case ARROW_RIGHT:
      if (row && E.cx < row->size) {
        E.cx = utf8::next(row->chars, row->size, E.cx);
      } else if (row && E.cx == row->size) {
        E.cy++;
        E.cx = 0;
      }
      break;
    case ARROW_UP: moveToRow(E.cy - 1); break;
    case ARROW_DOWN: moveToRow(E.cy + 1); break;
  }
}

void editorProcessKeypress(int c) {
  Position start, end;
  switch (c) {
    case INVALID_UTF8:
      editorSetStatusMessage("Ignored invalid UTF-8 input.");
      break;
    case '\r':
      clearHighlight();
      editorInsertNewline();
      spellCheck();
      break;

    case CTRL_KEY('A'):
      break;

    case CTRL_KEY('B'):
      break;

    case CTRL_KEY('C'):
      if (!selection(start, end)) {
        editorSetStatusMessage("Nothing to copy.");
      } else  {
        editorCopy(start, end);
      }
      break;

    case CTRL_KEY('D'):
      clearHighlight();
      break;

    case CTRL_KEY('E'):
    case CTRL_KEY('L'):
    case CTRL_KEY('O'):
      if (!E.filename)
        editorSetStatusMessage("Save the file with Ctrl-S before using Ctrl-%c.", '@' + c);
      else if (c == CTRL_KEY('E')) compileOnly();
      else if (c == CTRL_KEY('L')) viewTeXLog();
      else openPDF();
      break;

    case CTRL_KEY('F'):
      break;

    case CTRL_KEY('G'):
      break;

    case CTRL_KEY('J'):
      break;

    case CTRL_KEY('K'):
      openInkscape();
      break;

    case CTRL_KEY('N'):
      break;

    case CTRL_KEY('P'):
      write(STDOUT_FILENO, "\x1b[2J", 4);
      write(STDOUT_FILENO, "\x1b[H", 3);
      exit(0);
      break;

    case CTRL_KEY('Q'):
      if (E.dirty == 0) {
        write(STDOUT_FILENO, "\x1b[2J", 4);
        write(STDOUT_FILENO, "\x1b[H", 3);
        exit(0);
      } else {
        editorSetStatusMessage("File has unsaved changes. Press Ctrl-P to force quit or Ctrl-S to save.");
      }
      break;

    case CTRL_KEY('R'):
      editorMoveCursor(ARROW_LEFT);
      break;

    case CTRL_KEY('S'):
      editorSave();
      break;

    case CTRL_KEY('T'):
      break;

    case CTRL_KEY('U'):
      break;

    case CTRL_KEY('V'):
      editorPaste();
      break;

    case CTRL_KEY('W'):
      break;

    case CTRL_KEY('X'):
      if (!selection(start, end)) {
        editorSetStatusMessage("Nothing to cut.");
      } else if (editorCopy(start, end)) {
        editorProcessKeypress(BACKSPACE);
      }
      break;

    case CTRL_KEY('Y'):
      break;

    case CTRL_KEY('Z'):
      break;

    case CTRL_ARROW_UP:
    case CTRL_ARROW_DOWN:
    case CTRL_ARROW_LEFT:
    case CTRL_ARROW_RIGHT:
      editorCtrlMoveCursor(c);
      clearHighlight();
      spellCheck();
      break;

    case SHIFT_ARROW_UP:
    case SHIFT_ARROW_DOWN:
    case SHIFT_ARROW_LEFT:
    case SHIFT_ARROW_RIGHT:
      editorShiftMoveCursor(c);
      break;

    case CTRL_SHIFT_ARROW_LEFT:
    case CTRL_SHIFT_ARROW_RIGHT:
      moveWord(c == CTRL_SHIFT_ARROW_RIGHT, true);
      break;

    case '\t':
      if (key_commands.canAutoComplete) {
        autoComplete(key_commands);
      } else {
        editorInsertChar(c);
      }
      spellCheck();
      clearHighlight();
      break;

    case HOME_KEY:
      E.cx = 0;
      clearHighlight();
      break;

    case END_KEY:
      if (E.cy < E.numrows) {
        E.cx = E.row[E.cy].size;
        clearHighlight();
      }
      break;

    case BACKSPACE:
    case CTRL_KEY('H'):
    case DEL_KEY:
      if (selection(start, end)) {
        eraseSelection(start, end);
      } else {
        if (c == DEL_KEY) editorMoveCursor(ARROW_RIGHT);
        editorDelChar();
      }
      clearHighlight();
      detectSnippet();
      spellCheck();
      break;

    case PAGE_UP:
    case PAGE_DOWN:
      moveToRow(c == PAGE_UP ? E.rowoff - E.screenrows
                             : E.rowoff + 2 * E.screenrows - 1);
      clearHighlight();
      break;

    case ARROW_UP:
    case ARROW_DOWN:
    case ARROW_LEFT:
    case ARROW_RIGHT:
      editorMoveCursor(c);
      detectSnippet();
      spellCheck();
      clearHighlight();
      break;

    case '\x1b':
      break;
    case 29:
      break;

    default:
      editorInsertChar(c);
      detectSnippet();
      spellCheck();
      clearHighlight();
      break;
  }
}

/*** init ***/
void initEditor() {
  E.cx = 0;
  E.cy = 0;
  E.rx = 0;
  E.rowoff = 0;
  E.coloff = 0;
  E.numrows = 0;
  E.rowCapacity = 0;
  E.row = NULL;
  E.dirty = 0;
  E.filename = NULL;
  E.statusmsg[0] = '\0';
  E.statusmsg_time = 0;

  clearHighlight();

  // Reserve the bottom two rows for status and messages on startup and resize.
  if (getWindowSize(&E.screenrows, &E.screencols) == -1) die("getWindowSize");
  E.screenrows -= 2;
}

void handleResize(int unused) {
  (void)unused;
  if (getWindowSize(&E.screenrows, &E.screencols) == -1) die("getWindowSize");
  E.screenrows -= 2;
  editorRefreshScreen();

}

int main(int argc, char *argv[]) {

  enableRawMode();
  initEditor();
  const char *filename = argc >= 2 ? argv[1] : NULL;
  if (!editorOpen(filename)) {
    fprintf(stderr, "Cannot load main.tex from %s. Opening aborted.\r\n",
            filename ? filename : "the template");
    return 1;
  }
  
  editorSetStatusMessage("HELP: Ctrl-S = save | Ctrl-Q = quit");

  signal(SIGWINCH, handleResize);

  while (1) {
    editorRefreshScreen();
    int c = editorReadKey();
    editorProcessKeypress(c);
  }

  return 0;

}
