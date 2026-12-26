#pragma once

// Literal, case-sensitive, non-overlapping matches on grapheme boundaries.
// The preview is transient and never changes the syntax or the document.
static std::string lastQuery;
static std::vector<Position> matches;
static int previewLength;

static void scanMatches(const std::string &query) {
  matches.clear();
  if (query.empty()) return;
  for (int y = 0; y < E.numrows; ++y) {
    auto line = sourceLine(y);
    // Both sets of offsets increase monotonically, even after rejecting
    // a partial grapheme. Avoid rescanning the line for each occurrence.
    int start = 0, end = 0;
    auto boundary = [&](int &from, int offset) {
      while (from < offset) from = utf8::next(line.data(), line.size(), from);
      return from == offset;
    };
    size_t pos = 0;
    while ((pos = line.find(query, pos)) != line.npos) {
      if (boundary(start, pos) && boundary(end, pos + query.size())) {
        matches.push_back({y, (int)pos});
        pos += query.size();
      } else ++pos;
    }
  }
}

static bool searchHighlight(Position p) {
  if (!previewLength) return false;
  auto it = std::upper_bound(matches.begin(), matches.end(), p, before);
  if (it == matches.begin()) return false;
  --it;
  return it->row == p.row && p.byte < it->byte + previewLength;
}

static void showMatch(Position p, int length) {
  restoreCaret({p, {p.row, p.byte + length}, true});
}

static void findAgain(bool backwards) {
  if (lastQuery.empty()) {
    editorSetStatusMessage("Use Ctrl+F to search first.");
    return;
  }
  scanMatches(lastQuery);
  if (matches.empty()) {
    editorSetStatusMessage("No matches.");
    return;
  }
  Position p{E.cy, E.cx};
  auto it = backwards ? std::lower_bound(matches.begin(), matches.end(), p, before)
                      : std::upper_bound(matches.begin(), matches.end(), p, before);
  if (backwards) {
    if (it == matches.begin()) it = matches.end();
    --it;
  } else if (it == matches.end()) it = matches.begin();
  showMatch(*it, lastQuery.size());
  editorSetStatusMessage("Match %zu/%zu", (size_t)(it - matches.begin()) + 1, matches.size());
}

// Edit each affected line once for Replace All, even when replacing a
// single character in a long line. No new occurrence is searched again.
static size_t replaceMatches(size_t first, const std::string &replacement) {
  std::rotate(matches.begin(), matches.begin() + first, matches.end());
  size_t changed = 0;
  bool all = false;
  clearHighlight();
  for (size_t i = 0; i < matches.size();) {
    auto p = matches[i];
    int shift = 0;
    size_t stop = i + 1;
    while (stop < matches.size() && matches[stop].row == p.row &&
           matches[stop].byte > matches[stop - 1].byte) ++stop;
    while (i < stop) {
      int at = matches[i].byte + shift;
      if (!all) {
        showMatch({p.row, at}, lastQuery.size());
        editorSetStatusMessage("Replace %zu/%zu? [Y]es [N]o [A]ll [Esc] stop", i+1, matches.size());
        editorRefreshScreen();
        int key = editorReadKey();
        if (key == 27) {
          editorSetStatusMessage("Stopped. Replaced %zu.", changed);
          return changed;
        }
        if (key == 'n' || key == 'N') { ++i; continue; }
        if (key == 'a' || key == 'A') all = true;
        if (!all && key != 'y' && key != 'Y') continue;
      }
      size_t limit = all ? stop : i + 1;
      auto line = sourceLine(p.row);
      std::string result;
      int end = at;
      for (; i < limit; ++i) {
        int pos = matches[i].byte + shift;
        result += line.substr(end, pos - end);
        result += replacement;
        end = pos + lastQuery.size();
        ++changed;
      }
      replaceBytes(p.row, at, end - at, result);
      shift += (int)result.size() - (end - at);
      E.cy = p.row;
      E.cx = at + result.size();
      snapCursor();
      clearHighlight();
      if (!all) flushChanges();
    }
  }
  editorSetStatusMessage("Replaced %zu.", changed);
  return changed;
}

