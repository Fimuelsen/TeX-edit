#pragma once

#include <optional>
#include "tex_tokens.h"

namespace tex {

struct Target {
  int row, byte;
};

// Match against the unedited document. Only start a scan for an edit
// contained in a literal opening name. The stack holds views into immutable
// rows and is discarded before either edit (including a same-row edit).
template<class Row>
std::optional<Target> mirrorTarget(const Row *rows, int count,
                                   int row, int from, int to) {
  std::vector<std::string_view> stack;
  int offset = 0;
  for (int y = row; y < count; ++y) {
    for (const auto &token : rows[y].tokens()) {
      if (stack.empty()) {
        if (token.kind != Kind::Begin || from < token.argStart || to > token.argEnd)
          continue;
        offset = from - token.argStart;
      }
      if (token.kind == Kind::Incomplete) return {};
      if (token.kind == Kind::Begin) {
        stack.push_back(token.environment(rows[y].text()));
      } else if (token.kind == Kind::End) {
        if (stack.back() != token.environment(rows[y].text())) return {};
        stack.pop_back();
        if (stack.empty()) return Target{y, token.argStart + offset};
      }
    }
    if (stack.empty()) return {};
  }
  return {};
}

}  // namespace tex
