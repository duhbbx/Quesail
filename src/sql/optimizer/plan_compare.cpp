#include "quesail/sql/optimizer/plan_compare.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <sstream>

namespace quesail::sql::optimizer {
namespace {

std::string toLowerCopy(std::string_view s) {
  std::string out(s);
  for (char &ch : out)
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return out;
}

std::string_view trimView(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
    s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
    s.remove_suffix(1);
  return s;
}

std::string bareIdentifier(std::string_view name) {
  auto clean = trimView(name);
  if (clean.empty())
    return {};
  const auto dot = clean.rfind('.');
  if (dot != std::string_view::npos)
    clean = clean.substr(dot + 1);
  while (!clean.empty() &&
         (clean.front() == '"' || clean.front() == '`' || clean.front() == '['))
    clean.remove_prefix(1);
  while (!clean.empty() &&
         (clean.back() == '"' || clean.back() == '`' || clean.back() == ']'))
    clean.remove_suffix(1);
  return toLowerCopy(clean);
}

std::string formatRows(double v) {
  std::ostringstream oss;
  if (std::abs(v - std::round(v)) < 1e-6 && std::abs(v) < 1e12)
    oss << static_cast<long long>(std::llround(v));
  else
    oss << v;
  return oss.str();
}

// Lightweight bounded JSON parser for PostgreSQL/MySQL/TiDB EXPLAIN JSON.
struct JsonValue {
  enum class Kind { Null, Bool, Number, String, Array, Object };
  Kind kind = Kind::Null;
  bool boolVal = false;
  double numVal = 0.0;
  std::string strVal;
  std::vector<JsonValue> arrVal;
  std::vector<std::pair<std::string, JsonValue>> objVal;

  const JsonValue *find(std::string_view key) const {
    if (kind != Kind::Object)
      return nullptr;
    for (const auto &[k, v] : objVal)
      if (k == key)
        return &v;
    return nullptr;
  }
  std::optional<std::string> getString(std::string_view key) const {
    if (const auto *v = find(key); v && v->kind == Kind::String)
      return v->strVal;
    return {};
  }
  std::optional<double> getNumber(std::string_view key) const {
    if (const auto *v = find(key); v && v->kind == Kind::Number)
      return v->numVal;
    if (const auto *v = find(key); v && v->kind == Kind::String) {
      try {
        std::size_t idx = 0;
        const double d = std::stod(v->strVal, &idx);
        if (idx == v->strVal.size() && std::isfinite(d))
          return d;
      } catch (...) {
      }
    }
    return {};
  }
};

class JsonParser {
  std::string_view src_;
  std::size_t pos_ = 0;

  void skipWs() {
    while (pos_ < src_.size() && std::isspace(static_cast<unsigned char>(src_[pos_])))
      ++pos_;
  }
  bool consume(char ch) {
    skipWs();
    if (pos_ < src_.size() && src_[pos_] == ch) {
      ++pos_;
      return true;
    }
    return false;
  }
  std::optional<std::string> parseString() {
    skipWs();
    if (pos_ >= src_.size() || src_[pos_] != '"')
      return {};
    ++pos_;
    std::string out;
    while (pos_ < src_.size()) {
      const char ch = src_[pos_++];
      if (ch == '"')
        return out;
      if (ch == '\\') {
        if (pos_ >= src_.size())
          return {};
        const char esc = src_[pos_++];
        switch (esc) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        default: out.push_back(esc); break;
        }
      } else {
        out.push_back(ch);
      }
    }
    return {};
  }

public:
  explicit JsonParser(std::string_view s) : src_(s) {}

