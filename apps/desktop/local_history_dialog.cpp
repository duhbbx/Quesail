// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "local_history_dialog.hpp"
#include "theme_style.hpp"
#include "quesail/i18n.hpp"

#include <QClipboard>
#include <QDateTime>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QTextBlock>
#include <QTextEdit>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace quesail::ui {

LocalHistoryDialog::LocalHistoryDialog(const QString &documentKey,
                                       const QString &documentTitle,
                                       const QString &currentContent,
                                       quesail::LocalHistoryStore *store,
                                       QWidget *parent)
    : Dialog(parent),
      documentKey_(documentKey),
      currentContent_(currentContent),
      store_(store ? store : &quesail::globalLocalHistoryStore()) {
    setObjectName(QStringLiteral("localHistoryDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("本地历史 · %1")).arg(
        documentTitle.trimmed().isEmpty() ? quesail::trText(QStringLiteral("当前查询")) : documentTitle.trimmed()));
    resize(880, 560);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 12, 12, 12);
    root->setSpacing(10);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);

    // Left panel: snapshot list
    auto *leftPane = new QWidget(splitter);
    auto *leftLay = new QVBoxLayout(leftPane);
    leftLay->setContentsMargins(0, 0, 0, 0);
    leftLay->setSpacing(6);

    filterInput_ = new TextInput(leftPane);
    filterInput_->setPlaceholderText(quesail::trText(QStringLiteral("筛选快照备注或内容")));
    filterInput_->setClearButtonEnabled(true);
    leftLay->addWidget(filterInput_);

    snapshotList_ = new QTreeWidget(leftPane);
    snapshotList_->setObjectName(QStringLiteral("localHistoryList"));
    snapshotList_->setRootIsDecorated(false);
    snapshotList_->setAlternatingRowColors(true);
    snapshotList_->setUniformRowHeights(true);
    snapshotList_->setHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("时间")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("备注 / 行数"))
    });
    snapshotList_->header()->setStretchLastSection(true);
    snapshotList_->header()->resizeSection(0, 128);
    snapshotList_->header()->resizeSection(1, 78);
    leftLay->addWidget(snapshotList_, 1);

    auto *leftBtns = new QHBoxLayout;
    checkpointBtn_ = new Button(quesail::trText(QStringLiteral("保存命名快照")),
                                QStringLiteral("localHistorySaveCheckpoint"),
                                QuickActionIcon::Save,
                                leftPane);
    deleteBtn_ = new Button(quesail::trText(QStringLiteral("删除快照")),
                            QStringLiteral("localHistoryDeleteSnapshot"),
                            QuickActionIcon::Remove,
                            leftPane);
    leftBtns->addWidget(checkpointBtn_);
    leftBtns->addWidget(deleteBtn_);
    leftBtns->addStretch(1);
    leftLay->addLayout(leftBtns);
    splitter->addWidget(leftPane);

    // Right panel: diff preview
    auto *rightPane = new QWidget(splitter);
    auto *rightLay = new QVBoxLayout(rightPane);
    rightLay->setContentsMargins(0, 0, 0, 0);
    rightLay->setSpacing(6);

    auto *diffHeader = new QHBoxLayout;
    auto *diffTitle = new QLabel(quesail::trText(QStringLiteral("与当前编辑器内容的差异")), rightPane);
    diffTitle->setObjectName(QStringLiteral("sectionTitle"));
    diffHeader->addWidget(diffTitle);
    addedBadge_ = new QLabel(rightPane);
    removedBadge_ = new QLabel(rightPane);
    truncatedLabel_ = new QLabel(rightPane);
    truncatedLabel_->setObjectName(QStringLiteral("muted"));
    truncatedLabel_->hide();
    diffHeader->addWidget(addedBadge_);
    diffHeader->addWidget(removedBadge_);
    diffHeader->addWidget(truncatedLabel_);
    diffHeader->addStretch(1);
    rightLay->addLayout(diffHeader);

    diffView_ = new QPlainTextEdit(rightPane);
    diffView_->setObjectName(QStringLiteral("localHistoryDiffView"));
    diffView_->setReadOnly(true);
    diffView_->setLineWrapMode(QPlainTextEdit::NoWrap);
    diffView_->setProperty("i18nSkip", true);
    rightLay->addWidget(diffView_, 1);

    splitter->addWidget(rightPane);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 5);
    root->addWidget(splitter, 1);

    auto *footer = new QHBoxLayout;
    copyBtn_ = new Button(quesail::trText(QStringLiteral("复制此版本")),
                          QStringLiteral("localHistoryCopy"),
                          QuickActionIcon::Copy,
                          this);
    footer->addWidget(copyBtn_);
    footer->addStretch(1);
    closeBtn_ = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    restoreBtn_ = new PushButton(quesail::trText(QStringLiteral("恢复此版本")), this);
    restoreBtn_->setObjectName(QStringLiteral("localHistoryRestore"));
    restoreBtn_->setProperty("primary", true);
    footer->addWidget(closeBtn_);
    footer->addWidget(restoreBtn_);
    root->addLayout(footer);

    connect(filterInput_, &QLineEdit::textChanged, this, [this] { reloadEntries(); });
    connect(snapshotList_, &QTreeWidget::currentItemChanged, this, [this] { updateDiffPreview(); });
    connect(checkpointBtn_, &QToolButton::clicked, this, [this] { saveNamedCheckpoint(); });
    connect(deleteBtn_, &QToolButton::clicked, this, [this] { deleteSelectedSnapshot(); });
    connect(copyBtn_, &QToolButton::clicked, this, [this] {
        auto *item = snapshotList_->currentItem();
        if (!item)
            return;
        const int idx = item->data(0, Qt::UserRole).toInt();
        if (idx >= 0 && idx < entries_.size()) {
            if (auto *cb = QGuiApplication::clipboard())
                cb->setText(entries_.at(idx).content);
        }
    });
    connect(restoreBtn_, &QPushButton::clicked, this, [this] {
        auto *item = snapshotList_->currentItem();
        if (!item)
            return;
        const int idx = item->data(0, Qt::UserRole).toInt();
        if (idx < 0 || idx >= entries_.size())
            return;
        store_->recordSnapshot(documentKey_, currentContent_, quesail::LocalHistoryTrigger::BeforeRestore);
        restoredContent_ = entries_.at(idx).content;
        accept();
    });
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::reject);

    bindThemeRefresh(this, [this] { applyThemeStyles(); updateDiffPreview(); });
    applyThemeStyles();
    reloadEntries();
}

