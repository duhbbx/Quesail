#pragma once

#include "data_transfer_pane.hpp"
#include "data_transfer_scale_panel.hpp"
#include "background_job.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "result_grid.hpp"
#include "editor.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "migration_copilot_panel.hpp"
#include "migration_report_dashboard.hpp"
#include "migration_report_pdf.hpp"
#include "object_list_filter.hpp"
#include "search_highlights.hpp"
#include "quesail/ai_profiles.hpp"
#include "quesail/credentials.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/local_store.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
#include "quesail/table_design.hpp"
#include "quesail/ui_theme.hpp"
#include <QAbstractTableModel>
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMetaObject>
#include <QMutex>
#include <QMutexLocker>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QSaveFile>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStyledItemDelegate>
#include <QTabWidget>
#include <QTableView>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <QWaitCondition>
#include <QWidgetAction>

#include <algorithm>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <utility>

namespace quesail::desktop::data_transfer_detail {

constexpr int kMaxTooltipChars = 1024;
constexpr int kMaxDisplayChars = 512;
constexpr int kMaxDdlPreviewChars = 256 * 1024;
constexpr int kMaxLogLines = 2000;
constexpr int kMaxPortraitRows = 1000;

QString defaultAiRisksPrompt();
QString truncateBounded(const QString &text, int maxChars);
void startSizedWorkerThread(QThread *thread);
QString objectIconKeyForKind(quesail::MigrationObjectKind kind);
quesail::sql::compiler::Dialect highlightDialectForDriver(quesail::DatabaseKind kind);
void applyBadgeStyle(QLabel *label, const QString &text, const QString &kind);
QString preCheckSeverityLabel(const quesail::PreCheckItem &item);
QString selectionModeLabel(quesail::ObjectSelectionMode mode);
QString objectConflictLabel(quesail::ObjectConflictPolicy policy);
QString dataConflictLabel(quesail::DataConflictPolicy policy);
QString defaultSchemaHintForProfile(const quesail::ConnectionProfile &profile);
QString errorStatusDisplay(const quesail::MigrationErrorRecord &err);
QString resultStatusLabel(const QString &status);
std::optional<quesail::AiModelRequest> resolveRemoteAiRequest(const QString &dataDirectory);
QString makeTableDataObjectKey(const QString &schema, const QString &tableName);
quesail::MigrationObjectPlan *findObjectPlanMutable(quesail::MigrationTaskPlan &plan, const QString &objectKey);
const quesail::MigrationObjectPlan *findObjectPlanConst(const quesail::MigrationTaskPlan &plan,
                                                        const QString &objectKey);
quesail::MigrationObjectPlan *findTablePlanForDataKey(quesail::MigrationTaskPlan &plan, const QString &objectKey);
const quesail::MigrationObjectPlan *findTablePlanForDataKeyConst(const quesail::MigrationTaskPlan &plan,
                                                                  const QString &objectKey);
quesail::TableSubObjectPlan *findSubObjectPlanMutable(quesail::MigrationTaskPlan &plan,
                                                      const QString &subKey,
                                                      quesail::MigrationObjectPlan **parentOut = nullptr);
const quesail::TableSubObjectPlan *findSubObjectPlanConst(const quesail::MigrationTaskPlan &plan,
                                                          const QString &subKey,
                                                          const quesail::MigrationObjectPlan **parentOut = nullptr);
void syncTableSplitDdlFromSubObjects(quesail::MigrationObjectPlan &tableObj);
QString displayTargetDdlForObject(const quesail::MigrationObjectPlan &obj);
const quesail::MigrationObjectResult *findReportResultByKey(const quesail::MigrationTaskReport &report,
                                                             const QString &objectKey);
QString formatDurationMs(qint64 elapsedMs);
QString extractStepIdFromCurrentStep(const QString &currentStep);
QString inferLogLevel(const QString &msg, int errorCount);
QString formatTaskLogLine(const quesail::MigrationTaskLogEntry &entry);
QString taskStatusBadgeKind(quesail::MigrationTaskStatus status);
QString generateUniqueTaskId(const QVector<quesail::MigrationTaskRecord> &existing);

inline void syncSelectToolTip(QComboBox *combo) {
    if (combo)
        combo->setToolTip(combo->currentText());
}

inline void configureFixedElidedSelect(quesail::ui::Select *combo, int fixedWidth) {
    if (!combo)
        return;
    combo->setProperty("elideCurrentText", true);
    combo->setFixedWidth(fixedWidth);
    combo->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    QObject::connect(combo, &QComboBox::currentTextChanged, combo, [combo](const QString &text) {
        combo->setToolTip(text);
    });
    syncSelectToolTip(combo);
}

inline bool canAutoLoadMigrationProfileSilently(const std::optional<quesail::ConnectionProfile> &prof) {
    if (!prof)
        return false;
    quesail::ConnectionProfile copy = *prof;
    if (!quesail::tryPrepareSilentCredentials(copy))
        return false;
    return quesail::isFileDatabase(copy.driver) || !copy.host.trimmed().isEmpty() ||
           !copy.jdbcConnectionUrl.trimmed().isEmpty() || !copy.http.url.trimmed().isEmpty();
}

inline void populateSourceSchemaSelector(quesail::ui::ContextSelect *sourceSelect,
                                         const QVector<quesail::MigrationSchemaSummary> &summaries,
                                         QStringList &discoveredSourceSchemas,
                                         QSet<QString> &checkedSourceSchemas) {
    if (!sourceSelect)
        return;
    discoveredSourceSchemas.clear();
    const QString prevSelected = sourceSelect->currentData().toString();
    {
        QSignalBlocker b(sourceSelect);
        sourceSelect->clear();
        for (const auto &s : summaries) {
            discoveredSourceSchemas << s.name;
            const QString label = quesail::trText(QStringLiteral("%1 (%2 对象 · %3)"))
                                      .arg(s.name)
                                      .arg(s.objectCount)
                                      .arg(quesail::formatMigrationBytes(s.estimatedBytes));
            sourceSelect->addItem(quesail::ui::objectIcon(QStringLiteral("schema")), label, s.name);
            sourceSelect->setItemData(
                sourceSelect->count() - 1,
                quesail::trText(QStringLiteral("%1 个对象 · 约 %2"))
                    .arg(s.objectCount)
                    .arg(quesail::formatMigrationBytes(s.estimatedBytes)),
                Qt::ToolTipRole);
        }
        if (!prevSelected.isEmpty()) {
            const int idx = sourceSelect->findData(prevSelected);
            if (idx >= 0)
                sourceSelect->setCurrentIndex(idx);
        } else if (sourceSelect->count() > 0) {
            sourceSelect->setCurrentIndex(0);
        }
    }
    if (checkedSourceSchemas.isEmpty() && !sourceSelect->currentData().toString().isEmpty())
        checkedSourceSchemas.insert(sourceSelect->currentData().toString());
    syncSelectToolTip(sourceSelect);
}

inline void populateTargetSchemaSelector(quesail::ui::ContextSelect *targetSelect,
                                         const QStringList &discoveredTargetSchemas,
                                         const QStringList &sourceSchemas,
                                         const QString &customTargetSchema,
                                         const QString &preferredSchema) {
    if (!targetSelect)
        return;
    {
        QSignalBlocker b(targetSelect);
        targetSelect->clear();
        for (const QString &name : discoveredTargetSchemas)
            targetSelect->addItem(quesail::ui::objectIcon(QStringLiteral("schema")), name, name);
        auto ensureCandidate = [&](const QString &cand) {
            if (cand.isEmpty() || targetSelect->findData(cand) >= 0)
                return;
            targetSelect->addItem(
                quesail::ui::objectIcon(QStringLiteral("schema")),
                quesail::trText(QStringLiteral("%1 (待新建 · 将自动创建)")).arg(cand),
                cand);
        };
        for (const QString &srcSchema : sourceSchemas)
            ensureCandidate(srcSchema);
        ensureCandidate(customTargetSchema);
        if (!preferredSchema.isEmpty()) {
            const int idx = targetSelect->findData(preferredSchema);
            if (idx >= 0)
                targetSelect->setCurrentIndex(idx);
        } else if (targetSelect->count() > 0) {
            targetSelect->setCurrentIndex(0);
        }
    }
    syncSelectToolTip(targetSelect);
}

inline void populateDialogConnectionSelect(quesail::ui::Select *srcCombo,
                                           quesail::ui::Select *dstCombo,
                                           const QVector<quesail::ConnectionProfile> *profiles) {
    if (srcCombo) {
        srcCombo->clear();
        srcCombo->addItem(QStringLiteral("稍后选择"), QString{});
    }
    if (dstCombo) {
        dstCombo->clear();
        dstCombo->addItem(QStringLiteral("稍后选择"), QString{});
    }
    if (profiles) {
        for (const auto &p : *profiles) {
            if (quesail::isCommandDatabase(p.driver) || quesail::isNonDatabaseConnection(p.driver))
                continue;
            const QIcon icon = quesail::ui::connectionListIcon(p.driver);
            const QString name = p.name.isEmpty() ? p.database : p.name;
            const QString label = QStringLiteral("%1 (%2)").arg(name, quesail::databaseKindName(p.driver));
            if (srcCombo)
                srcCombo->addItem(icon, label, p.id);
            if (dstCombo && !p.readOnly)
                dstCombo->addItem(icon, label, p.id);
        }
    }
    syncSelectToolTip(srcCombo);
    syncSelectToolTip(dstCombo);
}

inline int countUnresolvedPreCheckBlockers(const QVector<quesail::PreCheckItem> &items) {
    int count = 0;
    for (const auto &item : items) {
        if (item.severity == quesail::PreCheckSeverity::Blocker && !item.userOverridden)
            ++count;
    }
    return count;
}

inline int firstUnresolvedPreCheckBlockerRow(const QVector<quesail::PreCheckItem> &items) {
    for (int i = 0; i < items.size(); ++i) {
        if (items[i].severity == quesail::PreCheckSeverity::Blocker && !items[i].userOverridden)
            return i;
    }
    return -1;
}

inline QString assessmentGateBlockReasonText(bool hasPortrait, bool hasPreChecks, int unresolvedBlockers) {
    if (!hasPortrait && !hasPreChecks)
        return QStringLiteral("请先完成「采集源库画像」和「执行迁移前检查」后再进入下一步。");
    if (!hasPortrait)
        return QStringLiteral("请先完成「采集源库画像」后再进入下一步。");
    if (!hasPreChecks)
        return QStringLiteral("请先完成「执行迁移前检查」后再进入下一步。");
    if (unresolvedBlockers > 0) {
        return quesail::trText(QStringLiteral("迁移前检查存在 %1 项阻断问题未解决，请先处理或对允许强制放行的项确认放行后再继续。"))
            .arg(unresolvedBlockers);
    }
    return {};
}

inline void refreshPreCheckStatusBadge(QLabel *badge, const QVector<quesail::PreCheckItem> &items) {
    if (!badge)
        return;
    if (items.isEmpty()) {
        applyBadgeStyle(badge, QStringLiteral("预检：未执行"), QStringLiteral("neutral"));
        return;
    }
    const int blockers = countUnresolvedPreCheckBlockers(items);
    int warnings = 0;
    for (const auto &item : items) {
        if (item.severity == quesail::PreCheckSeverity::Warning && !item.userOverridden)
            ++warnings;
    }
    if (blockers > 0)
        applyBadgeStyle(badge, quesail::trText(QStringLiteral("预检：阻断 %1 项")).arg(blockers), QStringLiteral("danger"));
    else if (warnings > 0)
        applyBadgeStyle(badge, quesail::trText(QStringLiteral("预检：警告 %1 项")).arg(warnings), QStringLiteral("warning"));
    else
        applyBadgeStyle(badge, QStringLiteral("预检：已通过"), QStringLiteral("success"));
}

inline QMenu *attachDelegateToolMenu(quesail::ui::Button *menuButton, QList<QToolButton *> delegates) {
    for (QToolButton *btn : delegates) {
        if (btn)
            btn->hide();
    }
    QMenu *menu = quesail::ui::attachToolbarMenu(menuButton, Qt::AlignLeft);
    QObject::connect(menu, &QMenu::aboutToShow, menu, [menu, delegates] {
        menu->clear();
        for (QToolButton *btn : delegates) {
            if (!btn)
                continue;
            QAction *act = menu->addAction(btn->icon(), quesail::trText(btn->text()));
            act->setIconVisibleInMenu(true);
            act->setEnabled(btn->isEnabled());
            act->setToolTip(quesail::trText(btn->toolTip()));
            QPointer<QToolButton> target(btn);
            QObject::connect(act, &QAction::triggered, menu, [target] {
                if (target)
                    target->click();
            });
        }
    });
    return menu;
}

struct ExecutionMonitorWidgets {
    QLabel *currentStepLabel = nullptr;
    QLabel *kpiActiveThreadsLabel = nullptr;
    QLabel *kpiElapsedEtaLabel = nullptr;
    QLabel *kpiRowsLabel = nullptr;
    QLabel *kpiCurrentObjLabel = nullptr;
    QLabel *kpiSpeedLabel = nullptr;
    quesail::ui::Button *liveErrorJumpButton = nullptr;
    QProgressBar *totalBar = nullptr;
    QProgressBar *s4Bar = nullptr;
    QProgressBar *s5Bar = nullptr;
    QProgressBar *s6Bar = nullptr;
    QProgressBar *tableBar = nullptr;
    QProgressBar *viewBar = nullptr;
    QProgressBar *routineBar = nullptr;
    QProgressBar *otherBar = nullptr;
    quesail::ui::Select *liveStatusFilter = nullptr;
    quesail::ui::TextInput *liveSearchInput = nullptr;
    quesail::ui::Select *logStepFilter = nullptr;
    quesail::ui::Select *logLevelFilter = nullptr;
    quesail::ui::TextInput *logSearchInput = nullptr;
};

inline void resetExecutionMonitorWidgets(const ExecutionMonitorWidgets &w,
                                         const quesail::MigrationTaskReport &report,
                                         quesail::MigrationTaskStatus status) {
    auto resetBar = [](QProgressBar *bar) {
        if (bar) {
            bar->setRange(0, 100);
            bar->setValue(0);
        }
    };
    resetBar(w.totalBar);
    resetBar(w.s4Bar);
    resetBar(w.s5Bar);
    resetBar(w.s6Bar);
    resetBar(w.tableBar);
    resetBar(w.viewBar);
    resetBar(w.routineBar);
    resetBar(w.otherBar);

    if (w.liveStatusFilter) { QSignalBlocker b(w.liveStatusFilter); w.liveStatusFilter->setCurrentIndex(0); }
    if (w.liveSearchInput) { QSignalBlocker b(w.liveSearchInput); w.liveSearchInput->clear(); }
    if (w.logStepFilter) { QSignalBlocker b(w.logStepFilter); w.logStepFilter->setCurrentIndex(0); }
    if (w.logLevelFilter) { QSignalBlocker b(w.logLevelFilter); w.logLevelFilter->setCurrentIndex(0); }
    if (w.logSearchInput) { QSignalBlocker b(w.logSearchInput); w.logSearchInput->clear(); }

    if (w.kpiActiveThreadsLabel)
        w.kpiActiveThreadsLabel->setText(QStringLiteral("活跃线程：0"));
    if (w.kpiCurrentObjLabel)
        w.kpiCurrentObjLabel->setText(QStringLiteral("当前对象：就绪"));
    if (w.kpiSpeedLabel)
        w.kpiSpeedLabel->setText(QStringLiteral("实时吞吐：0 行/秒 · 0.00 MB/秒"));

    if (report.objects.isEmpty()) {
        if (w.currentStepLabel)
            w.currentStepLabel->setText(QStringLiteral("当前步骤：就绪"));
        if (w.kpiElapsedEtaLabel)
            w.kpiElapsedEtaLabel->setText(QStringLiteral("已耗时：0 ms / 预计剩余：未知"));
        if (w.kpiRowsLabel)
            w.kpiRowsLabel->setText(QStringLiteral("已迁移：0 / 0 行"));
        if (w.liveErrorJumpButton)
            w.liveErrorJumpButton->hide();
        return;
    }

    auto isDoneStatus = [](const QString &st) {
        return st == QLatin1String("success") || st == QLatin1String("resolved") ||
               st == QLatin1String("warning") || st == QLatin1String("failed") ||
               st == QLatin1String("skipped");
    };
    int doneAll = 0, s4Done = 0, s4Tot = 0, s5Done = 0, s5Tot = 0, s6Done = 0, s6Tot = 0;
    int tblDone = 0, tblTot = 0, vwDone = 0, vwTot = 0, rtnDone = 0, rtnTot = 0, othDone = 0, othTot = 0;
    for (const auto &obj : report.objects) {
        const bool done = isDoneStatus(obj.status);
        if (done) ++doneAll;
        if (obj.kind == quesail::MigrationObjectKind::TableData) { ++s5Tot; if (done) ++s5Done; }
        else if (obj.stageOrder <= 2) { ++s4Tot; if (done) ++s4Done; }
        else if (obj.stageOrder >= 4) { ++s6Tot; if (done) ++s6Done; }

        switch (obj.kind) {
        case quesail::MigrationObjectKind::Table:
        case quesail::MigrationObjectKind::TableData:
            ++tblTot; if (done) ++tblDone; break;
        case quesail::MigrationObjectKind::View:
        case quesail::MigrationObjectKind::MaterializedView:
            ++vwTot; if (done) ++vwDone; break;
        case quesail::MigrationObjectKind::Function:
        case quesail::MigrationObjectKind::Procedure:
        case quesail::MigrationObjectKind::Package:
        case quesail::MigrationObjectKind::Trigger:
            ++rtnTot; if (done) ++rtnDone; break;
        default:
            ++othTot; if (done) ++othDone; break;
        }
    }
    auto applyBar = [](QProgressBar *bar, int done, int total) {
        if (bar && total > 0) {
            bar->setRange(0, total);
            bar->setValue(qBound(0, done, total));
        }
    };
    if (w.totalBar) {
        w.totalBar->setRange(0, 100);
        w.totalBar->setValue(qBound(0, doneAll * 100 / report.objects.size(), 100));
    }
    applyBar(w.s4Bar, s4Done, s4Tot);
    applyBar(w.s5Bar, s5Done, s5Tot);
    applyBar(w.s6Bar, s6Done, s6Tot);
    applyBar(w.tableBar, tblDone, tblTot);
    applyBar(w.viewBar, vwDone, vwTot);
    applyBar(w.routineBar, rtnDone, rtnTot);
    applyBar(w.otherBar, othDone, othTot);

    if (w.currentStepLabel) {
        w.currentStepLabel->setText(
            quesail::trText(QStringLiteral("当前步骤：%1")).arg(quesail::migrationTaskStatusLabel(status)));
    }
    if (w.kpiElapsedEtaLabel) {
        w.kpiElapsedEtaLabel->setText(
            quesail::trText(QStringLiteral("已耗时：%1 / 预计剩余：%2"))
                .arg(formatDurationMs(report.elapsedMs), formatDurationMs(0)));
    }
    if (w.kpiRowsLabel) {
        w.kpiRowsLabel->setText(
            quesail::trText(QStringLiteral("已迁移：%1 / %2 行"))
                .arg(report.totalMigratedRows)
                .arg(report.totalMigratedRows));
    }
    if (w.liveErrorJumpButton)
        w.liveErrorJumpButton->setVisible(!report.errors.isEmpty());
}

inline constexpr int kRouteSourceLabelRole = Qt::UserRole + 31;
inline constexpr int kRouteTargetLabelRole = Qt::UserRole + 32;
inline constexpr int kRouteSourceDriverRole = Qt::UserRole + 33;
inline constexpr int kRouteTargetDriverRole = Qt::UserRole + 34;

class MigrationRouteCellDelegate final : public QStyledItemDelegate {
public:
    explicit MigrationRouteCellDelegate(QObject *parent = nullptr) : QStyledItemDelegate(parent) {}

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        const QString srcLabel = index.data(kRouteSourceLabelRole).toString();
        const QString dstLabel = index.data(kRouteTargetLabelRole).toString();
        const QSize base = QStyledItemDelegate::sizeHint(option, index);
        if (srcLabel.isEmpty() && dstLabel.isEmpty())
            return base;
        const auto srcKind = static_cast<quesail::DatabaseKind>(index.data(kRouteSourceDriverRole).toInt());
        const auto dstKind = static_cast<quesail::DatabaseKind>(index.data(kRouteTargetDriverRole).toInt());
        const int iconPx = 16;
        const int gapPx = 5;
        const QFontMetrics fm(option.font);
        const int w = 6 + (srcKind != quesail::DatabaseKind::Unknown ? iconPx + gapPx : 0)
                      + fm.horizontalAdvance(srcLabel)
                      + fm.horizontalAdvance(QStringLiteral(" → "))
                      + (dstKind != quesail::DatabaseKind::Unknown ? iconPx + gapPx : 0)
                      + fm.horizontalAdvance(dstLabel) + 8;
        return QSize(w, qMax(base.height(), 24));
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        const QString srcLabel = index.data(kRouteSourceLabelRole).toString();
        const QString dstLabel = index.data(kRouteTargetLabelRole).toString();
        if (srcLabel.isEmpty() && dstLabel.isEmpty()) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }
        QStyleOptionViewItem opt = option;
        initStyleOption(&opt, index);
        opt.text.clear();
        opt.icon = QIcon();
        const QStyle *style = opt.widget ? opt.widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);

        const auto srcKind = static_cast<quesail::DatabaseKind>(index.data(kRouteSourceDriverRole).toInt());
        const auto dstKind = static_cast<quesail::DatabaseKind>(index.data(kRouteTargetDriverRole).toInt());
        const QIcon srcIcon = (srcKind != quesail::DatabaseKind::Unknown) ? quesail::ui::databaseIcon(srcKind) : QIcon{};
        const QIcon dstIcon = (dstKind != quesail::DatabaseKind::Unknown) ? quesail::ui::databaseIcon(dstKind) : QIcon{};
        const bool hasSrcIcon = !srcIcon.isNull();
        const bool hasDstIcon = !dstIcon.isNull();

        const QRect textRect = style->subElementRect(QStyle::SE_ItemViewItemText, &opt, opt.widget).adjusted(6, 0, -6, 0);
        if (textRect.width() <= 0 || textRect.height() <= 0)
            return;
        constexpr int iconPx = 16;
        constexpr int gapPx = 5;
        const QString arrow = QStringLiteral(" → ");
        const QFontMetrics fm(opt.font);
        const int arrowW = fm.horizontalAdvance(arrow);
        const int fixedW = arrowW + (hasSrcIcon ? iconPx + gapPx : 0) + (hasDstIcon ? iconPx + gapPx : 0);
        const int availTextW = qMax(0, textRect.width() - fixedW);
        int srcW = fm.horizontalAdvance(srcLabel);
        int dstW = fm.horizontalAdvance(dstLabel);
        QString srcText = srcLabel;
        QString dstText = dstLabel;
        if (srcW + dstW > availTextW && availTextW > 0) {
            const int half = availTextW / 2;
            const int srcBudget = (srcW <= half) ? srcW : ((dstW <= availTextW - half) ? (availTextW - dstW) : half);
            const int dstBudget = qMax(0, availTextW - srcBudget);
            srcText = fm.elidedText(srcLabel, Qt::ElideRight, srcBudget);
            dstText = fm.elidedText(dstLabel, Qt::ElideRight, dstBudget);
            srcW = fm.horizontalAdvance(srcText);
            dstW = fm.horizontalAdvance(dstText);
        } else if (availTextW == 0) {
            srcText.clear();
            dstText.clear();
            srcW = 0;
            dstW = 0;
        }

        const QColor fg = (opt.state & QStyle::State_Selected)
                              ? opt.palette.color(QPalette::HighlightedText)
                              : opt.palette.color(QPalette::Text);
        painter->save();
        painter->setClipRect(textRect);
        painter->setFont(opt.font);
        painter->setPen(fg);
        int x = textRect.left();
        const int iconY = textRect.top() + (textRect.height() - iconPx) / 2;
        if (hasSrcIcon) {
            srcIcon.paint(painter, QRect(x, iconY, iconPx, iconPx), Qt::AlignCenter);
            x += iconPx + gapPx;
        }
        painter->drawText(QRect(x, textRect.top(), srcW + 2, textRect.height()), Qt::AlignLeft | Qt::AlignVCenter, srcText);
        x += srcW;
        painter->drawText(QRect(x, textRect.top(), arrowW + 2, textRect.height()), Qt::AlignLeft | Qt::AlignVCenter, arrow);
        x += arrowW;
        if (hasDstIcon) {
            dstIcon.paint(painter, QRect(x, iconY, iconPx, iconPx), Qt::AlignCenter);
            x += iconPx + gapPx;
        }
        painter->drawText(QRect(x, textRect.top(), dstW + 2, textRect.height()), Qt::AlignLeft | Qt::AlignVCenter, dstText);
        painter->restore();
    }
};

