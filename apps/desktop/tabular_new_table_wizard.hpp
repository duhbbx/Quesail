// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/tabular_import.hpp"

#include <QString>

class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QTabWidget;
class QTableWidget;
class QThread;
class TabularSourceOptionsBar;

class TabularNewTableImportDialog final : public quesail::ui::Dialog {
    Q_OBJECT

public:
    TabularNewTableImportDialog(const quesail::ConnectionProfile &profile,
                                const quesail::CatalogNode &scopeNode,
                                const QString &initialFilePath = {},
                                QWidget *parent = nullptr);
    ~TabularNewTableImportDialog() override;

    bool importedAny() const { return importedRows_ > 0; }
    qint64 importedRows() const { return importedRows_; }
    QString createdTableName() const { return createdTableName_; }

private:
    void chooseFile();
    void reloadPreview();
    void populateSchemaTable();
    void populateSheetsTable(const QStringList &sheets);
    void populatePreviewTable();
    void refreshDdlPreview();
    quesail::TabularNewTablePlan currentPlan() const;
    void startImport();
    void stopImport();

    quesail::ConnectionProfile profile_;
    quesail::CatalogNode scopeNode_;
    quesail::ui::TextInput *fileEdit_ = nullptr;
    quesail::ui::TextInput *tableNameEdit_ = nullptr;
    TabularSourceOptionsBar *optionsBar_ = nullptr;
    QTabWidget *tabs_ = nullptr;
    QTableWidget *schemaTable_ = nullptr;
    QTableWidget *sheetsTable_ = nullptr;
    QTableWidget *previewTable_ = nullptr;
    QPlainTextEdit *ddlPreview_ = nullptr;
    QPlainTextEdit *errorLog_ = nullptr;
    QProgressBar *progressBar_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    quesail::ui::Button *startBtn_ = nullptr;
    quesail::ui::Button *stopBtn_ = nullptr;
    quesail::ui::Button *closeBtn_ = nullptr;

    quesail::TabularPreviewResult lastPreview_;
    quesail::Cancellation cancel_;
    QThread *worker_ = nullptr;
    bool updatingSchema_ = false;
    bool importing_ = false;
    qint64 importedRows_ = 0;
    QString createdTableName_;
};
