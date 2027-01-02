#include "data_transfer_internal.hpp"
#include "data_transfer_pane.hpp"
#include "migration_report_dashboard.hpp"
#include "result_grid.hpp"

#include <QAbstractTableModel>
#include <QCoreApplication>
#include <QFontMetricsF>
#include <QHeaderView>
#include <QIcon>
#include <QPixmap>
#include <QStandardItemModel>
#include <QTableView>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>

namespace {

class MutableTestModel final : public QAbstractTableModel {
public:
    explicit MutableTestModel(QObject* parent = nullptr) : QAbstractTableModel(parent) {
        rows_.append(QStringList{QStringLiteral("t1"), QStringLiteral("ok")});
    }

    int rowCount(const QModelIndex& = {}) const override { return int(rows_.size()); }
    int columnCount(const QModelIndex& = {}) const override { return 2; }

    QVariant data(const QModelIndex& idx, int role = Qt::DisplayRole) const override {
        if (!idx.isValid() || idx.row() < 0 || idx.row() >= int(rows_.size()))
            return {};
        if (role == Qt::DisplayRole)
            return rows_.at(idx.row()).at(idx.column());
        return {};
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        return section == 0 ? QStringLiteral("对象") : QStringLiteral("执行状态与耗时说明");
    }

    void updateCell(int row, int col, const QString& val) {
        rows_[row][col] = val;
        const QModelIndex idx = index(row, col);
        emit dataChanged(idx, idx, {Qt::DisplayRole});
    }

private:
    QList<QStringList> rows_;
};

} // namespace

class AdaptiveTableColumnsTest final : public QObject {
    Q_OBJECT
private slots:
    void headerAndCellAutoFitWithIconsAndCheckboxes() {
        QStandardItemModel model(3, 4);
        model.setHorizontalHeaderLabels(QStringList{
            QStringLiteral("选"),
            QStringLiteral("执行阶段与并发线程说明表头"),
            QStringLiteral("对象名"),
            QStringLiteral("状态")
        });

        QPixmap px(16, 16);
        px.fill(Qt::blue);
        const QIcon testIcon(px);

        for (int r = 0; r < 3; ++r) {
            auto* cb = new QStandardItem();
            cb->setCheckable(true);
            cb->setCheckState(Qt::Checked);
            model.setItem(r, 0, cb);
            model.setItem(r, 1, new QStandardItem(QStringLiteral("S4")));
            auto* nameItem = new QStandardItem(QStringLiteral("orders"));
            if (r == 2) {
                nameItem->setText(QStringLiteral("customer_payment_settlement_history"));
                nameItem->setIcon(testIcon);
            }
            model.setItem(r, 2, nameItem);
            model.setItem(r, 3, new QStandardItem(QStringLiteral("成功")));
        }

        QTableView view;
        view.setSortingEnabled(true);
        view.setModel(&model);
        quesail::ui::autoFitGridColumns(&view, 420, 56, 120);

        auto* header = view.horizontalHeader();
        QVERIFY(header != nullptr);
        // Checkbox-only column stays compact (48..72 px).
        QVERIFY2(header->sectionSize(0) >= 48 && header->sectionSize(0) <= 72,
                 qPrintable(QString::number(header->sectionSize(0))));

        // Long Chinese header is never truncated even with DemiBold + sort indicator space.
        QFont demi = header->font();
        demi.setWeight(QFont::DemiBold);
        const int expectedHeaderW = int(std::ceil(QFontMetricsF(demi, header).horizontalAdvance(
            QStringLiteral("执行阶段与并发线程说明表头")))) + 26;
        QVERIFY2(header->sectionSize(1) >= expectedHeaderW,
                 qPrintable(QStringLiteral("actual=%1 expected>=%2").arg(header->sectionSize(1)).arg(expectedHeaderW)));

        // Icon + long text on row 2 (not row 0) expands width cleanly beyond plain text width.
        const int plainTextW = int(std::ceil(QFontMetricsF(view.font(), &view).horizontalAdvance(
            QStringLiteral("customer_payment_settlement_history"))));
        QVERIFY2(header->sectionSize(2) > plainTextW + 22,
                 qPrintable(QStringLiteral("actual=%1 plain=%2").arg(header->sectionSize(2)).arg(plainTextW)));
    }

