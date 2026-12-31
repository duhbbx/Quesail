// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/components.hpp"
#include "../apps/desktop/data_generator_rule_helpers.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QClipboard>
#include <QLabel>
#include <QPixmap>
#include <QtTest>

using quesail::ui::SingleLineStatusLabel;
using quesail::ui::StatusTone;
using quesail::ui::setStatusLabelText;
using quesail::ui::setStatusLabelTone;

class StatusLabelTest final : public QObject {
    Q_OBJECT

private slots:
    void semanticTonesAndLegacyAliases() {
        SingleLineStatusLabel label;
        label.resize(420, 28);

        label.setError(QStringLiteral("生成失败：非空字段没有数据库默认值"));
        QCOMPARE(label.statusTone(), StatusTone::Error);
        QVERIFY(label.hasCopyAction());
        QVERIFY(!label.copyButtonRect().isEmpty());

        label.setWarning(QStringLiteral("警告：部分列未配置规则"));
        QCOMPARE(label.statusTone(), StatusTone::Warning);
        QVERIFY(label.hasCopyAction());

        label.setSuccess(QStringLiteral("已完成"));
        QCOMPARE(label.statusTone(), StatusTone::Success);
        QVERIFY(!label.hasCopyAction());

        label.setInfo(QStringLiteral("提示信息"));
        QCOMPARE(label.statusTone(), StatusTone::Info);
        QVERIFY(!label.hasCopyAction());

        label.setMuted(QStringLiteral("空闲"));
        QCOMPARE(label.statusTone(), StatusTone::Muted);
        QVERIFY(!label.hasCopyAction());

        label.setStatus(QStringLiteral("就绪"), StatusTone::Normal);
        QCOMPARE(label.statusTone(), StatusTone::Normal);
        QVERIFY(!label.hasCopyAction());

        // Legacy string tone aliases
        setStatusLabelTone(&label, QStringLiteral("danger"));
        QCOMPARE(label.statusTone(), StatusTone::Error);
        setStatusLabelTone(&label, QStringLiteral("muted"));
        QCOMPARE(label.statusTone(), StatusTone::Muted);

        // Polymorphic QLabel helper
        QLabel *asBase = &label;
        setStatusLabelText(asBase, QStringLiteral("读取失败"), StatusTone::Error);
        QCOMPARE(label.text(), QStringLiteral("读取失败"));
        QCOMPARE(label.statusTone(), StatusTone::Error);
        QVERIFY(label.hasCopyAction());
    }

    void clickingInlineCopyCopiesFullErrorText() {
        SingleLineStatusLabel label;
        label.resize(480, 28);
        const QString msg = QStringLiteral("生成失败：非空字段没有数据库默认值，请指定生成规则：total_amount");
        label.setError(msg);
        label.show();
        QCoreApplication::processEvents();

        const QRect copyRect = label.copyButtonRect();
        QVERIFY(copyRect.isValid());
        QVERIFY(copyRect.left() >= 12);
        QVERIFY(label.rect().contains(copyRect));

        if (auto *cb = QApplication::clipboard())
            cb->clear();

        QTest::mouseClick(&label, Qt::LeftButton, Qt::NoModifier, copyRect.center());
        QCoreApplication::processEvents();

        if (auto *cb = QApplication::clipboard())
            QCOMPARE(cb->text(), msg);
    }

    void rendersAcrossAllBuiltInThemes() {
        SingleLineStatusLabel label;
        label.resize(400, 28);
        const QString origTheme = quesail::currentThemeId();
        for (const QString &themeId : {QStringLiteral("light"), QStringLiteral("dark"),
                                       QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            quesail::setCurrentThemeId(themeId);
            label.setError(QStringLiteral("执行失败：测试错误"));
            const QPixmap pm = label.grab();
            QVERIFY(!pm.isNull());
            label.setWarning(QStringLiteral("警告：测试警告"));
            QVERIFY(!label.grab().isNull());
            label.setSuccess(QStringLiteral("成功：测试成功"));
            QVERIFY(!label.grab().isNull());
        }
        quesail::setCurrentThemeId(origTheme);
    }

    void multiTableFkRelationAnalysisSelectsOnlyLinkedTables() {
        auto makeTable = [](const QString &schema, const QString &name) {
            quesail::TableDefinition d;
            d.node.kind = QStringLiteral("table");
            d.node.schema = schema;
            d.node.object = name;
            return d;
        };
        auto audit = makeTable(QStringLiteral("public"), QStringLiteral("audit_log"));
        auto customers = makeTable(QStringLiteral("public"), QStringLiteral("customers"));
        auto vip = makeTable(QStringLiteral("public"), QStringLiteral("vip_customers"));
        auto orders = makeTable(QStringLiteral("public"), QStringLiteral("orders"));
        quesail::TableObject fk;
        fk.kind = quesail::TableObjectKind::ForeignKey;
        fk.enabled = true;
        fk.referenceSchema = QStringLiteral("public");
        fk.referenceTable = QStringLiteral("customers");
        orders.objects.append(fk);

        const auto summary = quesail::ui::analyzeMultiTableFkRelations(
            {audit, customers, vip, orders}, false);
        QCOMPARE(summary.relatedKeys.size(), 2);
        QVERIFY(summary.relatedKeys.contains(QStringLiteral("public.customers")));
        QVERIFY(summary.relatedKeys.contains(QStringLiteral("public.orders")));
        QVERIFY(!summary.relatedKeys.contains(QStringLiteral("public.audit_log")));
        QVERIFY(!summary.relatedKeys.contains(QStringLiteral("public.vip_customers")));
        QCOMPARE(summary.referencedBy.value(QStringLiteral("public.customers")),
                 QStringList{QStringLiteral("orders")});
    }
};

QTEST_MAIN(StatusLabelTest)
#include "status_label_test.moc"
