// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "account_security_tools.hpp"

#include "components.hpp"
#include "kv_browser_export.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QRegularExpression>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

namespace quesail {
namespace {

void applyFixedFont(QPlainTextEdit *edit) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    edit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
#else
    QFontDatabase fdb;
    edit->setFont(fdb.systemFont(QFontDatabase::FixedFont));
#endif
}

QString quoteIdentifierForProfile(const ConnectionProfile &profile, const QString &name) {
    if (isMySqlFamily(profile.driver)) {
        QString escaped = name;
        escaped.replace(QLatin1Char('`'), QStringLiteral("``"));
        return QLatin1Char('`') + escaped + QLatin1Char('`');
    }
    if (profile.driver == DatabaseKind::SQLServer) {
        QString escaped = name;
        escaped.replace(QLatin1Char(']'), QStringLiteral("]]"));
        return QLatin1Char('[') + escaped + QLatin1Char(']');
    }
    QString escaped = name;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

} // namespace

QString buildClonePermissionSql(const ConnectionProfile &profile,
                                const ServerPrincipal &source,
                                const QString &targetName,
                                const QStringList &permissionLines) {
    const QString target = targetName.trimmed();
    if (target.isEmpty())
        return {};
    const QString quotedTarget = quoteIdentifierForProfile(profile, target);
    const QString quotedSource = quoteIdentifierForProfile(profile, source.name);

    QStringList out;
    out << quesail::trText(QStringLiteral("-- 从 %1 复制权限到 %2（执行前请核对）")).arg(source.name, target);
    int generated = 0;

    static const QRegularExpression grantToRe(QStringLiteral(R"re(\bTO\s+([^\s;]+))re"),
                                              QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression roleLineRe(QStringLiteral(R"re(^(?:ROLE|MEMBER OF|成员)\s*[:·]?\s*(.+)$)re"),
                                               QRegularExpression::CaseInsensitiveOption);

    for (const QString &raw : permissionLines) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith(QStringLiteral("--")))
            continue;
        if (line.startsWith(QStringLiteral("GRANT "), Qt::CaseInsensitive)) {
            QString rewritten = line;
            if (!quotedSource.isEmpty() && rewritten.contains(quotedSource, Qt::CaseInsensitive)) {
                rewritten.replace(quotedSource, quotedTarget, Qt::CaseInsensitive);
            } else {
                const auto m = grantToRe.match(rewritten);
                if (m.hasMatch())
                    rewritten.replace(int(m.capturedStart(1)), int(m.capturedLength(1)), quotedTarget);
            }
            if (!rewritten.endsWith(QLatin1Char(';')))
                rewritten += QLatin1Char(';');
            out << rewritten;
            ++generated;
            continue;
        }
        const auto rm = roleLineRe.match(line);
        if (rm.hasMatch()) {
            const QString roleName = rm.captured(1).trimmed();
            if (!roleName.isEmpty()) {
                out << QStringLiteral("GRANT %1 TO %2;").arg(quoteIdentifierForProfile(profile, roleName), quotedTarget);
                ++generated;
            }
            continue;
        }
        // Fallback: preserve non-empty privilege note as a review comment.
        out << (QStringLiteral("-- ") + line);
    }

    if (generated == 0)
        out << quesail::trText(QStringLiteral("-- 未识别到可直接改写的 GRANT 语句，请参照上方注释手工确认。"));
    return out.join(QLatin1Char('\n'));
}

