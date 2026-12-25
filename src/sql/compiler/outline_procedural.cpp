#include "outline_internal.hpp"
#include "conversion_internal.hpp"
#include "quesail/sql/compiler/dialect_routine_traits.hpp"

#include <algorithm>

namespace quesail::sql::compiler::outline_detail {
namespace {

// A bounded structural parser for procedural dialects the compiler does not
// yet lower, and for documents being edited. It recovers navigation ranges
// without treating recovered SQL as valid input for execution or conversion.
class ProceduralOutline {
  OutlineBuilder &out_;
  const std::vector<Token> &tokens_;
  std::size_t at_;
  std::size_t limit_;

  std::string word(std::size_t offset = 0) const {
    if (at_ + offset >= limit_) return {};
    const auto &t = tokens_[at_ + offset];
    if (t.kind == TokenKind::Word) return asciiUpper(t.value);
    return t.kind == TokenKind::Symbol ? t.value : std::string{};
  }

  bool nameAt(std::size_t offset = 0) const {
    if (at_ + offset >= limit_) return false;
    const auto kind = tokens_[at_ + offset].kind;
    return kind == TokenKind::Identifier || kind == TokenKind::Word;
  }

  std::string qualified() {
    if (!nameAt()) return {};
    auto name = tokens_[at_++].value;
    while (word() == "." && nameAt(1)) {
      ++at_;
      name += "." + tokens_[at_++].value;
    }
    return name;
  }

  bool oneOf(std::initializer_list<std::string_view> choices) const {
    const auto token = word();
    return std::find(choices.begin(), choices.end(), token) != choices.end();
  }

  bool eat(std::string_view value) {
    if (word() != value) return false;
    ++at_;
    return true;
  }

  SourceRange span(std::size_t begin) const {
    if (begin >= at_) return {};
    return {tokens_[begin].range.begin, tokens_[at_ - 1].range.end};
  }

  bool separatorAtEnd() const {
    const auto &token = tokens_[at_ - 1];
    return token.kind == TokenKind::Symbol && token.value == ";";
  }

  // CASE expressions and parentheses can contain words that look like
  // procedural delimiters. Only consider stops at the outer SQL level.
  void seek(std::initializer_list<std::string_view> stops) {
    std::size_t parentheses = 0, cases = 0;
    while (at_ < limit_ && !out_.stopped()) {
      const auto t = word();
      if (!parentheses && !cases &&
          std::find(stops.begin(), stops.end(), t) != stops.end()) return;
      if (t == "(") ++parentheses;
      else if (t == ")" && parentheses) --parentheses;
      else if (t == "CASE") ++cases;
      else if (t == "END" && cases) --cases;
      ++at_;
    }
  }

  void item(std::vector<Node> &nodes, std::size_t begin, std::string label,
            std::size_t depth, std::vector<Node> children = {}) {
    auto range = span(begin);
    if (begin < at_ && separatorAtEnd() && out_.source[range.end - 1] != ';')
      range.end = at_ - begin > 1 ? tokens_[at_ - 2].range.end : range.begin;
    if (label.empty()) label = out_.excerpt(range);
    if (auto *entry = out_.add(nodes, std::move(label), range, depth, true))
      entry->children = std::move(children);
  }

  void list(std::vector<Node> &nodes, std::size_t depth,
            std::initializer_list<std::string_view> stops) {
    while (at_ < limit_ && !oneOf(stops) && out_.room(depth)) {
      const auto start = at_;
      if (!eat(";")) statement(nodes, depth, stops);
      if (start == at_) return;
    }
  }

  void end(std::string_view tag = {}, bool package = false) {
    if (!eat("END")) return;
    const auto traits = dialectRoutineTraits(out_.dialect);
    if (!tag.empty()) {
      eat(tag);
      if ((traits.isOracleEngine || traits.isPostgresEngine || traits.isMySqlFamilyEngine) &&
          nameAt() && word(1) == ";") ++at_;
    }
    else if (package && nameAt()) {
      auto next = at_ + 1;
      while (next + 1 < limit_ && tokens_[next].value == "." &&
             (tokens_[next + 1].kind == TokenKind::Identifier || tokens_[next + 1].kind == TokenKind::Word))
        next += 2;
      if (next < limit_ && tokens_[next].value == ";") at_ = next;
    }
    else if ((traits.isOracleEngine || traits.isPostgresEngine || traits.isMySqlFamilyEngine) &&
             nameAt() && word(1) == ";") ++at_;
    eat(";");
  }

