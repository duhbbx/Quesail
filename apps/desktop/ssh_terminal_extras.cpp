// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "ssh_terminal_extras.hpp"

#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMap>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QSignalBlocker>
#include <QTreeWidget>
#include <QUuid>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

QFont extrasFixedFont() {
    QFontDatabase db;
    return db.systemFont(QFontDatabase::FixedFont);
}

QString formatGiB(double mb) {
    if (mb >= 1024.0)
        return QStringLiteral("%1 GiB").arg(mb / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1 MiB").arg(mb, 0, 'f', 0);
}

bool editSnippetDialog(QWidget *parent, SshSnippetEntry &entry, bool isNew) {
    Dialog dialog(parent);
    dialog.setObjectName(QStringLiteral("sshSnippetEditorDialog"));
    dialog.setWindowTitle(isNew ? trText(QStringLiteral("新增命令片段"))
                                : trText(QStringLiteral("编辑命令片段")));
    dialog.resize(480, 290);

    auto *root = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    auto *titleInput = new TextInput(&dialog);
    titleInput->setText(entry.title);
    titleInput->setPlaceholderText(trText(QStringLiteral("例如：查看监听端口")));

    auto *groupInput = new TextInput(&dialog);
    groupInput->setText(entry.group);
    groupInput->setPlaceholderText(trText(QStringLiteral("默认分组")));

    auto *cmdInput = new MultiLineInput(&dialog);
    cmdInput->setFont(extrasFixedFont());
    cmdInput->setPlainText(entry.command);
    cmdInput->setMaximumHeight(90);

    auto *descInput = new TextInput(&dialog);
    descInput->setText(entry.description);
    descInput->setPlaceholderText(trText(QStringLiteral("可选说明（切勿包含密码或令牌）")));

    form->addRow(trText(QStringLiteral("标题")), titleInput);
    form->addRow(trText(QStringLiteral("分组")), groupInput);
    form->addRow(trText(QStringLiteral("命令")), cmdInput);
    form->addRow(trText(QStringLiteral("说明")), descInput);
    root->addLayout(form, 1);

    auto *footer = new QHBoxLayout;
    footer->addStretch();
    auto *saveBtn = new Button(trText(QStringLiteral("保存")),
                               QStringLiteral("sshSnippetSave"),
                               QuickActionIcon::Save, &dialog);
    auto *cancelBtn = new Button(trText(QStringLiteral("取消")),
                                 QStringLiteral("sshSnippetCancel"),
                                 QuickActionIcon::Close, &dialog);
    footer->addWidget(saveBtn);
    footer->addWidget(cancelBtn);
    root->addLayout(footer);

    QObject::connect(saveBtn, &QToolButton::clicked, &dialog, [&] {
        if (titleInput->text().trimmed().isEmpty() || cmdInput->toPlainText().trimmed().isEmpty())
            return;
        dialog.accept();
    });
    QObject::connect(cancelBtn, &QToolButton::clicked, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted)
        return false;
    entry.title = titleInput->text().trimmed();
    entry.group = groupInput->text().trimmed().isEmpty()
        ? trText(QStringLiteral("默认分组"))
        : groupInput->text().trimmed();
    entry.command = cmdInput->toPlainText().trimmed();
    entry.description = descInput->text().trimmed();
    if (entry.id.trimmed().isEmpty())
        entry.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    return true;
}

} // namespace

QVector<SftpSyncFileEntry> scanLocalDirectoryForSync(const QString &localDir, int maxEntries) {
    QVector<SftpSyncFileEntry> result;
    const QDir root(localDir);
    if (!root.exists())
        return result;
    QDirIterator it(localDir, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext() && int(result.size()) < maxEntries) {
        const QString fullPath = it.next();
        const QFileInfo info(fullPath);
        if (info.isSymLink())
            continue;
        SftpSyncFileEntry entry;
        entry.relativePath = root.relativeFilePath(fullPath);
        entry.directory = info.isDir();
        entry.size = entry.directory ? 0 : info.size();
        entry.modifiedEpochSec = info.lastModified().toSecsSinceEpoch();
        result.append(entry);
    }
    return result;
}