void openClonePermissionsDialog(QWidget *parent,
                                const ConnectionProfile &profile,
                                const ServerPrincipal &source,
                                const QVector<ServerPrincipal> &allPrincipals,
                                const QStringList &permissionLines) {
    quesail::ui::Dialog dialog(parent);
    dialog.setObjectName(QStringLiteral("serverAccountCloneDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("克隆权限：%1")).arg(principalLabel(source)));
    dialog.resize(700, 480);
    auto *root = new QVBoxLayout(&dialog);

    auto *pickRow = new QHBoxLayout;
    pickRow->addWidget(new QLabel(quesail::trText(QStringLiteral("目标账号")), &dialog));
    auto *targetCombo = new quesail::ui::Select(&dialog);
    targetCombo->setObjectName(QStringLiteral("cloneTargetPrincipal"));
    targetCombo->setEditable(true);
    targetCombo->setInsertPolicy(QComboBox::NoInsert);
    for (const auto &p : allPrincipals) {
        if (p.name != source.name)
            targetCombo->addItem(principalLabel(p), p.name);
    }
    if (targetCombo->lineEdit())
        targetCombo->lineEdit()->setPlaceholderText(quesail::trText(QStringLiteral("选择已有账号或输入新账号名")));
    pickRow->addWidget(targetCombo, 1);
    root->addLayout(pickRow);

    auto *preview = new QPlainTextEdit(&dialog);
    preview->setObjectName(QStringLiteral("clonePermissionSqlPreview"));
    preview->setReadOnly(true);
    preview->setLineWrapMode(QPlainTextEdit::NoWrap);
    applyFixedFont(preview);
    root->addWidget(preview, 1);

    auto updatePreview = [&] {
        const QString target = targetCombo->currentText().trimmed();
        const QString effective = target.isEmpty() ? QStringLiteral("new_account") : target;
        preview->setPlainText(buildClonePermissionSql(profile, source, effective, permissionLines));
    };
    QObject::connect(targetCombo, &QComboBox::currentTextChanged, &dialog, updatePreview);
    updatePreview();

    auto *actions = new QHBoxLayout;
    auto *copyBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("复制 SQL")), &dialog);
    auto *closeBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), &dialog);
    actions->addWidget(copyBtn);
    actions->addStretch(1);
    actions->addWidget(closeBtn);
    root->addLayout(actions);
    QObject::connect(copyBtn, &QPushButton::clicked, &dialog, [preview] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(preview->toPlainText());
    });
    QObject::connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    dialog.exec();
}

