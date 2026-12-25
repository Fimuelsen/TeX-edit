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

// The X11 paste helper shares its display and window with editorPaste().
#include "x11paste.c"

/*** defines ***/

#define TEX_EDITOR_VERSION "0.0.1"
#define TEX_TAB_STOP 1

// The low five bits of an ASCII letter give its control code (Ctrl-J is LF).
#define CTRL_KEY(k) ((k) & 0x1f)

// Single bytes keep their terminal values. Codes from 1000 up represent
// multi-byte escape sequences decoded by editorReadKey().
enum editorKey {
  BACKSPACE = 127,
  ARROW_LEFT = 1000,
  ARROW_RIGHT = 1001,
  ARROW_UP = 1002,
  ARROW_DOWN = 1003,
  PAGE_UP = 1004,
  PAGE_DOWN = 1005,
  HOME_KEY = 1006,
  END_KEY = 1007,
  DEL_KEY = 1008,
  CTRL_ARROW_LEFT = 1009,
  CTRL_ARROW_RIGHT = 1010,
  CTRL_ARROW_UP = 1011,
  CTRL_ARROW_DOWN = 1012,
  SHIFT_ARROW_LEFT = 1013,
  SHIFT_ARROW_RIGHT = 1014,
  SHIFT_ARROW_UP = 1015,
  SHIFT_ARROW_DOWN = 1016,
  CTRL_SHIFT_ARROW_LEFT = 1017,
  CTRL_SHIFT_ARROW_RIGHT = 1018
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
  int rsize;  // Length after tab expansion.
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
  int rx;      // Cursor column after tab expansion.
  int rowoff;  // First visible document row.
  int coloff;  // First visible rendered column.
  int screenrows;  // Text area, excluding the status and message bars.
  int screencols;
  int numrows;
  erow *row;
  int dirty;       // Nonzero after edits. Loading or saving resets it.
  char *filename;  // Path to the combined PDF, or NULL until the first save.
  char statusmsg[80];
  time_t statusmsg_time;
  struct termios orig_termios;
};

struct editorConfig E;

// H holds the active selection. Only copy and cut publish it to X11.
// chars stays in reading order, with CR for each selected line break.
// hx and hy track positions in the order the selection grew, so reversing
// direction drops the most recently highlighted position from the display.
struct highlightClipBoard {
  char* chars;
  int size;  // Includes the terminating NUL. An empty selection has size 1.
  int* hx;
  int* hy;
  int dir;   // Positive to the left of the anchor, negative to the right.
};

struct highlightClipBoard H;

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
  // A read times out after 0.1 seconds. editorReadKey retries the first
  // byte, but a timeout after ESC lets a lone Escape cancel a prompt.
  raw.c_cc[VMIN] = 0;
  raw.c_cc[VTIME] = 1;

 if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) == -1) {
   die("tcsetattr");
 }
}