void executeSftpSyncPlan(SshSession &session,
                         const QString &localRoot,
                         const QString &remoteRoot,
                         const QVector<SftpSyncItem> &items,
                         const Cancellation &cancel,
                         const SftpProgress &progress) {
    const QString cleanRemoteRoot = remoteRoot.endsWith(QLatin1Char('/'))
        ? remoteRoot.left(int(remoteRoot.size()) - 1)
        : remoteRoot;
    const QDir localDir(localRoot);
    const QString canonicalLocalRoot = localDir.canonicalPath();
    for (const auto &item : items) {
        if (cancel && cancel->load())
            return;
        if (item.action == SftpSyncAction::Skip || item.relativePath.isEmpty())
            continue;
        const QString rel = item.relativePath;
        if (rel.startsWith(QLatin1Char('/')) || rel.split(QLatin1Char('/')).contains(QStringLiteral("..")))
            continue;
        const QString localPath = localDir.filePath(rel);
        const QString remotePath = (cleanRemoteRoot.isEmpty() ? QStringLiteral("/") : cleanRemoteRoot + QLatin1Char('/')) + rel;
        switch (item.action) {
        case SftpSyncAction::Upload:
            if (item.directory) {
                try { session.mkdir(remotePath); } catch (const std::exception &) {}
            } else {
                session.upload(localPath, remotePath, cancel, progress);
            }
            break;
        case SftpSyncAction::Download:
            if (item.directory) {
                QDir().mkpath(localPath);
            } else {
                QDir().mkpath(QFileInfo(localPath).absolutePath());
                session.download(remotePath, localPath, cancel, progress, true);
            }
            break;
        case SftpSyncAction::DeleteRemote:
            session.remove(remotePath, item.directory);
            break;
        case SftpSyncAction::DeleteLocal: {
            const QFileInfo fi(localPath);
            const QString canonParent = QFileInfo(fi.absolutePath()).canonicalFilePath();
            if (!canonicalLocalRoot.isEmpty() &&
                canonParent != canonicalLocalRoot &&
                !canonParent.startsWith(canonicalLocalRoot + QLatin1Char('/')))
                break;
            if (item.directory)
                QDir(localPath).removeRecursively();
            else
                QFile::remove(localPath);
            break;
        }
        case SftpSyncAction::Skip:
            break;
        }
    }
}

QString sshOsc7ShellIntegrationScript() {
    return QString::fromLatin1(R"OSC7(quesail_cwd() {
    python3 -c 'import os, urllib.parse; print("\\033]7;file://" + urllib.parse.quote(os.getcwd()) + "\\007", end="")'
}
if [ -n "${ZSH_VERSION-}" ]; then
    autoload -Uz add-zsh-hook
    add-zsh-hook chpwd quesail_cwd
elif [ -n "${BASH_VERSION-}" ]; then
    PROMPT_COMMAND+=(quesail_cwd)
fi
quesail_cwd)OSC7");
}