inline void autoFitMigrationTableColumns(QTableView *view,
                                         int maxColumnWidth = quesail::ui::kDefaultMaxGridColumnWidth,
                                         int minColumnWidth = 56) {
    quesail::ui::autoFitGridColumns(view, maxColumnWidth, minColumnWidth, 120);
}

inline void installAdaptiveTableColumns(QTableView *view,
                                        int maxColumnWidth = quesail::ui::kDefaultMaxGridColumnWidth,
                                        int minColumnWidth = 56) {
    quesail::ui::installAdaptiveGridColumns(view, maxColumnWidth, minColumnWidth, 120);
}

inline quesail::ui::CheckBox *createEmulateSequencesCheck(QWidget *parent) {
    auto *cb = new quesail::ui::CheckBox(QStringLiteral("使用序列表模拟（无原生序列目标）"), parent);
    cb->setObjectName(QStringLiteral("transferEmulateSequencesCheck"));
    cb->setChecked(false);
    cb->setToolTip(QStringLiteral("默认关闭。勾选后，对于不支持原生 CREATE SEQUENCE 的目标库（如 MySQL、OceanBase MySQL 模式、SQLite），自动生成 _quesail_sequences 序列表与 _quesail_nextval/_quesail_currval 辅助函数（若目标支持），并自动改写过程与触发器中的 NEXTVAL/CURRVAL 引用。"));
    return cb;
}

} // namespace quesail::desktop::data_transfer_detail

