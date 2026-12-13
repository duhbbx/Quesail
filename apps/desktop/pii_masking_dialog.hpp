#pragma once

#include "quesail/pii_masking.hpp"
#include <QDialog>

class QFrame;
class QLabel;
class QStandardItemModel;
class QTableView;

namespace quesail::ui {
class Button;
class CheckBox;
class NumberInput;
class PushButton;
class Select;
class TextInput;
} // namespace quesail::ui

class PiiMaskingDialog final : public QDialog {
    Q_OBJECT

public:
    explicit PiiMaskingDialog(const quesail::PiiMaskingConfig &initial, QWidget *parent = nullptr);
    quesail::PiiMaskingConfig config() const;

private:
    void rebuildTable();
    void updateTableRow(int row);
    void selectRow(int row);
    void loadRuleToEditor(int row);
    void applyEditorToRule();
    void addRule();
    void removeSelectedRule();
    void restoreDefaults();
    void updateLivePreview();
    void updateControlStates();

    quesail::PiiMaskingConfig config_;
    int currentRow_ = -1;
    bool syncing_ = false;

    quesail::ui::CheckBox *masterEnabledCheck_ = nullptr;
    QLabel *masterBadge_ = nullptr;
    quesail::ui::Button *addButton_ = nullptr;
    quesail::ui::Button *removeButton_ = nullptr;
    quesail::ui::Button *restoreDefaultsButton_ = nullptr;
    QTableView *rulesTable_ = nullptr;
    QStandardItemModel *rulesModel_ = nullptr;

    QFrame *editorCard_ = nullptr;
    quesail::ui::TextInput *ruleNameEdit_ = nullptr;
    quesail::ui::Select *ruleKindSelect_ = nullptr;
    quesail::ui::TextInput *columnPatternEdit_ = nullptr;
    quesail::ui::TextInput *valueRegexEdit_ = nullptr;
    quesail::ui::NumberInput *keepPrefixSpin_ = nullptr;
    quesail::ui::NumberInput *keepSuffixSpin_ = nullptr;
    quesail::ui::TextInput *maskCharEdit_ = nullptr;
    quesail::ui::CheckBox *ruleEnabledCheck_ = nullptr;
    QLabel *regexStatusLabel_ = nullptr;

    QFrame *previewCard_ = nullptr;
    quesail::ui::TextInput *previewColumnEdit_ = nullptr;
    quesail::ui::TextInput *previewValueEdit_ = nullptr;
    QLabel *previewBadge_ = nullptr;
    QLabel *previewStatusLabel_ = nullptr;

    quesail::ui::PushButton *cancelButton_ = nullptr;
    quesail::ui::PushButton *saveButton_ = nullptr;
};
