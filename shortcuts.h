#pragma once

#include <charconv>
#include <string_view>

// Extra terminal keys are outside the Unicode range. Only the decoder
// depends on terminal-specific sequence numbers.
enum SpecialKey {
  UNKNOWN_KEY = INVALID_UTF8 + 1, BACK_TAB, REDO_KEY, TOGGLE_COMMENT,
  CTRL_DELETE, CTRL_BACKSPACE, CTRL_HOME, CTRL_END, SHIFT_HOME, SHIFT_END,
  CTRL_SHIFT_HOME, CTRL_SHIFT_END, F1, F2, F3, F4, F5, F6, F7, F8, F9, F10,
  F11, F12, SHIFT_F3, SHIFT_F7, SHIFT_F8, PREFIX_BASE
};

static int modifiedKey(int key, int modifier) {
  if (modifier == 1) return key;
  if (modifier == 2) {
    switch (key) {
      case '\t': return BACK_TAB;
      case F3: return SHIFT_F3;
      case F7: return SHIFT_F7;
      case F8: return SHIFT_F8;
      case HOME_KEY: return SHIFT_HOME;
      case END_KEY: return SHIFT_END;
      case ARROW_LEFT: return SHIFT_ARROW_LEFT;
      case ARROW_RIGHT: return SHIFT_ARROW_RIGHT;
      case ARROW_UP: return SHIFT_ARROW_UP;
      case ARROW_DOWN: return SHIFT_ARROW_DOWN;
    }
  }
  if (modifier == 5 || modifier == 6) {
    bool shift = modifier == 6;
    if (shift && (key == 'z' || key == 'Z')) return REDO_KEY;
    if (!shift) {
      if (key == '/') return TOGGLE_COMMENT;
      if (key >= 'a' && key <= 'z') return CTRL_KEY(key);
      if (key >= 'A' && key <= 'Z') return CTRL_KEY(key);
    }
    switch (key) {
      case DEL_KEY: return CTRL_DELETE;
      case BACKSPACE: return CTRL_BACKSPACE;
      case HOME_KEY: return shift ? CTRL_SHIFT_HOME : CTRL_HOME;
      case END_KEY: return shift ? CTRL_SHIFT_END : CTRL_END;
      case ARROW_LEFT: return shift ? CTRL_SHIFT_ARROW_LEFT : CTRL_ARROW_LEFT;
      case ARROW_RIGHT: return shift ? CTRL_SHIFT_ARROW_RIGHT : CTRL_ARROW_RIGHT;
      case ARROW_UP: return shift ? ARROW_UP : CTRL_ARROW_UP;
      case ARROW_DOWN: return shift ? ARROW_DOWN : CTRL_ARROW_DOWN;
    }
  }
  return UNKNOWN_KEY;
}

// Accept legacy CSI/SS3, xterm modifyOtherKeys and CSI-u (including Kitty).
// Never let an unknown function-key sequence leak bytes into the document.
static int decodeSequence(std::string_view seq) {
  char final = seq.back();
  seq.remove_suffix(1);
  int params[] = {1, 1, 0};
  int count = 0;
  while (!seq.empty()) {
    if (count == 3) return UNKNOWN_KEY;
    auto sep = seq.find(';');
    auto field = seq.substr(0, sep);
    auto value = field.substr(0, field.find(':'));
    auto result = std::from_chars(value.data(), value.data()+value.size(), params[count]);
    if (result.ec != std::errc{} || result.ptr != value.data()+value.size() ||
        params[count] < 0) return UNKNOWN_KEY;
    ++count;
    if (sep == seq.npos) break;
    seq.remove_prefix(sep + 1);
  }
  int number = params[0], mod = params[1];
  if (final == 'u' || (final == '~' && number == 27 && count == 3)) {
    int code = final == 'u' ? number : params[2];
    if (code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff)) return UNKNOWN_KEY;
    if (code >= 57364 && code <= 57375) code = F1 + code - 57364;
    else if (code >= 57344 && code <= 63743) return UNKNOWN_KEY;
    return modifiedKey(code, mod);
  }
  int key;
  switch (final) {
    case 'A': key = ARROW_UP; break;
    case 'B': key = ARROW_DOWN; break;
    case 'C': key = ARROW_RIGHT; break;
    case 'D': key = ARROW_LEFT; break;
    case 'H': key = HOME_KEY; break;
    case 'F': key = END_KEY; break;
    case 'Z': return BACK_TAB;
    case 'P': case 'Q': case 'R': case 'S': key = F1 + final - 'P'; break;
    case '~':
      switch (number) {
        case 1: case 7: key = HOME_KEY; break;
        case 3: key = DEL_KEY; break;
        case 4: case 8: key = END_KEY; break;
        case 5: key = PAGE_UP; break;
        case 6: key = PAGE_DOWN; break;
        default:
          if (number >= 11 && number <= 15) key = F1 + number - 11;
          else if (number >= 17 && number <= 21) key = F6 + number - 17;
          else if (number == 23 || number == 24) key = F11 + number - 23;
          else return UNKNOWN_KEY;
      }
      break;
    default: return UNKNOWN_KEY;
  }
  return modifiedKey(key, mod);
}