class DataTransferPane::PortraitDetailModel final : public QAbstractTableModel {
public:
public:
    struct Row {
        QString category;
        QString schema;
        QString objectName;
        QString kindLabel;
        QString iconKey;
        QString metric;
        QString detail;
        QString severity; // "normal" / "warning" / "danger" / "accent"
    };
    explicit PortraitDetailModel(QObject *parent = nullptr);
    void setPortrait(const quesail::SourceDatabasePortrait &portrait, const QString &filterKey);
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
private:
    QVector<Row> rows_;
};

class DataTransferPane::PreCheckModel final : public QAbstractTableModel {
public:
    explicit PreCheckModel(QObject *parent = nullptr);
    void setItems(QVector<quesail::PreCheckItem> *items);
    void refresh();
    quesail::PreCheckItem *itemAt(int row);
    const quesail::PreCheckItem *itemAt(int row) const;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
private:
    QVector<quesail::PreCheckItem> *items_ = nullptr;
};

class DataTransferPane::ObjectPlanModel final : public QAbstractTableModel {
public:
public:
    struct RowEntry {
        int planIndex = -1;
        int subIndex = -1;    // >= 0 for Stage 4 sub-objects
        bool isDataRow = false; // true for Stage 3 TableData
        int stageOrder = 2;
    };
    explicit ObjectPlanModel(bool compactPreview = false, QObject *parent = nullptr);
    void setPlan(quesail::MigrationTaskPlan *plan);
    void setFilters(const QString &kindKey, const QString &schemaFilter, const QString &searchText,
                    bool onlySelected = false, const QString &previewCategory = {}, int stageFilter = 0,
                    bool onlyShowMatches = true);
    void setAllVisibleChecked(bool checked);
    void refreshObjectByKey(const QString &objectKey);
    QString entryKey(const RowEntry &entry) const;
    QString entryKeyAtVisibleRow(int row) const;
    int visibleRowForKey(const QString &objectKey) const;
    bool isDataRowAtVisibleRow(int row) const;
    quesail::TableSubObjectPlan *subObjectAtVisibleRow(int row);
    const quesail::TableSubObjectPlan *subObjectAtVisibleRow(int row) const;
    quesail::MigrationObjectPlan *objectAtVisibleRow(int row);
    const quesail::MigrationObjectPlan *objectAtVisibleRow(int row) const;
    int totalFlattenedCount() const;
    int selectedCount() const;
    qint64 selectedBytes() const;
    qint64 selectedRows() const;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;
private:
    void rebuildFilter();
    bool compactPreview_ = false;
    quesail::MigrationTaskPlan *plan_ = nullptr;
    QString kindFilter_;
    QString schemaFilter_;
    QString searchFilter_;
    QString previewCategory_;
    int stageFilter_ = 0;
    bool onlySelected_ = false;
    bool onlyShowMatches_ = true;
    int allEntriesCount_ = 0;
    int matchedVisibleCount_ = 0;
    QVector<RowEntry> visibleEntries_;
};

