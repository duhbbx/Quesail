// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/sql_live_templates.hpp"

#include <QVector>

class QPlainTextEdit;
class QTableWidget;
class QTabWidget;
class QTreeWidget;
class QTreeWidgetItem;
class SqlEditor;

namespace quesail::ui {

class Button;
class CheckBox;
class PushButton;
class Select;
class TextInput;

class LiveTemplateManagerDialog final : public Dialog {
    Q_OBJECT

public:
    explicit LiveTemplateManagerDialog(QWidget *parent = nullptr);

private:
    void populateScopeOptions(Select *combo, bool includeAllAndCustomFilter);
    void reloadTemplateList();
    void refreshTreeFilter();
    void loadSelectedIntoEditor();
    void syncEditorDialectFromScope();
    void updateLivePreview();
    void insertPlaceholder(const QString &token);
    void addNewTemplate();
    void duplicateCurrentTemplate();
    void saveCurrentTemplate();
    void deleteOrResetCurrentTemplate();
    void onItemCheckChanged(QTreeWidgetItem *item, int column);
    void importTemplates();
    void exportTemplates();
    void resetAllDefaults();
    void populatePostfixTable();
    int currentTemplateIndex() const;
    void applyThemeStyles();

    QVector<quesail::SqlLiveTemplate> templates_;
    QVector<quesail::SqlLiveTemplate> builtIns_;
    QVector<quesail::SqlLiveTemplate> customOverrides_;

    QTabWidget *tabs_ = nullptr;
    TextInput *searchInput_ = nullptr;
    Select *scopeFilterSelect_ = nullptr;
    Button *importBtn_ = nullptr;
    Button *exportBtn_ = nullptr;
    Button *resetAllBtn_ = nullptr;

    QTreeWidget *tplList_ = nullptr;
    Button *addBtn_ = nullptr;
    Button *dupBtn_ = nullptr;
    Button *deleteBtn_ = nullptr;

    TextInput *triggerInput_ = nullptr;
    Select *scopeSelect_ = nullptr;
    Select *triggerKeySelect_ = nullptr;
    CheckBox *enabledCheck_ = nullptr;
    CheckBox *stmtStartCheck_ = nullptr;
    CheckBox *completionAfterCheck_ = nullptr;
    TextInput *descInput_ = nullptr;
    SqlEditor *bodyEditor_ = nullptr;
    QPlainTextEdit *previewEdit_ = nullptr;
    PushButton *saveBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
    QTableWidget *postfixTable_ = nullptr;

    bool loadingSelection_ = false;
    bool updatingChecks_ = false;
};

} // namespace quesail::ui
