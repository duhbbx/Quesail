// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/components.hpp"
#include "../apps/desktop/data_generator_rule_helpers.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QLabel>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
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

    void repeatedClicksReuseSingleDetailDialogAndUpdateContent() {
        QWidget host;
        host.resize(400, 80);
        auto *label = new SingleLineStatusLabel(&host);
        label->setGeometry(0, 0, 240, 28);
        const QString msg1 = QStringLiteral(
            "当前账号无权访问 snapshot 模式（需 sysadmin / monitoradmin 角色，或由管理员执行 GRANT USAGE ON SCHEMA snapshot）");
        const QString msg2 = QStringLiteral(
            "执行失败：目标表空间不存在或权限不足，请检查用户授权与默认表空间设置后重试");
        label->setError(msg1);
        host.show();
        QCoreApplication::processEvents();

        const QPoint textClickPos(20, label->height() / 2);
        QVERIFY(!label->copyButtonRect().contains(textClickPos));

        // Repeated clicks must only keep a single detail dialog open.
        for (int i = 0; i < 3; ++i) {
            QTest::mouseClick(label, Qt::LeftButton, Qt::NoModifier, textClickPos);
            QCoreApplication::processEvents();
        }
        auto dialogs = host.findChildren<QDialog *>(
            QStringLiteral("singleLineStatusDetailDialog"), Qt::FindDirectChildrenOnly);
        QCOMPARE(dialogs.size(), 1);
        auto *editor = dialogs.first()->findChild<QPlainTextEdit *>(
            QStringLiteral("singleLineStatusDetailEditor"));
        QVERIFY(editor);
        QCOMPARE(editor->toPlainText(), msg1);

        // Updating the message and clicking again reuses the same dialog and updates copy target.
        label->setError(msg2);
        QTest::mouseClick(label, Qt::LeftButton, Qt::NoModifier, textClickPos);
        QCoreApplication::processEvents();
        dialogs = host.findChildren<QDialog *>(
            QStringLiteral("singleLineStatusDetailDialog"), Qt::FindDirectChildrenOnly);
        QCOMPARE(dialogs.size(), 1);
        QCOMPARE(editor->toPlainText(), msg2);

        QPushButton *copyBtn = nullptr;
        for (auto *btn : dialogs.first()->findChildren<QPushButton *>()) {
            if (btn->text() == QStringLiteral("复制")) {
                copyBtn = btn;
                break;
            }
        }
        QVERIFY(copyBtn);
        if (auto *cb = QApplication::clipboard())
            cb->clear();
        copyBtn->click();
        QCoreApplication::processEvents();
        if (auto *cb = QApplication::clipboard())
            QCOMPARE(cb->text(), msg2);

        // After closing, a new click opens a fresh single detail dialog.
        dialogs.first()->close();
        QCoreApplication::processEvents();
        QTest::mouseClick(label, Qt::LeftButton, Qt::NoModifier, textClickPos);
        QCoreApplication::processEvents();
        dialogs = host.findChildren<QDialog *>(
            QStringLiteral("singleLineStatusDetailDialog"), Qt::FindDirectChildrenOnly);
        QCOMPARE(dialogs.size(), 1);
    }

    void detailDialogDisplaysAndTogglesAssociatedSql() {
        QWidget host;
        host.resize(400, 80);
        auto *label = new SingleLineStatusLabel(&host);
        label->setGeometry(0, 0, 240, 28);
        const QString errMsg = QStringLiteral(
            "执行失败：第 1 条语句失败：ERROR: syntax error at or near \"4\"");
        const QString sqlText = QStringLiteral("SELECT definition FROM pg_get_functiondef(16395);");
        label->setError(errMsg);
        host.show();
        QCoreApplication::processEvents();

        const QPoint textClickPos(20, label->height() / 2);
        QVERIFY(!label->copyButtonRect().contains(textClickPos));

        // Without detailSql, SQL section and Copy SQL button stay hidden.
        QTest::mouseClick(label, Qt::LeftButton, Qt::NoModifier, textClickPos);
        QCoreApplication::processEvents();
        auto dialogs = host.findChildren<QDialog *>(
            QStringLiteral("singleLineStatusDetailDialog"), Qt::FindDirectChildrenOnly);
        QCOMPARE(dialogs.size(), 1);
        auto *dlg = dialogs.first();
        auto *sqlContainer = dlg->findChild<QWidget *>(QStringLiteral("singleLineStatusDetailSqlContainer"));
        auto *sqlEditor = dlg->findChild<QPlainTextEdit *>(QStringLiteral("singleLineStatusDetailSqlEditor"));
        auto *copySqlBtn = dlg->findChild<QPushButton *>(QStringLiteral("singleLineStatusCopySqlButton"));
        QVERIFY(sqlContainer && sqlEditor && copySqlBtn);
        QVERIFY(sqlContainer->isHidden());
        QVERIFY(copySqlBtn->isHidden());

        // Attach SQL and click again -> reuses dialog and displays SQL section.
        quesail::ui::setStatusLabelDetailSql(label, sqlText);
        QCOMPARE(label->detailSql(), sqlText);
        QTest::mouseClick(label, Qt::LeftButton, Qt::NoModifier, textClickPos);
        QCoreApplication::processEvents();
        dialogs = host.findChildren<QDialog *>(
            QStringLiteral("singleLineStatusDetailDialog"), Qt::FindDirectChildrenOnly);
        QCOMPARE(dialogs.size(), 1);
        QVERIFY(!sqlContainer->isHidden());
        QVERIFY(!copySqlBtn->isHidden());
        QCOMPARE(sqlEditor->toPlainText(), sqlText);

        if (auto *cb = QApplication::clipboard())
            cb->clear();
        copySqlBtn->click();
        QCoreApplication::processEvents();
        if (auto *cb = QApplication::clipboard())
            QCOMPARE(cb->text(), sqlText);

        QPushButton *copyBtn = nullptr;
        for (auto *btn : dlg->findChildren<QPushButton *>()) {
            if (btn->text() == QStringLiteral("复制")) {
                copyBtn = btn;
                break;
            }
        }
        QVERIFY(copyBtn);
        if (auto *cb = QApplication::clipboard())
            cb->clear();
        copyBtn->click();
        QCoreApplication::processEvents();
        if (auto *cb = QApplication::clipboard())
            QCOMPARE(cb->text(), errMsg);

        // Changing status clears stored detailSql and hides SQL section on next click.
        label->setSuccess(QStringLiteral("执行成功"));
        QVERIFY(label->detailSql().isEmpty());
        label->setError(errMsg);
        QTest::mouseClick(label, Qt::LeftButton, Qt::NoModifier, textClickPos);
        QCoreApplication::processEvents();
        QVERIFY(sqlContainer->isHidden());
        QVERIFY(copySqlBtn->isHidden());
    }
};

QTEST_MAIN(StatusLabelTest)
#include "status_label_test.moc"
