#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/operation_timing.hpp"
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
#include "editor_lsp_completion_bridge.hpp"
#include "editor_v16_live_bridge.hpp"
#include "nosql_editor_completion.hpp"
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
  sc::AutoTableAliasMode autoTableAlias = sc::AutoTableAliasMode::Off;
  sc::TableAliasStyle tableAliasStyle = sc::TableAliasStyle::Initials;
  bool tableAliasUseAs = false;
  bool tableAliasUppercase = false;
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
signals:
  void completed(const EditorCompletionResult &);
};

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
  if (quesail::isMongoFamily(kind) || quesail::isGraphDatabase(kind)) {
    if (auto noSql = quesail::completeNoSqlQuery(kind, text, cursor, metadata)) { noSql->explicitRequest = result.explicitRequest; emit completed(*noSql); return; } }
  if (quesail::isRedisFamily(kind)) {
    quesail::editor_bridge::fillRedisCompletions(text, cursor, recentInputLength, redisKeys, result);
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
            {"updateIndexMapping", "keyword", "更新字段映射"}, {"deleteIndex", "keyword", "删除索引"}, {"clearIndex", "keyword", "清空索引数据"},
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
    quesail::appendSearchMappingFieldCompletions(text, prefix, tokenBegin, tokenEnd, hasOpeningQuote, hasClosingQuote, metadata, result);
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
    quesail::editor_bridge::CompletionRequestParams params;
    params.kind = kind;
    params.profile = profile;
    params.calciteExtensions = calciteExtensions;
    params.qualifyColumnsWithAlias = qualifyColumnsWithAlias;
    params.autoTableAlias = autoTableAlias;
    params.tableAliasStyle = tableAliasStyle;
    params.tableAliasUseAs = tableAliasUseAs;
    params.tableAliasUppercase = tableAliasUppercase;
    params.suggestSequenceNames = suggestSequenceNames;
    params.explicitRequest = result.explicitRequest;
    params.keywordCase = keywordCase;
    params.versions = versions;
    params.activation = activation;
    params.cancel = cancel;
    sc::CompletionOptions options = quesail::editor_bridge::buildCompilerCompletionOptions(params);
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
    const QString effectiveDb = (metadata && !metadata->caseSensitive &&
                                 metadata->database.compare(database, Qt::CaseInsensitive) == 0)
                                    ? metadata->database
                                    : database;
    sc::NameResolutionContext context{effectiveDb.toStdString(),
                                      schema.toStdString(), dialect};
    if (context.schema.empty() && metadata && metadata->driver == kind && metadata->database == effectiveDb && metadata->usable())
      context.schema = quesail::effectiveCompletionSchema(*metadata).toStdString();
    auto analysis = quesail::completionParameterSql(kind, bytes.toStdString(), std::size_t(byteCursor));
    if (!analysis) {
      result.status = quesail::trText(QStringLiteral("参数名称内不补全 SQL"));
      emit completed(result);
      return;
    }
    if (cachedCst && cachedCstSource == *analysis) { options.cachedCst = cachedCst; options.cachedCstRoot = cachedCst; options.cachedCstSource = cachedCstSource; }
    auto completed = sc::completeSql(dialect, std::move(*analysis), std::size_t(byteCursor), hasMetadata ? &catalog : nullptr, context, options);
    quesail::desktop::augmentDesktopCompletionsV16(
        dialect, options.language.extension,
        std::string_view(bytes.constData(), std::size_t(bytes.size())),
        std::size_t(byteCursor), hasMetadata ? &catalog : nullptr, context, completed);
    std::unordered_map<std::size_t, int> positions{{0, 0}};
    const auto documentPosition = [&](std::size_t offset) {
      if (useDocSnap)
        return docSnapshot->utf16OffsetForByte(offset);
      auto [entry, inserted] = positions.try_emplace(offset);
      if (inserted)
        entry->second = quesail::ui::editorLength({bytes.constData(), offset});
      return entry->second;
    };
    const bool star = activation == SqlCompletionController::Activation::ProjectionStar;
    quesail::editor_bridge::mapCompilerCompletionResult(
        completed, std::size_t(bytes.size()), std::size_t(byteCursor), star,
        documentPosition, result);
    const auto range = completed.replacement;
    if (!star && kind == quesail::DatabaseKind::Oracle && range.end == std::size_t(byteCursor) &&
        !completed.projectionAliasSites.empty() && !options.language.shouldStop())
      quesail::editor_bridge::addProjectionAliasChoices(completed, bytes, text, cursor, int(options.maxItems), result);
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
            quesail::editor_bridge::appendFederatedCatalogItems(
                kind, text, cursor, metadata, related, options, path->qualifiers, begin, end, result);
        }
      }
      if (!qualified)
        quesail::editor_bridge::mergeKeywordAdditions(kind, text, begin, end, cursor, int(options.maxItems), result);
    }
    if (!star && completed.statementAbbreviation && completed.diagnostics.empty() &&
        !completed.suppressed && !abbreviations.isEmpty() && !options.language.shouldStop() &&
        result.items.size() < int(options.maxItems) && range.end == std::size_t(byteCursor) &&
        range.begin < range.end && range.end - range.begin <= 32) {
      quesail::editor_bridge::applyStatementAbbreviation(
          kind, versions, text, cursor, documentPosition(range.begin), abbreviations, int(options.maxItems), result);
    }
    result.status = quesail::editor_bridge::completionStatusText(completed, hasMetadata, metadata);
    result.canUseMetadataRefresh = !completed.suppressed && !completed.metadataFresh;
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
      out = quesail::editor_bridge::mapSignatureHelpResult(raw, bytes);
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
  if (metadata) {
    const bool dbMatch = metadata->database == database_ ||
                         (!metadata->caseSensitive &&
                          metadata->database.compare(database_, Qt::CaseInsensitive) == 0);
    if (!matchesDriver(*metadata) || !dbMatch) {
      quesail::recordMetadataTraceEvent(
          QStringLiteral("metadata.snapshot_rejected"),
          QStringLiteral("completion db=%1/%2 schema=%3/%4")
              .arg(metadata->database, database_, metadata->schema, schema_));
      metadata.reset();
    }
  }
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
void SqlCompletionController::setAutoTableAliasOptions(quesail::sql::compiler::AutoTableAliasMode mode,
                                                       quesail::sql::compiler::TableAliasStyle style,
                                                       bool useAs,
                                                       bool uppercase) {
  if (autoTableAliasMode_ == mode && tableAliasStyle_ == style &&
      tableAliasUseAs_ == useAs && tableAliasUppercase_ == uppercase) return;
  autoTableAliasMode_ = mode;
  tableAliasStyle_ = style;
  tableAliasUseAs_ = useAs;
  tableAliasUppercase_ = uppercase;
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
  return quesail::editor_bridge::isInsideCteColumnList(sql, cursorOffset);
}

