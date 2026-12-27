#include "quesail/operation_timing.hpp"
#include "quesail/i18n.hpp"
#include "quesail/database_sql.hpp"
#include "sql_conversion.hpp"
#include "quesail/sql/compiler/conversion_matrix.hpp"
#include "quesail/sql/compiler/schema_migration_pipeline.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/optimizer/equivalence_verifier.hpp"
#include "quesail/sql/optimizer/ir_conversion.hpp"
#include "editor_offsets.hpp"
#include "components.hpp"
#include "editor.hpp"
#include <QApplication>
#include <QFormLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QListWidget>
#include "message_dialog.hpp"
#include <QPointer>
#include <QRunnable>
#include <QSaveFile>
#include <QSemaphore>
#include <QSignalBlocker>
#include <QSplitter>
#include "quesail/sql/compiler/worker_stack.hpp"
#include <QThreadPool>
#include <QVBoxLayout>
#include <atomic>
#include <chrono>
Q_DECLARE_METATYPE(quesail::sql::compiler::ConversionResult)
namespace {
namespace sc = quesail::sql::compiler;
QSemaphore conversionSlots(4);
QString changeReason(sc::ConversionChangeKind kind) {
  using Kind=sc::ConversionChangeKind;
  switch(kind) {
  case Kind::Qualifier: return "应用指定的数据库或 Schema 映射";
  case Kind::Type: return "使用目标方言中经过校验的类型";
  case Kind::NullOrdering: return "将源查询的 NULL 排序行为保留到目标查询";
  case Kind::Pagination: return "用目标方言的分页语法保留行数和偏移";
  case Kind::TableShorthand: return "展开关系读取简写以兼容目标方言";
  case Kind::DerivedValues: return "使用目标方言的派生 VALUES 构造";
  case Kind::CteSyntax: return "调整 CTE 声明以保留依赖顺序和列名";
  case Kind::WindowExclusion: return "目标窗口的默认行为与源端的显式设置相同";
  case Kind::SymmetricBounds: return "将已知整数上下界排好顺序以保留区间含义";
  case Kind::DateLiteral: return "使用不依赖会话日期格式的目标写法";
  case Kind::OneRowSource: return "按目标方言生成单行常量查询";
  case Kind::UpdateTarget: return "根据目标方言重写单表更新的目标引用";
  case Kind::DeleteTarget: return "保留唯一删除目标，用目标方言表示参与匹配的来源表";
  case Kind::DdlCommit: return "按授权保留目标数据库的 DDL 提交行为";
  case Kind::RoutineBody: return "用目标过程语言重新生成作用域、声明和控制流";
  case Kind::AggregateFilter: return "将过滤掉的行映射为 NULL，保留计数值和整数宽度";
  case Kind::GroupingQuantifier: return "为目标方言显式保留分组集合及其重复次数";
  case Kind::GroupingAlias: return "将分组或 HAVING 中的别名展开为原表达式";
  case Kind::GroupingPosition: return "解析分组位置或保留数值分组键的含义";
  case Kind::GroupingAll: return "从 SELECT 的有效表达式生成明确的分组键";
  case Kind::SequenceCache: return "在目标数据库采用每次分配一个序列值的设置";
  case Kind::InspectionSyntax: return "按目标 MySQL 版本调整二进制日志查看语句";
  case Kind::ReplicationTerminology: return "按目标 MySQL 版本调整复制命令或选项的写法";
  case Kind::IntegerSeries: return "显式设置整数序列的步长和类型，保留结果列名";
  case Kind::DistinctSelection: return "按原分组键和排序计算行号，每组保留第一行";
  case Kind::LegacyInsertDelayed: return "源 MySQL 同步执行 INSERT DELAYED，目标使用普通 INSERT";
  case Kind::TriggerCallbackSyntax: return "使用目标 PostgreSQL 版本支持的触发器函数调用写法";
  case Kind::TrimSyntax: return "使用两种方言共有的单字符 TRIM 写法";
  case Kind::WindowNullTreatment: return "保留源窗口函数读取 NULL 的行为";
  case Kind::WindowValuePosition: return "保留从窗口末端或开头选择值的行为";
  case Kind::WindowDeclaration: return "将命名窗口展开成等价的窗口定义";
  case Kind::CopyOption: return "沿用与源设置等价的目标导出默认值";
  case Kind::NullSafeComparison: return "保留两侧为 NULL、单侧为 NULL 与整数比较的结果";
  case Kind::ArrayUnnest: return "展开数组或集合表达式以兼容目标方言";
  case Kind::WideCount: return "按目标方言保留大计数返回类型";
  case Kind::ConditionalExpression: return "改写条件表达式以兼容目标方言";
  }
  return {};
}
QString localizeFidelityLevel(sc::FidelityLevel level) {
  switch (level) {
  case sc::FidelityLevel::Exact:
    return quesail::trText(QStringLiteral("完全一致"));
  case sc::FidelityLevel::SemanticallyEquivalent:
    return quesail::trText(QStringLiteral("语义等价"));
  case sc::FidelityLevel::Approximate:
    return quesail::trText(QStringLiteral("近似降级"));
  case sc::FidelityLevel::ManualReviewRequired:
    return quesail::trText(QStringLiteral("需人工复核"));
  case sc::FidelityLevel::Unsupported:
    return quesail::trText(QStringLiteral("不支持"));
  }
  return QString::fromStdString(sc::fidelityLevelName(level));
}
QThreadPool &conversionPool() {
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
class ConversionTask final : public QObject, public QRunnable {
  Q_OBJECT
public:
  sc::Dialect source, target;
  sc::SqlExtension extension = sc::SqlExtension::None, targetExtension = sc::SqlExtension::None;
  sc::FormatStyle style;
  sc::ServerVersionOptions sourceVersions, targetVersions;
  std::optional<bool> sourceAnsiNulls, targetAnsiNulls;
  QString text, fromQualifier, toQualifier;
  bool allowDdl = false;
  bool enableCanonicalMatrix = false;
  bool preserveCommentsAndLayout = false;
  sc::ConversionMode mode = sc::ConversionMode::Strict;
  bool topologicalSchema = false;
  sc::NameResolutionContext names;
  quesail::MetadataSnapshotPtr snapshot;
  std::shared_ptr<std::atomic_bool> cancel =
      std::make_shared<std::atomic_bool>(false);
  void run() override {
    const quesail::OperationTimer timing(quesail::TimedOperation::SqlConvert);
    sc::ConversionResult result;
    bool usedIrPipeline = false;
    try {
      sc::ConversionOptions options;
      options.language.setServerVersions(sourceVersions);
      options.language.extension = extension;
      options.language.sqlServerAnsiNulls = sourceAnsiNulls;
      options.targetLanguage.emplace().setServerVersions(targetVersions);
      options.targetLanguage->extension = targetExtension;
      options.targetLanguage->sqlServerAnsiNulls = targetAnsiNulls;
      options.names = names;
      quesail::MetadataCatalog catalog(snapshot);
      if (snapshot && snapshot->usable() &&
          snapshot->database.toStdString() == names.database &&
          snapshot->schema.toStdString() == names.schema &&
          quesail::compilerDialectFor(snapshot->driver) == source &&
          quesail::compilerExtensionFor(snapshot->driver) == extension)
        options.catalog = &catalog;
      options.language.limits.sourceBytes = 1024 * 1024;
      options.generation.maxBytes = 4 * 1024 * 1024;
      options.generation.compactExpressions = true;
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(10);
      options.language.shouldStop = [flag = cancel, deadline] {
        return flag->load() || std::chrono::steady_clock::now() > deadline;
      };
      options.targetLanguage->limits.sourceBytes = options.generation.maxBytes;
      options.allowDdlTransactionChange = allowDdl;
      options.enableCanonicalFunctionMatrix = enableCanonicalMatrix;
      options.preserveCommentsAndLayout = preserveCommentsAndLayout;
      options.mode = mode;
      if (!fromQualifier.isEmpty())
        options.qualifiers.push_back(
            {{fromQualifier.toStdString()},
             toQualifier.isEmpty()
                 ? std::vector<std::string>{}
                 : std::vector<std::string>{toQualifier.toStdString()}});
      if (topologicalSchema) {
        const auto topo = sc::planTopologicalSchemaConversion(
            source, target, text.toUtf8().toStdString(), options);
        result.sql = topo.combinedSql;
        result.targetValidated = topo.targetValidated;
        result.diagnostics = topo.diagnostics;
        result.fidelity = topo.fidelity;
        result.notes.push_back(
            quesail::trText(QStringLiteral("已按依赖拓扑完成 %1 个对象的分阶段编排与转换"))
                .arg(qulonglong(topo.items.size()))
                .toStdString());
        if (topo.cyclicForeignKeysDeferred > 0) {
          result.notes.push_back(
              quesail::trText(QStringLiteral("整库拓扑迁库已自动拆分 %1 处循环外键为延迟 ALTER TABLE 语句"))
                  .arg(qulonglong(topo.cyclicForeignKeysDeferred))
                  .toStdString());
        }
      } else {
        if (enableCanonicalMatrix && options.qualifiers.empty() &&
            !preserveCommentsAndLayout &&
            mode != sc::ConversionMode::BestEffortAnnotated) {
          quesail::sql::optimizer::IrQueryConversionOptions irOpts;
          irOpts.conversion = options;
          auto irRes = quesail::sql::optimizer::convertQueryViaIr(
              {source, options.language.extension},
              {target, options.targetLanguage ? options.targetLanguage->extension : sc::SqlExtension::None},
              text.toUtf8().toStdString(), irOpts);
          result = std::move(irRes.conversion);
          usedIrPipeline = irRes.usedIrPipeline;
          if (irRes.usedIrPipeline) {
            result.notes.push_back(
                quesail::trText(QStringLiteral("已通过自包含 Rel/Rex IR 管线完成跨库查询降低与验证")).toStdString());
          }
        } else {
          result =
              sc::convertSql(source, target, text.toUtf8().toStdString(), options);
        }
        if (result.ok() && !result.losslessPatched) {
          sc::FormatOptions format;
          format.language = *options.targetLanguage;
          format.language.limits.sourceBytes = options.generation.maxBytes;
          format.maxOutputBytes = options.generation.maxBytes;
          format.shouldStop = options.language.shouldStop;
          auto formatted = quesail::sql::cst::formatSqlPreferred(target, result.sql, style, format);
          if (formatted.ok())
            result.sql = std::move(formatted.sql);
          else
            result.notes.emplace_back("目标 SQL 已验证，格式化超出时间或资源限制，保留生成的 SQL。");
        }
      }
    } catch (const std::exception &e) {
      result.diagnostics.push_back(
          {sc::DiagnosticCode::InvalidQueryShape, {}, e.what()});
    } catch (...) {
      result.diagnostics.push_back(
          {sc::DiagnosticCode::InvalidQueryShape, {}, quesail::trText(QStringLiteral("未知内部异常")).toStdString()});
    }
    emit completed(result, usedIrPipeline);
    conversionSlots.release();
  }
signals:
  void completed(const sc::ConversionResult &, bool usedIrPipeline);
};
class EquivalenceVerifyTask final : public QObject, public QRunnable {
  Q_OBJECT
public:
  sc::Dialect source = sc::Dialect::PostgreSQL;
  sc::Dialect target = sc::Dialect::PostgreSQL;
  sc::SqlExtension sourceExt = sc::SqlExtension::None;
  sc::SqlExtension targetExt = sc::SqlExtension::None;
  sc::NameResolutionContext names;
  quesail::MetadataSnapshotPtr snapshot;
  QString originalSql;
  QString rewrittenSql;
  void run() override {
    int statusCode = int(quesail::sql::optimizer::EquivalenceStatus::Unsupported);
    QString summary;
    QString detail;
    try {
      quesail::sql::optimizer::EquivalenceOptions opts;
      opts.names = names;
      opts.sourceOptions.extension = sourceExt;
      opts.targetOptions.extension = targetExt;
      opts.limits.binaryTextComparison = true;
      quesail::MetadataCatalog catalog(snapshot);
      const bool useCatalog = snapshot && snapshot->usable() &&
                              snapshot->database.toStdString() == names.database &&
                              snapshot->schema.toStdString() == names.schema &&
                              quesail::compilerDialectFor(snapshot->driver) == source &&
                              quesail::compilerExtensionFor(snapshot->driver) == sourceExt;
      const auto verdict = quesail::sql::optimizer::verifySqlEquivalence(
          source, originalSql.toUtf8().toStdString(),
          target, rewrittenSql.toUtf8().toStdString(),
          useCatalog ? &catalog : nullptr, opts);
      statusCode = int(verdict.status);
      if (verdict.equivalent()) {
        summary = quesail::trText(QStringLiteral("边界等价校验通过（已验证 %1 行合成边界样本，原输出 %2 行，改写输出 %3 行）。"))
                      .arg(qulonglong(verdict.witnessRowCount))
                      .arg(qulonglong(verdict.originalRowCount))
                      .arg(qulonglong(verdict.rewrittenRowCount));
      } else if (verdict.status == quesail::sql::optimizer::EquivalenceStatus::NotEquivalent &&
                 verdict.counterexample) {
        const auto &ce = *verdict.counterexample;
        summary = quesail::trText(QStringLiteral("边界等价校验发现差异：%1"))
                      .arg(QString::fromStdString(ce.reason));
        detail = quesail::trText(QStringLiteral("反例第 %1 行 · 原输出：%2 · 改写输出：%3（样本：%4）"))
                     .arg(qulonglong(ce.rowIndex + 1))
                     .arg(QString::fromStdString(ce.expectedRow),
                          QString::fromStdString(ce.actualRow),
                          QString::fromStdString(ce.witnessSummary));
      } else {
        const QString reason = !verdict.diagnostics.empty()
                                   ? QString::fromStdString(verdict.diagnostics.front().message)
                                   : QString::fromLatin1(quesail::sql::optimizer::equivalenceStatusName(verdict.status));
        summary = quesail::trText(QStringLiteral("当前语句暂不支持本地边界等价校验：%1"))
                      .arg(reason);
      }
    } catch (const std::exception &e) {
      summary = quesail::trText(QStringLiteral("边界等价校验异常：%1")).arg(QString::fromUtf8(e.what()));
    } catch (...) {
      summary = quesail::trText(QStringLiteral("边界等价校验发生未知异常。"));
    }
    emit finished(statusCode, summary, detail);
    conversionSlots.release();
  }
signals:
  void finished(int statusCode, const QString &summary, const QString &counterexampleDetail);
};
class ConversionDialog final : public quesail::ui::Dialog {
  sc::Dialect initial;
  quesail::DatabaseKind sourceKind;
  sc::ServerVersionOptions sourceVersions;
  sc::NameResolutionContext names;
  quesail::MetadataSnapshotPtr snapshot;
  sc::FormatStyle formatting;
  quesail::ui::Select *sourceDialect, *targetDialect, *targetVersion, *targetCompatibility;
  quesail::ui::Select *sourceAnsiNulls, *targetAnsiNulls, *conversionMode;
  QLabel *compatibilityLabel;
  QLabel *sourceAnsiNullsLabel, *targetAnsiNullsLabel;
  SqlEditor *source;
  SqlReadOnlyView *output;
  QPlainTextEdit *model;
  QListWidget *diagnostics, *changes;
  QLabel *status, *fidelitySummary;
  quesail::ui::Button *convert, *cancel, *verifyEquivalence, *copy, *save;
  quesail::ui::TextInput *from, *to;
  QCheckBox *ddl, *canonicalMatrix, *topologicalPipeline, *preserveComments;
  std::shared_ptr<std::atomic_bool> active;
  std::uint64_t revision = 0;
  sc::ServerVersionOptions currentSourceVersions() const {
    const auto dialect = static_cast<sc::Dialect>(sourceDialect->currentData().toInt());
    const auto extension = static_cast<sc::SqlExtension>(sourceDialect->currentData(Qt::UserRole + 1).toInt());
    return dialect == initial && extension == quesail::compilerExtensionFor(sourceKind) ?
        sourceVersions : sc::ServerVersionOptions{};
  }
  void configureSourceEditor() {
    const auto kind = sourceDialect->currentData(Qt::UserRole + 2).value<quesail::DatabaseKind>();
    source->setDiagnosticContext(kind, {}, {}, false, currentSourceVersions());
  }
  quesail::DatabaseKind targetKind() const {
    return targetDialect->currentData(Qt::UserRole + 1).value<quesail::DatabaseKind>();
  }
  void setAnsiNullsVisibility() {
    const bool sourceIsSqlServer = sourceDialect->currentData().toInt() == int(sc::Dialect::SQLServer);
    const bool targetIsSqlServer = targetKind() == quesail::DatabaseKind::SQLServer;
    sourceAnsiNullsLabel->setVisible(sourceIsSqlServer);
    sourceAnsiNulls->setVisible(sourceIsSqlServer);
    targetAnsiNullsLabel->setVisible(targetIsSqlServer);
    targetAnsiNulls->setVisible(targetIsSqlServer);
  }
  sc::ServerVersionOptions targetVersionOptions() const {
    const auto version = targetVersion->currentData().value<quesail::DatabaseVersion>();
    auto result = quesail::compilerServerVersions(targetKind(), version, quesail::DatabaseVersion::Unknown,
                                                  targetVersion->currentData(Qt::UserRole + 1).toString());
    if (targetKind() == quesail::DatabaseKind::SQLServer && targetCompatibility->currentData().isValid())
      result.sqlServerCompatibilityLevel = targetCompatibility->currentData().toInt();
    return result;
  }
  void setTargetCompatibilityChoices() {
    const QSignalBlocker blocked(targetCompatibility);
    const auto previous = targetCompatibility->currentData();
    const bool sqlServer = targetKind() == quesail::DatabaseKind::SQLServer;
    compatibilityLabel->setVisible(sqlServer);
    targetCompatibility->setVisible(sqlServer);
    targetCompatibility->clear();
    targetCompatibility->addItem("未指定");
    if (!sqlServer) return;
    const auto server = targetVersionOptions().sqlServerMajor;
    for (int level = server.value_or(17) * 10; level >= 100; level -= 10)
      targetCompatibility->addItem(QString::number(level), level);
    if (previous.isValid()) {
      const auto index = targetCompatibility->findData(previous);
      if (index >= 0) targetCompatibility->setCurrentIndex(index);
    }
  }
  void setTargetVersionChoices() {
    const QSignalBlocker blocked(targetVersion);
    targetVersion->clear();
    targetVersion->addItem("未指定", QVariant::fromValue(quesail::DatabaseVersion::Auto));
    const auto kind = targetKind();
    for (const auto &version : quesail::versionsFor(kind)) {
      if (quesail::compilerServerVersions(kind, version.version, quesail::DatabaseVersion::Unknown, {}) ==
          sc::ServerVersionOptions{}) continue;
      targetVersion->addItem(QString::fromUtf8(version.name), QVariant::fromValue(version.version));
      if (version.version == quesail::DatabaseVersion::Oracle19) {
        targetVersion->addItem("Oracle 19.28", QVariant::fromValue(version.version));
        targetVersion->setItemData(targetVersion->count() - 1, QString("19.28"), Qt::UserRole + 1);
      } else if (version.version == quesail::DatabaseVersion::TiDB8) {
        targetVersion->addItem("TiDB 8.5.7", QVariant::fromValue(version.version));
        targetVersion->setItemData(targetVersion->count() - 1, QString("TiDB 8.5.7"), Qt::UserRole + 1);
      }
    }
    targetVersion->setEnabled(targetVersion->count() > 1);
    setTargetCompatibilityChoices();
  }
  void invalidate() {
    ++revision;
    if (active)
      active->store(true);
    active.reset();
    output->setSourceSql({});
    model->clear();
    diagnostics->clear();
    changes->clear();
    copy->setEnabled(false);
    save->setEnabled(false);
    if (verifyEquivalence) verifyEquivalence->setEnabled(false);
    cancel->setEnabled(false);
    convert->setEnabled(true);
    status->setText("更改后请重新转换；原查询不会被修改。");
    fidelitySummary->clear();
  }
  void runEquivalenceCheck() {
    const QString outSql = output->toPlainText().trimmed();
    if (outSql.isEmpty()) return;
    if (!conversionSlots.tryAcquire()) {
      status->setText(quesail::trText(QStringLiteral("校验任务较多，请稍后再试。")));
      return;
    }
    auto *task = new EquivalenceVerifyTask;
    task->source = static_cast<sc::Dialect>(sourceDialect->currentData().toInt());
    task->sourceExt = static_cast<sc::SqlExtension>(sourceDialect->currentData(Qt::UserRole + 1).toInt());
    task->target = static_cast<sc::Dialect>(targetDialect->currentData().toInt());
    task->targetExt = quesail::compilerExtensionFor(targetKind());
    task->names = names;
    task->snapshot = snapshot;
    task->originalSql = source->toPlainText();
    task->rewrittenSql = outSql;
    const auto stamp = revision;
    verifyEquivalence->setEnabled(false);
    status->setText(quesail::trText(QStringLiteral("正在执行本地边界等价校验")));
    connect(task, &EquivalenceVerifyTask::finished, this,
            [this, stamp](int statusCode, const QString &summary, const QString &detail) {
              if (stamp != revision) return;
              verifyEquivalence->setEnabled(!output->toPlainText().trimmed().isEmpty());
              status->setText(summary);
              auto *item = new QListWidgetItem(
                  detail.isEmpty() ? summary : (summary + QStringLiteral("\n") + detail),
                  diagnostics);
              if (statusCode == int(quesail::sql::optimizer::EquivalenceStatus::NotEquivalent)) {
                item->setForeground(QColor(quesail::activeThemeSpec().colors.danger));
              } else if (statusCode == int(quesail::sql::optimizer::EquivalenceStatus::Equivalent)) {
                item->setForeground(QColor(quesail::activeThemeSpec().colors.success));
              }
            }, Qt::QueuedConnection);
    conversionPool().start(task);
  }
  void start() {
    invalidate();
    if (source->toPlainText().toUtf8().size() > 1024 * 1024) {
      status->setText("单次转换上限为 1 MiB，请选择较小的完整脚本。");
      return;
    }
    if (!conversionSlots.tryAcquire()) {
      status->setText("转换任务较多，请稍后再试。");
      return;
    }
    static const int registered = qRegisterMetaType<sc::ConversionResult>();
    Q_UNUSED(registered);
    auto *task = new ConversionTask;
    task->source =
        static_cast<sc::Dialect>(sourceDialect->currentData().toInt());
    task->extension = static_cast<sc::SqlExtension>(
        sourceDialect->currentData(Qt::UserRole + 1).toInt());
    task->target =
        static_cast<sc::Dialect>(targetDialect->currentData().toInt());
    task->sourceVersions = currentSourceVersions();
    task->targetVersions = targetVersionOptions();
    task->targetExtension = quesail::compilerExtensionFor(targetKind());
    if (task->source == sc::Dialect::SQLServer && sourceAnsiNulls->currentData().isValid())
      task->sourceAnsiNulls = sourceAnsiNulls->currentData().toBool();
    if (task->target == sc::Dialect::SQLServer && targetAnsiNulls->currentData().isValid())
      task->targetAnsiNulls = targetAnsiNulls->currentData().toBool();
    task->text = source->toPlainText();
    task->style = formatting;
    task->names = names;
    task->snapshot = snapshot;
    task->allowDdl = ddl->isChecked();
    task->enableCanonicalMatrix = canonicalMatrix->isChecked();
    task->preserveCommentsAndLayout = preserveComments && preserveComments->isChecked();
    task->mode = static_cast<sc::ConversionMode>(conversionMode->currentData().toInt());
    task->topologicalSchema = topologicalPipeline->isChecked();
    task->fromQualifier = from->text().trimmed();
    task->toQualifier = to->text().trimmed();
    active = task->cancel;
    auto flag = active;
    const auto stamp = revision;
    connect(this, &QObject::destroyed, [flag] { flag->store(true); });
    convert->setEnabled(false);
    cancel->setEnabled(true);
    status->setText("正在本地解析、绑定变量、转换并验证目标语法…");
    connect(
        task, &ConversionTask::completed, this,
        [this, stamp](const sc::ConversionResult &result, bool usedIrPipeline) {
          if (stamp != revision)
            return;
          active.reset();
          convert->setEnabled(true);
          cancel->setEnabled(false);
          const QString pipelineLabel =
              result.losslessPatched
                  ? quesail::trText(QStringLiteral("CST 无损补丁"))
                  : (usedIrPipeline
                         ? quesail::trText(QStringLiteral("Rel/Rex IR 语义转译"))
                         : quesail::trText(QStringLiteral("AST 语法转译")));
          const auto showFidelity = [this, pipelineLabel](const sc::ConversionFidelityReport &fid, bool fallbackOverall = false) {
            if (!fid.entries.empty() || fid.approximateCount > 0 ||
                fid.manualReviewCount > 0 || fid.unsupportedCount > 0 ||
                fid.equivalentCount > 0 || fid.exactCount > 0) {
              fidelitySummary->setText(
                  quesail::trText(QStringLiteral("管线：%1 · 保真度评估（%2）：完全一致 %3 · 等价 %4 · 近似 %5 · 需人工复核 %6 · 不支持 %7"))
                      .arg(pipelineLabel, localizeFidelityLevel(fid.overall))
                      .arg(qulonglong(fid.exactCount))
                      .arg(qulonglong(fid.equivalentCount))
                      .arg(qulonglong(fid.approximateCount))
                      .arg(qulonglong(fid.manualReviewCount))
                      .arg(qulonglong(fid.unsupportedCount)));
            } else if (fallbackOverall) {
              fidelitySummary->setText(
                  quesail::trText(QStringLiteral("管线：%1 · 保真度评估：%2"))
                      .arg(pipelineLabel, localizeFidelityLevel(fid.overall)));
            } else {
              fidelitySummary->setText(
                  quesail::trText(QStringLiteral("管线：%1")).arg(pipelineLabel));
            }
          };
          if (!result.ok()) {
            const bool hasPartialOutput = result.partial() && !result.sql.empty();
            if (hasPartialOutput) {
              output->setSourceSql(QString::fromStdString(result.sql));
              copy->setEnabled(true);
              save->setEnabled(true);
              verifyEquivalence->setEnabled(true);
              status->setText(
                  quesail::trText(QStringLiteral("部分语句已转换（等价 %1 · 降级 %2 · 需人工 %3），点击下方诊断定位原文。"))
                      .arg(qulonglong(result.equivalentStatements))
                      .arg(qulonglong(result.degradedStatements))
                      .arg(qulonglong(result.manualStatements)));
            } else {
              status->setText("转换失败：未生成部分结果。点击下方诊断定位原文。");
            }
            showFidelity(result.fidelity);
            const auto bytes = source->toPlainText().toUtf8();
            sc::SourceBuffer buffer(bytes.toStdString());
            for (const auto &d : result.diagnostics) {
              auto pos = buffer.position(d.range.begin);
              auto *item = new QListWidgetItem(
                  quesail::trText(QString("第 %1 行，第 %2 字节列：%3"))
                      .arg(qulonglong(pos.line))
                      .arg(qulonglong(pos.byteColumn))
                      .arg(QString::fromStdString(d.message)),
                  diagnostics);
              item->setData(Qt::UserRole, int(qMin<std::size_t>(d.range.begin,
                                                                bytes.size())));
              item->setData(Qt::UserRole + 1,
                            int(qMin<std::size_t>(d.range.end, bytes.size())));
            }
            return;
          }
          showFidelity(result.fidelity, true);
          output->setSourceSql(QString::fromStdString(result.sql));
          if (result.modelReportTruncated) {
            model->setPlainText("统一模型超过显示上限。转换后的 SQL 已生成并通过语法校验。");
          } else {
            auto json = QJsonDocument::fromJson(QByteArray::fromStdString(result.modelJson));
            model->setPlainText(json.isNull() ? QString::fromStdString(result.modelJson)
                                             : QString::fromUtf8(json.toJson(QJsonDocument::Indented)));
          }
          copy->setEnabled(true);
          save->setEnabled(true);
          verifyEquivalence->setEnabled(true);
          status->setText("目标语法验证通过；未执行。执行前仍须核对目标版本、字"
                          "段类型、排序规则和权限。");
          const auto bytes=source->toPlainText().toUtf8();
          sc::SourceBuffer buffer(bytes.toStdString());
          for(const auto& change:result.changes) {
            const auto line=buffer.position(change.origin.begin).line;
            auto* item=new QListWidgetItem(
              quesail::trText(QString("语句 %1 · 第 %2 行\n%3 → %4\n%5"))
                .arg(qulonglong(change.statement)).arg(qulonglong(line))
                .arg(QString::fromStdString(change.before),QString::fromStdString(change.after),
                     changeReason(change.kind)),changes);
            item->setData(Qt::UserRole,int(qMin<std::size_t>(change.origin.begin,bytes.size())));
            item->setData(Qt::UserRole+1,int(qMin<std::size_t>(change.origin.end,bytes.size())));
          }
          for (const auto &entry : result.fidelity.entries) {
            const auto line = buffer.position(entry.range.begin).line;
            auto *item = new QListWidgetItem(
                quesail::trText(QStringLiteral("[%1 · %2] 语句 %3 · 第 %4 行\n%5 → %6\n%7"))
                    .arg(localizeFidelityLevel(entry.level),
                         QString::fromStdString(entry.category))
                    .arg(qulonglong(entry.statement))
                    .arg(qulonglong(line))
                    .arg(QString::fromStdString(entry.sourceConstruct),
                         QString::fromStdString(entry.targetConstruct),
                         QString::fromStdString(entry.detail)),
                changes);
            item->setData(Qt::UserRole, int(qMin<std::size_t>(entry.range.begin, bytes.size())));
            item->setData(Qt::UserRole + 1, int(qMin<std::size_t>(entry.range.end, bytes.size())));
          }
          if(result.changes.empty() && result.fidelity.entries.empty())
            new QListWidgetItem("此脚本使用通用语法，仅按目标方言生成和排版。",changes);
          if(result.changesTruncated)
            new QListWidgetItem("变更较多，列表只显示前 2048 项。",changes);
          for (const auto &note : result.notes)
            new QListWidgetItem(QString::fromStdString(note), diagnostics);
        },
        Qt::QueuedConnection);
    conversionPool().start(task);
  }

public:
  ConversionDialog(QWidget *parent, sc::Dialect dialect, const QString &text,
                   sc::NameResolutionContext names,
                   quesail::MetadataSnapshotPtr snapshot, sc::FormatStyle style,
                   quesail::ui::ExportContext exportContext, quesail::DatabaseKind kind,
                   sc::ServerVersionOptions versions)
      : quesail::ui::Dialog(parent), initial(dialect), sourceKind(kind), sourceVersions(std::move(versions)),
        names(std::move(names)), snapshot(std::move(snapshot)), formatting(std::move(style)) {
    setObjectName("sqlConversionDialog");
    setWindowTitle("SQL 转换");
    resize(1240, 820);
    setMinimumSize(820, 600);
    auto *layout = new QVBoxLayout(this);
    auto *context = new QHBoxLayout;
    sourceDialect = new quesail::ui::Select;
    sourceDialect->setObjectName("conversionSourceDialect");
    targetDialect = new quesail::ui::Select;
    targetDialect->setObjectName("conversionTargetDialect");
    using Kind = quesail::DatabaseKind;
    for (auto engine : {Kind::MySQL, Kind::PostgreSQL, Kind::Oracle, Kind::SQLServer,
                        Kind::SQLite, Kind::MariaDB, Kind::OceanBase, Kind::OceanBaseOracle,
                        Kind::TiDB, Kind::H2, Kind::Db2, Kind::Firebird, Kind::Dameng, Kind::Trino, Kind::PrestoSql}) {
      const auto d = quesail::compilerDialectFor(engine);
      if (!d) continue;
      const auto label = quesail::databaseKindName(engine);
      sourceDialect->addItem(label, int(*d));
      sourceDialect->setItemData(sourceDialect->count() - 1, int(quesail::compilerExtensionFor(engine)), Qt::UserRole + 1);
      sourceDialect->setItemData(sourceDialect->count() - 1, QVariant::fromValue(engine), Qt::UserRole + 2);
      targetDialect->addItem(label, int(*d));
      targetDialect->setItemData(targetDialect->count() - 1, QVariant::fromValue(engine), Qt::UserRole + 1);
    }
    sourceDialect->setCurrentIndex(sourceDialect->findData(int(initial)));
    const auto sourceExtension = quesail::compilerExtensionFor(sourceKind);
    const auto sourceItem = sourceDialect->findData(QVariant::fromValue(sourceKind), Qt::UserRole + 2);
    if (sourceItem >= 0) sourceDialect->setCurrentIndex(sourceItem);
    else if (sourceKind != Kind::Unknown &&
             (sourceExtension != sc::SqlExtension::None || sourceDialect->findData(int(initial)) < 0)) {
      sourceDialect->addItem(quesail::databaseKindName(sourceKind), int(initial));
      const int index = sourceDialect->count() - 1;
      sourceDialect->setItemData(index, int(sourceExtension), Qt::UserRole + 1);
      sourceDialect->setItemData(index, QVariant::fromValue(sourceKind), Qt::UserRole + 2);
      sourceDialect->setCurrentIndex(index);
    }
    targetDialect->setCurrentIndex(targetDialect->findData(
        int(initial == sc::Dialect::PostgreSQL ? sc::Dialect::MySQL
                                               : sc::Dialect::PostgreSQL)));
    context->addWidget(new QLabel("源方言"));
    context->addWidget(sourceDialect);
    context->addWidget(new QLabel("→ 目标方言"));
    context->addWidget(targetDialect);
    context->addStretch();
    convert = new quesail::ui::Button("转换 SQL", "convertSqlNow");
    cancel = new quesail::ui::Button("取消转换", "cancelSqlConversion");
    verifyEquivalence = new quesail::ui::Button(quesail::trText(QStringLiteral("边界等价校验")), "verifySqlEquivalence");
    verifyEquivalence->setEnabled(false);
    context->addWidget(convert);
    context->addWidget(cancel);
    context->addWidget(verifyEquivalence);
    layout->addLayout(context);
    auto *versionsLayout = new QHBoxLayout;
    versionsLayout->addWidget(new QLabel("目标版本"));
    targetVersion = new quesail::ui::Select;
    targetVersion->setObjectName("conversionTargetVersion");
    versionsLayout->addWidget(targetVersion);
    compatibilityLabel = new QLabel("目标兼容级别");
    versionsLayout->addWidget(compatibilityLabel);
    targetCompatibility = new quesail::ui::Select;
    targetCompatibility->setObjectName("conversionTargetCompatibility");
    versionsLayout->addWidget(targetCompatibility);
    const auto ansiNullsSelector = [&](const char *label, const char *objectName, QLabel *&text) {
      text = new QLabel(QString::fromUtf8(label));
      auto *select = new quesail::ui::Select;
      select->setObjectName(QString::fromLatin1(objectName));
      select->addItem("未指定");
      select->addItem("ON", true);
      select->addItem("OFF", false);
      versionsLayout->addWidget(text);
      versionsLayout->addWidget(select);
      return select;
    };
    sourceAnsiNulls = ansiNullsSelector("源 ANSI_NULLS", "conversionSourceAnsiNulls", sourceAnsiNullsLabel);
    targetAnsiNulls = ansiNullsSelector("目标 ANSI_NULLS", "conversionTargetAnsiNulls", targetAnsiNullsLabel);
    versionsLayout->addStretch();
    layout->addLayout(versionsLayout);
    setTargetVersionChoices();
    setAnsiNullsVisibility();
    auto *mappings = new QHBoxLayout;
    from = new quesail::ui::TextInput;
    to = new quesail::ui::TextInput;
    from->setObjectName("conversionFromQualifier");
    to->setObjectName("conversionToQualifier");
    from->setPlaceholderText("原数据库 / Schema（可选，名称须与解析结果一致）");
    to->setPlaceholderText("目标 Schema；留空则移除限定");
    mappings->addWidget(new QLabel("名称映射"));
    mappings->addWidget(from);
    mappings->addWidget(new QLabel("→"));
    mappings->addWidget(to);
    layout->addLayout(mappings);
    auto *optionsRow = new QHBoxLayout;
    optionsRow->addWidget(new QLabel("转换模式"));
    conversionMode = new quesail::ui::Select;
    conversionMode->setObjectName("conversionMode");
    conversionMode->addItem("严格模式（语义等价）", int(sc::ConversionMode::Strict));
    conversionMode->addItem("可移植迁移模式（Portable）", int(sc::ConversionMode::Portable));
    conversionMode->addItem("尽力转换（带人工标注）", int(sc::ConversionMode::BestEffortAnnotated));
    optionsRow->addWidget(conversionMode);
    topologicalPipeline = new QCheckBox("按依赖拓扑重排整库脚本");
    topologicalPipeline->setObjectName("conversionTopologicalSchema");
    topologicalPipeline->setToolTip(
        "按序列/类型、表、视图、索引与循环外键、过程/触发器顺序编排整库迁移脚本");
    optionsRow->addWidget(topologicalPipeline);
    canonicalMatrix = new QCheckBox("启用规范函数与跨方言映射矩阵");
    canonicalMatrix->setObjectName("conversionCanonicalFunctionMatrix");
    canonicalMatrix->setToolTip(
        "启用后尝试通过规范函数矩阵映射跨方言内建函数并输出保真度评估。");
    optionsRow->addWidget(canonicalMatrix);
    preserveComments = new QCheckBox("保留注释与排版");
    preserveComments->setObjectName("conversionPreserveCommentsAndLayout");
    preserveComments->setToolTip(
        "启用后在目标方言允许时优先采用 CST 手术级补丁，保留源 SQL 注释与原始排版。");
    optionsRow->addWidget(preserveComments);
    optionsRow->addStretch();
    layout->addLayout(optionsRow);
    ddl = new QCheckBox(
        "允许 DDL 事务行为变化（隐式提交 / 可回滚不同，须人工审核）");
    ddl->setObjectName("conversionAllowDdlTransactionChange");
    layout->addWidget(ddl);
    auto *splitter = new QSplitter;
    auto *left = new QWidget;
    auto *leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->addWidget(new QLabel("源 SQL（选区或全文副本；不要求对象已存在）"));
    source = new SqlEditor;
    source->setObjectName("conversionSource");
    configureSourceEditor();
    source->setPlainText(text);
    leftLayout->addWidget(source);
    splitter->addWidget(left);
    auto *right = new QTabWidget;
    output = new SqlReadOnlyView;
    output->setDatabaseKind(targetKind());
    output->setObjectName("conversionOutput");
    output->setPlaceholderText(
        "全部语句转换并验证通过后，在这里显示目标 SQL。");
    model = new QPlainTextEdit;
    model->setReadOnly(true);
    model->setObjectName("conversionModel");
    output->setFormatStyle(formatting);
    right->addTab(output->withActions(false), "目标 SQL");
    changes = new QListWidget;
    changes->setObjectName("conversionChanges");
    changes->setWordWrap(true);
    right->addTab(changes, "变更说明");
    right->addTab(model, "统一模型 / 过程作用域");
    splitter->addWidget(right);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 1);
    layout->addWidget(splitter, 1);
    status = new QLabel;
    status->setWordWrap(true);
    status->setObjectName("conversionStatus");
    layout->addWidget(status);
    fidelitySummary = new QLabel;
    fidelitySummary->setWordWrap(true);
    fidelitySummary->setObjectName("conversionFidelitySummary");
    layout->addWidget(fidelitySummary);
    diagnostics = new QListWidget;
    diagnostics->setObjectName("conversionDiagnostics");
    diagnostics->setMaximumHeight(120);
    layout->addWidget(diagnostics);
    auto *footer = new QHBoxLayout;
    footer->addStretch();
    copy = new quesail::ui::Button("复制目标 SQL", "copyConvertedSql");
    save = new quesail::ui::Button("导出 SQL", "saveConvertedSql");
    auto *close = new quesail::ui::Button("关闭", "closeSqlConversion");
    footer->addWidget(copy);
    footer->addWidget(save);
    footer->addWidget(close);
    layout->addLayout(footer);
    connect(convert, &QToolButton::clicked, this, [this] { start(); });
    connect(verifyEquivalence, &QToolButton::clicked, this, [this] { runEquivalenceCheck(); });
    connect(cancel, &QToolButton::clicked, this, [this] {
      invalidate();
      status->setText("转换已取消。");
    });
    connect(close, &QToolButton::clicked, this, &QDialog::reject);
    connect(copy, &QToolButton::clicked, output, &SqlReadOnlyView::copySql);
    connect(save, &QToolButton::clicked, this, [this, exportContext] {
      auto path = quesail::ui::chooseExportFile(this, "导出转换后的 SQL",
                                                exportContext, "SQL转换", "SQL (*.sql)");
      if (path.isEmpty())
        return;
      QSaveFile file(path);
      auto bytes = output->toPlainText().toUtf8();
      if (!file.open(QIODevice::WriteOnly) ||
          file.write(bytes) != bytes.size() || !file.commit())
        quesail::ui::MessageDialog::warning(this, "导出失败", file.errorString());
    });
    connect(source, &QPlainTextEdit::textChanged, this,
            [this] { invalidate(); });
    connect(from, &QLineEdit::textChanged, this, [this] { invalidate(); });
    connect(to, &QLineEdit::textChanged, this, [this] { invalidate(); });
    connect(sourceDialect, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this] {
              configureSourceEditor();
              setAnsiNullsVisibility();
              invalidate();
            });
    connect(targetDialect, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this] {
              output->setDatabaseKind(targetKind());
              setTargetVersionChoices();
              setAnsiNullsVisibility();
              invalidate();
            });
    connect(targetVersion, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
      setTargetCompatibilityChoices();
      invalidate();
    });
    connect(targetCompatibility, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { invalidate(); });
    connect(sourceAnsiNulls, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { invalidate(); });
    connect(targetAnsiNulls, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { invalidate(); });
    connect(ddl, &QCheckBox::toggled, this, [this] { invalidate(); });
    connect(canonicalMatrix, &QCheckBox::toggled, this, [this] { invalidate(); });
    connect(conversionMode, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { invalidate(); });
    connect(topologicalPipeline, &QCheckBox::toggled, this, [this] { invalidate(); });
    const auto locate = [this](QListWidgetItem *item) {
          if (!item->data(Qt::UserRole).isValid())
            return;
          const auto bytes = source->toPlainText().toUtf8();
          const int begin = item->data(Qt::UserRole).toInt();
          const int end = item->data(Qt::UserRole + 1).toInt();
          if (begin < 0 || end < begin || end > bytes.size()) return;
          auto cursor = source->textCursor();
          const auto start = quesail::ui::editorLength({bytes.constData(), std::size_t(begin)});
          cursor.setPosition(start);
          cursor.setPosition(start + quesail::ui::editorLength({bytes.constData() + begin, std::size_t(end - begin)}),
                             QTextCursor::KeepAnchor);
          source->setTextCursor(cursor);
          source->setFocus();
        };
    connect(diagnostics,&QListWidget::itemClicked,this,locate);
    connect(changes,&QListWidget::itemClicked,this,locate);
    invalidate();
  }
  ~ConversionDialog() override {
    if (active)
      active->store(true);
  }
};
} // namespace
void showSqlConversion(QWidget *parent, sc::Dialect dialect,
                       const QString &source, sc::NameResolutionContext names,
                       quesail::MetadataSnapshotPtr snapshot, sc::FormatStyle formatting,
                       quesail::ui::ExportContext exportContext, quesail::DatabaseKind kind,
                       sc::ServerVersionOptions sourceVersions) {
  ConversionDialog dialog(parent, dialect, source, std::move(names),
                          std::move(snapshot),std::move(formatting),std::move(exportContext),kind,std::move(sourceVersions));
  dialog.exec();
}
#include "sql_conversion.moc"
