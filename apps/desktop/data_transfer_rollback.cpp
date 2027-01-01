// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_transfer_internal.hpp"
#include "quesail/i18n.hpp"
#include "quesail/migration_rollback.hpp"

#include <QDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QPointer>
#include <QSaveFile>
#include <QThread>
#include <QVBoxLayout>

void DataTransferPane::installRollbackMigrationButton(QHBoxLayout *row, QWidget *parent) {
    if (!row || rollbackMigrationButton_)
        return;
    rollbackMigrationButton_ = new quesail::ui::Button(
        QStringLiteral("一键回滚"),
        QStringLiteral("transferRollbackMigration"),
        quesail::ui::QuickActionIcon::Refresh,
        parent);
    rollbackMigrationButton_->setToolTip(
        QStringLiteral("按逆依赖顺序预览并回滚本次迁移新建的目标对象"));
    row->addWidget(rollbackMigrationButton_);
    connect(rollbackMigrationButton_, &QToolButton::clicked,
            this, &DataTransferPane::rollbackMigrationResults);
}

void DataTransferPane::rollbackMigrationResults() {
    const auto dstOpt = lastTargetProfile_ ? lastTargetProfile_ : findProfile(currentProfileId(Side::Target));
    if (!dstOpt.has_value()) {
        quesail::ui::MessageDialog::information(
            this, QStringLiteral("一键回滚"),
            QStringLiteral("当前没有可用的目标连接信息。"));
        return;
    }

    auto rbPlan = quesail::buildMigrationRollbackPlan(*dstOpt, currentPlan_, lastReport_, false);
    if (rbPlan.items.isEmpty()) {
        quesail::ui::MessageDialog::information(
            this, QStringLiteral("一键回滚"),
            QStringLiteral("当前迁移报告中没有可回滚的新建对象。"));
        return;
    }

    const QString previewSql = quesail::exportMigrationRollbackSql(rbPlan);
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("一键回滚预览"));
    dialog.resize(760, 480);

    auto *layout = new QVBoxLayout(&dialog);
    auto *summary = new QLabel(
        quesail::trText(QStringLiteral("将按逆依赖顺序删除以下 %1 个目标对象，执行后不可恢复。建议先导出回滚 SQL 留存："))
            .arg(int(rbPlan.items.size())),
        &dialog);
    summary->setWordWrap(true);
    layout->addWidget(summary);

    auto *editor = new SqlEditor(&dialog);
    editor->setReadOnly(true);
    editor->setPlainText(previewSql);
    layout->addWidget(editor, 1);

    auto *btnRow = new QHBoxLayout();
    btnRow->addStretch(1);
    auto *exportBtn = new quesail::ui::Button(
        QStringLiteral("导出回滚 SQL"), QStringLiteral("rollbackExportSql"),
        quesail::ui::QuickActionIcon::Export, &dialog);
    auto *cancelBtn = new quesail::ui::Button(
        QStringLiteral("取消"), QStringLiteral("rollbackCancel"), &dialog);
    auto *execBtn = new quesail::ui::Button(
        QStringLiteral("执行一键回滚"), QStringLiteral("rollbackExecute"),
        quesail::ui::QuickActionIcon::Run, &dialog);
    btnRow->addWidget(exportBtn);
    btnRow->addWidget(cancelBtn);
    btnRow->addWidget(execBtn);
    layout->addLayout(btnRow);

    connect(cancelBtn, &QToolButton::clicked, &dialog, &QDialog::reject);
    connect(exportBtn, &QToolButton::clicked, &dialog, [&] {
        const auto ctx = quesail::ui::exportContext(*dstOpt, dstOpt->database, selectedTargetSchema());
        const QString path = quesail::ui::chooseExportFile(
            &dialog, QStringLiteral("导出回滚 SQL"), ctx,
            QStringLiteral("迁移回滚脚本"), QStringLiteral("SQL 脚本 (*.sql)"));
        if (path.isEmpty())
            return;
        QSaveFile file(path);
        const QByteArray bytes = previewSql.toUtf8();
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
            quesail::ui::MessageDialog::warning(&dialog, QStringLiteral("导出失败"), file.errorString());
            return;
        }
        quesail::ui::MessageDialog::information(
            &dialog, QStringLiteral("导出成功"),
            quesail::trText(QStringLiteral("回滚 SQL 已导出至：\n%1")).arg(path));
    });
    connect(execBtn, &QToolButton::clicked, &dialog, &QDialog::accept);

    if (dialog.exec() != QDialog::Accepted)
        return;

    const quesail::ConnectionProfile targetCopy = *dstOpt;
    const auto cancelToken = quesail::cancellation();
    if (rollbackMigrationButton_)
        rollbackMigrationButton_->setEnabled(false);

    QPointer<DataTransferPane> self(this);
    auto *thread = QThread::create([self, targetCopy, rbPlan, cancelToken]() mutable {
        quesail::MigrationRollbackReport report;
        try {
            report = quesail::executeMigrationRollback(targetCopy, rbPlan, cancelToken);
        } catch (const std::exception &ex) {
            report.succeeded = false;
            report.summary = QString::fromUtf8(ex.what());
        } catch (...) {
            report.succeeded = false;
            report.summary = QStringLiteral("Unknown error");
        }
        if (!self)
            return;
        QMetaObject::invokeMethod(self.data(), [self, report]() {
            if (!self)
                return;
            if (self->rollbackMigrationButton_)
                self->rollbackMigrationButton_->setEnabled(true);
            quesail::ui::MessageDialog::information(
                self.data(),
                report.succeeded ? QStringLiteral("一键回滚完成") : QStringLiteral("一键回滚存在失败"),
                report.summary);
        }, Qt::QueuedConnection);
    });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}