enum class Action {
  Text, Ignore, Reserved, Help, Prefix, Quit, Discard, Save, SaveAs, Extract,
  Compile, Log, Viewer, Figure, Undo, Redo, Copy, Cut, Paste, SelectAll, Cancel,
  Find, Replace, Next, Previous, GoTo, Comment, Uncomment, Toggle, Tab, Unindent,
  Bold, Underline, Italic, InlineMath, DisplayMath, Surround, Jump, Rename,
  Label, Reference, Citation, Move, Select, Word, SelectWord, Swap, HomeEnd,
  Page, Newline, Delete, Invalid
};

struct Binding {
  int key;
  const char *label;
  Action action;
  const char *description;
};

constexpr int chord(char c) { return PREFIX_BASE + c; }

// The same entries drive dispatch, shortcut help, and reservations. Prompts
// read their own keys and never dispatch document actions.
static constexpr Binding bindings[] = {
  {F1, "F1", Action::Help, "Shortcut help"},
  {CTRL_KEY('T'), "Ctrl+T", Action::Prefix, "Extended shortcuts"},
  {chord('?'), "Ctrl+T ?", Action::Help, "Shortcut help"},
  {CTRL_KEY('Q'), "Ctrl+Q", Action::Quit, "Quit (confirm unsaved changes)"},
  {chord('Q'), "Ctrl+T Q", Action::Discard, "Force quit without saving"},
  {CTRL_KEY('S'), "Ctrl+S", Action::Save, "Save and compile"},
  {chord('S'), "Ctrl+T S", Action::SaveAs, "Save as"},
  {chord('E'), "Ctrl+T E", Action::Extract, "Export saved PDF without source"},
  {CTRL_KEY('O'), "Ctrl+O", Action::Viewer, "View saved PDF"},
  {CTRL_KEY('E'), "Ctrl+E", Action::Compile, "Recompile saved source"},
  {CTRL_KEY('L'), "Ctrl+L", Action::Log, "View saved log"},
  {CTRL_KEY('K'), "Ctrl+K", Action::Figure, "Create SVG figure"},
  {CTRL_KEY('Z'), "Ctrl+Z", Action::Undo, "Undo"},
  {CTRL_KEY('Y'), "Ctrl+Y", Action::Redo, "Redo"},
  {REDO_KEY, "Ctrl+Shift+Z", Action::Redo, "Redo (extended terminals)"},
  {CTRL_KEY('A'), "Ctrl+A", Action::SelectAll, "Select all"},
  {CTRL_KEY('C'), "Ctrl+C", Action::Copy, "Copy"},
  {CTRL_KEY('X'), "Ctrl+X", Action::Cut, "Cut"},
  {CTRL_KEY('V'), "Ctrl+V", Action::Paste, "Paste"},
  {CTRL_KEY('D'), "Ctrl+D", Action::Cancel, "Deselect"},
  {27, "Esc", Action::Cancel, "Cancel / deselect"},
  {CTRL_KEY('F'), "Ctrl+F", Action::Find, "Find"},
  {CTRL_KEY('R'), "Ctrl+R", Action::Replace, "Find and replace"},
  {F3, "F3", Action::Next, "Next match"},
  {SHIFT_F3, "Shift+F3", Action::Previous, "Previous match"},
  {CTRL_KEY('G'), "Ctrl+G", Action::GoTo, "Go to line"},
  {chord('C'), "Ctrl+T C", Action::Comment, "Comment lines"},
  {chord('U'), "Ctrl+T U", Action::Uncomment, "Uncomment lines"},
  {31, "Ctrl+/", Action::Toggle, "Toggle comments"},
  {TOGGLE_COMMENT, nullptr, Action::Toggle, ""},
  {'\t', "Tab", Action::Tab, "Complete or indent selection"},
  {BACK_TAB, "Shift+Tab", Action::Unindent, "Unindent lines"},
  {CTRL_KEY('B'), "Ctrl+B", Action::Bold, "Bold"},
  {CTRL_KEY('U'), "Ctrl+U", Action::Underline, "Underline"},
  {chord('I'), "Ctrl+T I", Action::Italic, "Italic"},
  {chord('M'), "Ctrl+T M", Action::InlineMath, "Toggle inline math"},
  {chord('D'), "Ctrl+T D", Action::DisplayMath, "Toggle display math"},
  {chord('B'), "Ctrl+T B", Action::Surround, "Surround with environment"},
  {chord('J'), "Ctrl+T J", Action::Jump, "Jump to matching begin/end"},
  {chord('R'), "Ctrl+T R", Action::Rename, "Rename enclosing environment"},
  {chord('L'), "Ctrl+T L", Action::Label, "Insert label"},
  {chord('F'), "Ctrl+T F", Action::Reference, "Insert reference"},
  {chord('A'), "Ctrl+T A", Action::Citation, "Insert citation"},
  {ARROW_UP, "Up/Down/Left/Right", Action::Move, "Move cursor"},
  {ARROW_DOWN, nullptr, Action::Move, ""}, {ARROW_LEFT, nullptr, Action::Move, ""},
  {ARROW_RIGHT, nullptr, Action::Move, ""},
  {SHIFT_ARROW_UP, "Shift+Arrows", Action::Select, "Extend selection"},
  {SHIFT_ARROW_DOWN, nullptr, Action::Select, ""}, {SHIFT_ARROW_LEFT, nullptr, Action::Select, ""},
  {SHIFT_ARROW_RIGHT, nullptr, Action::Select, ""},
  {CTRL_ARROW_LEFT, "Ctrl+Left/Right", Action::Word, "Move by word"},
  {CTRL_ARROW_RIGHT, nullptr, Action::Word, ""},
  {CTRL_SHIFT_ARROW_LEFT, "Ctrl+Shift+Left/Right", Action::SelectWord, "Select by word"},
  {CTRL_SHIFT_ARROW_RIGHT, nullptr, Action::SelectWord, ""},
  {CTRL_ARROW_UP, "Ctrl+Up/Down", Action::Swap, "Move line"},
  {CTRL_ARROW_DOWN, nullptr, Action::Swap, ""},
  {HOME_KEY, "Home/End", Action::HomeEnd, "Line boundaries"},
  {END_KEY, nullptr, Action::HomeEnd, ""},
  {PAGE_UP, "PgUp/PgDn", Action::Page, "Move by page"},
  {PAGE_DOWN, nullptr, Action::Page, ""},
  {'\r', "Enter", Action::Newline, "Split line"},
  {BACKSPACE, "Backspace/Ctrl+H", Action::Delete, "Delete backward"},
  {CTRL_KEY('H'), nullptr, Action::Delete, ""},
  {DEL_KEY, "Delete", Action::Delete, "Delete forward"},
  {INVALID_UTF8, nullptr, Action::Invalid, ""},
  {CTRL_KEY('P'), "Ctrl+P", Action::Reserved, "Command palette"},
  {CTRL_KEY('N'), "Ctrl+N", Action::Reserved, "New document"},
  {CTRL_KEY('W'), "Ctrl+W", Action::Reserved, "Close document"},
  {CTRL_BACKSPACE, "Ctrl+Backspace", Action::Reserved, "Delete previous word"},
  {CTRL_DELETE, "Ctrl+Delete", Action::Reserved, "Delete next word"},
  {CTRL_HOME, "Ctrl+Home", Action::Reserved, "Document start"},
  {CTRL_END, "Ctrl+End", Action::Reserved, "Document end"},
  {SHIFT_HOME, "Shift+Home", Action::Reserved, "Select to line start"},
  {SHIFT_END, "Shift+End", Action::Reserved, "Select to line end"},
  {CTRL_SHIFT_HOME, "Ctrl+Shift+Home", Action::Reserved, "Select to document start"},
  {CTRL_SHIFT_END, "Ctrl+Shift+End", Action::Reserved, "Select to document end"},
  {chord('O'), "Ctrl+T O", Action::Reserved, "Open document"},
  {chord('X'), "Ctrl+T X", Action::Reserved, "Export source"},
  {chord('W'), "Ctrl+T W", Action::Reserved, "Spelling settings"},
  {chord('G'), "Ctrl+T G", Action::Reserved, "Spelling language"},
  {F2, "F2", Action::Reserved, "Rename symbol"},
  {F4, "F4", Action::Reserved, "Compilation diagnostics"},
  {F5, "F5", Action::Reserved, "Build"},
  {F6, "F6", Action::Reserved, "Viewer"},
  {F7, "F7", Action::Reserved, "Spellchecker"},
  {SHIFT_F7, "Shift+F7", Action::Reserved, "Spelling language"},
  {F8, "F8", Action::Reserved, "Next spelling error"},
  {SHIFT_F8, "Shift+F8", Action::Reserved, "Previous spelling error"},
  {F9, "F9", Action::Reserved, "Outline"},
  {F10, "F10", Action::Reserved, "Command menu"},
  {F11, "F11", Action::Reserved, "Distraction-free editing"},
  {F12, "F12", Action::Reserved, "Go to definition"},
};

static constexpr const Binding *bindingFor(int key) {
  for (const auto &binding : bindings)
    if (binding.key == key) return &binding;
  return nullptr;
}

static_assert([] {
  for (const auto &binding : bindings)
    if (bindingFor(binding.key) != &binding) return false;
  return true;
}(), "Duplicate shortcut or reservation");
