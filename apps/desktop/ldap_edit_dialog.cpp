// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "ldap_edit_dialog.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"

#include <QFile>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QProcess>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTemporaryFile>
#include <QTimer>
#include <QVBoxLayout>

#include <memory>

namespace {

void killLdapProc(QPointer<QProcess> &proc) {
    if (!proc)
        return;
    QProcess *raw = proc.data();
    proc.clear();
    raw->disconnect();
    raw->setParent(nullptr);
    if (raw->state() == QProcess::NotRunning) {
        raw->deleteLater();
    } else {
        QObject::connect(raw, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
                         raw, &QObject::deleteLater);
        raw->kill();
        QTimer::singleShot(1500, raw, &QObject::deleteLater);
    }
}

void appendAttrValue(quesail::LdapEntry &entry, const QString &name, const QString &value) {
    for (int i = 0; i < entry.attributes.size(); ++i) {
        if (entry.attributes.at(i).first.compare(name, Qt::CaseInsensitive) == 0) {
            entry.attributes[i].second.append(value);
            return;
        }
    }
    entry.attributes.append({name, QStringList{value}});
}

QStringList attrValuesFor(const quesail::LdapEntry &entry, const QString &name) {
    for (int i = 0; i < entry.attributes.size(); ++i) {
        if (entry.attributes.at(i).first.compare(name, Qt::CaseInsensitive) == 0)
            return entry.attributes.at(i).second;
    }
    return {};
}

quesail::LdapModifyEntry computeModifyDiff(const quesail::LdapEntry &before,
                                           const quesail::LdapEntry &after) {
    quesail::LdapModifyEntry diff;
    diff.dn = after.dn.trimmed().isEmpty() ? before.dn : after.dn.trimmed();

    QStringList seenLower;
    for (int i = 0; i < after.attributes.size(); ++i) {
        const QString name = after.attributes.at(i).first;
        const QString lower = name.toLower();
        if (seenLower.contains(lower))
            continue;
        seenLower.append(lower);
        const QStringList newVals = after.attributes.at(i).second;
        const QStringList oldVals = attrValuesFor(before, name);
        if (oldVals.isEmpty()) {
            quesail::LdapModifyAttribute chg;
            chg.op = quesail::LdapModifyOp::Add;
            chg.name = name;
            chg.values = newVals;
            diff.changes.append(chg);
        } else if (oldVals != newVals) {
            quesail::LdapModifyAttribute chg;
            chg.op = quesail::LdapModifyOp::Replace;
            chg.name = name;
            chg.values = newVals;
            diff.changes.append(chg);
        }
    }
    for (int i = 0; i < before.attributes.size(); ++i) {
        const QString name = before.attributes.at(i).first;
        const QString lower = name.toLower();
        if (!seenLower.contains(lower)) {
            quesail::LdapModifyAttribute chg;
            chg.op = quesail::LdapModifyOp::Delete;
            chg.name = name;
            diff.changes.append(chg);
        }
    }
    return diff;
}

} // namespace

