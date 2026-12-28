// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/view_column_trace.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include <QCryptographicHash>
#include <QHash>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <list>

namespace quesail {
namespace {

constexpr int kMaxViewSqlBytes = 32 * 1024;
constexpr int kMaxViewDepth = 4;
constexpr int kMaxCteDepth = 6;
constexpr int kMaxExprSources = 4;
constexpr int kMaxExprPreviewChars = 140;
constexpr std::size_t kMaxCacheEntries = 64;

struct NormalizedViewSql {
  QStringList explicitColumns;
  QString selectBody;
};

struct CacheEntry {
  QString key;
  ViewColumnTraceResult result;
};

QMutex &cacheMutex() {
  static QMutex mutex;
  return mutex;
}

std::list<CacheEntry> &cacheLru() {
  static std::list<CacheEntry> entries;
  return entries;
}

QHash<QString, std::list<CacheEntry>::iterator> &cacheIndex() {
  static QHash<QString, std::list<CacheEntry>::iterator> index;
  return index;
}

QString unquoteIdent(const QString &raw) {
  const QString s = raw.trimmed();
  if (s.size() >= 2) {
    const QChar first = s[0];
    const QChar last = s[int(s.size()) - 1];
    if ((first == QLatin1Char('"') && last == QLatin1Char('"')) ||
        (first == QLatin1Char('`') && last == QLatin1Char('`')) ||
        (first == QLatin1Char('[') && last == QLatin1Char(']'))) {
      QString inner = s.mid(1, int(s.size()) - 2);
      if (first == QLatin1Char('"')) inner.replace(QStringLiteral("\"\""), QStringLiteral("\""));
      else if (first == QLatin1Char('`')) inner.replace(QStringLiteral("``"), QStringLiteral("`"));
      else if (first == QLatin1Char('[')) inner.replace(QStringLiteral("]]"), QStringLiteral("]"));
      return inner;
    }
  }
  return s;
}

QString tokenText(const std::string &utf8, const sql::Token &tok) {
  if (tok.begin > utf8.size() || tok.end > utf8.size() || tok.end <= tok.begin) return {};
  return QString::fromUtf8(utf8.data() + tok.begin, int(tok.end - tok.begin));
}

QString upperToken(const std::string &utf8, const sql::Token &tok) {
  return tokenText(utf8, tok).toUpper();
}

sql::Dialect lexicalDialectFor(DatabaseKind kind) {
  if (isMySqlFamily(kind) || isAnalyticalMySql(kind) || kind == DatabaseKind::GBase8a)
    return sql::Dialect::MySQL;
  if (usesOracleSql(kind) || kind == DatabaseKind::Dameng || kind == DatabaseKind::YashanDb)
    return sql::Dialect::Oracle;
  if (kind == DatabaseKind::SQLServer)
    return sql::Dialect::SQLServer;
  if (kind == DatabaseKind::SQLite)
    return sql::Dialect::SQLite;
  if (kind == DatabaseKind::ClickHouse)
    return sql::Dialect::ClickHouse;
  if (kind == DatabaseKind::Firebird)
    return sql::Dialect::Firebird;
  if (kind == DatabaseKind::Snowflake)
    return sql::Dialect::Snowflake;
  return sql::Dialect::PostgreSQL;
}

bool isViewObject(const MetadataObject &obj) {
  return obj.kind == QLatin1String("view") || obj.kind == QLatin1String("materializedView");
}

QString normalizedObjLabel(const MetadataObject &obj, const QString &colName) {
  if (!obj.name.isEmpty()) return obj.name + QLatin1Char('.') + colName;
  return colName;
}

bool hasColumnCaseInsensitive(const MetadataObject &obj, const QString &colName, MetadataColumn *outCol = nullptr) {
  for (const auto &c : obj.columns) {
    if (c.name.compare(colName, Qt::CaseInsensitive) == 0) {
      if (outCol) *outCol = c;
      return true;
    }
  }
  return false;
}

bool isPkColumn(const MetadataObject &obj, const QString &colName) {
  for (const auto &pk : obj.primaryKey) {
    if (pk.compare(colName, Qt::CaseInsensitive) == 0) return true;
  }
  return false;
}

TracedSourceColumn makeSourceFromObject(const MetadataObject &obj, const QString &colName) {
  TracedSourceColumn src;
  src.database = obj.database;
  src.schema = obj.schema;
  src.table = obj.name;
  src.column = colName;
  src.objectKind = obj.kind;
  MetadataColumn mc;
  if (hasColumnCaseInsensitive(obj, colName, &mc)) {
    src.column = mc.name;
    src.type = mc.type;
    src.comment = mc.comments;
    src.nullability = mc.nullability;
    if (src.nullability == ColumnNullability::Unknown && mc.nonNullKnown)
      src.nullability = ColumnNullability::NotNull;
  }
  src.isPrimaryKey = isPkColumn(obj, src.column);
  return src;
}

std::optional<MetadataObject> findRelation(const MetadataSnapshotPtr &primary,
                                           const QVector<MetadataSnapshotPtr> &related,
                                           const QString &database,
                                           const QString &schema,
                                           const QString &name) {
  if (!primary || name.isEmpty()) return std::nullopt;
  QStringList owners;
  if (!schema.isEmpty()) owners << schema;
  if (!database.isEmpty() && !owners.contains(database)) owners << database;
  if (owners.isEmpty()) {
    for (const auto &sp : primary->searchPath)
      if (!sp.isEmpty() && !owners.contains(sp)) owners << sp;
    if (!primary->schema.isEmpty() && !owners.contains(primary->schema)) owners << primary->schema;
    if (!primary->database.isEmpty() && !owners.contains(primary->database)) owners << primary->database;
  }
  if (auto hit = MetadataCatalog::exactCachedRelation(*primary, related, owners, name, !schema.isEmpty()))
    return hit;
  // Case-insensitive fallback scan in primary and related snapshots.
  const auto scanSnapshot = [&](const MetadataSnapshotPtr &snap) -> std::optional<MetadataObject> {
    if (!snap) return std::nullopt;
    std::optional<MetadataObject> fallback;
    for (const auto &obj : snap->objects) {
      if (obj.kind != QLatin1String("table") && !isViewObject(obj)) continue;
      if (obj.name.compare(name, Qt::CaseInsensitive) != 0) continue;
      if (!schema.isEmpty() && !obj.schema.isEmpty() && obj.schema.compare(schema, Qt::CaseInsensitive) == 0)
        return obj;
      if (!database.isEmpty() && !obj.database.isEmpty() && obj.database.compare(database, Qt::CaseInsensitive) == 0 &&
          (schema.isEmpty() || obj.schema.isEmpty()))
        return obj;
      if (!fallback) fallback = obj;
    }
    return fallback;
  };
  if (auto hit = scanSnapshot(primary)) return hit;
  for (const auto &peer : related) {
    if (auto hit = scanSnapshot(peer)) return hit;
  }
  return std::nullopt;
}

std::vector<sql::Token> nonCommentTokens(const std::string &utf8, sql::Dialect dialect) {
  const auto lexed = sql::lex(utf8, dialect);
  std::vector<sql::Token> out;
  out.reserve(lexed.tokens.size());
  for (const auto &t : lexed.tokens) {
    if (t.kind != sql::TokenKind::Comment) out.push_back(t);
  }
  return out;
}

NormalizedViewSql normalizeViewSelectBody(const QString &rawDdl, DatabaseKind kind) {
  NormalizedViewSql out;
  QString trimmed = rawDdl.trimmed();
  if (trimmed.isEmpty()) return out;
  QByteArray utf8Bytes = trimmed.toUtf8();
  if (utf8Bytes.size() > kMaxViewSqlBytes) return out;
  const std::string utf8(utf8Bytes.constData(), std::size_t(utf8Bytes.size()));
  const auto lexDialect = lexicalDialectFor(kind);
  const auto tokens = nonCommentTokens(utf8, lexDialect);
  if (tokens.empty()) return out;

  const QString head = upperToken(utf8, tokens[0]);
  std::size_t bodyStart = 0;
  if (head == QLatin1String("CREATE")) {
    // Find VIEW / MATERIALIZED VIEW keyword, optional column list before AS.
    int parenDepth = 0;
    std::size_t viewIdx = tokens.size();
    for (std::size_t i = 1; i < tokens.size(); ++i) {
      const QString w = upperToken(utf8, tokens[i]);
      if (tokens[i].kind == sql::TokenKind::Symbol && w == QLatin1String("(")) ++parenDepth;
      else if (tokens[i].kind == sql::TokenKind::Symbol && w == QLatin1String(")")) {
        if (parenDepth > 0) --parenDepth;
      } else if (parenDepth == 0 && w == QLatin1String("VIEW")) {
        viewIdx = i;
        break;
      }
    }
    if (viewIdx >= tokens.size()) return out;
    // Skip view name (possibly schema.name), then read optional (col1, col2, ...) before AS.
    std::size_t asIdx = tokens.size();
    for (std::size_t i = viewIdx + 1; i < tokens.size(); ++i) {
      const QString t = tokenText(utf8, tokens[i]);
      const QString u = t.toUpper();
      if (tokens[i].kind == sql::TokenKind::Symbol && t == QLatin1String("(")) {
        QStringList cols;
        std::size_t j = i + 1;
        int depth = 1;
        QString current;
        while (j < tokens.size() && depth > 0) {
          const QString jt = tokenText(utf8, tokens[j]);
          if (tokens[j].kind == sql::TokenKind::Symbol && jt == QLatin1String("(")) ++depth;
          else if (tokens[j].kind == sql::TokenKind::Symbol && jt == QLatin1String(")")) {
            --depth;
            if (depth == 0) {
              if (!current.isEmpty()) cols << unquoteIdent(current);
              break;
            }
          } else if (depth == 1 && tokens[j].kind == sql::TokenKind::Symbol && jt == QLatin1String(",")) {
            if (!current.isEmpty()) cols << unquoteIdent(current);
            current.clear();
          } else if (depth == 1 && current.isEmpty() &&
                     (tokens[j].kind == sql::TokenKind::Word || tokens[j].kind == sql::TokenKind::Identifier)) {
            current = jt;
          }
          ++j;
        }
        if (j < tokens.size() && depth == 0) {
          // Verify next non-comment token is AS (or option keyword before AS).
          out.explicitColumns = cols;
          i = j;
        }
      } else if (tokens[i].kind == sql::TokenKind::Word && u == QLatin1String("AS")) {
        asIdx = i;
        break;
      }
    }
    if (asIdx + 1 >= tokens.size()) return out;
    bodyStart = tokens[asIdx + 1].begin;
  } else if (head == QLatin1String("SELECT") || head == QLatin1String("WITH") ||
             (tokens[0].kind == sql::TokenKind::Symbol && head == QLatin1String("("))) {
    bodyStart = tokens[0].begin;
  } else {
    return out;
  }

  // Find end of query, stripping trailing ';', WITH CHECK OPTION, WITH READ ONLY.
  std::size_t bodyEnd = utf8.size();
  std::size_t lastIdx = tokens.size();
  while (lastIdx > 0 && tokens[lastIdx - 1].begin >= bodyStart) {
    const QString t = tokenText(utf8, tokens[lastIdx - 1]);
    if (tokens[lastIdx - 1].kind == sql::TokenKind::Symbol && t == QLatin1String(";")) {
      bodyEnd = tokens[lastIdx - 1].begin;
      --lastIdx;
      continue;
    }
    break;
  }
  // Check trailing WITH [CASCADED|LOCAL] CHECK OPTION or WITH READ ONLY at paren depth 0.
  int depth = 0;
  std::size_t tailWith = tokens.size();
  for (std::size_t i = 0; i < lastIdx; ++i) {
    if (tokens[i].begin < bodyStart) continue;
    const QString t = upperToken(utf8, tokens[i]);
    if (tokens[i].kind == sql::TokenKind::Symbol && t == QLatin1String("(")) ++depth;
    else if (tokens[i].kind == sql::TokenKind::Symbol && t == QLatin1String(")")) { if (depth > 0) --depth; }
    else if (depth == 0 && tokens[i].kind == sql::TokenKind::Word && t == QLatin1String("WITH")) {
      if (i + 2 < lastIdx) {
        const QString n1 = upperToken(utf8, tokens[i + 1]);
        const QString n2 = upperToken(utf8, tokens[i + 2]);
        const bool checkOpt = (n1 == QLatin1String("CHECK") && n2 == QLatin1String("OPTION")) ||
            ((n1 == QLatin1String("CASCADED") || n1 == QLatin1String("LOCAL")) && n2 == QLatin1String("CHECK"));
        const bool readOnly = (n1 == QLatin1String("READ") && n2 == QLatin1String("ONLY"));
        if (checkOpt || readOnly) tailWith = i;
      }
    }
  }
  if (tailWith < lastIdx) bodyEnd = tokens[tailWith].begin;

  if (bodyEnd <= bodyStart) return out;
  out.selectBody = QString::fromUtf8(utf8.data() + bodyStart, int(bodyEnd - bodyStart)).trimmed();
  return out;
}

QString collapseExprPreview(const std::string &bodyUtf8, sql::compiler::SourceRange range) {
  if (range.end <= range.begin || range.end > bodyUtf8.size()) return {};
  QString s = QString::fromUtf8(bodyUtf8.data() + range.begin, int(range.end - range.begin)).simplified();
  if (s.size() > kMaxExprPreviewChars)
    s = s.left(kMaxExprPreviewChars - 3).trimmed() + QStringLiteral("...");
  return s;
}

void collectExprSourceRefs(const sql::compiler::ModelProgram &model,
                           const sql::compiler::ModelStatement &stmt,
                           std::size_t exprId,
                           std::vector<std::pair<const sql::compiler::ModelTable *, std::size_t>> &out,
                           QSet<quint64> &seenExprs,
                           int depth) {
  if (depth > 16 || exprId == 0 || exprId >= stmt.expressions.size() || int(out.size()) >= kMaxExprSources)
    return;
  const quint64 key = (quint64(stmt.id) << 32) | quint64(exprId);
  if (seenExprs.contains(key)) return;
  seenExprs.insert(key);

  const auto &expr = stmt.expressions[exprId];
  if (sql::compiler::isModelNameExpr(expr) && expr.binding &&
      expr.binding->scope >= 1 && expr.binding->scope <= model.size()) {
    const auto &scopeStmt = model.at(expr.binding->scope - 1);
    if (expr.binding->table < scopeStmt.tables.size()) {
      const auto *tbl = &scopeStmt.tables[expr.binding->table];
      const auto colIdx = expr.binding->column;
      bool dup = false;
      for (const auto &p : out) {
        if (p.first == tbl && p.second == colIdx) { dup = true; break; }
      }
      if (!dup) out.push_back({tbl, colIdx});
    }
    return;
  }
  for (const auto child : expr.operands) {
    collectExprSourceRefs(model, stmt, child, out, seenExprs, depth + 1);
    if (int(out.size()) >= kMaxExprSources) return;
  }
}

bool lexicalFallbackDirect(const MetadataSnapshotPtr &primary,
                           const QVector<MetadataSnapshotPtr> &related,
                           const NormalizedViewSql &norm,
                           const QString &targetCol,
                           DatabaseKind kind,
                           QString &outSchema,
                           QString &outTable,
                           QString &outCol) {
  const QByteArray bytes = norm.selectBody.toUtf8();
  const std::string utf8(bytes.constData(), std::size_t(bytes.size()));
  const auto tokens = nonCommentTokens(utf8, lexicalDialectFor(kind));
  if (tokens.size() < 4 || upperToken(utf8, tokens[0]) != QLatin1String("SELECT")) return false;

  // Locate top-level FROM.
  int depth = 0;
  std::size_t fromIdx = tokens.size();
  for (std::size_t i = 1; i < tokens.size(); ++i) {
    const QString t = tokenText(utf8, tokens[i]);
    if (tokens[i].kind == sql::TokenKind::Symbol && t == QLatin1String("(")) ++depth;
    else if (tokens[i].kind == sql::TokenKind::Symbol && t == QLatin1String(")")) { if (depth > 0) --depth; }
    else if (depth == 0 && tokens[i].kind == sql::TokenKind::Word && t.toUpper() == QLatin1String("FROM")) {
      fromIdx = i;
      break;
    }
  }
  if (fromIdx + 1 >= tokens.size()) return false;

  // Parse single FROM table (reject JOIN / comma).
  std::size_t tIdx = fromIdx + 1;
  QStringList tblParts;
  while (tIdx < tokens.size()) {
    const auto &tk = tokens[tIdx];
    if (tk.kind == sql::TokenKind::Word || tk.kind == sql::TokenKind::Identifier) {
      tblParts << unquoteIdent(tokenText(utf8, tk));
      ++tIdx;
      if (tIdx < tokens.size() && tokens[tIdx].kind == sql::TokenKind::Symbol &&
          tokenText(utf8, tokens[tIdx]) == QLatin1String(".")) {
        ++tIdx;
        continue;
      }
      break;
    }
    break;
  }
  if (tblParts.isEmpty()) return false;
  QString tableName = tblParts.back();
  QString schemaName = tblParts.size() >= 2 ? tblParts[int(tblParts.size()) - 2] : QString{};
  QString tableAlias;
  if (tIdx < tokens.size() && tokens[tIdx].kind == sql::TokenKind::Word) {
    QString next = upperToken(utf8, tokens[tIdx]);
    if (next == QLatin1String("AS") && tIdx + 1 < tokens.size()) {
      tableAlias = unquoteIdent(tokenText(utf8, tokens[tIdx + 1]));
      tIdx += 2;
    } else if (next != QLatin1String("WHERE") && next != QLatin1String("GROUP") &&
               next != QLatin1String("ORDER") && next != QLatin1String("HAVING") &&
               next != QLatin1String("LIMIT") && next != QLatin1String("UNION") &&
               next != QLatin1String("JOIN") && next != QLatin1String("LEFT") &&
               next != QLatin1String("RIGHT") && next != QLatin1String("INNER") &&
               next != QLatin1String("FULL") && next != QLatin1String("CROSS")) {
      tableAlias = unquoteIdent(tokenText(utf8, tokens[tIdx]));
      ++tIdx;
    }
  }
  if (tIdx < tokens.size()) {
    const QString next = upperToken(utf8, tokens[tIdx]);
    if (next == QLatin1String(",") || next == QLatin1String("JOIN") || next == QLatin1String("LEFT") ||
        next == QLatin1String("RIGHT") || next == QLatin1String("INNER") ||
        next == QLatin1String("FULL") || next == QLatin1String("CROSS"))
      return false;
  }

  // Split SELECT list by top-level commas.
  std::size_t sStart = 1;
  if (sStart < fromIdx) {
    const QString mod = upperToken(utf8, tokens[sStart]);
    if (mod == QLatin1String("DISTINCT") || mod == QLatin1String("ALL")) ++sStart;
  }
  QVector<std::pair<std::size_t, std::size_t>> items;
  std::size_t itemStart = sStart;
  depth = 0;
  for (std::size_t i = sStart; i < fromIdx; ++i) {
    const QString t = tokenText(utf8, tokens[i]);
    if (tokens[i].kind == sql::TokenKind::Symbol && t == QLatin1String("(")) ++depth;
    else if (tokens[i].kind == sql::TokenKind::Symbol && t == QLatin1String(")")) { if (depth > 0) --depth; }
    else if (depth == 0 && tokens[i].kind == sql::TokenKind::Symbol && t == QLatin1String(",")) {
      if (i > itemStart) items.push_back({itemStart, i});
      itemStart = i + 1;
    }
  }
  if (fromIdx > itemStart) items.push_back({itemStart, fromIdx});
  if (items.isEmpty()) return false;

  // Check explicit column list mapping first.
  int explicitIdx = -1;
  for (int i = 0; i < int(norm.explicitColumns.size()); ++i) {
    if (norm.explicitColumns[i].compare(targetCol, Qt::CaseInsensitive) == 0) {
      explicitIdx = i;
      break;
    }
  }

  for (int i = 0; i < int(items.size()); ++i) {
    if (explicitIdx >= 0 && i != explicitIdx) continue;
    const std::size_t a = items[i].first;
    const std::size_t b = items[i].second;
    // Wildcard `*` or `t.*`
    if ((b - a == 1 && tokenText(utf8, tokens[a]) == QLatin1String("*")) ||
        (b - a == 3 && tokenText(utf8, tokens[a + 1]) == QLatin1String(".") &&
         tokenText(utf8, tokens[a + 2]) == QLatin1String("*"))) {
      auto rel = findRelation(primary, related, {}, schemaName, tableName);
      if (rel && hasColumnCaseInsensitive(*rel, targetCol)) {
        outSchema = schemaName;
        outTable = tableName;
        outCol = targetCol;
        return true;
      }
      continue;
    }
    // Simple `col`, `t.col`, `col AS alias`, `t.col alias`
    std::size_t colEnd = b;
    QString alias;
    if (b - a >= 3 && upperToken(utf8, tokens[b - 2]) == QLatin1String("AS")) {
      alias = unquoteIdent(tokenText(utf8, tokens[b - 1]));
      colEnd = b - 2;
    } else if (b - a >= 2 &&
               (tokens[b - 1].kind == sql::TokenKind::Word || tokens[b - 1].kind == sql::TokenKind::Identifier) &&
               tokenText(utf8, tokens[b - 2]) != QLatin1String(".")) {
      alias = unquoteIdent(tokenText(utf8, tokens[b - 1]));
      colEnd = b - 1;
    }
    if (colEnd - a == 1 && (tokens[a].kind == sql::TokenKind::Word || tokens[a].kind == sql::TokenKind::Identifier)) {
      const QString col = unquoteIdent(tokenText(utf8, tokens[a]));
      const QString outName = alias.isEmpty() ? col : alias;
      if (explicitIdx == i || outName.compare(targetCol, Qt::CaseInsensitive) == 0) {
        outSchema = schemaName;
        outTable = tableName;
        outCol = col;
        return true;
      }
    } else if (colEnd - a == 3 && tokenText(utf8, tokens[a + 1]) == QLatin1String(".")) {
      const QString qual = unquoteIdent(tokenText(utf8, tokens[a]));
      const QString col = unquoteIdent(tokenText(utf8, tokens[a + 2]));
      const QString outName = alias.isEmpty() ? col : alias;
      if ((tableAlias.isEmpty() || qual.compare(tableAlias, Qt::CaseInsensitive) == 0 ||
           qual.compare(tableName, Qt::CaseInsensitive) == 0) &&
          (explicitIdx == i || outName.compare(targetCol, Qt::CaseInsensitive) == 0)) {
        outSchema = schemaName;
        outTable = tableName;
        outCol = col;
        return true;
      }
    }
  }
  return false;
}

ViewColumnTraceResult traceRecursive(
    const MetadataSnapshotPtr &primary,
    const QVector<MetadataSnapshotPtr> &related,
    const QString &database,
    const QString &schema,
    const QString &viewName,
    const QString &columnName,
    QSet<QString> &visited,
    int depth) {
  ViewColumnTraceResult result;
  auto rel = findRelation(primary, related, database, schema, viewName);
  if (!rel || !isViewObject(*rel)) return result;

  const QString visitKey = (rel->database + QLatin1Char('|') + rel->schema + QLatin1Char('|') +
                            rel->name + QLatin1Char('|') + columnName).toLower();
  if (visited.contains(visitKey)) {
    result.status = ViewTraceStatus::Unresolved;
    result.hopChain << normalizedObjLabel(*rel, columnName);
    result.truncatedReason = QStringLiteral("cycle");
    return result;
  }
  if (depth > kMaxViewDepth) {
    result.status = ViewTraceStatus::Unresolved;
    result.hopChain << normalizedObjLabel(*rel, columnName);
    result.truncatedReason = QStringLiteral("depth");
    return result;
  }
  if (rel->definition.trimmed().isEmpty()) {
    result.status = ViewTraceStatus::Unresolved;
    result.hopChain << normalizedObjLabel(*rel, columnName);
    return result;
  }
  visited.insert(visitKey);

  const QString currentHop = normalizedObjLabel(*rel, columnName);
  const auto norm = normalizeViewSelectBody(rel->definition, primary->driver);
  if (norm.selectBody.isEmpty()) {
    result.status = ViewTraceStatus::Unresolved;
    result.hopChain << currentHop;
    return result;
  }

  const auto profile = compilerProfileFor(primary->driver);
  std::unique_ptr<sql::compiler::Compilation> compilation;
  if (profile) {
    MetadataCatalog catalog(primary, related);
    sql::compiler::LanguageOptions options;
    options.extension = profile->extension;
    options.limits.sourceBytes = kMaxViewSqlBytes;
    if (primary->compilerVersion && primary->compilerVersion->release) {
      options.setServerVersions(compilerServerVersions(primary->driver, {}, {}, primary->serverVersion));
    }
    const QString effDb = !rel->database.isEmpty() ? rel->database : primary->database;
    const QString effSchema = !rel->schema.isEmpty() ? rel->schema : primary->schema;
    sql::compiler::NameResolutionContext names{effDb.toStdString(), effSchema.toStdString(), profile->dialect};

    const QByteArray bodyBytes = norm.selectBody.toUtf8();
    const std::string bodyUtf8(bodyBytes.constData(), std::size_t(bodyBytes.size()));
    try {
      compilation = sql::compiler::compile(profile->dialect, bodyUtf8, options, &catalog, names);
    } catch (const std::exception &) {
      compilation.reset();
    }

    if (compilation && !compilation->model.queries.empty()) {
      const auto &model = compilation->model;
      const sql::compiler::ModelStatement *root = &model.queries[0];
      int setGuard = 0;
      while (root->setOperation && root->setOperation->left >= 1 &&
             root->setOperation->left <= model.size() && setGuard++ < 16) {
        root = &model.at(root->setOperation->left - 1);
      }

      // Helper: resolve a (ModelTable, colIdx) through internal CTEs/subqueries.
      const auto resolveInternal = [&](const sql::compiler::ModelTable *startTbl,
                                       std::size_t startCol,
                                       const sql::compiler::ModelStatement *&outStmt,
                                       const sql::compiler::ModelExpression *&outExpr,
                                       const sql::compiler::ModelTable *&outBaseTbl,
                                       std::size_t &outBaseCol) {
        const auto *curTbl = startTbl;
        std::size_t curCol = startCol;
        QSet<quint64> seenQueries;
        for (int cDepth = 0; cDepth < kMaxCteDepth; ++cDepth) {
          if (!curTbl) break;
          if (curTbl->query == 0) {
            outBaseTbl = curTbl;
            outBaseCol = curCol;
            return;
          }
          if (curTbl->query > model.size()) break;
          const quint64 qKey = (quint64(curTbl->query) << 32) | quint64(curCol);
          if (seenQueries.contains(qKey)) break;
          seenQueries.insert(qKey);
          const auto *sub = &model.at(curTbl->query - 1);
          int subGuard = 0;
          while (sub->setOperation && sub->setOperation->left >= 1 &&
                 sub->setOperation->left <= model.size() && subGuard++ < 16) {
            sub = &model.at(sub->setOperation->left - 1);
          }
          if (curCol >= sub->projections.size()) break;
          const auto &proj = sub->projections[curCol];
          if (!proj.expression || proj.expression >= sub->expressions.size()) break;
          const auto &pe = sub->expressions[proj.expression];
          if (sql::compiler::isModelNameExpr(pe) && pe.binding &&
              pe.binding->scope >= 1 && pe.binding->scope <= model.size()) {
            const auto &nextScope = model.at(pe.binding->scope - 1);
            if (pe.binding->table < nextScope.tables.size()) {
              curTbl = &nextScope.tables[pe.binding->table];
              curCol = pe.binding->column;
              continue;
            }
          }
          outStmt = sub;
          outExpr = &pe;
          return;
        }
      };

      const auto resolveTargetRelation = [&](const sql::compiler::ModelTable &tbl,
                                             std::size_t colIdx) -> ViewColumnTraceResult {
        ViewColumnTraceResult subRes;
        if (!tbl.definition) return subRes;
        QString srcColName;
        if (colIdx < tbl.definition->columns.size())
          srcColName = QString::fromStdString(tbl.definition->columns[colIdx].name);
        if (srcColName.isEmpty()) return subRes;
        const QString srcDb = QString::fromStdString(tbl.definition->database);
        const QString srcSchema = QString::fromStdString(tbl.definition->schema);
        const QString srcTable = QString::fromStdString(tbl.definition->name);
        auto srcObj = findRelation(primary, related, srcDb, srcSchema, srcTable);
        if (srcObj && isViewObject(*srcObj)) {
          auto nested = traceRecursive(primary, related, srcObj->database, srcObj->schema,
                                       srcObj->name, srcColName, visited, depth + 1);
          subRes.hopChain << currentHop;
          subRes.hopChain += nested.hopChain;
          subRes.status = nested.status;
          subRes.expressionSql = nested.expressionSql;
          subRes.sources = nested.sources;
          subRes.directBase = nested.directBase;
          subRes.truncatedReason = nested.truncatedReason;
          if (subRes.directBase.table.isEmpty() && subRes.status != ViewTraceStatus::Expression) {
            subRes.directBase = makeSourceFromObject(*srcObj, srcColName);
          }
          return subRes;
        }
        subRes.status = ViewTraceStatus::Direct;
        subRes.hopChain << currentHop;
        if (srcObj) {
          subRes.directBase = makeSourceFromObject(*srcObj, srcColName);
        } else {
          subRes.directBase.database = srcDb;
          subRes.directBase.schema = srcSchema;
          subRes.directBase.table = srcTable;
          subRes.directBase.column = srcColName;
          subRes.directBase.objectKind = QStringLiteral("table");
        }
        subRes.hopChain << (subRes.directBase.table.isEmpty()
                                ? srcColName
                                : (subRes.directBase.table + QLatin1Char('.') + subRes.directBase.column));
        subRes.sources.push_back(subRes.directBase);
        return subRes;
      };

      // Locate matching projection (explicit column list -> named projection -> wildcard).
      int explicitIdx = -1;
      for (int i = 0; i < int(norm.explicitColumns.size()); ++i) {
        if (norm.explicitColumns[i].compare(columnName, Qt::CaseInsensitive) == 0) {
          explicitIdx = i;
          break;
        }
      }

      const sql::compiler::ModelStatement *matchedStmt = root;
      const sql::compiler::ModelProjection *matchedProj = nullptr;
      if (explicitIdx >= 0 && std::size_t(explicitIdx) < root->projections.size()) {
        matchedProj = &root->projections[std::size_t(explicitIdx)];
      }
      if (!matchedProj) {
        for (const auto &proj : root->projections) {
          if (!proj.alias.empty() &&
              QString::fromStdString(proj.alias).compare(columnName, Qt::CaseInsensitive) == 0) {
            matchedProj = &proj;
            break;
          }
          if (proj.alias.empty() && proj.expression && proj.expression < root->expressions.size()) {
            const auto &pe = root->expressions[proj.expression];
            if (sql::compiler::isModelNameExpr(pe) && !pe.name.empty() &&
                QString::fromStdString(pe.name.back()).compare(columnName, Qt::CaseInsensitive) == 0) {
              matchedProj = &proj;
              break;
            }
          }
        }
      }
      if (matchedProj && matchedProj->expression && matchedProj->expression < matchedStmt->expressions.size()) {
        const auto &pe = matchedStmt->expressions[matchedProj->expression];
        const sql::compiler::ModelStatement *effStmt = matchedStmt;
        const sql::compiler::ModelExpression *effExpr = &pe;
        const sql::compiler::ModelTable *baseTbl = nullptr;
        std::size_t baseCol = 0;

        if (sql::compiler::isModelNameExpr(pe) && pe.binding &&
            pe.binding->scope >= 1 && pe.binding->scope <= model.size()) {
          const auto &scopeStmt = model.at(pe.binding->scope - 1);
          if (pe.binding->table < scopeStmt.tables.size()) {
            effStmt = nullptr;
            effExpr = nullptr;
            resolveInternal(&scopeStmt.tables[pe.binding->table], pe.binding->column,
                            effStmt, effExpr, baseTbl, baseCol);
            if (baseTbl) {
              auto traced = resolveTargetRelation(*baseTbl, baseCol);
              if (traced.status != ViewTraceStatus::None) return traced;
            }
          }
        }
        if (effStmt && effExpr && !sql::compiler::isModelNameExpr(*effExpr)) {
          ViewColumnTraceResult exprRes;
          exprRes.status = ViewTraceStatus::Expression;
          exprRes.hopChain << currentHop;
          exprRes.expressionSql = collapseExprPreview(bodyUtf8, effExpr->origin);
          std::vector<std::pair<const sql::compiler::ModelTable *, std::size_t>> refs;
          QSet<quint64> seenExprs;
          for (std::size_t id = 1; id < effStmt->expressions.size(); ++id) {
            if (&effStmt->expressions[id] == effExpr) {
              collectExprSourceRefs(model, *effStmt, id, refs, seenExprs, 0);
              break;
            }
          }
          for (const auto &ref : refs) {
            const sql::compiler::ModelStatement *sStmt = nullptr;
            const sql::compiler::ModelExpression *sExpr = nullptr;
            const sql::compiler::ModelTable *sBaseTbl = nullptr;
            std::size_t sBaseCol = 0;
            resolveInternal(ref.first, ref.second, sStmt, sExpr, sBaseTbl, sBaseCol);
            if (sBaseTbl && sBaseTbl->definition && sBaseCol < sBaseTbl->definition->columns.size()) {
              const auto resolved = resolveTargetRelation(*sBaseTbl, sBaseCol);
              if (resolved.status == ViewTraceStatus::Direct && !resolved.directBase.table.isEmpty()) {
                exprRes.sources.push_back(resolved.directBase);
              } else {
                const QString col = QString::fromStdString(sBaseTbl->definition->columns[sBaseCol].name);
                auto obj = findRelation(primary, related,
                                        QString::fromStdString(sBaseTbl->definition->database),
                                        QString::fromStdString(sBaseTbl->definition->schema),
                                        QString::fromStdString(sBaseTbl->definition->name));
                if (obj) exprRes.sources.push_back(makeSourceFromObject(*obj, col));
              }
            }
            if (int(exprRes.sources.size()) >= kMaxExprSources) break;
          }
          return exprRes;
        }
      } else {
        // Wildcard check: `SELECT *` or `SELECT t.*`
        for (const auto &tbl : root->tables) {
          if (!tbl.definition) continue;
          for (std::size_t ci = 0; ci < tbl.definition->columns.size(); ++ci) {
            const auto &colDef = tbl.definition->columns[ci];
            if (QString::fromStdString(colDef.name).compare(columnName, Qt::CaseInsensitive) != 0)
              continue;
            const sql::compiler::ModelStatement *effStmt = nullptr;
            const sql::compiler::ModelExpression *effExpr = nullptr;
            const sql::compiler::ModelTable *baseTbl = nullptr;
            std::size_t baseCol = 0;
            resolveInternal(&tbl, ci, effStmt, effExpr, baseTbl, baseCol);
            if (baseTbl) {
              auto traced = resolveTargetRelation(*baseTbl, baseCol);
              if (traced.status != ViewTraceStatus::None) return traced;
            }
          }
        }
      }
    }
  }

  // Lightweight single-table lexical fallback.
  QString fbSchema, fbTable, fbCol;
  if (lexicalFallbackDirect(primary, related, norm, columnName, primary->driver, fbSchema, fbTable, fbCol)) {
    auto srcObj = findRelation(primary, related, {}, fbSchema, fbTable);
    if (srcObj) {
      if (isViewObject(*srcObj)) {
        auto nested = traceRecursive(primary, related, srcObj->database, srcObj->schema,
                                     srcObj->name, fbCol, visited, depth + 1);
        result.hopChain << currentHop;
        result.hopChain += nested.hopChain;
        result.status = nested.status;
        result.expressionSql = nested.expressionSql;
        result.sources = nested.sources;
        result.directBase = nested.directBase;
        result.truncatedReason = nested.truncatedReason;
        return result;
      }
      result.status = ViewTraceStatus::Direct;
      result.hopChain << currentHop;
      result.directBase = makeSourceFromObject(*srcObj, fbCol);
      result.hopChain << (result.directBase.table + QLatin1Char('.') + result.directBase.column);
      result.sources.push_back(result.directBase);
      return result;
    }
  }

  result.status = ViewTraceStatus::Unresolved;
  result.hopChain << currentHop;
  return result;
}

} // namespace

ViewColumnTraceResult traceViewColumn(
    const MetadataSnapshotPtr &primary,
    const QVector<MetadataSnapshotPtr> &related,
    const QString &database,
    const QString &schema,
    const QString &viewName,
    const QString &columnName) {
  if (!primary || viewName.isEmpty() || columnName.isEmpty()) return {};
  auto rel = findRelation(primary, related, database, schema, viewName);
  if (!rel || !isViewObject(*rel)) return {};

  const QString defHash = QString::fromLatin1(
      QCryptographicHash::hash(rel->definition.toUtf8(), QCryptographicHash::Sha1).toHex());
  const QString cacheKey = QStringLiteral("%1|%2|%3|%4|%5|%6|%7")
                               .arg(primary->key,
                                    QString::number(primary->refreshedMs),
                                    database.toLower(),
                                    schema.toLower(),
                                    viewName.toLower(),
                                    columnName.toLower(),
                                    defHash);
  {
    QMutexLocker locker(&cacheMutex());
    auto &idx = cacheIndex();
    auto it = idx.find(cacheKey);
    if (it != idx.end()) {
      auto &lru = cacheLru();
      lru.splice(lru.begin(), lru, it.value());
      return it.value()->result;
    }
  }

  QSet<QString> visited;
  auto res = traceRecursive(primary, related, database, schema, viewName, columnName, visited, 0);

  {
    QMutexLocker locker(&cacheMutex());
    auto &lru = cacheLru();
    auto &idx = cacheIndex();
    if (idx.find(cacheKey) == idx.end()) {
      if (lru.size() >= kMaxCacheEntries) {
        idx.remove(lru.back().key);
        lru.pop_back();
      }
      lru.push_front(CacheEntry{cacheKey, res});
      idx.insert(cacheKey, lru.begin());
    }
  }
  return res;
}

void clearViewColumnTraceCache() {
  QMutexLocker locker(&cacheMutex());
  cacheIndex().clear();
  cacheLru().clear();
}

} // namespace quesail