void openAccountPermissionDiffDialog(QWidget *parent,
                                     const ServerPrincipal &current,
                                     const QVector<ServerPrincipal> &allPrincipals,
                                     const QHash<QString, QStringList> &cachedPermissions,
                                     AccountDetailsLoader loadDetails) {
    quesail::ui::Dialog dialog(parent);
    dialog.setObjectName(QStringLiteral("serverAccountDiffDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("权限差异对比")));
    dialog.resize(740, 520);
    auto *root = new QVBoxLayout(&dialog);

    auto *pickRow = new QHBoxLayout;
    auto *leftCombo = new quesail::ui::Select(&dialog);
    leftCombo->setObjectName(QStringLiteral("accountDiffLeft"));
    auto *rightCombo = new quesail::ui::Select(&dialog);
    rightCombo->setObjectName(QStringLiteral("accountDiffRight"));

    auto keyFor = [](const ServerPrincipal &p) {
        return QString::number(int(p.kind)) + QChar(0) + p.name + QChar(0) + p.host;
    };
    QHash<QString, ServerPrincipal> byKey;
    QHash<QString, QStringList> localCache = cachedPermissions;
    int leftIdx = 0;
    int rightIdx = 0;
    for (int i = 0; i < int(allPrincipals.size()); ++i) {
        const auto &p = allPrincipals.at(i);
        const QString k = keyFor(p);
        byKey.insert(k, p);
        const QString label = principalLabel(p);
        leftCombo->addItem(label, k);
        rightCombo->addItem(label, k);
        if (k == keyFor(current))
            leftIdx = i;
        else if (rightIdx == leftIdx)
            rightIdx = i;
    }
    if (leftIdx == rightIdx && rightCombo->count() > 1)
        rightIdx = (leftIdx + 1) % rightCombo->count();
    leftCombo->setCurrentIndex(leftIdx);
    rightCombo->setCurrentIndex(rightIdx);

    pickRow->addWidget(new QLabel(quesail::trText(QStringLiteral("基准账号")), &dialog));
    pickRow->addWidget(leftCombo, 1);
    pickRow->addSpacing(8);
    pickRow->addWidget(new QLabel(quesail::trText(QStringLiteral("对比账号")), &dialog));
    pickRow->addWidget(rightCombo, 1);
    root->addLayout(pickRow);

    auto *summary = new QLabel(&dialog);
    summary->setObjectName(QStringLiteral("accountDiffSummary"));
    root->addWidget(summary);

    auto *output = new QPlainTextEdit(&dialog);
    output->setObjectName(QStringLiteral("accountDiffOutput"));
    output->setReadOnly(true);
    output->setLineWrapMode(QPlainTextEdit::NoWrap);
    applyFixedFont(output);
    root->addWidget(output, 1);

    auto renderDiff = [&] {
        const QString lk = leftCombo->currentData().toString();
        const QString rk = rightCombo->currentData().toString();
        const QString leftText = localCache.value(lk).join(QLatin1Char('\n'));
        const QString rightText = localCache.value(rk).join(QLatin1Char('\n'));
        const auto lines = computeKvLineDiff(leftText, rightText);
        const auto spec = activeThemeSpec();
        QColor addBg(spec.colors.success);
        addBg.setAlpha(spec.isDark ? 55 : 35);
        QColor remBg(spec.colors.danger);
        remBg.setAlpha(spec.isDark ? 55 : 35);
        QTextCharFormat eqFmt;
        eqFmt.setForeground(QColor(spec.editor.foreground));
        QTextCharFormat addFmt = eqFmt;
        addFmt.setBackground(addBg);
        QTextCharFormat remFmt = eqFmt;
        remFmt.setBackground(remBg);

        int added = 0, removed = 0, equal = 0;
        output->clear();
        QTextCursor cursor(output->document());
        for (int i = 0; i < int(lines.size()); ++i) {
            if (i > 0)
                cursor.insertBlock();
            const auto &line = lines.at(i);
            if (line.kind == KvDiffLine::Kind::Added) {
                ++added;
                cursor.insertText(QStringLiteral("+ ") + line.text, addFmt);
            } else if (line.kind == KvDiffLine::Kind::Removed) {
                ++removed;
                cursor.insertText(QStringLiteral("- ") + line.text, remFmt);
            } else {
                ++equal;
                cursor.insertText(QStringLiteral("  ") + line.text, eqFmt);
            }
        }
        summary->setText((added == 0 && removed == 0)
            ? quesail::trText(QStringLiteral("两个账号的权限完全一致"))
            : quesail::trText(QStringLiteral("新增 %1 项 · 缺少 %2 项 · 相同 %3 项"))
                  .arg(added).arg(removed).arg(equal));
    };

    auto ensureAndRender = [&] {
        const QString lk = leftCombo->currentData().toString();
        const QString rk = rightCombo->currentData().toString();
        const bool needLeft = !lk.isEmpty() && !localCache.contains(lk) && byKey.contains(lk) && loadDetails;
        const bool needRight = !rk.isEmpty() && !localCache.contains(rk) && byKey.contains(rk) && loadDetails;
        if (needLeft) {
            summary->setText(quesail::trText(QStringLiteral("正在读取账号权限")));
            loadDetails(byKey.value(lk), [guard = QPointer<QDialog>(&dialog), &localCache, lk, &renderDiff](const QStringList &lines) {
                if (!guard) return;
                localCache.insert(lk, lines);
                renderDiff();
            });
            return;
        }
        if (needRight) {
            summary->setText(quesail::trText(QStringLiteral("正在读取账号权限")));
            loadDetails(byKey.value(rk), [guard = QPointer<QDialog>(&dialog), &localCache, rk, &renderDiff](const QStringList &lines) {
                if (!guard) return;
                localCache.insert(rk, lines);
                renderDiff();
            });
            return;
        }
        renderDiff();
    };

    QObject::connect(leftCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, ensureAndRender);
    QObject::connect(rightCombo, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, ensureAndRender);
    ensureAndRender();

    auto *actions = new QHBoxLayout;
    auto *copyBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("复制差异")), &dialog);
    auto *closeBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), &dialog);
    actions->addWidget(copyBtn);
    actions->addStretch(1);
    actions->addWidget(closeBtn);
    root->addLayout(actions);
    QObject::connect(copyBtn, &QPushButton::clicked, &dialog, [output] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(output->toPlainText());
    });
    QObject::connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    dialog.exec();
}