LdapEntryEditDialog::LdapEntryEditDialog(const LdapOpTarget &target,
                                         Mode mode,
                                         const quesail::LdapEntry &initialEntry,
                                         QWidget *parent)
    : quesail::ui::Dialog(parent), target_(target), mode_(mode), originalEntry_(initialEntry) {
    setObjectName(QStringLiteral("ldapEntryEditDialog"));
    setWindowTitle(mode_ == Mode::Create
                       ? QStringLiteral("新建 LDAP 条目")
                       : quesail::trText(QStringLiteral("编辑 LDAP 条目：%1")).arg(initialEntry.dn));
    resize(780, 560);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("ldapEditTabs"));
    tabs_->addTab(buildAttributesTab(tabs_), QStringLiteral("属性编辑"));
    tabs_->addTab(buildPasswordTab(tabs_), QStringLiteral("重置密码"));
    tabs_->addTab(buildLdifTab(tabs_), QStringLiteral("LDIF 预览与导入导出"));
    root->addWidget(tabs_, 1);

    statusLabel_ = new QLabel(QStringLiteral("口令仅在内存中临时传递，绝不会写入配置或日志"), this);
    statusLabel_->setObjectName(QStringLiteral("ldapEditStatusLabel"));
    root->addWidget(statusLabel_);

    auto *footer = new QHBoxLayout();
    footer->setSpacing(8);
    deleteBtn_ = new quesail::ui::Button(QStringLiteral("删除条目"), QStringLiteral("ldapDeleteEntry"),
                                         quesail::ui::QuickActionIcon::Erase, this);
    deleteBtn_->setEnabled(mode_ == Mode::Edit && !initialEntry.dn.isEmpty());
    footer->addWidget(deleteBtn_);
    footer->addStretch();

    applyBtn_ = new quesail::ui::Button(mode_ == Mode::Create ? QStringLiteral("创建条目") : QStringLiteral("应用更改"),
                                        QStringLiteral("ldapApplyEntry"), quesail::ui::QuickActionIcon::Save, this);
    applyBtn_->setProperty("primary", true);
    auto *closeBtn = new quesail::ui::Button(QStringLiteral("关闭"), QStringLiteral("ldapCloseDialog"),
                                             quesail::ui::QuickActionIcon::Stop, this);
    footer->addWidget(applyBtn_);
    footer->addWidget(closeBtn);
    root->addLayout(footer);

    loadEntryIntoTable(initialEntry);
    refreshLdifPreview();

    connect(applyBtn_, &QToolButton::clicked, this, &LdapEntryEditDialog::applyChanges);
    connect(deleteBtn_, &QToolButton::clicked, this, &LdapEntryEditDialog::deleteEntry);
    connect(closeBtn, &QToolButton::clicked, this, &QDialog::close);
    connect(tabs_, &QTabWidget::currentChanged, this, [this](int idx) {
        if (idx == 2)
            refreshLdifPreview();
    });
}

LdapEntryEditDialog::~LdapEntryEditDialog() {
    killLdapProc(process_);
}

QWidget *LdapEntryEditDialog::buildAttributesTab(QWidget *parent) {
    auto *page = new QWidget(parent);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(8);

    auto *dnRow = new QHBoxLayout();
    dnRow->setSpacing(6);
    dnRow->addWidget(new QLabel(QStringLiteral("条目 DN"), page));
    dnInput_ = new quesail::ui::TextInput(page);
    dnInput_->setObjectName(QStringLiteral("ldapEditDnInput"));
    dnInput_->setPlaceholderText(QStringLiteral("uid=alice,ou=users,dc=example,dc=com"));
    dnRow->addWidget(dnInput_, 1);
    layout->addLayout(dnRow);

    auto *rowBtns = new QHBoxLayout();
    rowBtns->setSpacing(6);
    addRowBtn_ = new quesail::ui::Button(QStringLiteral("添加属性"), QStringLiteral("ldapAddAttrRow"),
                                         quesail::ui::QuickActionIcon::Add, page);
    removeRowBtn_ = new quesail::ui::Button(QStringLiteral("移除选中"), QStringLiteral("ldapRemoveAttrRow"),
                                            quesail::ui::QuickActionIcon::Erase, page);
    rowBtns->addWidget(addRowBtn_);
    rowBtns->addWidget(removeRowBtn_);
    rowBtns->addStretch();
    layout->addLayout(rowBtns);

    attrTable_ = new QTableWidget(0, 2, page);
    attrTable_->setObjectName(QStringLiteral("ldapEditAttrTable"));
    attrTable_->setHorizontalHeaderLabels(QStringList{QStringLiteral("属性名"), QStringLiteral("属性值")});
    attrTable_->verticalHeader()->hide();
    attrTable_->horizontalHeader()->setStretchLastSection(true);
    attrTable_->setColumnWidth(0, 210);
    layout->addWidget(attrTable_, 1);

    connect(addRowBtn_, &QToolButton::clicked, this, [this] {
        const int r = attrTable_->rowCount();
        attrTable_->insertRow(r);
        attrTable_->setItem(r, 0, new QTableWidgetItem(QString()));
        attrTable_->setItem(r, 1, new QTableWidgetItem(QString()));
        attrTable_->setCurrentCell(r, 0);
        attrTable_->editItem(attrTable_->item(r, 0));
    });
    connect(removeRowBtn_, &QToolButton::clicked, this, [this] {
        const int r = attrTable_->currentRow();
        if (r >= 0)
            attrTable_->removeRow(r);
    });
    return page;
}