  void handler(std::vector<Node> &nodes, std::size_t depth) {
    const auto start = at_++;
    seek({"THEN", "WHEN", "END"});
    const auto label = out_.excerpt(span(start));
    std::vector<Node> children;
    if (eat("THEN")) list(children, depth + 1, {"WHEN", "ELSE", "END"});
    item(nodes, start, label, depth, std::move(children));
  }

  void block(std::vector<Node> &nodes, std::size_t depth, bool package = false) {
    const auto start = at_++;
    const bool attempt = dialectRoutineTraits(out_.dialect).isSqlServerEngine && eat("TRY");
    std::vector<Node> children;
    list(children, depth + 1, {"EXCEPTION", "END"});
    if (eat("EXCEPTION")) {
      const auto handlers = at_ - 1;
      std::vector<Node> branches;
      while (word() == "WHEN" && out_.room(depth + 2)) handler(branches, depth + 2);
      item(children, handlers, "EXCEPTION", depth + 1, std::move(branches));
    }
    end(attempt ? "TRY" : "", package);
    if (attempt && word() == "BEGIN" && word(1) == "CATCH") {
      const auto catchStart = at_;
      at_ += 2;
      std::vector<Node> branch;
      list(branch, depth + 2, {"END"});
      end("CATCH");
      item(children, catchStart, "CATCH", depth + 1, std::move(branch));
    }
    item(nodes, start, attempt ? "TRY … CATCH" : "BEGIN … END", depth, std::move(children));
  }

  void conditional(std::vector<Node> &nodes, std::size_t depth) {
    const auto start = at_++;
    const bool tsql = dialectRoutineTraits(out_.dialect).isSqlServerEngine;
    if (tsql)
      seek({"BEGIN", "SELECT", "INSERT", "UPDATE", "DELETE", "SET", "PRINT",
            "EXEC", "EXECUTE", "RETURN", "THROW", ";"});
    else
      seek({"THEN", ";"});
    const auto title = out_.excerpt(span(start));
    std::vector<Node> children;
    if (tsql && at_ < limit_ && !oneOf({";", "END", "ELSE"}))
      statement(children, depth + 1);
    else if (eat("THEN"))
      list(children, depth + 1, {"ELSIF", "ELSEIF", "ELSE", "END"});
    while (oneOf({"ELSIF", "ELSEIF", "ELSE"}) && out_.room(depth + 1)) {
      const auto branch = at_;
      const bool fallback = eat("ELSE");
      if (!fallback) {
        ++at_;
        seek({"THEN", ";", "END"});
      }
      const auto label = out_.excerpt(span(branch));
      std::vector<Node> body;
      if (tsql) statement(body, depth + 2);
      else if (fallback || eat("THEN"))
        list(body, depth + 2, {"ELSIF", "ELSEIF", "ELSE", "END"});
      item(children, branch, label, depth + 1, std::move(body));
    }
    if (!tsql) end("IF");
    eat(";");
    item(nodes, start, title, depth, std::move(children));
  }

  void loop(std::vector<Node> &nodes, std::size_t depth) {
    const auto start = at_;
    const auto type = word();
    ++at_;
    if (type != "LOOP" && type != "REPEAT") seek({"LOOP", "DO", "BEGIN", ";"});
    const auto title = out_.excerpt(span(start));
    std::vector<Node> children;
    if (word() == "BEGIN" && out_.room(depth + 1)) block(children, depth + 1);
    else if (eat("LOOP") || eat("DO") || type == "LOOP" || type == "REPEAT") {
      list(children, depth + 1, {"UNTIL", "END"});
      if (eat("UNTIL")) seek({"END"});
      end(type == "REPEAT" ? "REPEAT" : word(1) == "WHILE" ? "WHILE" : "LOOP");
    }
    eat(";");
    item(nodes, start, title, depth, std::move(children));
  }

