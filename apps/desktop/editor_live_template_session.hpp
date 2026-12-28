// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/sql_live_templates.hpp"

#include <QObject>
#include <QPointer>
#include <QVector>
#include <functional>

class QPlainTextEdit;
class QTableWidget;
class QTabWidget;
class QTreeWidget;

namespace quesail::ui {

class Button;
class MultiLineInput;
class PushButton;
class TextInput;

/**
 * Installs Live Template & Postfix expansion with multi-tab-stop navigation and
 * live mirrored edits onto any QPlainTextEdit / SqlEditor without growing editor.cpp.
 */
class SqlLiveTemplateController final : public QObject {
    Q_OBJECT

public:
    static SqlLiveTemplateController *install(
        QPlainTextEdit *editor,
        std::function<quesail::DatabaseKind()> dialectProvider);
    static SqlLiveTemplateController *forEditor(const QPlainTextEdit *editor);

    bool tryExpandAtCursor();
    bool advanceTabStop(bool forward = true);
    void endSession(bool jumpToEnd = false);

    bool isSessionActive() const { return active_; }
    int activeGroupIndex() const { return activeGroupIdx_; }
    int groupCount() const { return groups_.size(); }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    SqlLiveTemplateController(QPlainTextEdit *editor,
                              std::function<quesail::DatabaseKind()> dialectProvider);
    void selectActiveGroup();
    void onContentsChange(int position, int charsRemoved, int charsAdded);
    void updateHighlights();
    bool completionPopupVisible() const;

    struct LiveSpan {
        int start = 0;
        int length = 0;
    };
    struct LiveGroup {
        int index = 0;
        QVector<LiveSpan> spans;
    };

    QPointer<QPlainTextEdit> editor_;
    std::function<quesail::DatabaseKind()> dialectProvider_;
    QVector<LiveGroup> groups_;
    int activeGroupIdx_ = -1;
    int endOffset_ = 0;
    bool active_ = false;
    bool mutating_ = false;
};

class LiveTemplateManagerDialog final : public Dialog {
    Q_OBJECT

public:
    explicit LiveTemplateManagerDialog(QWidget *parent = nullptr);

private:
    void reloadTemplateList();
    void loadSelectedIntoEditor();
    void addNewTemplate();
    void saveCurrentTemplate();
    void deleteCurrentTemplate();
    void populatePostfixTable();

    QVector<quesail::SqlLiveTemplate> templates_;
    QTabWidget *tabs_ = nullptr;
    QTreeWidget *tplList_ = nullptr;
    TextInput *triggerInput_ = nullptr;
    TextInput *descInput_ = nullptr;
    MultiLineInput *bodyInput_ = nullptr;
    Button *addBtn_ = nullptr;
    Button *deleteBtn_ = nullptr;
    PushButton *saveBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
    QTableWidget *postfixTable_ = nullptr;
};

} // namespace quesail::ui
