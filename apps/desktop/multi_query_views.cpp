#include "multi_query_pane.hpp"

#include "components.hpp"
#include "chrome_buttons.hpp"
#include "main_window_internal.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/result_export.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
#include "quesail/ui_theme.hpp"
#include "quesail/xlsx_codec.hpp"
#include "quick_action_icons.hpp"
#include "result_grid.hpp"
#include "result_model.hpp"

#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSaveFile>
#include <QSet>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStyle>
#include <QTabWidget>
#include <QTableView>
#include <QTextCursor>
#include <QThread>
#include <QUuid>
#include <QVBoxLayout>

using namespace quesail;

namespace {

QColor conversionStatusColor(MultiQueryConversionStatus status) {
    const auto &c = quesail::activeThemeSpec().colors;
    switch (status) {
    case MultiQueryConversionStatus::Direct:
        return QColor(c.textSecondary);
    case MultiQueryConversionStatus::Equivalent:
    case MultiQueryConversionStatus::Custom:
        return QColor(c.success);
    case MultiQueryConversionStatus::Degraded:
        return QColor(c.warning);
    case MultiQueryConversionStatus::ManualRequired:
    case MultiQueryConversionStatus::Failed:
        return QColor(c.danger);
    }
    return QColor(c.textPrimary);
}

QColor targetStateColor(MultiQueryTargetState state) {
    const auto &c = quesail::activeThemeSpec().colors;
    switch (state) {
    case MultiQueryTargetState::Succeeded:
        return QColor(c.success);
    case MultiQueryTargetState::Failed:
        return QColor(c.danger);
    case MultiQueryTargetState::Cancelled:
    case MultiQueryTargetState::Skipped:
        return QColor(c.warning);
    case MultiQueryTargetState::Running:
    case MultiQueryTargetState::Connecting:
    case MultiQueryTargetState::Authenticating:
        return QColor(c.accentText);
    case MultiQueryTargetState::Pending:
        return QColor(c.textMuted);
    }
    return QColor(c.textPrimary);
}

QString formatNamespaceLabel(const QString &db, const QString &schema) {
    if (!db.isEmpty() && !schema.isEmpty())
        return db + QLatin1Char('.') + schema;
    return !db.isEmpty() ? db : schema;
}

} // namespace

MultiQueryTargetModel::MultiQueryTargetModel(QObject *parent) : QAbstractTableModel(parent) {}

int MultiQueryTargetModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : visibleIndices_.size();
}

int MultiQueryTargetModel::columnCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : ColCount;
}

QVariant MultiQueryTargetModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= visibleIndices_.size())
        return {};
    const int srcRow = visibleIndices_.at(index.row());
    const auto &row = rows_.at(srcRow);
    const auto caps = multiQueryScopeCapabilities(row.spec.driver);
    const auto &colors = quesail::activeThemeSpec().colors;

    if (role == Qt::CheckStateRole) {
        if (index.column() == ColCheck)
            return row.spec.enabled ? Qt::Checked : Qt::Unchecked;
        if (index.column() == ColAllowReadOnlyWrite && row.spec.readOnly)
            return row.spec.allowReadOnlyWriteOverride ? Qt::Checked : Qt::Unchecked;
        return {};
    }

    if (role == Qt::DecorationRole && index.column() == ColConnection)
        return quesail::ui::connectionListIcon(row.spec.driver);

    if (role == Qt::ForegroundRole) {
        if (index.column() == ColSqlStatus) {
            if (row.hasPrepared)
                return row.prepared.blocked ? QColor(colors.danger)
                                            : conversionStatusColor(row.prepared.conversionStatus);
            return QColor(colors.textMuted);
        }
        if (index.column() == ColConnection && row.spec.environment == ConnectionEnvironment::Production)
            return QColor(colors.badgeProdFg);
        if ((index.column() == ColDatabase && !caps.supportsDatabase) ||
            (index.column() == ColSchema && !caps.supportsSchema)) {
            return QColor(colors.textMuted);
        }
    }

    if (role == Qt::ToolTipRole) {
        if (row.hasPrepared && !row.prepared.blockedReason.isEmpty())
            return row.prepared.blockedReason;
        if (row.hasPrepared && !row.prepared.conversionSummary.isEmpty())
            return row.prepared.conversionSummary;
        if (index.column() == ColAllowReadOnlyWrite && row.spec.readOnly)
            return quesail::trText(QStringLiteral("此连接为只读模式，取消全局只读保护后还需在此手动允许写入"));
    }

    if (role != Qt::DisplayRole && role != Qt::EditRole)
        return {};

    switch (index.column()) {
    case ColCheck:
        return {};
    case ColConnection: {
        QString label = row.spec.profileName;
        if (role == Qt::DisplayRole) {
            QStringList tags;
            if (row.spec.environment != ConnectionEnvironment::Unspecified)
                tags << quesail::trText(connectionEnvironmentLabel(row.spec.environment));
            if (row.spec.readOnly)
                tags << quesail::trText(QStringLiteral("只读"));
            if (!tags.isEmpty())
                label = QStringLiteral("%1 [%2]").arg(label, tags.join(QStringLiteral(", ")));
        }
        return label;
    }
    case ColDriver:
        return databaseKindName(row.spec.driver);
    case ColDatabase:
        if (!caps.supportsDatabase && role == Qt::DisplayRole)
            return QStringLiteral("-");
        return row.spec.database;
    case ColSchema:
        if (!caps.supportsSchema && role == Qt::DisplayRole)
            return QStringLiteral("-");
        return row.spec.schema;
    case ColSqlStatus: {
        if (row.spec.sqlMode == MultiQuerySqlMode::CustomOverride && !row.spec.customSql.trimmed().isEmpty())
            return quesail::trText(QStringLiteral("已覆写"));
        if (row.hasPrepared) {
            const QString convLabel = multiQueryConversionStatusLabel(row.prepared.conversionStatus);
            return row.prepared.blocked
                ? quesail::trText(QStringLiteral("%1（已拦截）")).arg(convLabel)
                : convLabel;
        }
        return quesail::trText(QStringLiteral("待预览"));
    }
    case ColAllowReadOnlyWrite:
        if (!row.spec.readOnly)
            return quesail::trText(QStringLiteral("非只读"));
        return row.spec.allowReadOnlyWriteOverride
            ? quesail::trText(QStringLiteral("已手动允许"))
            : quesail::trText(QStringLiteral("禁止写入"));
    default:
        break;
    }
    return {};
}

QVariant MultiQueryTargetModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (role != Qt::DisplayRole || orientation != Qt::Horizontal)
        return {};
    switch (section) {
    case ColCheck:
        return quesail::trText(QStringLiteral("选用"));
    case ColConnection:
        return quesail::trText(QStringLiteral("连接名称"));
    case ColDriver:
        return quesail::trText(QStringLiteral("数据库类型"));
    case ColDatabase:
        return quesail::trText(QStringLiteral("数据库"));
    case ColSchema:
        return QStringLiteral("Schema");
    case ColSqlStatus:
        return quesail::trText(QStringLiteral("SQL 状态"));
    case ColAllowReadOnlyWrite:
        return quesail::trText(QStringLiteral("允许只读写入"));
    default:
        return {};
    }
}

Qt::ItemFlags MultiQueryTargetModel::flags(const QModelIndex &index) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= visibleIndices_.size())
        return Qt::NoItemFlags;
    const auto &row = rows_.at(visibleIndices_.at(index.row()));
    const auto caps = multiQueryScopeCapabilities(row.spec.driver);
    Qt::ItemFlags f = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
    if (index.column() == ColCheck)
        f |= Qt::ItemIsUserCheckable;
    else if (index.column() == ColAllowReadOnlyWrite && row.spec.readOnly)
        f |= Qt::ItemIsUserCheckable;
    else if ((index.column() == ColDatabase && caps.supportsDatabase) ||
             (index.column() == ColSchema && caps.supportsSchema))
        f |= Qt::ItemIsEditable;
    return f;
}