QString SqlCompletionController::normalizeCteColumnInsertText(const QString &sql, int cursorOffset,
                                                              const QString &insertText,
                                                              const QString &itemKind) {
  return quesail::editor_bridge::normalizeCteColumnInsertText(sql, cursorOffset, insertText, itemKind);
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
  if (scriptIncludeProvider_) {
    static const QRegularExpression incRe(
        QStringLiteral(R"((?:(?:^|\n)[ \t]*(?:@include|SOURCE|\\\.|\\ir?|@@?)[ \t]+|\{\{\s*file\s*:\s*)([^\n{}";]*)$)"),
        QRegularExpression::CaseInsensitiveOption);
    const QString before = snapshot.first.left(snapshot.second);
    const auto incMatch = incRe.match(before);
    if (incMatch.hasMatch()) {
      const QString prefixRaw = incMatch.captured(1);
      const bool inlineTpl = incMatch.captured(0).contains(QStringLiteral("{{"));
      const QString trimmedPrefix = prefixRaw.trimmed();
      const QString lineStart = incMatch.captured(0).trimmed();
      const bool isBareAt = lineStart.startsWith(QLatin1Char('@')) &&
                            !lineStart.startsWith(QStringLiteral("@include"), Qt::CaseInsensitive) &&
                            !lineStart.startsWith(QStringLiteral("@@"));
      if (!isBareAt || activation_ == Activation::Manual || trimmedPrefix.contains(QLatin1Char('/')) ||
          trimmedPrefix.contains(QLatin1Char('.'))) {
        EditorCompletionResult result;
        result.status = quesail::trText(QStringLiteral("脚本引用补全"));
        result.explicitRequest = activation_ == Activation::Manual;
        const int targetBegin = int(incMatch.capturedStart(1));
        const int targetEnd = snapshot.second;
        const QString needle = trimmedPrefix.toLower();
        const QStringList files = scriptIncludeProvider_();
        for (const QString &rel : files) {
          if (!needle.isEmpty() && !rel.toLower().contains(needle)) continue;
          EditorCompletionItem item;
          item.label = rel;
          item.kind = QStringLiteral("file");
          item.detail = quesail::trText(QStringLiteral("SQL 脚本"));
          QString ins = (rel.contains(QLatin1Char(' ')) && !inlineTpl)
              ? QStringLiteral("\"%1\"").arg(rel) : rel;
          if (inlineTpl && !snapshot.first.mid(snapshot.second, 2).startsWith(QStringLiteral("}}")))
            ins += QStringLiteral("}}");
          item.insertText = ins;
          item.begin = targetBegin;
          item.end = targetEnd;
          item.cursor = int(ins.size());
          result.items << item;
          if (result.items.size() >= 128) break;
        }
        if (!result.items.isEmpty() || activation_ == Activation::Manual || inlineTpl ||
            lineStart.startsWith(QStringLiteral("@include"), Qt::CaseInsensitive) ||
            lineStart.startsWith(QStringLiteral("\\i")) || lineStart.startsWith(QStringLiteral("\\.")) ||
            lineStart.startsWith(QStringLiteral("SOURCE"), Qt::CaseInsensitive)) {
          completionSlots.release(); requested_ = false; emit ready(result); return;
        }
      }
    }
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
  task->autoTableAlias = autoTableAliasMode_; task->tableAliasStyle = tableAliasStyle_;
  task->tableAliasUseAs = tableAliasUseAs_; task->tableAliasUppercase = tableAliasUppercase_;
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