// Keep undo local to each input field. Search keystrokes, including
// control keys, must never be dispatched as document edits.
struct SearchField {
  struct Step {
    bool erase;
    std::string bytes;
  };
  std::string text;
  std::vector<Step> undo, redo;
  void apply(const Step &step, bool reverse) {
    if (step.erase != reverse) text.resize(text.size() - step.bytes.size());
    else text += step.bytes;
  }
  bool edit(int key) {
    if (key == CTRL_KEY('Z') || key == CTRL_KEY('Y') || key == REDO_KEY) {
      bool back = key == CTRL_KEY('Z');
      auto &from = back ? undo : redo;
      if (from.empty()) return false;
      apply(from.back(), back);
      (back ? redo : undo).push_back(std::move(from.back()));
      from.pop_back();
      return true;
    }
    bool erase = key == BACKSPACE || key == CTRL_KEY('H') || key == DEL_KEY;
    if (erase ? text.empty() : key < 32 || key > 0x10ffff) return false;
    redo.clear();
    if (erase) {
      undo.push_back({true, text.substr(utf8::previous(text.data(), text.size()))});
    } else {
      char bytes[4];
      undo.push_back({false, std::string(bytes, utf8::encode(key, bytes))});
    }
    apply(undo.back(), false);
    return true;
  }
};

static void searchPrompt(bool replace) {
  auto original = caret();
  int top = E.rowoff, left = E.coloff;
  auto restoreView = [&] {
    restoreCaret(original);
    E.rowoff = top;
    E.coloff = left;
  };
  SearchField query, replacement;
  bool second = false;
  size_t index = 0;
  matches.clear();
  while (true) {
    if (matches.empty()) restoreCaret(original);
    else showMatch(matches[index], query.text.size());
    previewLength = query.text.size();
    if (second)
      editorSetStatusMessage("Replace with: %s  [Enter] review [Tab] find", replacement.text.c_str());
    else
      editorSetStatusMessage("%s: %s  %zu/%zu  [Up/Down] match [Enter] %s",
          replace ? "Find to replace" : "Find", query.text.c_str(),
          matches.empty() ? 0 : index + 1, matches.size(), replace ? "next" : "accept");
    editorRefreshScreen();
    int key = editorReadKey();
    previewLength = 0;
    if (key == 27) {
      restoreView();
      editorSetStatusMessage("");
      return;
    }
    if (key == CTRL_KEY('R')) {
      replace = !replace;
      second = false;
    } else if (key == '\t' || key == BACK_TAB) {
      replace = true;
      second = !second;
    } else if (key == '\r') {
      if (matches.empty()) continue;
      if (replace && !second) { second = true; continue; }
      lastQuery = query.text;
      if (replace) {
        if (!replaceMatches(index, replacement.text)) restoreView();
      } else editorSetStatusMessage("Match %zu/%zu", index + 1, matches.size());
      return;
    } else if (key == ARROW_UP || key == SHIFT_F3 || key == ARROW_DOWN || key == F3) {
      if (!matches.empty()) {
        bool previous = key == ARROW_UP || key == SHIFT_F3;
        index = (index + (previous ? matches.size() - 1 : 1)) % matches.size();
      }
    } else if (second) {
      replacement.edit(key);
    } else if (query.edit(key)) {
      scanMatches(query.text);
      auto it = std::lower_bound(matches.begin(), matches.end(), original.cursor, before);
      index = it == matches.end() ? 0 : it - matches.begin();
    }
  }
}

static const char *validateLine(const char *text) {
  int n;
  auto end = text + strlen(text);
  auto result = std::from_chars(text, end, n);
  return result.ec == std::errc{} && result.ptr == end && n > 0 && n <= E.numrows
      ? nullptr : "Enter an existing line number.";
}

static void goToLine() {
  char *line = editorPrompt("Go to line: %s", validateLine);
  if (!line) return;
  E.cy = atoi(line) - 1;
  E.cx = 0;
  clearHighlight();
  free(line);
}
