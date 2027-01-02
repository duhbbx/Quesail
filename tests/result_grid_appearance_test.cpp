// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "application_settings.hpp"
#include "components.hpp"
#include "data_pane.hpp"
#include "result_grid.hpp"
#include "result_grid_appearance.hpp"
#include "result_model.hpp"
#include "result_view_options_popover.hpp"

#include <QAbstractButton>
#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QTemporaryDir>
#include <QToolButton>
#include <QWidget>
#include <QtTest>

using namespace quesail::ui;

class ResultGridAppearanceTest final : public QObject {
    Q_OBJECT

private slots:
    void fontPresetResolutionAndRowHeight() {
        ResultGridAppearance tabular;
        tabular.fontPreset = GridFontPreset::TabularSans;
        tabular.fontSize = 13;
        tabular.tabularNumbers = true;
        const QFont fTab = resolveResultGridFont(tabular);
        QCOMPARE(fTab.pixelSize(), 13);
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
        QVERIFY(fTab.featureTags().contains(QFont::Tag("tnum")));
#endif

        ResultGridAppearance mono = tabular;
        mono.fontPreset = GridFontPreset::Monospace;
        const QFont fMono = resolveResultGridFont(mono);
        QCOMPARE(fMono.pixelSize(), 13);
        QVERIFY(!fMono.family().isEmpty());

        ResultGridAppearance sys = tabular;
        sys.fontPreset = GridFontPreset::SystemUi;
        QCOMPARE(resolveResultGridFont(sys).pixelSize(), 13);

        ResultGridAppearance custom = tabular;
        custom.fontPreset = GridFontPreset::Custom;
        custom.customFontFamily = QStringLiteral("Menlo");
        QCOMPARE(resolveResultGridFont(custom).pixelSize(), 13);

        ResultGridAppearance compact = tabular;
        compact.rowDensity = GridRowDensity::Compact;
        ResultGridAppearance standard = tabular;
        standard.rowDensity = GridRowDensity::Standard;
        ResultGridAppearance comfortable = tabular;
        comfortable.rowDensity = GridRowDensity::Comfortable;
        QVERIFY(resultGridRowHeightPx(compact) < resultGridRowHeightPx(standard));
        QVERIFY(resultGridRowHeightPx(standard) < resultGridRowHeightPx(comfortable));

        ResultGridAppearance larger = standard;
        larger.fontSize = 18;
        QVERIFY(resultGridRowHeightPx(larger) > resultGridRowHeightPx(standard));
    }

    void numericColumnTypeDetectionAndAlignment() {
        QVERIFY(isNumericSqlColumnType(QStringLiteral("BIGINT")));
        QVERIFY(isNumericSqlColumnType(QStringLiteral("bigint unsigned")));
        QVERIFY(isNumericSqlColumnType(QStringLiteral("DECIMAL(18, 2)")));
        QVERIFY(isNumericSqlColumnType(QStringLiteral("NUMBER(20,0)")));
        QVERIFY(isNumericSqlColumnType(QStringLiteral("int8")));
        QVERIFY(isNumericSqlColumnType(QStringLiteral("FLOAT64")));
        QVERIFY(isNumericSqlColumnType(QStringLiteral("money")));
        QVERIFY(isNumericSqlColumnType(QStringLiteral("UINT64")));
        QVERIFY(!isNumericSqlColumnType(QStringLiteral("VARCHAR(64)")));
        QVERIFY(!isNumericSqlColumnType(QStringLiteral("TIMESTAMP")));
        QVERIFY(!isNumericSqlColumnType(QStringLiteral("POINT")));
        QVERIFY(!isNumericSqlColumnType(QStringLiteral("INTERVAL")));
        QVERIFY(!isNumericSqlColumnType(QStringLiteral("UUID")));

        quesail::QueryResult qr;
        qr.columns = QStringList{QStringLiteral("id"), QStringLiteral("amount"), QStringLiteral("name"), QStringLiteral("ts")};
        qr.columnTypes = QStringList{QStringLiteral("BIGINT"), QStringLiteral("DECIMAL(18,2)"), QStringLiteral("VARCHAR(64)"), QStringLiteral("BIGINT")};
        qr.rows.push_back({QStringLiteral("366089671509282816"), QStringLiteral("1234.56"), QStringLiteral("alice"), 1700000000LL});
        qr.rows.push_back({QVariant{}, QVariant{}, QStringLiteral("bob"), QVariant{}});

        ResultModel model;
        model.setResult(qr);
        model.setColumnFormat(3, ResultModel::ColumnDisplayFormat::UnixSecondsUtc);

        // Stringified BIGINT & DECIMAL right-aligned by default
        QCOMPARE(model.data(model.index(0, 0), Qt::TextAlignmentRole).toInt(), int(Qt::AlignRight | Qt::AlignVCenter));
        QCOMPARE(model.data(model.index(0, 1), Qt::TextAlignmentRole).toInt(), int(Qt::AlignRight | Qt::AlignVCenter));
        QCOMPARE(model.data(model.index(0, 2), Qt::TextAlignmentRole).toInt(), int(Qt::AlignLeft | Qt::AlignVCenter));
        // Epoch formatted as timestamp stays left-aligned
        QCOMPARE(model.data(model.index(0, 3), Qt::TextAlignmentRole).toInt(), int(Qt::AlignLeft | Qt::AlignVCenter));
        // NULL always left-aligned
        QCOMPARE(model.data(model.index(1, 0), Qt::TextAlignmentRole).toInt(), int(Qt::AlignLeft | Qt::AlignVCenter));

        // Toggle to left-align
        model.setNumericRightAligned(false);
        QCOMPARE(model.data(model.index(0, 0), Qt::TextAlignmentRole).toInt(), int(Qt::AlignLeft | Qt::AlignVCenter));
        QCOMPARE(model.data(model.index(0, 1), Qt::TextAlignmentRole).toInt(), int(Qt::AlignLeft | Qt::AlignVCenter));
    }