bool MultiQueryTargetModel::setData(const QModelIndex &index, const QVariant &value, int role) {
    if (!index.isValid() || index.row() < 0 || index.row() >= visibleIndices_.size())
        return false;
    const int srcRow = visibleIndices_.at(index.row());
    auto &row = rows_[srcRow];

    if (role == Qt::CheckStateRole) {
        const bool checked = (value.toInt() == Qt::Checked);
        if (index.column() == ColCheck) {
            row.spec.enabled = checked;
            emit dataChanged(index, index, {Qt::CheckStateRole});
            emit targetsEdited();
            return true;
        }
        if (index.column() == ColAllowReadOnlyWrite && row.spec.readOnly) {
            row.spec.allowReadOnlyWriteOverride = checked;
            row.hasPrepared = false;
            emit dataChanged(index, this->index(index.row(), ColCount - 1));
            emit targetsEdited();
            return true;
        }
        return false;
    }

    if (role == Qt::EditRole) {
        const QString text = value.toString().trimmed();
        if (index.column() == ColDatabase) {
            row.spec.database = text;
            row.hasPrepared = false;
            emit dataChanged(index, index);
            emit targetsEdited();
            return true;
        }
        if (index.column() == ColSchema) {
            row.spec.schema = text;
            row.hasPrepared = false;
            emit dataChanged(index, index);
            emit targetsEdited();
            return true;
        }
    }
    return false;
}

void MultiQueryTargetModel::setRows(QVector<MultiQueryTargetRow> rows) {
    beginResetModel();
    rows_ = std::move(rows);
    rebuildVisible();
    endResetModel();
}

void MultiQueryTargetModel::setFilter(const QString &text, std::optional<ConnectionEnvironment> envFilter) {
    beginResetModel();
    filterText_ = text.trimmed();
    envFilter_ = envFilter;
    rebuildVisible();
    endResetModel();
}

int MultiQueryTargetModel::sourceRowForVisible(int visibleRow) const {
    if (visibleRow < 0 || visibleRow >= visibleIndices_.size())
        return -1;
    return visibleIndices_.at(visibleRow);
}

int MultiQueryTargetModel::visibleRowForTargetId(const QString &targetId) const {
    for (int v = 0; v < visibleIndices_.size(); ++v) {
        if (rows_.at(visibleIndices_.at(v)).spec.targetId == targetId)
            return v;
    }
    return -1;
}

void MultiQueryTargetModel::notifyTargetChanged(int sourceRow) {
    const int vRow = visibleIndices_.indexOf(sourceRow);
    if (vRow >= 0)
        emit dataChanged(index(vRow, 0), index(vRow, ColCount - 1));
}

void MultiQueryTargetModel::notifyAllChanged() {
    if (!visibleIndices_.isEmpty())
        emit dataChanged(index(0, 0), index(visibleIndices_.size() - 1, ColCount - 1));
}

void MultiQueryTargetModel::rebuildVisible() {
    visibleIndices_.clear();
    for (int i = 0; i < rows_.size(); ++i) {
        const auto &spec = rows_.at(i).spec;
        if (envFilter_.has_value() && spec.environment != *envFilter_)
            continue;
        if (!filterText_.isEmpty()) {
            const bool matchName = spec.profileName.contains(filterText_, Qt::CaseInsensitive);
            const bool matchDriver = databaseKindName(spec.driver).contains(filterText_, Qt::CaseInsensitive);
            const bool matchDb = spec.database.contains(filterText_, Qt::CaseInsensitive);
            const bool matchSchema = spec.schema.contains(filterText_, Qt::CaseInsensitive);
            if (!matchName && !matchDriver && !matchDb && !matchSchema)
                continue;
        }
        visibleIndices_.push_back(i);
    }
}

MultiQuerySummaryModel::MultiQuerySummaryModel(QObject *parent) : QAbstractTableModel(parent) {}

int MultiQuerySummaryModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : outcomes_.size();
}

int MultiQuerySummaryModel::columnCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : ColCount;
}

QString formatOutcomeMessageBody(const MultiQueryTargetOutcome &o) {
    const QString err = o.error.isEmpty() ? QString() : quesail::ui::translateErrorText(o.error);
    const QString warn = o.warnings.join(QLatin1Char('\n'));
    if (!err.isEmpty() && !warn.isEmpty())
        return err + QStringLiteral("\n\n") + warn;
    if (!err.isEmpty())
        return err;
    if (!warn.isEmpty())
        return warn;
    if (o.state == MultiQueryTargetState::Succeeded)
        return quesail::trText(QStringLiteral("完成 %1 条语句")).arg(o.executedStatements);
    return multiQueryTargetStateLabel(o.state);
}

QString singleLinePreview(const QString &text) {
    QString out = text;
    out.replace(QLatin1Char('\r'), QLatin1Char(' '));
    out.replace(QLatin1Char('\n'), QLatin1Char(' '));
    return out.simplified();
}

void setSeverityProperty(QLabel *label, const QString &severity) {
    if (!label)
        return;
    if (label->property("sqlSeverity").toString() == severity)
        return;
    label->setProperty("sqlSeverity", severity);
    label->style()->unpolish(label);
    label->style()->polish(label);
}

QString formatOutcomeMetaHeader(const MultiQueryTargetOutcome &o) {
    const QString ns = (!o.database.isEmpty() && !o.schema.isEmpty())
        ? o.database + QLatin1Char('.') + o.schema
        : (!o.database.isEmpty() ? o.database : o.schema);
    if (ns.isEmpty()) {
        return quesail::trText(QStringLiteral("%1 · %2 · %3 · %4 ms"))
            .arg(o.profileName, databaseKindName(o.driver),
                 multiQueryTargetStateLabel(o.state))
            .arg(o.elapsedMs);
    }
    return quesail::trText(QStringLiteral("%1 · %2 (%3) · %4 · %5 ms"))
        .arg(o.profileName, databaseKindName(o.driver), ns,
             multiQueryTargetStateLabel(o.state))
        .arg(o.elapsedMs);
}

QVariant MultiQuerySummaryModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= outcomes_.size())
        return {};
    const auto &o = outcomes_.at(index.row());
    if (role == Qt::DecorationRole && index.column() == ColConnection)
        return quesail::ui::connectionListIcon(o.driver);
    if (role == Qt::ForegroundRole && index.column() == ColState)
        return targetStateColor(o.state);
    if (role == Qt::ForegroundRole && index.column() == ColMessage && !o.error.isEmpty())
        return QColor(quesail::activeThemeSpec().colors.danger);
    if (role == Qt::ToolTipRole) {
        if (index.column() == ColMessage) {
            return formatOutcomeMessageBody(o) + QLatin1Char('\n') +
                   quesail::trText(QStringLiteral("点击单元格查看完整消息并复制"));
        }
        if (!o.error.isEmpty() || !o.warnings.isEmpty())
            return formatOutcomeMessageBody(o);
    }
    if (role != Qt::DisplayRole)
        return {};

    switch (index.column()) {
    case ColConnection:
        return o.profileName;
    case ColDriver:
        return databaseKindName(o.driver);
    case ColNamespace:
        return formatNamespaceLabel(o.database, o.schema);
    case ColState:
        return multiQueryTargetStateLabel(o.state);
    case ColElapsed:
        return o.elapsedMs > 0 ? QStringLiteral("%1 ms").arg(o.elapsedMs) : QStringLiteral("-");
    case ColRows:
        return o.truncatedByLimit || o.truncatedByMemoryBudget
            ? quesail::trText(QStringLiteral("%1（已截断）")).arg(o.totalRows)
            : QVariant(o.totalRows);
    case ColAffected:
        return o.affectedRows;
    case ColMessage:
        return singleLinePreview(formatOutcomeMessageBody(o));
    default:
        break;
    }
    return {};
}

