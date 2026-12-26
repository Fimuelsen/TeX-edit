#pragma once

#include <optional>
#include <set>
#include "tex_tokens.h"

namespace tex {

// Rows share immutable stacks of open math environments. A pointer is enough
// to cache and compare the entire nesting context across edits and row moves.
struct MathEnvironment {
  std::string_view name;
  const MathEnvironment *outer;

  bool operator<(const MathEnvironment &other) const {
    if (name != other.name) return name < other.name;
    return std::less<const MathEnvironment *>{}(outer, other.outer);
  }

  static const MathEnvironment *open(std::string_view name, const MathEnvironment *outer) {
    static constexpr std::string_view names[] = {
      "equation", "equation*", "align", "align*", "alignat", "alignat*",
      "flalign", "flalign*", "gather", "gather*", "multline", "multline*",
      "eqnarray", "eqnarray*", "math", "displaymath",
    };
    // Store only registry literals, never views into editable row buffers.
    // Set entries have stable addresses and repeat occurrences reuse them.
    static std::set<MathEnvironment> contexts;
    for (auto known : names)
      if (known == name) return &*contexts.insert({known, outer}).first;
    return nullptr;
  }
};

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