  std::optional<JsonValue> parse(int depth = 0) {
    if (depth > 64)
      return {};
    skipWs();
    if (pos_ >= src_.size())
      return {};
    const char ch = src_[pos_];
    if (ch == '{') {
      ++pos_;
      JsonValue out;
      out.kind = JsonValue::Kind::Object;
      if (consume('}'))
        return out;
      for (int count = 0; count < 4096; ++count) {
        auto key = parseString();
        if (!key || !consume(':'))
          return {};
        auto val = parse(depth + 1);
        if (!val)
          return {};
        out.objVal.emplace_back(std::move(*key), std::move(*val));
        if (consume('}'))
          return out;
        if (!consume(','))
          return {};
      }
      return {};
    }
    if (ch == '[') {
      ++pos_;
      JsonValue out;
      out.kind = JsonValue::Kind::Array;
      if (consume(']'))
        return out;
      for (int count = 0; count < 4096; ++count) {
        auto val = parse(depth + 1);
        if (!val)
          return {};
        out.arrVal.push_back(std::move(*val));
        if (consume(']'))
          return out;
        if (!consume(','))
          return {};
      }
      return {};
    }
    if (ch == '"') {
      auto s = parseString();
      if (!s)
        return {};
      JsonValue out;
      out.kind = JsonValue::Kind::String;
      out.strVal = std::move(*s);
      return out;
    }
    if (src_.substr(pos_, 4) == "true") {
      pos_ += 4;
      JsonValue out;
      out.kind = JsonValue::Kind::Bool;
      out.boolVal = true;
      return out;
    }
    if (src_.substr(pos_, 5) == "false") {
      pos_ += 5;
      JsonValue out;
      out.kind = JsonValue::Kind::Bool;
      out.boolVal = false;
      return out;
    }
    if (src_.substr(pos_, 4) == "null") {
      pos_ += 4;
      return JsonValue{};
    }
    if (ch == '-' || std::isdigit(static_cast<unsigned char>(ch))) {
      const std::size_t start = pos_;
      if (src_[pos_] == '-')
        ++pos_;
      while (pos_ < src_.size() &&
             (std::isdigit(static_cast<unsigned char>(src_[pos_])) ||
              src_[pos_] == '.' || src_[pos_] == 'e' || src_[pos_] == 'E' ||
              src_[pos_] == '+' || src_[pos_] == '-'))
        ++pos_;
      const std::string numStr(src_.substr(start, pos_ - start));
      try {
        std::size_t idx = 0;
        const double d = std::stod(numStr, &idx);
        if (idx == numStr.size() && std::isfinite(d)) {
          JsonValue out;
          out.kind = JsonValue::Kind::Number;
          out.numVal = d;
          return out;
        }
      } catch (...) {
      }
      return {};
    }
    return {};
  }
};

LivePlanNode convertPgJsonNode(const JsonValue &obj, bool &hasAnalyze, int depth = 0) {
  LivePlanNode node;
  if (depth > 64 || obj.kind != JsonValue::Kind::Object)
    return node;
  if (auto nt = obj.getString("Node Type"))
    node.nodeType = *nt;
  if (auto rel = obj.getString("Relation Name"))
    node.relation = *rel;
  if (auto idx = obj.getString("Index Name"))
    node.indexName = *idx;
  if (auto jt = obj.getString("Join Type"))
    node.joinType = *jt;
  if (auto pr = obj.getNumber("Plan Rows"))
    node.estimatedRows = *pr;
  if (auto tc = obj.getNumber("Total Cost"))
    node.totalCost = *tc;
  if (auto ar = obj.getNumber("Actual Rows")) {
    const double loops = obj.getNumber("Actual Loops").value_or(1.0);
    node.actualRows = (*ar) * std::max(1.0, loops);
    hasAnalyze = true;
  }
  if (auto at = obj.getNumber("Actual Total Time")) {
    node.actualTimeMs = *at;
    hasAnalyze = true;
  }
  if (auto rrf = obj.getNumber("Rows Removed by Filter")) {
    const double loops = obj.getNumber("Actual Loops").value_or(1.0);
    node.rowsRemovedByFilter = (*rrf) * std::max(1.0, loops);
    hasAnalyze = true;
  }
  if (auto flt = obj.getString("Filter"))
    node.filterCondition = *flt;
  else if (auto ic = obj.getString("Index Cond"))
    node.filterCondition = *ic;
  else if (auto hc = obj.getString("Hash Cond"))
    node.filterCondition = *hc;
  const std::string lowerType = toLowerCopy(node.nodeType);
  node.usesIndex = !node.indexName.empty() ||
                   lowerType.find("index") != std::string::npos;
  node.sequentialScan = lowerType.find("seq scan") != std::string::npos ||
                        lowerType.find("parallel seq scan") != std::string::npos;
  if (const auto *plans = obj.find("Plans"); plans && plans->kind == JsonValue::Kind::Array) {
    for (const auto &child : plans->arrVal)
      node.children.push_back(convertPgJsonNode(child, hasAnalyze, depth + 1));
  }
  return node;
}

void collectMysqlJsonNodes(const JsonValue &v, std::vector<LivePlanNode> &out, int depth = 0) {
  if (depth > 64)
    return;
  if (v.kind == JsonValue::Kind::Object) {
    if (const auto *tbl = v.find("table"); tbl && tbl->kind == JsonValue::Kind::Object) {
      LivePlanNode node;
      const auto accessType = tbl->getString("access_type").value_or("ALL");
      node.nodeType = "MySQL " + accessType;
      node.relation = tbl->getString("table_name").value_or("");
      node.indexName = tbl->getString("key").value_or("");
      node.estimatedRows = tbl->getNumber("rows_examined_per_scan")
                               .value_or(tbl->getNumber("rows_produced_per_join").value_or(0.0));
      if (const auto *costInfo = tbl->find("cost_info"))
        node.totalCost = costInfo->getNumber("read_cost").value_or(0.0) +
                         costInfo->getNumber("eval_cost").value_or(0.0);
      const std::string lowerAcc = toLowerCopy(accessType);
      node.sequentialScan = (lowerAcc == "all");
      node.usesIndex = !node.indexName.empty() && !node.sequentialScan;
      out.push_back(std::move(node));
    }
    if (const auto *nl = v.find("nested_loop"); nl && nl->kind == JsonValue::Kind::Array) {
      if (nl->arrVal.size() >= 2) {
        LivePlanNode joinNode;
        joinNode.nodeType = "Nested Loop";
        for (const auto &elem : nl->arrVal)
          collectMysqlJsonNodes(elem, joinNode.children, depth + 1);
        out.push_back(std::move(joinNode));
        return;
      }
      for (const auto &elem : nl->arrVal)
        collectMysqlJsonNodes(elem, out, depth + 1);
      return;
    }
    for (const auto &[k, child] : v.objVal) {
      if (k == "table")
        continue;
      collectMysqlJsonNodes(child, out, depth + 1);
    }
  } else if (v.kind == JsonValue::Kind::Array) {
    for (const auto &elem : v.arrVal)
      collectMysqlJsonNodes(elem, out, depth + 1);
  }
}

std::optional<double> extractKvNumber(std::string_view text, std::string_view key) {
  const auto pos = text.find(key);
  if (pos == std::string_view::npos)
    return {};
  std::size_t cur = pos + key.size();
  while (cur < text.size() &&
         !(std::isdigit(static_cast<unsigned char>(text[cur])) || text[cur] == '.'))
    ++cur;
  if (cur >= text.size())
    return {};
  std::size_t end = cur;
  while (end < text.size() &&
         (std::isdigit(static_cast<unsigned char>(text[end])) || text[end] == '.'))
    ++end;
  try {
    return std::stod(std::string(text.substr(cur, end - cur)));
  } catch (...) {
    return {};
  }
}

void parsePgTextExplain(std::string_view explainText, LiveExplainPlan &out) {
  struct Frame {
    int indent = 0;
    LivePlanNode node;
  };
  std::vector<Frame> stack;

  auto flushTop = [&]() {
    auto finished = std::move(stack.back().node);
    stack.pop_back();
    if (stack.empty())
      out.roots.push_back(std::move(finished));
    else
      stack.back().node.children.push_back(std::move(finished));
  };

  std::istringstream iss{std::string(explainText)};
  std::string line;
  while (std::getline(iss, line)) {
    std::string_view view(line);
    int indent = 0;
    while (indent < int(view.size()) && std::isspace(static_cast<unsigned char>(view[indent])))
      ++indent;
    auto trimmed = trimView(view);
    if (trimmed.empty() || trimmed.rfind("QUERY PLAN", 0) == 0 ||
        (trimmed.front() == '-' && trimmed.find("->") != 0))
      continue;
    if (trimmed.rfind("Planning Time", 0) == 0 || trimmed.rfind("Execution Time", 0) == 0)
      continue;
    const bool isOperator = (trimmed.rfind("->", 0) == 0) || stack.empty();
    if (!isOperator) {
      if (!stack.empty()) {
        if (const auto pos = trimmed.find("Rows Removed by Filter:"); pos != std::string_view::npos) {
          if (const auto removed = extractKvNumber(trimmed.substr(pos), "Rows Removed by Filter:")) {
            stack.back().node.rowsRemovedByFilter = *removed;
            out.analyzeData = true;
          }
        } else if (trimmed.rfind("Filter:", 0) == 0) {
          stack.back().node.filterCondition = std::string(trimView(trimmed.substr(7)));
        }
      }
      continue;
    }
    if (trimmed.rfind("->", 0) == 0) {
      trimmed.remove_prefix(2);
      trimmed = trimView(trimmed);
    }

    LivePlanNode node;
    const auto parenPos = trimmed.find('(');
    const std::string_view header = trimView(trimmed.substr(0, parenPos));
    const std::string_view metrics =
        parenPos == std::string_view::npos ? std::string_view{} : trimmed.substr(parenPos);

    node.nodeType = std::string(header);
    const std::string lowerHdr = toLowerCopy(header);
    if (lowerHdr.rfind("seq scan on ", 0) == 0) {
      node.nodeType = "Seq Scan";
      node.sequentialScan = true;
      auto rest = trimView(header.substr(12));
      node.relation = std::string(rest.substr(0, rest.find(' ')));
    } else if (lowerHdr.rfind("index only scan using ", 0) == 0 ||
               lowerHdr.rfind("index scan using ", 0) == 0) {
      const bool only = lowerHdr.rfind("index only scan using ", 0) == 0;
      node.nodeType = only ? "Index Only Scan" : "Index Scan";
      node.usesIndex = true;
      auto rest = trimView(header.substr(only ? 22 : 17));
      const auto onPos = rest.find(" on ");
      if (onPos != std::string_view::npos) {
        node.indexName = std::string(trimView(rest.substr(0, onPos)));
        auto afterOn = trimView(rest.substr(onPos + 4));
        node.relation = std::string(afterOn.substr(0, afterOn.find(' ')));
      }
    } else if (lowerHdr.rfind("bitmap heap scan on ", 0) == 0) {
      node.nodeType = "Bitmap Heap Scan";
      node.usesIndex = true;
      auto rest = trimView(header.substr(20));
      node.relation = std::string(rest.substr(0, rest.find(' ')));
    } else if (lowerHdr.rfind("nested loop", 0) == 0) {
      node.nodeType = "Nested Loop";
    } else if (lowerHdr.rfind("hash join", 0) == 0) {
      node.nodeType = "Hash Join";
    } else if (lowerHdr.rfind("merge join", 0) == 0) {
      node.nodeType = "Merge Join";
    }

    if (!metrics.empty()) {
      if (const auto estR = extractKvNumber(metrics, "rows="))
        node.estimatedRows = *estR;
      const auto actualPos = metrics.find("actual time=");
      if (actualPos != std::string_view::npos) {
        const auto actSlice = metrics.substr(actualPos);
        if (const auto actR = extractKvNumber(actSlice, "rows=")) {
          const double loops = extractKvNumber(actSlice, "loops=").value_or(1.0);
          node.actualRows = (*actR) * std::max(1.0, loops);
          out.analyzeData = true;
        }
      }
      if (const auto dotsPos = metrics.find(".."); dotsPos != std::string_view::npos) {
        if (const auto costVal = extractKvNumber(metrics.substr(dotsPos), ".."))
          node.totalCost = *costVal;
      }
    }

    while (!stack.empty() && stack.back().indent >= indent)
      flushTop();
    stack.push_back({indent, std::move(node)});
  }
  while (!stack.empty())
    flushTop();
  out.parsed = !out.roots.empty();
}

void parseMysqlTreeExplainAnalyze(std::string_view explainText, LiveExplainPlan &out) {
  struct Frame {
    int indent = 0;
    LivePlanNode node;
  };
  std::vector<Frame> stack;
  auto flushTop = [&]() {
    auto finished = std::move(stack.back().node);
    stack.pop_back();
    if (stack.empty()) out.roots.push_back(std::move(finished));
    else stack.back().node.children.push_back(std::move(finished));
  };

  std::istringstream iss{std::string(explainText)};
  std::string line;
  while (std::getline(iss, line)) {
    std::string_view view(line);
    int indent = 0;
    while (indent < int(view.size()) && std::isspace(static_cast<unsigned char>(view[indent])))
      ++indent;
    auto trimmed = trimView(view);
    if (trimmed.rfind("-> ", 0) != 0) continue;
    trimmed.remove_prefix(3);
    trimmed = trimView(trimmed);

    LivePlanNode node;
    const auto parenPos = trimmed.find('(');
    const std::string_view header = trimView(trimmed.substr(0, parenPos));
    const std::string_view metrics =
        parenPos == std::string_view::npos ? std::string_view{} : trimmed.substr(parenPos);
    node.nodeType = std::string(header);
    const std::string lh = toLowerCopy(header);
    if (lh.rfind("table scan on ", 0) == 0) {
      node.nodeType = "Table Scan";
      node.sequentialScan = true;
      auto rest = trimView(header.substr(14));
      node.relation = std::string(rest.substr(0, rest.find(' ')));
    } else if (lh.rfind("index lookup on ", 0) == 0 || lh.rfind("index range scan on ", 0) == 0 ||
               lh.rfind("covering index lookup on ", 0) == 0 ||
               lh.rfind("single-row index lookup on ", 0) == 0) {
      node.usesIndex = true;
      const auto onPos = lh.find(" on ");
      auto rest = trimView(header.substr(onPos + 4));
      node.relation = std::string(rest.substr(0, rest.find(' ')));
      const auto usingPos = lh.find(" using ");
      if (usingPos != std::string::npos) {
        auto idx = trimView(header.substr(usingPos + 7));
        node.indexName = std::string(idx.substr(0, idx.find(' ')));
      }
      node.nodeType = "Index Scan";
    } else if (lh.rfind("filter:", 0) == 0) {
      node.nodeType = "Filter";
      node.filterCondition = std::string(trimView(header.substr(7)));
    } else if (lh.find("hash join") != std::string::npos) {
      node.nodeType = "Hash Join";
    } else if (lh.find("nested loop") != std::string::npos) {
      node.nodeType = "Nested Loop";
    }

    if (!metrics.empty()) {
      if (const auto cVal = extractKvNumber(metrics, "cost=")) node.totalCost = *cVal;
      if (const auto estR = extractKvNumber(metrics, "rows=")) node.estimatedRows = *estR;
      const auto actualPos = metrics.find("actual time=");
      if (actualPos != std::string_view::npos) {
        const auto actSlice = metrics.substr(actualPos);
        if (const auto actR = extractKvNumber(actSlice, "rows=")) {
          const double loops = extractKvNumber(actSlice, "loops=").value_or(1.0);
          node.actualRows = (*actR) * std::max(1.0, loops);
          out.analyzeData = true;
        }
        if (const auto dots = actSlice.find(".."); dots != std::string_view::npos) {
          if (const auto tVal = extractKvNumber(actSlice.substr(dots), ".."))
            node.actualTimeMs = *tVal;
        }
      }
    }
    while (!stack.empty() && stack.back().indent >= indent) flushTop();
    stack.push_back({indent, std::move(node)});
  }
  while (!stack.empty()) flushTop();
  out.parsed = !out.roots.empty();
}

void parseDbmsXplan(std::string_view explainText, LiveExplainPlan &out) {
  auto splitCells = [](std::string_view line) {
    std::vector<std::string_view> cells;
    std::size_t pos = line.find('|');
    if (pos == std::string_view::npos) return cells;
    while (pos < line.size()) {
      const auto next = line.find('|', pos + 1);
      if (next == std::string_view::npos) break;
      cells.push_back(line.substr(pos + 1, next - pos - 1));
      pos = next;
    }
    return cells;
  };
  auto parseAbbrev = [](std::string_view s) -> std::optional<double> {
    s = trimView(s);
    if (s.empty()) return std::nullopt;
    double mult = 1.0;
    const char last = s.back();
    if (last == 'K' || last == 'k') { mult = 1e3; s.remove_suffix(1); }
    else if (last == 'M' || last == 'm') { mult = 1e6; s.remove_suffix(1); }
    else if (last == 'G' || last == 'g') { mult = 1e9; s.remove_suffix(1); }
    try {
      std::size_t idx = 0;
      const double v = std::stod(std::string(s), &idx);
      if (idx == s.size() && std::isfinite(v)) return v * mult;
    } catch (...) {}
    return std::nullopt;
  };

  int opCol = -1, nameCol = -1, startsCol = -1, eRowsCol = -1, aRowsCol = -1;
  struct Frame { int indent; LivePlanNode node; };
  std::vector<Frame> stack;
  auto flushTop = [&]() {
    auto finished = std::move(stack.back().node);
    stack.pop_back();
    if (stack.empty()) out.roots.push_back(std::move(finished));
    else stack.back().node.children.push_back(std::move(finished));
  };

  std::istringstream iss{std::string(explainText)};
  std::string line;
  while (std::getline(iss, line)) {
    const auto cells = splitCells(line);
    if (cells.size() < 4) continue;
    if (opCol < 0) {
      for (std::size_t i = 0; i < cells.size(); ++i) {
        const std::string h = toLowerCopy(trimView(cells[i]));
        if (h == "operation") opCol = int(i);
        else if (h == "name") nameCol = int(i);
        else if (h == "starts") startsCol = int(i);
        else if (h == "e-rows" || h == "rows") eRowsCol = int(i);
        else if (h == "a-rows") aRowsCol = int(i);
      }
      continue;
    }
    if (opCol >= int(cells.size())) continue;
    const auto rawOp = cells[std::size_t(opCol)];
    int indent = 0;
    while (indent < int(rawOp.size()) && std::isspace(static_cast<unsigned char>(rawOp[indent])))
      ++indent;
    const auto opTrim = trimView(rawOp);
    if (opTrim.empty()) continue;

    LivePlanNode node;
    node.nodeType = std::string(opTrim);
    const std::string lOp = toLowerCopy(opTrim);
    const std::string objName = (nameCol >= 0 && nameCol < int(cells.size()))
                                    ? std::string(trimView(cells[std::size_t(nameCol)]))
                                    : std::string{};
    if (lOp.find("table access full") != std::string::npos || lOp.find("cscan") != std::string::npos) {
      node.sequentialScan = true;
      node.relation = objName;
    } else if (lOp.find("index") != std::string::npos) {
      node.usesIndex = true;
      node.indexName = objName;
    } else if (lOp.find("table access by index") != std::string::npos) {
      node.usesIndex = true;
      node.relation = objName;
    } else if (lOp.find("hash join") != std::string::npos) {
      node.nodeType = "Hash Join";
    } else if (lOp.find("nested loops") != std::string::npos) {
      node.nodeType = "Nested Loop";
    } else if (lOp.find("merge join") != std::string::npos) {
      node.nodeType = "Merge Join";
    }
    if (eRowsCol >= 0 && eRowsCol < int(cells.size())) {
      if (const auto er = parseAbbrev(cells[std::size_t(eRowsCol)])) node.estimatedRows = *er;
    }
    if (aRowsCol >= 0 && aRowsCol < int(cells.size())) {
      if (const auto ar = parseAbbrev(cells[std::size_t(aRowsCol)])) {
        double starts = 1.0;
        if (startsCol >= 0 && startsCol < int(cells.size())) {
          if (const auto st = parseAbbrev(cells[std::size_t(startsCol)])) starts = std::max(1.0, *st);
        }
        node.actualRows = (*ar) * starts;
        out.analyzeData = true;
      }
    }
    while (!stack.empty() && stack.back().indent >= indent) flushTop();
    stack.push_back({indent, std::move(node)});
  }
  while (!stack.empty()) flushTop();
  out.parsed = !out.roots.empty();
}

void parseSqliteExplainQueryPlan(std::string_view explainText, LiveExplainPlan &out) {
  std::istringstream iss{std::string(explainText)};
  std::string line;
  while (std::getline(iss, line)) {
    auto trimmed = trimView(line);
    if (trimmed.empty())
      continue;
    while (!trimmed.empty() && (trimmed.front() == '|' || trimmed.front() == '-' ||
                                trimmed.front() == '`' || trimmed.front() == ' '))
      trimmed.remove_prefix(1);
    const std::string lower = toLowerCopy(trimmed);
    LivePlanNode node;
    if (lower.rfind("scan ", 0) == 0) {
      node.nodeType = "SCAN";
      node.sequentialScan = true;
      auto rest = trimView(trimmed.substr(5));
      node.relation = std::string(rest.substr(0, rest.find(' ')));
      out.roots.push_back(std::move(node));
    } else if (lower.rfind("search ", 0) == 0) {
      node.nodeType = "SEARCH";
      node.usesIndex = true;
      auto rest = trimView(trimmed.substr(7));
      const auto space = rest.find(' ');
      node.relation = std::string(rest.substr(0, space));
      const auto usingIdx = lower.find("using index ");
      if (usingIdx != std::string::npos) {
        auto idxPart = trimView(trimmed.substr(usingIdx + 12));
        node.indexName = std::string(idxPart.substr(0, idxPart.find(' ')));
      } else if (lower.find("using primary key") != std::string::npos ||
                 lower.find("using integer primary key") != std::string::npos) {
        node.indexName = "PRIMARY";
      }
      out.roots.push_back(std::move(node));
    }
  }
  out.parsed = !out.roots.empty();
}

void flattenLiveNodes(const LivePlanNode &n,
                      std::vector<const LivePlanNode *> &scans,
                      std::vector<const LivePlanNode *> &joins) {
  if (!n.relation.empty() && (n.sequentialScan || n.usesIndex ||
                              toLowerCopy(n.nodeType).find("scan") != std::string::npos ||
                              toLowerCopy(n.nodeType).find("mysql") != std::string::npos ||
                              n.nodeType == "SEARCH" || n.nodeType == "SCAN"))
    scans.push_back(&n);
  const std::string lower = toLowerCopy(n.nodeType);
  if (lower.find("nested loop") != std::string::npos ||
      lower.find("hash join") != std::string::npos ||
      lower.find("merge join") != std::string::npos)
    joins.push_back(&n);
  for (const auto &child : n.children)
    flattenLiveNodes(child, scans, joins);
}

} // namespace