class DataTransferPane::ColumnMappingModel final : public QAbstractTableModel {
public:
    explicit ColumnMappingModel(QObject *parent = nullptr);
    void setObjectPlan(quesail::MigrationObjectPlan *obj, const quesail::ConnectionProfile *targetProfile);
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;
private:
    void regenerateTargetDdl();
    quesail::MigrationObjectPlan *obj_ = nullptr;
    const quesail::ConnectionProfile *targetProfile_ = nullptr;
};

class DataTransferPane::AiChangesModel final : public QAbstractTableModel {
public:
    explicit AiChangesModel(QObject *parent = nullptr);
    void setChanges(QVector<quesail::AiConversionChange> *changes);
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;
private:
    QVector<quesail::AiConversionChange> *changes_ = nullptr;
};

class DataTransferPane::ErrorQueueModel final : public QAbstractTableModel {
public:
    explicit ErrorQueueModel(QObject *parent = nullptr);
    void setErrors(QVector<quesail::MigrationErrorRecord> *errors);
    void setFilters(int categoryValue, const QString &kindKey, const QString &searchText);
    void refresh();
    quesail::MigrationErrorRecord *errorAtVisibleRow(int row);
    const quesail::MigrationErrorRecord *errorAtVisibleRow(int row) const;
    int visibleRowForObject(const QString &schema, const QString &name) const;
    QSet<QString> checkedObjectKeys() const;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;
private:
    void rebuildFilter();
    QVector<quesail::MigrationErrorRecord> *errors_ = nullptr;
    QSet<QString> checkedKeys_;
    int categoryFilter_ = -1;
    QString kindFilter_;
    QString searchFilter_;
    QVector<int> visibleIndices_;
};

