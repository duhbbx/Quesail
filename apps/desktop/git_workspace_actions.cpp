// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "git_workspace_actions.hpp"

#include "components.hpp"
#include "export_paths.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/git_diff_engine.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql/compiler/compiler.hpp"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

std::optional<GitCloneRequest> promptGitCloneDialog(QWidget *parent) {
    QDialog dlg(parent);
    dlg.setObjectName(QStringLiteral("gitCloneDialog"));
    dlg.setWindowTitle(quesail::trText(QStringLiteral("克隆 Git 仓库")));
    dlg.resize(520, 200);

    auto *root = new QVBoxLayout(&dlg);
    auto *form = new QFormLayout;
    auto *urlEdit = new quesail::ui::TextInput(&dlg);
    urlEdit->setPlaceholderText(QStringLiteral("https://example.com/team/sql-scripts.git"));
    auto *dirRow = new QWidget(&dlg);
    auto *dirLayout = new QHBoxLayout(dirRow);
    dirLayout->setContentsMargins(0, 0, 0, 0);
    auto *dirEdit = new quesail::ui::TextInput(dirRow);
    dirEdit->setPlaceholderText(quesail::trText(QStringLiteral("选择本地存放目录")));
    auto *browseBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("浏览")), dirRow);
    dirLayout->addWidget(dirEdit, 1);
    dirLayout->addWidget(browseBtn);
    form->addRow(quesail::trText(QStringLiteral("仓库地址")), urlEdit);
    form->addRow(quesail::trText(QStringLiteral("目标目录")), dirRow);
    root->addLayout(form);

    auto *note = new QLabel(quesail::trText(QStringLiteral("认证复用系统 Git 凭据助手或 SSH Agent，Quesail 不保存仓库密码。")), &dlg);
    note->setObjectName(QStringLiteral("muted"));
    note->setWordWrap(true);
    root->addWidget(note);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(quesail::trText(QStringLiteral("克隆")));
    buttons->button(QDialogButtonBox::Cancel)->setText(quesail::trText(QStringLiteral("取消")));
    root->addWidget(buttons);

    QObject::connect(browseBtn, &QPushButton::clicked, &dlg, [&dlg, dirEdit] {
        const QString chosen = QFileDialog::getExistingDirectory(
            &dlg, quesail::trText(QStringLiteral("选择克隆目标目录")),
            quesail::ui::defaultOpenDirectory(&dlg, dirEdit->text().trimmed()));
        if (!chosen.isEmpty())
            dirEdit->setText(chosen);
    });
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    if (dlg.exec() != QDialog::Accepted)
        return std::nullopt;
    const QString url = urlEdit->text().trimmed();
    const QString target = dirEdit->text().trimmed();
    if (url.isEmpty() || target.isEmpty())
        return std::nullopt;
    return GitCloneRequest{url, target};
}

std::optional<GitNewBranchRequest> promptGitNewBranchDialog(QWidget *parent, const QString &currentBranch) {
    QDialog dlg(parent);
    dlg.setObjectName(QStringLiteral("gitNewBranchDialog"));
    dlg.setWindowTitle(quesail::trText(QStringLiteral("新建 Git 分支")));
    dlg.resize(400, 180);

    auto *root = new QVBoxLayout(&dlg);
    auto *form = new QFormLayout;
    auto *nameEdit = new quesail::ui::TextInput(&dlg);
    nameEdit->setPlaceholderText(QStringLiteral("feature/sql-update"));
    auto *startEdit = new quesail::ui::TextInput(&dlg);
    startEdit->setText(currentBranch);
    auto *checkoutCheck = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("创建后立即切换到该分支")), &dlg);
    checkoutCheck->setChecked(true);
    form->addRow(quesail::trText(QStringLiteral("分支名称")), nameEdit);
    form->addRow(quesail::trText(QStringLiteral("基于分支/提交")), startEdit);
    root->addLayout(form);
    root->addWidget(checkoutCheck);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(quesail::trText(QStringLiteral("创建")));
    buttons->button(QDialogButtonBox::Cancel)->setText(quesail::trText(QStringLiteral("取消")));
    root->addWidget(buttons);

    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    if (dlg.exec() != QDialog::Accepted)
        return std::nullopt;
    const QString name = nameEdit->text().trimmed();
    if (name.isEmpty())
        return std::nullopt;
    return GitNewBranchRequest{name, startEdit->text().trimmed(), checkoutCheck->isChecked()};
}

