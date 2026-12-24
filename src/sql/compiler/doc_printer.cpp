// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/doc_printer.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include <algorithm>
#include <cctype>
#include <vector>

namespace quesail::sql::compiler {
namespace {

using cst::fmt_doc::DocArena;

std::string formatKw(std::string_view word, bool upper) {
  std::string out(word);
  for (char &ch : out) {
    const unsigned char u = static_cast<unsigned char>(ch);
    ch = static_cast<char>(upper ? std::toupper(u) : std::tolower(u));
  }
  return out;
}

std::string joinQualified(const std::vector<std::string> &parts,
                          const DialectSpec &spec,
                          bool quoted = false) {
  std::string out;
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i > 0) out.push_back('.');
    out += quoted ? spec.quoteIdentifier(parts[i]) : parts[i];
  }
  return out;
}

std::string joinKindKeyword(JoinKind kind, bool upper) {
  switch (kind) {
  case JoinKind::Inner: return formatKw("INNER JOIN", upper);
  case JoinKind::Left: return formatKw("LEFT JOIN", upper);
  case JoinKind::Right: return formatKw("RIGHT JOIN", upper);
  case JoinKind::Full: return formatKw("FULL OUTER JOIN", upper);
  case JoinKind::Cross: return formatKw("CROSS JOIN", upper);
  default: return formatKw("JOIN", upper);
  }
}

class QueryDocBuilder {
public:
  QueryDocBuilder(const ModelProgram &program,
                  const DialectSpec &spec,
                  const DocPrintOptions &opts)
      : program_(program), spec_(spec), opts_(opts), indent_(static_cast<int>(std::clamp<unsigned>(opts.indentWidth, 1, 8))) {}