class DataTransferPane::VerificationTableModel final : public QAbstractTableModel {
public:
public:
    enum class Mode { ObjectCounts, RowCounts, Routines, SampledDiffs, ForeignKeys };
    explicit VerificationTableModel(Mode mode, QObject *parent = nullptr);
    void setDataFromVerification(const quesail::PostMigrationVerification &ver);
    void clear();
    QPair<QString, QString> schemaAndNameAt(int row) const;
    const quesail::SampledDataDiff *sampleDiffAtRow(int row) const;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
private:
    Mode mode_;
    QVector<quesail::ObjectCountCheck> objectCounts_;
    QVector<quesail::TableRowCountCheck> rowCounts_;
    QVector<quesail::RoutineCompileCheck> routines_;
    QVector<quesail::SampledDataDiff> samples_;
    QVector<quesail::ForeignKeyIntegrityCheck> foreignKeys_;
};

class DataTransferPane::ReportObjectModel final : public QAbstractTableModel {
public:
    explicit ReportObjectModel(QObject *parent = nullptr);
    void setObjects(QVector<quesail::MigrationObjectResult> objects);
    void setAllObjects(QVector<quesail::MigrationObjectResult> objects);
    void upsertObject(const quesail::MigrationObjectResult &item);
    const quesail::MigrationObjectResult *objectAtVisibleRow(int row) const;
    int totalCount() const;
    int completedCount() const;
    void setFilters(const QString &kindKey, const QString &statusFilter, const QString &searchText);
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
private:
    bool matchesFilter(const quesail::MigrationObjectResult &o) const;
    void rebuildFilter();
    QVector<quesail::MigrationObjectResult> objects_;
    QHash<QString, int> indexByKey_;
    QString kindFilter_;
    QString statusFilter_;
    QString searchFilter_;
    QVector<int> visibleIndices_;
};

class DataTransferPane::MigrationTaskListModel final : public QAbstractTableModel {
public:
    explicit MigrationTaskListModel(QObject *parent = nullptr);
    void setTasks(QVector<quesail::MigrationTaskRecord> tasks);
    QStringList checkedVisibleTaskIds() const;
    void setAllVisibleChecked(bool checked);
    void clearChecked();
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;
    void setFilter(const QString &search, const QString &statusKey);
    const quesail::MigrationTaskRecord *taskAtRow(int row) const;
    int rowForTaskId(const QString &taskId) const;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
private:
    void rebuildFilter();
    QVector<quesail::MigrationTaskRecord> allTasks_;
    QString search_;
    QString statusKey_;
    QVector<int> visibleIndices_;
    QSet<QString> checkedTaskIds_;
};
