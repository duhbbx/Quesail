// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_script_includes.hpp"

#include "components.hpp"
#include "editor.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "quick_action_icons.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QVBoxLayout>

namespace quesail::ui {

QString formatScriptIncludeReference(const QString &targetAbsPath,
                                     const QString &repoRoot,
                                     const QString &currentScriptPath) {
    QString rel;
    if (!currentScriptPath.isEmpty()) {
        const QDir curDir = QFileInfo(currentScriptPath).dir();
        const QString candidate = QDir::fromNativeSeparators(curDir.relativeFilePath(targetAbsPath));
        if (!candidate.isEmpty() && !candidate.startsWith(QStringLiteral("../..")))
            rel = candidate;
    }
    if (rel.isEmpty() && !repoRoot.isEmpty()) {
        const QString candidate = QDir::fromNativeSeparators(QDir(repoRoot).relativeFilePath(targetAbsPath));
        if (!candidate.isEmpty() && !candidate.startsWith(QStringLiteral("../")))
            rel = candidate;
    }
    if (rel.isEmpty())
        rel = QDir::fromNativeSeparators(targetAbsPath);
    if (rel.contains(QLatin1Char(' ')) || rel.contains(QLatin1Char('\t')))
        return QStringLiteral("@include \"%1\"").arg(rel);
    return QStringLiteral("@include %1").arg(rel);
}

void appendScriptIncludeContextMenuActions(SqlEditor *editor, QMenu &menu, int position) {
    if (!editor)
        return;
    const QString text = editor->toPlainText();
    const auto match = quesail::parseScriptIncludeAtPosition(text, position);
    const bool hasAnyInclude = quesail::mayHaveEditorScriptIncludes(text);
    const bool hasAnyTemplate = text.contains(QStringLiteral("{{snippet:")) ||
                                text.contains(QStringLiteral("{{query:"));
    if (!match && !hasAnyInclude && !hasAnyTemplate)
        return;

    menu.addSeparator();
    if (match) {
        auto *openAct = addIconAction(
            menu, QuickActionIcon::Open,
            quesail::trText(QStringLiteral("打开引用脚本")), editor,
            [editor, target = match->target, preferCurrent = match->preferCurrentDir] {
                emit editor->scriptIncludeOpenRequested(target, preferCurrent);
            });
        openAct->setObjectName(QStringLiteral("editorOpenIncludedScript"));
    }
    if (hasAnyInclude || hasAnyTemplate) {
        auto *previewAct = addIconAction(
            menu, QuickActionIcon::Query,
            quesail::trText(QStringLiteral("预览展开后的 SQL")), editor,
            [editor] { emit editor->previewExpandedScriptRequested(); });
        previewAct->setObjectName(QStringLiteral("editorPreviewExpandedSql"));
    }
}

void showExpandedScriptPreviewDialog(QWidget *parent,
                                     const QString &sql,
                                     const quesail::EditorScriptIncludeOptions &options,
                                     quesail::sql::compiler::Dialect highlightDialect,
                                     const std::function<QString(const QString &)> &snippetExpander,
                                     const std::function<void(const QString &)> &openFileCallback,
                                     const std::function<void(const QString &)> &openInNewTabCallback) {
    quesail::EditorScriptExpansionResult expanded;
    try {
        auto opts = options;
        opts.emitSourceComments = true;
        expanded = quesail::expandEditorScriptIncludes(sql, opts);
        if (snippetExpander && (expanded.sql.contains(QStringLiteral("{{snippet:")) ||
                                expanded.sql.contains(QStringLiteral("{{query:")))) {
            expanded.sql = snippetExpander(expanded.sql);
        }
    } catch (const std::exception &err) {
        MessageDialog::warning(parent,
                               quesail::trText(QStringLiteral("无法展开 SQL 引用")),
                               QString::fromUtf8(err.what()));
        return;
    }

    QDialog dialog(parent);
    dialog.setObjectName(QStringLiteral("expandedScriptPreviewDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("预览展开后的 SQL")));
    dialog.resize(820, 580);

    auto *root = new QVBoxLayout(&dialog);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(10);

    const qint64 bytes = expanded.sql.toUtf8().size();
    const QString sizeLabel = bytes >= 1024
        ? QStringLiteral("%1 KB").arg(QString::number(bytes / 1024.0, 'f', 1))
        : QStringLiteral("%1 B").arg(bytes);
    auto *summary = new QLabel(
        quesail::trText(QStringLiteral("已展开 %1 个引用脚本 · 总体积 %2"))
            .arg(expanded.includedFiles.size())
            .arg(sizeLabel),
        &dialog);
    summary->setObjectName(QStringLiteral("muted"));
    root->addWidget(summary);

    if (!expanded.includedFiles.isEmpty()) {
        auto *list = new QListWidget(&dialog);
        list->setObjectName(QStringLiteral("expandedScriptFilesList"));
        list->setMaximumHeight(qMin(110, 28 * int(expanded.includedFiles.size()) + 10));
        for (const QString &file : expanded.includedFiles) {
            auto *item = new QListWidgetItem(QDir::fromNativeSeparators(file), list);
            item->setData(Qt::UserRole, file);
            item->setToolTip(quesail::trText(QStringLiteral("双击打开脚本文件")));
        }
        QObject::connect(list, &QListWidget::itemDoubleClicked, &dialog,
                         [openFileCallback](QListWidgetItem *item) {
                             if (openFileCallback && item)
                                 openFileCallback(item->data(Qt::UserRole).toString());
                         });
        root->addWidget(list);
    }

    auto *editor = new SqlEditor(&dialog);
    editor->setObjectName(QStringLiteral("expandedScriptPreviewEditor"));
    editor->setReadOnly(true);
    editor->setHighlightDialect(highlightDialect);
    editor->setPlainText(expanded.sql);
    root->addWidget(editor, 1);

    auto *footer = new QHBoxLayout;
    footer->setSpacing(8);
    footer->addStretch(1);

    auto *copyBtn = new QPushButton(quesail::trText(QStringLiteral("复制展开 SQL")), &dialog);
    auto *openTabBtn = new QPushButton(quesail::trText(QStringLiteral("在新标签页打开")), &dialog);
    auto *closeBtn = new QPushButton(quesail::trText(QStringLiteral("关闭")), &dialog);
    closeBtn->setProperty("primary", true);

    QObject::connect(copyBtn, &QPushButton::clicked, &dialog, [expandedSql = expanded.sql] {
        if (auto *cb = QApplication::clipboard())
            cb->setText(expandedSql);
    });
    QObject::connect(openTabBtn, &QPushButton::clicked, &dialog,
                     [&dialog, openInNewTabCallback, expandedSql = expanded.sql] {
                         if (openInNewTabCallback)
                             openInNewTabCallback(expandedSql);
                         dialog.accept();
                     });
    QObject::connect(closeBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    footer->addWidget(copyBtn);
    footer->addWidget(openTabBtn);
    footer->addWidget(closeBtn);
    root->addLayout(footer);

    quesail::ui::applyTheme(&dialog);
    dialog.exec();
}

} // namespace quesail::ui
