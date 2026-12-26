#pragma once

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include "tex_tokens.h"

namespace tex {

// Templates contain literal text. A single | marks the final cursor position.
// Keep the original preference order when several commands share a prefix.
struct Snippet {
  std::string_view name;
  std::string_view suffix = {};
};

inline constexpr Snippet snippets[] = {
  {"Delta"}, {"Gamma"}, {"Lambda"}, {"Omega"}, {"Phi"}, {"Pi"}, {"Psi"}, {"Sigma"},
  {"Theta"}, {"Upsilon"}, {"Xi"}, {"alpha"}, {"bar", "{|}"}, {"begin", "{|}\n \n\\end{}"},
  {"beta"}, {"bigbreak"}, {"bigcap"}, {"bigcup"}, {"bigsqcup"}, {"cap"}, {"cdot"},
  {"chi"}, {"cos"}, {"cup"}, {"ddot"}, {"delta"}, {"dot"}, {"emph", "{|}"},
  {"emptyset"}, {"end", "{|}"},
  {"eta"}, {"exists"}, {"forall"}, {"frac", "{|}{}"}, {"gamma"}, {"geq"}, {"hat", "{|}"},
  {"iiiint"}, {"iiint"}, {"iint"}, {"infty"}, {"int"}, {"iota"}, {"kappa"}, {"lambda"},
  {"land"}, {"langle"}, {"left"}, {"leq"}, {"lim"}, {"limits"}, {"lor"},
  {"mathbb", "{|}"}, {"mathcal", "{|}"}, {"mathnormal", "{|}"}, {"mathrm", "{|}"}, {"mp"},
  {"mu"}, {"noindent"}, {"not"}, {"nu"}, {"omega"}, {"overline", "{|}"}, {"phi"}, {"pi"},
  {"pm"}, {"prod"}, {"psi"}, {"quad"}, {"rangle"}, {"rho"}, {"right"}, {"setminus"},
  {"sigma"}, {"sin"}, {"sqcup"}, {"subseteq"}, {"subsetneq"}, {"sum"}, {"supseteq"},
  {"supsetneq"}, {"tau"}, {"text", "{|}"}, {"textbf", "{|}"}, {"textit", "{|}"},
  {"theta"}, {"tilde", "{|}"}, {"times"}, {"upsilon"}, {"varepsilon"}, {"varphi"},
  {"vec", "{|}"}, {"xi"}, {"zeta"}, {"in"}, {"to"}, {"iff"}, {"ldots"},
  {"section", "{|}"}, {"documentclass", "{|}"}, {"usepackage", "{|}"},
  {"newtheorem", "{|}"}, {"pagestyle", "{|}"}, {"fancyhf", "{|}"}, {"rhead", "{|}"},
  {"lhead", "{|}"}, {"rfoot", "{|}"}, {"today"}, {"thepage"}, {"theoremstyle", "{|}"},
  {"unlhd"}, {"cong"}, {"circ"}, {"mapsto"}, {"vline"}, {"item"}, {"sup"}, {"inf"},
  {"widehat", "{|}"}, {"widetilde", "{|}"}, {"xrightarrow", "{|}"}, {"oplus"}, {"otimes"},
  {"bigoplus"}, {"bigotimes"}, {"bigwedge"}, {"arrow", "{|}{}"}, {"sim"}, {"simeq"},
  {"choose"}, {"title", "{|}"}, {"author", "{|}"}, {"maketitle"}, {"geometry"},
  {"bibitem", "{|}"}, {"cdots"}, {"dots"}, {"bullet"}, {"subsection", "{|}"}, {"wedge"},
  {"partial"}, {"mathfrak", "{|}"}, {"nabla"}, {"label", "{|}"}, {"ref", "{|}"},
  {"cite", "{|}"}, {"sqrt", "{|}"}, {"newenvironment", "{|}"}, {"renewcommand"},
  {"innerexercise"}, {"theinnerexercise", "{|}"}, {"endinnerexercise"}, {"log"},
  {"equiv"},
  {"includegraphics", "{|}"}, {"includesvg", "{|}"},
  {"newcommand", "{|}{}"}, {"providecommand", "{|}{}"},
  {"DeclareMathOperator", "{|}{}"}, {"NewDocumentCommand", "{|}{}{}"},
};

// Recognition does not require a completion. Package commands are known
// even while the preamble is being edited. TeX decides availability.
inline constexpr std::string_view recognized[] = {
  "part", "chapter", "subsubsection", "paragraph", "subparagraph", "caption",
  "input", "include", "includeonly", "bibliography", "bibliographystyle",
  "footnote", "thanks", "tableofcontents", "centering", "hline", "hfill",
  "hspace", "vspace", "vfill", "newline", "newpage", "clearpage", "par",
  "small", "large", "bfseries", "itshape", "texttt", "textsf", "textrm",
  "underline", "LaTeX", "TeX", "verb", "multicolumn", "rule", "protect",
  "newlength", "setlength", "setcounter", "value", "renewenvironment",
  "graphicspath", "resizebox", "scalebox", "rotatebox", "svgpath", "includepdf",
  "eqref", "operatorname", "dfrac", "tfrac", "binom", "boxed", "tag", "nonumber",
  "color", "textcolor", "href", "url", "autoref", "cref", "tikz", "draw", "node",
};

class Commands {
  // Keep a count so deleting one declaration cannot hide a second one.
  std::map<std::string, int, std::less<>> definitions;
  std::map<std::string, std::string, std::less<>> personal;
  std::set<std::string_view> builtins;

public:
  Commands() {
    for (auto item : snippets) builtins.insert(item.name);
    for (auto name : recognized) builtins.insert(name);
  }

  void loadPersonal() {
    const char *config = std::getenv("XDG_CONFIG_HOME");
    const char *home = std::getenv("HOME");
    if ((!config || !*config) && !home) return;
    std::string base = config && *config ? config : std::string(home) + "/.config";
    std::ifstream input(base + "/TeX-edit/commands");
    std::string line;
    while (std::getline(input, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.empty() || line[0] == '#') continue;
      if (line[0] == '\\') line.erase(0, 1);
      auto end = std::find_if_not(line.begin(), line.end(), letter);
      if (end == line.begin()) continue;
      std::string suffix(end, line.end());
      if (std::count(suffix.begin(), suffix.end(), '|') > 1 ||
          !std::all_of(suffix.begin(), suffix.end(), [](unsigned char c) {
            return c >= 32 && c < 127;
          })) continue;
      personal[std::string(line.begin(), end)] = suffix;
    }
  }

  void add(std::string_view name) { ++definitions[std::string(name)]; }

  void remove(std::string_view name) {
    auto it = definitions.find(name);
    if (it != definitions.end() && --it->second == 0) definitions.erase(it);
  }

  bool known(std::string_view name) const {
    return declares(name) || builtins.count(name) || personal.count(name) ||
           definitions.count(name);
  }

  // Return an owned expansion. Inserting it can invalidate the original
  // token and even remove a declaration from the index.
  std::string expand(std::string_view prefix) const {
    auto matches = [prefix](std::string_view name) {
      return name.substr(0, prefix.size()) == prefix;
    };
    auto user = personal.lower_bound(prefix);
    if (user != personal.end() && matches(user->first))
      return user->first + user->second;
    auto local = definitions.lower_bound(prefix);
    if (local != definitions.end() && matches(local->first)) return local->first;
    for (auto item : snippets)
      if (matches(item.name)) return std::string(item.name) + std::string(item.suffix);
    return {};
  }
};

}  // namespace tex