QWidget *LdapEntryEditDialog::buildPasswordTab(QWidget *parent) {
    auto *page = new QWidget(parent);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(10);

    auto *form = new QFormLayout();
    form->setSpacing(8);
    newPasswordInput_ = new quesail::ui::TextInput(page);
    newPasswordInput_->setObjectName(QStringLiteral("ldapNewPasswordInput"));
    newPasswordInput_->setEchoMode(QLineEdit::Password);
    confirmPasswordInput_ = new quesail::ui::TextInput(page);
    confirmPasswordInput_->setObjectName(QStringLiteral("ldapConfirmPasswordInput"));
    confirmPasswordInput_->setEchoMode(QLineEdit::Password);
    form->addRow(QStringLiteral("新密码"), newPasswordInput_);
    form->addRow(QStringLiteral("确认新密码"), confirmPasswordInput_);
    layout->addLayout(form);

    auto *btnRow = new QHBoxLayout();
    resetPasswordBtn_ = new quesail::ui::Button(QStringLiteral("执行密码重置"), QStringLiteral("ldapResetPasswordBtn"),
                                                quesail::ui::QuickActionIcon::Save, page);
    resetPasswordBtn_->setProperty("primary", true);
    resetPasswordBtn_->setEnabled(mode_ == Mode::Edit);
    btnRow->addWidget(resetPasswordBtn_);
    btnRow->addStretch();
    layout->addLayout(btnRow);

    auto *hint = new QLabel(QStringLiteral("建议在 LDAPS 或 StartTLS 连接下执行密码修改。新密码通过 stdin 发送给 ldapmodify。"), page);
    hint->setWordWrap(true);
    layout->addWidget(hint);
    layout->addStretch();

    connect(resetPasswordBtn_, &QToolButton::clicked, this, &LdapEntryEditDialog::resetPassword);
    return page;
}

QWidget *LdapEntryEditDialog::buildLdifTab(QWidget *parent) {
    auto *page = new QWidget(parent);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(6);

    auto *row = new QHBoxLayout();
    row->setSpacing(6);
    refreshLdifBtn_ = new quesail::ui::Button(QStringLiteral("生成预览"), QStringLiteral("ldapLdifRefresh"),
                                              quesail::ui::QuickActionIcon::Refresh, page);
    parseLdifBtn_ = new quesail::ui::Button(QStringLiteral("解析到表格"), QStringLiteral("ldapLdifParse"),
                                            quesail::ui::QuickActionIcon::Edit, page);
    importLdifBtn_ = new quesail::ui::Button(QStringLiteral("导入文件"), QStringLiteral("ldapLdifImport"),
                                             quesail::ui::QuickActionIcon::Open, page);
    exportLdifBtn_ = new quesail::ui::Button(QStringLiteral("导出文件"), QStringLiteral("ldapLdifExport"),
                                             quesail::ui::QuickActionIcon::Export, page);
    row->addWidget(refreshLdifBtn_);
    row->addWidget(parseLdifBtn_);
    row->addStretch();
    row->addWidget(importLdifBtn_);
    row->addWidget(exportLdifBtn_);
    layout->addLayout(row);

    ldifEditor_ = new quesail::ui::MultiLineInput(page);
    ldifEditor_->setObjectName(QStringLiteral("ldapLdifEditor"));
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    ldifEditor_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
#else
    {
        QFontDatabase fontDb;
        ldifEditor_->setFont(fontDb.systemFont(QFontDatabase::FixedFont));
    }
#endif
    layout->addWidget(ldifEditor_, 1);

    connect(refreshLdifBtn_, &QToolButton::clicked, this, &LdapEntryEditDialog::refreshLdifPreview);
    connect(parseLdifBtn_, &QToolButton::clicked, this, &LdapEntryEditDialog::parseLdifIntoTable);
    connect(importLdifBtn_, &QToolButton::clicked, this, &LdapEntryEditDialog::importLdifFromFile);
    connect(exportLdifBtn_, &QToolButton::clicked, this, &LdapEntryEditDialog::exportLdifToFile);
    return page;
}

quesail::LdapEntry LdapEntryEditDialog::currentEntryFromTable() const {
    quesail::LdapEntry entry;
    entry.dn = dnInput_->text().trimmed();
    for (int r = 0; r < attrTable_->rowCount(); ++r) {
        const auto *kItem = attrTable_->item(r, 0);
        const auto *vItem = attrTable_->item(r, 1);
        const QString key = kItem ? kItem->text().trimmed() : QString();
        const QString val = vItem ? vItem->text() : QString();
        if (key.isEmpty() || key.compare(QStringLiteral("dn"), Qt::CaseInsensitive) == 0)
            continue;
        appendAttrValue(entry, key, val);
    }
    return entry;
}