    void dataGridModelNumericAlignment() {
        quesail::DataPageResult page;
        quesail::TableColumn cId;
        cId.name = QStringLiteral("id");
        cId.type = QStringLiteral("BIGINT");
        quesail::TableColumn cNote;
        cNote.name = QStringLiteral("note");
        cNote.type = QStringLiteral("VARCHAR(64)");
        page.schema.columns = {cId, cNote};
        page.result.columns = QStringList{QStringLiteral("id"), QStringLiteral("note")};
        page.result.columnTypes = QStringList{QStringLiteral("BIGINT"), QStringLiteral("VARCHAR(64)")};
        page.result.rows.push_back({QStringLiteral("367304275614765056"), QStringLiteral("hello")});

        DataGridModel model;
        model.setPage(page);

        QCOMPARE(model.data(model.index(0, 0), Qt::TextAlignmentRole).toInt(), int(Qt::AlignRight | Qt::AlignVCenter));
        QCOMPARE(model.data(model.index(0, 1), Qt::TextAlignmentRole).toInt(), int(Qt::AlignLeft | Qt::AlignVCenter));

        model.setNumericRightAligned(false);
        QCOMPARE(model.data(model.index(0, 0), Qt::TextAlignmentRole).toInt(), int(Qt::AlignLeft | Qt::AlignVCenter));
    }

    void popoverUpdatesBusAndLiveGrid() {
        auto &bus = ResultGridAppearanceBus::instance();
        ResultGridAppearance initial;
        initial.fontPreset = GridFontPreset::TabularSans;
        initial.fontSize = 12;
        initial.numericAlign = GridNumericAlign::Right;
        bus.setFromSettings(initial);

        int persistCalls = 0;
        ResultGridAppearance lastPersisted;
        bus.setPersistCallback([&](const ResultGridAppearance &a) {
            ++persistCalls;
            lastPersisted = a;
        });

        QWidget host;
        auto *barLayout = new QHBoxLayout(&host);
        auto *sibling = new QToolButton(&host);
        barLayout->addWidget(sibling);
        auto *viewBtn = attachResultViewOptionsButton(sibling);
        QVERIFY(viewBtn != nullptr);

        ObjectGrid grid(&host);
        ResultModel model;
        quesail::QueryResult qr;
        qr.columns = QStringList{QStringLiteral("id")};
        qr.columnTypes = QStringList{QStringLiteral("BIGINT")};
        qr.rows.push_back({QStringLiteral("12345")});
        model.setResult(qr);
        grid.setModel(&model);
        configureResultGrid(&grid);

        auto *popover = viewBtn->findChild<ResultViewOptionsPopover *>();
        QVERIFY(popover != nullptr);
        popover->syncFromCurrent();

        auto *alignLeft = popover->findChild<QAbstractButton *>(QStringLiteral("resultViewAlignLeft"));
        auto *incBtn = popover->findChild<QAbstractButton *>(QStringLiteral("resultViewFontSizeInc"));
        auto *fontSelect = popover->findChild<QComboBox *>(QStringLiteral("resultViewFontSelect"));
        QVERIFY(alignLeft && incBtn && fontSelect);

        alignLeft->click();
        QCOMPARE(model.numericRightAligned(), false);
        QCOMPARE(bus.current().numericAlign, GridNumericAlign::Left);

        incBtn->click();
        QCOMPARE(bus.current().fontSize, 13);
        QCOMPARE(grid.font().pixelSize(), 13);

        const int monoIdx = fontSelect->findData(QStringLiteral("preset:monospace"));
        QVERIFY(monoIdx >= 0);
        fontSelect->setCurrentIndex(monoIdx);
        QCOMPARE(bus.current().fontPreset, GridFontPreset::Monospace);
        QVERIFY(persistCalls >= 3);
        QCOMPARE(lastPersisted.fontPreset, GridFontPreset::Monospace);
        bus.setPersistCallback({});
    }

    void applicationSettingsRoundTrip() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("settings.sqlite"));

        ApplicationSettings s;
        s.gridFontPreset = QStringLiteral("monospace");
        s.gridFontFamily = QStringLiteral("JetBrains Mono");
        s.gridFontSize = 14;
        s.gridTabularNumbers = false;
        s.gridNumericAlign = QStringLiteral("left");
        s.gridRowDensity = QStringLiteral("comfortable");
        s.gridHighlightMatchingValues = true;
        s.gridShowInvisibleChars = true;
        saveApplicationSettings(path, s);

        const ApplicationSettings loaded = loadApplicationSettings(path);
        QCOMPARE(loaded.gridFontPreset, QStringLiteral("monospace"));
        QCOMPARE(loaded.gridFontFamily, QStringLiteral("JetBrains Mono"));
        QCOMPARE(loaded.gridFontSize, 14);
        QCOMPARE(loaded.gridTabularNumbers, false);
        QCOMPARE(loaded.gridNumericAlign, QStringLiteral("left"));
        QCOMPARE(loaded.gridRowDensity, QStringLiteral("comfortable"));
        QCOMPARE(loaded.gridHighlightMatchingValues, true);
        QCOMPARE(loaded.gridShowInvisibleChars, true);
    }
};

QTEST_MAIN(ResultGridAppearanceTest)
#include "result_grid_appearance_test.moc"
