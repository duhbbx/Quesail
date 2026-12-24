// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/grid_batch_edit.hpp"

#include <QVector>

class QFrame;
class QLabel;
class QStackedWidget;
class QTableWidget;

namespace quesail::ui {

class Select;

class GridBatchEditDialog final : public Dialog {
public:
    GridBatchEditDialog(const QVector<GridBatchCellInput> &cells,
                        DatabaseKind dialect,
                        QWidget *parent = nullptr);

    const GridBatchEditPlan &resultPlan() const { return plan_; }
    GridBatchEditOptions currentOptions() const;
    void refreshPreview();

private:
    void buildOptionsPages();
    void applyDialogTheme();
    void populateDiffTable();
    void onModeChanged(int index);

    QVector<GridBatchCellInput> cells_;
    DatabaseKind dialect_ = DatabaseKind::Unknown;
    int distinctColumnCount_ = 0;
    GridBatchEditPlan plan_;

    QFrame *headerCard_ = nullptr;
    QFrame *optionsCard_ = nullptr;
    QFrame *previewCard_ = nullptr;
    QLabel *summaryBadge_ = nullptr;
    QLabel *previewMetaLabel_ = nullptr;
    QLabel *errorLabel_ = nullptr;

    Select *modeSelect_ = nullptr;
    QStackedWidget *optionsStack_ = nullptr;

    TextInput *literalInput_ = nullptr;
    TextInput *findInput_ = nullptr;
    TextInput *replaceInput_ = nullptr;
    CheckBox *regexCheck_ = nullptr;
    CheckBox *caseSensitiveCheck_ = nullptr;
    TextInput *prefixInput_ = nullptr;
    TextInput *suffixInput_ = nullptr;
    Select *caseSelect_ = nullptr;
    DecimalInput *numStartInput_ = nullptr;
    DecimalInput *numStepInput_ = nullptr;
    CheckBox *numIntegerCheck_ = nullptr;
    TextInput *dateStartInput_ = nullptr;
    NumberInput *dateStepInput_ = nullptr;
    Select *dateUnitSelect_ = nullptr;
    CheckBox *utcCheck_ = nullptr;

    QTableWidget *diffTable_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;
    PushButton *applyButton_ = nullptr;
    PushButton *cancelButton_ = nullptr;
};

} // namespace quesail::ui