std::optional<GitStashRequest> promptGitStashDialog(QWidget *parent) {
    QDialog dlg(parent);
    dlg.setObjectName(QStringLiteral("gitStashDialog"));
    dlg.setWindowTitle(quesail::trText(QStringLiteral("保存到暂存栈 (Stash)")));
    dlg.resize(420, 150);

    auto *root = new QVBoxLayout(&dlg);
    auto *form = new QFormLayout;
    auto *msgEdit = new quesail::ui::TextInput(&dlg);
    msgEdit->setPlaceholderText(quesail::trText(QStringLiteral("例如：临时保存报表 SQL 改动")));
    auto *untrackedCheck = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("包含未跟踪文件")), &dlg);
    untrackedCheck->setChecked(true);
    form->addRow(quesail::trText(QStringLiteral("备注说明")), msgEdit);
    root->addLayout(form);
    root->addWidget(untrackedCheck);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    buttons->button(QDialogButtonBox::Ok)->setText(quesail::trText(QStringLiteral("暂存")));
    buttons->button(QDialogButtonBox::Cancel)->setText(quesail::trText(QStringLiteral("取消")));
    root->addWidget(buttons);

    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);

    if (dlg.exec() != QDialog::Accepted)
        return std::nullopt;
    return GitStashRequest{msgEdit->text().trimmed(), untrackedCheck->isChecked()};
}

QStringList checkStagedSqlSyntaxIssues(const QString &repoRoot,
                                       const QStringList &stagedPaths,
                                       quesail::DatabaseKind fallbackDialect) {
    QStringList issues;
    const auto cfg = quesail::loadGitRepoScriptConfig(repoRoot);
    for (const QString &rel : stagedPaths) {
        const QString ext = QFileInfo(rel).suffix().toLower();
        if (ext != QLatin1String("sql") && ext != QLatin1String("ddl") && ext != QLatin1String("dml"))
            continue;
        QFile f(QDir(repoRoot).filePath(rel));
        if (!f.open(QIODevice::ReadOnly))
            continue;
        const QByteArray bytes = f.read(512 * 1024);
        if (bytes.isEmpty() || bytes.contains('\0'))
            continue;

        quesail::DatabaseKind kind = fallbackDialect;
        if (const auto rule = quesail::matchGitScriptRule(cfg, rel)) {
            const auto parsed = quesail::databaseKindFromKey(rule->dialectKey);
            if (parsed != quesail::DatabaseKind::Unknown)
                kind = parsed;
        }
        const auto dialectOpt = quesail::compilerDialectFor(kind);
        if (!dialectOpt)
            continue;
        quesail::sql::compiler::LanguageOptions opts;
        opts.extension = quesail::compilerExtensionFor(kind);
        const std::string src = bytes.toStdString();
        const auto compiled = quesail::sql::compiler::compile(*dialectOpt, src, opts);
        if (!compiled)
            continue;
        for (const auto &diag : compiled->diagnostics) {
            if (diag.severity == quesail::sql::compiler::DiagnosticSeverity::Error) {
                int line = 1;
                const std::size_t off = std::min<std::size_t>(diag.range.begin, src.size());
                for (std::size_t i = 0; i < off; ++i)
                    if (src[i] == '\n')
                        ++line;
                issues.append(quesail::trText(QStringLiteral("%1（第 %2 行）：%3"))
                                  .arg(rel)
                                  .arg(line)
                                  .arg(QString::fromStdString(diag.message)));
                if (int(issues.size()) >= 12)
                    return issues;
            }
        }
    }
    return issues;
}
