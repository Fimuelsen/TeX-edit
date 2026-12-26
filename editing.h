#pragma once

// A selection ending at column zero does not touch the following line.
// Preserve both direction and selection when adding/removing line prefixes.
static void editLines(Action action) {
  Position start, end;
  bool selected = selection(start, end);
  int first = selected ? start.row : E.cy;
  int last = selected ? end.row - (end.byte == 0) : E.cy;
  if (first >= E.numrows) return;
  auto indent = [](std::string_view s) {
    auto n = s.find_first_not_of(" \t");
    return n == s.npos ? s.size() : n;
  };
  if (action == Action::Toggle) {
    action = Action::Uncomment;
    for (int y = first; y <= last; ++y) {
      auto s = sourceLine(y);
      if (s.substr(indent(s), 1) != "%") {
        action = Action::Comment;
        break;
      }
    }
  }
  for (int y = first; y <= last; ++y) {
    auto s = sourceLine(y);
    int at = indent(s), remove = 0;
    std::string_view insert;
    if (action == Action::Comment) insert = "% ";
    if (action == Action::Uncomment && s.substr(at, 1) == "%")
      remove = s.substr(at, 2) == "% " ? 2 : 1;
    if (action == Action::Tab) {
      at = 0;
      insert = "\t";
    }
    if (action == Action::Unindent) {
      at = 0;
      if (s.substr(0, 1) == "\t") remove = 1;
      else while (remove < 4 && s.substr(remove, 1) == " ") ++remove;
    }
    if (!remove && insert.empty()) continue;
    replaceBytes(y, at, remove, insert);
    auto adjust = [&](int &pos) {
      if (pos >= at && !(selected && pos == 0))
        pos = std::max(at, pos - remove) + (int)insert.size();
      pos = utf8::ceilBoundary(E.row[y].chars, E.row[y].size, pos);
    };
    if (E.cy == y) adjust(E.cx);
    if (selected && anchor.row == y) adjust(anchor.byte);
  }
}

// Work with the selected source bytes, including literal tabs.
static std::string selectedText(Position start, Position end) {
  if (start.row == end.row)
    return std::string(sourceLine(start.row).substr(start.byte, end.byte - start.byte));
  std::string result(sourceLine(start.row).substr(start.byte));
  for (int i = start.row + 1; i <= end.row; ++i) {
    result += '\n';
    result += sourceLine(i).substr(0, i == end.row ? end.byte : std::string::npos);
  }
  return result;
}

// Only look through rows connected by this math context. The tokenizer
// excludes escaped backslashes, comments and literal examples.
static bool unwrapAtCursor(std::string_view left, std::string_view right) {
  if (E.cy == E.numrows) return false;
  auto math = left == "\\(" ? MathDelimiter::Parenthesis : MathDelimiter::Bracket;
  int first = E.cy;
  while (first > 0 && E.row[first - 1].state.math == math) --first;
  std::optional<Position> opening;
  for (int y = first; y < E.numrows; ++y) {
    for (const auto &t : E.row[y].tokens()) {
      if (t.kind != tex::Kind::Symbol || E.row[y].hl[t.start] != HL_MATH) continue;
      auto symbol = sourceLine(y).substr(t.start, t.end - t.start);
      if (symbol == left) {
        if (before({E.cy, E.cx}, {y, t.end})) return false;
        opening = Position{y, t.start};
      } else if (symbol == right && opening) {
        if (!before({y, t.start}, {E.cy, E.cx})) {
          int close = t.start;
          replaceBytes(y, close, right.size(), {});
          replaceBytes(opening->row, opening->byte, left.size(), {});
          if (E.cy == opening->row) E.cx -= left.size();
          snapCursor();
          return true;
        }
        opening.reset();
      }
    }
    if (E.row[y].state.math != math) break;
  }
  return false;
}

