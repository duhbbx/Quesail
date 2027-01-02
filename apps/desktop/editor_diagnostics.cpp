#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/redis_commands.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/search_index.hpp"
#include "quesail/vector_service.hpp"
#include "editor_diagnostics.hpp"
#include "quesail/session_language_sync.hpp"
#include "editor_diagnostics_graph.hpp"
#include "sql_i18n_adapter.hpp"
#include "quesail/sql/compiler/quick_fix.hpp"
#include "quesail/sql/compiler/incremental.hpp"
#include "quesail/sql/optimizer/query_graph.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/procedural_flow.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/compiler/alias_references.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include <QRunnable>
#include "quesail/sql/compiler/worker_stack.hpp"
#include <QThreadPool>
#include <QJsonDocument>
#include <algorithm>
#include <chrono>
#include <map>
#include <unordered_map>
#include <stdexcept>

namespace {
using namespace quesail::sql::compiler;
// Resolve token boundaries once on the diagnostic worker. Moving the
// caret never relaunches the compiler or looks up a database object.
class AliasHighlights {
  std::vector<SqlAliasReference> bytes_;
  std::size_t steps_ = 0;
  static constexpr std::size_t limit = 2048;
public:
  void collect(const ModelProgram &model, std::size_t base, std::string_view source,
               const quesail::sql::LexResult &lexed, const LanguageOptions &options) {
    if (base > source.size() || !lexed.diagnostics.empty()) return;
    const auto stop = [&] {
      return bytes_.size() >= limit || ++steps_ > 16384 ||
             ((steps_ & 127u) == 0 && options.shouldStop && options.shouldStop());
    };
    const auto add = [&](SourceRange declaration, SourceRange range, AliasUse use) {
      if (declaration.end > source.size() - base || range.end > source.size() - base ||
          range.begin >= range.end || declaration.begin >= declaration.end) return;
      const auto mark = [&](std::size_t start, std::size_t end, bool activate) {
        if (bytes_.size() < limit && start < end)
          bytes_.push_back({int(base + declaration.begin), int(base + declaration.end),
                            int(start), int(end), activate});
      };
      if (use == AliasUse::OutputExpression) {
        if (range.end - range.begin <= 2048) mark(base + range.begin, base + range.end, false);
        return;
      }
      const auto &tokens = lexed.tokens;
      auto it = std::lower_bound(tokens.begin(), tokens.end(), base + range.begin,
                                 [](const auto &token, auto at) { return token.begin < at; });
      const quesail::sql::Token *first = nullptr, *last = nullptr;
      for (; it != tokens.end() && it->end <= base + range.end; ++it) {
        if (stop()) return;
        using Kind = quesail::sql::TokenKind;
        if (it->kind != Kind::Word && it->kind != Kind::Identifier &&
            !(it->kind == Kind::Symbol && source[it->begin] == '*')) continue;
        if (!first) first = &*it;
        last = &*it;
      }
      if (!first) return;
      if (use == AliasUse::Qualifier) mark(first->begin, first->end, true);
      if (use != AliasUse::Qualifier || last != first)
        mark(last->begin, last->end, use == AliasUse::OutputReference);
    };
    visitAliasReferences(model, add, stop);
  }

