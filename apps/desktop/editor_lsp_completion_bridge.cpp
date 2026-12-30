// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_lsp_completion_bridge.hpp"
#include "editor_lsp_session.hpp"
#include "editor_offsets.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/redis_commands.hpp"
#include "quesail/sql_editor_helpers.hpp"
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <chrono>
#include <string_view>

namespace quesail::editor_bridge {

namespace {

QString dedupKeyForItem(const EditorCompletionItem &item) {
  return item.kind.toCaseFolded() + QLatin1Char(':') + item.label.toCaseFolded();
}

} // namespace

sc::CompletionOptions buildCompilerCompletionOptions(const CompletionRequestParams &params) {
  sc::CompletionOptions options;
  options.language.calciteExtensions = params.calciteExtensions;
  options.language.extension = params.profile.extension;
  if (params.kind == quesail::DatabaseKind::SQLite) {
    quesail::configureSqliteCompiler(options.language);
  }
  options.language.setServerVersions(params.versions);
  options.language.limits.sourceBytes = 256 * 1024;
  options.language.limits.tokens = 20000;
  options.maxItems = 128;
  options.qualifyColumnsWithAlias = params.qualifyColumnsWithAlias;
  options.autoTableAlias = params.autoTableAlias;
  options.tableAliasStyle = params.tableAliasStyle;
  options.tableAliasUseAs = params.tableAliasUseAs;
  options.tableAliasUppercase = params.tableAliasUppercase;
  options.suggestSequenceNames = params.suggestSequenceNames || params.explicitRequest;
  options.keywordCase = params.keywordCase;
  options.automatic = params.activation == SqlCompletionController::Activation::Automatic;
  options.columnListOnly = params.activation == SqlCompletionController::Activation::ColumnList;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(params.deadlineMs);
  const auto flag = params.cancel;
  options.language.shouldStop = [flag, deadline] {
    return (flag && flag->load()) || std::chrono::steady_clock::now() > deadline;
  };
  return options;
}

QString normalizeInsertTextQuote(const QString &insertText,
                                 quesail::DatabaseKind kind,
                                 bool preserveQuoted) {
  if (insertText.isEmpty()) return insertText;
  const bool isQuoted =
      insertText.size() >= 2 &&
      ((insertText.front() == QLatin1Char('"') && insertText.back() == QLatin1Char('"')) ||
       (insertText.front() == QLatin1Char('`') && insertText.back() == QLatin1Char('`')) ||
       (insertText.front() == QLatin1Char('[') && insertText.back() == QLatin1Char(']')));
  if (!isQuoted) return insertText;
  if (preserveQuoted) return insertText;
  const QString inner = insertText.mid(1, int(insertText.size()) - 2);
  return quesail::quoteIdentifier(inner, kind, quesail::IdentifierQuoting::Minimal);
}

int scorePrefixOrFuzzyMatch(const QString &label, const QString &prefix) {
  if (prefix.isEmpty()) return 0;
  if (label.compare(prefix, Qt::CaseInsensitive) == 0) return 1000;
  if (label.startsWith(prefix, Qt::CaseInsensitive)) return 500 - int(label.size() - prefix.size());
  const int sub = int(label.indexOf(prefix, 0, Qt::CaseInsensitive));
  if (sub >= 0) return 200 - sub;
  int pi = 0;
  for (int li = 0; li < int(label.size()) && pi < int(prefix.size()); ++li) {
    if (label.at(li).toCaseFolded() == prefix.at(pi).toCaseFolded()) {
      ++pi;
    }
  }
  return pi == int(prefix.size()) ? 50 : -1;
}

void mergeAndDeduplicateItems(QVector<EditorCompletionItem> &base,
                              const QVector<EditorCompletionItem> &extra,
                              int maxItems) {
  QSet<QString> seen;
  for (int i = 0; i < int(base.size()); ++i) {
    seen.insert(dedupKeyForItem(base.at(i)));
  }
  for (int i = 0; i < int(extra.size()); ++i) {
    if (maxItems > 0 && int(base.size()) >= maxItems) break;
    const auto &candidate = extra.at(i);
    const QString key = dedupKeyForItem(candidate);
    if (seen.contains(key)) continue;
    seen.insert(key);
    base.push_back(candidate);
  }
}

void rankCompletionItems(QVector<EditorCompletionItem> &items, const QString &prefix) {
  if (prefix.isEmpty() || items.size() < 2) return;
  std::stable_sort(items.begin(), items.end(),
                   [&](const EditorCompletionItem &a, const EditorCompletionItem &b) {
                     const int sa = scorePrefixOrFuzzyMatch(a.label, prefix);
                     const int sb = scorePrefixOrFuzzyMatch(b.label, prefix);
                     return sa > sb;
                   });
}

bool mapCompilerCompletionItem(const sc::CompletionItem &item,
                               std::size_t sourceByteSize,
                               std::size_t byteCursor,
                               bool projectionStar,
                               const Utf16OffsetFn &toUtf16Offset,
                               EditorCompletionItem &out) {
  if (projectionStar && (item.kind != sc::CompletionKind::Snippet ||
                         item.replacement.end != byteCursor ||
                         item.replacement.begin + 1 != item.replacement.end)) {
    return false;
  }
  if (item.replacement.end > sourceByteSize ||
      item.replacement.begin > item.replacement.end ||
      item.cursor > item.insertText.size() ||
      item.selection > item.insertText.size() - item.cursor) {
    return false;
  }
  out.label = QString::fromStdString(item.label);
  out.kind = QString::fromLatin1(sc::completionKindName(item.kind));
  out.insertText = QString::fromStdString(item.insertText);
  out.detail = QString::fromStdString(item.detail);
  out.comment = QString::fromStdString(item.comment).trimmed();
  out.begin = toUtf16Offset(item.replacement.begin);
  out.end = toUtf16Offset(item.replacement.end);
  out.cursor = int(QString::fromUtf8(item.insertText.data(), int(item.cursor)).size());
  out.selection =
      int(QString::fromUtf8(item.insertText.data() + item.cursor, int(item.selection)).size());
  return true;
}

void mapCompilerCompletionResult(const sc::CompletionResult &completed,
                                 std::size_t sourceByteSize,
                                 std::size_t byteCursor,
                                 bool projectionStar,
                                 const Utf16OffsetFn &toUtf16Offset,
                                 EditorCompletionResult &result) {
  for (const auto &item : completed.items) {
    EditorCompletionItem mapped;
    if (mapCompilerCompletionItem(item, sourceByteSize, byteCursor, projectionStar,
                                  toUtf16Offset, mapped)) {
      result.items.push_back(std::move(mapped));
    }
  }
}

EditorSignatureHelp mapSignatureHelpResult(const sc::SignatureHelpResult &raw,
                                           const QByteArray &sourceBytes) {
  EditorSignatureHelp out;
  out.signatures.reserve(int(raw.signatures.size()));
  for (const auto &s : raw.signatures) {
    EditorSignatureItem item;
    item.label = QString::fromStdString(s.label);
    item.documentation = QString::fromStdString(s.documentation);
    item.returnType = QString::fromStdString(s.returnType);
    item.parameters.reserve(int(s.parameters.size()));
    for (const auto &p : s.parameters) {
      EditorSignatureParameter ep;
      ep.label = QString::fromStdString(p.label);
      ep.type = QString::fromStdString(p.type);
      ep.documentation = QString::fromStdString(p.documentation);
      ep.optional = p.optional;
      ep.variadic = p.variadic;
      item.parameters.push_back(std::move(ep));
    }
    out.signatures.push_back(std::move(item));
  }
  out.activeSignature = int(raw.activeSignature);
  out.activeParameter = int(raw.activeParameter);
  if (raw.callRange.end <= std::size_t(sourceBytes.size()) &&
      raw.callRange.begin <= raw.callRange.end) {
    out.callBegin = quesail::ui::editorLength({sourceBytes.constData(), raw.callRange.begin});
    out.callEnd = quesail::ui::editorLength({sourceBytes.constData(), raw.callRange.end});
  }
  return out;
}

QString completionStatusText(const sc::CompletionResult &completed,
                             bool hasMetadata,
                             const quesail::MetadataSnapshotPtr &metadata) {
  QString status;
  if (!completed.diagnostics.empty()) {
    status = QString::fromStdString(completed.diagnostics.front().message);
  } else if (completed.suppressed) {
    status = quesail::trText(QStringLiteral("字符串或注释内不补全"));
  } else if (hasMetadata && !completed.metadataFresh) {
    status = quesail::trText(QStringLiteral("目录候选来自本地缓存，尚未验证"));
  } else {
    status = completed.parsedScope ? quesail::trText(QStringLiteral("语法与作用域补全"))
                                   : quesail::trText(QStringLiteral("局部语法补全"));
  }
  if (metadata && !metadata->objectWarning.isEmpty()) {
    status += QStringLiteral(" · ") + metadata->objectWarning;
  }
  return status;
}

void addProjectionAliasChoices(const sc::CompletionResult &completed,
                               const QByteArray &bytes,
                               const QString &text,
                               int cursor,
                               int limit,
                               EditorCompletionResult &result) {
  const auto &sites = completed.projectionAliasSites;
  const auto range = completed.replacement;
  if (sites.empty() || completed.suppressed || !completed.diagnostics.empty() ||
      range.begin >= range.end || range.end > std::size_t(bytes.size()) ||
      sites.front().begin >= range.begin || range.end - sites.front().begin > 1024) {
    return;
  }
  const std::string_view sql(bytes.constData(), std::size_t(bytes.size()));
  const int begin =
      cursor - quesail::ui::editorLength(sql.substr(sites.front().begin, range.end - sites.front().begin));
  const int tableStart =
      cursor - quesail::ui::editorLength(sql.substr(range.begin, range.end - range.begin));
  if (begin < 0 || begin >= tableStart || cursor > int(text.size())) return;
  QVector<QPair<int, int>> positions;
  auto offset = sites.front().begin;
  int position = 0;
  for (const auto &site : sites) {
    if (site.begin < offset || site.begin >= site.end || site.end > range.begin) return;
    position += quesail::ui::editorLength(sql.substr(offset, site.begin - offset));
    const int length = quesail::ui::editorLength(sql.substr(site.begin, site.end - site.begin));
    if (!length || position + length > tableStart - begin) return;
    positions.push_back(qMakePair(position, length));
    offset = site.end;
    position += length;
  }
  const auto placeholder = text.mid(begin, positions.first().second);

  int offered = 0;
  for (int i = 0; i < int(result.items.size()) && i + 1 < limit && offered < 3; ++i) {
    const auto &table = result.items.at(i);
    if (table.kind != QLatin1String("table") || table.begin != tableStart || table.end != cursor ||
        table.selection || table.cursor != int(table.insertText.size())) {
      continue;
    }
    auto alias = quesail::suggestFirstLetterTableAlias(table.label);
    if (alias.isEmpty() || alias.toUtf8().size() > 30) continue;
    if (quesail::identifierNeedsQuoting(alias.toUpper(), quesail::DatabaseKind::Oracle)) {
      alias = quesail::quoteIdentifier(alias, quesail::DatabaseKind::Oracle);
    }
    QString projection = text.mid(begin, tableStart - begin);
    for (auto it = positions.crbegin(); it != positions.crend(); ++it) {
      projection.replace(it->first, it->second, alias);
    }
    EditorCompletionItem choice;
    choice.label = table.label + QLatin1Char(' ') + alias;
    choice.detail = placeholder + QStringLiteral(".* → ") + alias + QStringLiteral(".*");
    choice.kind = QStringLiteral("snippet");
    choice.begin = begin;
    choice.end = cursor;
    choice.insertText = projection + table.insertText + QLatin1Char(' ') + alias;
    choice.cursor = int(choice.insertText.size());
    result.items.insert(++i, std::move(choice));
    if (int(result.items.size()) > limit) result.items.removeLast();
    ++offered;
  }
}

void appendFederatedCatalogItems(quesail::DatabaseKind kind,
                                 const QString &text,
                                 int cursor,
                                 const quesail::MetadataSnapshotPtr &metadata,
                                 const QVector<quesail::MetadataSnapshotPtr> &related,
                                 const sc::CompletionOptions &options,
                                 const QStringList &qualifiers,
                                 int begin,
                                 int end,
                                 EditorCompletionResult &result) {
  if (qualifiers.isEmpty()) return;
  const auto &catalog = qualifiers.front();
  const auto catalogDot = catalog + QLatin1Char('.');
  const bool schemas = qualifiers.size() == 1;
  const QString quote = quesail::isTrinoFamily(kind) ? QStringLiteral("\"") : QStringLiteral("`");
  const bool quoted = begin < end && text.at(begin) == quote.front();
  auto prefix = text.mid(begin, cursor - begin);
  if (quoted) {
    prefix.remove(0, 1);
    if (cursor == end && prefix.endsWith(quote)) prefix.chop(1);
    prefix.replace(quote + quote, quote);
  }
  QSet<QString> seen;
  for (int i = 0; i < int(result.items.size()); ++i) {
    seen.insert(result.items.at(i).label.toCaseFolded());
  }
  QVector<EditorCompletionItem> items;
  const auto add = [&](const QString &name, const quesail::MetadataObject *object = nullptr) {
    if (name.isEmpty() || !name.startsWith(prefix, Qt::CaseInsensitive)) return;
    const auto key = name.toCaseFolded();
    if (seen.contains(key)) return;
    seen.insert(key);
    EditorCompletionItem item;
    item.label = name;
    item.insertText = quesail::quoteIdentifier(
        name, kind, quoted ? quesail::IdentifierQuoting::Always : quesail::IdentifierQuoting::Minimal);
    item.kind = object ? object->kind : QStringLiteral("schema");
    item.detail = object ? qualifiers.join(QLatin1Char('.')) + QStringLiteral(" · ") + object->kind
                         : quesail::trText(QStringLiteral("%1 数据库")).arg(catalog);
    if (object) item.comment = object->comments.trimmed();
    item.begin = begin;
    item.end = end;
    item.cursor = int(item.insertText.size());
    items.push_back(std::move(item));
  };
  const auto schemaInCatalog = [&](const QString &db, const QString &schemaName) {
    if (db.compare(catalog, Qt::CaseInsensitive) == 0) return schemaName;
    return db.startsWith(catalogDot, Qt::CaseInsensitive) ? db.mid(int(catalogDot.size())) : QString{};
  };
  const auto done = [&] {
    return int(items.size()) >= int(options.maxItems) || options.language.shouldStop();
  };
  const auto visit = [&](const quesail::MetadataSnapshotPtr &snap) {
    if (!snap || snap->invalidated || snap->driver != kind || done()) return;
    if (schemas) add(schemaInCatalog(snap->database, snap->schema));
    for (const auto &obj : snap->objects) {
      if (done()) break;
      if (obj.kind == QLatin1String("database")) continue;
      const bool local =
          obj.database.isEmpty() || obj.database.compare(snap->database, Qt::CaseInsensitive) == 0;
      const auto ns = schemaInCatalog(local ? snap->database : obj.database,
                                      local && obj.schema.isEmpty() ? snap->schema : obj.schema);
      if (ns.isEmpty()) continue;
      if (schemas) {
        add(ns);
      } else if (ns.compare(qualifiers.back(), Qt::CaseInsensitive) == 0 &&
                 (obj.kind == QLatin1String("table") || obj.kind == QLatin1String("view") ||
                  obj.kind == QLatin1String("materializedView"))) {
        add(obj.name, &obj);
      }
    }
  };
  visit(metadata);
  for (int i = 0; i < int(related.size()); ++i) {
    if (done()) break;
    visit(related.at(i));
  }
  if (!items.isEmpty()) {
    for (int i = 0; i < int(result.items.size()); ++i) {
      if (int(items.size()) >= int(options.maxItems)) break;
      items.push_back(std::move(result.items[i]));
    }
    result.items = std::move(items);
  }
}

QStringList dialectKeywordAdditions(quesail::DatabaseKind kind) {
  using K = quesail::DatabaseKind;
  QStringList additions;
  switch (kind) {
  case K::DuckDb:
    additions = QStringList{QStringLiteral("QUALIFY"), QStringLiteral("read_parquet"),
                            QStringLiteral("read_csv"), QStringLiteral("arg_max"),
                            QStringLiteral("list"), QStringLiteral("count_if")};
    break;
  case K::ClickHouse:
    additions = QStringList{QStringLiteral("PREWHERE"), QStringLiteral("QUALIFY"),
                            QStringLiteral("arrayJoin"), QStringLiteral("uniqExact"),
                            QStringLiteral("toStartOfDay"), QStringLiteral("countIf")};
    break;
  case K::Doris:
  case K::StarRocks:
    additions = QStringList{QStringLiteral("BITMAP_UNION"), QStringLiteral("DATE_TRUNC"),
                            QStringLiteral("APPROX_COUNT_DISTINCT")};
    break;
  case K::OpenGauss:
    additions = QStringList{QStringLiteral("LISTAGG"), QStringLiteral("GROUPING"),
                            QStringLiteral("NVL")};
    break;
  case K::CockroachDb:
    additions = QStringList{QStringLiteral("crdb_internal")};
    break;
  case K::YugabyteDb:
    additions = QStringList{QStringLiteral("yb_servers"), QStringLiteral("yb_table_properties")};
    break;
  default:
    break;
  }
  return additions;
}

void mergeKeywordAdditions(quesail::DatabaseKind kind,
                           const QString &text,
                           int begin,
                           int end,
                           int cursor,
                           int maxItems,
                           EditorCompletionResult &result) {
  const auto prefix = text.mid(begin, cursor - begin);
  if (prefix.isEmpty()) return;
  const QStringList additions = dialectKeywordAdditions(kind);
  for (int i = 0; i < int(additions.size()); ++i) {
    if (int(result.items.size()) >= maxItems) break;
    const QString &word = additions.at(i);
    if (!word.startsWith(prefix, Qt::CaseInsensitive)) continue;
    const bool exists = std::any_of(result.items.cbegin(), result.items.cend(),
                                    [&](const EditorCompletionItem &option) {
                                      return option.label.compare(word, Qt::CaseInsensitive) == 0;
                                    });
    if (exists) continue;
    EditorCompletionItem item;
    item.label = word;
    item.insertText = word;
    if (end == cursor && cursor < int(text.size()) &&
        (text.at(cursor).isLetterOrNumber() || text.at(cursor) == QLatin1Char('_'))) {
      item.insertText += QLatin1Char(' ');
    }
    item.detail = quesail::databaseKindName(kind);
    item.begin = begin;
    item.end = end;
    item.cursor = int(word.size());
    item.kind = QStringLiteral("keyword");
    result.items.push_back(std::move(item));
  }
}

void applyStatementAbbreviation(quesail::DatabaseKind kind,
                                const quesail::sql::compiler::ServerVersionOptions &versions,
                                const QString &text,
                                int cursor,
                                int begin,
                                const QHash<QString, QString> &abbreviations,
                                int maxItems,
                                EditorCompletionResult &result) {
  if (abbreviations.isEmpty() || int(result.items.size()) >= maxItems) return;
  const QString name = text.mid(begin, cursor - begin);
  const auto found = abbreviations.constFind(name.toLower());
  if (found == abbreviations.cend()) return;
  EditorCompletionItem item;
  item.label = name;
  item.insertText = found.value();
  item.kind = QStringLiteral("snippet");
  item.detail = quesail::trText(QStringLiteral("插入展开内容"));
  item.expandSnippet = true;
  item.begin = begin;
  item.end = cursor;
  if (cursor < int(text.size()) && text.at(cursor) == QLatin1Char(';')) {
    int end = int(item.insertText.size());
    while (end && item.insertText.at(end - 1).isSpace()) --end;
    const auto expanded = quesail::expandSnippetPlaceholders(item.insertText.left(end));
    const auto &sql = expanded.text;
    if (sql.endsWith(QLatin1Char(';')) &&
        std::none_of(expanded.tabStops.cbegin(), expanded.tabStops.cend(),
                     [&](const auto &stop) {
                       return stop.length > 0 && stop.start + stop.length == int(sql.size());
                     })) {
      const auto body = sql.toStdString();
      const auto parsed = quesail::sql::lex(body, quesail::scriptDialect(kind, versions));
      if (parsed.diagnostics.empty() && !parsed.tokens.empty() &&
          parsed.tokens.back().kind == quesail::sql::TokenKind::Symbol &&
          parsed.tokens.back().begin + 1 == body.size()) {
        if (item.insertText.at(end - 1) == QLatin1Char(';')) {
          item.insertText.truncate(end - 1);
        } else {
          item.insertText.truncate(end);
          item.end = cursor + 1;
        }
      }
    }
  }
  if (!item.insertText.isEmpty()) {
    int position = int(result.items.size());
    while (position && result.items.at(position - 1).kind == QLatin1String("snippet")) --position;
    result.items.insert(position, std::move(item));
  }
}

bool isInsideCteColumnList(const QString &sql, int cursorOffset) {
  const int pos = qBound(0, cursorOffset, int(sql.size()));
  const QString prefix = sql.left(pos);
  bool inSingle = false, inDouble = false, inLineComment = false, inBlockComment = false;
  QVector<int> parenStack;
  for (int i = 0; i < int(prefix.size()); ++i) {
    const QChar ch = prefix.at(i);
    const QChar next = (i + 1 < int(prefix.size())) ? prefix.at(i + 1) : QChar();
    if (inLineComment) {
      if (ch == QLatin1Char('\n')) inLineComment = false;
      continue;
    }
    if (inBlockComment) {
      if (ch == QLatin1Char('*') && next == QLatin1Char('/')) {
        inBlockComment = false;
        ++i;
      }
      continue;
    }
    if (inSingle) {
      if (ch == QLatin1Char('\'')) {
        if (next == QLatin1Char('\'')) ++i;
        else inSingle = false;
      }
      continue;
    }
    if (inDouble) {
      if (ch == QLatin1Char('"')) {
        if (next == QLatin1Char('"')) ++i;
        else inDouble = false;
      }
      continue;
    }
    if (ch == QLatin1Char('-') && next == QLatin1Char('-')) {
      inLineComment = true;
      ++i;
      continue;
    }
    if (ch == QLatin1Char('/') && next == QLatin1Char('*')) {
      inBlockComment = true;
      ++i;
      continue;
    }
    if (ch == QLatin1Char('\'')) {
      inSingle = true;
      continue;
    }
    if (ch == QLatin1Char('"')) {
      inDouble = true;
      continue;
    }
    if (ch == QLatin1Char('(')) {
      parenStack.push_back(i);
    } else if (ch == QLatin1Char(')') && !parenStack.isEmpty()) {
      parenStack.pop_back();
    }
  }
  if (parenStack.isEmpty()) return false;
  const int openParen = parenStack.last();
  const QString insideParen = prefix.mid(openParen + 1);
  static const QRegularExpression cteBodyHeader(
      QStringLiteral(R"(\b(?:WITH(?:\s+RECURSIVE)?|,)\s*(?:"[^"]+"|`[^`]+`|\[[^\]]+\]|[A-Za-z_][\p{L}\p{N}_$]*)\s*$)"),
      QRegularExpression::CaseInsensitiveOption);
  if (!cteBodyHeader.match(prefix.left(openParen)).hasMatch()) return false;
  static const QRegularExpression queryLead(QStringLiteral(R"(^\s*(?:SELECT|VALUES|WITH)\b)"),
                                            QRegularExpression::CaseInsensitiveOption);
  return !queryLead.match(insideParen).hasMatch();
}

QString normalizeCteColumnInsertText(const QString &sql,
                                     int cursorOffset,
                                     const QString &insertText,
                                     const QString &itemKind) {
  if (itemKind != QLatin1String("column") || !isInsideCteColumnList(sql, cursorOffset)) {
    return insertText;
  }
  const int dot = int(insertText.lastIndexOf(QLatin1Char('.')));
  if (dot <= 0 || dot + 1 >= int(insertText.size())) return insertText;
  return insertText.mid(dot + 1);
}

std::optional<sc::CompletionResult> tryCompleteViaLspSession(
    const std::string &uri,
    std::size_t byteOffset,
    const sc::CompletionOptions &options) {
  if (uri.empty()) return std::nullopt;
  if (options.language.shouldStop && options.language.shouldStop()) {
    return std::nullopt;
  }
  auto &session = quesail::desktop::EditorLspSession::shared();
  if (!session.hasDocument(uri)) return std::nullopt;
  sc::CompletionResult result = session.completeAt(uri, byteOffset, options);
  if (options.language.shouldStop && options.language.shouldStop()) {
    return std::nullopt;
  }
  if (result.items.empty() && !result.suppressed && !result.parsedScope) {
    return std::nullopt;
  }
  return result;
}

void fillRedisCompletions(const QString &text,
                          int cursor,
                          int recentInputLength,
                          const QVector<QByteArray> &redisKeys,
                          EditorCompletionResult &result) {
  const int begin = int(text.left(cursor).lastIndexOf(QLatin1Char('\n'))) + 1;
  const QString prefix = text.mid(begin, cursor - begin);
  const QString word = prefix.trimmed();
  if ((!word.isEmpty() || result.explicitRequest) && !word.startsWith(QLatin1Char('#')) &&
      !word.contains(QLatin1Char(' ')) && !word.contains(QLatin1Char('\t')) &&
      !prefix.endsWith(QLatin1Char(' '))) {
    int end = cursor;
    while (end < int(text.size()) && !text.at(end).isSpace()) ++end;
    if (!word.isEmpty() && recentInputLength >= int(word.size()) && end > cursor) {
      const QString guard = text.mid(cursor - int(word.size()), end - (cursor - int(word.size())));
      if (std::none_of(quesail::redisCommandNames().cbegin(), quesail::redisCommandNames().cend(),
                       [&](const QString &n) { return n.startsWith(guard, Qt::CaseInsensitive); })) {
        end = cursor;
      }
    }
    for (const auto &name : quesail::redisCommandNames()) {
      if (!name.startsWith(word, Qt::CaseInsensitive)) continue;
      EditorCompletionItem item;
      item.label = name;
      item.insertText = name + QLatin1Char(' ');
      item.begin = word.isEmpty() ? cursor : cursor - int(word.size());
      item.end = end;
      item.cursor = int(item.insertText.size());
      item.kind = QStringLiteral("keyword");
      result.items.push_back(std::move(item));
    }
  }
  static const QHash<QString, QString> signatures{
      {QStringLiteral("GET"), QStringLiteral("GET key")},
      {QStringLiteral("SET"), QStringLiteral("SET key value [EX seconds | PX milliseconds | KEEPTTL] [NX | XX]")},
      {QStringLiteral("HGET"), QStringLiteral("HGET key field")},
      {QStringLiteral("HSET"), QStringLiteral("HSET key field value [field value …]")},
      {QStringLiteral("HSCAN"), QStringLiteral("HSCAN key cursor [MATCH pattern] [COUNT count]")},
      {QStringLiteral("SCAN"), QStringLiteral("SCAN cursor [MATCH pattern] [COUNT count] [TYPE type]")},
      {QStringLiteral("LRANGE"), QStringLiteral("LRANGE key start stop")},
      {QStringLiteral("LLEN"), QStringLiteral("LLEN key")},
      {QStringLiteral("SMEMBERS"), QStringLiteral("SMEMBERS key")},
      {QStringLiteral("SSCAN"), QStringLiteral("SSCAN key cursor [MATCH pattern] [COUNT count]")},
      {QStringLiteral("ZRANGE"), QStringLiteral("ZRANGE key start stop [BYSCORE | BYLEX] [REV] [WITHSCORES]")},
      {QStringLiteral("ZADD"), QStringLiteral("ZADD key score member [score member …]")},
      {QStringLiteral("XRANGE"), QStringLiteral("XRANGE key start end [COUNT count]")},
      {QStringLiteral("TYPE"), QStringLiteral("TYPE key")},
      {QStringLiteral("TTL"), QStringLiteral("TTL key")},
      {QStringLiteral("PTTL"), QStringLiteral("PTTL key")},
      {QStringLiteral("SELECT"), QStringLiteral("SELECT index")},
      {QStringLiteral("PUBLISH"), QStringLiteral("PUBLISH channel message")},
      {QStringLiteral("SLOWLOG"), QStringLiteral("SLOWLOG GET [count]")},
      {QStringLiteral("INFO"), QStringLiteral("INFO [section ...]")},
      {QStringLiteral("DEL"), QStringLiteral("DEL key [key …]")},
      {QStringLiteral("UNLINK"), QStringLiteral("UNLINK key [key …]")},
      {QStringLiteral("EXPIRE"), QStringLiteral("EXPIRE key seconds")}};
  static const QRegularExpression commandAndArguments(QStringLiteral(R"(^\s*([A-Za-z]+)\s+(.*)$)"));
  const auto match = commandAndArguments.match(prefix);
  if (match.hasMatch()) {
    const auto signature = signatures.value(match.captured(1).toUpper());
    result.status = signature;
    const auto argument = match.captured(2);
    if (signature.contains(QStringLiteral(" key")) && !argument.contains(QLatin1Char('"')) &&
        !argument.contains(QLatin1Char('\'')) && !argument.contains(QLatin1Char('\\')) &&
        std::none_of(argument.cbegin(), argument.cend(),
                     [](QChar character) { return character.isSpace(); })) {
      int end = cursor;
      while (end < int(text.size()) && !text.at(end).isSpace()) ++end;
      const QByteArray argUtf8 = argument.toUtf8();
      for (int i = 0; i < int(redisKeys.size()); ++i) {
        const auto &key = redisKeys.at(i);
        if (!key.startsWith(argUtf8) || int(result.items.size()) >= 50) continue;
        const auto quoted = quesail::quoteRedisArgument(key);
        EditorCompletionItem item;
        item.label = quoted;
        item.insertText = quoted + QLatin1Char(' ');
        item.begin = cursor - int(argument.size());
        item.end = end;
        item.cursor = int(item.insertText.size());
        item.kind = QStringLiteral("variable");
        result.items.push_back(std::move(item));
      }
    }
  }
  if (result.status.isEmpty()) {
    result.status = quesail::trText(QStringLiteral("Redis 命令补全"));
  }
}

} // namespace quesail::editor_bridge