void LocalHistoryDialog::applyThemeStyles() {
    const auto &c = quesail::activeThemeSpec().colors;
    addedBadge_->setStyleSheet(
        QStringLiteral("QLabel { background:%1; color:%2; border-radius:8px; padding:1px 7px; font-size:11px; font-weight:600; }")
            .arg(c.badgeDevBg, c.badgeDevFg));
    removedBadge_->setStyleSheet(
        QStringLiteral("QLabel { background:%1; color:%2; border-radius:8px; padding:1px 7px; font-size:11px; font-weight:600; }")
            .arg(c.badgeProdBg, c.badgeProdFg));
}

void LocalHistoryDialog::reloadEntries() {
    entries_ = store_->listSnapshots(documentKey_);
    const QString filter = filterInput_ ? filterInput_->text().trimmed() : QString{};
    snapshotList_->clear();

    for (int i = 0; i < entries_.size(); ++i) {
        const auto &e = entries_.at(i);
        const QString trig = quesail::localHistoryTriggerLabel(e.trigger);
        if (!filter.isEmpty() &&
            !e.label.contains(filter, Qt::CaseInsensitive) &&
            !trig.contains(filter, Qt::CaseInsensitive) &&
            !e.content.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        auto *item = new QTreeWidgetItem(snapshotList_);
        item->setData(0, Qt::UserRole, i);
        item->setText(0, QDateTime::fromMSecsSinceEpoch(e.timestampMs).toString(QStringLiteral("MM-dd HH:mm:ss")));
        item->setText(1, trig);
        const QString note = e.label.isEmpty()
            ? quesail::trText(QStringLiteral("%1 行")).arg(e.lineCount)
            : quesail::trText(QStringLiteral("%1 · %2 行")).arg(e.label).arg(e.lineCount);
        item->setText(2, note);
    }

    if (snapshotList_->topLevelItemCount() > 0)
        snapshotList_->setCurrentItem(snapshotList_->topLevelItem(0));
    updateDiffPreview();
}

void LocalHistoryDialog::updateDiffPreview() {
    auto *item = snapshotList_->currentItem();
    const bool hasSelection = item != nullptr;
    deleteBtn_->setEnabled(hasSelection);
    copyBtn_->setEnabled(hasSelection);
    restoreBtn_->setEnabled(hasSelection);
    if (!hasSelection) {
        diffView_->setPlainText(quesail::trText(QStringLiteral("暂无本地历史快照")));
        addedBadge_->hide();
        removedBadge_->hide();
        truncatedLabel_->hide();
        return;
    }

    const int idx = item->data(0, Qt::UserRole).toInt();
    if (idx < 0 || idx >= entries_.size())
        return;
    const auto diff = quesail::computeLocalHistoryDiff(entries_.at(idx).content, currentContent_);
    addedBadge_->setText(quesail::trText(QStringLiteral("+%1 新增")).arg(diff.addedCount));
    removedBadge_->setText(quesail::trText(QStringLiteral("-%1 删除")).arg(diff.removedCount));
    addedBadge_->show();
    removedBadge_->show();
    truncatedLabel_->setVisible(diff.truncated);
    if (diff.truncated)
        truncatedLabel_->setText(quesail::trText(QStringLiteral("差异已截断")));

    QStringList lines;
    lines.reserve(diff.lines.size());
    for (int i = 0; i < diff.lines.size(); ++i) {
        const auto &dl = diff.lines.at(i);
        const QChar prefix = dl.kind == quesail::LocalHistoryDiffKind::Added ? QLatin1Char('+')
                           : dl.kind == quesail::LocalHistoryDiffKind::Removed ? QLatin1Char('-')
                                                                               : QLatin1Char(' ');
        lines.append(QString(prefix) + QLatin1Char(' ') + dl.text);
    }
    diffView_->setPlainText(lines.join(QLatin1Char('\n')));

    // Color-code added/removed lines using active theme tokens (zero hardcoded colors).
    const auto &c = quesail::activeThemeSpec().colors;
    QColor addBg(c.badgeDevBg);
    QColor delBg(c.badgeProdBg);
    QList<QTextEdit::ExtraSelection> extras;
    QTextBlock block = diffView_->document()->begin();
    int lineIdx = 0;
    while (block.isValid() && lineIdx < diff.lines.size()) {
        const auto kind = diff.lines.at(lineIdx).kind;
        if (kind == quesail::LocalHistoryDiffKind::Added || kind == quesail::LocalHistoryDiffKind::Removed) {
            QTextEdit::ExtraSelection sel;
            sel.format.setBackground(kind == quesail::LocalHistoryDiffKind::Added ? addBg : delBg);
            sel.format.setProperty(QTextFormat::FullWidthSelection, true);
            sel.cursor = QTextCursor(block);
            extras.append(sel);
        }
        block = block.next();
        ++lineIdx;
    }
    diffView_->setExtraSelections(extras);
}

void LocalHistoryDialog::saveNamedCheckpoint() {
    bool ok = false;
    const QString name = QInputDialog::getText(
        this,
        quesail::trText(QStringLiteral("保存命名快照")),
        quesail::trText(QStringLiteral("请输入快照备注：")),
        QLineEdit::Normal,
        {},
        &ok).trimmed();
    if (!ok || name.isEmpty())
        return;
    store_->recordSnapshot(documentKey_, currentContent_, quesail::LocalHistoryTrigger::NamedCheckpoint, name);
    reloadEntries();
}

void LocalHistoryDialog::deleteSelectedSnapshot() {
    auto *item = snapshotList_->currentItem();
    if (!item)
        return;
    const int idx = item->data(0, Qt::UserRole).toInt();
    if (idx < 0 || idx >= entries_.size())
        return;
    store_->deleteSnapshot(documentKey_, entries_.at(idx).id);
    reloadEntries();
}

} // namespace quesail::ui
