#pragma once

#include <string_view>
#include <vector>

namespace tex {

// Token offsets are source bytes. The rendered line replaces each tab by
// one space, so the same offsets work in both buffers.
enum class Kind {
  Word, Symbol, Definition, PendingDefinition, Begin, End, Incomplete, Comment, Literal
};

struct Token {
  Kind kind;
  int start, end;  // [start, end), including the backslash for commands
  int argStart = 0, argEnd = 0;  // environment name without braces

  std::string_view name(std::string_view line) const {
    return line.substr(start + 1, end - start - 1);
  }

  std::string_view environment(std::string_view line) const {
    return line.substr(argStart, argEnd - argStart);
  }
};

using Tokens = std::vector<Token>;

enum class Literal { None, Verbatim, Starred };
enum class Pending { None, Name, BracedName };

// Only these lexical modes can affect tokenization of the next row.
struct LexState {
  Literal literal;
  Pending pending;
  bool operator==(LexState other) const {
    return literal == other.literal && pending == other.pending;
  }
};

inline bool letter(char c) {
  return ('A' <= c && c <= 'Z') || ('a' <= c && c <= 'z');
}

inline bool declares(std::string_view word) {
  return word == "newcommand" || word == "renewcommand" || word == "providecommand" ||
         word == "DeclareMathOperator" || word == "DeclareRobustCommand" ||
         word == "def" || word == "gdef" || word == "edef" || word == "xdef" ||
         word == "NewDocumentCommand" || word == "RenewDocumentCommand" ||
         word == "ProvideDocumentCommand" || word == "DeclareDocumentCommand";
}

inline int skipSpaces(std::string_view line, int i) {
  while (i < (int)line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
  return i;
}

// Recognise literal environment names only. A computed or unfinished name
// makes matching ambiguous, so keep an explicit barrier for the matcher.
inline void readEnvironment(std::string_view line, Token &token, bool opening) {
  token.kind = Kind::Incomplete;
  int i = skipSpaces(line, token.end);
  if (i == (int)line.size() || line[i] != '{') return;
  int start = ++i;
  for (; i < (int)line.size(); ++i) {
    if (line[i] == '}') {
      token.kind = opening ? Kind::Begin : Kind::End;
      token.argStart = start;
      token.argEnd = i;
      return;
    }
    if (line[i] == '\\' || line[i] == '{' || line[i] == '%') return;
  }
}

// Scan in source order. Consuming control symbols in pairs distinguishes
// \% from a comment and \\begin from an environment opener.
inline LexState tokenize(std::string_view line, LexState state, Tokens &out) {
  int n = (int)line.size();
  for (int i = 0; i < n;) {
    if (state.literal != Literal::None) {
      auto end = line.find(state.literal == Literal::Starred
                          ? "\\end{verbatim*}" : "\\end{verbatim}", i);
      int stop = end == line.npos ? n : (int)end;
      if (stop > i) out.push_back({Kind::Literal, i, stop});
      if (end == line.npos) break;
      state.literal = Literal::None;
      i = stop;
    }
    if (line[i] == '%') {
      out.push_back({Kind::Comment, i, n});
      break;
    }
    if (line[i] == ' ' || line[i] == '\t') {
      ++i;
      continue;
    }
    if (state.pending == Pending::Name && (line[i] == '*' || line[i] == '{')) {
      if (line[i] == '{') state.pending = Pending::BracedName;
      ++i;
      continue;
    }
    Pending pending = state.pending;
    state.pending = Pending::None;
    if (line[i++] != '\\') continue;
    int start = i - 1;
    if (i == n || !letter(line[i])) {
      if (i < n) ++i;
      out.push_back({Kind::Symbol, start, i});
      continue;
    }
    while (i < n && letter(line[i])) ++i;
    Token token{Kind::Word, start, i};
    auto word = token.name(line);
    if (pending != Pending::None) {
      int close = skipSpaces(line, i);
      if (pending == Pending::Name || (close < n && line[close] == '}'))
        token.kind = Kind::Definition;
      else
        token.kind = Kind::PendingDefinition;
    } else if (declares(word)) {
      state.pending = Pending::Name;
    } else if (word == "begin" || word == "end") {
      readEnvironment(line, token, word == "begin");
      if (token.kind == Kind::Begin) {
        auto name = token.environment(line);
        if (name == "verbatim") state.literal = Literal::Verbatim;
        if (name == "verbatim*") state.literal = Literal::Starred;
        if (state.literal != Literal::None) i = token.argEnd + 1;
      }
    } else if (word == "verb" && i < n) {
      if (line[i] == '*') ++i;
      if (i < n) {
        auto end = line.find(line[i], i + 1);
        i = end == line.npos ? n : (int)end + 1;
        out.push_back({Kind::Literal, start, i});
        continue;
      }
    }
    out.push_back(token);
  }
  return state;
}

}  // namespace tex