  int buildQuery(const ModelStatement &stmt, bool isSubquery = false) {
    std::vector<int> parts;

    // WITH [RECURSIVE] CTEs
    if (!stmt.ctes.empty()) {
      parts.push_back(arena_.text(formatKw(stmt.recursiveWith ? "WITH RECURSIVE" : "WITH", opts_.uppercaseKeywords)));
      parts.push_back(arena_.text(" "));
      std::vector<int> cteDocs;
      for (const auto &cte : stmt.ctes) {
        std::vector<int> cparts;
        cparts.push_back(arena_.text(cte.name));
        if (!cte.columns.empty()) {
          cparts.push_back(arena_.text("("));
          for (std::size_t i = 0; i < cte.columns.size(); ++i) {
            if (i > 0) cparts.push_back(arena_.text(", "));
            cparts.push_back(arena_.text(cte.columns[i]));
          }
          cparts.push_back(arena_.text(")"));
        }
        cparts.push_back(arena_.text(" " + formatKw("AS", opts_.uppercaseKeywords) + " ("));
        if (cte.query > 0 && cte.query <= program_.queries.size()) {
          cparts.push_back(arena_.indent(indent_, arena_.concat({
              arena_.softBreak(),
              buildQuery(program_.queries[cte.query - 1], true)})));
        }
        cparts.push_back(arena_.softBreak());
        cparts.push_back(arena_.text(")"));
        cteDocs.push_back(arena_.group(arena_.concat(std::move(cparts))));
      }
      parts.push_back(arena_.join(arena_.concat({arena_.text(","), arena_.softLine()}), cteDocs));
      parts.push_back(arena_.softLine());
    }

    // SELECT [DISTINCT] [TOP (n)] <projections>
    std::string selectHead = formatKw("SELECT", opts_.uppercaseKeywords);
    if (stmt.distinct) selectHead += " " + formatKw("DISTINCT", opts_.uppercaseKeywords);
    if (spec_.pagination == PlanPaginationStyle::TopOrOffsetFetch && stmt.limit != 0 && stmt.offset == 0) {
      selectHead += " " + formatKw("TOP", opts_.uppercaseKeywords) + " (" + renderExpr(stmt, stmt.limit) + ")";
    }

    std::vector<int> projItems;
    projItems.reserve(stmt.projections.size());
    for (const auto &proj : stmt.projections) {
      std::string text = renderExpr(stmt, proj.expression);
      if (!proj.alias.empty() && !proj.implicitAlias) {
        text += " " + formatKw("AS", opts_.uppercaseKeywords) + " " + proj.alias;
      }
      projItems.push_back(arena_.text(std::move(text)));
    }
    const int projList = arena_.join(arena_.concat({arena_.text(","), arena_.softLine()}), projItems);
    parts.push_back(arena_.group(arena_.concat({
        arena_.text(selectHead),
        arena_.indent(indent_, arena_.concat({arena_.softLine(), projList})),
    })));

    // FROM / JOINs
    if (!stmt.tables.empty()) {
      parts.push_back(arena_.softLine());
      parts.push_back(arena_.text(formatKw("FROM", opts_.uppercaseKeywords) + " "));
      parts.push_back(buildFromClause(stmt));
    } else if (spec_.requiresDualForTablelessSelect) {
      parts.push_back(arena_.softLine());
      parts.push_back(arena_.text(formatKw("FROM", opts_.uppercaseKeywords) + " DUAL"));
    }

    // WHERE
    if (stmt.where != 0) {
      parts.push_back(arena_.softLine());
      parts.push_back(arena_.group(arena_.concat({
          arena_.text(formatKw("WHERE", opts_.uppercaseKeywords)),
          arena_.indent(indent_, arena_.concat({
              arena_.softLine(),
              buildPredicate(stmt, stmt.where),
          })),
      })));
    }

    // GROUP BY
    if (!stmt.groupBy.empty()) {
      std::vector<int> gItems;
      for (ExprId gb : stmt.groupBy) gItems.push_back(arena_.text(renderExpr(stmt, gb)));
      parts.push_back(arena_.softLine());
      parts.push_back(arena_.group(arena_.concat({
          arena_.text(formatKw("GROUP BY", opts_.uppercaseKeywords)),
          arena_.indent(indent_, arena_.concat({
              arena_.softLine(),
              arena_.join(arena_.concat({arena_.text(","), arena_.softLine()}), gItems),
          })),
      })));
    }

    // HAVING
    if (stmt.having != 0) {
      parts.push_back(arena_.softLine());
      parts.push_back(arena_.text(formatKw("HAVING", opts_.uppercaseKeywords) + " " + renderExpr(stmt, stmt.having)));
    }

    // ORDER BY
    if (!stmt.orderBy.empty()) {
      std::vector<int> oItems;
      for (const auto &ob : stmt.orderBy) {
        std::string item = renderExpr(stmt, ob.expression);
        if (ob.descending) item += " " + formatKw("DESC", opts_.uppercaseKeywords);
        oItems.push_back(arena_.text(std::move(item)));
      }
      parts.push_back(arena_.softLine());
      parts.push_back(arena_.group(arena_.concat({
          arena_.text(formatKw("ORDER BY", opts_.uppercaseKeywords)),
          arena_.indent(indent_, arena_.concat({
              arena_.softLine(),
              arena_.join(arena_.concat({arena_.text(","), arena_.softLine()}), oItems),
          })),
      })));
    }

    // Pagination (driven strictly by DialectSpec::pagination)
    if (stmt.limit != 0 || stmt.offset != 0) {
      if (spec_.pagination == PlanPaginationStyle::OffsetFetch ||
          (spec_.pagination == PlanPaginationStyle::TopOrOffsetFetch && stmt.offset != 0)) {
        if (stmt.offset != 0) {
          parts.push_back(arena_.softLine());
          parts.push_back(arena_.text(formatKw("OFFSET", opts_.uppercaseKeywords) + " " +
                                      renderExpr(stmt, stmt.offset) + " " +
                                      formatKw("ROWS", opts_.uppercaseKeywords)));
        }
        if (stmt.limit != 0) {
          parts.push_back(arena_.softLine());
          parts.push_back(arena_.text(formatKw("FETCH NEXT", opts_.uppercaseKeywords) + " " +
                                      renderExpr(stmt, stmt.limit) + " " +
                                      formatKw("ROWS ONLY", opts_.uppercaseKeywords)));
        }
      } else if (spec_.pagination != PlanPaginationStyle::TopOrOffsetFetch) {
        if (stmt.limit != 0) {
          parts.push_back(arena_.softLine());
          parts.push_back(arena_.text(formatKw("LIMIT", opts_.uppercaseKeywords) + " " + renderExpr(stmt, stmt.limit)));
        }
        if (stmt.offset != 0) {
          parts.push_back(arena_.softLine());
          parts.push_back(arena_.text(formatKw("OFFSET", opts_.uppercaseKeywords) + " " + renderExpr(stmt, stmt.offset)));
        }
      }
    }

    const int doc = arena_.group(arena_.concat(std::move(parts)));
    return isSubquery ? doc : arena_.concat({doc, arena_.text(";")});
  }

