// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "export_paths.hpp"
#include "quesail/result_export.hpp"

#include <QString>

namespace quesail {
struct QueryResult;
enum class DatabaseKind;

namespace ui {
class CheckBox;
class Select;
class TextInput;

struct ResultExportRequest {
    QString path;
    QString selectedFilter;
    ResultExportFormat format = ResultExportFormat::Csv;
    QString tableName;
    QString iotdbDatabase;
    QString iotdbTarget;
    ExportOptions options;
};

class ResultExportDialog final : public Dialog {
    Q_OBJECT
public:
    ResultExportDialog(const QueryResult &result,
                       const ExportContext &context,
                       const QString &purpose,
                       DatabaseKind kind,
                       const QString &defaultTableName,
                       const QString &schema,
                       const QString &filters,
                       const QString &initialFilter,
                       const ExportOptions &initialOptions,
                       QWidget *parent = nullptr);

    ResultExportRequest request() const { return request_; }

protected:
    void accept() override;

private:
    static ResultExportFormat formatFromFilter(const QString &filter);
    static QString suffixFromFilter(const QString &filter);
    void updateFormatUi();
    void updateXlsxCommentHint();
    void browsePath();
    void reloadPresetChoices(const QString &selectName = {});
    void applySelectedPreset();
    void saveCurrentAsPreset();
    void deleteSelectedPreset();

    ExportContext context_;
    DatabaseKind kind_;
    QString schema_;
    QString filters_;
    QString stem_;
    QString lastSuffix_;
    ExportOptions initialOptions_;
    bool hasAnyComments_ = false;
    ResultExportRequest request_;
    QVector<SavedExportPreset> presets_;

    Select *presetSelect_ = nullptr;
    Select *formatSelect_ = nullptr;
    TextInput *pathInput_ = nullptr;
    QWidget *xlsxGroup_ = nullptr;
    Select *xlsxHeaderSelect_ = nullptr;
    QLabel *xlsxCommentHint_ = nullptr;
    TextInput *sheetNameInput_ = nullptr;
    QWidget *csvGroup_ = nullptr;
    TextInput *csvNullInput_ = nullptr;
    QWidget *sqlGroup_ = nullptr;
    QLabel *sqlTableLabel_ = nullptr;
    TextInput *sqlTableInput_ = nullptr;
    CheckBox *minimalQuotingCheck_ = nullptr;
    QWidget *iotdbGroup_ = nullptr;
    TextInput *iotdbDbInput_ = nullptr;
    TextInput *iotdbTargetInput_ = nullptr;
};

} // namespace ui
} // namespace quesail
