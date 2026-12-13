#pragma once

#include "quesail/keymap_presets.hpp"

#include <QDialog>
#include <QVector>

class QLabel;
class QSortFilterProxyModel;
class QTableView;

namespace quesail::ui {
class Button;
class PushButton;
class Select;
class TextInput;
} // namespace quesail::ui

class KeymapDialog final : public QDialog {
    Q_OBJECT

public:
    explicit KeymapDialog(const quesail::KeymapProfile &initial, QWidget *parent = nullptr);
    ~KeymapDialog() override;

    quesail::KeymapProfile profile() const;

private:
    class BindingsModel;
    class ShortcutDelegate;

    void onPresetChanged(int index);
    void onBindingEdited();
    void clearSelectedShortcut();
    void resetToBuiltinPreset();
    void importJson();
    void exportJson();
    void refreshConflictIndicators();
    void syncPresetSelector();

    quesail::KeymapProfile profile_;

    quesail::ui::Select *presetSelect_ = nullptr;
    quesail::ui::TextInput *filterInput_ = nullptr;
    QLabel *conflictBadge_ = nullptr;
    QLabel *conflictDetailLabel_ = nullptr;

    QTableView *tableView_ = nullptr;
    BindingsModel *model_ = nullptr;
    QSortFilterProxyModel *proxyModel_ = nullptr;

    quesail::ui::Button *importButton_ = nullptr;
    quesail::ui::Button *exportButton_ = nullptr;
    quesail::ui::Button *clearShortcutButton_ = nullptr;
    quesail::ui::Button *resetPresetButton_ = nullptr;
    quesail::ui::PushButton *okButton_ = nullptr;
    quesail::ui::PushButton *cancelButton_ = nullptr;
};
