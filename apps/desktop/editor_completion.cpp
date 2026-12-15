#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_parameters.hpp"
#include "quesail/catalog.hpp"
#include "quesail/sql_editor_helpers.hpp"
#include "quesail/redis_commands.hpp"
#include "quesail/document_commands.hpp"
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include "editor_completion.hpp"
#include "editor_offsets.hpp"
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
  void run() override;
  void appendCatalogItems(EditorCompletionResult &, const sc::CompletionOptions &, const QStringList &,
                          int begin, int end) const;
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
  EditorCompletionResult result;
  result.explicitRequest = activation == SqlCompletionController::Activation::Manual;
  if (cancel->load()) {
    emit completed(result);
    completionSlots.release();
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
    completionSlots.release();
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
    completionSlots.release();
    return;
  }
  try {
    const auto known = quesail::compilerProfileFor(kind, versions);
    if (!known && kind == quesail::DatabaseKind::Kyuubi) {
      result.status = "Kyuubi 的 SQL 引擎未知";
      emit completed(result);
      completionSlots.release();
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
    const auto bytes = text.toUtf8();
    if (bytes.size() > options.language.limits.sourceBytes) {
      emit completed(result);
      completionSlots.release();
      return;
    }
    const auto byteCursor = text.left(cursor).toUtf8().size();
    if (recentInputLength)
      options.recentInputBytes = text.mid(cursor - recentInputLength, recentInputLength).toUtf8().size();
    const bool hasMetadata = metadata || !related.isEmpty();
    quesail::MetadataCatalog catalog(metadata, related);
    sc::NameResolutionContext context{database.toStdString(),
                                      schema.toStdString(), dialect};
    // A connection can leave the owner selector blank. The Oracle collector
    // records CURRENT_SCHEMA, which may differ from the login name.
    if (kind == quesail::DatabaseKind::Oracle && context.schema.empty() && metadata &&
        metadata->driver == kind && metadata->database == database && metadata->usable() &&
        metadata->searchPath.size() == 1)
      context.schema = metadata->searchPath.front().toStdString();
    auto analysis = quesail::completionParameterSql(kind, bytes.toStdString(), std::size_t(byteCursor));
    if (!analysis) {
      result.status = "参数名称内不补全 SQL";
      emit completed(result);
      completionSlots.release();
      return;
    }
    auto completed =
        sc::completeSql(dialect, std::move(*analysis), std::size_t(byteCursor),
                        hasMetadata ? &catalog : nullptr, context, options);
    std::unordered_map<std::size_t,int> positions{{0,0}};
    const auto documentPosition=[&](std::size_t offset) {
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
        item.detail = quesail::databaseKindName(kind);
        item.begin = begin;
        item.end = end;
        item.cursor = word.size();
        item.kind = "keyword";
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
  completionSlots.release();
}
} // namespace
SqlCompletionController::SqlCompletionController(Read read, QObject *parent)
    : QObject(parent), read_(std::move(read)) {
  static const int registered = qRegisterMetaType<EditorCompletionResult>();
  Q_UNUSED(registered);
  timer_.setSingleShot(true);
  timer_.setInterval(autoTriggerDelayMs_);
  connect(&timer_, &QTimer::timeout, this, &SqlCompletionController::start);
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
  related.erase(std::remove_if(related.begin(), related.end(), [&](const auto &candidate) {
    return !candidate || !matchesDriver(*candidate) || candidate->database == database_ ||
        candidate->invalidated || (metadata && (candidate->profileId != metadata->profileId ||
                                               candidate->identity != metadata->identity));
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
  if (removed || position != insertionEnd_) insertionStart_ = position;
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
  emit cleared();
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
  task->cursor = snapshot.second;
  if (insertionEnd_ == task->cursor)
    task->recentInputLength = insertionEnd_ - insertionStart_;
  task->kind = kind_;
  task->calciteExtensions=calciteExtensions_;
  task->qualifyColumnsWithAlias = qualifyColumnsWithAlias_;
  task->suggestSequenceNames = suggestSequenceNames_;
  task->keywordCase = keywordCase_;
  task->versions = quesail::compilerVersionsWithMetadata(serverVersions_, kind_, database_, metadata_);
  task->database = database_;
  task->schema = schema_;
  task->metadata = metadata_;
  task->related = related_;
  task->redisKeys = redisKeys_;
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
