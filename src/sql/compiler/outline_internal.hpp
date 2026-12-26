#pragma once

#include "quesail/sql/compiler/outline.hpp"
#include "parser.hpp"

#include <cctype>
#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler::outline_detail {

using Node = SqlOutlineNode;

inline SourceRange shifted(SourceRange range, std::size_t offset) {
  return {range.begin + offset, range.end + offset};
}

inline std::string joinedName(const std::vector<std::string> &parts) {
  std::string name;
  for (const auto &part : parts) {
    if (!name.empty()) name += '.';
    name += part;
  }
  return name;
}

inline std::string withName(std::string label, const std::string &name) {
  if (!name.empty()) label += " " + name;
  return label;
}

class OutlineBuilder {
public:
  Dialect dialect;
  const std::string &source;
  const LanguageOptions &options;
  SqlOutline result;
  std::size_t used = 0;

  bool stopped() const { return options.shouldStop && options.shouldStop(); }
  bool room(std::size_t depth = 0) {
    if (used < options.limits.nodes && depth < options.limits.nesting && !stopped())
      return true;
    result.truncated = true;
    return false;
  }

  Node *add(std::vector<Node> &nodes, std::string label, SourceRange range,
            std::size_t depth = 0, bool recovered = false) {
    if (range.begin >= range.end || range.end > source.size() || !room(depth))
      return nullptr;
    ++used;
    if (label.size() > 320) {
      std::size_t end = 320;
      while (end > 0 && (static_cast<unsigned char>(label[end]) & 0xc0) == 0x80) --end;
      label.resize(end);
      label += "...";
    }
    result.partial |= recovered;
    nodes.push_back({std::move(label), range, {}, recovered});
    return &nodes.back();
  }

  std::string excerpt(SourceRange range, std::size_t limit = 90) const {
    if (range.begin >= range.end || range.end > source.size()) return {};
    std::string label;
    bool space = false;
    for (auto i = range.begin; i < range.end; ++i) {
      const auto ch = static_cast<unsigned char>(source[i]);
      if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\f' || ch == '\v') {
        space = !label.empty();
      } else {
        if (label.size() >= limit && (ch & 0xc0) != 0x80) {
          label += "...";
          break;
        }
        if (space) label += ' ';
        label += static_cast<char>(ch);
        space = false;
      }
    }
    return label;
  }

  SourceRange throughSemicolon(SourceRange range) const {
    auto end = range.end;
    while (end < source.size() && (source[end] == ' ' || source[end] == '\t' || source[end] == '\r'))
      ++end;
    if (end < source.size() && source[end] == ';') range.end = end + 1;
    return range;
  }

  void syntax(Node &, const Compilation &, const ModelStatement &, std::size_t offset,
              std::size_t depth, std::size_t outerLocks = 0);
};

bool aheadIn(const std::vector<Token> &tokens, std::size_t from, std::size_t limit,
             std::initializer_list<std::string_view> targets,
             std::initializer_list<std::string_view> stops,
             const OutlineBuilder *out = nullptr);

bool isAnonymousProceduralBlock(Dialect dialect, const std::vector<Token> &tokens,
                                std::size_t start, std::size_t limit);

bool isStandaloneProceduralControl(Dialect dialect, const std::string &verb,
                                   const std::vector<Token> &tokens,
                                   std::size_t start, std::size_t batch);

std::size_t outlineProceduralAnonymousBlock(OutlineBuilder &out, const std::vector<Token> &tokens,
                                            std::size_t begin, std::size_t end);

std::size_t outlineProceduralDefinition(OutlineBuilder &out, const std::vector<Token> &tokens,
                                        std::size_t typeIndex, std::size_t end,
                                        std::size_t start, const std::string &verb,
                                        std::string kind);

std::size_t outlineProceduralQuotedBody(OutlineBuilder &out, const std::vector<Token> &tokens,
                                        std::vector<Node> &nodes, std::size_t depth);

std::size_t outlineProceduralStatement(OutlineBuilder &out, const std::vector<Token> &tokens,
                                       std::size_t begin, std::size_t end,
                                       std::vector<Node> &nodes, std::size_t depth);

} // namespace quesail::sql::compiler::outline_detail