    void installAdaptiveGridColumnsReactsToDataChanged() {
        MutableTestModel model;
        QTableView view;
        view.setModel(&model);
        view.resize(260, 220);
        quesail::ui::installAdaptiveGridColumns(&view, 360, 56, 120);
        view.show();
        QCoreApplication::processEvents();

        const int beforeW = view.horizontalHeader()->sectionSize(1);
        const QString longDetail = QStringLiteral("已完成数据校验与索引重建，共迁移 128000 行耗时 4.2s");
        model.updateCell(0, 1, longDetail);
        QCoreApplication::processEvents();

        const int afterW = view.horizontalHeader()->sectionSize(1);
        QVERIFY2(afterW > beforeW,
                 qPrintable(QStringLiteral("before=%1 after=%2").arg(beforeW).arg(afterW)));
        // Narrow viewport disables stretchLastSection so last column preserves fitted width.
        QVERIFY(!view.horizontalHeader()->stretchLastSection());
        QVERIFY(afterW >= 180);

        // QTableWidget item updates also trigger coalesced refit (non-last column avoids viewport stretch).
        QTableWidget tw(1, 3);
        tw.setHorizontalHeaderLabels(QStringList{QStringLiteral("键"), QStringLiteral("值"), QStringLiteral("备注")});
        tw.resize(640, 180);
        quesail::ui::installAdaptiveGridColumns(&tw, 360, 56, 120);
        tw.show();
        QCoreApplication::processEvents();
        const int twBefore = tw.horizontalHeader()->sectionSize(1);
        tw.setItem(0, 1, new QTableWidgetItem(QStringLiteral("very_long_migration_config_value_for_autofit")));
        QCoreApplication::processEvents();
        QVERIFY2(tw.horizontalHeader()->sectionSize(1) > twBefore,
                 qPrintable(QStringLiteral("before=%1 after=%2")
                                .arg(twBefore).arg(tw.horizontalHeader()->sectionSize(1))));
    }

    void migrationReportDashboardTablesAdaptToContent() {
        MigrationReportDashboard dash;
        dash.resize(960, 720);

        quesail::MigrationTaskReport report;
        report.taskId = QStringLiteral("task_col_fit");
        report.sourceName = QStringLiteral("src");
        report.targetName = QStringLiteral("dst");
        report.sourceDriver = quesail::DatabaseKind::MySQL;
        report.targetDriver = quesail::DatabaseKind::PostgreSQL;
        report.elapsedMs = 2500;

        quesail::MigrationObjectResult obj;
        obj.schema = QStringLiteral("sales_analytics_prod");
        obj.objectName = QStringLiteral("customer_order_settlement_detail_v2");
        obj.targetName = QStringLiteral("customer_order_settlement_detail_v2");
        obj.kind = quesail::MigrationObjectKind::Table;
        obj.stageOrder = 2;
        obj.status = QStringLiteral("failed");
        obj.migratedRows = 123456;
        obj.elapsedMs = 2500;
        obj.errorSummary = QStringLiteral("列类型精度不一致需人工核对");
        report.objects.append(obj);
        dash.setReport(report);

        auto* issuesTbl = dash.findChild<QTableWidget*>(QStringLiteral("transferReportIssuesTable"));
        auto* timingTbl = dash.findChild<QTableWidget*>(QStringLiteral("transferReportObjectTimingTable"));
        QVERIFY(issuesTbl != nullptr && timingTbl != nullptr);
        QVERIFY(issuesTbl->property("_adaptiveInstalled").toBool());
        QVERIFY(timingTbl->property("_adaptiveInstalled").toBool());

        const int origTimingObjW = timingTbl->columnWidth(1);
        const int expectedMinObjW = int(std::ceil(QFontMetricsF(timingTbl->font(), timingTbl).horizontalAdvance(
            QStringLiteral("sales_analytics_prod.customer_order_settlement_detail_v2"))));
        QVERIFY2(origTimingObjW >= qMin(360, expectedMinObjW),
                 qPrintable(QStringLiteral("actual=%1 expected>=%2").arg(origTimingObjW).arg(expectedMinObjW)));

        // Calling installAdaptiveGridColumns again is idempotent.
        quesail::ui::installAdaptiveGridColumns(timingTbl, 360, 56, 200);
        QCOMPARE(timingTbl->columnWidth(1), origTimingObjW);
    }

