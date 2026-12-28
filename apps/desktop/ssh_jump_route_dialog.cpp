// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "ssh_jump_route_dialog.hpp"

#include "components.hpp"
#include "connection_form.hpp"
#include "export_paths.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QAbstractItemModel>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHash>
#include <QLabel>
#include <QListWidget>
#include <QPalette>
#include <QSet>
#include <QUuid>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

using namespace quesail::ui::connectionForm;

void setInlineError(QLabel *label, const QString &text) {
    if (!label)
        return;
    label->setText(text);
    label->setVisible(!text.isEmpty());
    if (!text.isEmpty()) {
        QPalette pal = label->palette();
        pal.setColor(QPalette::WindowText, QColor(quesail::activeThemeSpec().colors.danger));
        label->setPalette(pal);
    }
}

QWidget *createPathRow(TextInput *edit, const QString &defaultDir, QWidget *parent) {
    auto *row = new QWidget(parent);
    auto *layout = inlineRow(row);
    layout->addWidget(edit, 1);
    auto *browse = new PushButton(row);
    browse->setProperty("connectionIconOnly", true);
    browse->setToolTip(quesail::trText(QStringLiteral("选择文件")));
    browse->setAccessibleName(browse->toolTip());
    buttonIcon(browse, QStringLiteral("folder-open"));
    layout->addWidget(browse);
    QObject::connect(browse, &QPushButton::clicked, row, [edit, row, defaultDir] {
        const QString preferred = edit->text().trimmed().isEmpty() ? defaultDir : edit->text().trimmed();
        const QString path = quesail::ui::chooseOpenFile(
            row, quesail::trText(QStringLiteral("选择文件")), preferred, {}, true);
        if (!path.isEmpty())
            edit->setText(path);
    });
    return row;
}