QString formatTelemetryRate(double bytesPerSec) {
    if (bytesPerSec <= 0.0)
        return QStringLiteral("0 B/s");
    if (bytesPerSec >= 1024.0 * 1024.0)
        return QStringLiteral("%1 MiB/s").arg(bytesPerSec / (1024.0 * 1024.0), 0, 'f', 1);
    if (bytesPerSec >= 1024.0)
        return QStringLiteral("%1 KiB/s").arg(bytesPerSec / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1 B/s").arg(bytesPerSec, 0, 'f', 0);
}

bool confirmSshGuardedCommandDialog(QWidget *parent,
                                    const SshGuardEvaluation &eval,
                                    const QString &command,
                                    bool isProd,
                                    QString *noticeOut) {
    const bool isBlock = eval.action == SshGuardAction::Block;
    QStringList details;
    for (const auto &m : eval.matches) {
        details.append(trText(QStringLiteral("• [%1/%2] %3（第 %4 行）：%5"))
                           .arg(SshCommandGuard::severityLabel(m.severity),
                                SshCommandGuard::actionLabel(m.action),
                                m.ruleName)
                           .arg(m.lineNumber)
                           .arg(m.description));
    }

    if (isBlock) {
        if (noticeOut)
            *noticeOut = trText(QStringLiteral("已拦截高危命令：%1")).arg(eval.summary);
        QMessageBox box(QMessageBox::Critical,
                        trText(QStringLiteral("已阻断高危 SSH 命令")),
                        trText(QStringLiteral("当前环境策略禁止直接执行以下高危指令：\n\n%1\n\n命令片段：\n%2"))
                            .arg(details.join(QLatin1Char('\n')), command.left(600)),
                        QMessageBox::Ok,
                        parent);
        box.setTextFormat(Qt::PlainText);
        box.exec();
        return false;
    }

    Dialog dialog(parent);
    dialog.setObjectName(QStringLiteral("sshCommandGuardDialog"));
    dialog.setWindowTitle(trText(QStringLiteral("高危 SSH 命令二次确认")));
    dialog.resize(560, isProd ? 380 : 320);
    auto *layout = new QVBoxLayout(&dialog);

    auto *heading = new QLabel(eval.summary, &dialog);
    heading->setObjectName(QStringLiteral("sshGuardTitle"));
    heading->setTextFormat(Qt::PlainText);
    QFont hf = heading->font();
    hf.setBold(true);
    heading->setFont(hf);
    layout->addWidget(heading);

    auto *rulesLabel = new QLabel(details.join(QLatin1Char('\n')), &dialog);
    rulesLabel->setObjectName(QStringLiteral("sshGuardRules"));
    rulesLabel->setTextFormat(Qt::PlainText);
    rulesLabel->setWordWrap(true);
    layout->addWidget(rulesLabel);

    auto *preview = new MultiLineInput(&dialog);
    preview->setObjectName(QStringLiteral("sshGuardCommandPreview"));
    preview->setReadOnly(true);
    preview->setPlainText(command.left(2048));
    layout->addWidget(preview, 1);

    TextInput *reasonInput = nullptr;
    if (isProd) {
        auto *reasonLabel = new QLabel(trText(QStringLiteral("生产环境放行说明（必填）")), &dialog);
        reasonLabel->setObjectName(QStringLiteral("sshGuardReasonLabel"));
        reasonInput = new TextInput(&dialog);
        reasonInput->setObjectName(QStringLiteral("sshGuardReasonInput"));
        reasonInput->setPlaceholderText(trText(QStringLiteral("请填写执行此高危命令的变更原因")));
        layout->addWidget(reasonLabel);
        layout->addWidget(reasonInput);
    }

    auto *buttons = new QHBoxLayout;
    buttons->addStretch();
    auto *cancelBtn = new Button(trText(QStringLiteral("取消")), QStringLiteral("sshGuardCancel"),
                                 QuickActionIcon::Close, &dialog);
    auto *allowBtn = new Button(trText(QStringLiteral("确认放行")), QStringLiteral("sshGuardConfirm"),
                                QuickActionIcon::Terminal, &dialog);
    buttons->addWidget(cancelBtn);
    buttons->addWidget(allowBtn);
    layout->addLayout(buttons);

    if (reasonInput) {
        allowBtn->setEnabled(false);
        QObject::connect(reasonInput, &QLineEdit::textChanged, &dialog, [allowBtn](const QString &t) {
            allowBtn->setEnabled(!t.trimmed().isEmpty());
        });
    }
    QObject::connect(cancelBtn, &QToolButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(allowBtn, &QToolButton::clicked, &dialog, &QDialog::accept);

    const bool confirmed = dialog.exec() == QDialog::Accepted;
    if (confirmed && noticeOut) {
        const QString reason = reasonInput ? reasonInput->text().trimmed() : QString();
        *noticeOut = reason.isEmpty()
            ? trText(QStringLiteral("已确认放行高危命令：%1")).arg(eval.summary)
            : trText(QStringLiteral("已确认放行高危命令（原因：%1）：%2")).arg(reason, eval.summary);
    }
    return confirmed;
}

// --- SshBroadcastBar ---

SshBroadcastBar::SshBroadcastBar(QWidget *parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("sshBroadcastBar"));
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(6, 4, 6, 4);
    root->setSpacing(4);

    auto *top = new QHBoxLayout;
    top->setSpacing(6);

    syncToggle_ = new CheckBox(trText(QStringLiteral("同步输入")), this);
    syncToggle_->setObjectName(QStringLiteral("sshBroadcastSyncToggle"));
    top->addWidget(syncToggle_);

    allToggle_ = new CheckBox(trText(QStringLiteral("全部会话")), this);
    allToggle_->setObjectName(QStringLiteral("sshBroadcastAllToggle"));
    allToggle_->setChecked(true);
    top->addWidget(allToggle_);

    targetsHost_ = new QWidget(this);
    targetsLayout_ = new QHBoxLayout(targetsHost_);
    targetsLayout_->setContentsMargins(0, 0, 0, 0);
    targetsLayout_->setSpacing(6);
    top->addWidget(targetsHost_, 1);

    safetyHint_ = new QLabel(this);
    safetyHint_->setObjectName(QStringLiteral("sshBroadcastSafetyHint"));
    safetyHint_->setTextFormat(Qt::PlainText);
    safetyHint_->setText(trText(QStringLiteral("注意：包含生产环境会话，广播前请仔细核对")));
    safetyHint_->hide();
    top->addWidget(safetyHint_);
    root->addLayout(top);

    auto *cmdRow = new QHBoxLayout;
    cmdRow->setSpacing(6);
    commandInput_ = new TextInput(this);
    commandInput_->setObjectName(QStringLiteral("sshBroadcastCommandInput"));
    commandInput_->setPlaceholderText(trText(QStringLiteral("输入要广播到选中会话的命令")));
    commandInput_->setFont(extrasFixedFont());
    cmdRow->addWidget(commandInput_, 1);

    sendBtn_ = new Button(trText(QStringLiteral("广播发送")),
                          QStringLiteral("sshBroadcastSend"),
                          QuickActionIcon::Terminal, this);
    cmdRow->addWidget(sendBtn_);
    root->addLayout(cmdRow);

    connect(syncToggle_, &QCheckBox::toggled, this, [this](bool enabled) {
        emit syncInputToggled(enabled);
    });
    connect(allToggle_, &QCheckBox::toggled, this, [this](bool checked) {
        for (auto *box : targetBoxes_) {
            const QSignalBlocker block(box);
            box->setChecked(checked);
        }
    });
    connect(sendBtn_, &QToolButton::clicked, this, [this] {
        triggerBroadcast(commandInput_->text());
    });
    connect(commandInput_, &QLineEdit::returnPressed, this, [this] {
        triggerBroadcast(commandInput_->text());
    });

    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
}

void SshBroadcastBar::setSessions(const QVector<QPair<QString, QString>> &sessions) {
    sessions_ = sessions;
    rebuildTargetCheckboxes();
}

void SshBroadcastBar::setHasProductionTarget(bool hasProd) {
    hasProd_ = hasProd;
    safetyHint_->setVisible(hasProd_);
}

bool SshBroadcastBar::isSyncInputEnabled() const {
    return syncToggle_->isChecked();
}

void SshBroadcastBar::setSyncInputEnabled(bool enabled) {
    syncToggle_->setChecked(enabled);
}

QStringList SshBroadcastBar::selectedTargetIds() const {
    QStringList ids;
    for (int i = 0; i < int(targetBoxes_.size()); ++i) {
        if (targetBoxes_.at(i)->isChecked())
            ids.append(targetBoxes_.at(i)->property("sessionId").toString());
    }
    return ids;
}

void SshBroadcastBar::triggerBroadcast(const QString &command) {
    const QString trimmed = command.trimmed();
    if (trimmed.isEmpty())
        return;
    const QStringList targets = selectedTargetIds();
    if (targets.isEmpty())
        return;
    emit broadcastCommandRequested(trimmed, targets);
}

void SshBroadcastBar::rebuildTargetCheckboxes() {
    for (auto *box : targetBoxes_) {
        targetsLayout_->removeWidget(box);
        box->deleteLater();
    }
    targetBoxes_.clear();

    const bool checkAll = allToggle_->isChecked();
    for (const auto &session : sessions_) {
        auto *box = new CheckBox(session.second, targetsHost_);
        box->setProperty("sessionId", session.first);
        box->setChecked(checkAll);
        targetsLayout_->addWidget(box);
        targetBoxes_.append(box);
        connect(box, &QCheckBox::toggled, this, [this] { updateAllToggleState(); });
    }
    targetsLayout_->addStretch();
}

void SshBroadcastBar::updateAllToggleState() {
    if (targetBoxes_.isEmpty())
        return;
    bool allChecked = true;
    for (const auto *box : targetBoxes_) {
        if (!box->isChecked()) {
            allChecked = false;
            break;
        }
    }
    const QSignalBlocker block(allToggle_);
    allToggle_->setChecked(allChecked);
}

void SshBroadcastBar::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral(
        "QWidget#sshBroadcastBar{background:%1;border-bottom:1px solid %2;}")
        .arg(c.bgSubtle, c.borderSubtle));
    safetyHint_->setStyleSheet(QStringLiteral("color:%1;font-weight:bold;").arg(c.badgeProdFg));
}