    void routeDelegatePaintsDualDatabaseIconsAndAdaptsWidth() {
        QStandardItemModel model(2, 2);
        model.setHorizontalHeaderLabels(QStringList{QStringLiteral("任务名称"), QStringLiteral("源库 → 目标库")});
        auto makeRoute = [](const QString &src, const QString &dst, quesail::DatabaseKind sk, quesail::DatabaseKind dk) {
            auto *item = new QStandardItem(QStringLiteral("%1 → %2").arg(src, dst));
            item->setData(src, quesail::desktop::data_transfer_detail::kRouteSourceLabelRole);
            item->setData(dst, quesail::desktop::data_transfer_detail::kRouteTargetLabelRole);
            item->setData(static_cast<int>(sk), quesail::desktop::data_transfer_detail::kRouteSourceDriverRole);
            item->setData(static_cast<int>(dk), quesail::desktop::data_transfer_detail::kRouteTargetDriverRole);
            return item;
        };
        model.setItem(0, 0, new QStandardItem(QStringLiteral("task_icons")));
        model.setItem(0, 1, makeRoute(QStringLiteral("mysql-wire"), QStringLiteral("openGauss 5.0"),
                                      quesail::DatabaseKind::MySQL, quesail::DatabaseKind::OpenGauss));
        model.setItem(1, 0, new QStandardItem(QStringLiteral("task_unknown")));
        model.setItem(1, 1, makeRoute(QStringLiteral("mysql-wire"), QStringLiteral("openGauss 5.0"),
                                      quesail::DatabaseKind::Unknown, quesail::DatabaseKind::Unknown));

        QTableView view;
        view.setModel(&model);
        auto *delegate = new quesail::desktop::data_transfer_detail::MigrationRouteCellDelegate(&view);
        view.setItemDelegateForColumn(1, delegate);

        QStyleOptionViewItem opt;
        opt.font = view.font();
        opt.widget = &view;
        const QSize withIcons = delegate->sizeHint(opt, model.index(0, 1));
        const QSize withoutIcons = delegate->sizeHint(opt, model.index(1, 1));
        QVERIFY2(withIcons.width() - withoutIcons.width() >= 36,
                 qPrintable(QStringLiteral("with=%1 without=%2").arg(withIcons.width()).arg(withoutIcons.width())));

        quesail::ui::installAdaptiveGridColumns(&view, 440, 56, 120);
        QVERIFY2(view.horizontalHeader()->sectionSize(1) >= withIcons.width(),
                 qPrintable(QStringLiteral("colW=%1 hint=%2").arg(view.horizontalHeader()->sectionSize(1)).arg(withIcons.width())));
        view.resize(480, 120);
        QVERIFY(!view.grab().isNull());

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QVector<quesail::ConnectionProfile> profiles;
        DataTransferPane pane(&profiles, {}, dir.path());
        auto *taskTable = pane.findChild<QTableView *>(QStringLiteral("transferTaskListTable"));
        QVERIFY(taskTable != nullptr);
        QVERIFY(taskTable->itemDelegateForColumn(1) != nullptr);
    }
};

QTEST_MAIN(AdaptiveTableColumnsTest)
#include "adaptive_table_columns_test.moc"
