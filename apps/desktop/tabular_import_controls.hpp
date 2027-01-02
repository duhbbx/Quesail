// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/tabular_import.hpp"

#include <QWidget>

class QLabel;

class TabularSourceOptionsBar final : public QWidget {
    Q_OBJECT

public:
    explicit TabularSourceOptionsBar(bool showWriteMode, QWidget *parent = nullptr);

    void setFormatHint(quesail::TabularSourceFormat format);
    void applyOptions(const quesail::TabularSourceOptions &options);
    quesail::TabularSourceOptions currentOptions(quesail::TabularSourceFormat formatHint = quesail::TabularSourceFormat::Auto,
                                                 int sheetIndex = 0) const;
    quesail::TabularWriteMode writeMode() const;
    void setWriteMode(quesail::TabularWriteMode mode);
    bool preferBulkFastPath() const;
    void setPreferBulkFastPath(bool enabled);

signals:
    void optionsChanged();

private:
    bool showWriteMode_ = false;
    quesail::ui::Select *encodingSelect_ = nullptr;
    quesail::ui::NumberInput *headerRowSpin_ = nullptr;
    quesail::ui::NumberInput *dataStartSpin_ = nullptr;
    QWidget *jsonRow_ = nullptr;
    quesail::ui::TextInput *jsonRootEdit_ = nullptr;
    quesail::ui::Select *jsonNestingSelect_ = nullptr;
    quesail::ui::Select *writeModeSelect_ = nullptr;
    quesail::ui::CheckBox *fastPathCheck_ = nullptr;
};

class TabularColumnTransformDialog final : public quesail::ui::Dialog {
    Q_OBJECT

public:
    TabularColumnTransformDialog(const QString &columnName,
                                 const quesail::TabularColumnTransform &initial,
                                 QWidget *parent = nullptr);

    quesail::TabularColumnTransform resultTransform() const;

private:
    quesail::ui::CheckBox *trimCheck_ = nullptr;
    quesail::ui::CheckBox *emptyAsNullCheck_ = nullptr;
    quesail::ui::TextInput *nullTokensEdit_ = nullptr;
    quesail::ui::CheckBox *commaDecimalCheck_ = nullptr;
    quesail::ui::Select *dateFormatSelect_ = nullptr;
    quesail::ui::TextInput *defaultValueEdit_ = nullptr;
    quesail::ui::CheckBox *constantCheck_ = nullptr;
};

namespace quesail::ui {
bool saveTabularImportTemplateFile(QWidget *parent, const quesail::TabularImportTemplate &tpl);
bool loadTabularImportTemplateFile(QWidget *parent, quesail::TabularImportTemplate *outTpl);
QString chooseRejectedRowsCsvPath(QWidget *parent, const QString &defaultBaseName);
} // namespace quesail::ui