QVariant MultiQuerySummaryModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (role != Qt::DisplayRole || orientation != Qt::Horizontal)
        return {};
    switch (section) {
    case ColConnection:
        return quesail::trText(QStringLiteral("连接名称"));
    case ColDriver:
        return quesail::trText(QStringLiteral("数据库类型"));
    case ColNamespace:
        return quesail::trText(QStringLiteral("库 / Schema"));
    case ColState:
        return quesail::trText(QStringLiteral("状态"));
    case ColElapsed:
        return quesail::trText(QStringLiteral("耗时"));
    case ColRows:
        return quesail::trText(QStringLiteral("返回行数"));
    case ColAffected:
        return quesail::trText(QStringLiteral("影响行数"));
    case ColMessage:
        return quesail::trText(QStringLiteral("消息 / 错误"));
    default:
        return {};
    }
}

void MultiQuerySummaryModel::setOutcomes(QVector<MultiQueryTargetOutcome> outcomes) {
    beginResetModel();
    outcomes_ = std::move(outcomes);
    endResetModel();
}

MultiQueryDiffSummaryModel::MultiQueryDiffSummaryModel(QObject *parent) : QAbstractTableModel(parent) {}

int MultiQueryDiffSummaryModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : summary_.targets.size();
}

int MultiQueryDiffSummaryModel::columnCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : 6;
}

QVariant MultiQueryDiffSummaryModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= summary_.targets.size())
        return {};
    const auto &t = summary_.targets.at(index.row());
    const auto &colors = quesail::activeThemeSpec().colors;
    if (role == Qt::ForegroundRole && index.column() == 2) {
        if (t.isBaseline)
            return QColor(colors.accentText);
        if (!t.comparable)
            return QColor(colors.textMuted);
        return (t.differingCells == 0 && t.missingColumns.isEmpty() && t.baselineRows == t.targetRows)
            ? QColor(colors.success)
            : QColor(colors.danger);
    }
    if (role != Qt::DisplayRole)
        return {};
    switch (index.column()) {
    case 0:
        return multiQueryTargetDisplayName(t.profileName, t.database, t.schema);
    case 1:
        return databaseKindName(t.driver);
    case 2:
        return t.statusNote;
    case 3:
        return t.comparable ? QStringLiteral("%1 / %2").arg(t.targetRows).arg(t.baselineRows) : QStringLiteral("-");
    case 4:
        return t.differingCells;
    case 5:
        return t.nullVsEmptyCells;
    default:
        return {};
    }
}

QVariant MultiQueryDiffSummaryModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (role != Qt::DisplayRole || orientation != Qt::Horizontal)
        return {};
    switch (section) {
    case 0:
        return quesail::trText(QStringLiteral("连接 / 目标"));
    case 1:
        return quesail::trText(QStringLiteral("数据库类型"));
    case 2:
        return quesail::trText(QStringLiteral("对比结论"));
    case 3:
        return quesail::trText(QStringLiteral("目标 / 基准行数"));
    case 4:
        return quesail::trText(QStringLiteral("差异单元格"));
    case 5:
        return quesail::trText(QStringLiteral("NULL/空串差异"));
    default:
        return {};
    }
}

void MultiQueryDiffSummaryModel::setSummary(MultiQueryDiffSummary summary) {
    beginResetModel();
    summary_ = std::move(summary);
    endResetModel();
}

MultiQueryDiffDetailModel::MultiQueryDiffDetailModel(QObject *parent) : QAbstractTableModel(parent) {}

int MultiQueryDiffDetailModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : entries_.size();
}

int MultiQueryDiffDetailModel::columnCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : 5;
}

QVariant MultiQueryDiffDetailModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= entries_.size())
        return {};
    const auto &e = entries_.at(index.row());
    const auto &colors = quesail::activeThemeSpec().colors;
    if (role == Qt::ForegroundRole && index.column() == 2) {
        if (e.kind == MultiQueryDiffKind::NullVsEmpty)
            return QColor(colors.warning);
        if (e.kind != MultiQueryDiffKind::Match)
            return QColor(colors.danger);
    }
    if (role != Qt::DisplayRole)
        return {};
    switch (index.column()) {
    case 0:
        return e.rowIndex >= 0 ? QVariant(e.rowIndex + 1) : QVariant(QStringLiteral("-"));
    case 1:
        return e.columnName;
    case 2:
        return multiQueryDiffKindLabel(e.kind);
    case 3:
        return e.baselineValue;
    case 4:
        return e.targetValue;
    default:
        return {};
    }
}

QVariant MultiQueryDiffDetailModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (role != Qt::DisplayRole || orientation != Qt::Horizontal)
        return {};
    switch (section) {
    case 0:
        return quesail::trText(QStringLiteral("行号"));
    case 1:
        return quesail::trText(QStringLiteral("列名"));
    case 2:
        return quesail::trText(QStringLiteral("差异类型"));
    case 3:
        return quesail::trText(QStringLiteral("基准值"));
    case 4:
        return quesail::trText(QStringLiteral("目标值"));
    default:
        return {};
    }
}

void MultiQueryDiffDetailModel::setEntries(QVector<MultiQueryDiffEntry> entries) {
    beginResetModel();
    entries_ = std::move(entries);
    endResetModel();
}

void MultiQueryPane::exportResults() {
    const auto outcomes = summaryModel_->outcomes();
    if (outcomes.isEmpty() && latestUnified_.rows.isEmpty()) {
        quesail::ui::MessageDialog::information(
            this, quesail::trText(QStringLiteral("导出结果")),
            quesail::trText(QStringLiteral("暂无可导出的执行结果。")));
        return;
    }

    QString selectedFilter;
    const QString xlsxFilter = quesail::trText(QStringLiteral("Excel 多表工作簿 (*.xlsx)"));
    const QString csvFilter = quesail::trText(QStringLiteral("聚合结果 CSV (*.csv)"));
    const QString jsonFilter = quesail::trText(QStringLiteral("聚合结果 JSON (*.json)"));
    const QString filters = QStringLiteral("%1;;%2;;%3").arg(xlsxFilter, csvFilter, jsonFilter);

    const QString defaultDir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    const QString chosenPath = QFileDialog::getSaveFileName(
        this, quesail::trText(QStringLiteral("导出多连接执行结果")),
        defaultDir + QStringLiteral("/multi-query-results.xlsx"), filters, &selectedFilter);
    if (chosenPath.isEmpty())
        return;

    const bool asCsv = selectedFilter == csvFilter || chosenPath.endsWith(QLatin1String(".csv"), Qt::CaseInsensitive);
    const bool asJson = !asCsv &&
        (selectedFilter == jsonFilter || chosenPath.endsWith(QLatin1String(".json"), Qt::CaseInsensitive));

    if (!asCsv && !asJson) {
        const auto sheets = buildMultiQueryXlsxSheets(outcomes, latestUnified_, latestDiff_);
        const TaskResult taskRes = writeXlsxFile(chosenPath, sheets);
        if (!taskRes.error.isEmpty()) {
            quesail::ui::MessageDialog::warning(
                this, quesail::trText(QStringLiteral("导出失败")), taskRes.error);
        } else {
            statusLabel_->setText(quesail::trText(QStringLiteral("已导出多表 XLSX：%1")).arg(chosenPath));
        }
        return;
    }

    const ResultExportFormat fmt = asCsv ? ResultExportFormat::Csv : ResultExportFormat::Json;
    const auto exported = tryExportResult(latestUnified_, fmt, DatabaseKind::PostgreSQL, QStringLiteral("multi_query"));
    if (!exported.ok) {
        quesail::ui::MessageDialog::warning(
            this, quesail::trText(QStringLiteral("导出失败")), exported.error);
        return;
    }
    QSaveFile file(chosenPath);
    if (!file.open(QIODevice::WriteOnly)) {
        quesail::ui::MessageDialog::warning(
            this, quesail::trText(QStringLiteral("导出失败")), file.errorString());
        return;
    }
    file.write(exported.value);
    if (!file.commit()) {
        quesail::ui::MessageDialog::warning(
            this, quesail::trText(QStringLiteral("导出失败")), file.errorString());
        return;
    }
    statusLabel_->setText(quesail::trText(QStringLiteral("已导出：%1")).arg(chosenPath));
}

