// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/data_generation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/table_design.hpp"

#include <QJsonObject>
#include <QWidget>
#include <functional>
#include <optional>

class QLabel;

namespace quesail::ui {
class Button;
class CheckBox;
class Select;
}

class DataGeneratorTurboBar final : public QWidget {
    Q_OBJECT

public:
    using ExportLoaderHandler = std::function<void()>;

    explicit DataGeneratorTurboBar(QWidget *parent = nullptr);

    void applyToRequest(quesail::GenerationRequest &request) const;
    QJsonObject toJson() const;
    void loadFromJson(const QJsonObject &json);
    void updateForDriver(quesail::DatabaseKind kind);
    void applyThemeStyles();
    void setExportLoaderHandler(ExportLoaderHandler handler);
    QString selectedEngineLabel() const;

    // Opens a clean dialog to export a password-free external bulk loader bundle
    // (CSV + control file + shell script) for high-volume offline loading.
    static void showExportLoaderBundleDialog(QWidget *parent,
                                             const quesail::ConnectionProfile &profile,
                                             const quesail::TableDefinition &table,
                                             const QJsonObject &rules,
                                             const quesail::GenerationRequest &request);

    // Prompts a concise confirmation when a direct write exceeds 1,000,000 rows.
    static bool confirmHighVolumeGeneration(QWidget *parent,
                                            qint64 estimatedRows,
                                            const QString &engineLabel,
                                            bool fastLoadEnabled);

private:
    QLabel *engineLabel_ = nullptr;
    quesail::ui::Select *engineMode_ = nullptr;
    QLabel *workerLabel_ = nullptr;
    quesail::ui::Select *parallelWorkers_ = nullptr;
    quesail::ui::CheckBox *fastLoadCheck_ = nullptr;
    quesail::ui::Button *exportLoaderBtn_ = nullptr;
    ExportLoaderHandler exportHandler_;
};