void openPgRlsManagerDialog(QWidget *parent,
                            const QString &databaseName,
                            const QStringList &schemas,
                            std::function<void(const QString &schema, std::function<void(const QStringList &)>)> loadTables,
                            PgRlsSqlExecutor runSql) {
    quesail::ui::Dialog dialog(parent);
    dialog.setObjectName(QStringLiteral("pgRlsDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("PostgreSQL 行级安全 (RLS)")));
    dialog.resize(820, 540);
    auto *root = new QVBoxLayout(&dialog);

    auto *topRow = new QHBoxLayout;
    auto *schemaCombo = new quesail::ui::Select(&dialog);
    schemaCombo->setObjectName(QStringLiteral("pgRlsSchemaCombo"));
    schemaCombo->setEditable(true);
    schemaCombo->addItems(schemas);
    if (schemas.isEmpty())
        schemaCombo->setEditText(QStringLiteral("public"));

    auto *tableCombo = new quesail::ui::Select(&dialog);
    tableCombo->setObjectName(QStringLiteral("pgRlsTableCombo"));
    tableCombo->setEditable(true);

    auto *refreshBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("刷新")),
                                               "pgRlsRefresh",
                                               quesail::ui::QuickActionIcon::Refresh, &dialog);
    topRow->addWidget(new QLabel(QStringLiteral("Schema"), &dialog));
    topRow->addWidget(schemaCombo, 1);
    topRow->addWidget(new QLabel(quesail::trText(QStringLiteral("表")), &dialog));
    topRow->addWidget(tableCombo, 1);
    topRow->addWidget(refreshBtn);
    root->addLayout(topRow);

    auto *tree = new QTreeWidget(&dialog);
    tree->setObjectName(QStringLiteral("pgRlsPolicyTree"));
    tree->setColumnCount(6);
    tree->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("策略名")),
        quesail::trText(QStringLiteral("命令")),
        quesail::trText(QStringLiteral("模式")),
        quesail::trText(QStringLiteral("角色")),
        QStringLiteral("USING"),
        QStringLiteral("WITH CHECK"),
    });
    tree->header()->setStretchLastSection(true);
    root->addWidget(tree, 1);

    auto *status = new QLabel(databaseName.isEmpty() ? QString{} : databaseName, &dialog);
    status->setObjectName(QStringLiteral("pgRlsStatus"));
    status->setProperty("i18nSkip", true);
    root->addWidget(status);

    auto loadPolicies = [&] {
        const QString s = schemaCombo->currentText().trimmed();
        const QString t = tableCombo->currentText().trimmed();
        if (s.isEmpty() || t.isEmpty() || !runSql)
            return;
        status->setText(quesail::trText(QStringLiteral("正在读取 RLS 策略")));
        runSql(buildPgListPoliciesSql(s, t), [guard = QPointer<QDialog>(&dialog), tree, status](const QueryResult &res) {
            if (!guard) return;
            tree->clear();
            if (!res.error.isEmpty()) {
                status->setText(res.error);
                return;
            }
            for (const auto &row : res.rows) {
                QStringList cells;
                for (int c = 0; c < 6; ++c)
                    cells << (c < int(row.size()) ? row.at(c).toString() : QString{});
                tree->addTopLevelItem(new QTreeWidgetItem(cells));
            }
            status->setText(quesail::trText(QStringLiteral("共 %1 条策略")).arg(int(res.rows.size())));
        });
    };

    auto confirmAndExec = [&](const QString &title, const QString &sql) {
        if (!runSql)
            return;
        if (quesail::ui::MessageDialog::question(
                &dialog, title, sql, QMessageBox::Ok | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Ok) {
            return;
        }
        runSql(sql, [guard = QPointer<QDialog>(&dialog), status, &loadPolicies](const QueryResult &res) {
            if (!guard) return;
            if (!res.error.isEmpty())
                status->setText(res.error);
            else
                loadPolicies();
        });
    };

    auto *btnRow = new QHBoxLayout;
    auto *enableBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("启用 RLS")), &dialog);
    auto *forceBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("强制 RLS")), &dialog);
    auto *disableBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭 RLS")), &dialog);
    auto *newBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("新建策略")), &dialog);
    auto *dropBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("删除策略")), &dialog);
    auto *closeBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), &dialog);
    btnRow->addWidget(enableBtn);
    btnRow->addWidget(forceBtn);
    btnRow->addWidget(disableBtn);
    btnRow->addSpacing(8);
    btnRow->addWidget(newBtn);
    btnRow->addWidget(dropBtn);
    btnRow->addStretch(1);
    btnRow->addWidget(closeBtn);
    root->addLayout(btnRow);

    QObject::connect(schemaCombo, &QComboBox::currentTextChanged, &dialog, [&](const QString &s) {
        if (!loadTables || s.trimmed().isEmpty())
            return;
        loadTables(s.trimmed(), [guard = QPointer<QDialog>(&dialog), tableCombo](const QStringList &tables) {
            if (!guard) return;
            tableCombo->clear();
            tableCombo->addItems(tables);
        });
    });
    QObject::connect(refreshBtn, &QToolButton::clicked, &dialog, loadPolicies);
    QObject::connect(enableBtn, &QPushButton::clicked, &dialog, [&] {
        const QString s = schemaCombo->currentText().trimmed(), t = tableCombo->currentText().trimmed();
        if (!s.isEmpty() && !t.isEmpty())
            confirmAndExec(quesail::trText(QStringLiteral("启用 RLS")), buildPgToggleRlsSql(s, t, true, false));
    });
    QObject::connect(forceBtn, &QPushButton::clicked, &dialog, [&] {
        const QString s = schemaCombo->currentText().trimmed(), t = tableCombo->currentText().trimmed();
        if (!s.isEmpty() && !t.isEmpty())
            confirmAndExec(quesail::trText(QStringLiteral("强制 RLS")), buildPgToggleRlsSql(s, t, true, true));
    });
    QObject::connect(disableBtn, &QPushButton::clicked, &dialog, [&] {
        const QString s = schemaCombo->currentText().trimmed(), t = tableCombo->currentText().trimmed();
        if (!s.isEmpty() && !t.isEmpty())
            confirmAndExec(quesail::trText(QStringLiteral("关闭 RLS")), buildPgToggleRlsSql(s, t, false, false));
    });
    QObject::connect(newBtn, &QPushButton::clicked, &dialog, [&] {
        const QString s = schemaCombo->currentText().trimmed(), t = tableCombo->currentText().trimmed();
        if (s.isEmpty() || t.isEmpty())
            return;
        quesail::ui::Dialog formDlg(&dialog);
        formDlg.setWindowTitle(quesail::trText(QStringLiteral("新建 RLS 策略")));
        auto *form = new QFormLayout(&formDlg);
        auto *nameEdit = new quesail::ui::TextInput(&formDlg);
        auto *cmdCombo = new quesail::ui::Select(&formDlg);
        cmdCombo->addItems(QStringList{QStringLiteral("ALL"), QStringLiteral("SELECT"),
                                       QStringLiteral("INSERT"), QStringLiteral("UPDATE"), QStringLiteral("DELETE")});
        auto *rolesEdit = new quesail::ui::TextInput(&formDlg);
        rolesEdit->setPlaceholderText(QStringLiteral("PUBLIC"));
        auto *usingEdit = new quesail::ui::TextInput(&formDlg);
        auto *checkEdit = new quesail::ui::TextInput(&formDlg);
        form->addRow(quesail::trText(QStringLiteral("策略名")), nameEdit);
        form->addRow(quesail::trText(QStringLiteral("命令")), cmdCombo);
        form->addRow(quesail::trText(QStringLiteral("角色")), rolesEdit);
        form->addRow(QStringLiteral("USING"), usingEdit);
        form->addRow(QStringLiteral("WITH CHECK"), checkEdit);
        auto *btns = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &formDlg);
        form->addRow(btns);
        QObject::connect(btns, &QDialogButtonBox::accepted, &formDlg, &QDialog::accept);
        QObject::connect(btns, &QDialogButtonBox::rejected, &formDlg, &QDialog::reject);
        if (formDlg.exec() != QDialog::Accepted || nameEdit->text().trimmed().isEmpty())
            return;
        PgRlsPolicyEntry entry;
        entry.policyName = nameEdit->text().trimmed();
        entry.command = cmdCombo->currentText();
        const QString r = rolesEdit->text().trimmed();
        if (!r.isEmpty())
            entry.roles = r.split(QLatin1Char(','), Qt::SkipEmptyParts);
        entry.usingExpr = usingEdit->text().trimmed();
        entry.withCheckExpr = checkEdit->text().trimmed();
        confirmAndExec(quesail::trText(QStringLiteral("新建 RLS 策略")), buildPgCreateRlsPolicySql(s, t, entry));
    });
    QObject::connect(dropBtn, &QPushButton::clicked, &dialog, [&] {
        const auto *item = tree->currentItem();
        const QString s = schemaCombo->currentText().trimmed(), t = tableCombo->currentText().trimmed();
        if (!item || s.isEmpty() || t.isEmpty())
            return;
        confirmAndExec(quesail::trText(QStringLiteral("删除策略")), buildPgDropRlsPolicySql(s, t, item->text(0), true));
    });
    QObject::connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    if (loadTables && !schemaCombo->currentText().trimmed().isEmpty()) {
        loadTables(schemaCombo->currentText().trimmed(), [guard = QPointer<QDialog>(&dialog), tableCombo](const QStringList &tables) {
            if (!guard) return;
            tableCombo->clear();
            tableCombo->addItems(tables);
        });
    }
    dialog.exec();
}

} // namespace quesail