MultiQueryPane *MainWindow::openMultiQuery() {
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *existing = qobject_cast<MultiQueryPane *>(tabs_->widget(i))) {
            existing->refreshConnections();
            tabs_->setCurrentIndex(i);
            return existing;
        }
    }
    auto *pane = new MultiQueryPane(
        &profiles_,
        [this](const QString &id) { return connectionController_->authenticatedProfile(id); },
        [this](const QString &pid, const QString &sql, const QString &db, const QString &schema) {
            newQuery(sql, pid, db, quesail::WorkspaceTabKind::Query, schema, true, false);
        },
        [this](const QString &pid) {
            return navigation_ ? navigation_->namespaces(pid) : QVector<quesail::CatalogNode>{};
        },
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) +
            QStringLiteral("/multi-query-presets.json"),
        tabs_);
    const int index = addTranslatedWorkspaceTab(pane, QStringLiteral("多连接 SQL 执行"));
    tabs_->setCurrentIndex(index);
    return pane;
}

void MultiQueryPane::applyExpandedScopesForProfile(const QString &profileId,
                                                   const QVector<MultiQueryNamespaceEntry> &entries,
                                                   bool autoEnableAdded) {
    if (profileId.isEmpty() || entries.isEmpty())
        return;

    auto rows = targetModel_->rows();
    int insertAt = -1;
    MultiQueryTargetRow templateRow;
    bool foundProfile = false;
    QSet<QString> existingKeys;
    for (int i = 0; i < rows.size(); ++i) {
        if (rows.at(i).spec.profileId == profileId) {
            if (!foundProfile) {
                templateRow = rows.at(i);
                foundProfile = true;
            }
            insertAt = i + 1;
            existingKeys.insert(rows.at(i).spec.database + QLatin1Char('\x1f') + rows.at(i).spec.schema);
        }
    }
    if (!foundProfile) {
        const auto prof = findProfile(profileId);
        if (!prof.has_value() || !supportsMultiQuerySql(prof->driver))
            return;
        templateRow.spec.profileId = prof->id;
        templateRow.spec.profileName = prof->name;
        templateRow.spec.driver = prof->driver;
        templateRow.spec.environment = prof->environment;
        templateRow.spec.readOnly = prof->readOnly;
        templateRow.spec.sqlMode = MultiQuerySqlMode::AutoConvert;
        insertAt = rows.size();
    }

    QVector<MultiQueryTargetRow> kept;
    QSet<QString> requestedKeys;
    for (const auto &e : entries)
        requestedKeys.insert(e.database + QLatin1Char('\x1f') + e.schema);

    for (const auto &r : rows) {
        if (r.spec.profileId != profileId) {
            kept.push_back(r);
            continue;
        }
        const QString key = r.spec.database + QLatin1Char('\x1f') + r.spec.schema;
        if (requestedKeys.contains(key)) {
            MultiQueryTargetRow updated = r;
            if (autoEnableAdded)
                updated.spec.enabled = true;
            kept.push_back(std::move(updated));
        }
    }

    // Recompute insertion index right after the last kept row of this profile.
    insertAt = kept.size();
    for (int i = kept.size() - 1; i >= 0; --i) {
        if (kept.at(i).spec.profileId == profileId) {
            insertAt = i + 1;
            break;
        }
    }

    QSet<QString> usedIds;
    for (const auto &r : kept)
        usedIds.insert(r.spec.targetId);

    for (const auto &e : entries) {
        const QString key = e.database + QLatin1Char('\x1f') + e.schema;
        if (existingKeys.contains(key))
            continue;
        MultiQueryTargetRow added;
        added.spec = templateRow.spec;
        QString tid = makeMultiQueryTargetId(profileId, e.database, e.schema);
        if (usedIds.contains(tid))
            tid = tid + QStringLiteral("#") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
        usedIds.insert(tid);
        added.spec.targetId = tid;
        added.spec.database = e.database;
        added.spec.schema = e.schema;
        added.spec.enabled = autoEnableAdded;
        added.hasPrepared = false;
        added.hasOutcome = false;
        kept.insert(insertAt++, std::move(added));
    }

    targetModel_->setRows(std::move(kept));
    updateActionStates();
    statusLabel_->setText(quesail::trText(QStringLiteral("已为「%1」配置 %2 个库/Schema 目标"))
                              .arg(templateRow.spec.profileName)
                              .arg(entries.size()));
}

QString MultiQueryPane::duplicateTargetRow(const QString &targetId) {
    auto rows = targetModel_->rows();
    const int idx = targetRowIndexById(targetId);
    if (idx < 0)
        return {};
    MultiQueryTargetRow copy = rows.at(idx);
    copy.spec.targetId = makeMultiQueryTargetId(copy.spec.profileId, copy.spec.database, copy.spec.schema) +
                         QStringLiteral("#") + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
    copy.hasPrepared = false;
    copy.hasOutcome = false;
    copy.liveState = MultiQueryTargetState::Pending;
    copy.targetCancel.reset();
    const QString newId = copy.spec.targetId;
    rows.insert(idx + 1, std::move(copy));
    targetModel_->setRows(std::move(rows));
    const int vRow = targetModel_->visibleRowForTargetId(newId);
    if (vRow >= 0 && targetsTable_)
        targetsTable_->selectRow(vRow);
    updateActionStates();
    return newId;
}

void MultiQueryPane::removeTargetRow(const QString &targetId) {
    auto rows = targetModel_->rows();
    const int idx = targetRowIndexById(targetId);
    if (idx < 0)
        return;
    const QString pid = rows.at(idx).spec.profileId;
    int sameProfileCount = 0;
    for (const auto &r : rows) {
        if (r.spec.profileId == pid)
            ++sameProfileCount;
    }
    if (sameProfileCount <= 1)
        return;
    rows.removeAt(idx);
    targetModel_->setRows(std::move(rows));
    updateActionStates();
}

void MultiQueryPane::collapseExpandedTargets(const QString &profileId) {
    auto rows = targetModel_->rows();
    const auto prof = findProfile(profileId);
    bool keptFirst = false;
    QVector<MultiQueryTargetRow> next;
    for (auto &r : rows) {
        if (r.spec.profileId != profileId) {
            next.push_back(std::move(r));
            continue;
        }
        if (keptFirst)
            continue;
        keptFirst = true;
        r.spec.targetId = profileId;
        if (prof.has_value()) {
            r.spec.database = prof->database;
            const auto caps = multiQueryScopeCapabilities(prof->driver);
            r.spec.schema = caps.supportsSchema &&
                                    (usesOracleSql(prof->driver) || prof->driver == DatabaseKind::Dameng)
                ? prof->user.toUpper()
                : QString();
        }
        r.hasPrepared = false;
        r.hasOutcome = false;
        next.push_back(std::move(r));
    }
    if (!keptFirst)
        return;
    targetModel_->setRows(std::move(next));
    updateActionStates();
}