LiveExplainPlan parseLiveExplain(compiler::Dialect dialect, std::string_view explainText) {
  LiveExplainPlan plan;
  plan.dialect = dialect;
  const auto trimmed = trimView(explainText);
  if (trimmed.empty())
    return plan;

  if (trimmed.front() == '[' || trimmed.front() == '{') {
    JsonParser parser(trimmed);
    if (const auto rootVal = parser.parse()) {
      const JsonValue *pgPlanObj = nullptr;
      if (rootVal->kind == JsonValue::Kind::Array && !rootVal->arrVal.empty())
        pgPlanObj = rootVal->arrVal.front().find("Plan");
      else if (rootVal->kind == JsonValue::Kind::Object)
        pgPlanObj = rootVal->find("Plan");

      if (pgPlanObj && pgPlanObj->kind == JsonValue::Kind::Object) {
        plan.roots.push_back(convertPgJsonNode(*pgPlanObj, plan.analyzeData));
        plan.parsed = true;
        return plan;
      }

      if (const auto *qb = rootVal->find("query_block")) {
        collectMysqlJsonNodes(*qb, plan.roots);
        plan.parsed = !plan.roots.empty();
        return plan;
      }
    }
  }

  if (trimmed.find("Operation") != std::string_view::npos &&
      trimmed.find('|') != std::string_view::npos) {
    parseDbmsXplan(trimmed, plan);
    if (plan.parsed) return plan;
  }

  if (trimmed.rfind("-> ", 0) == 0 &&
      (trimmed.find("actual time=") != std::string_view::npos ||
       trimmed.find("Table scan on ") != std::string_view::npos ||
       trimmed.find("Index lookup on ") != std::string_view::npos)) {
    parseMysqlTreeExplainAnalyze(trimmed, plan);
    if (plan.parsed) return plan;
  }

  if (optimizerDialectPolicy({dialect, compiler::SqlExtension::None}).isExactSqlite) {
    parseSqliteExplainQueryPlan(trimmed, plan);
    if (plan.parsed)
      return plan;
  }

  parsePgTextExplain(trimmed, plan);
  if (!plan.parsed)
    parseSqliteExplainQueryPlan(trimmed, plan);
  return plan;
}