void LdapEntryEditDialog::loadEntryIntoTable(const quesail::LdapEntry &entry) {
    dnInput_->setText(entry.dn);
    attrTable_->setRowCount(0);
    for (int i = 0; i < entry.attributes.size(); ++i) {
        const auto &pair = entry.attributes.at(i);
        for (int j = 0; j < pair.second.size(); ++j) {
            const int r = attrTable_->rowCount();
            attrTable_->insertRow(r);
            attrTable_->setItem(r, 0, new QTableWidgetItem(pair.first));
            attrTable_->setItem(r, 1, new QTableWidgetItem(pair.second.at(j)));
        }
    }
    if (mode_ == Mode::Create && attrTable_->rowCount() == 0) {
        attrTable_->insertRow(0);
        attrTable_->setItem(0, 0, new QTableWidgetItem(QStringLiteral("objectClass")));
        attrTable_->setItem(0, 1, new QTableWidgetItem(QStringLiteral("inetOrgPerson")));
    }
}

QString LdapEntryEditDialog::generatedLdifPreview() const {
    const quesail::LdapEntry current = currentEntryFromTable();
    if (mode_ == Mode::Create)
        return quesail::buildLdifAdd(current);
    const quesail::LdapModifyEntry diff = computeModifyDiff(originalEntry_, current);
    return quesail::buildLdifModify(diff);
}

void LdapEntryEditDialog::refreshLdifPreview() {
    const QString ldif = generatedLdifPreview();
    ldifEditor_->setPlainText(ldif);
    if (ldif.isEmpty())
        statusLabel_->setText(QStringLiteral("当前没有待应用的属性变更"));
}

void LdapEntryEditDialog::applyChanges() {
    const QString ldif = (tabs_->currentIndex() == 2 && !ldifEditor_->toPlainText().trimmed().isEmpty())
                             ? ldifEditor_->toPlainText()
                             : generatedLdifPreview();
    if (ldif.trimmed().isEmpty()) {
        statusLabel_->setText(QStringLiteral("没有可提交的 LDIF 变更内容"));
        return;
    }
    const bool isAdd = (mode_ == Mode::Create);
    const QString program = isAdd ? QStringLiteral("ldapadd") : QStringLiteral("ldapmodify");
    const QStringList args = quesail::buildLdapModifyArgs(target_.spec, isAdd);
    runLdapCommand(program, args, ldif.toUtf8(),
                   isAdd ? QStringLiteral("创建条目") : QStringLiteral("修改条目"), true);
}

void LdapEntryEditDialog::resetPassword() {
    const QString dn = dnInput_->text().trimmed();
    if (dn.isEmpty()) {
        statusLabel_->setText(QStringLiteral("DN 不能为空"));
        return;
    }
    const QString p1 = newPasswordInput_->text();
    const QString p2 = confirmPasswordInput_->text();
    if (p1.isEmpty()) {
        statusLabel_->setText(QStringLiteral("请输入新密码"));
        return;
    }
    if (p1 != p2) {
        statusLabel_->setText(QStringLiteral("两次输入的密码不一致"));
        return;
    }
    const QString ldif = quesail::buildLdapModifyPasswordLdif(dn, p1);
    const QStringList args = quesail::buildLdapModifyArgs(target_.spec, false);
    newPasswordInput_->clear();
    confirmPasswordInput_->clear();
    runLdapCommand(QStringLiteral("ldapmodify"), args, ldif.toUtf8(), QStringLiteral("重置密码"), true);
}

void LdapEntryEditDialog::deleteEntry() {
    const QString dn = dnInput_->text().trimmed();
    if (dn.isEmpty())
        return;
    const QString msg = quesail::trText(QStringLiteral("确认删除 LDAP 条目：\n%1\n此操作不可撤销。")).arg(dn);
    if (quesail::ui::MessageDialog::question(this, QStringLiteral("确认删除 LDAP 条目"), msg) != QMessageBox::Yes)
        return;
    const QStringList args = quesail::buildLdapDeleteArgs(target_.spec, dn);
    runLdapCommand(QStringLiteral("ldapdelete"), args, {}, QStringLiteral("删除条目"), true);
}