void MultiQueryPane::onTargetContextMenu(const QPoint &pos) {
    if (running_ || externalBusy_)
        return;
    const QModelIndex idx = targetsTable_->indexAt(pos);
    if (!idx.isValid())
        return;
    targetsTable_->selectRow(idx.row());
    const int srcRow = targetModel_->sourceRowForVisible(idx.row());
    if (srcRow < 0 || srcRow >= targetModel_->rows().size())
        return;
    const auto &row = targetModel_->rows().at(srcRow);
    const QString tid = row.spec.targetId;
    const QString pid = row.spec.profileId;
    const auto caps = multiQueryScopeCapabilities(row.spec.driver);
    int sameProfileCount = 0;
    for (const auto &r : targetModel_->rows()) {
        if (r.spec.profileId == pid)
            ++sameProfileCount;
    }

    quesail::ui::ContextMenu menu(this);
    if (caps.supportsDatabase || caps.supportsSchema) {
        auto *expandAct = menu.addAction(quesail::trText(QStringLiteral("展开库/Schema")));
        connect(expandAct, &QAction::triggered, this, [this, pid] { openScopeExpansionDialog(pid); });
    }
    auto *dupAct = menu.addAction(quesail::trText(QStringLiteral("复制目标行")));
    connect(dupAct, &QAction::triggered, this, [this, tid] { duplicateTargetRow(tid); });
    if (sameProfileCount > 1) {
        auto *removeAct = menu.addAction(quesail::trText(QStringLiteral("移除当前目标行")));
        connect(removeAct, &QAction::triggered, this, [this, tid] { removeTargetRow(tid); });
        auto *collapseAct = menu.addAction(quesail::trText(QStringLiteral("折叠回单行连接")));
        connect(collapseAct, &QAction::triggered, this, [this, pid] { collapseExpandedTargets(pid); });
    }
    menu.execAt(targetsTable_->viewport()->mapToGlobal(pos), this);
}

void MultiQueryPane::openScopeExpansionDialog(const QString &profileIdOverride) {
    QString pid = profileIdOverride;
    if (pid.isEmpty()) {
        const int idx = targetRowIndexById(selectedTargetId());
        if (idx >= 0)
            pid = targetModel_->rows().at(idx).spec.profileId;
    }
    if (pid.isEmpty())
        return;
    const auto prof = findProfile(pid);
    if (!prof.has_value())
        return;
    const auto caps = multiQueryScopeCapabilities(prof->driver);
    if (!caps.supportsDatabase && !caps.supportsSchema)
        return;

    quesail::ui::Dialog dialog(this);
    dialog.setWindowTitle(quesail::trText(QStringLiteral("展开库/Schema 目标")));
    dialog.resize(520, 480);
    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(8);

    auto *headerLbl = new QLabel(
        quesail::trText(QStringLiteral("连接：%1（%2）")).arg(prof->name, databaseKindName(prof->driver)),
        &dialog);
    headerLbl->setProperty("i18nSkip", true);
    layout->addWidget(headerLbl);

    quesail::ui::Select *modeSelect = nullptr;
    quesail::ui::Select *dbContextSelect = nullptr;
    if (caps.supportsDatabase && caps.supportsSchema) {
        auto *modeRow = new QHBoxLayout;
        modeRow->addWidget(new QLabel(quesail::trText(QStringLiteral("展开方式")), &dialog));
        modeSelect = new quesail::ui::Select(&dialog);
        modeSelect->addItem(quesail::trText(QStringLiteral("按数据库展开")), false);
        modeSelect->addItem(quesail::trText(QStringLiteral("按指定库的 Schema 展开")), true);
        modeRow->addWidget(modeSelect, 1);
        modeRow->addWidget(new QLabel(quesail::trText(QStringLiteral("数据库")), &dialog));
        dbContextSelect = new quesail::ui::Select(&dialog);
        dbContextSelect->setEditable(true);
        if (!prof->database.isEmpty())
            dbContextSelect->addItem(prof->database);
        if (cachedNamespaces_) {
            const auto dbs = extractMultiQueryNamespacesFromCatalog(
                prof->driver, cachedNamespaces_(pid), QString(), false);
            for (const auto &d : dbs) {
                if (!d.database.isEmpty() && dbContextSelect->findText(d.database) < 0)
                    dbContextSelect->addItem(d.database);
            }
        }
        dbContextSelect->setEditText(prof->database);
        modeRow->addWidget(dbContextSelect, 1);
        layout->addLayout(modeRow);
    }

    auto *filterRow = new QHBoxLayout;
    auto *patternInput = new quesail::ui::TextInput(&dialog);
    patternInput->setObjectName(QStringLiteral("multiQueryScopePattern"));
    patternInput->setPlaceholderText(quesail::trText(QStringLiteral("筛选或通配符，例如 tenant_*, shard_0?")));
    auto *selectMatchBtn = new quesail::ui::Button(QStringLiteral("全选匹配项"), QStringLiteral("multiQueryScopeSelectMatch"), &dialog);
    auto *clearMatchBtn = new quesail::ui::Button(QStringLiteral("取消匹配项"), QStringLiteral("multiQueryScopeClearMatch"), &dialog);
    auto *refreshBtn = new quesail::ui::Button(QStringLiteral("从服务器刷新"), QStringLiteral("multiQueryScopeRefresh"), &dialog);
    filterRow->addWidget(patternInput, 1);
    filterRow->addWidget(selectMatchBtn);
    filterRow->addWidget(clearMatchBtn);
    filterRow->addWidget(refreshBtn);
    layout->addLayout(filterRow);

    auto *listWidget = new QListWidget(&dialog);
    listWidget->setObjectName(QStringLiteral("multiQueryScopeList"));
    layout->addWidget(listWidget, 1);

    auto *statusLbl = new QLabel(&dialog);
    layout->addWidget(statusLbl);

    auto *buttons = new quesail::ui::FormButtons(&dialog);
    layout->addWidget(buttons);

    QSet<QString> preChecked;
    for (const auto &r : targetModel_->rows()) {
        if (r.spec.profileId == pid)
            preChecked.insert(r.spec.database + QLatin1Char('\x1f') + r.spec.schema);
    }

    const auto currentWantSchemas = [&] {
        if (modeSelect)
            return modeSelect->currentData().toBool();
        return !caps.supportsDatabase && caps.supportsSchema;
    };
    const auto currentDbContext = [&] {
        if (dbContextSelect)
            return dbContextSelect->currentText().trimmed();
        return QString();
    };
    const auto updateCounter = [&] {
        int checked = 0;
        for (int i = 0; i < listWidget->count(); ++i) {
            if (listWidget->item(i)->checkState() == Qt::Checked)
                ++checked;
        }
        statusLbl->setText(quesail::trText(QStringLiteral("已选 %1 个目标（共 %2 项）"))
                               .arg(checked).arg(listWidget->count()));
    };
    const auto populateEntries = [&](const QVector<MultiQueryNamespaceEntry> &entries) {
        QSignalBlocker blocker(listWidget);
        QSet<QString> checkedNow = preChecked;
        for (int i = 0; i < listWidget->count(); ++i) {
            auto *it = listWidget->item(i);
            const QString key = it->data(Qt::UserRole).toString() + QLatin1Char('\x1f') +
                                it->data(Qt::UserRole + 1).toString();
            if (it->checkState() == Qt::Checked)
                checkedNow.insert(key);
            else
                checkedNow.remove(key);
        }
        listWidget->clear();
        for (const auto &e : entries) {
            const QString label = multiQueryTargetNamespaceLabel(e.database, e.schema);
            if (label.isEmpty())
                continue;
            auto *item = new QListWidgetItem(label, listWidget);
            item->setData(Qt::UserRole, e.database);
            item->setData(Qt::UserRole + 1, e.schema);
            item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
            const QString key = e.database + QLatin1Char('\x1f') + e.schema;
            item->setCheckState(checkedNow.contains(key) ? Qt::Checked : Qt::Unchecked);
            item->setHidden(!matchesMultiQueryNamespacePattern(label, patternInput->text()));
        }
        updateCounter();
    };
    const auto loadCached = [&] {
        const bool wantSchemas = currentWantSchemas();
        const QString dbCtx = wantSchemas ? currentDbContext() : QString();
        if (dbContextSelect)
            dbContextSelect->setEnabled(wantSchemas);
        QVector<MultiQueryNamespaceEntry> initial;
        QSet<QString> seen;
        const auto addUnique = [&](const MultiQueryNamespaceEntry &e) {
            const QString k = e.database + QLatin1Char('\x1f') + e.schema;
            if (!seen.contains(k) && (!e.database.isEmpty() || !e.schema.isEmpty())) {
                seen.insert(k);
                initial.push_back(e);
            }
        };
        if (cachedNamespaces_) {
            for (const auto &e : extractMultiQueryNamespacesFromCatalog(
                     prof->driver, cachedNamespaces_(pid), dbCtx, wantSchemas)) {
                addUnique(e);
            }
        }
        for (const auto &r : targetModel_->rows()) {
            if (r.spec.profileId != pid)
                continue;
            if (wantSchemas && !r.spec.schema.isEmpty())
                addUnique({r.spec.database.isEmpty() ? dbCtx : r.spec.database, r.spec.schema});
            else if (!wantSchemas && !r.spec.database.isEmpty())
                addUnique({r.spec.database, QString()});
        }
        populateEntries(initial);
    };

    const Cancellation fetchCancel = std::make_shared<std::atomic_bool>(false);
    connect(&dialog, &QDialog::finished, &dialog, [fetchCancel] { fetchCancel->store(true); });
    connect(patternInput, &QLineEdit::textChanged, &dialog, [listWidget](const QString &pat) {
        for (int i = 0; i < listWidget->count(); ++i) {
            auto *it = listWidget->item(i);
            it->setHidden(!matchesMultiQueryNamespacePattern(it->text(), pat));
        }
    });
    connect(selectMatchBtn, &QToolButton::clicked, &dialog, [listWidget, &updateCounter] {
        for (int i = 0; i < listWidget->count(); ++i) {
            if (!listWidget->item(i)->isHidden())
                listWidget->item(i)->setCheckState(Qt::Checked);
        }
        updateCounter();
    });
    connect(clearMatchBtn, &QToolButton::clicked, &dialog, [listWidget, &updateCounter] {
        for (int i = 0; i < listWidget->count(); ++i) {
            if (!listWidget->item(i)->isHidden())
                listWidget->item(i)->setCheckState(Qt::Unchecked);
        }
        updateCounter();
    });
    connect(listWidget, &QListWidget::itemChanged, &dialog, [&updateCounter] { updateCounter(); });
    if (modeSelect)
        connect(modeSelect, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog, loadCached);
    if (dbContextSelect)
        connect(dbContextSelect, &QComboBox::currentTextChanged, &dialog, loadCached);

    connect(refreshBtn, &QToolButton::clicked, &dialog, [&] {
        std::optional<ConnectionProfile> authProf = authenticate_ ? authenticate_(pid) : findProfile(pid);
        if (!authProf.has_value()) {
            statusLbl->setText(quesail::trText(QStringLiteral("未完成连接认证，无法刷新列表。")));
            return;
        }
        fetchCancel->store(false);
        refreshBtn->setEnabled(false);
        statusLbl->setText(quesail::trText(QStringLiteral("正在读取库/Schema 列表...")));
        const bool wantSchemas = currentWantSchemas();
        const QString dbCtx = wantSchemas ? currentDbContext() : QString();
        const QPointer<QDialog> dlgGuard(&dialog);
        const QPointer<QToolButton> btnGuard(refreshBtn);
        const QPointer<QLabel> statusGuard(statusLbl);
        auto *worker = QThread::create([dlgGuard, btnGuard, statusGuard, auth = *authProf,
                                        dbCtx, wantSchemas, fetchCancel, &populateEntries] {
            MultiQueryNamespaceListResult res;
            try {
                res = listMultiQueryNamespaces(auth, dbCtx, wantSchemas, fetchCancel);
            } catch (const std::exception &ex) {
                res.error = QString::fromUtf8(ex.what());
            } catch (...) {
                res.error = quesail::trText(QStringLiteral("读取库/Schema 列表时发生未知异常。"));
            }
            if (!dlgGuard)
                return;
            QMetaObject::invokeMethod(dlgGuard.data(), [dlgGuard, btnGuard, statusGuard, res, &populateEntries] {
                if (!dlgGuard)
                    return;
                if (btnGuard)
                    btnGuard->setEnabled(true);
                if (res.cancelled)
                    return;
                if (!res.error.isEmpty()) {
                    if (statusGuard)
                        statusGuard->setText(res.error);
                    return;
                }
                populateEntries(res.entries);
            }, Qt::QueuedConnection);
        });
        worker->setStackSize(quesail::sql::compiler::workerStackBytes);
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        worker->start();
    });

    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    loadCached();
    if (dialog.exec() != QDialog::Accepted)
        return;

    QVector<MultiQueryNamespaceEntry> selected;
    for (int i = 0; i < listWidget->count(); ++i) {
        auto *it = listWidget->item(i);
        if (it->checkState() == Qt::Checked)
            selected.push_back({it->data(Qt::UserRole).toString(), it->data(Qt::UserRole + 1).toString()});
    }
    if (!selected.isEmpty())
        applyExpandedScopesForProfile(pid, selected, true);
}

