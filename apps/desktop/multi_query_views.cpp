#include "multi_query_pane.hpp"

#include "components.hpp"
#include "main_window_internal.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/result_export.hpp"
#include "quesail/ui_theme.hpp"
#include "quesail/xlsx_codec.hpp"
#include "quick_action_icons.hpp"

#include <QColor>
#include <QFileDialog>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTableView>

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

QVariant MultiQuerySummaryModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= outcomes_.size())
        return {};
    const auto &o = outcomes_.at(index.row());
    if (role == Qt::DecorationRole && index.column() == ColConnection)
        return quesail::ui::connectionListIcon(o.driver);
    if (role == Qt::ForegroundRole && index.column() == ColState)
        return targetStateColor(o.state);
    if (role == Qt::ToolTipRole && (!o.error.isEmpty() || !o.warnings.isEmpty()))
        return !o.error.isEmpty() ? o.error : o.warnings.join(QLatin1Char('\n'));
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
        if (!o.error.isEmpty())
            return o.error;
        if (!o.warnings.isEmpty())
            return o.warnings.join(QStringLiteral("; "));
        return quesail::trText(QStringLiteral("完成 %1 条语句")).arg(o.executedStatements);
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
        return t.profileName;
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
        return quesail::trText(QStringLiteral("连接名称"));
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