// --- SshSnippetsDrawer ---

SshSnippetsDrawer::SshSnippetsDrawer(QWidget *parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("sshSnippetsDrawer"));
    setMinimumWidth(220);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(4, 4, 4, 4);
    root->setSpacing(4);

    auto *header = new QLabel(trText(QStringLiteral("命令片段")), this);
    header->setObjectName(QStringLiteral("sshSnippetsTitle"));
    root->addWidget(header);

    searchInput_ = new TextInput(this);
    searchInput_->setObjectName(QStringLiteral("sshSnippetsSearch"));
    searchInput_->setPlaceholderText(trText(QStringLiteral("搜索标题、分组或命令")));
    root->addWidget(searchInput_);

    tree_ = new QTreeWidget(this);
    tree_->setObjectName(QStringLiteral("sshSnippetsTree"));
    tree_->setHeaderLabels(QStringList{trText(QStringLiteral("标题")), trText(QStringLiteral("命令"))});
    tree_->setRootIsDecorated(true);
    tree_->setUniformRowHeights(true);
    tree_->setAlternatingRowColors(true);
    tree_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    tree_->header()->setStretchLastSection(true);
    root->addWidget(tree_, 1);

    auto *actions = new QHBoxLayout;
    actions->setSpacing(4);
    auto *addBtn = new Button(trText(QStringLiteral("新增")),
                              QStringLiteral("sshSnippetsAdd"),
                              QuickActionIcon::Add, this);
    editBtn_ = new Button(trText(QStringLiteral("编辑")),
                          QStringLiteral("sshSnippetsEdit"),
                          QuickActionIcon::Edit, this);
    deleteBtn_ = new Button(trText(QStringLiteral("删除")),
                            QStringLiteral("sshSnippetsDelete"),
                            QuickActionIcon::Remove, this);
    sendBtn_ = new Button(trText(QStringLiteral("发送")),
                          QStringLiteral("sshSnippetsSend"),
                          QuickActionIcon::Terminal, this);
    actions->addWidget(addBtn);
    actions->addWidget(editBtn_);
    actions->addWidget(deleteBtn_);
    actions->addStretch();
    actions->addWidget(sendBtn_);
    root->addLayout(actions);

    connect(searchInput_, &QLineEdit::textChanged, this, [this] { rebuildTree(); });
    connect(addBtn, &QToolButton::clicked, this, [this] { editSelected(true); });
    connect(editBtn_, &QToolButton::clicked, this, [this] { editSelected(false); });
    connect(deleteBtn_, &QToolButton::clicked, this, [this] {
        bool ok = false;
        const auto entry = currentEntry(&ok);
        if (ok)
            deleteSnippetById(entry.id);
    });
    connect(sendBtn_, &QToolButton::clicked, this, [this] {
        bool ok = false;
        const auto entry = currentEntry(&ok);
        if (ok && !entry.command.isEmpty())
            emit commandRequested(entry.command);
    });
    connect(tree_, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem *item) {
        if (!item || !item->data(0, Qt::UserRole + 1).toBool())
            return;
        const QString cmd = item->data(0, Qt::UserRole + 2).toString();
        if (!cmd.isEmpty())
            emit commandRequested(cmd);
    });
    connect(tree_, &QTreeWidget::currentItemChanged, this, [this] {
        bool ok = false;
        currentEntry(&ok);
        sendBtn_->setEnabled(ok);
        editBtn_->setEnabled(ok);
        deleteBtn_->setEnabled(ok);
    });

    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
    rebuildTree();
}