bool editInlineHopDialog(QWidget *parent, quesail::SshInlineJumpHop &hop, bool editing) {
    Dialog dialog(parent);
    dialog.setObjectName(QStringLiteral("sshInlineJumpEditorDialog"));
    dialog.setWindowTitle(quesail::trText(editing ? QStringLiteral("编辑临时跳板")
                                                  : QStringLiteral("新增临时跳板")));
    dialog.resize(480, 420);
    dialog.setMinimumWidth(420);

    auto *root = new QVBoxLayout(&dialog);
    root->setSpacing(10);

    auto *form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setHorizontalSpacing(14);
    form->setVerticalSpacing(8);

    auto *nameEdit = new TextInput(&dialog);
    nameEdit->setObjectName(QStringLiteral("inlineJumpName"));
    nameEdit->setPlaceholderText(quesail::trText(QStringLiteral("留空默认显示 用户名@主机:端口")));
    nameEdit->setText(hop.name);
    form->addRow(quesail::trText(QStringLiteral("名称（可选）")), nameEdit);

    auto *endpoint = new QWidget(&dialog);
    auto *endpointRow = inlineRow(endpoint);
    auto *hostEdit = new TextInput(endpoint);
    hostEdit->setObjectName(QStringLiteral("inlineJumpHost"));
    hostEdit->setPlaceholderText(quesail::trText(QStringLiteral("主机名或 IP 地址")));
    hostEdit->setText(hop.host);
    auto *portSpin = new NumberInput(endpoint);
    portSpin->setObjectName(QStringLiteral("inlineJumpPort"));
    portSpin->setRange(1, 65535);
    portSpin->setValue(hop.port > 0 ? hop.port : 22);
    portSpin->setFixedWidth(106);
    endpointRow->addWidget(hostEdit, 1);
    endpointRow->addWidget(portSpin);
    form->addRow(quesail::trText(QStringLiteral("主机与端口")), endpoint);

    auto *userEdit = new TextInput(&dialog);
    userEdit->setObjectName(QStringLiteral("inlineJumpUser"));
    userEdit->setText(hop.user);
    form->addRow(quesail::trText(QStringLiteral("用户名")), userEdit);

    auto *authSelect = new Select(&dialog);
    authSelect->setObjectName(QStringLiteral("inlineJumpAuth"));
    authSelect->addItems(QStringList{
        quesail::trText(QStringLiteral("密码")),
        quesail::trText(QStringLiteral("公钥")),
        quesail::trText(QStringLiteral("密码和公钥")),
        quesail::trText(QStringLiteral("SSH Agent"))});
    authSelect->setCurrentIndex(qBound(0, int(hop.authentication), 3));
    form->addRow(quesail::trText(QStringLiteral("验证方法")), authSelect);

    auto *passwordEdit = new PasswordInput(&dialog);
    passwordEdit->setObjectName(QStringLiteral("inlineJumpPassword"));
    passwordEdit->setText(hop.password);
    form->addRow(quesail::trText(QStringLiteral("密码")), passwordEdit);

    auto *keyEdit = new TextInput(&dialog);
    keyEdit->setObjectName(QStringLiteral("inlineJumpKeyFile"));
    keyEdit->setPlaceholderText(QStringLiteral("~/.ssh/id_ed25519"));
    keyEdit->setText(hop.keyFile);
    auto *keyRow = createPathRow(keyEdit, QDir::home().filePath(QStringLiteral(".ssh")), &dialog);
    form->addRow(quesail::trText(QStringLiteral("私钥")), keyRow);

    auto *passphraseEdit = new PasswordInput(&dialog);
    passphraseEdit->setObjectName(QStringLiteral("inlineJumpPassphrase"));
    passphraseEdit->setText(hop.passphrase);
    form->addRow(quesail::trText(QStringLiteral("密钥密码")), passphraseEdit);

    auto *knownHostsEdit = new TextInput(&dialog);
    knownHostsEdit->setObjectName(QStringLiteral("inlineJumpKnownHosts"));
    knownHostsEdit->setPlaceholderText(quesail::trText(QStringLiteral("默认 ~/.ssh/known_hosts")));
    knownHostsEdit->setText(hop.knownHostsFile);
    auto *knownHostsRow =
        createPathRow(knownHostsEdit, QDir::home().filePath(QStringLiteral(".ssh")), &dialog);
    form->addRow(quesail::trText(QStringLiteral("known_hosts 文件")), knownHostsRow);

    root->addLayout(form);

    auto *hint = new QLabel(
        quesail::trText(QStringLiteral("临时跳板仅随当前连接保存主机与公钥设置；密码仅在当前会话内有效，重连时按需提示。")),
        &dialog);
    hint->setObjectName(QStringLiteral("connectionHint"));
    hint->setWordWrap(true);
    root->addWidget(hint);

    auto *errorLabel = new QLabel(&dialog);
    errorLabel->setObjectName(QStringLiteral("inlineJumpError"));
    errorLabel->setWordWrap(true);
    errorLabel->setVisible(false);
    root->addWidget(errorLabel);

    root->addStretch(1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    auto *saveBtn = buttons->button(QDialogButtonBox::Save);
    saveBtn->setText(quesail::trText(QStringLiteral("确定")));
    saveBtn->setProperty("primary", true);
    buttons->button(QDialogButtonBox::Cancel)->setText(quesail::trText(QStringLiteral("取消")));
    root->addWidget(buttons);

    const auto syncAuthFields = [&] {
        const int method = authSelect->currentIndex();
        const bool usesPwd = (method == int(quesail::SshAuthentication::Password) ||
                              method == int(quesail::SshAuthentication::PasswordAndKey));
        const bool usesKey = (method == int(quesail::SshAuthentication::PublicKey) ||
                              method == int(quesail::SshAuthentication::PasswordAndKey));
        passwordEdit->setEnabled(usesPwd);
        showRow(form, passwordEdit, usesPwd);
        keyRow->setEnabled(usesKey);
        showRow(form, keyRow, usesKey);
        passphraseEdit->setEnabled(usesKey);
        showRow(form, passphraseEdit, usesKey);
    };
    QObject::connect(authSelect, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog,
                     syncAuthFields);
    syncAuthFields();

    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &Dialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const QString host = hostEdit->text().trimmed();
        const QString user = userEdit->text().trimmed();
        const auto method = quesail::SshAuthentication(qBound(0, authSelect->currentIndex(), 3));
        if (host.isEmpty() || host.contains(QChar(0))) {
            setInlineError(errorLabel, quesail::trText(QStringLiteral("请填写有效的 SSH 主机")));
            hostEdit->setFocus();
            return;
        }
        if (user.isEmpty() || user.contains(QChar(0))) {
            setInlineError(errorLabel, quesail::trText(QStringLiteral("请填写有效的 SSH 用户名")));
            userEdit->setFocus();
            return;
        }
        if (method == quesail::SshAuthentication::PublicKey ||
            method == quesail::SshAuthentication::PasswordAndKey) {
            const QString keyPath = keyEdit->text().trimmed();
            const QFileInfo keyInfo(quesail::expandLocalPath(keyPath));
            if (keyPath.isEmpty() || !keyInfo.isFile() || !keyInfo.isReadable()) {
                setInlineError(errorLabel,
                               quesail::trText(QStringLiteral("请选择可读取的 SSH 私钥文件")));
                keyEdit->setFocus();
                return;
            }
        }
        const int port = portSpin->value();
        if (editing && (hop.host != host || hop.port != port))
            hop.hostKey.clear();
        if (!editing || !quesail::isSshInlineJumpId(hop.id))
            hop.id = quesail::sshInlineJumpIdPrefix() + QUuid::createUuid().toString(QUuid::Id128);
        hop.name = nameEdit->text().trimmed();
        hop.host = host;
        hop.port = port;
        hop.user = user;
        hop.authentication = method;
        hop.password = (method == quesail::SshAuthentication::Password ||
                        method == quesail::SshAuthentication::PasswordAndKey)
                           ? passwordEdit->text()
                           : QString{};
        hop.keyFile = (method == quesail::SshAuthentication::PublicKey ||
                       method == quesail::SshAuthentication::PasswordAndKey)
                          ? keyEdit->text().trimmed()
                          : QString{};
        hop.passphrase = (method == quesail::SshAuthentication::PublicKey ||
                          method == quesail::SshAuthentication::PasswordAndKey)
                             ? passphraseEdit->text()
                             : QString{};
        hop.knownHostsFile = knownHostsEdit->text().trimmed();
        dialog.accept();
    });

    if (!editing)
        hostEdit->setFocus();
    return dialog.exec() == QDialog::Accepted;
}

} // namespace