  const DocArena &arena() const noexcept { return arena_; }

private:
  int buildFromClause(const ModelStatement &stmt) {
    if (stmt.from != 0 && stmt.from <= stmt.relations.size()) {
      return buildRelation(stmt, stmt.from);
    }
    return arena_.text(renderTable(stmt, 0));
  }

  int buildRelation(const ModelStatement &stmt, RelationId rid) {
    if (rid == 0 || rid > stmt.relations.size()) return arena_.text("");
    const auto &rel = stmt.relations[rid - 1];
    if (rel.left == 0 && rel.right == 0) {
      return arena_.text(renderTable(stmt, rel.table));
    }
    std::vector<int> parts;
    if (rel.left != 0) parts.push_back(buildRelation(stmt, rel.left));
    parts.push_back(arena_.softLine());
    parts.push_back(arena_.text(joinKindKeyword(rel.join, opts_.uppercaseKeywords) + " "));
    if (rel.right != 0) parts.push_back(buildRelation(stmt, rel.right));
    if (rel.condition != 0) {
      parts.push_back(arena_.text(" " + formatKw("ON", opts_.uppercaseKeywords) + " " + renderExpr(stmt, rel.condition)));
    }
    return arena_.concat(std::move(parts));
  }

  int buildPredicate(const ModelStatement &stmt, ExprId eid) {
    if (eid == 0 || eid >= stmt.expressions.size()) return arena_.text("");
    const auto &ex = stmt.expressions[eid];
    if (isModelBinaryExpr(ex) && (ex.value == "AND" || ex.value == "OR") && ex.operands.size() == 2) {
      return arena_.concat({
          buildPredicate(stmt, ex.operands[0]),
          arena_.softLine(),
          arena_.text(formatKw(ex.value, opts_.uppercaseKeywords) + " "),
          buildPredicate(stmt, ex.operands[1]),
      });
    }
    return arena_.text(renderExpr(stmt, eid));
  }

  std::string renderTable(const ModelStatement &stmt, std::size_t idx) const {
    if (idx >= stmt.tables.size()) return {};
    const auto &t = stmt.tables[idx];
    std::string out;
    if (t.query > 0 && t.query <= program_.queries.size()) {
      DocPrintOptions subOpts = opts_;
      subOpts.layout.columnLimit = 120;
      out = "(" + printSubquery(program_.queries[t.query - 1], subOpts) + ")";
    } else {
      out = joinQualified(t.name, spec_);
    }
    if (!t.alias.empty() && (t.name.empty() || t.alias != t.name.back())) {
      if (spec_.supportsAsOnDerivedTable || t.query == 0) out += " " + t.alias;
      else out += " " + t.alias;
    }
    return out;
  }

  std::string printSubquery(const ModelStatement &sub, const DocPrintOptions &subOpts) const {
    QueryDocBuilder inner(program_, spec_, subOpts);
    const int root = inner.buildQuery(sub, true);
    return cst::fmt_doc::renderDoc(inner.arena(), root, subOpts.layout, "\n");
  }