void SshSnippetsDrawer::setStorePath(const QString &storePath) {
    storePath_ = storePath;
    reload();
}

void SshSnippetsDrawer::reload() {
    if (storePath_.isEmpty())
        entries_.clear();
    else
        entries_ = SshSnippetStore(storePath_).load();
    rebuildTree();
}

void SshSnippetsDrawer::setSnippets(const QVector<SshSnippetEntry> &entries) {
    entries_ = entries;
    rebuildTree();
}

void SshSnippetsDrawer::setFilterText(const QString &text) {
    searchInput_->setText(text);
}

void SshSnippetsDrawer::upsertSnippet(const SshSnippetEntry &entry) {
    if (!storePath_.isEmpty()) {
        entries_ = SshSnippetStore(storePath_).upsert(entry);
    } else {
        SshSnippetEntry copy = entry;
        if (copy.id.trimmed().isEmpty())
            copy.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        bool updated = false;
        for (int i = 0; i < int(entries_.size()); ++i) {
            if (entries_.at(i).id == copy.id) {
                entries_[i] = copy;
                updated = true;
                break;
            }
        }
        if (!updated)
            entries_.append(copy);
    }
    rebuildTree();
}

void SshSnippetsDrawer::deleteSnippetById(const QString &id) {
    if (id.isEmpty())
        return;
    if (!storePath_.isEmpty()) {
        entries_ = SshSnippetStore(storePath_).remove(id);
    } else {
        for (int i = int(entries_.size()) - 1; i >= 0; --i) {
            if (entries_.at(i).id == id)
                entries_.removeAt(i);
        }
    }
    rebuildTree();
}