QString formatSshInlineJumpLabel(const quesail::SshInlineJumpHop &hop) {
    const QString endpoint = QStringLiteral("%1@%2:%3").arg(hop.user, hop.host).arg(hop.port);
    const QString name = hop.name.trimmed();
    if (name.isEmpty())
        return quesail::trText(QStringLiteral("[临时] %1")).arg(endpoint);
    return quesail::trText(QStringLiteral("[临时] %1  (%2)")).arg(name, endpoint);
}

bool editSshJumpRouteDialog(QWidget *parent,
                            const QMap<QString, QString> &savedSshChoices,
                            QStringList &jumpIds,
                            QVector<quesail::SshInlineJumpHop> &inlineJumps,
                            bool readOnly) {
    Dialog dialog(parent);
    dialog.setObjectName(QStringLiteral("sshJumpRouteDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("SSH 跳板链路")));
    dialog.resize(620, 440);
    dialog.setMinimumSize(540, 380);

    QHash<QString, quesail::SshInlineJumpHop> inlineMap;
    for (const auto &hop : inlineJumps) {
        if (quesail::isSshInlineJumpId(hop.id))
            inlineMap.insert(hop.id, hop);
    }

    auto *layout = new QVBoxLayout(&dialog);
    layout->setSpacing(8);

    auto *title = new QLabel(quesail::trText(QStringLiteral("本机 → 按下列顺序连接跳板 → 目标主机")), &dialog);
    layout->addWidget(title);

    auto *hint = new QLabel(
        quesail::trText(QStringLiteral("可从已有 SSH 连接选择，或直接新增仅用于当前连接的临时跳板；支持拖拽调整顺序。")),
        &dialog);
    hint->setObjectName(QStringLiteral("connectionHint"));
    hint->setWordWrap(true);
    layout->addWidget(hint);

    auto *route = new QListWidget(&dialog);
    route->setObjectName(QStringLiteral("sshJumpRoute"));
    route->setFrameShape(QFrame::StyledPanel);
    route->setAlternatingRowColors(true);
    route->setDragDropMode(readOnly ? QAbstractItemView::NoDragDrop : QAbstractItemView::InternalMove);
    layout->addWidget(route, 1);

    // Row 1: saved SSH selector + add button (full width, clean elide).
    auto *pickRow = new QHBoxLayout;
    pickRow->setSpacing(8);
    auto *choices = new Select(&dialog);
    choices->setObjectName(QStringLiteral("savedSshJumpSelect"));
    choices->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    choices->setMinimumContentsLength(16);
    choices->setProperty("elideCurrentText", true);
    for (auto entry = savedSshChoices.cbegin(); entry != savedSshChoices.cend(); ++entry)
        choices->addItem(entry.value(), entry.key());
    if (savedSshChoices.isEmpty()) {
        choices->setPlaceholderText(quesail::trText(QStringLiteral("暂无已保存的 SSH 连接，可直接新增临时跳板")));
        choices->setEnabled(false);
    } else if (readOnly) {
        choices->setEnabled(false);
    }
    auto *add = new PushButton(quesail::trText(QStringLiteral("添加跳板")), &dialog);
    add->setObjectName(QStringLiteral("addSavedSshJump"));
    pickRow->addWidget(choices, 1);
    pickRow->addWidget(add);
    layout->addLayout(pickRow);

    // Row 2: ad-hoc inline jump actions + ordering controls.
    auto *actionRow = new QHBoxLayout;
    actionRow->setSpacing(8);
    auto *addInline = new PushButton(quesail::trText(QStringLiteral("新增临时跳板")), &dialog);
    addInline->setObjectName(QStringLiteral("addInlineSshJump"));
    buttonIcon(addInline, QStringLiteral("plus"));
    auto *editInline = new PushButton(quesail::trText(QStringLiteral("编辑跳板")), &dialog);
    editInline->setObjectName(QStringLiteral("editInlineSshJump"));
    auto *moveUp = new PushButton(quesail::trText(QStringLiteral("上移")), &dialog);
    auto *moveDown = new PushButton(quesail::trText(QStringLiteral("下移")), &dialog);
    auto *remove = new PushButton(quesail::trText(QStringLiteral("移除")), &dialog);
    auto *clearAll = new PushButton(quesail::trText(QStringLiteral("清空")), &dialog);
    actionRow->addWidget(addInline);
    actionRow->addWidget(editInline);
    actionRow->addStretch(1);
    actionRow->addWidget(moveUp);
    actionRow->addWidget(moveDown);
    actionRow->addWidget(remove);
    actionRow->addWidget(clearAll);
    layout->addLayout(actionRow);

    const auto labelForId = [&](const QString &id) -> QString {
        if (savedSshChoices.contains(id))
            return savedSshChoices.value(id);
        if (inlineMap.contains(id))
            return formatSshInlineJumpLabel(inlineMap.value(id));
        return quesail::trText(QStringLiteral("连接已移除"));
    };

    const auto refreshStepLabels = [&] {
        for (int i = 0; i < route->count(); ++i) {
            auto *item = route->item(i);
            const QString id = item->data(Qt::UserRole).toString();
            const QString base = labelForId(id);
            item->setText(QStringLiteral("%1.  %2").arg(i + 1).arg(base));
            item->setToolTip(base);
        }
    };

    const auto append = [&](const QString &id) {
        auto *item = new QListWidgetItem(route);
        item->setData(Qt::UserRole, id);
        route->setCurrentItem(item);
        refreshStepLabels();
    };

    for (const auto &id : jumpIds)
        append(id);

    const auto update = [&] {
        const bool canAddMore = !readOnly && route->count() < quesail::maxSshJumpHosts;
        bool available = canAddMore && choices->currentIndex() >= 0;
        for (int i = 0; i < route->count() && available; ++i) {
            if (route->item(i)->data(Qt::UserRole) == choices->currentData())
                available = false;
        }
        const int cur = route->currentRow();
        const QString curId = cur >= 0 ? route->item(cur)->data(Qt::UserRole).toString() : QString{};
        add->setEnabled(available);
        addInline->setEnabled(canAddMore);
        editInline->setEnabled(!readOnly && cur >= 0 && inlineMap.contains(curId));
        moveUp->setEnabled(!readOnly && cur > 0);
        moveDown->setEnabled(!readOnly && cur >= 0 && cur + 1 < route->count());
        remove->setEnabled(!readOnly && cur >= 0);
        clearAll->setEnabled(!readOnly && route->count() > 0);
    };

    const auto editSelectedInline = [&] {
        if (readOnly)
            return;
        const int cur = route->currentRow();
        if (cur < 0)
            return;
        const QString id = route->item(cur)->data(Qt::UserRole).toString();
        auto it = inlineMap.find(id);
        if (it == inlineMap.end())
            return;
        if (editInlineHopDialog(&dialog, it.value(), true)) {
            refreshStepLabels();
            update();
        }
    };

    QObject::connect(choices, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog, update);
    QObject::connect(route, &QListWidget::currentRowChanged, &dialog, update);
    QObject::connect(route->model(), &QAbstractItemModel::rowsMoved, &dialog, [&] {
        refreshStepLabels();
        update();
    });
    QObject::connect(route, &QListWidget::itemDoubleClicked, &dialog, [&](QListWidgetItem *) {
        editSelectedInline();
    });
    QObject::connect(add, &QPushButton::clicked, &dialog, [&] {
        append(choices->currentData().toString());
        update();
    });
    QObject::connect(addInline, &QPushButton::clicked, &dialog, [&] {
        quesail::SshInlineJumpHop hop;
        if (editInlineHopDialog(&dialog, hop, false)) {
            inlineMap.insert(hop.id, hop);
            append(hop.id);
            update();
        }
    });
    QObject::connect(editInline, &QPushButton::clicked, &dialog, editSelectedInline);
    QObject::connect(moveUp, &QPushButton::clicked, &dialog, [&] {
        const int r = route->currentRow();
        if (r > 0) {
            auto *item = route->takeItem(r);
            route->insertItem(r - 1, item);
            route->setCurrentRow(r - 1);
            refreshStepLabels();
        }
        update();
    });
    QObject::connect(moveDown, &QPushButton::clicked, &dialog, [&] {
        const int r = route->currentRow();
        if (r >= 0 && r + 1 < route->count()) {
            auto *item = route->takeItem(r);
            route->insertItem(r + 1, item);
            route->setCurrentRow(r + 1);
            refreshStepLabels();
        }
        update();
    });
    QObject::connect(remove, &QPushButton::clicked, &dialog, [&] {
        delete route->takeItem(route->currentRow());
        refreshStepLabels();
        update();
    });
    QObject::connect(clearAll, &QPushButton::clicked, &dialog, [&] {
        route->clear();
        update();
    });

    auto *buttons = new QDialogButtonBox(
        readOnly ? QDialogButtonBox::Close : (QDialogButtonBox::Save | QDialogButtonBox::Cancel),
        &dialog);
    if (readOnly) {
        buttons->button(QDialogButtonBox::Close)->setText(quesail::trText(QStringLiteral("关闭")));
        QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &Dialog::reject);
    } else {
        auto *saveBtn = buttons->button(QDialogButtonBox::Save);
        saveBtn->setText(quesail::trText(QStringLiteral("保存链路")));
        saveBtn->setProperty("primary", true);
        buttons->button(QDialogButtonBox::Cancel)->setText(quesail::trText(QStringLiteral("取消")));
        QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &Dialog::accept);
        QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &Dialog::reject);
    }
    layout->addWidget(buttons);

    update();
    if (dialog.exec() != QDialog::Accepted || readOnly)
        return false;

    QStringList nextIds;
    QVector<quesail::SshInlineJumpHop> nextInline;
    QSet<QString> keptInline;
    for (int i = 0; i < route->count(); ++i) {
        const QString id = route->item(i)->data(Qt::UserRole).toString();
        nextIds << id;
        if (inlineMap.contains(id) && !keptInline.contains(id)) {
            keptInline.insert(id);
            nextInline.push_back(inlineMap.value(id));
        }
    }
    jumpIds = std::move(nextIds);
    inlineJumps = std::move(nextInline);
    return true;
}

} // namespace quesail::ui