  void declaration(std::vector<Node> &nodes, std::size_t depth) {
    const auto start = at_;
    if (word() == "DECLARE" && word(2) == "HANDLER") {
      at_ += 3;
      seek({"BEGIN", "SET", "SELECT", "INSERT", "UPDATE", "DELETE", "SIGNAL", "RESIGNAL", "CALL", ";"});
      const auto label = out_.excerpt(span(start));
      std::vector<Node> body;
      if (word() != ";" && out_.room(depth + 1)) statement(body, depth + 1);
      eat(";");
      item(nodes, start, label, depth, std::move(body));
      return;
    }
    seek({";", "BEGIN", "END"});
    eat(";");
    item(nodes, start, {}, depth);
  }

  void member(std::vector<Node> &nodes, std::size_t depth) {
    const auto start = at_;
    const auto kind = word();
    ++at_;
    const auto name = qualified();
    seek({"AS", "IS", ";", "END"});
    if (!eat("AS") && !eat("IS")) {
      eat(";");
      item(nodes, start, withName(kind, name), depth);
      return;
    }
    std::vector<Node> children;
    item(children, start, "HEADER", depth + 1);
    declarations(children, depth + 1);
    if (word() == "BEGIN" && out_.room(depth + 1)) block(children, depth + 1);
    item(nodes, start, withName(kind, name), depth, std::move(children));
  }

  void declarations(std::vector<Node> &nodes, std::size_t depth) {
    while (at_ < limit_ && !oneOf({"BEGIN", "END"}) && out_.room(depth)) {
      const auto start = at_;
      if (oneOf({"PROCEDURE", "FUNCTION"})) member(nodes, depth);
      else declaration(nodes, depth);
      if (at_ == start) return;
    }
  }

public:
  ProceduralOutline(OutlineBuilder &out, const std::vector<Token> &tokens,
                    std::size_t begin, std::size_t end)
      : out_(out), tokens_(tokens), at_(begin), limit_(end) {}

  std::size_t position() const { return at_; }

  void statement(std::vector<Node> &nodes, std::size_t depth,
                 std::initializer_list<std::string_view> stops = {}) {
    if (!out_.room(depth)) return;
    const auto start = at_;
    if (word() == "<" && word(1) == "<" && nameAt(2) && word(3) == ">" && word(4) == ">" && at_ + 5 < limit_) {
      const auto n = word(5);
      if (n == "BEGIN" || n == "FOR" || n == "WHILE" || n == "LOOP" || n == "REPEAT") at_ += 5;
    }
    if (word() == "BEGIN") block(nodes, depth);
    else if (word() == "IF") conditional(nodes, depth);
    else if (oneOf({"FOR", "WHILE", "LOOP", "REPEAT"})) loop(nodes, depth);
    else if (word() == "DECLARE" && dialectRoutineTraits(out_.dialect).isMySqlFamilyEngine) declaration(nodes, depth);
    else if (eat("CASE")) {
      seek({"WHEN", ";", "END"});
      std::vector<Node> children;
      while (word() == "WHEN" && out_.room(depth + 1)) handler(children, depth + 1);
      if (eat("ELSE")) {
        const auto branch = at_ - 1;
        std::vector<Node> otherwise;
        list(otherwise, depth + 2, {"END"});
        item(children, branch, "ELSE", depth + 1, std::move(otherwise));
      }
      end("CASE");
      item(nodes, start, "CASE", depth, std::move(children));
    } else {
      const auto head = word();
      const bool kw = head == "EXIT" || head == "CONTINUE" || head == "MERGE";
      const bool ws = !kw && std::find(stops.begin(), stops.end(), "WHEN") != stops.end();
      const bool us = std::find(stops.begin(), stops.end(), "UNTIL") != stops.end();
      if (head == "MERGE") seek({";", "END", "EXCEPTION"});
      else if (ws && us) seek({";", "END", "ELSE", "ELSIF", "ELSEIF", "EXCEPTION", "WHEN", "UNTIL"});
      else if (ws) seek({";", "END", "ELSE", "ELSIF", "ELSEIF", "EXCEPTION", "WHEN"});
      else if (us) seek({";", "END", "ELSE", "ELSIF", "ELSEIF", "EXCEPTION", "UNTIL"});
      else seek({";", "END", "ELSE", "ELSIF", "ELSEIF", "EXCEPTION"});
      if (at_ == start && at_ < limit_) { ++at_; seek({";", "END"}); }
      eat(";");
      item(nodes, start, {}, depth);
    }
  }

