// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QFrame>

class QLabel;
class QLineEdit;
class QToolButton;
class QWidget;

namespace quesail::ui {

class InlineFindBar final : public QFrame {
    Q_OBJECT
public:
    explicit InlineFindBar(bool allowReplace, QWidget *parent = nullptr);

    void setSelectionScopeSupported(bool supported);
    void setReplaceAllowed(bool allowed);
    void open(bool withReplace, const QString &initialQuery = {});
    void closeBar();
    void repositionIn(const QWidget *host, int rightInset = 12, int topInset = 8);

    QString query() const;
    void setQuery(const QString &text);
    QString replacement() const;
    bool caseSensitive() const;
    bool wholeWord() const;
    bool useRegex() const;
    bool inSelection() const;
    void setInSelection(bool enabled);
    bool replaceVisible() const;

    void setMatchSummary(int currentOneBased, int total, bool capped = false,
                         const QString &overrideStatus = {}, bool error = false);

signals:
    void searchChanged();
    void nextRequested();
    void previousRequested();
    void replaceOneRequested();
    void replaceAllRequested();
    void selectionScopeToggled(bool enabled);
    void opened();
    void closed();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void setReplaceVisible(bool visible);
    void refreshIcons();
    void updateToggleVisuals();
    void applyStatusKind(const QString &kind);

    bool allowReplace_ = false;
    bool replaceVisible_ = false;
    bool selectionScopeSupported_ = true;

    QToolButton *toggleReplaceBtn_ = nullptr;
    QFrame *findInputBox_ = nullptr;
    QLineEdit *findInput_ = nullptr;
    QToolButton *caseBtn_ = nullptr;
    QToolButton *wordBtn_ = nullptr;
    QToolButton *regexBtn_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QToolButton *prevBtn_ = nullptr;
    QToolButton *nextBtn_ = nullptr;
    QToolButton *selectionBtn_ = nullptr;
    QToolButton *closeBtn_ = nullptr;

    QWidget *replaceRow_ = nullptr;
    QLineEdit *replaceInput_ = nullptr;
    QToolButton *replaceOneBtn_ = nullptr;
    QToolButton *replaceAllBtn_ = nullptr;
};

} // namespace quesail::ui
