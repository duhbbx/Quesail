// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/duckdb_ops.hpp"
#include "quesail/types.hpp"

#include <QDialog>
#include <QVector>
#include <atomic>
#include <functional>

namespace quesail::ui {
class CheckBox;
class NumberInput;
class PushButton;
class Select;
class TextInput;
}

class QLabel;
class QPlainTextEdit;
class QTabWidget;
class QTableWidget;

class DuckDbToolsDialog final : public QDialog {
public:
    explicit DuckDbToolsDialog(quesail::ConnectionProfile profile, QWidget *parent = nullptr);
    ~DuckDbToolsDialog() override;

private:
    void buildUi();
    void setBusy(bool busy, const QString &statusText = {});
    void appendLog(const QString &text);
    void runTask(const QString &label, std::function<QString(const quesail::Cancellation &)> work);
    void loadSettings();
    void refreshExtensionsTable();
    void applyExtensionFilter();
    void runExtensionAction(quesail::DuckDbExtensionAction act, const QString &label, const QString &overrideName = {}, const QString &overrideRepo = {});
    void refreshSecretsTable();

    quesail::ConnectionProfile profile_;
    quesail::Cancellation cancel_;
    std::atomic<bool> running_{false};

    QTabWidget *tabs_ = nullptr;

    // Tab 1: 运行与维护
    QLabel *summaryLabel_ = nullptr;
    quesail::ui::TextInput *memoryLimit_ = nullptr;
    quesail::ui::NumberInput *threads_ = nullptr;
    quesail::ui::TextInput *tempDir_ = nullptr;
    quesail::ui::CheckBox *preserveOrder_ = nullptr;
    quesail::ui::Select *exportFormat_ = nullptr;
    quesail::ui::Select *exportCompression_ = nullptr;
    quesail::ui::TextInput *exportDir_ = nullptr;
    quesail::ui::TextInput *importDir_ = nullptr;
    quesail::ui::TextInput *compactPath_ = nullptr;

    // Tab 2: 扩展与云凭据
    quesail::ui::TextInput *extFilterEdit_ = nullptr;
    quesail::ui::Select *extStatusFilter_ = nullptr;
    QTableWidget *extTable_ = nullptr;
    QVector<quesail::DuckDbExtensionInfo> cachedExtensions_;
    quesail::ui::TextInput *extName_ = nullptr;
    quesail::ui::Select *extRepo_ = nullptr;
    QTableWidget *secretTable_ = nullptr;
    quesail::ui::TextInput *secretName_ = nullptr;
    quesail::ui::TextInput *secretEndpoint_ = nullptr;
    quesail::ui::TextInput *secretRegion_ = nullptr;
    quesail::ui::TextInput *secretKeyId_ = nullptr;
    quesail::ui::TextInput *secretAccessKey_ = nullptr;
    quesail::ui::CheckBox *secretUseSsl_ = nullptr;
    quesail::ui::CheckBox *secretPathStyle_ = nullptr;
    quesail::ui::CheckBox *secretPersistent_ = nullptr;
    bool extTabLoaded_ = false;

    // Tab 3: 存储与 Parquet
    quesail::ui::TextInput *parquetSchema_ = nullptr;
    quesail::ui::TextInput *parquetTable_ = nullptr;
    quesail::ui::Select *parquetCompression_ = nullptr;
    quesail::ui::TextInput *parquetDest_ = nullptr;
    quesail::ui::TextInput *importFile_ = nullptr;
    quesail::ui::CheckBox *importReplace_ = nullptr;
    quesail::ui::TextInput *attachAlias_ = nullptr;
    quesail::ui::TextInput *attachTarget_ = nullptr;
    quesail::ui::Select *attachType_ = nullptr;
    quesail::ui::CheckBox *attachReadOnly_ = nullptr;

    // Tab 4: 实测计划
    quesail::ui::TextInput *explainSql_ = nullptr;
    quesail::ui::CheckBox *explainJson_ = nullptr;

    // Tab 5: 湖仓分析
    quesail::ui::Select *lakeFormat_ = nullptr;
    quesail::ui::TextInput *lakePath_ = nullptr;
    quesail::ui::Select *lakeIcebergMode_ = nullptr;
    quesail::ui::NumberInput *lakeSnapshotId_ = nullptr;
    quesail::ui::NumberInput *lakeLimit_ = nullptr;

    QPlainTextEdit *output_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    quesail::ui::PushButton *cancelBtn_ = nullptr;
    quesail::ui::PushButton *closeBtn_ = nullptr;
};