  std::size_t definition(std::size_t start, const std::string &verb, std::string kind) {
    ++at_; // The object type.
    if (kind == "PACKAGE" && eat("BODY")) kind += " BODY";
    if (eat("IF")) {
      eat("NOT");
      eat("EXISTS");
    }
    const auto name = qualified();
    std::vector<Node> children;
    if (verb == "DROP") {
      seek({";"});
      eat(";");
    } else if (kind == "PACKAGE" || kind == "PACKAGE BODY") {
      seek({"AS", "IS", ";"});
      if (eat("AS") || eat("IS")) {
        item(children, start, "HEADER", 1);
        const bool firebird = dialectRoutineTraits(out_.dialect).isFirebirdEngine && eat("BEGIN");
        declarations(children, 1);
        if (!firebird && word() == "BEGIN") block(children, 1, true);
        else end({}, true);
      } else eat(";");
    } else if (kind == "TRIGGER") {
      const auto traits = dialectRoutineTraits(out_.dialect);
      if (traits.isMySqlFamilyEngine) {
        seek({"FOR", ";"});
        if (eat("FOR") && eat("EACH") && eat("ROW")) {
          if (eat("FOLLOWS") || eat("PRECEDES")) qualified();
          item(children, start, "HEADER", 1);
          statement(children, 1);
        }
      } else if (traits.isPostgresEngine) {
        seek({"EXECUTE", ";"});
        item(children, start, "HEADER", 1);
        const auto action = at_;
        seek({";"});
        eat(";");
        item(children, action, {}, 1);
      } else {
        seek({"DECLARE", "BEGIN", "AS", ";"});
        if (eat("AS") || oneOf({"DECLARE", "BEGIN"})) {
          item(children, start, "HEADER", 1);
          eat("DECLARE");
          if (traits.isSqlServerEngine) list(children, 1, {});
          else {
            if (traits.isOracleEngine && word() != "BEGIN") declarations(children, 1);
            statement(children, 1);
          }
        }
      }
      eat(";");
    } else {
      const auto traits = dialectRoutineTraits(out_.dialect);
      seek({"AS", "IS", "DECLARE", "BEGIN", "RETURN", ";"});
      if (word() == "RETURN" &&
          (traits.isOracleEngine ||
           aheadIn(tokens_, at_, limit_, {"AS", "IS", "DECLARE", "BEGIN"}, {";"}, &out_)))
        seek({"AS", "IS", "DECLARE", "BEGIN", ";"});
      const bool marker = eat("AS") || eat("IS");
      const bool hasDeclare = eat("DECLARE");
      item(children, start, "HEADER", 1);
      if (!traits.isSqlServerEngine &&
          (hasDeclare || (marker && (traits.isOracleEngine || word() == "DECLARE" ||
                                     aheadIn(tokens_, at_, limit_, {"BEGIN"}, {"END", "CREATE"}, &out_))))) {
        eat("DECLARE");
        declarations(children, 1);
      }
      if (traits.isSqlServerEngine) list(children, 1, {});
      else if (at_ < limit_ && !oneOf({";", "END"})) statement(children, 1);
      eat(";");
    }
    item(out_.result.roots, start, withName(verb + " " + kind, name), 0, std::move(children));
    return at_;
  }

  std::size_t anonymousBlock() {
    const auto start = at_;
    std::vector<Node> children;
    if (eat("DECLARE")) declarations(children, 1);
    if (word() == "BEGIN" && out_.room(1)) block(children, 1);
    item(out_.result.roots, start, "PL/SQL BLOCK", 0, std::move(children));
    return at_;
  }