PlanComparisonReport compareEstimatedAndLivePlan(const PhysicalPlan &localPlan,
                                                 const LiveExplainPlan &livePlan,
                                                 double driftWarningRatio) {
  PlanComparisonReport report;
  if (!livePlan.parsed || livePlan.roots.empty()) {
    report.compatible = true;
    report.summary = "No structured live EXPLAIN nodes available for comparison";
    return report;
  }

  const double safeRatioThreshold = std::max(1.5, driftWarningRatio);
  std::vector<const PhysicalNode *> localScans;
  std::vector<const PhysicalNode *> localJoins;
  if (localPlan.root && localPlan.root < localPlan.nodes.size()) {
    std::vector<PlanId> work{localPlan.root};
    std::vector<bool> visited(localPlan.nodes.size(), false);
    while (!work.empty()) {
      const PlanId id = work.back();
      work.pop_back();
      if (!id || id >= localPlan.nodes.size() || visited[id])
        continue;
      visited[id] = true;
      const auto &pn = localPlan.nodes[id];
      if (pn.kind == PhysicalKind::TableScan || pn.kind == PhysicalKind::IndexScan)
        localScans.push_back(&pn);
      else if (pn.kind == PhysicalKind::NestedLoopJoin || pn.kind == PhysicalKind::HashJoin ||
               pn.kind == PhysicalKind::MergeJoin || pn.kind == PhysicalKind::HashSemiJoin ||
               pn.kind == PhysicalKind::HashAntiJoin || pn.kind == PhysicalKind::NestedLoopSemiJoin ||
               pn.kind == PhysicalKind::NestedLoopAntiJoin ||
               pn.kind == PhysicalKind::HashMarkJoin || pn.kind == PhysicalKind::NestedLoopMarkJoin)
        localJoins.push_back(&pn);
      for (const PlanId childId : pn.inputs)
        work.push_back(childId);
    }
  }

  std::vector<const LivePlanNode *> liveScans;
  std::vector<const LivePlanNode *> liveJoins;
  for (const auto &r : livePlan.roots)
    flattenLiveNodes(r, liveScans, liveJoins);

  for (const auto *ls : liveScans) {
    const std::string liveRel = bareIdentifier(ls->relation);
    const PhysicalNode *matchedLocal = nullptr;
    for (const auto *cand : localScans) {
      if (bareIdentifier(cand->object) == liveRel) {
        matchedLocal = cand;
        break;
      }
    }
    if (!matchedLocal && localScans.size() == 1 && liveScans.size() == 1)
      matchedLocal = localScans.front();
    if (!matchedLocal)
      continue;

    const std::string objLabel = !matchedLocal->object.empty() ? matchedLocal->object : ls->relation;
    if (matchedLocal->kind == PhysicalKind::IndexScan && ls->sequentialScan) {
      report.findings.push_back({
          PlanDiffKind::MissingLiveIndexUsage,
          PlanDiffSeverity::Warning,
          objLabel,
          "Local IndexScan (" + matchedLocal->index + ")",
          "Live " + ls->nodeType,
          "Live optimizer preferred sequential scan; verify predicate selectivity, sargability, or ANALYZE statistics."});
    } else if (matchedLocal->kind == PhysicalKind::TableScan && ls->usesIndex) {
      report.findings.push_back({
          PlanDiffKind::AccessPathMismatch,
          PlanDiffSeverity::Info,
          objLabel,
          "Local TableScan",
          "Live " + ls->nodeType + (ls->indexName.empty() ? "" : " (" + ls->indexName + ")"),
          "Live optimizer chose an index access path not favored locally."});
    } else if (matchedLocal->kind == PhysicalKind::IndexScan && ls->usesIndex &&
               !matchedLocal->index.empty() && !ls->indexName.empty() &&
               bareIdentifier(matchedLocal->index) != bareIdentifier(ls->indexName)) {
      report.findings.push_back({
          PlanDiffKind::AccessPathMismatch,
          PlanDiffSeverity::Info,
          objLabel,
          "Local IndexScan (" + matchedLocal->index + ")",
          "Live Index (" + ls->indexName + ")",
          "Different index selected between local cost model and live engine."});
    }

    const double liveRows = ls->actualRows.value_or(ls->estimatedRows);
    const double localRows = matchedLocal->rows;
    if (std::max(liveRows, localRows) >= 1.0) {
      const double hi = std::max(1.0, std::max(liveRows, localRows));
      const double lo = std::max(1.0, std::min(liveRows, localRows));
      const double ratio = hi / lo;
      if (ratio >= safeRatioThreshold) {
        const bool severe = ratio >= safeRatioThreshold * 10.0;
        report.findings.push_back({
            PlanDiffKind::CardinalityDrift,
            severe ? PlanDiffSeverity::Critical : PlanDiffSeverity::Warning,
            objLabel,
            "Estimated " + formatRows(localRows) + " rows",
            std::string(ls->actualRows ? "Actual " : "Live estimated ") +
                formatRows(liveRows) + " rows",
            "Refresh table/histogram/MCV statistics via ANALYZE to resolve cardinality drift."});
      }
    }
  }

  for (std::size_t i = 0; i < std::min(localJoins.size(), liveJoins.size()); ++i) {
    const auto *lj = localJoins[i];
    const auto *rj = liveJoins[i];
    const std::string rLower = toLowerCopy(rj->nodeType);
    const bool liveNested = rLower.find("nested loop") != std::string::npos;
    const bool liveHash = rLower.find("hash join") != std::string::npos;
    const bool liveMerge = rLower.find("merge join") != std::string::npos;
    const bool localNested = lj->kind == PhysicalKind::NestedLoopJoin ||
                             lj->kind == PhysicalKind::NestedLoopSemiJoin ||
                             lj->kind == PhysicalKind::NestedLoopAntiJoin ||
                             lj->kind == PhysicalKind::NestedLoopMarkJoin;
    const bool localHash = lj->kind == PhysicalKind::HashJoin ||
                           lj->kind == PhysicalKind::HashSemiJoin ||
                           lj->kind == PhysicalKind::HashAntiJoin ||
                           lj->kind == PhysicalKind::HashMarkJoin;
    const bool localMerge = lj->kind == PhysicalKind::MergeJoin;

    if ((localHash && liveNested) || (localNested && liveHash) ||
        (localMerge && !liveMerge) || (!localMerge && liveMerge)) {
      report.findings.push_back({
          PlanDiffKind::JoinAlgorithmMismatch,
          PlanDiffSeverity::Warning,
          "join#" + std::to_string(i + 1),
          physicalKindName(lj->kind),
          rj->nodeType,
          "Join strategy differs; check join key indexes, memory budget, and input cardinality."});
    }
  }

  report.compatible = std::none_of(
      report.findings.begin(), report.findings.end(),
      [](const PlanComparisonFinding &f) { return f.severity != PlanDiffSeverity::Info; });
  if (report.findings.empty()) {
    report.summary = "Local estimated plan matches live EXPLAIN structure and row scale";
  } else {
    report.summary = "Detected " + std::to_string(report.findings.size()) +
                     " difference(s) between local estimated plan and live EXPLAIN";
  }
  return report;
}

} // namespace quesail::sql::optimizer
