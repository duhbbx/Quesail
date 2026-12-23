#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_parameters.hpp"
#include "quesail/catalog.hpp"
#include "quesail/sql_editor_helpers.hpp"
#include "quesail/redis_commands.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/search_index.hpp"
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include "editor_completion.hpp"
#include "editor_offsets.hpp"
#include "quesail/sql/compiler/signature_help.hpp"
#include <QRunnable>
#include <QSemaphore>
#include "quesail/sql/compiler/worker_stack.hpp"
#include <QThreadPool>
#include <chrono>
#include <algorithm>
#include <unordered_map>
namespace {
namespace sc = quesail::sql::compiler;
QSemaphore completionSlots(4);
QThreadPool &pool() {
  static QThreadPool p;
  static bool init = [] {
    p.setMaxThreadCount(2);
    p.setStackSize(quesail::sql::compiler::workerStackBytes);
    p.setExpiryTimeout(10000);
    return true;
  }();
  Q_UNUSED(init);
  return p;
}
// Offer a second, explicit choice next to the best matching Oracle tables.
// Copy the original projection (including whitespace and quoted identifiers),
// never text normalized for parameter analysis. The ordinary completion edit
// block applies the linked changes together and guards the document revision.
void addProjectionAliasChoices(const sc::CompletionResult &completed, const QByteArray &bytes,
                               const QString &text, int cursor, int limit, EditorCompletionResult &result) {
  const auto &sites = completed.projectionAliasSites;
  const auto range = completed.replacement;
  if (sites.empty() || completed.suppressed || !completed.diagnostics.empty() ||
      range.begin >= range.end || range.end > std::size_t(bytes.size()) ||
      sites.front().begin >= range.begin || range.end - sites.front().begin > 1024) return;
  const std::string_view sql(bytes.constData(), std::size_t(bytes.size()));
  const int begin = cursor - quesail::ui::editorLength(sql.substr(sites.front().begin, range.end - sites.front().begin));
  const int tableStart = cursor - quesail::ui::editorLength(sql.substr(range.begin, range.end - range.begin));
  if (begin < 0 || begin >= tableStart || cursor > text.size()) return;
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
  for (int i = 0; i < result.items.size() && i + 1 < limit && offered < 3; ++i) {
    const auto &table = result.items.at(i);
    if (table.kind != QLatin1String("table") || table.begin != tableStart || table.end != cursor ||
        table.selection || table.cursor != table.insertText.size()) continue;
    auto alias = quesail::suggestFirstLetterTableAlias(table.label);
    if (alias.isEmpty() || alias.toUtf8().size() > 30) continue;
    if (quesail::identifierNeedsQuoting(alias.toUpper(), quesail::DatabaseKind::Oracle))
      alias = quesail::quoteIdentifier(alias, quesail::DatabaseKind::Oracle);
    QString projection = text.mid(begin, tableStart - begin);
    for (auto it = positions.crbegin(); it != positions.crend(); ++it)
      projection.replace(it->first, it->second, alias);
    EditorCompletionItem choice;
    choice.label = table.label + ' ' + alias;
    choice.detail = placeholder + QStringLiteral(".* → ") + alias + QStringLiteral(".*");
    choice.kind = QStringLiteral("snippet");
    choice.begin = begin;
    choice.end = cursor;
    choice.insertText = projection + table.insertText + ' ' + alias;
    choice.cursor = int(choice.insertText.size());
    result.items.insert(++i, std::move(choice));
    if (result.items.size() > limit) result.items.removeLast();
    ++offered;
  }
}

class CompletionTask final : public QObject, public QRunnable {
  Q_OBJECT
public:
  QString text, database, schema;
  QVector<QByteArray> redisKeys;
  SearchCompletionContext searchContext;
  QHash<QString, QString> abbreviations;
  int cursor = 0, recentInputLength = 0;
  quesail::DatabaseKind kind;
  bool calciteExtensions = false;
  bool qualifyColumnsWithAlias = false;
  bool suggestSequenceNames = true;
  sc::KeywordCase keywordCase = sc::KeywordCase::Upper;
  quesail::sql::compiler::ServerVersionOptions versions;
  quesail::MetadataSnapshotPtr metadata;
  QVector<quesail::MetadataSnapshotPtr> related;
  SqlCompletionController::Activation activation = SqlCompletionController::Activation::Automatic;
  std::shared_ptr<std::atomic_bool> cancel;
  SqlDocumentSnapshotPtr docSnapshot;
  std::shared_ptr<const quesail::sql::cst::GreenNode> cachedCst;
  std::string cachedCstSource;
  void run() override;
  void runGuardedInner();
  void appendCatalogItems(EditorCompletionResult &, const sc::CompletionOptions &, const QStringList &, int begin, int end) const;
signals:
  void completed(const EditorCompletionResult &);
};

// A federated snapshot can encode the namespace as either (catalog, schema)
// or ("catalog.schema", schema). A schema match alone never identifies a catalog.
void CompletionTask::appendCatalogItems(EditorCompletionResult &result, const sc::CompletionOptions &options,
                                        const QStringList &qualifiers, int begin, int end) const {
  const auto &catalog = qualifiers.front();
  const auto catalogDot = catalog + '.';
  const bool schemas = qualifiers.size() == 1;
  const QString quote = quesail::isTrinoFamily(kind) ? "\"" : "`";
  const bool quoted = begin < end && text.at(begin) == quote.front();
  auto prefix = text.mid(begin, cursor - begin);
  if (quoted) {
    prefix.remove(0, 1);
    if (cursor == end && prefix.endsWith(quote)) prefix.chop(1);
    prefix.replace(quote + quote, quote);
  }
  QSet<QString> seen;
  for (const auto &existing : result.items) seen.insert(existing.label.toCaseFolded());
  QVector<EditorCompletionItem> items;
  const auto add = [&](const QString &name, const quesail::MetadataObject *object = nullptr) {
    if (name.isEmpty() || !name.startsWith(prefix, Qt::CaseInsensitive)) return;
    const auto key = name.toCaseFolded();
    if (seen.contains(key)) return;
    seen.insert(key);
    EditorCompletionItem item;
    item.label = name;
    item.insertText = quesail::quoteIdentifier(name, kind, quoted ? quesail::IdentifierQuoting::Always
                                                                 : quesail::IdentifierQuoting::Minimal);
    item.kind = object ? object->kind : QStringLiteral("schema");
    item.detail = object ? qualifiers.join('.') + " · " + object->kind
                         : quesail::trText(QStringLiteral("%1 数据库")).arg(catalog);
    if (object) item.comment = object->comments.trimmed();
    item.begin = begin;
    item.end = end;
    item.cursor = item.insertText.size();
    items.push_back(std::move(item));
  };
  const auto schemaInCatalog = [&](const QString &db, const QString &schemaName) {
    if (db.compare(catalog, Qt::CaseInsensitive) == 0) return schemaName;
    return db.startsWith(catalogDot, Qt::CaseInsensitive) ? db.mid(catalogDot.size()) : QString{};
  };
  const auto done = [&] { return items.size() >= int(options.maxItems) || options.language.shouldStop(); };
  const auto visit = [&](const quesail::MetadataSnapshotPtr &snap) {
    if (!snap || snap->invalidated || snap->driver != kind || done()) return;
    if (schemas) add(schemaInCatalog(snap->database, snap->schema));
    for (const auto &obj : snap->objects) {
      if (done()) break;
      // SHOW CATALOGS entries have no schema. Never borrow the active
      // schema for those entries or a different database's objects.
      if (obj.kind == "database") continue;
      const bool local = obj.database.isEmpty() || obj.database.compare(snap->database, Qt::CaseInsensitive) == 0;
      const auto ns = schemaInCatalog(local ? snap->database : obj.database,
                                      local && obj.schema.isEmpty() ? snap->schema : obj.schema);
      if (ns.isEmpty()) continue;
      if (schemas) add(ns);
      else if (ns.compare(qualifiers.back(), Qt::CaseInsensitive) == 0 &&
               (obj.kind == "table" || obj.kind == "view" || obj.kind == "materializedView"))
        add(obj.name, &obj);
    }
  };
  visit(metadata);
  for (const auto &snap : related) {
    if (done()) break;
    visit(snap);
  }
  if (!items.isEmpty()) {
    for (auto &item : result.items) {
      if (items.size() >= int(options.maxItems)) break;
      items.push_back(std::move(item));
    }
    result.items = std::move(items);
  }
}

void CompletionTask::run() {
  const auto releaseGuard = qScopeGuard([&] { completionSlots.release(); });
  try {
    runGuardedInner();
  } catch (const std::exception &e) {
    EditorCompletionResult result;
    result.explicitRequest = activation == SqlCompletionController::Activation::Manual;
    result.status = QString::fromUtf8(e.what());
    emit completed(result);
  } catch (...) {
    EditorCompletionResult result;
    result.explicitRequest = activation == SqlCompletionController::Activation::Manual;
    result.status = quesail::trText(QStringLiteral("未知内部异常"));
    emit completed(result);
  }
}

void CompletionTask::runGuardedInner() {
  EditorCompletionResult result;
  result.explicitRequest = activation == SqlCompletionController::Activation::Manual;
  if (cancel->load()) {
    emit completed(result);
    return;
  }
  if (quesail::isMongoFamily(kind)) {
    const auto source = text.left(cursor);
    static const QRegularExpression key(QStringLiteral("([{,])\\s*(\"?)([a-zA-Z0-9_$]*)$"));
    static const QRegularExpression first(QStringLiteral("^\\s*\\{\\s*\"([a-zA-Z]+)\"\\s*:"));
    const auto match = key.match(source);
    if (match.hasMatch()) {
      int depth = 0;
      bool inString = false, escaped = false;
      for (int i = 0; i < match.capturedStart(1); ++i) {
        const auto c = source.at(i);
        if (inString) {
          if (escaped) escaped = false;
          else if (c == '\\') escaped = true;
          else if (c == '"') inString = false;
        } else if (c == '"') inString = true;
        else if (c == '{' || c == '[') ++depth;
        else if (c == '}' || c == ']') --depth;
      }
      const bool initial = depth == 0 && match.captured(1) == "{";
      if (!inString && (initial || (depth == 1 && match.captured(1) == ","))) {
        auto candidates = initial ? quesail::mongoCommandNames()
            : quesail::mongoCommandOptions(first.match(source).captured(1));
        const auto prefix = match.captured(3);
        auto end = cursor;
        while (end < text.size() && (text.at(end).isLetterOrNumber() || text.at(end) == '_')) ++end;
        const bool closingQuote = end < text.size() && text.at(end) == '"';
        for (const auto& name : candidates) {
          if (!name.startsWith(prefix, Qt::CaseInsensitive)) continue;
          EditorCompletionItem item;
          item.label = name;
          item.insertText = (match.captured(2).isEmpty() ? QString("\"") : QString{}) +
              name + (closingQuote ? QString{} : QString("\""));
          if (!closingQuote && !text.mid(end).trimmed().startsWith(':')) item.insertText += ": ";
          item.begin = match.capturedStart(3);
          item.end = end;
          item.cursor = item.insertText.size();
          item.kind = "keyword";
          result.items << item;
        }
      }
    }
    result.status = "MongoDB 命令与参数补全";
    emit completed(result);
    return;
  }
  if (quesail::isRedisFamily(kind)) {
    const auto begin = text.left(cursor).lastIndexOf('\n') + 1;
    const auto prefix = text.mid(begin, cursor - begin);
    const auto word = prefix.trimmed();
    if ((!word.isEmpty() || result.explicitRequest) && !word.startsWith('#') &&
        !word.contains(' ') && !word.contains('\t') && !prefix.endsWith(' ')) {
      auto end = cursor;
      while (end < text.size() && !text.at(end).isSpace()) ++end;
      if (!word.isEmpty() && recentInputLength >= word.size() && end > cursor &&
          std::none_of(quesail::redisCommandNames().cbegin(), quesail::redisCommandNames().cend(),
                       [&, g = text.mid(cursor - int(word.size()), end - (cursor - int(word.size())))](const auto &n) { return n.startsWith(g, Qt::CaseInsensitive); }))
        end = cursor;
      for (const auto& name : quesail::redisCommandNames()) {
        if (!name.startsWith(word, Qt::CaseInsensitive)) continue;
        EditorCompletionItem item;
        item.label = name;
        item.insertText = name + ' ';
        item.begin = word.isEmpty() ? cursor : cursor - int(word.size());
        item.end = end;
        item.cursor = int(item.insertText.size());
        item.kind = "keyword";
        result.items << item;
      }
    }
    static const QHash<QString, QString> signatures{
        {"GET", "GET key"}, {"SET", "SET key value [EX seconds | PX milliseconds | KEEPTTL] [NX | XX]"},
        {"HGET", "HGET key field"}, {"HSET", "HSET key field value [field value …]"},
        {"HSCAN", "HSCAN key cursor [MATCH pattern] [COUNT count]"},
        {"SCAN", "SCAN cursor [MATCH pattern] [COUNT count] [TYPE type]"},
        {"LRANGE", "LRANGE key start stop"}, {"LLEN", "LLEN key"}, {"SMEMBERS", "SMEMBERS key"},
        {"SSCAN", "SSCAN key cursor [MATCH pattern] [COUNT count]"},
        {"ZRANGE", "ZRANGE key start stop [BYSCORE | BYLEX] [REV] [WITHSCORES]"},
        {"ZADD", "ZADD key score member [score member …]"}, {"XRANGE", "XRANGE key start end [COUNT count]"},
        {"TYPE", "TYPE key"}, {"TTL", "TTL key"}, {"PTTL", "PTTL key"}, {"SELECT", "SELECT index"},
        {"PUBLISH", "PUBLISH channel message"}, {"SLOWLOG", "SLOWLOG GET [count]"}, {"INFO", "INFO [section ...]"},
        {"DEL", "DEL key [key …]"}, {"UNLINK", "UNLINK key [key …]"}, {"EXPIRE", "EXPIRE key seconds"}
    };
    static const QRegularExpression commandAndArguments(QStringLiteral(R"(^\s*([A-Za-z]+)\s+(.*)$)"));
    const auto match = commandAndArguments.match(prefix);
    if (match.hasMatch()) {
      const auto signature = signatures.value(match.captured(1).toUpper());
      result.status = signature;
      const auto argument = match.captured(2);
      if (signature.contains(" key") && !argument.contains(QLatin1Char('"')) &&
          !argument.contains(QLatin1Char(0x27)) && !argument.contains(QLatin1Char(0x5c)) &&
          std::none_of(argument.cbegin(), argument.cend(), [](QChar character) { return character.isSpace(); })) {
        auto end = cursor;
        while (end < text.size() && !text.at(end).isSpace()) ++end;
        for (const auto &key : redisKeys) {
          if (!key.startsWith(argument.toUtf8()) || result.items.size() >= 50) continue;
          const auto quoted = quesail::quoteRedisArgument(key);
          EditorCompletionItem item;
          item.label = quoted;
          item.insertText = quoted + ' ';
          item.begin = cursor - int(argument.size());
          item.end = end;
          item.cursor = int(item.insertText.size());
          item.kind = "variable";
          result.items << item;
        }
      }
    }
    if (result.status.isEmpty())
      result.status = "Redis 命令补全";
    emit completed(result);
    return;
  }
  if (quesail::supportsSearchIndexManagement(kind)) {
    struct SearchSpec {
      const char *name;
      const char *kind;
      const char *detail;
      bool objectValue = false;
      bool arrayValue = false;
    };

    const QString &source = text;
    const int pos = qBound(0, cursor, int(source.size()));

    struct JsonFrame {
      bool isArray = false;
      QString enclosingKey;
      QString activeKey;
      QString lastString;
      bool hasLastString = false;
      bool expectValue = false;
    };

    QVector<JsonFrame> stack;
    bool inString = false;
    bool escaped = false;
    int stringStart = -1;
    QString currentString;

    for (int i = 0; i < pos; ++i) {
      const QChar ch = source.at(i);
      if (inString) {
        if (escaped) {
          escaped = false;
          currentString.append(ch);
        } else if (ch == QLatin1Char('\\')) {
          escaped = true;
        } else if (ch == QLatin1Char('"')) {
          inString = false;
          if (!stack.isEmpty() && !stack.last().isArray && !stack.last().expectValue) {
            stack.last().lastString = currentString;
            stack.last().hasLastString = true;
          }
        } else {
          currentString.append(ch);
        }
        continue;
      }
      if (ch == QLatin1Char('"')) {
        inString = true;
        escaped = false;
        stringStart = i;
        currentString.clear();
        continue;
      }
      if (ch == QLatin1Char('{')) {
        QString enc;
        if (!stack.isEmpty()) {
          if (stack.last().isArray) enc = stack.last().enclosingKey;
          else if (stack.last().expectValue) enc = stack.last().activeKey;
        }
        stack.push_back(JsonFrame{false, enc, {}, {}, false, false});
        continue;
      }
      if (ch == QLatin1Char('[')) {
        QString enc;
        if (!stack.isEmpty()) {
          enc = stack.last().isArray ? stack.last().enclosingKey
                                     : (stack.last().expectValue ? stack.last().activeKey : QString{});
        }
        stack.push_back(JsonFrame{true, enc, {}, {}, false, false});
        continue;
      }
      if (ch == QLatin1Char('}') || ch == QLatin1Char(']')) {
        if (!stack.isEmpty()) stack.pop_back();
        if (!stack.isEmpty() && !stack.last().isArray) {
          stack.last().hasLastString = false;
        }
        continue;
      }
      if (ch == QLatin1Char(':') && !stack.isEmpty() && !stack.last().isArray) {
        if (stack.last().hasLastString) {
          stack.last().activeKey = stack.last().lastString;
        }
        stack.last().expectValue = true;
        continue;
      }
      if (ch == QLatin1Char(',') && !stack.isEmpty() && !stack.last().isArray) {
        stack.last().activeKey.clear();
        stack.last().lastString.clear();
        stack.last().hasLastString = false;
        stack.last().expectValue = false;
        continue;
      }
    }

    QStringList keyPath;
    for (int i = 0; i < stack.size(); ++i) {
      if (!stack.at(i).enclosingKey.isEmpty()) keyPath << stack.at(i).enclosingKey;
    }

    const bool insideObject = !stack.isEmpty() && !stack.last().isArray;
    const bool expectingKey = stack.isEmpty() || (insideObject && !stack.last().expectValue);
    const bool expectingValue = insideObject && stack.last().expectValue;
    const QString valueKey = expectingValue ? stack.last().activeKey : QString{};

    int tokenBegin = pos;
    int tokenEnd = pos;
    QString prefix;
    bool hasOpeningQuote = false;
    bool hasClosingQuote = false;

    if (inString) {
      hasOpeningQuote = true;
      tokenBegin = stringStart + 1;
      prefix = source.mid(tokenBegin, pos - tokenBegin);
      while (tokenEnd < source.size()) {
        const QChar c = source.at(tokenEnd);
        if (c == QLatin1Char('"')) {
          hasClosingQuote = true;
          break;
        }
        if (c == QLatin1Char('\n') || c == QLatin1Char('\r') || c == QLatin1Char(',') ||
            c == QLatin1Char('}') || c == QLatin1Char(']'))
          break;
        ++tokenEnd;
      }
    } else {
      while (tokenBegin > 0) {
        const QChar c = source.at(tokenBegin - 1);
        if (c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('-') ||
            c == QLatin1Char('.') || c == QLatin1Char('@') || c == QLatin1Char('$'))
          --tokenBegin;
        else
          break;
      }
      while (tokenEnd < source.size()) {
        const QChar c = source.at(tokenEnd);
        if (c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('-') ||
            c == QLatin1Char('.') || c == QLatin1Char('@') || c == QLatin1Char('$'))
          ++tokenEnd;
        else
          break;
      }
      prefix = source.mid(tokenBegin, pos - tokenBegin);
      if (tokenBegin > 0 && source.at(tokenBegin - 1) == QLatin1Char('"')) hasOpeningQuote = true;
      if (hasOpeningQuote && tokenEnd < source.size() && source.at(tokenEnd) == QLatin1Char('"')) hasClosingQuote = true;
    }

    const QString cleanPath = searchContext.restPath.trimmed().section('?', 0, 0).toLower();
    SearchCompletionScope scope = searchContext.scope;
    if (scope == SearchCompletionScope::Auto) {
      const auto rootObj = QJsonDocument::fromJson(source.toUtf8()).object();
      if (keyPath.contains(QLatin1String("body")) || rootObj.contains(QLatin1String("query")) ||
          rootObj.contains(QLatin1String("aggs")) || rootObj.contains(QLatin1String("aggregations")))
        scope = SearchCompletionScope::QueryDsl;
      else if (keyPath.contains(QLatin1String("mappings")))
        scope = SearchCompletionScope::Mapping;
      else if (keyPath.contains(QLatin1String("settings")))
        scope = SearchCompletionScope::Settings;
      else
        scope = SearchCompletionScope::CommandJson;
    } else if (scope == SearchCompletionScope::RestBody) {
      if (cleanPath.endsWith(QLatin1String("/_mapping")) || cleanPath.endsWith(QLatin1String("/_mappings")))
        scope = SearchCompletionScope::Mapping;
      else if (cleanPath.endsWith(QLatin1String("/_settings")))
        scope = SearchCompletionScope::Settings;
      else if (cleanPath.endsWith(QLatin1String("/_doc")) || cleanPath.contains(QLatin1String("/_doc/")) ||
               cleanPath.contains(QLatin1String("/_update/")))
        scope = SearchCompletionScope::Document;
      else
        scope = SearchCompletionScope::QueryDsl;
    }

    const auto matchesFilter = [&](const QString &cand) -> int {
      if (prefix.isEmpty()) return 0;
      if (cand.startsWith(prefix, Qt::CaseInsensitive)) return 1;
      int pi = 0;
      for (int ci = 0; ci < cand.size() && pi < prefix.size(); ++ci) {
        if (cand.at(ci).toCaseFolded() == prefix.at(pi).toCaseFolded()) ++pi;
      }
      return pi == prefix.size() ? 2 : -1;
    };

    const bool colonFollows = source.mid(tokenEnd + (hasClosingQuote ? 1 : 0)).trimmed().startsWith(':');
    struct RankedItem {
      int rank = 0;
      EditorCompletionItem item;
    };
    QVector<RankedItem> ranked;
    QSet<QString> seenLabels;

    const auto addKeyItem = [&](const QString &name, const QString &itemKind, const QString &detail,
                                bool objVal = false, bool arrVal = false) {
      if (name.isEmpty() || seenLabels.contains(name)) return;
      const int rank = matchesFilter(name);
      if (rank < 0) return;
      seenLabels.insert(name);
      EditorCompletionItem item;
      item.label = name;
      item.kind = itemKind;
      item.detail = detail;
      item.begin = tokenBegin;
      item.end = tokenEnd;
      QString insert;
      if (!hasOpeningQuote) insert += QLatin1Char('"');
      insert += name;
      if (!hasClosingQuote) insert += QLatin1Char('"');
      int cursorPos = insert.size();
      if (!hasClosingQuote && !colonFollows) {
        if (objVal) {
          insert += QStringLiteral(": {}");
          cursorPos = insert.size() - 1;
        } else if (arrVal) {
          insert += QStringLiteral(": []");
          cursorPos = insert.size() - 1;
        } else {
          insert += QStringLiteral(": ");
          cursorPos = insert.size();
        }
      }
      item.insertText = insert;
      item.cursor = cursorPos;
      ranked.push_back({rank, std::move(item)});
    };

    const auto addValItem = [&](const QString &val, const QString &itemKind, const QString &detail) {
      if (val.isEmpty() || seenLabels.contains(val)) return;
      const int rank = matchesFilter(val);
      if (rank < 0) return;
      seenLabels.insert(val);
      EditorCompletionItem item;
      item.label = val;
      item.kind = itemKind;
      item.detail = detail;
      item.begin = tokenBegin;
      item.end = tokenEnd;
      QString insert;
      if (!hasOpeningQuote) insert += QLatin1Char('"');
      insert += val;
      if (!hasClosingQuote) insert += QLatin1Char('"');
      item.insertText = insert;
      item.cursor = insert.size();
      ranked.push_back({rank, std::move(item)});
    };

    const auto addSpecs = [&](std::initializer_list<SearchSpec> specs) {
      for (const auto &s : specs)
        addKeyItem(QString::fromUtf8(s.name), QString::fromLatin1(s.kind), QString::fromUtf8(s.detail),
                   s.objectValue, s.arrayValue);
    };

    const QString parentKey = keyPath.isEmpty() ? QString{} : keyPath.last();
    const QString grandParentKey = keyPath.size() >= 2 ? keyPath.at(keyPath.size() - 2) : QString{};

    if (expectingValue) {
      if (valueKey == QLatin1String("operation")) {
        addSpecs({
            {"info", "keyword", "服务信息"}, {"indices", "keyword", "列出索引"},
            {"aliases", "keyword", "列出别名"}, {"mapping", "keyword", "查看字段映射"},
            {"search", "keyword", "搜索文档"}, {"clusterHealth", "keyword", "集群健康检查"},
            {"clusterStats", "keyword", "集群统计信息"}, {"nodes", "keyword", "查看节点列表"},
            {"shards", "keyword", "查看分片分布"}, {"indexSettings", "keyword", "查看索引设置"},
            {"indexStats", "keyword", "查看索引统计"}, {"indexTemplates", "keyword", "列出索引模板"},
            {"createIndex", "keyword", "新建索引"}, {"updateIndexSettings", "keyword", "更新索引设置"},
            {"updateIndexMapping", "keyword", "更新字段映射"}, {"deleteIndex", "keyword", "删除索引"},
            {"openIndex", "keyword", "打开索引"}, {"closeIndex", "keyword", "关闭索引"},
            {"refreshIndex", "keyword", "刷新索引"}, {"flushIndex", "keyword", "Flush 索引"},
            {"forcemergeIndex", "keyword", "Forcemerge 段合并"}, {"reindex", "keyword", "数据迁移 Reindex"},
            {"updateAliases", "keyword", "更新别名"}, {"putIndexTemplate", "keyword", "新建/更新索引模板"},
            {"deleteIndexTemplate", "keyword", "删除索引模板"}, {"getDocument", "keyword", "按 ID 读取文档"},
            {"indexDocument", "keyword", "写入/覆盖单条文档"}, {"updateDocument", "keyword", "局部更新文档"},
            {"deleteDocument", "keyword", "删除单条文档"}, {"bulk", "keyword", "Bulk 批量操作"},
            {"rest", "keyword", "自由 REST 请求"}
        });
      } else if (valueKey == QLatin1String("index") || valueKey == QLatin1String("indices")) {
        for (const auto &idx : searchContext.indices)
          addValItem(idx, QStringLiteral("index"), QStringLiteral("Elasticsearch 索引"));
      } else if (valueKey == QLatin1String("field") || valueKey == QLatin1String("sort")) {
        for (const auto &f : searchContext.fields)
          addValItem(f, QStringLiteral("column"), QStringLiteral("索引字段"));
        addValItem(QStringLiteral("_id"), QStringLiteral("column"), QStringLiteral("文档主键 _id"));
        addValItem(QStringLiteral("_score"), QStringLiteral("column"), QStringLiteral("相关性评分"));
      } else if (valueKey == QLatin1String("type")) {
        for (const char *t : {"text", "keyword", "long", "integer", "short", "byte", "double",
                              "float", "boolean", "date", "object", "nested", "ip",
                              "geo_point", "geo_shape", "dense_vector", "flattened", "alias", "binary"})
          addValItem(QString::fromLatin1(t), QStringLiteral("type"), QStringLiteral("Elasticsearch 字段类型"));
      } else if (valueKey == QLatin1String("analyzer") || valueKey == QLatin1String("search_analyzer")) {
        for (const char *a : {"standard", "simple", "whitespace", "keyword", "english", "cjk",
                              "ik_max_word", "ik_smart"})
          addValItem(QString::fromLatin1(a), QStringLiteral("function"), QStringLiteral("分词器"));
      } else if (valueKey == QLatin1String("method")) {
        for (const char *m : {"GET", "POST", "PUT", "DELETE", "HEAD"})
          addValItem(QString::fromLatin1(m), QStringLiteral("keyword"), QStringLiteral("HTTP 方法"));
      } else if (valueKey == QLatin1String("order")) {
        addValItem(QStringLiteral("desc"), QStringLiteral("keyword"), QStringLiteral("降序"));
        addValItem(QStringLiteral("asc"), QStringLiteral("keyword"), QStringLiteral("升序"));
      } else if (valueKey == QLatin1String("calendar_interval") || valueKey == QLatin1String("fixed_interval")) {
        for (const char *iv : {"1m", "5m", "1h", "1d", "1w", "1M", "1y"})
          addValItem(QString::fromLatin1(iv), QStringLiteral("keyword"), QStringLiteral("时间间隔"));
      }
    } else if (expectingKey) {
      if (scope == SearchCompletionScope::CommandJson && keyPath.isEmpty()) {
        addSpecs({
            {"operation", "keyword", "Elasticsearch 操作类型"},
            {"index", "keyword", "目标索引或别名"},
            {"id", "keyword", "文档 _id"},
            {"body", "keyword", "JSON 请求主体", true, false},
            {"uuid", "keyword", "索引 UUID 校验"},
            {"confirm", "keyword", "确认删除名称"},
            {"name", "keyword", "索引模板名称"},
            {"method", "keyword", "REST HTTP 方法"},
            {"path", "keyword", "REST 请求路径"},
            {"actions", "keyword", "Bulk 动作数组", false, true},
            {"ndjson", "keyword", "Bulk NDJSON 流"},
            {"maxSegments", "keyword", "Forcemerge 段数上限"}
        });
      } else if (cleanPath == QLatin1String("/_aliases") || keyPath.contains(QLatin1String("aliases"))) {
        if (parentKey == QLatin1String("actions") || keyPath.isEmpty()) {
          addSpecs({
              {"actions", "keyword", "别名变更动作数组", false, true},
              {"add", "keyword", "绑定别名到索引", true, false},
              {"remove", "keyword", "解绑索引别名", true, false},
              {"remove_index", "keyword", "原子移除索引", true, false}
          });
        } else {
          addSpecs({
              {"index", "keyword", "目标索引名"},
              {"indices", "keyword", "索引列表", false, true},
              {"alias", "keyword", "别名名称"},
              {"aliases", "keyword", "别名列表", false, true},
              {"is_write_index", "keyword", "设为写索引"},
              {"routing", "keyword", "路由键"},
              {"index_routing", "keyword", "写入路由"},
              {"search_routing", "keyword", "查询路由"},
              {"filter", "keyword", "别名过滤查询", true, false}
          });
        }
      } else if (cleanPath == QLatin1String("/_analyze")) {
        addSpecs({
            {"analyzer", "keyword", "指定分词器"},
            {"tokenizer", "keyword", "指定 Tokenizer"},
            {"filter", "keyword", "Token Filter 列表", false, true},
            {"char_filter", "keyword", "字符过滤器列表", false, true},
            {"text", "keyword", "待分词测试文本"},
            {"field", "keyword", "按索引字段分词"},
            {"explain", "keyword", "输出详细分词过程"}
        });
      } else if (cleanPath == QLatin1String("/_reindex") || keyPath.contains(QLatin1String("reindex"))) {
        if (parentKey == QLatin1String("source") || parentKey == QLatin1String("dest")) {
          addSpecs({
              {"index", "keyword", "索引名称"},
              {"query", "keyword", "过滤查询条件", true, false},
              {"_source", "keyword", "筛选同步字段"},
              {"size", "keyword", "每批迁移文档数"},
              {"op_type", "keyword", "写入模式 create/index"},
              {"routing", "keyword", "目标路由设置"}
          });
        } else {
          addSpecs({
              {"source", "keyword", "源索引配置", true, false},
              {"dest", "keyword", "目标索引配置", true, false},
              {"conflicts", "keyword", "冲突处理 proceed/abort"},
              {"max_docs", "keyword", "最大迁移文档数"},
              {"script", "keyword", "转换脚本", true, false}
          });
        }
      } else if (cleanPath.startsWith(QLatin1String("/_index_template")) || keyPath.contains(QLatin1String("template"))) {
        if (keyPath.contains(QLatin1String("mappings")) || parentKey == QLatin1String("properties")) {
          addSpecs({
              {"properties", "keyword", "字段属性定义", true, false},
              {"type", "keyword", "字段数据类型"},
              {"analyzer", "keyword", "索引分词器"},
              {"search_analyzer", "keyword", "查询分词器"},
              {"fields", "keyword", "多字段子类型", true, false},
              {"format", "keyword", "日期格式"},
              {"ignore_above", "keyword", "keyword 最大长度"}
          });
        } else {
          addSpecs({
              {"index_patterns", "keyword", "匹配索引模式", false, true},
              {"priority", "keyword", "模板优先级"},
              {"template", "keyword", "索引模板定义", true, false},
              {"settings", "keyword", "索引设置", true, false},
              {"mappings", "keyword", "字段映射", true, false},
              {"aliases", "keyword", "默认别名", true, false}
          });
        }
      } else if (scope == SearchCompletionScope::Mapping || keyPath.contains(QLatin1String("mappings"))) {
        if (parentKey == QLatin1String("mappings") || keyPath.isEmpty()) {
          addSpecs({
              {"properties", "keyword", "字段属性集合", true, false},
              {"dynamic", "keyword", "动态映射策略"},
              {"_source", "keyword", "源文档存储控制", true, false},
              {"settings", "keyword", "索引设置", true, false},
              {"mappings", "keyword", "字段映射", true, false}
          });
        } else {
          addSpecs({
              {"type", "keyword", "字段类型 text/keyword/date…"},
              {"analyzer", "keyword", "索引分词器"},
              {"search_analyzer", "keyword", "搜索分词器"},
              {"index", "keyword", "是否建立倒排索引"},
              {"store", "keyword", "是否单独存储"},
              {"doc_values", "keyword", "是否启用正排列存储"},
              {"fields", "keyword", "子字段映射 (如 .keyword)", true, false},
              {"properties", "keyword", "嵌套对象字段", true, false},
              {"format", "keyword", "日期格式化模板"},
              {"ignore_above", "keyword", "超出长度不建索引"},
              {"null_value", "keyword", "空值替换默认值"},
              {"dims", "keyword", "dense_vector 向量维度"},
              {"similarity", "keyword", "向量相似度 cosine/l2_norm"}
          });
        }
      } else if (scope == SearchCompletionScope::Settings || keyPath.contains(QLatin1String("settings"))) {
        addSpecs({
            {"index", "keyword", "索引核心设置对象", true, false},
            {"number_of_shards", "keyword", "主分片数"},
            {"number_of_replicas", "keyword", "副本分片数"},
            {"refresh_interval", "keyword", "近实时刷新间隔 (1s / -1)"},
            {"max_result_window", "keyword", "深分页最大窗口"},
            {"analysis", "keyword", "自定义分词器配置", true, false},
            {"routing", "keyword", "分片路由分配设置", true, false},
            {"blocks", "keyword", "读写锁定设置", true, false}
        });
      } else if (scope == SearchCompletionScope::Document) {
        if (cleanPath.contains(QLatin1String("/_update/")) && keyPath.isEmpty()) {
          addSpecs({
              {"doc", "keyword", "局部更新字段对象", true, false},
              {"doc_as_upsert", "keyword", "不存在时按 doc 插入"},
              {"upsert", "keyword", "新建时默认文档", true, false},
              {"script", "keyword", "Painless 更新脚本", true, false},
              {"detect_noop", "keyword", "忽略无变化写入"}
          });
        } else {
          for (const auto &f : searchContext.fields)
            addKeyItem(f, QStringLiteral("column"), QStringLiteral("文档字段"));
          if (cleanPath.contains(QLatin1String("/_update/"))) {
            addSpecs({{"doc", "keyword", "局部更新字段对象", true, false},
                      {"script", "keyword", "更新脚本", true, false}});
          }
        }
      } else if (parentKey == QLatin1String("bool")) {
        addSpecs({
            {"must", "keyword", "必须全部满足 (计算评分)", false, true},
            {"filter", "keyword", "必须满足 (缓存、不计分)", false, true},
            {"should", "keyword", "任一满足提高相关性", false, true},
            {"must_not", "keyword", "必须排除 (不计分)", false, true},
            {"minimum_should_match", "keyword", "最少匹配 should 条数"},
            {"boost", "keyword", "布尔权重倍数"}
        });
      } else if (parentKey == QLatin1String("query") || parentKey == QLatin1String("must") ||
                 parentKey == QLatin1String("filter") || parentKey == QLatin1String("should") ||
                 parentKey == QLatin1String("must_not") || parentKey == QLatin1String("post_filter")) {
        addSpecs({
            {"match_all", "keyword", "匹配全部文档", true, false},
            {"match", "keyword", "分词全文检索", true, false},
            {"match_phrase", "keyword", "精确短语匹配", true, false},
            {"match_phrase_prefix", "keyword", "短语前缀匹配", true, false},
            {"multi_match", "keyword", "多字段全文检索", true, false},
            {"term", "keyword", "精确值匹配", true, false},
            {"terms", "keyword", "多值枚举匹配", true, false},
            {"range", "keyword", "数值/日期范围过滤", true, false},
            {"bool", "keyword", "布尔组合查询", true, false},
            {"exists", "keyword", "字段非空过滤", true, false},
            {"prefix", "keyword", "词条前缀匹配", true, false},
            {"wildcard", "keyword", "通配符匹配 * / ?", true, false},
            {"regexp", "keyword", "正则表达式匹配", true, false},
            {"fuzzy", "keyword", "模糊纠错匹配", true, false},
            {"ids", "keyword", "按文档 _id 列表过滤", true, false},
            {"nested", "keyword", "嵌套对象查询", true, false},
            {"query_string", "keyword", "Lucene 语法查询", true, false},
            {"simple_query_string", "keyword", "容错查询字符串", true, false},
            {"geo_distance", "keyword", "地理距离范围过滤", true, false}
        });
      } else if (parentKey == QLatin1String("match") || parentKey == QLatin1String("match_phrase") ||
                 parentKey == QLatin1String("term") || parentKey == QLatin1String("terms") ||
                 parentKey == QLatin1String("prefix") || parentKey == QLatin1String("wildcard") ||
                 parentKey == QLatin1String("range") || parentKey == QLatin1String("sort")) {
        for (const auto &f : searchContext.fields)
          addKeyItem(f, QStringLiteral("column"), QStringLiteral("索引字段"),
                     parentKey == QLatin1String("range"));
        addKeyItem(QStringLiteral("_id"), QStringLiteral("column"), QStringLiteral("文档主键 _id"),
                   parentKey == QLatin1String("range"));
        if (parentKey == QLatin1String("sort"))
          addKeyItem(QStringLiteral("_score"), QStringLiteral("column"), QStringLiteral("相关性评分"));
      } else if (grandParentKey == QLatin1String("range")) {
        addSpecs({
            {"gte", "keyword", "大于等于 (>=)"}, {"gt", "keyword", "严格大于 (>)"},
            {"lte", "keyword", "小于等于 (<=)"}, {"lt", "keyword", "严格小于 (<)"},
            {"format", "keyword", "日期格式 (如 yyyy-MM-dd)"},
            {"time_zone", "keyword", "时区 (如 +08:00)"},
            {"boost", "keyword", "权重加成"}
        });
      } else if (parentKey == QLatin1String("multi_match")) {
        addSpecs({
            {"query", "keyword", "搜索关键词"},
            {"fields", "keyword", "检索字段数组", false, true},
            {"type", "keyword", "best_fields / most_fields / phrase"},
            {"operator", "keyword", "and / or"},
            {"fuzziness", "keyword", "模糊编辑距离 AUTO"}
        });
      } else if (parentKey == QLatin1String("exists")) {
        addSpecs({{"field", "keyword", "非空判断字段名"}});
      } else if (parentKey == QLatin1String("ids")) {
        addSpecs({{"values", "keyword", "文档 _id 数组", false, true}});
      } else if (grandParentKey == QLatin1String("aggs") || grandParentKey == QLatin1String("aggregations")) {
        addSpecs({
            {"terms", "keyword", "词条分组桶聚合", true, false},
            {"date_histogram", "keyword", "按时间桶直方图", true, false},
            {"histogram", "keyword", "固定步长数值直方图", true, false},
            {"range", "keyword", "自定义分段桶聚合", true, false},
            {"avg", "keyword", "平均值指标", true, false},
            {"sum", "keyword", "求和指标", true, false},
            {"min", "keyword", "最小值指标", true, false},
            {"max", "keyword", "最大值指标", true, false},
            {"stats", "keyword", "综合数值统计", true, false},
            {"extended_stats", "keyword", "扩展统计含方差", true, false},
            {"cardinality", "keyword", "去重基数统计 (HyperLogLog)", true, false},
            {"percentiles", "keyword", "百分位分布统计", true, false},
            {"top_hits", "keyword", "每桶抽样明细文档", true, false},
            {"filter", "keyword", "单过滤子桶", true, false},
            {"filters", "keyword", "多条件过滤桶", true, false},
            {"value_count", "keyword", "非空值计数", true, false},
            {"nested", "keyword", "嵌套文档聚合", true, false},
            {"aggs", "keyword", "嵌套子聚合", true, false}
        });
      } else if (parentKey == QLatin1String("terms") || parentKey == QLatin1String("date_histogram") ||
                 parentKey == QLatin1String("histogram") || parentKey == QLatin1String("avg") ||
                 parentKey == QLatin1String("sum") || parentKey == QLatin1String("min") ||
                 parentKey == QLatin1String("max") || parentKey == QLatin1String("stats") ||
                 parentKey == QLatin1String("cardinality") || parentKey == QLatin1String("percentiles") ||
                 parentKey == QLatin1String("value_count")) {
        addSpecs({
            {"field", "keyword", "聚合目标字段"},
            {"size", "keyword", "返回桶数量上限"},
            {"order", "keyword", "桶排序规则", true, false},
            {"missing", "keyword", "缺失值填充默认"},
            {"calendar_interval", "keyword", "日历时间粒度 (1d / 1M)"},
            {"fixed_interval", "keyword", "固定时间间隔 (5m / 1h)"},
            {"interval", "keyword", "数值步长间隔"},
            {"format", "keyword", "桶键格式化"},
            {"time_zone", "keyword", "聚合时区"},
            {"min_doc_count", "keyword", "最小文档阈值"}
        });
      } else {
        // Default Query DSL root or nested search body
        addSpecs({
            {"query", "keyword", "主查询条件", true, false},
            {"aggs", "keyword", "聚合分析定义", true, false},
            {"aggregations", "keyword", "聚合分析定义", true, false},
            {"size", "keyword", "返回文档条数"},
            {"from", "keyword", "分页起始偏移"},
            {"sort", "keyword", "排序规则数组", false, true},
            {"_source", "keyword", "返回或过滤字段", false, true},
            {"fields", "keyword", "提取指定字段", false, true},
            {"highlight", "keyword", "关键词高亮配置", true, false},
            {"search_after", "keyword", "深度游标分页值", false, true},
            {"track_total_hits", "keyword", "精确统计总命中数"},
            {"post_filter", "keyword", "聚合后过滤条件", true, false},
            {"collapse", "keyword", "按字段去重折叠", true, false},
            {"min_score", "keyword", "最低相关性阈值"},
            {"timeout", "keyword", "搜索超时时间"},
            {"explain", "keyword", "返回评分计算明细"},
            {"profile", "keyword", "输出分片执行耗时"},
            {"runtime_mappings", "keyword", "查询期运行时字段", true, false}
        });
      }
    }

    std::sort(ranked.begin(), ranked.end(), [](const RankedItem &a, const RankedItem &b) {
      if (a.rank != b.rank) return a.rank < b.rank;
      return a.item.label < b.item.label;
    });
    for (int i = 0; i < ranked.size() && i < 80; ++i)
      result.items.push_back(std::move(ranked[i].item));
    result.status = "Elasticsearch JSON/DSL 补全";
    emit completed(result);
    return;
  }
  try {
    const auto known = quesail::compilerProfileFor(kind, versions);
    if (!known && kind == quesail::DatabaseKind::Kyuubi) {
      result.status = "Kyuubi 的 SQL 引擎未知";
      emit completed(result);
      return;
    }
    const auto profile = known.value_or(sc::DialectProfile{sc::Dialect::SQLite});
    const auto dialect = profile.dialect;
    sc::CompletionOptions options;
    options.language.calciteExtensions=calciteExtensions;
    options.language.extension=profile.extension;
    if (kind == quesail::DatabaseKind::SQLite) quesail::configureSqliteCompiler(options.language);
    options.language.setServerVersions(versions);
    options.language.limits.sourceBytes = 256 * 1024;
    options.language.limits.tokens = 20000;
    options.maxItems = 128;
    options.qualifyColumnsWithAlias = qualifyColumnsWithAlias;
    options.suggestSequenceNames = suggestSequenceNames || result.explicitRequest;
    options.keywordCase = keywordCase;
    options.automatic = activation == SqlCompletionController::Activation::Automatic;
    options.columnListOnly = activation == SqlCompletionController::Activation::ColumnList;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    options.language.shouldStop = [flag = cancel, deadline] {
      return flag->load() || std::chrono::steady_clock::now() > deadline;
    };
    const bool useDocSnap = docSnapshot &&
                            docSnapshot->kind() == kind &&
                            docSnapshot->versions() == versions &&
                            docSnapshot->text() == text;
    const auto bytes = useDocSnap ? docSnapshot->utf8() : text.toUtf8();
    if (bytes.size() > options.language.limits.sourceBytes) {
      emit completed(result);
      return;
    }
    const auto byteCursor = text.left(cursor).toUtf8().size();
    if (recentInputLength)
      options.recentInputBytes = text.mid(cursor - recentInputLength, recentInputLength).toUtf8().size();
    const bool hasMetadata = metadata || !related.isEmpty();
    quesail::MetadataCatalog catalog(metadata, related);
    sc::NameResolutionContext context{database.toStdString(),
                                      schema.toStdString(), dialect};
    if (context.schema.empty() && metadata && metadata->driver == kind && metadata->database == database && metadata->usable())
      context.schema = quesail::effectiveCompletionSchema(*metadata).toStdString();
    auto analysis = quesail::completionParameterSql(kind, bytes.toStdString(), std::size_t(byteCursor));
    if (!analysis) {
      result.status = "参数名称内不补全 SQL";
      emit completed(result);
      return;
    }
    if (cachedCst && cachedCstSource == *analysis) { options.cachedCst = cachedCst; options.cachedCstSource = cachedCstSource; }
    auto completed = sc::completeSql(dialect, std::move(*analysis), std::size_t(byteCursor), hasMetadata ? &catalog : nullptr, context, options);
    std::unordered_map<std::size_t,int> positions{{0,0}};
    const auto documentPosition=[&](std::size_t offset) {
      if (useDocSnap)
        return docSnapshot->utf16OffsetForByte(offset);
      auto [entry,inserted]=positions.try_emplace(offset);
      if (inserted)
        entry->second = quesail::ui::editorLength({bytes.constData(), offset});
      return entry->second;
    };
    const bool star = activation == SqlCompletionController::Activation::ProjectionStar;
    for (const auto &item : completed.items) {
      if (star && (item.kind != sc::CompletionKind::Snippet ||
                   item.replacement.end != std::size_t(byteCursor) ||
                   item.replacement.begin + 1 != item.replacement.end))
        continue;
      if (item.replacement.end > std::size_t(bytes.size()) ||
          item.replacement.begin > item.replacement.end ||
          item.cursor > item.insertText.size() ||
          item.selection > item.insertText.size() - item.cursor)
        continue;
      EditorCompletionItem out;
      out.label = QString::fromStdString(item.label);
      out.kind = QString::fromLatin1(sc::completionKindName(item.kind));
      // The compiler has already resolved CTE shadowing, ambiguous columns,
      // assignment targets and identifier quoting. Convert offsets only.
      out.insertText = QString::fromStdString(item.insertText);
      out.detail = QString::fromStdString(item.detail);
      out.comment = QString::fromStdString(item.comment).trimmed();
      out.begin = documentPosition(item.replacement.begin);
      out.end = documentPosition(item.replacement.end);
      out.cursor = QString::fromUtf8(item.insertText.data(), int(item.cursor)).size();
      out.selection = QString::fromUtf8(item.insertText.data() + item.cursor, int(item.selection)).size();
      result.items.push_back(std::move(out));
    }
    const auto range = completed.replacement;
    if (!star && kind == quesail::DatabaseKind::Oracle && range.end == std::size_t(byteCursor) &&
        !completed.projectionAliasSites.empty() && !options.language.shouldStop())
      addProjectionAliasChoices(completed, bytes, text, cursor, int(options.maxItems), result);
    if (!star && !completed.suppressed && activation != SqlCompletionController::Activation::ColumnList &&
        range.begin <= std::size_t(byteCursor) && std::size_t(byteCursor) <= range.end &&
        range.end <= std::size_t(bytes.size()) && !options.language.shouldStop()) {
      const int begin = documentPosition(range.begin), end = documentPosition(range.end);
      int previous = begin;
      while (previous && text.at(previous - 1).isSpace()) --previous;
      bool qualified = previous && text.at(previous - 1) == '.';
      const bool possibleComment = previous >= 2 && text.at(previous - 2) == '*' && text.at(previous - 1) == '/';
      if ((qualified || possibleComment) && hasMetadata &&
          (kind == quesail::DatabaseKind::StarRocks || kind == quesail::DatabaseKind::Doris ||
           quesail::isTrinoFamily(kind))) {
        const auto path = quesail::extractQualifiedCompletionPrefix(text, begin, quesail::scriptDialect(kind, versions));
        if (path) {
          qualified = true;
          if (path->afterTableKeyword && !path->qualifiers.isEmpty() && path->qualifiers.size() <= 2)
            appendCatalogItems(result, options, path->qualifiers, begin, end);
        }
      }
      using K = quesail::DatabaseKind;
      QStringList additions;
      switch (kind) {
      case K::DuckDb: additions = QStringList{"QUALIFY","read_parquet","read_csv","arg_max","list","count_if"}; break;
      case K::ClickHouse: additions = QStringList{"PREWHERE","QUALIFY","arrayJoin","uniqExact","toStartOfDay","countIf"}; break;
      case K::Doris: case K::StarRocks: additions = QStringList{"BITMAP_UNION","DATE_TRUNC","APPROX_COUNT_DISTINCT"}; break;
      case K::OpenGauss: additions = QStringList{"LISTAGG","GROUPING","NVL"}; break;
      case K::CockroachDb: additions = QStringList{"crdb_internal"}; break;
      case K::YugabyteDb: additions = QStringList{"yb_servers","yb_table_properties"}; break;
      default: break;
      }
      const auto prefix = text.mid(begin, cursor - begin);
      if (!qualified && !prefix.isEmpty()) for (const auto& word : additions) {
        if (result.items.size() >= int(options.maxItems)) break;
        if (!word.startsWith(prefix, Qt::CaseInsensitive)) continue;
        const bool exists = std::any_of(result.items.cbegin(),result.items.cend(),[&](const auto& option) {
            return option.label.compare(word,Qt::CaseInsensitive) == 0;
        });
        if (exists) continue;
        EditorCompletionItem item;
        item.label = item.insertText = word;
        if (end == cursor && cursor < text.size() && (text.at(cursor).isLetterOrNumber() || text.at(cursor) == '_')) item.insertText += ' ';
        item.detail = quesail::databaseKindName(kind); item.begin = begin; item.end = end; item.cursor = word.size(); item.kind = "keyword";
        result.items << item;
      }
    }
    // Only the compiler can authorize a whole-statement replacement. An exact
    // local name is a secondary choice, never a fuzzy competitor for keywords,
    // relations or columns. Leave the explicit {{snippet: ...}} path separate.
    if (!star && completed.statementAbbreviation && completed.diagnostics.empty() &&
        !completed.suppressed && !abbreviations.isEmpty() && !options.language.shouldStop() &&
        result.items.size() < int(options.maxItems) && range.end == std::size_t(byteCursor) &&
        range.begin < range.end && range.end - range.begin <= 32) {
      const int begin = documentPosition(range.begin);
      const QString name = text.mid(begin, cursor - begin);
      const auto found = abbreviations.constFind(name.toLower());
      if (found != abbreviations.cend()) {
        EditorCompletionItem item;
        item.label = name;
        item.insertText = found.value();
        item.kind = QStringLiteral("snippet");
        item.detail = QStringLiteral("插入展开内容");
        item.expandSnippet = true;
        item.begin = begin;
        item.end = cursor;
        // Lex the inserted SQL, not the placeholder syntax. A final stop
        // after the terminator (e.g. ;$0) must still land after one ';'.
        if (cursor < text.size() && text.at(cursor) == ';') {
          int end = int(item.insertText.size());
          while (end && item.insertText.at(end - 1).isSpace()) --end;
          const auto expanded = quesail::expandSnippetPlaceholders(item.insertText.left(end));
          const auto &sql = expanded.text;
          if (sql.endsWith(QLatin1Char(';')) &&
              std::none_of(expanded.tabStops.cbegin(), expanded.tabStops.cend(), [&](const auto &stop) {
                // Replacing a selected default must not remove the user's ';'.
                return stop.length > 0 && stop.start + stop.length == sql.size();
              })) {
            const auto body = sql.toStdString();
            const auto parsed = quesail::sql::lex(body, quesail::scriptDialect(kind, versions));
            if (parsed.diagnostics.empty() && !parsed.tokens.empty() &&
                parsed.tokens.back().kind == quesail::sql::TokenKind::Symbol &&
                parsed.tokens.back().begin + 1 == body.size()) {
              if (item.insertText.at(end - 1) == ';') {
                item.insertText.truncate(end - 1);
              } else {
                // Replace the existing separator together with the short
                // name, retaining the template's final cursor position.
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
    }
    if (!completed.diagnostics.empty())
      result.status =
          QString::fromStdString(completed.diagnostics.front().message);
    else if (completed.suppressed)
      result.status = "字符串或注释内不补全";
    else if (hasMetadata && !completed.metadataFresh)
      result.status = "目录候选来自本地缓存，尚未验证";
    else
      result.status =
          completed.parsedScope ? "语法与作用域补全" : "局部语法补全";
    result.canUseMetadataRefresh = !completed.suppressed && !completed.metadataFresh;
    if(metadata && !metadata->objectWarning.isEmpty())result.status+=" · "+metadata->objectWarning;
  } catch (const std::exception &e) {
    result.status = QString::fromUtf8(e.what());
  }
    emit completed(result);
  return;
}

class SignatureTask final : public QObject, public QRunnable {
  Q_OBJECT
public:
  QString text, database, schema;
  int cursor = 0;
  quesail::DatabaseKind kind = quesail::DatabaseKind::Unknown;
  bool calciteExtensions = false;
  quesail::sql::compiler::ServerVersionOptions versions;
  quesail::MetadataSnapshotPtr metadata;
  QVector<quesail::MetadataSnapshotPtr> related;

  void run() override {
    EditorSignatureHelp out;
    try {
      const auto bytes = text.toUtf8();
      const auto byteCursor = text.left(cursor).toUtf8().size();
      const auto known = quesail::compilerProfileFor(kind, versions);
      if (!known && kind == quesail::DatabaseKind::Kyuubi) {
        emit completed(out);
        return;
      }
      const auto profile = known.value_or(sc::DialectProfile{sc::Dialect::SQLite});
      const auto dialect = profile.dialect;
      sc::LanguageOptions lang;
      lang.calciteExtensions = calciteExtensions;
      lang.extension = profile.extension;
      if (kind == quesail::DatabaseKind::SQLite) quesail::configureSqliteCompiler(lang);
      lang.setServerVersions(versions);
      lang.limits.sourceBytes = 256 * 1024;
      lang.limits.tokens = 20000;
      sc::NameResolutionContext ctx{database.toStdString(), schema.toStdString(), dialect};
      if (ctx.schema.empty() && metadata && metadata->driver == kind && metadata->database == database && metadata->usable())
        ctx.schema = quesail::effectiveCompletionSchema(*metadata).toStdString();
      quesail::MetadataCatalog catalog(metadata, related);
      const bool hasMetadata = metadata || !related.isEmpty();
      const auto raw = sc::sqlSignatureHelp(dialect, bytes.toStdString(), std::size_t(byteCursor),
                                            hasMetadata ? &catalog : nullptr, ctx, lang);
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
      if (raw.callRange.end <= std::size_t(bytes.size()) &&
          raw.callRange.begin <= raw.callRange.end) {
        out.callBegin = quesail::ui::editorLength({bytes.constData(), raw.callRange.begin});
        out.callEnd = quesail::ui::editorLength({bytes.constData(), raw.callRange.end});
      }
    } catch (const std::exception &) {
      out = {};
    } catch (...) {
      out = {};
    }
    emit completed(out);
  }
signals:
  void completed(const EditorSignatureHelp &);
};
} // namespace
SqlCompletionController::SqlCompletionController(Read read, QObject *parent)
    : QObject(parent), read_(std::move(read)) {
  static const int registered = qRegisterMetaType<EditorCompletionResult>();
  static const int sigRegistered = qRegisterMetaType<EditorSignatureHelp>();
  Q_UNUSED(registered);
  Q_UNUSED(sigRegistered);
  timer_.setSingleShot(true);
  timer_.setInterval(autoTriggerDelayMs_);
  connect(&timer_, &QTimer::timeout, this, &SqlCompletionController::start);
  signatureTimer_.setSingleShot(true);
  signatureTimer_.setInterval(40);
  connect(&signatureTimer_, &QTimer::timeout, this, &SqlCompletionController::startSignatureHelp);
  metadataDelay_.setSingleShot(true);
  metadataDelay_.setInterval(140);
  connect(&metadataDelay_, &QTimer::timeout, this, [this] {
    if (activeRequest_ && metadataPending_ && canRefresh_) {
      waitingVisible_ = true;
      emit metadataWaitingChanged(true);
    }
  });
}
SqlCompletionController::~SqlCompletionController() {
  if (cancel_)
    cancel_->store(true);
}
void SqlCompletionController::setDocumentSnapshotProvider(
    std::function<SqlDocumentSnapshotPtr()> provider) {
  snapshotProvider_ = std::move(provider);
}
void SqlCompletionController::setContext(quesail::DatabaseKind kind,
                                         const QString &database,
                                         const QString &schema,
                                         bool calciteExtensions, quesail::sql::compiler::ServerVersionOptions versions) {
  const bool sameScope=kind_==kind && database_==database && schema_==schema &&
                       serverVersions_.iotdbTable == versions.iotdbTable &&
                       serverVersions_.queryEngine == versions.queryEngine;
  if (sameScope && calciteExtensions_ == calciteExtensions && serverVersions_ == versions)
    return;
  if (kind_ != kind || database_ != database) abbreviations_.clear();
  kind_ = kind;
  database_ = database;
  schema_ = schema;
  calciteExtensions_=calciteExtensions;
  serverVersions_ = versions;
  if (!sameScope) {
    metadataPending_ = false;
    metadata_.reset();
    related_.clear();
    redisKeys_.clear();
  }
  invalidate();
}
void SqlCompletionController::setMetadataSnapshot(
    quesail::MetadataSnapshotPtr metadata, QVector<quesail::MetadataSnapshotPtr> related) {
  const auto matchesDriver = [this](const quesail::MetadataSnapshot &entry) {
    return entry.driver == kind_ || quesail::isGenericJdbc(entry.driver);
  };
  if (metadata &&
      (!matchesDriver(*metadata) || metadata->database != database_))
    metadata.reset();
  related.erase(std::remove_if(related.begin(), related.end(), [&](const auto &c) {
    const bool sys = c && c->database == database_ && c->isSystemSchemaSnapshot() && (!metadata || c->schema.compare(metadata->schema, Qt::CaseInsensitive) != 0);
    return !c || !matchesDriver(*c) || (c->database == database_ && !sys) || c->invalidated || (metadata && (c->profileId != metadata->profileId || c->identity != metadata->identity));
  }), related.end());
  if (metadata_ == metadata && related_ == related)
    return;
  // Refresh the active request against the new snapshot without requiring
  // another keystroke. A request already invalidated by focus or an edit
  // is not reopened by a background cache update.
  const bool refresh = activeRequest_;
  const auto activation = activation_;
  metadata_ = std::move(metadata);
  related_ = std::move(related);
  invalidate();
  if (refresh)
    request(activation);
}
// Store only the span, never the SQL. Cursor movement alone is not
// evidence that the left half of an existing identifier was just typed.
void SqlCompletionController::noteEdit(int position, int removed, int added) {
  if (!(removed && position >= insertionStart_ && position + removed == insertionEnd_) && (removed || position != insertionEnd_))
    insertionStart_ = position;
  insertionEnd_ = position + added;
}
void SqlCompletionController::setMetadataPending(bool pending) {
  if (metadataPending_ == pending) return;
  metadataPending_ = pending;
  updateMetadataWait();
}

void SqlCompletionController::updateMetadataWait() {
  // A cold cache or an empty result alone does not mean a read is pending.
  if (activeRequest_ && metadataPending_ && canRefresh_) {
    if (!waitingVisible_ && !metadataDelay_.isActive()) metadataDelay_.start();
    return;
  }
  metadataDelay_.stop();
  if (waitingVisible_) {
    waitingVisible_ = false;
    emit metadataWaitingChanged(false);
  }
}

void SqlCompletionController::invalidate() {
  ++generation_;
  timer_.stop();
  requested_ = false;
  activeRequest_ = false;
  canRefresh_ = false;
  updateMetadataWait();
  if (cancel_)
    cancel_->store(true);
  invalidateSignatureHelp();
  emit cleared();
}

void SqlCompletionController::invalidateSignatureHelp() {
  ++signatureGeneration_;
  signatureTimer_.stop();
  signatureRequested_ = false;
}

void SqlCompletionController::requestSignatureHelp(bool immediate) {
  signatureRequested_ = true;
  if (!signatureRunning_)
    signatureTimer_.start(immediate ? 0 : 40);
}

void SqlCompletionController::startSignatureHelp() {
  if (!signatureRequested_ || signatureRunning_)
    return;
  if (quesail::isCommandDatabase(kind_) || quesail::supportsSearchIndexManagement(kind_) ||
      quesail::isMongoFamily(kind_)) {
    signatureRequested_ = false;
    emit signatureHelpReady(signatureGeneration_, {});
    return;
  }
  auto snapshot = read_();
  SqlDocumentSnapshotPtr docSnap;
  if (snapshotProvider_ && !snapshot.first.isEmpty()) {
    docSnap = snapshotProvider_();
    if (docSnap && docSnap->text() == snapshot.first)
      snapshot.first = docSnap->text();
    else
      docSnap.reset();
  }
  if (snapshot.first.size() > 256 * 1024 || snapshot.second > snapshot.first.size()) {
    signatureRequested_ = false;
    emit signatureHelpReady(signatureGeneration_, {});
    return;
  }

  auto *task = new SignatureTask;
  task->text = std::move(snapshot.first);
  task->cursor = snapshot.second;
  task->kind = kind_;
  task->calciteExtensions = calciteExtensions_;
  task->versions = quesail::compilerVersionsWithMetadata(serverVersions_, kind_, database_, metadata_);
  task->database = database_;
  task->schema = schema_;
  task->metadata = metadata_;
  task->related = related_;
  signatureRunning_ = true;
  signatureRequested_ = false;
  const auto stamp = ++signatureGeneration_;
  connect(
      task, &SignatureTask::completed, this,
      [this, stamp](const EditorSignatureHelp &help) {
        signatureRunning_ = false;
        if (stamp == signatureGeneration_ && !signatureRequested_)
          emit signatureHelpReady(quint64(stamp), help);
        if (signatureRequested_)
          signatureTimer_.start(0);
      },
      Qt::QueuedConnection);
  pool().start(task);
}
void SqlCompletionController::setKeywordCase(quesail::sql::compiler::KeywordCase value) {
  if (keywordCase_ == value) return;
  keywordCase_ = value;
  invalidate();
}
void SqlCompletionController::setQualifyColumnsWithAlias(bool enabled) {
  if (qualifyColumnsWithAlias_ == enabled) return;
  qualifyColumnsWithAlias_ = enabled;
  invalidate();
}
void SqlCompletionController::setSuggestSequenceNames(bool enabled) {
  if (suggestSequenceNames_ == enabled) return;
  suggestSequenceNames_ = enabled;
  invalidate();
}
void SqlCompletionController::setAutoTriggerDelayMs(int ms) {
  autoTriggerDelayMs_ = qBound(0, ms, 2000);
  timer_.setInterval(autoTriggerDelayMs_);
}

bool SqlCompletionController::isInsideCteColumnList(const QString &sql, int cursorOffset) {
  const int pos = qBound(0, cursorOffset, int(sql.size()));
  const QString prefix = sql.left(pos);
  // Find the nearest enclosing unmatched '(' strictly before the cursor.
  int depth = 0;
  int openParen = -1;
  bool inSingle = false, inDouble = false, inLineComment = false, inBlockComment = false;
  // Forward scan tracking stack of unmatched '(' offsets (ignoring comments/quotes).
  QVector<int> parenStack;
  for (int i = 0; i < prefix.size(); ++i) {
    const QChar ch = prefix.at(i);
    const QChar next = (i + 1 < prefix.size()) ? prefix.at(i + 1) : QChar();
    if (inLineComment) {
      if (ch == QLatin1Char('\n'))
        inLineComment = false;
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
        if (next == QLatin1Char('\''))
          ++i;
        else
          inSingle = false;
      }
      continue;
    }
    if (inDouble) {
      if (ch == QLatin1Char('"')) {
        if (next == QLatin1Char('"'))
          ++i;
        else
          inDouble = false;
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
      ++depth;
    } else if (ch == QLatin1Char(')') && !parenStack.isEmpty()) {
      parenStack.pop_back();
      --depth;
    }
  }
  Q_UNUSED(depth);
  if (parenStack.isEmpty())
    return false;
  openParen = parenStack.last();
  const QString insideParen = prefix.mid(openParen + 1);
  // Look immediately before '(' — in "WITH [RECURSIVE] cte_name (col1, col2"
  // there is an identifier preceded by WITH or ',' (not preceded by AS or SELECT).
  static const QRegularExpression cteBodyHeader(
      QStringLiteral(R"(\b(?:WITH(?:\s+RECURSIVE)?|,)\s*(?:"[^"]+"|`[^`]+`|\[[^\]]+\]|[A-Za-z_][\p{L}\p{N}_$]*)\s*$)"),
      QRegularExpression::CaseInsensitiveOption);
  if (!cteBodyHeader.match(prefix.left(openParen)).hasMatch())
    return false;
  // Inside CTE body `(SELECT ...)` or inside column list `cte (a, b)`:
  // Ensure we aren't inside a subquery SELECT/VALUES clause.
  static const QRegularExpression queryLead(QStringLiteral(R"(^\s*(?:SELECT|VALUES|WITH)\b)"),
                                            QRegularExpression::CaseInsensitiveOption);
  return !queryLead.match(insideParen).hasMatch();
}

QString SqlCompletionController::normalizeCteColumnInsertText(const QString &sql, int cursorOffset,
                                                              const QString &insertText,
                                                              const QString &itemKind) {
  if (itemKind != QLatin1String("column") || !isInsideCteColumnList(sql, cursorOffset))
    return insertText;
  const int dot = insertText.lastIndexOf(QLatin1Char('.'));
  if (dot <= 0 || dot + 1 >= insertText.size())
    return insertText;
  return insertText.mid(dot + 1);
}
void SqlCompletionController::request(Activation activation) {
  canRefresh_ = false;
  updateMetadataWait();
  requested_ = true;
  activeRequest_ = true;
  activation_ = activation;
  if (!running_)
    timer_.start(activation == Activation::Manual ? 0 : autoTriggerDelayMs_);
}
namespace {
// An unfinished reference can contain spaces and punctuation. Match the
// library's normalized names, but keep all edit offsets in the original UTF-16.
QString snippetKey(const QString &name) {
  return name.normalized(QString::NormalizationForm_C).toCaseFolded();
}

int snippetReplacementEnd(const QString &text, int nameStart, int caret,
                          const QVector<QPair<QString, QString>> &snippets, bool typedPrefix) {
  static const QRegularExpression suffix(QStringLiteral(R"(^[\p{L}\p{N}\p{M}_$]*)"));
  // Snippet names are limited to 140 UTF-16 units. Stay on this line and
  // never cross into another reference while looking for a closing brace.
  const auto tail = text.mid(caret, 142).section('\n', 0, 0).section('{', 0, 0);
  const int end = caret + int(suffix.match(tail).capturedLength());
  const auto close = tail.indexOf('}');
  if (close >= 0) {
    const int brace = caret + int(close);
    const auto name = snippetKey(text.mid(nameStart, brace - nameStart).trimmed());
    const bool simple = brace >= end && text.mid(end, brace - end).trimmed().isEmpty();
    if (simple || (!name.isEmpty() && std::any_of(snippets.cbegin(), snippets.cend(), [&](const auto &entry) {
          return snippetKey(entry.first).startsWith(name);
        })))
      return brace + (text.mid(brace, 2) == "}}" ? 2 : 1);
  }
  if (caret - nameStart > 280 || tail.isEmpty()) return end;
  // For an unclosed multiword name, consume extra words only if the
  // complete name is in this library. The temporary index is bounded by
  // the lookahead, not by the number of saved snippets.
  QHash<QString, int> endings;
  for (int i = end - caret; i < tail.size() && tail.at(i) != '}'; ++i) {
    const auto next = i + 1;
    if (next < tail.size() && (tail.at(next).isLetterOrNumber() || tail.at(next).isMark() ||
                               tail.at(next).isLowSurrogate() || tail.at(next) == '_' || tail.at(next) == '$')) continue;
    endings.insert(snippetKey(text.mid(nameStart, caret + next - nameStart)), caret + next);
  }
  const auto word = snippetKey(text.mid(nameStart, end - nameStart));
  int result = typedPrefix ? caret : end;
  for (const auto &entry : snippets) {
    const auto key = snippetKey(entry.first);
    // Preserve an adjacent clause when it cannot be part of a freshly
    // typed reference, e.g. the WHERE in "{{snippet: ac|WHERE id = 1".
    if (key.startsWith(word)) result = std::max(result, end);
    result = std::max(result, endings.value(key, 0));
  }
  return result;
}
} // namespace

void SqlCompletionController::start() {
  if (!requested_ || running_)
    return;
  if (!completionSlots.tryAcquire()) {
    timer_.start(80);
    return;
  }
  auto snapshot = read_();
  SqlDocumentSnapshotPtr docSnap;
  if (snapshotProvider_ && !snapshot.first.isEmpty()) {
    docSnap = snapshotProvider_();
    if (docSnap && docSnap->text() == snapshot.first)
      snapshot.first = docSnap->text();
    else
      docSnap.reset();
  }
  if (snapshot.first.size() > 256 * 1024 || snapshot.second > snapshot.first.size()) {
    completionSlots.release();
    requested_ = false;
    emit cleared();
    return;
  }
  if (quesail::isMySqlFamily(kind_)) {
    static const QRegularExpression reference(QStringLiteral("\\{\\{\\s*snippet\\s*:\\s*([^{}\\n]*)$"));
    const auto match = reference.match(snapshot.first.left(snapshot.second));
    if (match.hasMatch()) {
      EditorCompletionResult result;
      result.status = "查询片段补全";
      result.explicitRequest = activation_ == Activation::Manual;
      const auto bytes = snapshot.first.toUtf8();
      const auto offset = snapshot.first.left(match.capturedStart()).toUtf8().size();
      const auto tokens = quesail::sql::lex(std::string_view(bytes.constData(),bytes.size()),quesail::sql::Dialect::MySQL).tokens;
      for (const auto &token : tokens) if (token.begin <= std::size_t(offset) && token.end > std::size_t(offset) &&
          (token.kind == quesail::sql::TokenKind::String || token.kind == quesail::sql::TokenKind::Identifier || token.kind == quesail::sql::TokenKind::Comment)) {
        completionSlots.release(); requested_ = false; emit ready(result); return;
      }
      const auto prefix = snippetKey(match.captured(1));
      const int start = int(match.capturedStart(1));
      const bool typed = insertionEnd_ == snapshot.second && insertionStart_ <= start &&
                         insertionStart_ < insertionEnd_;
      const int end = snippetReplacementEnd(snapshot.first, start, snapshot.second, snippets_, typed);
      for (const auto &s : snippets_) {
        if (!snippetKey(s.first).startsWith(prefix)) continue;
        EditorCompletionItem item;
        item.label = s.first; item.insertText = "{{snippet: " + s.first + "}}"; item.kind = "snippet";
        item.detail = s.second; item.begin = match.capturedStart(); item.end = end; item.cursor = item.insertText.size();
        if (typed && end == snapshot.second && end < snapshot.first.size() &&
            (snapshot.first.at(end).isLetterOrNumber() || snapshot.first.at(end) == '_'))
          item.insertText += ' ';
        result.items << item;
        if (result.items.size() >= 128) break;
      }
      completionSlots.release(); requested_ = false; emit ready(result); return;
    }
  }
  auto *task = new CompletionTask;
  task->text = std::move(snapshot.first);
  task->docSnapshot = std::move(docSnap); task->cursor = snapshot.second;
  if (cachedCstProvider_) {
    auto cached = cachedCstProvider_(); task->cachedCst = std::move(cached.first); task->cachedCstSource = std::move(cached.second);
  }
  if (insertionEnd_ == task->cursor) task->recentInputLength = insertionEnd_ - insertionStart_;
  task->kind = kind_; task->calciteExtensions = calciteExtensions_;
  task->qualifyColumnsWithAlias = qualifyColumnsWithAlias_; task->suggestSequenceNames = suggestSequenceNames_;
  task->keywordCase = keywordCase_;
  task->versions = quesail::compilerVersionsWithMetadata(serverVersions_, kind_, database_, metadata_);
  task->database = database_;
  task->schema = schema_;
  task->metadata = metadata_;
  task->related = related_;
  task->redisKeys = redisKeys_;
  task->searchContext = searchContext_;
  if (quesail::isMySqlFamily(kind_)) task->abbreviations = abbreviations_;
  task->activation = activation_;
  task->cancel = std::make_shared<std::atomic_bool>(false);
  cancel_ = task->cancel;
  running_ = true;
  requested_ = false;
  const auto stamp = generation_;
  connect(
      task, &CompletionTask::completed, this,
      [this, stamp](const EditorCompletionResult &result) {
        running_ = false;
        cancel_.reset();
        if (stamp == generation_ && !requested_) {
          canRefresh_ = result.canUseMetadataRefresh;
          emit ready(result);
          updateMetadataWait();
        }
        if (requested_)
          timer_.start(0);
      },
      Qt::QueuedConnection);
  pool().start(task);
}
#include "editor_completion.moc"