  std::string renderExpr(const ModelStatement &stmt, ExprId eid) const {
    if (eid == 0 || eid >= stmt.expressions.size()) return {};
    const auto &ex = stmt.expressions[eid];
    if (isModelNameExpr(ex)) return joinQualified(ex.name, spec_);
    if (isModelNumberExpr(ex)) return ex.value;
    if (isModelStringExpr(ex)) return "'" + ex.value + "'";
    if (isModelNullExpr(ex)) return formatKw("NULL", opts_.uppercaseKeywords);
    if (isModelBooleanExpr(ex)) return formatKw(ex.value, opts_.uppercaseKeywords);
    if (isModelParameterExpr(ex)) return ex.value;
    if (isModelStarExpr(ex))
      return ex.name.empty() ? "*" : joinQualified(ex.name, spec_) + ".*";
    if (isModelUnaryExpr(ex))
      return ex.value + (ex.operands.empty() ? "" : " " + renderExpr(stmt, ex.operands[0]));
    if (isModelBinaryExpr(ex)) {
      if (ex.operands.size() == 2) {
        return renderExpr(stmt, ex.operands[0]) + " " + ex.value + " " + renderExpr(stmt, ex.operands[1]);
      }
      return ex.value;
    }
    if (isModelCallExpr(ex)) {
      std::string out = joinQualified(ex.name, spec_) + "(";
      for (std::size_t i = 0; i < ex.operands.size(); ++i) {
        if (i > 0) out += ", ";
        out += renderExpr(stmt, ex.operands[i]);
      }
      out.push_back(')');
      return out;
    }
    if (isModelIsNullExpr(ex))
      return (ex.operands.empty() ? "" : renderExpr(stmt, ex.operands[0])) + " " +
             formatKw(ex.value.empty() ? "IS NULL" : ex.value, opts_.uppercaseKeywords);
    if (isModelInExpr(ex)) {
      if (!ex.operands.empty()) {
        std::string out = renderExpr(stmt, ex.operands[0]) + " " + formatKw("IN", opts_.uppercaseKeywords) + " (";
        for (std::size_t i = 1; i < ex.operands.size(); ++i) {
          if (i > 1) out += ", ";
          out += renderExpr(stmt, ex.operands[i]);
        }
        out.push_back(')');
        return out;
      }
      return ex.value;
    }
    if (isModelCaseExpr(ex)) {
      std::string out = formatKw("CASE", opts_.uppercaseKeywords);
      for (std::size_t i = 0; i + 1 < ex.operands.size(); i += 2) {
        out += " " + formatKw("WHEN", opts_.uppercaseKeywords) + " " + renderExpr(stmt, ex.operands[i]) +
               " " + formatKw("THEN", opts_.uppercaseKeywords) + " " + renderExpr(stmt, ex.operands[i + 1]);
      }
      if (ex.operands.size() % 2 == 1) {
        out += " " + formatKw("ELSE", opts_.uppercaseKeywords) + " " + renderExpr(stmt, ex.operands.back());
      }
      out += " " + formatKw("END", opts_.uppercaseKeywords);
      return out;
    }
    return ex.value.empty() ? joinQualified(ex.name, spec_) : ex.value;
  }

  const ModelProgram &program_;
  const DialectSpec &spec_;
  const DocPrintOptions &opts_;
  int indent_ = 2;
  DocArena arena_;
};

} // namespace

std::string printQueryWithDocIr(const ModelProgram &program,
                                DialectProfile targetProfile,
                                const DocPrintOptions &options) {
  if (program.queries.empty()) return {};
  const DialectSpec &spec = dialectSpecFor(targetProfile);
  QueryDocBuilder builder(program, spec, options);
  const int rootDoc = builder.buildQuery(program.queries.front(), false);
  return cst::fmt_doc::renderDoc(builder.arena(), rootDoc, options.layout, "\n");
}

} // namespace quesail::sql::compiler
