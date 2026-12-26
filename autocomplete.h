#pragma once

#include "tex_commands.h"

namespace tex {

struct Completion {
  std::string expansion;
  size_t typed = 0;
};

// Both the hint and Tab use the token ending at the *current* cursor.
// Literal text, comments, escaped backslashes and declaration targets
// do not produce command candidates.
inline Completion completion(const Commands &commands, const Tokens &tokens,
                             std::string_view text, int cursor) {
  auto token = std::lower_bound(tokens.begin(), tokens.end(), cursor,
      [](const Token &t, int pos) { return t.end < pos; });
  if (token == tokens.end() || token->end != cursor ||
      (token->kind != Kind::Word && token->kind != Kind::Incomplete)) return {};
  auto prefix = token->name(text);
  if (prefix.size() < 2) return {};
  auto expansion = commands.expand(prefix);
  // Complete only the name in front of existing arguments.
  if (cursor < (int)text.size() && text[cursor] == '{') {
    auto brace = expansion.find('{');
    if (brace != expansion.npos) expansion.resize(brace);
  }
  if (expansion.size() <= prefix.size()) return {};
  return {std::move(expansion), prefix.size()};
}

}  // namespace tex