void MultiQueryPane::buildPerTargetOutputWidgets(QWidget *perTargetPage) {
    auto *perTargetLayout = new QVBoxLayout(perTargetPage);
    perTargetLayout->setContentsMargins(4, 4, 4, 4);
    perTargetLayout->setSpacing(4);
    auto *perTargetBar = new QHBoxLayout;
    perTargetBar->setSpacing(6);
    perTargetSelect_ = new quesail::ui::Select(perTargetPage);
    perTargetSelect_->setObjectName(QStringLiteral("multiQueryPerTargetSelect"));
    perTargetSelect_->setMinimumWidth(200);
    perTargetResultSetSelect_ = new quesail::ui::Select(perTargetPage);
    perTargetResultSetSelect_->setObjectName(QStringLiteral("multiQueryResultSetSelect"));
    perTargetMessageLabel_ = new QLabel(perTargetPage);
    perTargetMessageLabel_->setObjectName(QStringLiteral("multiQueryPerTargetMessage"));
    perTargetMessageLabel_->setTextFormat(Qt::PlainText);
    perTargetMessageLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    perTargetMessageLabel_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    perTargetCopyErrorBtn_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("复制错误")),
        QStringLiteral("multiQueryBarCopyError"),
        quesail::ui::QuickActionIcon::Copy,
        perTargetPage);
    perTargetCopyErrorBtn_->setVisible(false);

    perTargetBar->addWidget(new QLabel(quesail::trText(QStringLiteral("目标连接")), perTargetPage));
    perTargetBar->addWidget(perTargetSelect_);
    perTargetBar->addWidget(new QLabel(quesail::trText(QStringLiteral("结果集")), perTargetPage));
    perTargetBar->addWidget(perTargetResultSetSelect_);
    perTargetBar->addWidget(perTargetMessageLabel_, 1);
    perTargetBar->addWidget(perTargetCopyErrorBtn_);
    perTargetLayout->addLayout(perTargetBar);

    perTargetStack_ = new QStackedWidget(perTargetPage);
    perTargetStack_->setObjectName(QStringLiteral("multiQueryPerTargetStack"));

    perTargetGrid_ = new quesail::ui::ObjectGrid(perTargetStack_);
    perTargetGrid_->setObjectName(QStringLiteral("multiQueryPerTargetGrid"));
    quesail::ui::installResultHeader(perTargetGrid_);
    perTargetResultModel_ = new ResultModel(perTargetGrid_);
    perTargetGrid_->setModel(perTargetResultModel_);
    quesail::ui::configureResultGrid(perTargetGrid_);
    perTargetStack_->addWidget(perTargetGrid_);

    perTargetErrorPage_ = new QFrame(perTargetStack_);
    perTargetErrorPage_->setObjectName(QStringLiteral("multiQueryPerTargetErrorPage"));
    auto *errLayout = new QVBoxLayout(perTargetErrorPage_);
    errLayout->setContentsMargins(10, 8, 10, 10);
    errLayout->setSpacing(8);
    auto *errHeaderRow = new QHBoxLayout;
    errHeaderRow->setSpacing(8);
    perTargetErrorHeader_ = new QLabel(perTargetErrorPage_);
    perTargetErrorHeader_->setObjectName(QStringLiteral("multiQueryPerTargetErrorHeader"));
    perTargetErrorHeader_->setTextFormat(Qt::PlainText);
    perTargetErrorHeader_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    perTargetErrorHeader_->setWordWrap(true);
    perTargetErrorCopiedHint_ = new QLabel(quesail::trText(QStringLiteral("已复制")), perTargetErrorPage_);
    perTargetErrorCopiedHint_->setObjectName(QStringLiteral("multiQueryPerTargetErrorCopied"));
    perTargetErrorCopiedHint_->setTextFormat(Qt::PlainText);
    perTargetErrorCopiedHint_->hide();
    perTargetErrorCopyBtn_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("复制错误信息")),
        QStringLiteral("multiQueryCopyPerTargetError"),
        quesail::ui::QuickActionIcon::Copy,
        perTargetErrorPage_);
    errHeaderRow->addWidget(perTargetErrorHeader_, 1);
    errHeaderRow->addWidget(perTargetErrorCopiedHint_);
    errHeaderRow->addWidget(perTargetErrorCopyBtn_);
    errLayout->addLayout(errHeaderRow);

    perTargetErrorView_ = new QPlainTextEdit(perTargetErrorPage_);
    perTargetErrorView_->setObjectName(QStringLiteral("multiQueryPerTargetErrorView"));
    perTargetErrorView_->setReadOnly(true);
    perTargetErrorView_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    perTargetErrorView_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    perTargetErrorView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    errLayout->addWidget(perTargetErrorView_, 1);

    quesail::ui::bindThemeRefresh(perTargetErrorPage_, [this] {
        if (!perTargetErrorPage_)
            return;
        const auto spec = quesail::activeThemeSpec();
        const auto &c = spec.colors;
        const auto &ed = spec.editor;
        perTargetErrorPage_->setStyleSheet(
            QStringLiteral(
                "QFrame#multiQueryPerTargetErrorPage { background:%1; border:1px solid %2; border-radius:6px; }"
                "QLabel#multiQueryPerTargetErrorHeader { color:%3; font-weight:600; background:transparent; border:0; }"
                "QLabel#multiQueryPerTargetErrorCopied { color:%4; font-size:12px; background:transparent; border:0; }"
                "QPlainTextEdit#multiQueryPerTargetErrorView { background:%5; color:%6; border:1px solid %2; "
                "border-radius:6px; padding:8px 10px; selection-background-color:%7; selection-color:%8; }")
                .arg(c.bgSurface, c.borderSubtle, c.danger, c.accentText,
                     c.bgCanvas, c.textPrimary, ed.selectionBg, ed.selectionFg));
    });

    perTargetStack_->addWidget(perTargetErrorPage_);
    perTargetStack_->setCurrentWidget(perTargetGrid_);
    perTargetLayout->addWidget(perTargetStack_, 1);

    connect(perTargetCopyErrorBtn_, &QToolButton::clicked, this, &MultiQueryPane::copyPerTargetErrorText);
    connect(perTargetErrorCopyBtn_, &QToolButton::clicked, this, &MultiQueryPane::copyPerTargetErrorText);
}