  std::size_t quotedBody(std::vector<Node> &nodes, std::size_t depth) {
    list(nodes, depth, {});
    return at_;
  }
};

} // namespace

bool aheadIn(const std::vector<Token> &tokens, std::size_t from, std::size_t limit,
             std::initializer_list<std::string_view> targets,
             std::initializer_list<std::string_view> stops,
             const OutlineBuilder *out) {
  std::size_t parens = 0, cases = 0;
  for (auto i = from; i < limit && (!out || !out->stopped()); ++i) {
    const auto &tk = tokens[i];
    const auto t = tk.kind == TokenKind::Word ? asciiUpper(tk.value)
                   : tk.kind == TokenKind::Symbol ? tk.value : std::string{};
    if (!parens && !cases) {
      if (std::find(targets.begin(), targets.end(), t) != targets.end()) return true;
      if (std::find(stops.begin(), stops.end(), t) != stops.end()) return false;
    }
    if (t == "(") ++parens;
    else if (t == ")" && parens) --parens;
    else if (t == "CASE") ++cases;
    else if (t == "END" && cases) --cases;
  }
  return false;
}

bool isAnonymousProceduralBlock(Dialect dialect, const std::vector<Token> &tokens,
                                std::size_t start, std::size_t limit) {
  if (start >= limit) return false;
  const auto verb = asciiUpper(tokens[start].value);
  const auto traits = dialectRoutineTraits(dialect);
  if (traits.isOracleEngine) return verb == "DECLARE" || verb == "BEGIN";
  if (traits.isSqlServerEngine) return false;
  if (verb == "DECLARE")
    return !aheadIn(tokens, start + 1, limit, {"CURSOR"}, {";"}) &&
           aheadIn(tokens, start + 1, limit, {"BEGIN"}, {"END", "CREATE"});
  if (verb != "BEGIN" || start + 1 >= limit) return false;
  const auto next = tokens[start + 1].kind == TokenKind::Word ? asciiUpper(tokens[start + 1].value)
                    : tokens[start + 1].kind == TokenKind::Symbol ? tokens[start + 1].value : std::string{};
  static constexpr std::string_view nonBlock[] = {
      ";", "TRANSACTION", "WORK", "TRAN", "DEFERRED", "IMMEDIATE", "EXCLUSIVE",
      "ISOLATION", "READ", "DEFERRABLE", "NOT", "DISTRIBUTED", "TRY", "CATCH"};
  if (std::find(std::begin(nonBlock), std::end(nonBlock), next) != std::end(nonBlock)) return false;
  return aheadIn(tokens, start + 1, limit, {"END"}, {});
}

bool isStandaloneProceduralControl(Dialect dialect, const std::string &verb,
                                   const std::vector<Token> &tokens,
                                   std::size_t start, std::size_t batch) {
  if (dialectRoutineTraits(dialect).isSqlServerEngine) return false;
  return (verb == "IF" && aheadIn(tokens, start + 1, batch, {"THEN"}, {";"})) ||
         verb == "LOOP" ||
         ((verb == "WHILE" || verb == "FOR") && aheadIn(tokens, start + 1, batch, {"LOOP", "DO", "BEGIN"}, {";"})) ||
         (verb == "CASE" && aheadIn(tokens, start + 1, batch, {"WHEN"}, {";"}));
}

std::size_t outlineProceduralAnonymousBlock(OutlineBuilder &out, const std::vector<Token> &tokens,
                                            std::size_t begin, std::size_t end) {
  ProceduralOutline parser(out, tokens, begin, end);
  return parser.anonymousBlock();
}

std::size_t outlineProceduralDefinition(OutlineBuilder &out, const std::vector<Token> &tokens,
                                        std::size_t typeIndex, std::size_t end,
                                        std::size_t start, const std::string &verb,
                                        std::string kind) {
  ProceduralOutline parser(out, tokens, typeIndex, end);
  return parser.definition(start, verb, std::move(kind));
}

std::size_t outlineProceduralQuotedBody(OutlineBuilder &out, const std::vector<Token> &tokens,
                                        std::vector<Node> &nodes, std::size_t depth) {
  ProceduralOutline parser(out, tokens, 0, tokens.size());
  return parser.quotedBody(nodes, depth);
}

std::size_t outlineProceduralStatement(OutlineBuilder &out, const std::vector<Token> &tokens,
                                       std::size_t begin, std::size_t end,
                                       std::vector<Node> &nodes, std::size_t depth) {
  ProceduralOutline parser(out, tokens, begin, end);
  parser.statement(nodes, depth);
  return parser.position();
}

} // namespace quesail::sql::compiler::outline_detail