void LdapEntryEditDialog::importLdifFromFile() {
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("导入 LDIF 文件"), quesail::ui::defaultOpenDirectory(this),
        QStringLiteral("LDIF 文件 (*.ldif *.ldf);;所有文件 (*)"));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导入失败"), file.errorString());
        return;
    }
    ldifEditor_->setPlainText(QString::fromUtf8(file.readAll()));
    statusLabel_->setText(quesail::trText(QStringLiteral("已导入 LDIF 文件：%1")).arg(path));
}

void LdapEntryEditDialog::exportLdifToFile() {
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("导出 LDIF 文件"), quesail::ui::defaultSaveFilePath(this, QStringLiteral("entry.ldif")),
        QStringLiteral("LDIF 文件 (*.ldif *.ldf);;所有文件 (*)"));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("导出失败"), file.errorString());
        return;
    }
    file.write(ldifEditor_->toPlainText().toUtf8());
    statusLabel_->setText(quesail::trText(QStringLiteral("已导出 LDIF 文件：%1")).arg(path));
}

void LdapEntryEditDialog::parseLdifIntoTable() {
    const auto entries = quesail::parseLdifEntries(ldifEditor_->toPlainText(), false);
    if (entries.isEmpty()) {
        statusLabel_->setText(QStringLiteral("未在编辑器中解析到有效 LDIF 条目"));
        return;
    }
    loadEntryIntoTable(entries.first());
    tabs_->setCurrentIndex(0);
    statusLabel_->setText(quesail::trText(QStringLiteral("已解析条目：%1")).arg(entries.first().dn));
}

void LdapEntryEditDialog::setBusy(bool busy) {
    busy_ = busy;
    applyBtn_->setEnabled(!busy);
    deleteBtn_->setEnabled(!busy && mode_ == Mode::Edit);
    resetPasswordBtn_->setEnabled(!busy && mode_ == Mode::Edit);
}

void LdapEntryEditDialog::runLdapCommand(const QString &program, const QStringList &baseArgs,
                                         const QByteArray &stdinBytes, const QString &label,
                                         bool emitChangedOnSuccess) {
    if (busy_)
        return;
    QStringList args = baseArgs;
    if (program == QLatin1String("ldapadd"))
        args.removeAll(QStringLiteral("-a"));

    std::shared_ptr<QTemporaryFile> pwFile;
    if (!target_.spec.bindDn.trimmed().isEmpty() && !target_.bindPassword.isEmpty()) {
        pwFile = std::make_shared<QTemporaryFile>();
        pwFile->setAutoRemove(true);
        if (pwFile->open()) {
            pwFile->setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            pwFile->write(target_.bindPassword.toUtf8());
            pwFile->flush();
            pwFile->close();
            args << QStringLiteral("-y") << pwFile->fileName();
        }
    }

    auto *proc = new QProcess(this);
    process_ = proc;
    auto stderrBuf = std::make_shared<QByteArray>();
    setBusy(true);
    statusLabel_->setText(quesail::trText(QStringLiteral("正在执行：%1")).arg(label));

    connect(proc, &QProcess::readyReadStandardError, proc, [proc, stderrBuf] {
        stderrBuf->append(proc->readAllStandardError());
    });
    connect(proc, &QProcess::errorOccurred, this, [this, proc, program](QProcess::ProcessError err) {
        if (err == QProcess::FailedToStart) {
            setBusy(false);
            statusLabel_->setText(quesail::trText(QStringLiteral("无法启动 %1：%2")).arg(program, proc->errorString()));
            if (process_) {
                process_->deleteLater();
                process_.clear();
            }
        }
    });
    connect(proc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this, proc, stderrBuf, label, emitChangedOnSuccess, pwFile](int code, QProcess::ExitStatus) {
                stderrBuf->append(proc->readAllStandardError());
                setBusy(false);
                if (process_) {
                    process_->deleteLater();
                    process_.clear();
                }
                if (code != 0) {
                    const QString err = QString::fromUtf8(*stderrBuf).trimmed();
                    statusLabel_->setText(err.isEmpty()
                                              ? quesail::trText(QStringLiteral("%1 失败（退出码 %2）")).arg(label).arg(code)
                                              : err);
                    quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("%1 失败")).arg(label),
                                                        statusLabel_->text());
                    return;
                }
                statusLabel_->setText(quesail::trText(QStringLiteral("%1 成功")).arg(label));
                if (emitChangedOnSuccess)
                    emit directoryChanged();
            });

    proc->start(program, args);
    if (!stdinBytes.isEmpty() && proc->waitForStarted(3000)) {
        proc->write(stdinBytes);
        proc->closeWriteChannel();
    }
}