  QVector<SqlAliasReference> positions(const QVector<int> &offsets) const {
    QVector<SqlAliasReference> result;
    result.reserve(int(bytes_.size()));
    for (const auto &ref : bytes_)
      result.push_back({offsets.at(ref.declaration), offsets.at(ref.declarationEnd),
                        offsets.at(ref.begin), offsets.at(ref.end), ref.activate});
    return result;
  }
};

QThreadPool &checkPool() {
  static QThreadPool pool;
  static const bool configured = [] {
    pool.setMaxThreadCount(2);
    pool.setStackSize(quesail::sql::compiler::workerStackBytes);
    pool.setExpiryTimeout(10000);
    return true;
  }();
  Q_UNUSED(configured);
  return pool;
}
bool isScriptColumnConflict(const Diagnostic &d) {
  return d.code == DiagnosticCode::InvalidQueryShape &&
         (d.message == "column is already declared in this script context" ||
          d.message == "renamed column already exists in this script context");
}
bool unknownQualifier(const Diagnostic &d) {
  return d.code == DiagnosticCode::UnknownColumn && d.message == "unknown or out-of-scope table qualifier";
}
QString message(const Diagnostic &d) {
  const auto detail = QString::fromStdString(d.message).left(512);
  if (!d.ruleId.empty())
    return detail;
  switch (d.code) {
  case DiagnosticCode::ExpectedToken:
    if (detail.startsWith("疑似中文"))
      return detail;
    if (detail == "expected expression")
      return "缺少表达式，请检查字段、运算符或条件是否完整。";
    if (detail.startsWith("expected '") && detail.endsWith("'"))
      return quesail::trText(QStringLiteral("此处需要“%1”。")).arg(detail.mid(10, detail.size() - 11));
    if (detail.startsWith("expected identifier"))
      return "此处需要表名、字段名等标识符；保留字名称需要引用符。";
    if (detail.startsWith("unrecognized SQL statement start: "))
      return quesail::trText(QStringLiteral("无法识别 SQL 语句开头，请检查关键字拼写：%1")).arg(detail.mid(34));
    if (detail.startsWith("ON CONFLICT / EXCLUDED"))
      return "当前连接为 MySQL：ON CONFLICT / EXCLUDED 属于 PostgreSQL "
             "写法，请使用 MySQL 的 ON DUPLICATE KEY UPDATE。";
    return quesail::trText(QStringLiteral("语法不完整或位置不正确：%1")).arg(detail);
  case DiagnosticCode::UnknownTable:
    return "未找到该表或视图。";
  case DiagnosticCode::UnknownColumn:
    if (unknownQualifier(d)) return "当前查询层找不到这个表名或别名，请检查 FROM、JOIN 和别名的作用域。";
    if (detail.startsWith("undeclared procedural variable: "))
      return quesail::trText(QStringLiteral("未声明的过程变量：%1")).arg(detail.mid(32));
    return quesail::trText(QStringLiteral("字段未找到或不在当前作用域：%1")).arg(detail);
  case DiagnosticCode::UnknownParameter:
    return quesail::trText(QStringLiteral("查询参数未声明：%1")).arg(detail);
  case DiagnosticCode::UnknownRoutine:
    return "未找到该函数或存储过程。";
  case DiagnosticCode::RoutineArgumentCount:
    return "参数个数与已缓存的所有重载均不匹配。";
  case DiagnosticCode::RoutineArgumentName:
    return "命名参数与例程签名不匹配，请检查参数名、已传位置及必填参数。";
  case DiagnosticCode::DynamicSqlRuntime:
    return quesail::trText(QStringLiteral("动态 SQL 执行时可能报错\n%1")).arg(detail);
  case DiagnosticCode::CursorRuntime:
    return quesail::trText(QStringLiteral("游标调用时可能失败：%1")).arg(detail);
  case DiagnosticCode::PreparedRuntime:
    if (detail.startsWith("EXECUTE USING argument count"))
      return "EXECUTE USING 的参数个数与 PREPARE 的占位符数量不一致。";
    if (detail.startsWith("prepared statement has been deallocated"))
      return "该预处理语句已经释放。";
    return detail;
  case DiagnosticCode::LexicalError:
    return quesail::trText(QStringLiteral("字符串、引用符或词法错误：%1")).arg(quesail::trText(detail));
  case DiagnosticCode::InvalidEncoding:
    return quesail::trText(QStringLiteral("文本编码错误：%1")).arg(detail);
  case DiagnosticCode::DuplicateAlias:
    return quesail::trText(QStringLiteral("名称重复：%1")).arg(detail);
  case DiagnosticCode::InvalidQueryShape:
    if (isScriptColumnConflict(d))
      return "当前脚本上下文中已存在同名字段。";
    if (detail ==
        "condition requires a boolean/predicate expression in this dialect")
      return "此处需要布尔条件，例如“字段 = "
             "值”；当前方言不接受这个已知类型作为条件。";
    return quesail::trText(QStringLiteral("语句结构不正确：%1")).arg(detail);
  case DiagnosticCode::UnsupportedSyntax:
    return quesail::trText(QStringLiteral("本地解析器暂未覆盖或无法确认此语法；这不表示数据库一定不支持。\n%1"))
        .arg(detail);
  case DiagnosticCode::UnsupportedVersion:
    return quesail::trText(QStringLiteral("当前连接的数据库版本不支持此语法。\n%1")).arg(detail);
  default:
    return detail;
  }
}
class CheckTask final : public QObject, public QRunnable {
  Q_OBJECT
public:
  QString source, database, schema;
  quesail::DatabaseKind kind;
  bool calciteExtensions = false;
  quesail::sql::compiler::ServerVersionOptions versions;
  quint64 revision;
  quesail::MetadataSnapshotPtr snapshot;
  QVector<quesail::MetadataSnapshotPtr> related;
  quesail::QuerySafetyPolicy safety;
  bool staticLint = true;
  QStringList disabledLintRules;
  QString lintRuleConfigJson;
  std::shared_ptr<std::atomic_bool> cancel;
  SqlDocumentSnapshotPtr docSnapshot;
  std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> queryGraph;
  quesail::SessionLanguageState sessionLanguageState;
  void run() override {
    try { runInner(); } catch (const std::exception &e) {
      SqlCheckResult fallback; fallback.status = QString::fromUtf8(e.what()); emit checked(revision, fallback);
    } catch (...) {
      SqlCheckResult fallback; fallback.status = quesail::trText(QStringLiteral("未知内部异常")); emit checked(revision, fallback);
    }
  }
  void runInner() {
    auto result = checkEditorSql(source, kind, database, schema, cancel, snapshot, calciteExtensions,
                                 versions, related, staticLint, disabledLintRules, docSnapshot,
                                 lintRuleConfigJson, queryGraph, sessionLanguageState);
    if (safety.enabled && safety.warnings && !cancel->load() && source.size() <= 1024 * 1024 &&
        SqlDiagnosticController::computeMaxSqlParenNestingDepth(
            source, SqlDiagnosticController::maxLiveDiagnosticNestingDepth + 1,
            quesail::isMySqlFamily(kind)) <=
            SqlDiagnosticController::maxLiveDiagnosticNestingDepth) {
      try {
        const auto marks = querySafetyMarks(quesail::inspectQuerySafety(kind, source, safety, cancel, quesail::scriptDialect(kind, versions)), safety);
        result.diagnostics += marks;
        if (!marks.isEmpty()) result.status += quesail::trText(QString(" · %1 处写入风险")).arg(marks.size());
      } catch (const std::exception&) {
        // Advisory analysis must not replace syntax diagnostics.
      } catch (...) {
      }
    }
    emit checked(revision, result);
  }
signals:
  void checked(quint64 revision, const SqlCheckResult &result);
};
} // namespace
QVector<SqlEditorDiagnostic> querySafetyMarks(const QVector<quesail::QuerySafetyFinding>& findings,
    const quesail::QuerySafetyPolicy& policy, bool live) {
  QVector<SqlEditorDiagnostic> marks;
  if (!policy.enabled || !policy.warnings) return marks;
  for (const auto& finding : findings) {
    const auto large = quesail::largeQueryImpact(finding.impact, policy);
    if (live ? !large : finding.risk == quesail::QueryRisk::None || finding.syntaxError) continue;
    auto message = quesail::queryRiskMessage(finding.risk);
    if (large) {
      if (!message.isEmpty()) message += '\n';
      message += quesail::queryImpactMessage(finding.impact);
    }
    marks << SqlEditorDiagnostic{finding.begin, finding.end, message, false, false, true, true, quesail::sql::compiler::DiagnosticSeverity::Warning};
  }
  return marks;
}
SqlCheckResult checkEditorSql(const QString &text, quesail::DatabaseKind kind,
                              const QString &database, const QString &schema,
                              const std::shared_ptr<std::atomic_bool> &cancel,
                              quesail::MetadataSnapshotPtr snapshot,
                              bool calciteExtensions, quesail::sql::compiler::ServerVersionOptions versions,
                              const QVector<quesail::MetadataSnapshotPtr> &related,
                              bool staticLint,
                              const QStringList &disabledLintRules,
                              SqlDocumentSnapshotPtr docSnapshot, const QString &lintRuleConfigJson,
                              std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> queryGraph,
                              const quesail::SessionLanguageState &sessionLanguageState) {
  SqlCheckResult out;
  constexpr int maxBytes = 1024 * 1024;
  if (text.size() > maxBytes) {
    out.status = "超出实时检查上限（1 MiB）";
    return out;
  }
  if (SqlDiagnosticController::computeMaxSqlParenNestingDepth(
          text, SqlDiagnosticController::maxLiveDiagnosticNestingDepth + 1,
          quesail::isMySqlFamily(kind)) >
      SqlDiagnosticController::maxLiveDiagnosticNestingDepth) {
    out.status = quesail::trText(QString("SQL 括号嵌套超过 %1 层，已跳过实时语法检查"))
                     .arg(SqlDiagnosticController::maxLiveDiagnosticNestingDepth);
    return out;
  }
  if (quesail::supportsVectorService(kind)) {
    out.status = "向量查询 · JSON 命令";
    if (text.trimmed().isEmpty()) return out;
    QJsonParseError parseError;
    const auto bytes = text.toUtf8();
    const auto command = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !command.isObject()) {
      const auto start = qBound(0, int(QString::fromUtf8(bytes.left(parseError.offset)).size()), int(text.size()) - 1);
      out.diagnostics << SqlEditorDiagnostic{start, start + 1, "请输入一个 JSON 对象作为向量查询命令。"};
    }
    return out;
  }
  if (quesail::supportsSearchIndexManagement(kind)) {
    const auto trimmed = text.trimmed();
    if (trimmed.isEmpty()) {
      out.status = quesail::trText(QStringLiteral("等待搜索服务 JSON 请求"));
      return out;
    }
    QJsonParseError err{};
    const QByteArray utf8 = text.toUtf8();
    const auto doc = QJsonDocument::fromJson(utf8, &err);
    if (err.error == QJsonParseError::NoError && !doc.isNull()) {
      out.status = quesail::trText(QStringLiteral("JSON 语法已检查"));
      return out;
    }
    const auto lines = text.split('\n');
    int nonEmpty = 0;
    bool allLinesValid = true;
    int charPos = 0;
    int firstBadStart = 0;
    int firstBadEnd = 1;
    QString firstBadMessage;
    for (const auto &line : lines) {
      const auto t = line.trimmed();
      if (!t.isEmpty()) {
        ++nonEmpty;
        QJsonParseError lineErr{};
        const auto lineDoc = QJsonDocument::fromJson(t.toUtf8(), &lineErr);
        if (lineErr.error != QJsonParseError::NoError || !lineDoc.isObject()) {
          allLinesValid = false;
          if (firstBadMessage.isEmpty()) {
            firstBadStart = charPos;
            firstBadEnd = qMax(charPos + 1, charPos + int(line.size()));
            firstBadMessage = lineErr.errorString();
          }
        }
      }
      charPos += int(line.size()) + 1;
    }
    if (nonEmpty > 1 && allLinesValid) {
      out.status = quesail::trText(QStringLiteral("NDJSON 格式已检查"));
      return out;
    }
    const int byteOffset = qBound(0, err.offset, int(utf8.size()));
    const int offset = qBound(0, int(QString::fromUtf8(utf8.left(byteOffset)).size()),
                              qMax(0, int(text.size()) - 1));
    const QString errMsg = nonEmpty > 1 ? firstBadMessage : err.errorString();
    const int errStart = nonEmpty > 1 ? firstBadStart : offset;
    const int errEnd = nonEmpty > 1 ? firstBadEnd : errStart + 1;
    out.diagnostics << SqlEditorDiagnostic{errStart, errEnd,
                                           quesail::trText(QString("JSON 语法错误：%1")).arg(errMsg)};
    out.status = quesail::trText(QStringLiteral("JSON 语法有错误"));
    return out;
  }
  if (quesail::isHttpMetadataService(kind) || kind==quesail::DatabaseKind::Mqtt) {
    out.status = "连接命令 · 查看服务信息";
    return out;
  }
  if (kind == quesail::DatabaseKind::NebulaGraph) {
    out.status = text.trimmed().isEmpty() ? "等待 nGQL 查询" : "nGQL 语法由 NebulaGraph 校验";
    return out;
  }
  if (kind == quesail::DatabaseKind::Neo4j) {
    out.status = text.trimmed().isEmpty() ? "等待 Cypher 查询" : "Cypher 语法由 Neo4j 校验";
    return out;
  }
  if (quesail::isMongoFamily(kind)) {
    const auto document = quesail::parseDocumentCommand(text);
    if (!document.error.isEmpty() && !text.isEmpty()) {
      const auto start = qBound(0, document.position, int(text.size())-1);
      out.diagnostics << SqlEditorDiagnostic{start, start+1, document.error};
    }
    out.status = text.trimmed().isEmpty() ? "等待 MongoDB 命令"
        : out.diagnostics.isEmpty() ? "JSON 和常用命令结构已检查" : "MongoDB 命令有错误";
    return out;
  }
  if (quesail::isRedisFamily(kind)) {
    int start = 0;
    for (const auto& line : text.split('\n')) {
      if (cancel->load() || out.diagnostics.size() >= 100) break;
      const auto parsed = quesail::parseRedisCommand(line);
      if (!parsed.error.isEmpty()) out.diagnostics << SqlEditorDiagnostic{start, start + int(line.size()), parsed.error};
      start += int(line.size()) + 1;
    }
    out.status = out.diagnostics.isEmpty() ? "Redis 命令已做本地检查 · 参数与键类型由服务器校验"
                                          : quesail::trText(QString("Redis 命令有 %1 处错误")).arg(out.diagnostics.size());
    return out;
  }
  // Some Qt encoders drop isolated UTF-16 surrogates. Replace them in the
  // check snapshot so source positions retain one UTF-16 unit per character.
  QByteArray bytes;
  const bool matchesDocSnapshot = docSnapshot &&
                                  docSnapshot->kind() == kind &&
                                  docSnapshot->versions() == versions &&
                                  docSnapshot->text() == text;
  if (matchesDocSnapshot) {
    bytes = docSnapshot->utf8();
  } else {
    QString normalized = text;
    for (int i = 0; i < normalized.size(); ++i) {
      if (normalized.at(i).isHighSurrogate()) {
        if (i + 1 < normalized.size() && normalized.at(i + 1).isLowSurrogate())
          ++i;
        else
          normalized[i] = QChar(0xfffd);
      } else if (normalized.at(i).isLowSurrogate())
        normalized[i] = QChar(0xfffd);
    }
    bytes = normalized.toUtf8();
  }
  if (bytes.size() > maxBytes) {
    out.status = "超出实时检查上限（1 MiB）";
    return out;
  }
  if (text.trimmed().isEmpty()) {
    out.status = "等待 SQL";
    return out;
  }
  try {
    const auto profile = quesail::compilerProfileFor(kind, versions);
    if (!profile && kind == quesail::DatabaseKind::Kyuubi) {
      out.status = "Kyuubi 的 SQL 引擎未知";
      return out;
    }
    if (!profile) throw std::invalid_argument("unsupported database kind");
    const auto dialect = profile->dialect;
    LanguageOptions options;
    options.calciteExtensions=calciteExtensions;
    options.extension=profile->extension;
    if (kind == quesail::DatabaseKind::SQLite) quesail::configureSqliteCompiler(options);
    options.setServerVersions(versions);
    quesail::applyMetadataSnapshotLanguageOptions(options, kind, database, snapshot);
    quesail::applySessionLanguageState(options, sessionLanguageState, kind);
    options.limits.sourceBytes = maxBytes;
    options.limits.tokens = 40000;
    options.limits.nodes = 20000;
    options.limits.nesting = 64;
    options.limits.statements = 256;
    options.limits.diagnostics = 64;
    options.checkEmbeddedSql = true;
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    options.shouldStop = [cancel, deadline] {
      return (cancel && cancel->load()) ||
             std::chrono::steady_clock::now() >= deadline;
    };
    const bool usableCatalog = snapshot &&
                               (snapshot->driver == kind || quesail::isGenericJdbc(snapshot->driver)) &&
                               snapshot->database == database &&
                               snapshot->schema == schema && snapshot->usable();
    // Reuse the existing background compilation. When the metadata pass
    // runs it has better bindings, so don't collect tentative reads twice.
    constexpr std::size_t maxUnused = 128;
    std::vector<SourceRange> unused;
    std::vector<std::pair<std::size_t, quesail::sql::compiler::QuickFix>> rawFixes;
    auto collectFixes = [&](const quesail::sql::compiler::Compilation &comp,
                            const std::string &compSql,
                            std::size_t spanBegin,
                            const quesail::MetadataCatalog *cat) {
      for (auto &f : quesail::sql::compiler::computeSqlQuickFixes(
               comp.dialect, compSql, comp, cat,
               {database.toStdString(), schema.toStdString()}, std::string::npos))
        rawFixes.emplace_back(spanBegin, std::move(f));
    };
    const auto collectUnused = [&](const Compilation &checked, std::size_t base) {
      if (!checked.syntaxValid || base > std::size_t(bytes.size())) return;
      for (const auto &entry : checked.unreferencedOutputs) {
        if (unused.size() >= maxUnused) break;
        for (const auto &range : {entry.range, entry.declaredName}) {
          if (unused.size() == maxUnused) break;
          if (range.begin < range.end && range.end <= std::size_t(bytes.size()) - base)
            unused.push_back({range.begin + base, range.end + base});
        }
      }
    };
    options.unreferencedOutputLimit = usableCatalog ? 0 : maxUnused;
    std::shared_ptr<const Compilation> c;
    std::vector<Diagnostic> diagnostics;
    const auto lexicalKind =
        dialect == Dialect::PostgreSQL ? quesail::sql::Dialect::PostgreSQL
        : dialect == Dialect::Oracle  ? quesail::sql::Dialect::Oracle
        : dialect == Dialect::SQLServer ? quesail::sql::Dialect::SQLServer
        : dialect == Dialect::SQLite ? quesail::sql::Dialect::SQLite
        : dialect == Dialect::SparkSql ? quesail::sql::Dialect::SparkSql
        : dialect == Dialect::GoogleSql ? quesail::sql::Dialect::GoogleSql
        : dialect == Dialect::Snowflake ? quesail::sql::Dialect::Snowflake
        : dialect == Dialect::Impala ? quesail::sql::Dialect::Impala
        : dialect == Dialect::Dremio ? quesail::sql::Dialect::Dremio
        : dialect == Dialect::Databend ? quesail::sql::Dialect::Databend
        : dialect == Dialect::Kylin ? quesail::sql::Dialect::Kylin
        : dialect == Dialect::SapHana ? quesail::sql::Dialect::SapHana
        : dialect == Dialect::Phoenix ? quesail::sql::Dialect::Phoenix
        : dialect == Dialect::Informix ? quesail::sql::Dialect::Informix
        : dialect == Dialect::Vertica ? quesail::sql::Dialect::Vertica
        : dialect == Dialect::Teradata ? quesail::sql::Dialect::Teradata
        : dialect == Dialect::Exasol ? quesail::sql::Dialect::Exasol
        : dialect == Dialect::QuestDb ? quesail::sql::Dialect::QuestDb
        : dialect == Dialect::InfluxDb3 ? quesail::sql::Dialect::InfluxDb3
        : dialect == Dialect::CnosDb ? quesail::sql::Dialect::CnosDb
        : dialect == Dialect::Tdengine ? quesail::sql::Dialect::Tdengine
        : dialect == Dialect::IoTDbTable ? quesail::sql::Dialect::IoTDbTable
                                     : quesail::sql::Dialect::MySQL;
    const auto source = std::string(bytes.constData(), bytes.size());
    const auto originalTokens = quesail::sql::lex(source, lexicalKind);
    AliasHighlights aliases;
    const auto collectAliases = [&](const ModelProgram &model, std::size_t base) {
      if (text.size() <= 65535 && !options.shouldStop())
        aliases.collect(model, base, source, originalTokens, options);
    };
    // Reuse the successful metadata pass. Bindings refer to their declaring
    // query (including correlated references), never to a flat alias map.
    std::map<int, SqlNavigationReference> links;
    std::size_t linkSteps = 0;
    const auto collectLinks = [&](const ModelProgram &model, std::size_t base,
                                  const quesail::MetadataCatalog &catalog) {
      if (!usableCatalog || text.size() > 65535 || base > source.size()) return;
      const auto stop = [&] {
        return ++linkSteps > 8192 || links.size() >= 2048 || options.shouldStop();
      };
      const auto add = [&](SourceRange range, int row, bool indirect) {
        if (range.begin >= range.end || range.end > source.size() - base) return;
        const auto &tokens = originalTokens.tokens;
        auto it = std::lower_bound(tokens.begin(), tokens.end(), base + range.begin,
                                   [](const auto &t, auto first) { return t.begin < first; });
        for (; it != tokens.end() && it->end <= base + range.end; ++it) {
          if (stop()) return;
          if (it->kind != quesail::sql::TokenKind::Word &&
              it->kind != quesail::sql::TokenKind::Identifier) continue;
          const int first = int(it->begin);
          auto &link = links.try_emplace(first, SqlNavigationReference{
              first, int(it->end), row, indirect}).first->second;
          if (link.row != row) link.row = -1;
          link.indirect |= indirect;
        }
      };
      std::unordered_map<const ModelTable *, int> rows;
      const auto rowFor = [&](const ModelTable &t) {
        auto entry = rows.emplace(&t, -1);
        if (entry.second && t.definition && !t.name.empty() && !t.query && !t.workingTableOf &&
            !t.pseudo && !t.sqlServerTableVariable && !t.sqlServerTriggerRowset &&
            !t.oracleDatabaseLink && !t.informixLocation && !t.firebirdProcedure &&
            !t.sqlServerFunction && !t.postgresTableFunction && !t.oracleRowSource &&
            (t.oracleSynonym == OracleSynonymResolution::None ||
             t.oracleSynonym == OracleSynonymResolution::Resolved))
          entry.first->second = catalog.relationRow(*t.definition).value_or(-1);
        return entry.first->second;
      };
      const auto relation = [&](const ModelTable &t) {
        const bool synonym = t.oracleSynonym != OracleSynonymResolution::None;
        const int row = rowFor(t);
        if (t.definition || synonym || t.query || t.pseudo || t.oracleDatabaseLink ||
            t.informixLocation || t.sqlServerTableVariable)
          add(t.sourceNameOrigin, row, synonym);
        // The link and each DNS component are part of the remote path,
        // not local tables eligible for the lexical hover/F12 fallback.
        if (t.oracleDatabaseLink) add(t.oracleDatabaseLink->origin, -1, true);
        add(t.aliasOrigin, row, true);
      };
      for (const auto &q : model.queries) {
        if (stop()) return;
        if (q.target) relation(*q.target);
        for (const auto &t : q.tables) {
          if (stop()) return;
          relation(t);
        }
        for (const auto &e : q.expressions) {
          if (stop()) return;
          const auto &ext = e.extraOrEmpty();
          if (!isModelNameExpr(e) || e.name.size() < 2 || e.localSymbol || !ext.coalescedBindings.empty()) continue;
          const auto bind = [&](const auto &ref) {
            if (!ref.scope || ref.scope > model.queries.size()) return;
            const auto &tables = model.queries[ref.scope - 1].tables;
            if (ref.table < tables.size()) add(e.origin, rowFor(tables[ref.table]), true);
          };
          if (e.binding) bind(*e.binding);
          else if (ext.rowBinding) bind(*ext.rowBinding);
        }
      }
    };
    auto catalogSource = source;
    std::vector<SourceRange> repairedPunctuation;
    // This is an editor lint, not a claim that every dialect prohibits Unicode
    // in identifiers. Quoted names, strings and comments are deliberately
    // opaque.
    for (const auto &token : originalTokens.tokens) {
      if (options.shouldStop())
        break;
      if (token.kind != quesail::sql::TokenKind::Word)
        continue;
      std::size_t offset = token.begin;
      while (offset < token.end) {
        if ((offset & 4095u) == 0 && options.shouldStop())
          break;
        const auto lead = static_cast<unsigned char>(source[offset]);
        const std::size_t n = lead < 0x80   ? 1
                              : lead < 0xe0 ? 2
                              : lead < 0xf0 ? 3
                                            : 4;
        if (offset + n > token.end)
          break;
        ushort code = 0;
        if (n == 3)
          code = ushort(
              ((lead & 15) << 12) |
              ((static_cast<unsigned char>(source[offset + 1]) & 63) << 6) |
              (static_cast<unsigned char>(source[offset + 2]) & 63));
        const QChar ch(code);
        QChar ascii;
        switch (ch.unicode()) {
        case 0xff0c:
        case 0x3001:
          ascii = ',';
          break;
        case 0xff1b:
          ascii = ';';
          break;
        case 0xff08:
          ascii = '(';
          break;
        case 0xff09:
          ascii = ')';
          break;
        case 0xff0e:
          ascii = '.';
          break;
        case 0xff1a:
          ascii = ':';
          break;
        case 0xff1d:
          ascii = '=';
          break;
        case 0xff0b:
          ascii = '+';
          break;
        case 0xff0d:
          ascii = '-';
          break;
        case 0xff0a:
          ascii = '*';
          break;
        case 0xff0f:
          ascii = '/';
          break;
        default:
          break;
        }
        if (!ascii.isNull()) {
          const SourceRange range{offset, offset + n};
          if (diagnostics.size() < options.limits.diagnostics)
            diagnostics.push_back(
                {DiagnosticCode::ExpectedToken, range,
                 quesail::trText(QString("疑似中文/"
                         "全角标点“%1”（U+%2），若为分隔符或运算符请改为英文“%"
                         "3”；若属于名称，请使用当前方言的引用符包裹名称。"))
                     .arg(QString(ch))
                     .arg(QString::number(uint(ch.unicode()), 16)
                              .rightJustified(4, QChar('0'))
                              .toUpper())
                     .arg(QString(ascii))
                     .toStdString()});
          // Only comma recovery is needed for the projection-list case. Keep
          // byte offsets stable and never modify the editor or executed SQL.
          if (ascii == ',') {
            catalogSource[offset] = ',';
            for (std::size_t j = 1; j < n; ++j)
              catalogSource[offset + j] = ' ';
            repairedPunctuation.push_back(range);
          }
        }
        offset += n;
      }
    }
    bool metadataUsed = false, metadataTableOnly = false;
    bool procedural = false, declarations = false, dynamicBatch = false;
    std::vector<QString> words;
    bool statementStart = true;
    for (const auto &token : originalTokens.tokens) {
      if (token.kind == quesail::sql::TokenKind::Comment) continue;
      if (dialect == Dialect::SQLServer && source[token.begin] == '@') dynamicBatch = true;
      if (token.kind == quesail::sql::TokenKind::Word) {
        auto word = QString::fromUtf8(source.data() + token.begin, int(token.end - token.begin)).toUpper();
        dynamicBatch |= dialect == Dialect::SQLServer && (word == "GO" || word == "USE");
        if (statementStart) {
          procedural |= (dialect == Dialect::PostgreSQL && word == "DO") ||
                        (dialect == Dialect::Oracle && (word == "BEGIN" || word == "DECLARE"));
          dynamicBatch |= (isMySqlDialect(dialect) && word == "PREPARE") ||
                          (dialect == Dialect::SQLServer && (word == "EXEC" || word == "EXECUTE"));
        }
        words.push_back(std::move(word));
      } else {
        if (statementStart && dialect == Dialect::Oracle && source.compare(token.begin, 2, "<<") == 0)
          procedural = true;
        words.push_back({});
      }
      statementStart = token.kind == quesail::sql::TokenKind::Symbol &&
                       source.compare(token.begin, token.end - token.begin, ";") == 0;
    }
    for (const auto &word : words)
      if (word == "CREATE" || word == "ALTER" || word == "DROP" ||
          word == "RENAME")
        declarations = true;
    const auto usesScriptContext = [&] { return procedural || declarations || dynamicBatch; };
    if (!usesScriptContext()) {
      c = (matchesDocSnapshot && docSnapshot->dialect() == dialect && docSnapshot->extension() == options.extension)
          ? docSnapshot->syntaxCompilation(options, {database.toStdString(), schema.toStdString()})
          : std::shared_ptr<const Compilation>(compile(dialect, source, options, nullptr, {database.toStdString(), schema.toStdString()}));
      if (c) diagnostics.insert(diagnostics.begin(), c->diagnostics.begin(), c->diagnostics.end());
      options.unreferencedOutputLimit = 0;
    } else {
      options.shouldStop = [cancel, extDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(450)] {
        return (cancel && cancel->load()) || std::chrono::steady_clock::now() >= extDeadline;
      };
      options.unreferencedOutputLimit = 0;
    }
    for (std::size_t i = 0; i < words.size(); ++i)
      if (words[i] == "CREATE" || (dialect == Dialect::SQLServer && words[i] == "ALTER")) {
        auto j = i + 1;
        if (words[i] == "CREATE" && j + 1 < words.size() && words[j] == "OR" &&
            (words[j + 1] == "REPLACE" || (dialect == Dialect::SQLServer && words[j + 1] == "ALTER")))
          j += 2;
        if (dialect == Dialect::Oracle && j < words.size() &&
            (words[j] == "EDITIONABLE" || words[j] == "NONEDITIONABLE"))
          ++j;
        if (j < words.size() &&
            (words[j] == "FUNCTION" || words[j] == "PROCEDURE" ||
             words[j] == "PROC" || words[j] == "TRIGGER" ||
             words[j] == "PACKAGE")) {
          procedural = true;
          break;
        }
      }
    auto buildLintOptions = [&]() {
      return quesail::desktop::buildEditorLintOptions(staticLint, lintRuleConfigJson, disabledLintRules);
    };
    auto activeGraph = quesail::desktop::ensureEditorQueryGraph(queryGraph);
    const std::uint64_t scriptCatalogTag = usableCatalog
        ? quesail::desktop::computeEditorCatalogTag(snapshot, related) : 0;
    const std::string diagUri = "<desktop-editor-script>";
    if (usesScriptContext()) {
      quesail::MetadataCatalog catalog(snapshot, related);
      NameResolutionContext scope{database.toStdString(), schema.toStdString(), dialect, {}};
      scope.sqlServerScalarsComplete = dialect == Dialect::SQLServer;
      auto cachedScript = quesail::desktop::analyzeEditorScriptWithGraph(
          activeGraph, diagUri, source, dialect, options,
          usableCatalog ? &catalog : nullptr, scriptCatalogTag, scope,
          buildLintOptions(), procedural, /*runScriptContext=*/true, /*computeQuickFixes=*/true);
      for (const auto &obs : cachedScript.observedModels) {
        if (obs.second) {
          collectLinks(*obs.second, obs.first, catalog);
          collectAliases(*obs.second, obs.first);
        }
      }
      for (const auto &d : diagnostics)
        if (d.message.rfind("疑似中文", 0) == 0)
          cachedScript.diagnostics.push_back(d);
      diagnostics = std::move(cachedScript.diagnostics);
      metadataUsed = cachedScript.metadataUsed;
      for (auto &qf : cachedScript.quickFixes)
        rawFixes.emplace_back(0, std::move(qf));
      if (cachedScript.compilation) {
        collectUnused(*cachedScript.compilation, 0);
        if (cachedScript.compilation->ok())
          collectAliases(cachedScript.compilation->model, 0);
      }
    }
    std::vector<bool> catalogMarks(diagnostics.size(), false);
    std::vector<bool> recoveredMarks(diagnostics.size(), false);
    auto appendLintDiagnostics = [&](std::vector<quesail::sql::compiler::Diagnostic> lintDiags,
                                     std::size_t spanBegin) {
      for (auto &ld : lintDiags) {
        if (options.shouldStop() || diagnostics.size() >= options.limits.diagnostics)
          break;
        for (const auto &f : ld.quickFixes)
          rawFixes.emplace_back(spanBegin, f);
        ld.range.begin += spanBegin;
        ld.range.end += spanBegin;
        for (auto &f : ld.quickFixes) {
          for (auto &ed : f.edits) {
            ed.range.begin += spanBegin;
            ed.range.end += spanBegin;
          }
        }
        const bool duplicate = std::any_of(
            diagnostics.begin(), diagnostics.end(),
            [&](const auto &old) {
              return old.ruleId == ld.ruleId &&
                     old.range.begin == ld.range.begin &&
                     old.range.end == ld.range.end &&
                     old.message == ld.message;
            });
        if (!duplicate) {
          diagnostics.push_back(std::move(ld));
          catalogMarks.push_back(false);
          recoveredMarks.push_back(false);
        }
      }
    };
    auto collectLint = [&](const quesail::sql::compiler::Compilation &comp,
                           const std::string &compSql,
                           std::size_t spanBegin,
                           const quesail::MetadataCatalog *cat) {
      if (!staticLint || options.shouldStop())
        return;
      const auto lintOpts = buildLintOptions();
      appendLintDiagnostics(
          quesail::sql::optimizer::lintSql(
              comp.dialect, compSql, comp, cat,
              {database.toStdString(), schema.toStdString()}, lintOpts),
          spanBegin);
    };
    if (usesScriptContext() && usableCatalog) {
      for (std::size_t i = 0; i < diagnostics.size(); ++i)
        catalogMarks[i] = quesail::desktop::isEditorCatalogDiagnostic(diagnostics[i]);
    }
    bool handledByIsolated = false;
    const bool hasLexError = std::any_of(diagnostics.begin(), diagnostics.end(), [](const Diagnostic &d) {
      return d.code == DiagnosticCode::LexicalError;
    });
    if (!procedural && hasLexError) {
      std::optional<quesail::MetadataCatalog> isoCatalog;
      if (usableCatalog) isoCatalog.emplace(snapshot, related);
      const NameResolutionContext isoScope{database.toStdString(), schema.toStdString(), dialect, {}};
      auto isolated = quesail::desktop::analyzeIsolatedBrokenScript(
          activeGraph, source, dialect, lexicalKind, options, isoCatalog ? &*isoCatalog : nullptr,
          scriptCatalogTag, isoScope, buildLintOptions(), options.limits.diagnostics);
      if (isolated.ran) {
        quesail::desktop::mergeIsolatedScriptDiagnostics(
            std::move(isolated), diagnostics, catalogMarks, recoveredMarks,
            rawFixes, metadataUsed, options.limits.diagnostics);
        handledByIsolated = true;
      }
    }
    if (!handledByIsolated && !usesScriptContext() && !usableCatalog) {
      collectUnused(*c, 0);
      if (c->ok()) collectAliases(c->model, 0);
      if (c && c->syntaxValid) {
        auto cachedScript = quesail::desktop::analyzeEditorScriptWithGraph(
            activeGraph, diagUri, source, dialect, options, nullptr, 0,
            {database.toStdString(), schema.toStdString(), dialect},
            buildLintOptions(), /*procedural=*/false, /*runScriptContext=*/false,
            /*computeQuickFixes=*/true);
        for (auto &qf : cachedScript.quickFixes)
          rawFixes.emplace_back(0, std::move(qf));
        appendLintDiagnostics(std::move(cachedScript.diagnostics), 0);
      } else if (c) {
        collectLint(*c, source, 0, nullptr);
      }
    }
    if (!handledByIsolated && !usesScriptContext() && usableCatalog) {
      const auto compilerKind = dialect;
      const auto spansPtr = matchesDocSnapshot ? docSnapshot->statementSpans() : nullptr;
      const auto spans = spansPtr ? *spansPtr : quesail::sql::splitStatements(source, lexicalKind);
      bool safe = spans.size() <= 128;
      std::vector<bool> checkable;
      bool unknownContext = false;
      for (const auto &span : spans) {
        if (span.compound) {
          safe = false;
          break;
        }
        const auto part =
            std::string_view(source).substr(span.begin, span.end - span.begin);
        auto lex = quesail::sql::lex(part, lexicalKind);
        bool first = true;
        bool dml = false;
        for (const auto &token : lex.tokens)
          if (token.kind == quesail::sql::TokenKind::Word) {
            auto word = QString::fromUtf8(part.data() + token.begin,
                                          int(token.end - token.begin))
                            .toUpper();
            if (first) {
              dml = word == "SELECT" || word == "WITH" || word == "INSERT" ||
                    word == "UPDATE" || word == "DELETE" || word == "MERGE";
              // Other query starters are dialect-specific. Require a parsed
              // SELECT at this token before allowing later catalog checks.
              if (word == "FROM" || word == "TABLE" || word == "VALUES") {
                dml = std::any_of(c->model.roots.begin(), c->model.roots.end(),
                                  [&](QueryId rootId) {
                                    if (!rootId || rootId > c->model.queries.size()) return false;
                                    const auto &s = c->model.queries[rootId - 1];
                                    return s.kind == StatementKind::Select && s.origin.begin == span.begin + token.begin && s.origin.end <= span.end;
                                  });
              }
              // Known context-changing commands still invalidate the whole
              // batch, including reads before a later CREATE/SET/transaction.
              if (QStringList{"SET", "USE", "RENAME", "TRUNCATE", "COMMENT",
                              "GRANT", "REVOKE", "DISCARD", "DO", "BEGIN",
                              "START", "COMMIT", "ROLLBACK", "SAVEPOINT",
                              "RELEASE", "END", "LOCK", "UNLOCK"}
                      .contains(word))
                safe = false;
            }
            first = false;
            if (word == "SET_CONFIG" || word == "CREATE" || word == "ALTER" ||
                word == "DROP" || word == "CALL" || word == "EXECUTE" ||
                word == "EXEC" || word == "DECLARE")
              safe = false;
          }
        // A broken/unknown statement is a barrier for later statements, not
        // a reason to discard catalog checks for a complete preceding SELECT.
        checkable.push_back(!unknownContext && dml && lex.diagnostics.empty());
        if (!dml || !lex.diagnostics.empty())
          unknownContext = true;
      }
      bool lintRan = false;
      if (safe) {
        if (c && c->syntaxValid)
          collectFixes(*c, source, 0, nullptr);
        quesail::MetadataCatalog catalog(snapshot, related);
        const std::uint64_t catalogTag = scriptCatalogTag;
        const auto lintOpts = buildLintOptions();
        LanguageOptions cacheLangOpts = options;
        cacheLangOpts.shouldStop = {};
        cacheLangOpts.unreferencedOutputLimit = maxUnused;
        const NameResolutionContext scope{database.toStdString(), schema.toStdString(), dialect};
        for (std::size_t i = 0; i < spans.size(); ++i) {
          if (options.shouldStop())
            break;
          if (!checkable[i])
            continue;
          const auto &span = spans[i];
          const bool mayRecover = std::any_of(
              repairedPunctuation.begin(), repairedPunctuation.end(),
              [&](const auto &range) {
                return range.begin >= span.begin && range.begin < span.end;
              });
          bool recovered = false;
          const auto spanSql = std::string(quesail::sql::statementSource(source, span, lexicalKind));
          std::shared_ptr<const quesail::sql::optimizer::CachedStatementAnalysis> cached;
          std::shared_ptr<const Compilation> checked;
          if (spanSql.size() <= 32768) {
            cached = activeGraph->analyzeSingleStatement(
                spanSql, compilerKind, cacheLangOpts, &catalog, catalogTag,
                scope, lintOpts, /*prefixStateHash=*/0,
                /*computeInlayHints=*/false, /*computeQuickFixes=*/true,
                "<desktop-editor>");
            checked = cached ? cached->compilation : nullptr;
          } else {
            options.unreferencedOutputLimit = maxUnused - unused.size();
            checked = std::shared_ptr<const Compilation>(compile(
                compilerKind, spanSql, options, &catalog, scope));
          }
          if ((!checked || !checked->syntaxValid) && mayRecover) {
            options.unreferencedOutputLimit = maxUnused - unused.size();
            checked = std::shared_ptr<const Compilation>(compile(
                compilerKind,
                std::string(quesail::sql::statementSource(
                    catalogSource, span, lexicalKind)),
                options, &catalog, scope));
            recovered = true;
          }
          if (!checked || !checked->syntaxValid)
            continue;
          if (!recovered) {
            collectUnused(*checked, span.begin);
            if (cached) {
              for (const auto &f : cached->quickFixes)
                rawFixes.emplace_back(span.begin, f);
              if (lintOpts.enabled) {
                appendLintDiagnostics(cached->lintDiagnostics, span.begin);
                lintRan = true;
              }
            } else {
              collectFixes(*checked, spanSql, span.begin, &catalog);
              collectLint(*checked, spanSql, span.begin, &catalog);
              lintRan = true;
            }
            if (checked->ok()) {
              collectLinks(checked->model, span.begin, catalog);
              collectAliases(checked->model, span.begin);
            }
          }
          metadataUsed = true;
          metadataTableOnly |= recovered;
          for (auto diagnostic : checked->diagnostics) {
            if (recovered && diagnostic.code != DiagnosticCode::UnknownTable)
              continue;
            if (diagnostic.code != DiagnosticCode::UnknownTable &&
                diagnostic.code != DiagnosticCode::UnknownColumn &&
                diagnostic.code != DiagnosticCode::AmbiguousColumn &&
                diagnostic.code != DiagnosticCode::UnknownRoutine &&
                diagnostic.code != DiagnosticCode::RoutineArgumentCount &&
                diagnostic.code != DiagnosticCode::RoutineArgumentName)
              continue;
            diagnostic.range.begin += span.begin;
            diagnostic.range.end += span.begin;
            // A recovered relation name must retain the original token's exact
            // boundaries. Do not turn FROM `odd，name` / unquoted odd，name
            // into spurious missing-table errors for odd and name.
            if (recovered && diagnostic.code == DiagnosticCode::UnknownTable) {
              const auto nameToken = [](const auto &token) {
                return token.kind == quesail::sql::TokenKind::Word ||
                       token.kind == quesail::sql::TokenKind::Identifier;
              };
              const bool begin = std::any_of(
                  originalTokens.tokens.begin(), originalTokens.tokens.end(),
                  [&](const auto &token) {
                    return nameToken(token) &&
                           token.begin == diagnostic.range.begin;
                  });
              const bool end = std::any_of(
                  originalTokens.tokens.begin(), originalTokens.tokens.end(),
                  [&](const auto &token) {
                    return nameToken(token) &&
                           token.end == diagnostic.range.end;
                  });
              if (!begin || !end)
                continue;
            }
            const bool duplicate = std::any_of(
                diagnostics.begin(), diagnostics.end(),
                [&](const auto &old) {
                  return old.code == diagnostic.code &&
                         old.range.begin == diagnostic.range.begin &&
                         old.range.end == diagnostic.range.end &&
                         old.message == diagnostic.message;
                });
            if (!duplicate &&
                diagnostics.size() < options.limits.diagnostics) {
              diagnostics.push_back(std::move(diagnostic));
              catalogMarks.push_back(true);
              recoveredMarks.push_back(recovered);
            }
          }
        }
      }
      if (!lintRan && c) {
        collectFixes(*c, source, 0, nullptr);
        if (c->syntaxValid)
          collectLint(*c, source, 0, nullptr);
      }
    }
    // One linear UTF-8 -> UTF-16 boundary map, never a prefix scan for every
    // mark.
    const auto sharedOffsets = matchesDocSnapshot ? docSnapshot->utf16Offsets() : nullptr;
    QVector<int> localOffsets;
    if (!sharedOffsets) {
      localOffsets.resize(bytes.size() + 1);
      int byte = 0, position = 0;
      while (byte < bytes.size()) {
        const auto lead = static_cast<unsigned char>(bytes[byte]);
        const int count = lead < 0x80 ? 1 : lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
        for (int j = 0; j < count && byte < bytes.size(); ++j)
          localOffsets[byte++] = position;
        position += count == 4 ? 2 : 1;
        localOffsets[byte] = position;
      }
    }
    const QVector<int> &offsets = sharedOffsets ? *sharedOffsets : localOffsets;
    if (!options.shouldStop())
      for (const auto &range : unused) {
        const auto begin = offsets.at(int(range.begin)), end = offsets.at(int(range.end));
        if (begin < end) out.unreferencedOutputs.push_back({begin, end});
      }
    if (!options.shouldStop()) {
      for (const auto &[spanBegin, raw] : rawFixes) {
        SqlQuickFix mapped;
        mapped.id = QString::fromStdString(raw.id);
        mapped.title = quesail::desktop::localizeSqlQuickFixTitle(
            mapped.id, QString::fromStdString(raw.title));
        mapped.isPreferred = raw.isPreferred;
        bool valid = !raw.edits.empty();
        for (const auto &e : raw.edits) {
          const auto b = spanBegin + e.range.begin;
          const auto en = spanBegin + e.range.end;
          if (b > std::size_t(bytes.size()) || en > std::size_t(bytes.size()) || b > en) {
            valid = false;
            break;
          }
          mapped.edits.push_back({offsets.at(int(b)), offsets.at(int(en)),
                                  QString::fromStdString(e.replacement)});
        }
        if (valid) out.quickFixes.push_back(std::move(mapped));
      }
      out.aliases = aliases.positions(offsets);
      out.navigation.reserve(int(links.size()));
      for (const auto &entry : links) {
        const auto &link = entry.second;
        out.navigation.push_back({offsets.at(link.begin), offsets.at(link.end), link.row, link.indirect});
      }
    }
    bool limited = false;
    int errors=0,unsupported=0,metadataIssues=0,cursorWarnings=0,preparedWarnings=0,dynamicWarnings=0;
    int scriptWarnings = 0;
    for (std::size_t index = 0; index < diagnostics.size(); ++index) {
      const auto &d = diagnostics[index];
      if (d.code == DiagnosticCode::Stopped ||
          d.code == DiagnosticCode::ResourceLimit) {
        limited = true;
        continue;
      }
      if (d.code == DiagnosticCode::UnsupportedSyntax &&
          d.message == "cannot resolve column/local-variable precedence without complete table metadata")
        continue;
      SqlEditorDiagnostic mark;
      mark.begin =
          offsets[int(std::min<std::size_t>(d.range.begin, bytes.size()))];
      mark.end = offsets[int(std::min<std::size_t>(d.range.end, bytes.size()))];
      const bool isLint = !d.ruleId.empty();
      mark.warning = isLint ? (d.severity == DiagnosticSeverity::Warning)
                            : isScriptColumnConflict(d);
      mark.error = isLint ? (d.severity == DiagnosticSeverity::Error)
                          : (!mark.warning && d.code != DiagnosticCode::UnsupportedSyntax &&
                             d.code != DiagnosticCode::CursorRuntime &&
                             d.code != DiagnosticCode::PreparedRuntime &&
                             d.code != DiagnosticCode::DynamicSqlRuntime);
      mark.metadata = !isLint && catalogMarks[index] && !unknownQualifier(d);
      if (mark.metadata)
        mark.error = false;
      mark.severity = d.severity;
      mark.ruleId = QString::fromStdString(d.ruleId);
      if (!mark.error && mark.severity == quesail::sql::compiler::DiagnosticSeverity::Error) {
        mark.severity = mark.warning || mark.safety || mark.metadata
            ? quesail::sql::compiler::DiagnosticSeverity::Warning
            : quesail::sql::compiler::DiagnosticSeverity::Info;
      }
      for (const auto &f : d.quickFixes) {
        SqlQuickFix mapped;
        mapped.id = QString::fromStdString(f.id);
        mapped.title = quesail::desktop::localizeSqlQuickFixTitle(
            mapped.id, QString::fromStdString(f.title));
        mapped.isPreferred = f.isPreferred;
        for (const auto &e : f.edits) {
          const auto eb = std::min<std::size_t>(e.range.begin, bytes.size());
          const auto ee = std::min<std::size_t>(e.range.end, bytes.size());
          if (eb <= ee)
            mapped.edits.push_back({offsets[int(eb)], offsets[int(ee)],
                                    QString::fromStdString(e.replacement)});
        }
        if (!mapped.edits.isEmpty()) mark.quickFixes.push_back(std::move(mapped));
      }

      mark.message = isLint
          ? quesail::desktop::localizeSqlLintMessage(
                mark.ruleId, QString::fromStdString(d.message))
          : quesail::trText(message(d));
      if (!d.expected.empty() && !d.found.empty()) {
        const auto expected = d.expected == "expression" ? quesail::trText(QStringLiteral("表达式"))
                            : d.expected == "identifier" ? quesail::trText(QStringLiteral("标识符"))
                            : QString::fromStdString(d.expected);
        const auto found = d.found == "<EOF>" ? quesail::trText(QStringLiteral("语句末尾"))
                         : d.found == "<string>" ? quesail::trText(QStringLiteral("字符串"))
                         : d.found == "<number>" ? quesail::trText(QStringLiteral("数值"))
                         : d.found == "<identifier>" ? quesail::trText(QStringLiteral("标识符"))
                         : QString::fromStdString(d.found);
        mark.message += quesail::trText(QStringLiteral("\n需要 %1，实际遇到 %2")).arg(expected, found);
      }
      if (d.code == DiagnosticCode::UnknownTable)
        mark.message += "：" + QString::fromUtf8(
                                   bytes.mid(int(d.range.begin),
                                             int(d.range.end - d.range.begin)))
                                   .left(128);
      if (mark.metadata)
        mark.message = quesail::trText(
                           QStringLiteral("当前元数据快照：%1\n对象可能不存在、无目录权限或已在服务器改变。后台会自动刷新复查；临时对象不在共享目录内。"))
                           .arg(mark.message);
      if (recoveredMarks[index])
        mark.message += QLatin1Char('\n') +
                        quesail::trText(QStringLiteral("本条含中文逗号，仅用分析副本辅助核对原始表名；字段未校验，原文和执行 SQL 未修改。"));

      if (mark.end == mark.begin) {
        // EOF/missing token has no glyph: underline the nearest complete code
        // point.
        if (d.found == "<EOF>") {
          while (mark.begin > 0 && text.at(mark.begin - 1).isSpace()) --mark.begin;
          mark.end = mark.begin;
        }
        if (d.found != "<EOF>" && mark.begin < text.size())
          mark.end = mark.begin + ((text.at(mark.begin).isHighSurrogate() &&
                                    mark.begin + 1 < text.size() &&
                                    text.at(mark.begin + 1).isLowSurrogate())
                                       ? 2
                                       : 1);
        else if (mark.begin > 0) {
          --mark.begin;
          if (text.at(mark.begin).isLowSurrogate() && mark.begin > 0)
            --mark.begin;
        }
      }
      // Script and fragment checks can both report the same token. Preserve
      // different explanations even when they point at the same position.
      if (mark.end <= mark.begin || std::any_of(out.diagnostics.cbegin(), out.diagnostics.cend(),
          [&](const auto &old) {
            return old.begin == mark.begin && old.end == mark.end && old.message == mark.message &&
                   old.error == mark.error && old.warning == mark.warning && old.metadata == mark.metadata;
          })) continue;
      for (const auto &candidate : out.quickFixes) {
        const bool overlaps = std::any_of(candidate.edits.cbegin(), candidate.edits.cend(), [&](const auto &e) {
          return (e.begin <= mark.end && mark.begin <= e.end);
        });
        const bool exists = std::any_of(mark.quickFixes.cbegin(), mark.quickFixes.cend(), [&](const auto &q) {
          return q.id == candidate.id && q.title == candidate.title;
        });
        if (overlaps && !exists) mark.quickFixes.push_back(candidate);
      }
      out.diagnostics << mark;
      if (mark.metadata)
        ++metadataIssues;
      else if (isLint) {
        if (mark.error)
          ++errors;
      } else if (mark.error)
        ++errors;
      else if (mark.warning)
        ++scriptWarnings;
      else if (d.code == DiagnosticCode::CursorRuntime)
        ++cursorWarnings;
      else if (d.code == DiagnosticCode::PreparedRuntime)
        ++preparedWarnings;
      else if (d.code == DiagnosticCode::DynamicSqlRuntime)
        ++dynamicWarnings;
      else
        ++unsupported;
    }
    if (errors)
      out.status = quesail::trText(QString("%1 处本地错误")).arg(errors);
    else if (metadataIssues)
      out.status = quesail::trText(QString("%1 处元数据提示")).arg(metadataIssues);
    else if (unsupported)
      out.status = quesail::trText(QStringLiteral("部分语法未覆盖"));
    else if (cursorWarnings)
      out.status = quesail::trText(QString("%1 处游标运行提示")).arg(cursorWarnings);
    else if (preparedWarnings)
      out.status = quesail::trText(QString("%1 处预处理语句运行提示")).arg(preparedWarnings);
    else if (dynamicWarnings)
      out.status = quesail::trText(QString("%1 处动态 SQL 提示")).arg(dynamicWarnings);
    else if (!scriptWarnings)
      out.status = quesail::trText(QStringLiteral("已覆盖语法未发现问题"));
    auto appendStatusPart = [&out](const QString &part) {
      if (part.isEmpty())
        return;
      if (!out.status.isEmpty())
        out.status += QStringLiteral(" · ");
      out.status += part;
    };
    if (errors && metadataIssues)
      appendStatusPart(quesail::trText(QString("%1 处对象提示")).arg(metadataIssues));
    if (cursorWarnings && (errors || metadataIssues || unsupported))
      appendStatusPart(quesail::trText(QString("%1 处游标运行提示")).arg(cursorWarnings));
    if (preparedWarnings && (errors || metadataIssues || unsupported || cursorWarnings))
      appendStatusPart(quesail::trText(QString("%1 处预处理语句运行提示")).arg(preparedWarnings));
    if (dynamicWarnings && (errors || metadataIssues || unsupported || cursorWarnings || preparedWarnings))
      appendStatusPart(quesail::trText(QString("%1 处动态 SQL 提示")).arg(dynamicWarnings));
    if (scriptWarnings)
      appendStatusPart(quesail::trText(QString("%1 处脚本警告")).arg(scriptWarnings));
    if (limited)
      appendStatusPart(quesail::trText(QStringLiteral("检查未完成（上限）")));
    if (!snapshot)
      appendStatusPart(quesail::trText(QStringLiteral("元数据未同步（表/字段未校验）")));
    else if (!snapshot->verified)
      appendStatusPart(quesail::trText(QStringLiteral("表/字段未校验（缓存待验证）")));
    else if (!snapshot->usable())
      appendStatusPart(quesail::trText(QStringLiteral("表/字段未校验（元数据已失效）")));
    else if (metadataUsed)
      appendStatusPart(quesail::trText(
          snapshot->tablesComplete && snapshot->columnsComplete && snapshot->routinesComplete
              ? QStringLiteral("元数据有效")
              : QStringLiteral("元数据部分完成")));
    else
      appendStatusPart(quesail::trText(
          procedural     ? QStringLiteral("过程作用域已检查")
          : declarations ? QStringLiteral("脚本声明上下文已检查")
                         : QStringLiteral("本批仅语法检查")));
    if (metadataTableOnly)
      appendStatusPart(quesail::trText(QStringLiteral("部分语句仅核对表名（中文标点待修正）")));

  } catch (const std::exception &) {
    out.status = quesail::trText(QStringLiteral("本地检查未完成"));
  }
  return out;
}
SqlDiagnosticController::SqlDiagnosticController(
    std::function<QString()> source, QObject *parent)
    : QObject(parent), source_(std::move(source)) {
  qRegisterMetaType<SqlCheckResult>();
  timer_.setSingleShot(true);
  timer_.setInterval(350);
  connect(&timer_, &QTimer::timeout, this, &SqlDiagnosticController::launch);
  expiry_.setSingleShot(true);
  expiry_.setTimerType(Qt::PreciseTimer);
  connect(&expiry_, &QTimer::timeout, this, [this] {
    scheduleExpiry();
    invalidate();
  });
}
SqlDiagnosticController::~SqlDiagnosticController() {
  if (cancel_)
    cancel_->store(true);
}
void SqlDiagnosticController::setContext(quesail::DatabaseKind kind,
                                         const QString &database,
                                         const QString &schema,
                                         bool calciteExtensions, quesail::sql::compiler::ServerVersionOptions versions) {
  const bool sameScope=kind_==kind && database_==database && schema_==schema &&
                       serverVersions_.iotdbTable == versions.iotdbTable &&
                       serverVersions_.queryEngine == versions.queryEngine;
  if (sameScope && calciteExtensions_ == calciteExtensions && serverVersions_ == versions)
    return;
  if (!sameScope) {
    snapshot_.reset();
    related_.clear();
    expiry_.stop();
  }
  kind_ = kind;
  database_ = database;
  schema_ = schema;
  calciteExtensions_=calciteExtensions;
  serverVersions_ = versions;
  waiting_ = false;
  invalidate();
}
void SqlDiagnosticController::setSuspended(bool suspended) {
  if (suspended_ == suspended)
    return;
  suspended_ = suspended;
  waiting_ = false;
  invalidate();
}
void SqlDiagnosticController::setQuerySafetyPolicy(const quesail::QuerySafetyPolicy& policy) {
  safety_ = policy;
  waiting_ = false;
  invalidate();
}
void SqlDiagnosticController::setStaticLintEnabled(bool enabled) {
  if (staticLintEnabled_ == enabled)
    return;
  staticLintEnabled_ = enabled;
  waiting_ = false;
  invalidate();
}
void SqlDiagnosticController::setDisabledLintRules(const QStringList &rules) {
  QStringList normalized;
  for (const QString &r : rules) {
    const QString trimmed = r.trimmed();
    if (!trimmed.isEmpty() && !normalized.contains(trimmed))
      normalized.append(trimmed);
  }
  if (disabledLintRules_ == normalized)
    return;
  disabledLintRules_ = std::move(normalized);
  waiting_ = false;
  invalidate();
}
void SqlDiagnosticController::setLintRuleConfigJson(const QString &json) {
  const QString trimmed = json.trimmed();
  if (lintRuleConfigJson_ == trimmed)
    return;
  lintRuleConfigJson_ = trimmed;
  waiting_ = false;
  invalidate();
}
void SqlDiagnosticController::setDocumentSnapshotProvider(std::function<SqlDocumentSnapshotPtr()> provider) { snapshotProvider_ = std::move(provider); }
void SqlDiagnosticController::setQueryGraph(std::shared_ptr<quesail::sql::optimizer::SqlQueryGraph> graph) { queryGraph_ = std::move(graph); }
void SqlDiagnosticController::invalidate() {
  ++revision_;
  if (cancel_)
    cancel_->store(true);
  if (suspended_) {
    timer_.stop();
    waiting_ = false;
    emit updated({{}, quesail::trText(QStringLiteral("大文件模式"))});
    return;
  }
  if (kind_ == quesail::DatabaseKind::Unknown) {
    timer_.stop();
    waiting_ = false;
    emit updated({{}, quesail::trText(QStringLiteral("未选择检查方言"))});
    return;
  }
  if (!waiting_) {
    waiting_ = true;
    emit updated({{}, quesail::trText(QStringLiteral("等待检查…"))});
  }
  timer_.start(350);
}
void SqlDiagnosticController::launch() {
  if (suspended_ || running_ || kind_ == quesail::DatabaseKind::Unknown)
    return;
  auto *task = new CheckTask;
  task->docSnapshot = snapshotProvider_ ? snapshotProvider_() : SqlDocumentSnapshotPtr{};
  task->source = task->docSnapshot ? task->docSnapshot->text() : source_();
  task->kind = kind_;
  task->calciteExtensions=calciteExtensions_;
  task->versions = quesail::compilerVersionsWithMetadata(serverVersions_, kind_, database_, snapshot_);
  task->database = database_;
  task->schema = schema_;
  task->revision = revision_;
  task->cancel = std::make_shared<std::atomic_bool>(false);
  task->queryGraph = queryGraph_;
  task->snapshot = snapshot_;
  task->related = related_;
  task->safety = safety_;
  task->staticLint = staticLintEnabled_;
  task->disabledLintRules = disabledLintRules_;
  task->lintRuleConfigJson = lintRuleConfigJson_;
  task->sessionLanguageState = sessionLanguageState_;
  connect(
      task, &CheckTask::checked, this,
      [this](quint64 revision, const SqlCheckResult &result) {
        running_ = false;
        waiting_ = false;
        if (revision == revision_)
          emit updated(result);
        else if (!suspended_ && !timer_.isActive() && kind_ != quesail::DatabaseKind::Unknown)
          timer_.start(0);
      },
      Qt::QueuedConnection);
  // Never queue unbounded source copies; retry after a slot becomes available.
  cancel_ = task->cancel;
  running_ = true;
  if (!checkPool().tryStart(task)) {
    running_ = false;
    delete task;
    timer_.start(100);
  }
}
void SqlDiagnosticController::setMetadataSnapshot(
    quesail::MetadataSnapshotPtr snapshot, QVector<quesail::MetadataSnapshotPtr> related) {
  if (!snapshot || !quesail::supportsRelatedMetadata(kind_)) related.clear();
  else related.erase(std::remove_if(related.begin(), related.end(), [&](const auto &c) {
    const bool sameDbSys = c && c->database == snapshot->database && c->isSystemSchemaSnapshot() &&
                           c->schema.compare(snapshot->schema, Qt::CaseInsensitive) != 0;
    return !c || c->invalidated || c->driver != kind_ || (c->database == snapshot->database && !sameDbSys) ||
           c->profileId != snapshot->profileId || c->identity != snapshot->identity;
  }), related.end());
  if (snapshot_ == snapshot && related_ == related) return;
  snapshot_ = std::move(snapshot);
  related_ = std::move(related);
  scheduleExpiry();
  invalidate();
}
void SqlDiagnosticController::scheduleExpiry() {
  expiry_.stop();
  const auto now = QDateTime::currentMSecsSinceEpoch();
  if (!snapshot_ || !snapshot_->usable(now)) return;
  // A USE or qualified cross-DB name can depend on an older peer snapshot.
  auto soonest = snapshot_->refreshedMs + snapshot_->effectiveTtlMs();
  for (const auto &peer : related_)
    if (peer && peer->usable(now)) soonest = std::min(soonest, peer->refreshedMs + peer->effectiveTtlMs());
  const auto remaining = std::max<qint64>(1000, std::min<qint64>(soonest - now, 0x7fffffffLL));
  expiry_.start(int(remaining));
}