static void wrapText(std::string left, std::string right, bool toggle = false) {
  Position start, end;
  if (!selection(start, end)) {
    if (toggle && unwrapAtCursor(left, right)) return;
    int byte = E.cx;
    if (editorInsertText((left + right).c_str())) {
      E.cx = byte + left.size();
      snapCursor();
    }
    return;
  }

  bool reversed = before({E.cy, E.cx}, anchor);
  if (end.row == E.numrows) end = {E.numrows - 1, E.row[E.numrows - 1].size};
  auto first = sourceLine(start.row), last = sourceLine(end.row);
  bool unwrap = toggle && start.byte >= (int)left.size() &&
      first.substr(start.byte - left.size(), left.size()) == left &&
      last.substr(end.byte, right.size()) == right;
  // Accept either the body alone or a selection including both delimiters.
  if (!unwrap && toggle && first.substr(start.byte, left.size()) == left &&
      end.byte >= (int)right.size() && last.substr(end.byte - right.size(), right.size()) == right &&
      (start.row != end.row || end.byte - start.byte >= (int)(left.size() + right.size()))) {
    start.byte += left.size();
    end.byte -= right.size();
    unwrap = true;
  }
  if (unwrap) {
    replaceBytes(end.row, end.byte, right.size(), {});
    replaceBytes(start.row, start.byte - left.size(), left.size(), {});
  } else {
    replaceBytes(end.row, end.byte, 0, right);
    replaceBytes(start.row, start.byte, 0, left);
  }
  int shift = unwrap ? -(int)left.size() : (int)left.size();
  start.byte += shift;
  if (start.row == end.row) end.byte += shift;
  restoreCaret({reversed ? start : end, reversed ? end : start, true});
  snapCursor();
}

static const char *validateEnvironment(const char *name) {
  if (!*name || strpbrk(name, " \t{}\\%"))
    return "Enter a literal environment name, e.g. equation*.";
  return nullptr;
}

static void surround() {
  char *name = editorPrompt("Environment: %s", validateEnvironment);
  if (!name) return;
  std::string opening = std::string("\\begin{") + name + "}\n";
  std::string closing = std::string("\\end{") + name + "}";
  free(name);
  Position start{E.cy, E.cx}, end = start;
  bool selected = selection(start, end);
  bool trailingLine = selected && !end.byte && end.row < E.numrows;
  Position bodyEnd = end;
  if (selected && !end.byte) bodyEnd = {end.row - 1, E.row[end.row - 1].size};
  std::string body = selectedText(start, bodyEnd);
  std::string text = opening + "    ";
  for (char c : body) {
    text += c;
    if (c == '\n') text += "    ";
  }
  text += "\n" + closing;
  if (trailingLine) text += '\n';
  if (selected) eraseSelection(start, trailingLine ? end : bodyEnd);
  if (editorInsertText(text.c_str())) {
    E.cy = start.row + 1;
    E.cx = 4;
  }
}

struct EnvironmentSite {
  int row;
  tex::Token token;
};

struct EnvironmentPair { EnvironmentSite open, close; };

// This explicit command can start anywhere in the body, even on an end
// command. Stop at the first well-nested pair enclosing the cursor.
static std::optional<EnvironmentPair> enclosingEnvironment() {
  std::vector<EnvironmentSite> stack;
  Position cursor{E.cy, E.cx};
  for (int y = 0; y < E.numrows; ++y) {
    for (const auto &t : E.row[y].tokens()) {
      if (t.kind == tex::Kind::Begin) {
        stack.push_back({y, t});
      } else if (t.kind == tex::Kind::Incomplete) {
        stack.clear();
      } else if (t.kind == tex::Kind::End && !stack.empty()) {
        auto open = stack.back();
        stack.pop_back();
        if (open.token.environment(sourceLine(open.row)) != t.environment(sourceLine(y))) {
          stack.clear();
          continue;
        }
        if (!before(cursor, {open.row, open.token.start}) && !before({y, t.argEnd+1}, cursor))
          return EnvironmentPair{open, {y, t}};
      }
    }
  }
  return {};
}

static void environmentCommand(bool rename) {
  auto pair = enclosingEnvironment();
  if (!pair) {
    editorSetStatusMessage("No matching environment.");
    return;
  }
  auto a = pair->open, b = pair->close;
  if (!rename) {
    auto target = E.cy == b.row && E.cx >= b.token.start ? a : b;
    E.cy = target.row;
    E.cx = target.token.start;
    clearHighlight();
    return;
  }
  char *name = editorPrompt("New environment name: %s", validateEnvironment);
  if (!name) return;
  // Edit right to left so a same-line pair retains valid offsets.
  for (auto site : {b, a}) {
    int from = site.token.argStart, to = site.token.argEnd;
    replaceBytes(site.row, from, to - from, name);
    if (E.cy == site.row && E.cx >= from)
      E.cx = from + (int)strlen(name) + std::max(0, E.cx - to);
  }
  free(name);
  clearHighlight();
  snapCursor();
}