void MultiQueryPane::refreshPerTargetOutput() {
    const QString tid = perTargetSelect_->currentData().toString();
    if (tid.isEmpty() || !latestOutcomes_.contains(tid)) {
        perTargetResultModel_->setResult({});
        perTargetMessageLabel_->clear();
        perTargetMessageLabel_->setToolTip({});
        setSeverityProperty(perTargetMessageLabel_, {});
        if (perTargetCopyErrorBtn_)
            perTargetCopyErrorBtn_->setVisible(false);
        if (perTargetErrorView_)
            perTargetErrorView_->clear();
        if (perTargetErrorHeader_)
            perTargetErrorHeader_->clear();
        if (perTargetErrorCopiedHint_)
            perTargetErrorCopiedHint_->hide();
        if (perTargetStack_)
            perTargetStack_->setCurrentWidget(perTargetGrid_);
        QSignalBlocker b(perTargetResultSetSelect_);
        perTargetResultSetSelect_->clear();
        return;
    }

    const auto &o = latestOutcomes_.value(tid);
    {
        QSignalBlocker b(perTargetResultSetSelect_);
        const int prevSet = perTargetResultSetSelect_->currentIndex();
        perTargetResultSetSelect_->clear();
        for (int i = 0; i < o.results.size(); ++i)
            perTargetResultSetSelect_->addItem(quesail::trText(QStringLiteral("结果集 #%1")).arg(i + 1), i);
        if (prevSet >= 0 && prevSet < o.results.size())
            perTargetResultSetSelect_->setCurrentIndex(prevSet);
    }

    const int rsIdx = perTargetResultSetSelect_->currentIndex();
    if (rsIdx >= 0 && rsIdx < o.results.size()) {
        perTargetResultModel_->setResult(o.results.at(rsIdx));
        quesail::ui::autoFitGridColumns(perTargetGrid_);
    } else {
        perTargetResultModel_->setResult({});
    }

    const bool hasError = !o.error.isEmpty();
    const bool hasIssue = hasError || !o.warnings.isEmpty();
    const bool showErrorPanel =
        o.results.isEmpty() && (hasIssue || o.state == MultiQueryTargetState::Failed ||
                                o.state == MultiQueryTargetState::Cancelled ||
                                o.state == MultiQueryTargetState::Skipped);
    const QString fullMessage = formatOutcomeMessageBody(o);
    if (perTargetErrorCopiedHint_)
        perTargetErrorCopiedHint_->hide();

    if (showErrorPanel) {
        perTargetMessageLabel_->setText(
            quesail::trText(QStringLiteral("%1 · %2 ms"))
                .arg(multiQueryTargetStateLabel(o.state))
                .arg(o.elapsedMs));
        perTargetMessageLabel_->setToolTip(fullMessage);
        setSeverityProperty(perTargetMessageLabel_,
                            (hasError || o.state == MultiQueryTargetState::Failed)
                                ? QStringLiteral("error")
                                : QStringLiteral("warning"));
        if (perTargetCopyErrorBtn_)
            perTargetCopyErrorBtn_->setVisible(false);
        if (perTargetErrorHeader_)
            perTargetErrorHeader_->setText(formatOutcomeMetaHeader(o));
        if (perTargetErrorView_) {
            perTargetErrorView_->setPlainText(fullMessage);
            perTargetErrorView_->moveCursor(QTextCursor::Start);
        }
        if (perTargetStack_)
            perTargetStack_->setCurrentWidget(perTargetErrorPage_);
        return;
    }

    if (perTargetStack_)
        perTargetStack_->setCurrentWidget(perTargetGrid_);
    if (hasIssue) {
        perTargetMessageLabel_->setText(singleLinePreview(fullMessage));
        perTargetMessageLabel_->setToolTip(fullMessage);
        setSeverityProperty(perTargetMessageLabel_,
                            hasError ? QStringLiteral("error") : QStringLiteral("warning"));
        if (perTargetCopyErrorBtn_)
            perTargetCopyErrorBtn_->setVisible(true);
    } else {
        perTargetMessageLabel_->setText(
            quesail::trText(QStringLiteral("%1 · %2 行 · %3 ms"))
                .arg(multiQueryTargetStateLabel(o.state))
                .arg(o.totalRows)
                .arg(o.elapsedMs));
        perTargetMessageLabel_->setToolTip({});
        setSeverityProperty(perTargetMessageLabel_, {});
        if (perTargetCopyErrorBtn_)
            perTargetCopyErrorBtn_->setVisible(false);
    }
}

