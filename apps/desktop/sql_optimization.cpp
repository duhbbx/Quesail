#include "quesail/operation_timing.hpp"
#include "quesail/i18n.hpp"
#include "quesail/database_sql.hpp"
#include "sql_optimization.hpp"
#include "sql_smart_advisor_panel.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "quesail/local_store.hpp"
#include "quesail/query_plan.hpp"
#include "quesail/sql/compiler/doc_printer.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/optimizer/equivalence_verifier.hpp"
#include "quesail/sql/optimizer/explain_feedback.hpp"
#include "quesail/sql/optimizer/ir_rel_to_sql.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/plan_compare.hpp"
#include "quesail/sql/optimizer/plan_sql.hpp"
#include "quesail/sql/optimizer/virtual_index_advisor.hpp"
#include <QApplication>
#include <QClipboard>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include "message_dialog.hpp"
#include <QPalette>
#include <QRunnable>
#include <QSaveFile>
#include <QSemaphore>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStandardItemModel>
#include "quesail/sql/compiler/worker_stack.hpp"
#include <QThreadPool>
#include <QVBoxLayout>
#include <algorithm>
#include <atomic>
#include <cmath>
Q_DECLARE_METATYPE(quesail::sql::optimizer::OptimizationResult)
Q_DECLARE_METATYPE(quesail::sql::optimizer::MemoryStatistics)
Q_DECLARE_METATYPE(quesail::sql::optimizer::SmartAdvisorReport)
Q_DECLARE_METATYPE(quesail::LiveExplainResponse)
namespace {
namespace sc = quesail::sql::compiler;
namespace opt = quesail::sql::optimizer;
QSemaphore optimizationSlots(4);
QThreadPool &pool() {
  static QThreadPool p;
  static const bool initialized = [] {
    p.setMaxThreadCount(2);
    p.setStackSize(quesail::sql::compiler::workerStackBytes);
    p.setExpiryTimeout(10000);
    return true;
  }();
  Q_UNUSED(initialized);
  return p;
}
QString name(const std::string &s) { return QString::fromStdString(s); }
QJsonObject tableJson(const opt::TableStatistics &t) {
  return {{"database", name(t.database)},
          {"schema", name(t.schema)},
          {"name", name(t.name)},
          {"rows", t.rows},
          {"rowBytes", t.averageRowBytes}};
}
opt::MemoryStatistics readManual(const QString &path, const QString &key) {
  opt::MemoryStatistics stats;
  if (path.isEmpty() || key.isEmpty())
    return stats;
  quesail::LocalStore store(path);
  const auto bytes = store.document(key);
  if (!bytes)
    return stats;
  if (bytes->size() > 256 * 1024)
    throw std::runtime_error("本地统计配置超过 256 KiB");
  const auto document = QJsonDocument::fromJson(*bytes);
  if (!document.isObject())
    throw std::runtime_error("本地统计配置格式不正确");
  const auto root = document.object();
  if (root["version"].toInt() != 1)
    throw std::runtime_error("本地统计配置版本不支持");
  const auto tables = root["tables"].toArray();
  if (tables.size() > 256)
    throw std::runtime_error("本地手工统计超过 256 张表");
  for (const auto &v : tables) {
    const auto o = v.toObject();
    opt::TableStatistics t;
    t.database = o["database"].toString().toStdString();
    t.schema = o["schema"].toString().toStdString();
    t.name = o["name"].toString().toStdString();
    t.rows = o["rows"].toDouble(-1);
    t.averageRowBytes = o["rowBytes"].toDouble(-1);
    t.source = opt::StatisticsSource::Manual;
    t.provenance = "用户在本地配置的表行数/平均行宽";
    if (t.name.empty() || !std::isfinite(t.rows) || t.rows < 0 ||
        t.rows > 1e15 || !std::isfinite(t.averageRowBytes) ||
        t.averageRowBytes <= 0 || t.averageRowBytes > 1e9)
      throw std::runtime_error("本地手工统计数值无效");
    stats.tables.push_back(std::move(t));
  }
  return stats;
}
struct Request {
  sc::Dialect dialect;
  sc::NameResolutionContext context;
  QString sql, storePath, cacheKey;
  quesail::MetadataSnapshotPtr metadata;
  opt::MemoryStatistics manual;
  opt::PlannerOptions options;
  sc::FormatStyle formatting;
  quesail::DatabaseKind kind = quesail::DatabaseKind::Unknown;
  sc::ServerVersionOptions versions;
  std::optional<quesail::ConnectionProfile> liveProfile;
  std::optional<opt::LiveExplainPlan> liveExplain;
  bool load = false, save = false, calciteSyntax = false;
};
class LiveExplainTask final : public QObject, public QRunnable {
  Q_OBJECT
public:
  quesail::LiveExplainRequest request;
  std::shared_ptr<std::atomic_bool> cancel =
      std::make_shared<std::atomic_bool>(false);
  void run() override {
    quesail::LiveExplainResponse resp;
    try {
      resp = quesail::runLiveExplainForCalibration(request, cancel);
    } catch (const std::exception &e) {
      resp.error = QString::fromUtf8(e.what());
    } catch (...) {
      resp.error = quesail::trText(QStringLiteral("执行实库 EXPLAIN 时发生未知异常"));
    }
    emit finished(resp);
  }
signals:
  void finished(const quesail::LiveExplainResponse &);
};
class Task final : public QObject, public QRunnable {
  Q_OBJECT
public:
  Request request;
  std::shared_ptr<std::atomic_bool> cancel =
      std::make_shared<std::atomic_bool>(false);
  void run() override {
    const quesail::OperationTimer timing(quesail::TimedOperation::SqlOptimize);
    opt::OptimizationResult result;
    auto stats = request.manual;
    QString planSql, planSqlError;
    QStringList indexAdviceItems, indexAdviceDdls;
    int planEquivStatus = -1;
    QString planEquivSummary;
    opt::SmartAdvisorReport smartReport;
    try {
      if (request.load && !request.save)
        stats = readManual(request.storePath, request.cacheKey);
      if (request.save) {
        QJsonArray tables;
        for (const auto &t : stats.tables)
          tables.append(tableJson(t));
        const auto bytes =
            QJsonDocument(QJsonObject{{"version", 1}, {"tables", tables}})
                .toJson(QJsonDocument::Compact);
        if (bytes.size() > 256 * 1024)
          throw std::runtime_error("手工统计超过 256 KiB");
        if (cancel->load())
          throw std::runtime_error("操作已取消");
        quesail::LocalStore store(request.storePath);
        store.putDocument(request.cacheKey, bytes);
      }
      auto combined = stats;
      if (request.metadata && request.metadata->usable() &&
          request.metadata->statistics &&
          request.metadata->statistics->refreshedMs <=
              QDateTime::currentMSecsSinceEpoch() &&
          QDateTime::currentMSecsSinceEpoch() -
                  request.metadata->statistics->refreshedMs <
              quesail::MetadataSnapshot::ttlMs) {
        combined.tables = request.metadata->statistics->tables;
        for (const auto &manual : stats.tables) {
          auto found = std::find_if(combined.tables.begin(),
                                    combined.tables.end(), [&](const auto &t) {
                                      return t.database == manual.database &&
                                             t.schema == manual.schema &&
                                             t.name == manual.name;
                                    });
          if (found == combined.tables.end())
            combined.tables.push_back(manual);
          else {
            found->rows = manual.rows;
            found->averageRowBytes = manual.averageRowBytes;
            found->rowBytesAssumed = false;
            found->source = opt::StatisticsSource::Manual;
            found->provenance = "手工行数/行宽，索引与列分布来自当前目录缓存";
            for (auto &col : found->columns)
              if (col.distinct)
                col.distinct = std::min(*col.distinct, found->rows);
          }
        }
      }
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::milliseconds(10000);
      sc::LanguageOptions language;
      language.setServerVersions(request.versions);
      language.extension = quesail::compilerExtensionFor(request.kind);
      language.calciteExtensions=request.calciteSyntax;
      language.limits.sourceBytes = 512 * 1024;
      language.shouldStop = [flag = cancel, deadline] {
        return flag->load() || std::chrono::steady_clock::now() > deadline;
      };
      request.options.shouldStop = language.shouldStop;
      quesail::MetadataCatalog catalog(request.metadata);
      auto c = sc::compile(request.dialect, request.sql.toUtf8().toStdString(),
                           language, request.metadata ? &catalog : nullptr,
                           request.context);
      if (!c->ok())
        result.diagnostics = c->diagnostics;
      else {
        result = opt::optimize(c->model, &combined, request.options);
        const sc::DialectProfile planProfile{request.dialect, quesail::compilerExtensionFor(request.kind)};
        if (result.ok() && opt::supportsPlanSqlGeneration(planProfile)) {
          sc::GenerationOptions generation;
          generation.maxBytes=256*1024;
          generation.shouldStop=language.shouldStop;
          auto preview = opt::generatePlanSql(result, planProfile, generation);
          bool flatValid = preview.ok() && !preview.sql.empty();
          if (flatValid) {
            auto checkFlat = sc::compile(request.dialect, preview.sql, language,
                                         request.metadata ? &catalog : nullptr, request.context);
            flatValid = checkFlat && checkFlat->ok();
          }
          if (!flatValid)
            preview = opt::generatePlanSql(result, planProfile, generation, opt::PlanSqlStyle::CanonicalSubquery);
          if (preview.ok()) {
            sc::FormatOptions format;
            format.language=language;
            format.language.calciteExtensions=false;
            format.language.limits.sourceBytes=generation.maxBytes;
            format.maxOutputBytes=generation.maxBytes;
            format.shouldStop=language.shouldStop;
            auto formatted = quesail::sql::cst::formatSqlPreferred(request.dialect, preview.sql, request.formatting, format);
            if (formatted.ok() && formatted.syntaxSupported) {
              planSql=name(formatted.sql);
            } else {
              auto docComp = sc::compile(request.dialect, preview.sql, language,
                                         request.metadata ? &catalog : nullptr, request.context);
              const std::string docSql = (docComp && docComp->ok())
                  ? sc::printQueryWithDocIr(docComp->model, planProfile)
                  : std::string{};
              if (!docSql.empty()) planSql = name(docSql);
              else planSqlError="计划 SQL 未通过当前服务器语法校验";
            }
          } else {
            planSqlError=name(preview.diagnostics.front().message);
          }
        }
        if (result.ok() && request.metadata) {
          opt::VirtualIndexBudget budget;
          budget.maxIndexes = 3;
          const auto idxReport = opt::recommendVirtualIndexes(
              planProfile, catalog, {{request.sql.toUtf8().toStdString(), 1.0}},
              budget, request.options);
          for (const auto &rec : idxReport.recommendations) {
            const int pct = static_cast<int>(std::round(rec.benefitRatio * 100.0));
            indexAdviceItems.push_back(
                quesail::trText(QStringLiteral("[虚拟索引建议] 预估降本 %1% · %2\n%3"))
                    .arg(pct)
                    .arg(name(rec.rationale), name(rec.createIndexDdl)));
            indexAdviceDdls.push_back(name(rec.createIndexDdl));
          }
        }
        if (result.ok() && !planSql.isEmpty()) {
          opt::EquivalenceOptions eqOpts;
          eqOpts.rowsPerTable = 12;
          eqOpts.limits.binaryTextComparison = true;
          eqOpts.names = request.context;
          eqOpts.sourceOptions = language;
          eqOpts.targetOptions = language;
          const auto verdict = opt::verifySqlEquivalence(
              request.dialect, request.sql.toUtf8().toStdString(),
              request.dialect, planSql.toUtf8().toStdString(),
              request.metadata ? &catalog : nullptr, eqOpts);
          planEquivStatus = static_cast<int>(verdict.status);
          if (verdict.counterexample) {
            planEquivSummary = name(verdict.counterexample->reason);
          }
        }
      }
      const sc::DialectProfile advisorProfile{request.dialect, quesail::compilerExtensionFor(request.kind)};
      if (!cancel->load()) {
        opt::SmartAdvisorRequest advisorReq;
        advisorReq.profile = advisorProfile;
        advisorReq.sql = request.sql.toUtf8().toStdString();
        advisorReq.catalog = request.metadata ? &catalog : nullptr;
        advisorReq.names = request.context;
        advisorReq.liveExplain = request.liveExplain;
        advisorReq.localPlan = result.best.root ? &result.best : nullptr;
        advisorReq.indexBudget.maxIndexes = 5;
        advisorReq.plannerOptions = request.options;
        advisorReq.verifyEquivalence = true;
        smartReport = opt::analyzeSqlWithAdvisor(advisorReq);
      }
    } catch (const std::exception &e) {
      result.diagnostics.push_back(
          {sc::DiagnosticCode::InvalidQueryShape, {}, e.what()});
    } catch (...) {
      result.diagnostics.push_back(
          {sc::DiagnosticCode::InvalidQueryShape, {}, quesail::trText(QStringLiteral("未知内部异常")).toStdString()});
    }
    emit completed(result, stats, planSql, planSqlError, indexAdviceItems,
                   indexAdviceDdls, planEquivStatus, planEquivSummary, smartReport);
    optimizationSlots.release();
  }
signals:
  void completed(const opt::OptimizationResult &,
                 const opt::MemoryStatistics &, const QString &planSql,
                 const QString &planSqlError,
                 const QStringList &indexAdviceItems,
                 const QStringList &indexAdviceDdls,
                 int planEquivStatus,
                 const QString &planEquivSummary,
                 const opt::SmartAdvisorReport &smartReport);
};
class Dialog final : public quesail::ui::Dialog {
  Request base;
  SqlEditor *source;
  QLabel *status;
  quesail::ui::Button *analyze, *cancel, *save, *copy, *exportReport;
  quesail::ui::NumberInput *rows, *memory, *milliseconds;
  QCheckBox *pushdown, *commute, *associate, *heuristic;
  QCheckBox *calciteSyntax=nullptr;
  QTreeWidget *best, *baseline;
  QListWidget *advice, *rules;
  QStandardItemModel *statistics;
  QPlainTextEdit *report;
  SqlReadOnlyView *planSql=nullptr;
  QLabel *planEquivBadge = nullptr;
  quesail::ui::Button *applyPlanSql = nullptr;
  quesail::ui::Button *copyVirtualIndexDdl = nullptr;
  QString lastPlanSql_;
  QPlainTextEdit *liveExplainInput = nullptr;
  QPlainTextEdit *calibrationDiffView = nullptr;
  quesail::ui::Button *runLiveCalibrateBtn = nullptr;
  QCheckBox *liveAnalyzeBox = nullptr;
  quesail::ui::Button *compareLiveBtn = nullptr;
  quesail::ui::Button *applyLiveFeedbackBtn = nullptr;
  quesail::ui::Button *clearLiveFeedbackBtn = nullptr;
  QLabel *liveCompareStatus = nullptr;
  QListWidget *liveCompareFindings = nullptr;
  SqlSmartAdvisorPanel *smartAdvisorPanel = nullptr;
  std::optional<opt::LiveExplainPlan> lastLiveExplain_;
  opt::PhysicalPlan lastBestPlan;
  bool hasLastBestPlan = false;
  bool hasPreCalibration_ = false;
  double preCalibrationCost_ = 0.0;
  QString preCalibrationPlanSummary_;
  std::shared_ptr<std::atomic_bool> liveCancel_;
  std::shared_ptr<std::atomic_bool> active;
  std::uint64_t revision = 0;
  bool loaded = false;
  QByteArray reportBytes;
  std::vector<opt::TableStatistics> displayed;
  void configureEditor() {
    const auto kind=base.kind != quesail::DatabaseKind::Unknown ? base.kind : base.metadata?base.metadata->driver:
        base.dialect==sc::Dialect::PostgreSQL?quesail::DatabaseKind::PostgreSQL:
        quesail::databaseKindFromKey(QString::fromLatin1(sc::dialectName(base.dialect)));
    source->setDiagnosticContext(kind,name(base.context.database),name(base.context.schema),
                                 calciteSyntax && calciteSyntax->isChecked(),base.versions);
    source->setMetadataSnapshot(base.metadata);
  }
  void invalidate() {
    ++revision;
    if (active)
      active->store(true);
    active.reset();
    if (liveCancel_)
      liveCancel_->store(true);
    liveCancel_.reset();
    analyze->setEnabled(true);
    if (runLiveCalibrateBtn)
      runLiveCalibrateBtn->setEnabled(base.liveProfile.has_value());
    cancel->setEnabled(false);
    copy->setEnabled(false);
    exportReport->setEnabled(false);
    best->clear();
    baseline->clear();
    advice->clear();
    rules->clear();
    report->clear();
    loaded = false;
    hasLastBestPlan = false;
    lastBestPlan = {};
    if (compareLiveBtn)
      compareLiveBtn->setEnabled(false);
    if (applyLiveFeedbackBtn)
      applyLiveFeedbackBtn->setEnabled(false);
    lastLiveExplain_.reset();
    if (liveCompareFindings)
      liveCompareFindings->clear();
    if (liveCompareStatus)
      liveCompareStatus->setText("粘贴目标数据库 EXPLAIN 输出后点击「对比实库计划」。");
    if (planSql) {
      planSql->setSourceSql({});
      planSql->setPlaceholderText("分析后显示可生成的优化计划 SQL。");
    }
    lastPlanSql_.clear();
    if (applyPlanSql)
      applyPlanSql->setEnabled(false);
    if (copyVirtualIndexDdl)
      copyVirtualIndexDdl->setEnabled(false);
    if (planEquivBadge)
      planEquivBadge->clear();
    if (smartAdvisorPanel)
      smartAdvisorPanel->clearReport();
    reportBytes.clear();
    status->setText(
        "更改后请重新分析。成本为通用相对单位，缺少统计时使用假设值。");
  }
  QString summarizePlanTree(const opt::PhysicalPlan &plan) const {
    if (!plan.root || plan.root >= plan.nodes.size())
      return {};
    QStringList lines;
    std::function<void(opt::PlanId, int)> walk = [&](opt::PlanId id, int depth) {
      if (!id || id >= plan.nodes.size() || lines.size() >= 64)
        return;
      const auto &node = plan.nodes[id];
      const QString indent = QString(depth * 2, QLatin1Char(' '));
      lines.append(QStringLiteral("%1%2 (rows=%3, cost=%4)")
                       .arg(indent, name(opt::physicalKindName(node.kind)))
                       .arg(node.rows, 0, 'g', 6)
                       .arg(node.total.score(opt::CostWeights{}), 0, 'g', 6));
      for (const auto child : node.inputs)
        walk(child, depth + 1);
    };
    walk(plan.root, 0);
    return lines.join(QLatin1Char('\n'));
  }
  void capturePreCalibrationSnapshot() {
    if (!hasLastBestPlan || !lastBestPlan.root || lastBestPlan.root >= lastBestPlan.nodes.size()) {
      hasPreCalibration_ = false;
      preCalibrationCost_ = 0.0;
      preCalibrationPlanSummary_.clear();
      return;
    }
    hasPreCalibration_ = true;
    preCalibrationCost_ = lastBestPlan.nodes[lastBestPlan.root].total.score(opt::CostWeights{});
    preCalibrationPlanSummary_ = summarizePlanTree(lastBestPlan);
  }
  void renderCalibrationComparison(const opt::OptimizationResult &afterResult) {
    if (!calibrationDiffView || !hasPreCalibration_ || !afterResult.best.root)
      return;
    const double afterCost =
        afterResult.best.nodes[afterResult.best.root].total.score(afterResult.weights);
    const QString afterTree = summarizePlanTree(afterResult.best);
    const bool planChanged = (preCalibrationPlanSummary_ != afterTree);
    const QString text = quesail::trText(
        QStringLiteral("=== 校准前最优计划（相对成本 %1）===\n%2\n\n"
                       "=== 校准后最优计划（相对成本 %3 · 已校准 %4 个算子 · %5）===\n%6"))
        .arg(preCalibrationCost_, 0, 'g', 7)
        .arg(preCalibrationPlanSummary_.isEmpty() ? QStringLiteral("(none)") : preCalibrationPlanSummary_)
        .arg(afterCost, 0, 'g', 7)
        .arg(qulonglong(afterResult.feedbackCalibratedNodes))
        .arg(planChanged ? quesail::trText(QStringLiteral("计划结构已变化"))
                         : quesail::trText(QStringLiteral("计划结构未变化，成本已按实库基数更新")))
        .arg(afterTree);
    calibrationDiffView->setPlainText(text);
    calibrationDiffView->show();
  }
  void triggerLiveExplainCalibration() {
    if (!base.liveProfile.has_value() || !liveCompareStatus || !runLiveCalibrateBtn)
      return;
    const QString sqlText = source->toPlainText().trimmed();
    if (sqlText.isEmpty()) {
      liveCompareStatus->setText(quesail::trText(QStringLiteral("请先输入 SQL 查询语句。")));
      return;
    }
    if (liveCancel_)
      liveCancel_->store(true);
    static const int registeredLive = qRegisterMetaType<quesail::LiveExplainResponse>();
    Q_UNUSED(registeredLive);
    auto *task = new LiveExplainTask;
    task->request.profile = *base.liveProfile;
    task->request.sql = sqlText;
    task->request.schema = name(base.context.schema);
    task->request.analyze = liveAnalyzeBox ? liveAnalyzeBox->isChecked() : true;
    liveCancel_ = task->cancel;
    const auto flag = liveCancel_;
    const auto stamp = revision;
    connect(this, &QObject::destroyed, [flag] { flag->store(true); });
    connect(
        task, &LiveExplainTask::finished, this,
        [this, stamp](const quesail::LiveExplainResponse &resp) {
          if (stamp != revision)
            return;
          if (runLiveCalibrateBtn)
            runLiveCalibrateBtn->setEnabled(base.liveProfile.has_value());
          if (resp.cancelled) {
            if (liveCompareStatus)
              liveCompareStatus->setText(quesail::trText(QStringLiteral("实库 EXPLAIN 执行已取消。")));
            return;
          }
          if (!resp.ok) {
            if (liveCompareStatus)
              liveCompareStatus->setText(
                  quesail::trText(QStringLiteral("实库 EXPLAIN 失败：%1")).arg(resp.error));
            return;
          }
          if (liveExplainInput)
            liveExplainInput->setPlainText(resp.planText);
          if (!hasLastBestPlan || !lastBestPlan.root) {
            if (liveCompareStatus)
              liveCompareStatus->setText(quesail::trText(
                  QStringLiteral("已拉取实库 %1 计划（%2 ms）；请先运行本地分析后再对比校准。"))
                  .arg(resp.usedAnalyze ? QStringLiteral("EXPLAIN ANALYZE") : QStringLiteral("EXPLAIN"))
                  .arg(resp.elapsedMs));
            return;
          }
          compareLiveExplain();
          if (!lastLiveExplain_ || !lastLiveExplain_->parsed)
            return;
          capturePreCalibrationSnapshot();
          auto fb = opt::extractExplainFeedback(*lastLiveExplain_, &lastBestPlan);
          base.options.explainFeedback = std::move(fb);
          if (clearLiveFeedbackBtn)
            clearLiveFeedbackBtn->setEnabled(true);
          if (liveCompareStatus) {
            liveCompareStatus->setText(
                quesail::trText(QStringLiteral("已从实库 %1（%2 ms）校准 %3 张表并触发重算"))
                    .arg(resp.usedAnalyze ? QStringLiteral("EXPLAIN ANALYZE") : QStringLiteral("EXPLAIN"))
                    .arg(resp.elapsedMs)
                    .arg(qulonglong(base.options.explainFeedback->tables.size())));
          }
          start(false);
        },
        Qt::QueuedConnection);
    runLiveCalibrateBtn->setEnabled(false);
    liveCompareStatus->setText(quesail::trText(QStringLiteral("正在独立只读会话中执行实库 EXPLAIN")));
    pool().start(task);
  }
  void compareLiveExplain() {
    if (!liveCompareStatus || !liveCompareFindings || !liveExplainInput)
      return;
    liveCompareFindings->clear();
    if (!loaded || !hasLastBestPlan || !lastBestPlan.root) {
      liveCompareStatus->setText("请先运行本地 SQL 分析，再对比实库 EXPLAIN。");
      return;
    }
    const auto text = liveExplainInput->toPlainText().trimmed();
    if (text.isEmpty()) {
      liveCompareStatus->setText("请粘贴来自目标数据库的 EXPLAIN / EXPLAIN ANALYZE 输出。");
      return;
    }
    const auto livePlan =
        opt::parseLiveExplain(base.dialect, text.toUtf8().toStdString());
    if (!livePlan.parsed || livePlan.roots.empty()) {
      lastLiveExplain_.reset();
      if (applyLiveFeedbackBtn) applyLiveFeedbackBtn->setEnabled(false);
      liveCompareStatus->setText("未能解析该 EXPLAIN 输出；请确认粘贴了完整的 JSON 或文本计划。");
      return;
    }
    lastLiveExplain_ = livePlan;
    if (applyLiveFeedbackBtn) applyLiveFeedbackBtn->setEnabled(true);
    const auto cmp = opt::compareEstimatedAndLivePlan(lastBestPlan, livePlan);
    auto severityLabel = [](opt::PlanDiffSeverity s) -> QString {
      switch (s) {
      case opt::PlanDiffSeverity::Info:
        return quesail::trText(QStringLiteral("提示"));
      case opt::PlanDiffSeverity::Warning:
        return quesail::trText(QStringLiteral("警告"));
      case opt::PlanDiffSeverity::Critical:
        return quesail::trText(QStringLiteral("严重"));
      }
      return {};
    };
    auto diffKindLabel = [](opt::PlanDiffKind k) -> QString {
      switch (k) {
      case opt::PlanDiffKind::AccessPathMismatch:
        return quesail::trText(QStringLiteral("访问路径差异"));
      case opt::PlanDiffKind::CardinalityDrift:
        return quesail::trText(QStringLiteral("基数估计偏差"));
      case opt::PlanDiffKind::JoinAlgorithmMismatch:
        return quesail::trText(QStringLiteral("连接算法差异"));
      case opt::PlanDiffKind::MissingLiveIndexUsage:
        return quesail::trText(QStringLiteral("未命中索引"));
      }
      return {};
    };
    liveCompareStatus->setText(
        quesail::trText(QStringLiteral("%1 · 共 %2 项差异%3"))
            .arg(cmp.compatible
                     ? quesail::trText(QStringLiteral("本地估计与实库执行计划基本一致"))
                     : quesail::trText(QStringLiteral("检测到本地估计与实库执行存在差异")))
            .arg(qulonglong(cmp.findings.size()))
            .arg(cmp.summary.empty()
                     ? QString{}
                     : QStringLiteral(" · ") + QString::fromStdString(cmp.summary)));
    for (const auto &f : cmp.findings) {
      if (liveCompareFindings->count() >= 512)
        break;
      new QListWidgetItem(
          quesail::trText(QStringLiteral("[%1 · %2] %3\n本地：%4\n实库：%5\n建议：%6"))
              .arg(severityLabel(f.severity),
                   diffKindLabel(f.kind),
                   name(f.object),
                   name(f.localDetail),
                   name(f.liveDetail),
                   name(f.recommendation)),
          liveCompareFindings);
    }
    if (cmp.findings.empty()) {
      new QListWidgetItem(
          quesail::trText(QStringLiteral("未检测到明显访问路径、连接算法或基数偏差。")),
          liveCompareFindings);
    }
  }
  opt::MemoryStatistics manual() {
    auto out = base.manual;
    for (int i = 0; i < statistics->rowCount(); ++i) {
      auto t = displayed.at(std::size_t(i));
      if (t.source != opt::StatisticsSource::Manual)
        continue;
      t.rowBytesAssumed = false;
      bool okRows = false, okBytes = false;
      t.rows = statistics->item(i, 1)->text().toDouble(&okRows);
      t.averageRowBytes = statistics->item(i, 2)->text().toDouble(&okBytes);
      if (!okRows || !okBytes || !std::isfinite(t.rows) || t.rows < 0 ||
          t.rows > 1e15 || !std::isfinite(t.averageRowBytes) ||
          t.averageRowBytes <= 0 || t.averageRowBytes > 1e9)
        throw std::runtime_error(
            "表行数须为 0–10¹⁵，平均行宽须大于 0 且不超过 10⁹ 字节。");
      auto found = std::find_if(
          out.tables.begin(), out.tables.end(), [&](const auto &v) {
            return v.database == t.database && v.schema == t.schema &&
                   v.name == t.name;
          });
      if (found == out.tables.end())
        out.tables.push_back(t);
      else
        *found = t;
    }
    if (out.tables.size() > 256)
      throw std::runtime_error("手工统计最多保存 256 张表。");
    return out;
  }
  void tree(QTreeWidget *widget, const opt::PhysicalPlan &plan,
            const opt::CostWeights &weights) {
    widget->clear();
    struct Work {
      opt::PlanId id;
      QTreeWidgetItem *parent;
      std::size_t depth;
    };
    std::vector<Work> work;
    if (plan.root)
      work.push_back({plan.root, nullptr, 0});
    std::size_t count = 0;
    while (!work.empty() && count++ < 1000) {
      auto w = work.back();
      work.pop_back();
      if (!w.id || w.id >= plan.nodes.size() || w.depth > 128)
        continue;
      const auto &n = plan.nodes[w.id];
      QString opLabel = name(opt::physicalKindName(n.kind));
      if (n.kind == opt::PhysicalKind::IndexScan && n.indexOnly)
        opLabel = QStringLiteral("Index Only Scan");
      if (n.backwardIndexScan)
        opLabel += QStringLiteral(" (Backward)");
      auto *item = new QTreeWidgetItem(QStringList{
          opLabel,
          name(n.object) + (n.index.empty() ? "" : " / " + name(n.index)),
          QString::number(n.rows, 'g', 7),
          QString::number(n.total.score(weights), 'g', 7),
          QString::number(n.total.memory / 1048576, 'g', 5)});
      item->setToolTip(
          0, name(n.description) +
                 (n.assumedStatistics ? "\n含缺省统计或选择率假设" : ""));
      if (n.assumedStatistics)
        item->setForeground(2, QColor("#956315"));
      if (w.parent)
        w.parent->addChild(item);
      else
        widget->addTopLevelItem(item);
      for (auto it = n.inputs.rbegin(); it != n.inputs.rend(); ++it)
        work.push_back({*it, item, w.depth + 1});
    }
    widget->expandToDepth(4);
  }
  void showResult(const opt::OptimizationResult &result, const QString &preview,
                  const QString &previewError,
                  const QStringList &indexAdviceItems = {},
                  const QStringList &indexAdviceDdls = {},
                  int planEquivStatus = -1,
                  const QString &planEquivSummary = {},
                  const opt::SmartAdvisorReport &smartReport = {}) {
    active.reset();
    analyze->setEnabled(true);
    cancel->setEnabled(false);
    if (smartAdvisorPanel)
      smartAdvisorPanel->setReport(smartReport);
    if (!result.ok()) {
      status->setText("无法完成本地优化；点击诊断可定位源 SQL。");
      sc::SourceBuffer buffer(source->toPlainText().toUtf8().toStdString());
      for (const auto &d : result.diagnostics) {
        const auto pos = buffer.position(d.range.begin);
        auto *item = new QListWidgetItem(quesail::trText(QString("第 %1 行：%2"))
                                             .arg(qulonglong(pos.line))
                                             .arg(name(d.message)),
                                         advice);
        item->setData(Qt::UserRole, qulonglong(d.range.begin));
        item->setData(Qt::UserRole + 1, qulonglong(d.range.end));
      }
      return;
    }
    loaded = true;
    lastBestPlan = result.best;
    hasLastBestPlan = (result.best.root != 0);
    if (compareLiveBtn)
      compareLiveBtn->setEnabled(hasLastBestPlan);
    if (hasLastBestPlan && liveExplainInput &&
        !liveExplainInput->toPlainText().trimmed().isEmpty())
      compareLiveExplain();
    tree(best, result.best, result.weights);
    tree(baseline, result.baseline, result.weights);
    if (planSql) {
      planSql->setSourceSql(preview);
      lastPlanSql_ = preview;
      if (applyPlanSql)
        applyPlanSql->setEnabled(!preview.trimmed().isEmpty() &&
                                 preview.trimmed() != source->toPlainText().trimmed());
      if (!previewError.isEmpty())
        planSql->setPlaceholderText(quesail::trText(QStringLiteral("该逻辑计划暂时无法生成目标方言 SQL。\n%1")).arg(previewError));
      if (planEquivBadge) {
        QPalette badgePal = planEquivBadge->palette();
        const auto &themeColors = quesail::activeThemeSpec().colors;
        if (planEquivStatus == static_cast<int>(opt::EquivalenceStatus::Equivalent)) {
          planEquivBadge->setText(quesail::trText(QStringLiteral("等价校验通过")));
          badgePal.setColor(QPalette::WindowText, QColor(themeColors.success));
        } else if (planEquivStatus == static_cast<int>(opt::EquivalenceStatus::NotEquivalent)) {
          planEquivBadge->setText(
              planEquivSummary.isEmpty()
                  ? quesail::trText(QStringLiteral("发现边界差异"))
                  : quesail::trText(QStringLiteral("发现边界差异：%1")).arg(planEquivSummary));
          badgePal.setColor(QPalette::WindowText, QColor(themeColors.danger));
        } else if (planEquivStatus >= 0) {
          planEquivBadge->setText(quesail::trText(QStringLiteral("等价校验未结论")));
          badgePal.setColor(QPalette::WindowText, QColor(themeColors.textMuted));
        } else {
          planEquivBadge->clear();
        }
        planEquivBadge->setPalette(badgePal);
      }
    }

    {
      QSignalBlocker blocker(statistics);
      statistics->setRowCount(0);
      displayed.clear();
      for (const auto &t : result.statistics) {
        if (displayed.size() >= 256)
          break;
        const auto found = std::find_if(
            displayed.begin(), displayed.end(), [&](const auto &v) {
              return v.database == t.database && v.schema == t.schema &&
                     v.name == t.name;
            });
        if (found != displayed.end())
          continue;
        displayed.push_back(t);
        auto *object = new QStandardItem(
            (t.database.empty() ? "" : name(t.database) + ".") +
            (t.schema.empty() ? "" : name(t.schema) + ".") + name(t.name));
        object->setEditable(false);
        auto *origin =
            new QStandardItem(t.source == opt::StatisticsSource::ExplainFeedback
                                  ? quesail::trText(QStringLiteral("实库 EXPLAIN 校准"))
                                  : name(opt::statisticsSourceName(t.source)));
        origin->setEditable(false);
        statistics->appendRow(
            {object, new QStandardItem(QString::number(t.rows, 'g', 15)),
             new QStandardItem(QString::number(t.averageRowBytes, 'g', 10)),
             origin});
      }
    }
    for (const auto &a : result.advice) {
      auto *item = new QListWidgetItem(
          quesail::trText(name(a.title)) + "\n" + quesail::trText(name(a.detail)),
          advice);
      item->setData(Qt::UserRole, qulonglong(a.origin.begin));
      item->setData(Qt::UserRole + 1, qulonglong(a.origin.end));
    }
    for (int idx = 0; idx < indexAdviceItems.size(); ++idx) {
      auto *item = new QListWidgetItem(indexAdviceItems.at(idx), advice);
      if (idx < indexAdviceDdls.size() && !indexAdviceDdls.at(idx).isEmpty()) {
        item->setData(Qt::UserRole + 2, indexAdviceDdls.at(idx));
        item->setToolTip(quesail::trText(QStringLiteral("双击或点击下方按钮复制 CREATE INDEX 语句")));
      }
    }
    if (result.advice.empty() && indexAdviceItems.isEmpty())
      new QListWidgetItem(
          quesail::trText(QStringLiteral("当前规则未发现明显问题；这不表示查询一定最优。")),
          advice);
    for (const auto &r : result.rules) {
      if (rules->count() >= 1000)
        break;
      const QString reasonText = quesail::trText(name(r.reason));
      auto *item = new QListWidgetItem(
          quesail::trText(QStringLiteral("%1 · %2 · %3 → %4\n%5"))
              .arg(name(r.rule),
                   r.heuristic ? QStringLiteral("HEP") : QStringLiteral("G%1").arg(r.group))
              .arg(r.before)
              .arg(r.after)
              .arg(reasonText),
          rules);
      item->setToolTip(reasonText);
    }
    QString reportWarning;
    try {
      reportBytes = QByteArray::fromStdString(opt::dumpOptimization(result));
      report->setPlainText(
          reportBytes.size() > 512 * 1024
              ? quesail::trText(QStringLiteral("%1\n…界面仅显示前 512 KiB，导出可取得完整报告。"))
                    .arg(QString::fromUtf8(reportBytes.left(512 * 1024)))
              : QString::fromUtf8(reportBytes.left(512 * 1024)));
      copy->setEnabled(true);
      exportReport->setEnabled(true);
    } catch (const std::exception &e) {
      reportBytes.clear();
      copy->setEnabled(false);
      exportReport->setEnabled(false);
      reportWarning = quesail::trText(QStringLiteral(" · 报告超出限额"));
      report->setPlainText(QString::fromUtf8(e.what()));
    }
    const auto before = result.baseline.nodes[result.baseline.root].total.score(
                   result.weights),
               after = result.best.nodes[result.best.root].total.score(
                   result.weights);
    const QString rulesSummary = result.rules.empty()
                                     ? QString{}
                                     : quesail::trText(QStringLiteral(" · %1 条改写规则"))
                                           .arg(qulonglong(result.rules.size()));
    const QString feedbackSummary = result.feedbackCalibratedNodes == 0
                                        ? QString{}
                                        : quesail::trText(QStringLiteral(" · 已按实库校准 %1 个算子"))
                                              .arg(qulonglong(result.feedbackCalibratedNodes));
    status->setText(
        quesail::trText(QStringLiteral(
            "基线 %1 → 候选 %2（相对成本） · %3 组 / %4 个逻辑候选%5%6 · %7 ms%8%9"))
            .arg(before, 0, 'g', 7)
            .arg(after, 0, 'g', 7)
            .arg(qulonglong(result.memo.groups))
            .arg(qulonglong(result.memo.logicalExpressions))
            .arg(rulesSummary)
            .arg(feedbackSummary)
            .arg(result.elapsedMs, 0, 'f', 1)
            .arg(result.searchComplete ? QString{}
                                       : quesail::trText(QStringLiteral(" · 搜索达到预算，保留已完成方案")),
                 reportWarning));
    if (base.options.explainFeedback.has_value() && hasPreCalibration_)
      renderCalibrationComparison(result);
  }
  void start(bool persist = false) {
    Request request = base;
    try {
      request.manual = manual();
    } catch (const std::exception &e) {
      status->setText(QString::fromUtf8(e.what()));
      return;
    }
    invalidate();
    if (source->toPlainText().toUtf8().size() > 512 * 1024) {
      status->setText("单次分析上限 512 KiB，请选择一条完整 SQL。");
      return;
    }
    if (!optimizationSlots.tryAcquire()) {
      status->setText("分析任务较多，请稍后再试。");
      return;
    }
    request.sql = source->toPlainText();
    request.load = !loaded && !persist;
    request.save = persist;
    request.options.assumedRows = rows->value();
    request.options.memoryBytes = memory->value() * 1048576.;
    request.options.maxTimeMs = milliseconds->value();
    request.options.filterPushdown = pushdown->isChecked();
    request.options.joinCommutation = commute->isChecked();
    request.options.joinAssociation = associate->isChecked();
    request.options.heuristic.enabled=heuristic->isChecked();
    request.calciteSyntax=calciteSyntax && calciteSyntax->isChecked();
    request.liveExplain = lastLiveExplain_;
    static const int registered = qRegisterMetaType<opt::OptimizationResult>();
    static const int registeredStats =
        qRegisterMetaType<opt::MemoryStatistics>();
    static const int registeredSmart =
        qRegisterMetaType<opt::SmartAdvisorReport>();
    Q_UNUSED(registered);
    Q_UNUSED(registeredStats);
    Q_UNUSED(registeredSmart);
    auto *task = new Task;
    task->request = std::move(request);
    active = task->cancel;
    auto flag = active;
    const auto stamp = revision;
    connect(this, &QObject::destroyed, [flag] { flag->store(true); });
    connect(
        task, &Task::completed, this,
        [this, stamp](const opt::OptimizationResult &r,
                      const opt::MemoryStatistics &stats, const QString &preview,
                      const QString &previewError,
                      const QStringList &indexAdviceItems,
                      const QStringList &indexAdviceDdls,
                      int planEquivStatus,
                      const QString &planEquivSummary,
                      const opt::SmartAdvisorReport &smartReport) {
          if (stamp == revision) {
            base.manual = stats;
            showResult(r, preview, previewError, indexAdviceItems,
                       indexAdviceDdls, planEquivStatus, planEquivSummary, smartReport);
          }
        },
        Qt::QueuedConnection);
    analyze->setEnabled(false);
    cancel->setEnabled(true);
    status->setText(persist ? "正在保存手工统计并重新分析…"
                            : "正在本地解析、建立关系代数并搜索候选…");
    pool().start(task);
  }

public:
  Dialog(QWidget *parent, Request request, quesail::ui::ExportContext exportContext)
      : quesail::ui::Dialog(parent), base(std::move(request)) {
    setWindowTitle("SQL 本地优化 · Memo / 成本分析");
    setObjectName("sqlOptimizationDialog");
    resize(1240, 820);
    auto *layout = new QVBoxLayout(this);
    auto *intro = new QLabel("在数据库之外比较通用物理方案，不连接或执行 "
                             "SQL。成本使用独立模型；不能与数据库 EXPLAIN 的 "
                             "COST 或耗时直接比较。统计不足时会明确标记。");
    intro->setWordWrap(true);
    layout->addWidget(intro);
    auto *controls = new QHBoxLayout;
    rows = new quesail::ui::NumberInput;
    rows->setRange(0, 1000000000);
    rows->setValue(int(base.options.assumedRows));
    memory = new quesail::ui::NumberInput;
    memory->setRange(1, 4096);
    memory->setValue(int(base.options.memoryBytes / 1048576));
    milliseconds = new quesail::ui::NumberInput;
    milliseconds->setRange(50, 10000);
    milliseconds->setValue(int(base.options.maxTimeMs));
    controls->addWidget(new QLabel("缺省表行数"));
    controls->addWidget(rows);
    controls->addWidget(new QLabel("算子内存 MiB"));
    controls->addWidget(memory);
    controls->addWidget(new QLabel("搜索预算 ms"));
    controls->addWidget(milliseconds);
    analyze = new quesail::ui::Button("分析 SQL", "optimizeSqlNow");
    cancel = new quesail::ui::Button("取消分析", "cancelSqlOptimization");
    controls->addStretch();
    controls->addWidget(analyze);
    controls->addWidget(cancel);
    layout->addLayout(controls);
    auto *toggles = new QHBoxLayout;
    pushdown = new QCheckBox("过滤优化");
    pushdown->setToolTip("过滤下推、恒真条件移除和受限的常量空结果化简；规则不"
                         "会执行或改写原 SQL。");
    commute = new QCheckBox("内连接交换");
    associate = new QCheckBox("内连接结合");
    for (auto *box : {pushdown, commute, associate}) {
      box->setChecked(box == pushdown  ? base.options.filterPushdown
                      : box == commute ? base.options.joinCommutation
                                       : base.options.joinAssociation);
      toggles->addWidget(box);
    }
    heuristic=new QCheckBox("启发式规则");heuristic->setObjectName("optimizationHepEnabled");
    heuristic->setChecked(base.options.heuristic.enabled);
    heuristic->setToolTip("先运行有界 Hep 规则程序，再由 Memo / Volcano 比较完整基线和候选成本；不改写或执行 SQL。");
    toggles->addWidget(heuristic);
    if (base.dialect==sc::Dialect::PostgreSQL) {
      calciteSyntax=new QCheckBox("Calcite 扩展语法");
      calciteSyntax->setObjectName("optimizationCalciteSyntax");
      calciteSyntax->setToolTip("在本地分析中解析 UNPIVOT、WITHIN DISTINCT 等扩展语法。");
      toggles->addWidget(calciteSyntax);
    }
    toggles->addStretch();
    layout->addLayout(toggles);
    auto *splitter = new QSplitter;
    auto *left = new QSplitter(Qt::Vertical);
    source = new SqlEditor;
    source->setObjectName("optimizationSource");
    configureEditor();
    source->setPlainText(base.sql);
    left->addWidget(source);
    auto *statsPane = new QWidget;
    auto *statsLayout = new QVBoxLayout(statsPane);
    statsLayout->setContentsMargins(0, 0, 0, 0);
    auto *statsIntro = new QLabel("使用的统计：首次分析后可修改行数 / "
                                  "平均行宽（字节），再次分析使用手工估计。");
    statsIntro->setWordWrap(true);
    statsLayout->addWidget(statsIntro);
    auto *grid = new quesail::ui::ObjectGrid;
    statistics = new QStandardItemModel(grid);
    statistics->setHorizontalHeaderLabels({"表", "行数", "平均行宽", "来源"});
    grid->setModel(statistics);
    grid->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    grid->setObjectName("optimizationStatistics");
    statsLayout->addWidget(grid);
    left->addWidget(statsPane);
    left->setSizes({480, 220});
    splitter->addWidget(left);
    auto *tabs = new QTabWidget;
    auto makeTree = [] {
      auto *t = new QTreeWidget;
      t->setHeaderLabels(
          {"算子", "对象 / 索引", "估计行数", "累计相对成本", "峰值 MiB"});
      t->setUniformRowHeights(true);
      t->setColumnWidth(0, 155);
      t->setColumnWidth(1, 145);
      return t;
    };
    best = makeTree();
    best->setObjectName("optimizationBestPlan");
    baseline = makeTree();
    advice = new QListWidget;
    advice->setWordWrap(true);
    advice->setObjectName("optimizationAdvice");
    rules = new QListWidget;
    rules->setWordWrap(true);
    report = new QPlainTextEdit;
    report->setReadOnly(true);
    auto *advicePage = new QWidget;
    auto *adviceLayout = new QVBoxLayout(advicePage);
    adviceLayout->setContentsMargins(0, 0, 0, 0);
    adviceLayout->addWidget(advice, 1);
    auto *adviceBar = new QHBoxLayout;
    copyVirtualIndexDdl = new quesail::ui::Button(quesail::trText(QStringLiteral("复制索引 DDL")), "copyVirtualIndexDdl");
    copyVirtualIndexDdl->setEnabled(false);
    adviceBar->addWidget(copyVirtualIndexDdl);
    adviceBar->addStretch();
    adviceLayout->addLayout(adviceBar);
    tabs->addTab(best, "候选计划");
    tabs->addTab(baseline, "基线计划");
    tabs->addTab(advicePage, "建议 / 诊断");
    tabs->addTab(rules, "规则轨迹");
    const sc::DialectProfile planProfile{base.dialect, quesail::compilerExtensionFor(base.kind)};
    if (opt::supportsPlanSqlGeneration(planProfile)) {
      planSql=new SqlReadOnlyView;
      planSql->setDialect(base.dialect);
      planSql->setObjectName("optimizationPlanSql");
      planSql->setFormatStyle(base.formatting);
      auto *planSqlPage = new QWidget;
      auto *planSqlLayout = new QVBoxLayout(planSqlPage);
      planSqlLayout->setContentsMargins(0, 0, 0, 0);
      auto *planSqlBar = new QHBoxLayout;
      applyPlanSql = new quesail::ui::Button("应用到源 SQL", "applyOptimizationPlanSql");
      applyPlanSql->setEnabled(false);
      planEquivBadge = new quesail::ui::SingleLineStatusLabel;
      planEquivBadge->setObjectName("optimizationPlanEquivBadge");
      planSqlBar->addWidget(applyPlanSql);
      planSqlBar->addSpacing(8);
      planSqlBar->addWidget(planEquivBadge, 1);
      planSqlLayout->addLayout(planSqlBar);
      planSqlLayout->addWidget(planSql->withActions(), 1);
      const auto sqlTab = tabs->addTab(planSqlPage,"计划 SQL");
      tabs->setTabToolTip(sqlTab,"显示启发式改写后的逻辑计划 SQL。");
    }
    tabs->addTab(report, "报告 JSON");
    auto *liveComparePane = new QWidget;
    auto *liveLayout = new QVBoxLayout(liveComparePane);
    liveLayout->setContentsMargins(6, 6, 6, 6);
    auto *liveIntro = new QLabel(
        "可直接点击「一键实库 EXPLAIN 校准」在独立只读会话拉取真实计划并自动回流校准，或手动粘贴来自实库的 EXPLAIN 输出对比差异。");
    liveIntro->setWordWrap(true);
    liveLayout->addWidget(liveIntro);
    auto *liveActionBar = new QHBoxLayout;
    runLiveCalibrateBtn = new quesail::ui::Button("一键实库 EXPLAIN 校准", "runLiveExplainAndCalibrate");
    runLiveCalibrateBtn->setEnabled(base.liveProfile.has_value());
    runLiveCalibrateBtn->setToolTip(
        "在独立只读会话中对当前 SQL 执行 EXPLAIN / EXPLAIN ANALYZE（自动回滚），对比偏差并回流校准本地优化器。");
    liveAnalyzeBox = new QCheckBox("执行 ANALYZE（仅只读查询）");
    liveAnalyzeBox->setObjectName("liveExplainUseAnalyze");
    liveAnalyzeBox->setChecked(true);
    liveAnalyzeBox->setEnabled(base.liveProfile.has_value());
    liveActionBar->addWidget(runLiveCalibrateBtn);
    liveActionBar->addWidget(liveAnalyzeBox);
    liveActionBar->addStretch();
    liveLayout->addLayout(liveActionBar);
    liveExplainInput = new QPlainTextEdit;
    liveExplainInput->setObjectName("optimizationLiveExplainInput");
    liveExplainInput->setPlaceholderText("在此粘贴实库 EXPLAIN 输出（JSON 或文本）");
    liveLayout->addWidget(liveExplainInput, 1);
    auto *liveBar = new QHBoxLayout;
    compareLiveBtn = new quesail::ui::Button("对比实库计划", "compareLiveExplainNow");
    compareLiveBtn->setEnabled(false);
    applyLiveFeedbackBtn = new quesail::ui::Button("应用实库基数并重算计划", "applyExplainFeedbackAndReoptimize");
    applyLiveFeedbackBtn->setEnabled(false);
    clearLiveFeedbackBtn = new quesail::ui::Button("清除实库校准", "clearExplainFeedback");
    clearLiveFeedbackBtn->setEnabled(base.options.explainFeedback.has_value());
    liveCompareStatus = new quesail::ui::SingleLineStatusLabel;
    liveCompareStatus->setObjectName("optimizationLiveCompareStatus");
    liveBar->addWidget(compareLiveBtn);
    liveBar->addWidget(applyLiveFeedbackBtn);
    liveBar->addWidget(clearLiveFeedbackBtn);
    liveBar->addWidget(liveCompareStatus, 1);
    liveLayout->addLayout(liveBar);
    liveCompareFindings = new QListWidget;
    liveCompareFindings->setWordWrap(true);
    liveCompareFindings->setObjectName("optimizationLiveCompareFindings");
    liveLayout->addWidget(liveCompareFindings, 1);
    calibrationDiffView = new QPlainTextEdit;
    calibrationDiffView->setObjectName("optimizationCalibrationDiff");
    calibrationDiffView->setReadOnly(true);
    calibrationDiffView->setProperty("i18nSkip", true);
    const auto edSpec = quesail::activeThemeSpec().editor;
    QPalette diffPal = calibrationDiffView->palette();
    diffPal.setColor(QPalette::Base, QColor(edSpec.background));
    diffPal.setColor(QPalette::Text, QColor(edSpec.foreground));
    calibrationDiffView->setPalette(diffPal);
    liveLayout->addWidget(calibrationDiffView, 1);
    calibrationDiffView->hide();
    tabs->addTab(liveComparePane, "实库 EXPLAIN 对比");
    smartAdvisorPanel = new SqlSmartAdvisorPanel;
    const int advisorTab = tabs->addTab(
        smartAdvisorPanel, quesail::trText(QStringLiteral("智能顾问")));
    tabs->setTabToolTip(
        advisorTab,
        quesail::trText(QStringLiteral("展示等价改写建议、虚拟索引 DDL 及 EXPLAIN 基数校准反馈。")));
    connect(smartAdvisorPanel, &SqlSmartAdvisorPanel::applyRewriteRequested, this,
            [this](const QString &rewrittenSql) {
              if (rewrittenSql.trimmed().isEmpty())
                return;
              source->setPlainText(rewrittenSql);
              status->setText(quesail::trText(
                  QStringLiteral("已将智能顾问改写应用到源编辑器，可点击「分析 SQL」复核。")));
            });
    splitter->addWidget(tabs);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 1);
    layout->addWidget(splitter, 1);
    status = new QLabel;
    status->setWordWrap(true);
    status->setObjectName("optimizationStatus");
    layout->addWidget(status);
    auto *footer = new QHBoxLayout;
    save = new quesail::ui::Button("保存手工统计并分析",
                                  "saveOptimizationStatistics");
    save->setEnabled(!base.storePath.isEmpty() && !base.cacheKey.isEmpty());
    footer->addWidget(save);
    footer->addStretch();
    copy = new quesail::ui::Button("复制报告", "copyOptimizationReport");
    exportReport =
        new quesail::ui::Button("导出报告", "exportOptimizationReport");
    auto *close = new quesail::ui::Button("关闭", "closeOptimization");
    footer->addWidget(copy);
    footer->addWidget(exportReport);
    footer->addWidget(close);
    layout->addLayout(footer);
    connect(analyze, &QToolButton::clicked, this, [this] { start(); });
    if (runLiveCalibrateBtn)
      connect(runLiveCalibrateBtn, &QToolButton::clicked, this, [this] { triggerLiveExplainCalibration(); });
    if (compareLiveBtn)
      connect(compareLiveBtn, &QToolButton::clicked, this, [this] { compareLiveExplain(); });
    if (applyLiveFeedbackBtn)
      connect(applyLiveFeedbackBtn, &QToolButton::clicked, this, [this] {
        if (!lastLiveExplain_ || !lastLiveExplain_->parsed) return;
        capturePreCalibrationSnapshot();
        const auto savedLive = *lastLiveExplain_;
        auto fb = opt::extractExplainFeedback(savedLive, hasLastBestPlan ? &lastBestPlan : nullptr);
        base.options.explainFeedback = std::move(fb);
        if (clearLiveFeedbackBtn) clearLiveFeedbackBtn->setEnabled(true);
        if (liveCompareStatus)
          liveCompareStatus->setText(
              quesail::trText(QStringLiteral("已应用 %1 张表的实库基数并触发重算"))
                  .arg(qulonglong(base.options.explainFeedback->tables.size())));
        start(false);
      });
    if (clearLiveFeedbackBtn)
      connect(clearLiveFeedbackBtn, &QToolButton::clicked, this, [this] {
        base.options.explainFeedback.reset();
        hasPreCalibration_ = false;
        preCalibrationCost_ = 0.0;
        preCalibrationPlanSummary_.clear();
        if (calibrationDiffView) {
          calibrationDiffView->clear();
          calibrationDiffView->hide();
        }
        clearLiveFeedbackBtn->setEnabled(false);
        start(false);
      });
    if (applyPlanSql)
      connect(applyPlanSql, &QToolButton::clicked, this, [this] {
        if (lastPlanSql_.trimmed().isEmpty())
          return;
        source->setPlainText(lastPlanSql_);
        status->setText(quesail::trText(
            QStringLiteral("已将优化后的计划 SQL 应用到源编辑器，可点击「分析 SQL」复核。")));
      });
    connect(save, &QToolButton::clicked, this, [this] { start(true); });
    connect(cancel, &QToolButton::clicked, this, [this] {
      invalidate();
      status->setText("本地分析已取消。");
    });
    connect(close, &QToolButton::clicked, this, &QDialog::reject);
    connect(source, &QPlainTextEdit::textChanged, this,
            [this] { invalidate(); });
    for (auto *box : {pushdown, commute, associate})
      connect(box, &QCheckBox::toggled, this, [this] { invalidate(); });
    if (calciteSyntax)
      connect(calciteSyntax,&QCheckBox::toggled,this,[this] {
        configureEditor();
        invalidate();
      });
    for (auto *input : {rows, memory, milliseconds})
      connect(input, qOverload<int>(&QSpinBox::valueChanged), this,
              [this] { invalidate(); });
    connect(statistics, &QStandardItemModel::itemChanged, this,
            [this](QStandardItem *item) {
              if (item->column() != 1 && item->column() != 2)
                return;
              const auto row = item->row();
              if (row < 0 || std::size_t(row) >= displayed.size())
                return;
              displayed[std::size_t(row)].source =
                  opt::StatisticsSource::Manual;
              {
                QSignalBlocker b(statistics);
                statistics->item(row, 3)->setText("manual");
              }
              invalidate();
            });
    auto copySelectedIndexDdl = [this](QListWidgetItem *item) {
      if (!item) return false;
      const QString ddl = item->data(Qt::UserRole + 2).toString();
      if (ddl.isEmpty()) return false;
      QApplication::clipboard()->setText(ddl);
      status->setText(quesail::trText(QStringLiteral("已复制虚拟索引 CREATE INDEX DDL。")));
      return true;
    };
    connect(advice, &QListWidget::currentItemChanged, this,
            [this](QListWidgetItem *current, QListWidgetItem *) {
              if (copyVirtualIndexDdl)
                copyVirtualIndexDdl->setEnabled(current && !current->data(Qt::UserRole + 2).toString().isEmpty());
            });
    connect(copyVirtualIndexDdl, &QToolButton::clicked, this,
            [this, copySelectedIndexDdl] { copySelectedIndexDdl(advice->currentItem()); });
    connect(advice, &QListWidget::itemDoubleClicked, this,
            [copySelectedIndexDdl](QListWidgetItem *item) { (void)copySelectedIndexDdl(item); });
    connect(
        advice, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
          if (!item->data(Qt::UserRole + 2).toString().isEmpty())
            return;
          if (!item->data(Qt::UserRole).isValid())
            return;
          const auto bytes = source->toPlainText().toUtf8();
          auto cursor = source->textCursor();
          cursor.setPosition(
              QString::fromUtf8(
                  bytes.left(int(qMin<qulonglong>(
                      bytes.size(), item->data(Qt::UserRole).toULongLong()))))
                  .size());
          cursor.setPosition(
              QString::fromUtf8(
                  bytes.left(int(qMin<qulonglong>(
                      bytes.size(),
                      item->data(Qt::UserRole + 1).toULongLong()))))
                  .size(),
              QTextCursor::KeepAnchor);
          source->setTextCursor(cursor);
          source->setFocus();
        });
    connect(copy, &QToolButton::clicked, this, [this] {
      QApplication::clipboard()->setText(QString::fromUtf8(reportBytes));
    });
    connect(exportReport, &QToolButton::clicked, this, [this, exportContext] {
      auto path = quesail::ui::chooseExportFile(
          this, "导出本地优化报告", exportContext, "SQL优化报告", "JSON (*.json)");
      if (path.isEmpty())
        return;
      QSaveFile file(path);
      if (!file.open(QIODevice::WriteOnly) ||
          file.write(reportBytes) != reportBytes.size() || !file.commit())
        quesail::ui::MessageDialog::warning(this, "导出失败", file.errorString());
    });
    invalidate();
  }
};
} // namespace
void showSqlOptimization(QWidget *parent, sc::Dialect dialect,
                         const QString &sql,
                         const sc::NameResolutionContext &context,
                         quesail::MetadataSnapshotPtr metadata,
                         const QString &path, const QString &key,
                         const ApplicationSettings &settings, quesail::ui::ExportContext exportContext,
                         quesail::DatabaseKind kind, sc::ServerVersionOptions versions,
                         std::optional<quesail::ConnectionProfile> liveProfile) {
  Request r;
  r.dialect = dialect;
  r.kind = kind;
  r.versions = std::move(versions);
  r.liveProfile = std::move(liveProfile);
  r.sql = sql;
  r.context = context;
  r.metadata = std::move(metadata);
  r.storePath = path;
  r.cacheKey = key;
  r.options = optimizationOptions(settings);
  r.formatting = settings.formatting;
  Dialog dialog(parent, std::move(r), std::move(exportContext));
  dialog.exec();
}
#include "sql_optimization.moc"