int SshSnippetsDrawer::visibleSnippetCount() const {
    int count = 0;
    for (int i = 0; i < tree_->topLevelItemCount(); ++i)
        count += tree_->topLevelItem(i)->childCount();
    return count;
}

void SshSnippetsDrawer::rebuildTree() {
    tree_->clear();
    const QString query = searchInput_->text().trimmed();
    const QString defaultGroup = trText(QStringLiteral("默认分组"));
    QMap<QString, QTreeWidgetItem *> groups;

    for (const auto &entry : entries_) {
        const QString groupName = entry.group.trimmed().isEmpty() ? defaultGroup : entry.group.trimmed();
        if (!query.isEmpty()) {
            const bool matched = entry.title.contains(query, Qt::CaseInsensitive) ||
                                 groupName.contains(query, Qt::CaseInsensitive) ||
                                 entry.command.contains(query, Qt::CaseInsensitive) ||
                                 entry.description.contains(query, Qt::CaseInsensitive);
            if (!matched)
                continue;
        }
        QTreeWidgetItem *groupItem = groups.value(groupName, nullptr);
        if (!groupItem) {
            groupItem = new QTreeWidgetItem(tree_, QStringList{groupName, QString()});
            groupItem->setData(0, Qt::UserRole + 1, false);
            groupItem->setExpanded(true);
            groups.insert(groupName, groupItem);
        }
        auto *item = new QTreeWidgetItem(groupItem, QStringList{entry.title, entry.command});
        item->setData(0, Qt::UserRole, entry.id);
        item->setData(0, Qt::UserRole + 1, true);
        item->setData(0, Qt::UserRole + 2, entry.command);
        if (!entry.description.isEmpty())
            item->setToolTip(0, entry.description);
        item->setToolTip(1, entry.command);
    }

    sendBtn_->setEnabled(false);
    editBtn_->setEnabled(false);
    deleteBtn_->setEnabled(false);
}

void SshSnippetsDrawer::editSelected(bool createNew) {
    SshSnippetEntry entry;
    if (!createNew) {
        bool ok = false;
        entry = currentEntry(&ok);
        if (!ok)
            return;
    }
    if (!editSnippetDialog(this, entry, createNew))
        return;
    upsertSnippet(entry);
}

SshSnippetEntry SshSnippetsDrawer::currentEntry(bool *ok) const {
    auto *item = tree_->currentItem();
    if (!item || !item->data(0, Qt::UserRole + 1).toBool()) {
        if (ok)
            *ok = false;
        return {};
    }
    const QString id = item->data(0, Qt::UserRole).toString();
    for (const auto &entry : entries_) {
        if (entry.id == id) {
            if (ok)
                *ok = true;
            return entry;
        }
    }
    if (ok)
        *ok = false;
    return {};
}

void SshSnippetsDrawer::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral(
        "QWidget#sshSnippetsDrawer{background:%1;border-left:1px solid %2;}")
        .arg(c.bgSurface, c.borderSubtle));
}

// --- SshTelemetryStatusBar ---