int editorReadKey() {
  int nread;
  char c;
  while ((nread = read(STDIN_FILENO, &c, 1)) != 1) {
    if (nread == -1 && errno != EAGAIN) die("read");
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

void highlightInsertCharFront(char c) {
  if (H.size < 0 || H.dir < 0) {
    editorSetStatusMessage("An error has occured inside highlightInsertCharFront");
    return;
  }

  H.chars = (char*)realloc(H.chars, sizeof(char) * (H.size + 1));
  memmove(&H.chars[1], &H.chars[0], H.size);
  H.chars[0] = c;

  if (H.size > 0) {
  H.hx = (int*)realloc(H.hx, sizeof(int) * (H.size));
  H.hx[H.size-1] = E.cx-1;
  H.hy = (int*)realloc(H.hy, sizeof(int) * (H.size));
  H.hy[H.size-1] = E.cy;
  }

  H.size++;
  H.dir++;
}

void highlightRemoveCharFromFront() {
  memmove(&H.chars[0], &H.chars[1], H.size);
  H.size -= 1;
  H.dir -= 1;
}

void highlightRemoveCharFromBack() {
  H.chars[H.size-2] = '\0';
  H.size -= 1;
  H.dir++;
}


void highlightInsertCharBack(char c) {
  if (H.size < 1 || H.dir > 0) {
    editorSetStatusMessage("An error has occured inside highlightInsertCharBack");
    return;
  }
  H.chars = (char*)realloc(H.chars, sizeof(char) * (H.size + 1));
  H.chars[H.size-1] = c;
  H.chars[H.size] = '\0';

  H.hx = (int*)realloc(H.hx, sizeof(int) * (H.size));
  H.hx[H.size-1] = E.cx;
  H.hy = (int*)realloc(H.hy, sizeof(int) * (H.size));
  H.hy[H.size-1] = E.cy;


  H.size++;
  H.dir -= 1;
}

void clearHighlight() {
  H.size = 0;
  H.dir = 0;
  highlightInsertCharFront('\0');
  H.dir = 0;
  H.hx = NULL;
  H.hy = NULL;
}

int highlightMark(int ry, int rx){
  if (H.hx == NULL || H.hy == NULL) {
    return 0;
  }
  for (int i = 0; i < H.size-1; i++) {
    if (H.hx[i] == rx && H.hy[i] == ry) {
      return 1;
    }
  }
  return 0;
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
  return isspace(c) || c == '\0' || strchr(",.()+-/=~%<>[];", c) != NULL;
}

int is_end_of_word(int c){
  return isspace(c) || c == '\0' || strchr("\\_.,()+-/*=^|~%<>[]:;!$&{}/?", c) != NULL;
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

void detectSnippet(erow* row){
  key_commands.canAutoComplete = 0;
  // Expire the previous suggestion immediately using the message bar timeout.
  E.statusmsg_time = time(NULL) - 5;
  if (E.cx == 0) {
    return;
  }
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

// The \be expansion creates a pair of empty environment names. When an
// edit leaves the cursor just before the closing brace of \begin{...},
// mirror it in the first \end{ found from this row onward. The search
// assumes there are no nested environments between the two commands.
void duplicateChar(int c, void (*action)(erow*, int, int)) {
  erow* row = &E.row[E.cy];
  int i = E.cx;
  if (row->render[i] == '}') {
    while (i > 0) {
      i -= 1;
      if (is_separator(row->render[i]) || row->render[i] == '\\') {
        break;
      }
    }
    if (row->render[i] == '\\' && row->render[i+1] == 'b' && row->render[i+2] == 'e'
        && row->render[i+3] == 'g' && row->render[i+4] == 'i'
        && row->render[i+5] == 'n' && row->render[i+6] == '{') {
      for (int j = E.cy; j < E.numrows; j++) {
        erow *searchrow = &E.row[j];
        char *match = strstr(searchrow->render, "\\end{");
        if (match) {
          // Subtract 7 bytes for "\begin{" and add 5 for "\end{".
          // Subtract one more because E.cx is past the inserted byte.
          action(searchrow, match - searchrow->render + E.cx -7 + 4 - i, c);
          break;
        }
      }
    }
  }
}

void duplicateDelete(void (*action)(erow*, int)) {
  erow* row = &E.row[E.cy];
  int i = E.cx;
  if (row->render[i] == '}') {
    while (i > 0) {
      i -= 1;
      if (is_separator(row->render[i]) || row->render[i] == '\\') {
        break;
      }
    }
    if (row->render[i] == '\\' && row->render[i+1] == 'b' && row->render[i+2] == 'e'
        && row->render[i+3] == 'g' && row->render[i+4] == 'i'
        && row->render[i+5] == 'n' && row->render[i+6] == '{') {
      for (int j = E.cy; j < E.numrows; j++) {
        erow *searchrow = &E.row[j];
        char *match = strstr(searchrow->render, "\\end{");
        if (match) {
          editorSetStatusMessage("Test");
          // Backspace already moved E.cx to the offset of the deleted byte.
          action(searchrow, match - searchrow->render + E.cx -7 + 5 - i);
          break;
        }
      }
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
  return isspace(c) || c == '\0' || strchr("_{}()[]%", c) != NULL;
}

int is_bracket(int c) {
    return strchr("[]{}&", c) != NULL;
}

static void highlightRow(erow *row) {
  row->hl = (unsigned char*)realloc(row->hl, row->rsize);
  memset(row->hl, HL_NORMAL, row->rsize);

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
      if (c == (char)'}' && i < 14) {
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
      if (c == (char)'}' && i < 15) {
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
static void editorUpdateSyntax(int start) {
  for (int i = start; i < E.numrows; ++i) {
    erow *row = &E.row[i];
    int previous = row->hl_multiline_math;
    highlightRow(row);
    if (row->hl_multiline_math == previous) break;
  }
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

int editorRowCxToRx(erow *row, int cx) {
  int rx = 0;
  int j;
  for (j = 0; j < cx; j++) {
    if (row->chars[j] == '\t')
      rx += (TEX_TAB_STOP - 1) - (rx % TEX_TAB_STOP);
    rx++;
  }
  return rx;
}

void editorUpdateRow(erow *row) {
  int tabs = 0;
  int j;
  for (j = 0; j < row->size; j++)
    if (row->chars[j] == '\t') tabs++;

  free(row->render);
  row->render = (char*)malloc(row->size + tabs*(TEX_TAB_STOP - 1) + 1);

  int idx = 0;
  for (j = 0; j < row->size; j++) {
    if (row->chars[j] == '\t') {
      row->render[idx++] = ' ';
      while (idx % TEX_TAB_STOP != 0) row->render[idx++] = ' ';
    } else {
      row->render[idx++] = row->chars[j];
    }
  }
  row->render[idx] = '\0';
  row->rsize = idx;

  editorUpdateSyntax(row->idx);
}

// Moving rows changes their indices. Keep idx in sync with the array so
// the syntax highlighter can find each row's neighbours after an edit.
void editorInsertRow(int at, char *s, size_t len) {
  if (at < 0 || at > E.numrows) return;

  E.row = (erow*)realloc(E.row, sizeof(erow) * (E.numrows + 1));
  memmove(&E.row[at + 1], &E.row[at], sizeof(erow) * (E.numrows - at));
  for (int j = at + 1; j <= E.numrows; j++) E.row[j].idx++;

  E.row[at].idx = at;

  E.row[at].size = len;
  E.row[at].chars = (char*)malloc(len + 1);
  memcpy(E.row[at].chars, s, len);
  E.row[at].chars[len] = '\0';

  E.row[at].rsize = 0;
  E.row[at].render = NULL;
  E.row[at].hl = NULL;
  E.row[at].hl_multiline_math = 0;  // A new row has no cached state.
  E.numrows++;
  editorUpdateRow(&E.row[at]);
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

void editorRowInsertChar(erow *row, int at, int c) {
  char ch = c;
  editorRowInsertString(row, at, &ch, 1);
}

void editorRowDelChar(erow *row, int at) {
  if (at < 0 || at >= row->size) return;
  memmove(&row->chars[at], &row->chars[at + 1], row->size - at);
  row->size--;
  editorUpdateRow(row);
  E.dirty++;
}


/*** editor operations ***/

void editorInsertChar(int c) {
  // The cursor can move past the last row before any text exists there.
  if (E.cy == E.numrows) {
    editorInsertRow(E.numrows, (char*)"", 0);
  }
  editorRowInsertChar(&E.row[E.cy], E.cx, c);
  E.cx++;
  duplicateChar(c, editorRowInsertChar);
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

// Clipboard text and generated TeX are data. Insert each line literally so
// a tab cannot run autocomplete and other bytes cannot invoke shortcuts.
static void editorInsertText(const char *text) {
  while (*text) {
    size_t len = strcspn(text, "\r\n");
    if (len) {
      if (E.cy == E.numrows) editorInsertRow(E.numrows, (char*)"", 0);
      editorRowInsertString(&E.row[E.cy], E.cx, text, len);
      E.cx += len;
      text += len;
    }
    if (*text) {
      if (text[0] == '\r' && text[1] == '\n') ++text;
      ++text;
      editorInsertNewline();
    }
  }
  clearHighlight();
  spellCheck();
  editorSetStatusMessage("");
  // Only a subsequent keyboard Tab may accept a suggestion at the new cursor.
  if (E.cy < E.numrows) detectSnippet(&E.row[E.cy]);
  else key_commands.canAutoComplete = 0;
}

void editorDelChar() {
  if (E.cy == E.numrows) return;
  if (E.cx == 0 && E.cy == 0) return;
  erow *row = &E.row[E.cy];
  if (E.cx > 0) {
    editorRowDelChar(row, E.cx - 1);
    E.cx--;
  } else {
    // At column zero, Backspace joins the lines. Keep the cursor at the join.
    E.cx = E.row[E.cy - 1].size;
    editorRowInsertString(&E.row[E.cy - 1], E.cx, row->chars, row->size);
    editorDelRow(E.cy);
    E.cy--;
  }
  duplicateDelete(editorRowDelChar);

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

// Ctrl-E rebuilds the last saved source. Unsaved edits stay in E.row.
void compileOnly() {
  if (!runTool(NULL, NULL, "TeX-edit-compile", E.filename))
    editorSetStatusMessage("Recompile failed.");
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
    if (line[0] == '!') {
      editorSetStatusMessage("%s", line);
      editorRefreshScreen();
      int c = editorReadKey();
      while ((linelen = getline(&line, &linecap, fp)) != -1 && c != 13) {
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

// After Ctrl-S, summarise the first recognised diagnostic in the message
// bar. TeX often prints the relevant source context on the next line.
void readTeXLog(FILE *fp) {
  char *line = NULL;
  char *line2 = NULL;
  size_t linecap = 0;
  ssize_t linelen;
  ssize_t linelen2;
  while ((linelen = getline(&line, &linecap, fp)) != -1) {
    if (strncmp(line, "LaTeX Warning: ", 14) == 0) {
      line[linelen - 1] = '\0';
      editorSetStatusMessage("%s", line);
      free(line);
      return;
    }
    if (strncmp(line, "! Missing ", 9) == 0) {
      line[linelen - 1] = ' ';
      if ((linelen2 = getline(&line2, &linecap, fp)) != -1) {
        line2[linelen2 - 1] = '\0';
        strcat(line, line2);
        editorSetStatusMessage("%s", line);
      } else {
              editorSetStatusMessage("Unknown Compiler Error");
      }
      free(line);
      return;
    }
    if (strncmp(line, "! Extra ", 7) == 0) {
      line[linelen - 1] = ' ';
      if ((linelen2 = getline(&line2, &linecap, fp)) != -1) {
        line2[linelen2 - 1] = '\0';
        strcat(line, line2);
        editorSetStatusMessage("%s", line);
      } else {
        editorSetStatusMessage("Unknown Compiler Error");
      }
      free(line);
      return;
    }
    if (strncmp(line, "! Emergency stop.", 14) == 0) {
      line[linelen - 1] = ' ';
      if ((linelen2 = getline(&line2, &linecap, fp)) != -1) {
        line2[linelen2 - 1] = '\0';
        strcat(line, line2);
        editorSetStatusMessage("%s", line);
    } else {
      editorSetStatusMessage("Unknown Compiler Error");
    }
      free(line);
      return;
    }
    if (strncmp(line, "!  ==> Fatal error occurred, no output PDF file produced!", 30) == 0) {
      line[linelen - 1] = '\0';
      editorSetStatusMessage("%s", line);
      free(line);
      return;
    }
  }
  editorSetStatusMessage("Compiled succesfully.");
  free(line);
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
    editorSetStatusMessage("Save failed. Check the compiler, figures and output path.");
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
  E.rx = 0;
  if (E.cy < E.numrows) {
    E.rx = editorRowCxToRx(&E.row[E.cy], E.cx);
  }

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
      int len = E.row[filerow].rsize - E.coloff;
      if (len < 0) len = 0;
      if (len > E.screencols) len = E.screencols;
      char *c = &E.row[filerow].render[E.coloff];
      unsigned char *hl = &E.row[filerow].hl[E.coloff];
      // Reverse video marks selected cells. Resetting it also clears the
      // foreground colour, so restore that colour before drawing more text.
      int current_color = -1;
      int j;
      for (j = 0; j < len; j++) {
        if (iscntrl(c[j])) {
          char sym = (c[j] <= 26) ? '@' + c[j] : '?';
          abAppend(ab, "\x1b[7m", 4);
          abAppend(ab, &sym, 1);
          abAppend(ab, "\x1b[m", 3);
          if (current_color != -1) {
            char buf[16];
            int clen = snprintf(buf, sizeof(buf), "\x1b[%dm", current_color);
            abAppend(ab, buf, clen);
          }
        } else if (hl[j] == HL_NORMAL) {
          if (current_color != -1) {
            abAppend(ab, "\x1b[39m", 5);
            current_color = -1;
          }
          if (highlightMark(filerow, E.coloff + j) ) {
            abAppend(ab, "\x1b[7m", 4);
            abAppend(ab, &c[j], 1);
            abAppend(ab, "\x1b[m", 3);
            if (current_color != -1) {
              char buf[16];
              int clen = snprintf(buf, sizeof(buf), "\x1b[%dm", current_color);
              abAppend(ab, buf, clen);
            }
          } else {
            abAppend(ab, &c[j], 1);
          }
        } else {
          int color = editorSyntaxToColor(hl[j]);
          if (color != current_color) {
            current_color = color;
            char buf[16];
            int clen = snprintf(buf, sizeof(buf), "\x1b[%dm", color);
            abAppend(ab, buf, clen);
          }
          if (highlightMark(filerow, E.coloff + j) ) {
            abAppend(ab, "\x1b[7m", 4);
            abAppend(ab, &c[j], 1);
            abAppend(ab, "\x1b[m", 3);
            if (current_color != -1) {
              char buf[16];
              int clen = snprintf(buf, sizeof(buf), "\x1b[%dm", current_color);
              abAppend(ab, buf, clen);
            }
          } else {
            abAppend(ab, &c[j], 1);
          }
        }
      }
      abAppend(ab, "\x1b[39m", 5);
    }

    abAppend(ab, "\x1b[K", 3);
    abAppend(ab, "\r\n", 2);
  }
}

void editorDrawStatusBar(struct abuf *ab) {
  abAppend(ab, "\x1b[7m", 4);
  char status[80], rstatus[80];
  int len = snprintf(status, sizeof(status), "%.20s - %d lines %s",
    E.filename ? E.filename : "[No Name]", E.numrows,
    E.dirty ? "(modified)" : "");
  int rlen = snprintf(rstatus, sizeof(rstatus), "%d/%d",
    E.cy + 1, E.numrows);
  if (len > E.screencols) len = E.screencols;
  abAppend(ab, status, len);
  while (len < E.screencols) {
    if (E.screencols - len == rlen) {
      abAppend(ab, rstatus, rlen);
      break;
    } else {
      abAppend(ab, " ", 1);
      len++;
    }
  }
  abAppend(ab, "\x1b[m", 3);
  abAppend(ab, "\r\n", 2);
}

void editorDrawMessageBar(struct abuf *ab) {
  abAppend(ab, "\x1b[K", 3);
  int msglen = strlen(E.statusmsg);
  if (msglen > E.screencols) msglen = E.screencols;
  if (msglen && time(NULL) - E.statusmsg_time < 5)
    abAppend(ab, E.statusmsg, msglen);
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
  display = XOpenDisplay(0);
  if (!display) {
    editorSetStatusMessage("Cannot open X display.");
    return;
  }
  int N = DefaultScreen(display);
  window = XCreateSimpleWindow(display, RootWindow(display, N), 0, 0, 1, 1, 0,
    BlackPixel(display, N), WhitePixel(display, N)
  );
  char *text = XPaste();
  XCloseDisplay(display);
  if (!text) {
    editorSetStatusMessage("Nothing to paste.");
    return;
  }

  editorInsertText(text);
  free(text);
}

static bool editorCopy(const char *chars) {
  // Stage the selection before launching xsel. If xsel exits early (e.g.
  // without a display), a broken pipe cannot kill the editor mid-cut.
  FILE *input = tmpfile();
  bool copied = false;
  if (input) {
    for (const char *p = chars; *p; ++p) {
      if (fputc(*p == '\r' ? '\n' : *p, input) == EOF) break;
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
      if (buflen != 0) buf[--buflen] = '\0';
    } else if (c == '\x1b') {
      editorSetStatusMessage("");
      free(buf);
      return NULL;
    } else if (c == '\r') {
      if (validate) error = validate(buf);
      if (error) continue;
      editorSetStatusMessage("");
      return buf;
    } else if (c < 128 && !iscntrl((unsigned char)c)) {
      if (buflen == bufsize - 1) {
        bufsize *= 2;
        buf = (char*)realloc(buf, bufsize);
        if (!buf) die("realloc");
      }
      buf[buflen++] = c;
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

// Shift-Up and Shift-Down repeat the horizontal selection steps across a
// line break. This includes the break in the text copied or cut by the user.
void editorShiftMoveCursor(int key) {
  switch (key) {
    case SHIFT_ARROW_LEFT:
      if (H.dir < 0) {
        highlightRemoveCharFromBack();
      } else if (E.cx <= 0) {
        if (E.cy > 0) {
          highlightInsertCharFront('\r');
        }
      } else if(E.cx - 1 < E.row[E.cy].size) {
        highlightInsertCharFront(E.row[E.cy].chars[E.cx-1]);
      }
      editorMoveCursor(ARROW_LEFT);
      break;

    case SHIFT_ARROW_RIGHT:
      if (H.dir > 0) {
        highlightRemoveCharFromFront();
      } else if (E.cx >= E.row[E.cy].size) {
        highlightInsertCharBack('\r');
      } else if(E.cx >= 0) {
        highlightInsertCharBack(E.row[E.cy].chars[E.cx]);
      }
      editorMoveCursor(ARROW_RIGHT);
      break;

    case SHIFT_ARROW_UP:
      if (E.cy == 0) {
        while (E.cx > 0) {
          editorShiftMoveCursor(SHIFT_ARROW_LEFT);
        }
      } else if (E.cy <= E.numrows) {
        int temp = E.cx;
        while (E.cx > 0) {
          editorShiftMoveCursor(SHIFT_ARROW_LEFT);
        }
        editorShiftMoveCursor(SHIFT_ARROW_LEFT);
        while (E.cx > temp) {
          editorShiftMoveCursor(SHIFT_ARROW_LEFT);
        }
      }
      break;

      case SHIFT_ARROW_DOWN:
        if (E.cy+1 == E.numrows) {
          while (E.cx < E.row[E.cy].size) {
            editorShiftMoveCursor(SHIFT_ARROW_RIGHT);
          }
        } else if ((E.cy >= 0) && (E.cy + 1 < E.numrows)) {
          int temp = E.cx;
          while (E.cx < E.row[E.cy].size) {
            editorShiftMoveCursor(SHIFT_ARROW_RIGHT);
          }
          editorShiftMoveCursor(SHIFT_ARROW_RIGHT);
          while (E.cx < E.row[E.cy].size && E.cx < temp) {
            editorShiftMoveCursor(SHIFT_ARROW_RIGHT);
          }
        }
        break;

    default:
    {
      editorSetStatusMessage("An error has occured. Wrong use of editorShiftMoveCursor.");
      break; 
    }
  }
}

// Ctrl-Left and Ctrl-Right only navigate. The vertical shortcuts change
// text, so swapRow and editorInsertNewline handle marking the file dirty.
void editorCtrlMoveCursor(int key) {
  switch (key) {
    case CTRL_ARROW_LEFT:
    {
      editorProcessKeypress(ARROW_LEFT);
      while (E.cx > 0 && E.row[E.cy].render[E.cx-1] == ' ') {
        editorProcessKeypress(ARROW_LEFT);
      }
      while (E.cx > 0 && E.row[E.cy].render[E.cx-1] != ' ') {
        editorProcessKeypress(ARROW_LEFT);
      }
      break;
    }
    case CTRL_ARROW_RIGHT:
    {
      editorProcessKeypress(ARROW_RIGHT);
      if (E.cy == E.numrows) break;
      while (E.cx < E.row[E.cy].size && E.row[E.cy].render[E.cx] == ' ') {
        editorProcessKeypress(ARROW_RIGHT);
      }
      while (E.cx < E.row[E.cy].size && E.row[E.cy].render[E.cx] != ' ') {
        editorProcessKeypress(ARROW_RIGHT);
      }
      break;
    }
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

void editorCtrlShiftMoveCursor(int key) {
  switch (key) {
    case CTRL_SHIFT_ARROW_LEFT:
    {
      editorShiftMoveCursor(SHIFT_ARROW_LEFT);
      while (E.cx > 0 && E.row[E.cy].render[E.cx-1] == ' ') {
        editorShiftMoveCursor(SHIFT_ARROW_LEFT);
      }
      while (E.cx > 0 && E.row[E.cy].render[E.cx-1] != ' ') {
        editorShiftMoveCursor(SHIFT_ARROW_LEFT);
      }
      break;
    }
    case CTRL_SHIFT_ARROW_RIGHT:
    {
      editorShiftMoveCursor(SHIFT_ARROW_RIGHT);
      while (E.cx < E.row[E.cy].size && E.row[E.cy].render[E.cx] == ' ') {
        editorShiftMoveCursor(SHIFT_ARROW_RIGHT);
      }
      while (E.cx < E.row[E.cy].size && E.row[E.cy].render[E.cx] != ' ') {
        editorShiftMoveCursor(SHIFT_ARROW_RIGHT);
      }
      break;
    }
    default:
    {
      editorSetStatusMessage("An error has occured. Wrong use of editorCtrlShiftMoveCursor.");
      break;
    }
  }
}

void editorMoveCursor(int key) {
  erow *row = (E.cy >= E.numrows) ? NULL : &E.row[E.cy];
  switch (key) {
    case ARROW_LEFT:
      if (E.cx != 0) {
        E.cx--;
      } else if (E.cy > 0) {
        E.cy--;
        E.cx = E.row[E.cy].size;
      }
      break;
    case ARROW_RIGHT:
      if (row && E.cx < row->size) {
        E.cx++;
      } else if (row && E.cx == row->size) {
        E.cy++;
        E.cx = 0;
      }
      break;
    case ARROW_UP:
      if (E.cy != 0) {
        E.cy--;
      }
      break;
    case ARROW_DOWN:
      if (E.cy  < E.numrows ) {
        E.cy++;
      }
      break;
  }

  row = (E.cy >= E.numrows) ? NULL : &E.row[E.cy];
  int rowlen = row ? row->size : 0;
  if (E.cx > rowlen) {
    E.cx = rowlen;
  }
}

void editorProcessKeypress(int c) { 
  editorSetStatusMessage("%d char", c);
  // On systems with signed char, the UTF-8 bytes for Æ, Ø, Å and their
  // lowercase forms arrive as negative values. The shared lead byte (0xC3)
  // falls through to the c < 0 return. The second byte selects a TeX macro.
  switch (c) {
    case -123:
      editorInsertChar('{');      
      editorInsertChar(92);
      editorInsertChar('A');      
      editorInsertChar('A');      
      editorInsertChar('}');      
      detectSnippet(&E.row[E.cy]);
      spellCheck();
      clearHighlight();
      break;
    case -122:
      editorInsertChar('{');      
      editorInsertChar(92);
      editorInsertChar('A');      
      editorInsertChar('E');      
      editorInsertChar('}');      
      detectSnippet(&E.row[E.cy]);
      spellCheck();
      clearHighlight();
      break;
    case -104:
      editorInsertChar('{');      
      editorInsertChar(92);
      editorInsertChar('O');
      editorInsertChar('}');      
      detectSnippet(&E.row[E.cy]);
      spellCheck();
      clearHighlight();
      break;
    case -91:
      editorInsertChar('{');      
      editorInsertChar(92);
      editorInsertChar('a');      
      editorInsertChar('a');      
      editorInsertChar('}');      
      detectSnippet(&E.row[E.cy]);
      spellCheck();
      clearHighlight();
      break;
    case -90:
      editorInsertChar('{');      
      editorInsertChar(92);
      editorInsertChar('a');      
      editorInsertChar('e');      
      editorInsertChar('}');      
      detectSnippet(&E.row[E.cy]);
      spellCheck();
      clearHighlight();
      break;
    case -72:
      editorInsertChar('{');      
      editorInsertChar(92);
      editorInsertChar('o');      
      editorInsertChar('}');      
      detectSnippet(&E.row[E.cy]);
      spellCheck();
      clearHighlight();
      break;
    default:
      break;
  }
  if (c < 0) {
    return;
  }
  switch (c) {
    case '\r':
      editorInsertNewline();
      spellCheck();
      break;

    case CTRL_KEY('A'):
      break;

    case CTRL_KEY('B'):
      break;

    case CTRL_KEY('C'):
      if (H.size < 2) {
        editorSetStatusMessage("Nothing to copy.");
      } else  {
        editorCopy(H.chars);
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
      if (H.size < 2) {
        editorSetStatusMessage("Nothing to cut.");
      } else if (editorCopy(H.chars)) {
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
      editorCtrlShiftMoveCursor(c);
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
      if (H.size == 1) {
        if (c == DEL_KEY) editorMoveCursor(ARROW_RIGHT);
        editorDelChar();
      } else if (H.size > 1) {
        // A rightward selection ends with the cursor after the text, so
        // repeated Backspace removes it. For a leftward selection the
        // cursor is before the text, so step right before each deletion.
        if (H.dir < 0) {
          for (int i = 0; i < H.size - 1; i++) {
            editorDelChar();
          }
        } else if (H.dir > 0) {
          for (int i = 0; i < H.size - 1; i++) {
            editorMoveCursor(ARROW_RIGHT);
            editorDelChar();
          }
        }
      }
      clearHighlight();
      detectSnippet(&E.row[E.cy]);
      spellCheck();
      break;

    case PAGE_UP:
    case PAGE_DOWN:
      {
        if (c == PAGE_UP) {
          E.cy = E.rowoff;
        } else if (c == PAGE_DOWN) {
          E.cy = E.rowoff + E.screenrows - 1;
          if (E.cy > E.numrows) E.cy = E.numrows;
        }
        int times = E.screenrows;
        while (times--)
          editorMoveCursor(c == PAGE_UP ? ARROW_UP : ARROW_DOWN);
      }
      clearHighlight();
      break;

    case ARROW_UP:
    case ARROW_DOWN:
    case ARROW_LEFT:
    case ARROW_RIGHT:
      editorMoveCursor(c);
      detectSnippet(&E.row[E.cy]);
      spellCheck();
      clearHighlight();
      break;

    case '\x1b':
      break;
    case 29:
      break;

    default:
      editorInsertChar(c);
      detectSnippet(&E.row[E.cy]);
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
  E.row = NULL;
  E.dirty = 0;
  E.filename = NULL;
  E.statusmsg[0] = '\0';
  E.statusmsg_time = 0;

  H.size = 0;
  highlightInsertCharFront('\0');
  H.hx = NULL;
  H.hy = NULL;
  H.dir = 0;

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
