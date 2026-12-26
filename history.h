#pragma once

// A change replaces a byte range in one row or a range of complete rows
// (byte == -1, LF after each row). In particular "" and "\n" are distinct
// at virtual EOF. No row pointers or derived syntax caches enter history.
struct Change {
  int row, byte;
  std::string removed, inserted;
};

struct Caret {
  Position cursor, anchor;
  bool selecting;
};

static Caret caret() { return {{E.cy, E.cx}, anchor, selecting}; }

static void restoreCaret(Caret c) {
  E.cy = c.cursor.row;
  E.cx = c.cursor.byte;
  anchor = c.anchor;
  selecting = c.selecting;
}

struct Edit {
  Caret before, after;
  std::vector<Change> changes;
  std::string addedFigure;
};

static std::string pendingFigures;
static std::vector<Edit> history;
static size_t historyPos, savedPos;
static Edit transaction;
static bool recording, joinTyping;

static void startEdit() {
  transaction = {};
  transaction.before = caret();
  recording = true;
}

static void recordChange(int row, int byte, std::string_view oldText, std::string_view newText) {
  if (!recording) return;
  transaction.changes.push_back({row, byte, std::string(oldText), std::string(newText)});
}

static void finishEdit(bool typing) {
  recording = false;
  if (transaction.changes.empty()) {
    joinTyping = false;
    return;
  }
  transaction.after = caret();
  if (typing && joinTyping && historyPos == history.size() && historyPos != savedPos) {
    auto &previous = history.back();
    previous.after = transaction.after;
    for (auto &change : transaction.changes) {
      auto &last = previous.changes.back();
      if (last.byte >= 0 && last.row == change.row && last.removed.empty() &&
          change.removed.empty() && last.byte + (int)last.inserted.size() == change.byte)
        last.inserted += change.inserted;
      else
        previous.changes.push_back(std::move(change));
    }
  } else {
    if (savedPos > historyPos) savedPos = std::string::npos;
    history.resize(historyPos);
    history.push_back(std::move(transaction));
    ++historyPos;
  }
  joinTyping = typing;
  E.dirty = historyPos != savedPos;
}

static void rememberSave() {
  savedPos = historyPos;
  // Imported figures now live in the archive and survive future saves.
  if (!pendingFigures.empty()) {
    for (size_t i = 0; i < savedPos; ++i) history[i].addedFigure.clear();
    pendingFigures.clear();
  }
  E.dirty = 0;
}

static std::string_view sourceLine(int row) {
  if (row >= E.numrows) return {};
  return {E.row[row].chars, (size_t)E.row[row].size};
}

static std::string rowBlock(int at, int count) {
  std::string text;
  for (int i = at; i < at + count; ++i) {
    text += sourceLine(i);
    text += '\n';
  }
  return text;
}

// Batch independent edits (block operations, replace-all and history replay)
// so changes to delimiters propagate through the affected rows only once.
static int firstChanged = INT_MAX, lastChanged = -1;

static void changedRows(int first, int last) {
  firstChanged = std::min(firstChanged, first);
  lastChanged = std::max(lastChanged, last);
  markEdited();
}

static void flushChanges() {
  if (lastChanged >= 0) editorUpdateSyntax(firstChanged, lastChanged);
  firstChanged = INT_MAX;
  lastChanged = -1;
}

static void replaceRows(int at, int count, std::string_view text) {
  int added = std::count(text.begin(), text.end(), '\n');
  if (recording) recordChange(at, -1, rowBlock(at, count), text);
  for (int i = at; i < at + count; ++i) editorFreeRow(&E.row[i]);
  if (added > count) {
    openRowGap(at + count, added - count);
  } else if (added < count) {
    memmove(E.row + at + added, E.row + at + count,
            sizeof(erow) * (E.numrows - at - count));
    E.numrows -= count - added;
    for (int i = at + added; i < E.numrows; ++i) E.row[i].idx = i;
  }
  for (int i = 0; i < added; ++i) {
    size_t n = text.find('\n');
    auto *row = newRow(at + i, n);
    memcpy(row->chars, text.data(), n);
    renderRow(row);
    text.remove_prefix(n + 1);
  }
  // Also visit the first surviving row if a deletion changed its input.
  changedRows(at, at + added);
}

static void replaceBytes(int y, int at, int count, std::string_view text) {
  auto old = sourceLine(y).substr(at, count);
  if (old == text) return;
  recordChange(y, at, old, text);
  auto &row = E.row[y];
  size_t size = row.size - count + text.size();
  if (size >= INT_MAX) die("row too long");
  if (size > (size_t)row.size) {
    row.chars = (char*)realloc(row.chars, size + 1);
    if (!row.chars) die("realloc");
  }
  memmove(row.chars + at + text.size(), row.chars + at + count,
          row.size - at - count + 1);
  if (!text.empty()) memcpy(row.chars + at, text.data(), text.size());
  row.size = size;
  renderRow(&row);
  changedRows(y, y);
}

static void replay(bool redo) {
  if (redo ? historyPos == history.size() : historyPos == 0) {
    editorSetStatusMessage("Nothing to %s.", redo ? "redo" : "undo");
    return;
  }
  recording = false;
  auto &edit = history[redo ? historyPos++ : --historyPos];
  auto apply = [redo](const Change &change) {
    auto &old = redo ? change.removed : change.inserted;
    auto &text = redo ? change.inserted : change.removed;
    if (change.byte < 0)
      replaceRows(change.row, std::count(old.begin(), old.end(), '\n'), text);
    else
      replaceBytes(change.row, change.byte, old.size(), text);
  };
  if (redo) {
    for (auto &change : edit.changes) apply(change);
    pendingFigures += edit.addedFigure;
  } else {
    for (auto i = edit.changes.rbegin(); i != edit.changes.rend(); ++i) apply(*i);
    pendingFigures.resize(pendingFigures.size() - edit.addedFigure.size());
  }
  restoreCaret(redo ? edit.after : edit.before);
  E.dirty = historyPos != savedPos;
  editorSetStatusMessage(redo ? "Redone." : "Undone.");
}