SshTelemetryStatusBar::SshTelemetryStatusBar(QWidget *parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("sshTelemetryStatusBar"));
    auto *row = new QHBoxLayout(this);
    row->setContentsMargins(8, 2, 8, 2);
    row->setSpacing(14);

    auto makeMetric = [&](const QString &name) {
        auto *lbl = new QLabel(this);
        lbl->setObjectName(name);
        lbl->setProperty("i18nSkip", true);
        lbl->setTextFormat(Qt::PlainText);
        row->addWidget(lbl);
        return lbl;
    };

    cpuLabel_ = makeMetric(QStringLiteral("sshTelemetryCpu"));
    memLabel_ = makeMetric(QStringLiteral("sshTelemetryMem"));
    diskLabel_ = makeMetric(QStringLiteral("sshTelemetryDisk"));
    loadLabel_ = makeMetric(QStringLiteral("sshTelemetryLoad"));
    netLabel_ = makeMetric(QStringLiteral("sshTelemetryNet"));
    row->addStretch();

    clear();
    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
}

void SshTelemetryStatusBar::updateSnapshot(const ServerTelemetrySnapshot &snapshot) {
    if (!snapshot.valid)
        return;
    hasSnapshot_ = true;
    lastSnapshot_ = snapshot;

    const double memPct = snapshot.memTotalMb > 0.0
        ? (snapshot.memUsedMb / snapshot.memTotalMb) * 100.0
        : 0.0;
    const double diskPct = snapshot.diskTotalGb > 0.0
        ? (snapshot.diskUsedGb / snapshot.diskTotalGb) * 100.0
        : 0.0;

    cpuHigh_ = snapshot.cpuPercent > 85.0;
    memHigh_ = memPct > 85.0;
    diskHigh_ = diskPct > 85.0;

    cpuLabel_->setText(trText(QStringLiteral("CPU %1%")).arg(snapshot.cpuPercent, 0, 'f', 1));
    memLabel_->setText(trText(QStringLiteral("内存 %1 / %2"))
                           .arg(formatGiB(snapshot.memUsedMb), formatGiB(snapshot.memTotalMb)));
    diskLabel_->setText(trText(QStringLiteral("磁盘 %1%")).arg(diskPct, 0, 'f', 1));
    loadLabel_->setText(trText(QStringLiteral("负载 %1 / %2"))
                            .arg(snapshot.load1, 0, 'f', 2)
                            .arg(snapshot.load5, 0, 'f', 2));
    netLabel_->setText(QStringLiteral("↓ %1  ↑ %2")
                           .arg(formatTelemetryRate(snapshot.rxBytesPerSec),
                                formatTelemetryRate(snapshot.txBytesPerSec)));

    updateMetricStyles();
}

void SshTelemetryStatusBar::setOffline(const QString &message) {
    hasSnapshot_ = false;
    cpuHigh_ = memHigh_ = diskHigh_ = false;
    cpuLabel_->setText(message.isEmpty() ? trText(QStringLiteral("监控未连接")) : message);
    memLabel_->clear();
    diskLabel_->clear();
    loadLabel_->clear();
    netLabel_->clear();
    updateMetricStyles();
}

void SshTelemetryStatusBar::clear() {
    setOffline(trText(QStringLiteral("CPU -  ·  等待采样")));
}

QString SshTelemetryStatusBar::cpuText() const { return cpuLabel_->text(); }
QString SshTelemetryStatusBar::memText() const { return memLabel_->text(); }
QString SshTelemetryStatusBar::diskText() const { return diskLabel_->text(); }
QString SshTelemetryStatusBar::loadText() const { return loadLabel_->text(); }
QString SshTelemetryStatusBar::netText() const { return netLabel_->text(); }

void SshTelemetryStatusBar::updateMetricStyles() {
    const auto &c = quesail::activeThemeSpec().colors;
    const QString normalStyle = QStringLiteral("color:%1;").arg(c.textSecondary);
    const QString warnStyle = QStringLiteral("color:%1;font-weight:bold;").arg(c.danger);
    cpuLabel_->setStyleSheet(cpuHigh_ ? warnStyle : normalStyle);
    memLabel_->setStyleSheet(memHigh_ ? warnStyle : normalStyle);
    diskLabel_->setStyleSheet(diskHigh_ ? warnStyle : normalStyle);
    loadLabel_->setStyleSheet(normalStyle);
    netLabel_->setStyleSheet(normalStyle);
}

void SshTelemetryStatusBar::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral(
        "QWidget#sshTelemetryStatusBar{background:%1;border-top:1px solid %2;}")
        .arg(c.bgToolbar, c.borderToolbar));
    updateMetricStyles();
}

} // namespace quesail::ui