void MultiQueryPane::copyPerTargetErrorText() {
    const QString tid = perTargetSelect_->currentData().toString();
    if (tid.isEmpty() || !latestOutcomes_.contains(tid))
        return;
    const QString text = formatOutcomeMessageBody(latestOutcomes_.value(tid));
    if (auto *clipboard = QApplication::clipboard())
        clipboard->setText(text);
    if (perTargetErrorCopiedHint_ && perTargetStack_ &&
        perTargetStack_->currentWidget() == perTargetErrorPage_) {
        perTargetErrorCopiedHint_->show();
    }
    if (statusLabel_)
        statusLabel_->setText(quesail::trText(QStringLiteral("已复制错误信息到剪贴板")));
}

void MultiQueryPane::onSummaryCellClicked(const QModelIndex &index) {
    if (!index.isValid() || index.column() != MultiQuerySummaryModel::ColMessage)
        return;
    showSummaryMessageDetail(index.row());
}

void MultiQueryPane::copySummaryRowMessage(int row) {
    const auto &outcomes = summaryModel_->outcomes();
    if (row < 0 || row >= outcomes.size())
        return;
    if (auto *clipboard = QApplication::clipboard())
        clipboard->setText(formatOutcomeMessageBody(outcomes.at(row)));
    if (statusLabel_)
        statusLabel_->setText(quesail::trText(QStringLiteral("已复制消息到剪贴板")));
}

void MultiQueryPane::showSummaryMessageDetail(int row) {
    const auto &outcomes = summaryModel_->outcomes();
    if (row < 0 || row >= outcomes.size())
        return;
    const auto &o = outcomes.at(row);

    if (!summaryDetailDialog_) {
        auto *dlg = new quesail::ui::Dialog(this);
        dlg->setObjectName(QStringLiteral("multiQueryMessageDetailDialog"));
        dlg->setAttribute(Qt::WA_DeleteOnClose);
        dlg->setWindowModality(Qt::NonModal);
        dlg->resize(640, 360);
        dlg->setMinimumSize(460, 240);

        auto *layout = new QVBoxLayout(dlg);
        layout->setContentsMargins(16, 14, 16, 14);
        layout->setSpacing(10);

        summaryDetailMetaLabel_ = new QLabel(dlg);
        summaryDetailMetaLabel_->setObjectName(QStringLiteral("multiQueryMessageDetailMeta"));
        summaryDetailMetaLabel_->setTextFormat(Qt::PlainText);
        summaryDetailMetaLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        summaryDetailMetaLabel_->setWordWrap(true);
        layout->addWidget(summaryDetailMetaLabel_);

        summaryDetailView_ = new QPlainTextEdit(dlg);
        summaryDetailView_->setObjectName(QStringLiteral("multiQueryMessageDetailView"));
        summaryDetailView_->setReadOnly(true);
        summaryDetailView_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        summaryDetailView_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
        summaryDetailView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        layout->addWidget(summaryDetailView_, 1);

        auto *footer = new QHBoxLayout;
        footer->setSpacing(8);
        auto *copyBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("复制消息")), dlg);
        copyBtn->setObjectName(QStringLiteral("multiQueryCopyDetailBtn"));
        copyBtn->setAutoDefault(false);
        summaryDetailCopiedHint_ = new QLabel(quesail::trText(QStringLiteral("已复制")), dlg);
        summaryDetailCopiedHint_->setObjectName(QStringLiteral("multiQueryDetailCopiedHint"));
        summaryDetailCopiedHint_->setTextFormat(Qt::PlainText);
        summaryDetailCopiedHint_->hide();
        auto *switchBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("查看单目标结果")), dlg);
        switchBtn->setObjectName(QStringLiteral("multiQuerySwitchToPerTargetBtn"));
        switchBtn->setAutoDefault(false);
        auto *closeBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), dlg);
        closeBtn->setProperty("primary", true);
        closeBtn->setDefault(true);

        footer->addWidget(copyBtn);
        footer->addWidget(summaryDetailCopiedHint_);
        footer->addWidget(switchBtn);
        footer->addStretch();
        footer->addWidget(closeBtn);
        layout->addLayout(footer);

        quesail::ui::bindThemeRefresh(dlg, [dlg] {
            const auto spec = quesail::activeThemeSpec();
            const auto &c = spec.colors;
            const auto &ed = spec.editor;
            dlg->setStyleSheet(
                QStringLiteral(
                    "QDialog#multiQueryMessageDetailDialog { background:%1; color:%2; }"
                    "QLabel#multiQueryMessageDetailMeta { color:%3; font-weight:600; background:transparent; border:0; }"
                    "QLabel#multiQueryDetailCopiedHint { color:%4; font-size:12px; background:transparent; border:0; }"
                    "QPlainTextEdit#multiQueryMessageDetailView { background:%5; color:%2; border:1px solid %6; "
                    "border-radius:6px; padding:8px 10px; selection-background-color:%7; selection-color:%8; }")
                    .arg(c.bgSurface, c.textPrimary, c.textSecondary, c.accentText,
                         c.bgCanvas, c.borderSubtle, ed.selectionBg, ed.selectionFg));
        });

        connect(copyBtn, &QPushButton::clicked, dlg, [this] {
            if (!summaryDetailView_)
                return;
            if (auto *clipboard = QApplication::clipboard())
                clipboard->setText(summaryDetailView_->toPlainText());
            if (summaryDetailCopiedHint_)
                summaryDetailCopiedHint_->show();
        });
        connect(switchBtn, &QPushButton::clicked, dlg, [this, dlg] {
            if (perTargetSelect_ && !summaryDetailTargetId_.isEmpty()) {
                const int idx = perTargetSelect_->findData(summaryDetailTargetId_);
                if (idx >= 0)
                    perTargetSelect_->setCurrentIndex(idx);
            }
            if (outputTabs_ && outputTabs_->count() > 1)
                outputTabs_->setCurrentIndex(1);
            dlg->accept();
        });
        connect(closeBtn, &QPushButton::clicked, dlg, &QDialog::accept);
        summaryDetailDialog_ = dlg;
    }

    summaryDetailTargetId_ = o.targetId;
    summaryDetailDialog_->setWindowTitle(
        quesail::trText(!o.error.isEmpty() ? QStringLiteral("执行错误详情") : QStringLiteral("执行消息详情")));
    if (summaryDetailMetaLabel_)
        summaryDetailMetaLabel_->setText(formatOutcomeMetaHeader(o));
    if (summaryDetailView_) {
        summaryDetailView_->setPlainText(formatOutcomeMessageBody(o));
        summaryDetailView_->moveCursor(QTextCursor::Start);
    }
    if (summaryDetailCopiedHint_)
        summaryDetailCopiedHint_->hide();
    summaryDetailDialog_->show();
    summaryDetailDialog_->raise();
    summaryDetailDialog_->activateWindow();
}