int SqlDiagnosticController::computeMaxSqlParenNestingDepth(const QString &sql, int stopAtDepth, bool backslashEscape) {
  int depth = 0;
  int maxDepth = 0;
  bool inSingle = false;
  bool inDouble = false;
  bool inBacktick = false;
  bool inLineComment = false;
  bool inBlockComment = false;
  const int n = sql.size();
  for (int i = 0; i < n; ++i) {
    const QChar ch = sql.at(i);
    const QChar next = (i + 1 < n) ? sql.at(i + 1) : QChar();
    if (inLineComment) {
      if (ch == QLatin1Char('\n') || ch == QLatin1Char('\r'))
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
      if (backslashEscape && ch == QLatin1Char('\\') && i + 1 < n) {
        ++i;
      } else if (ch == QLatin1Char('\'')) {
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
    if (inBacktick) {
      if (ch == QLatin1Char('`')) {
        if (next == QLatin1Char('`'))
          ++i;
        else
          inBacktick = false;
      }
      continue;
    }
    if (ch == QLatin1Char('\'')) inSingle = true;
    else if (ch == QLatin1Char('"')) inDouble = true;
    else if (ch == QLatin1Char('`')) inBacktick = true;
    else if ((ch == QLatin1Char('-') && next == QLatin1Char('-')) || ch == QLatin1Char('#')) { inLineComment = true; if (ch == QLatin1Char('-')) ++i; }
    else if (ch == QLatin1Char('/') && next == QLatin1Char('*')) { inBlockComment = true; ++i; }
    else if (ch == QLatin1Char('(')) {
      if (++depth > maxDepth && (maxDepth = depth) && stopAtDepth > 0 && maxDepth >= stopAtDepth) return maxDepth;
    } else if (ch == QLatin1Char(')') && depth > 0) --depth;
  }
  return maxDepth;
}
void SqlDiagnosticController::setSessionLanguageState(const quesail::SessionLanguageState &state) {
  if (sessionLanguageState_ == state) return;
  sessionLanguageState_ = state;
  invalidate();
}

#include "editor_diagnostics.moc"
