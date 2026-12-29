// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QWidget>

class QFrame;
class QLabel;
class QLineEdit;
class QPushButton;

namespace quesail::ui {

/**
 * Fully opaque, theme-aware lock screen panel placed inside MainWindow's central QStackedWidget
 * so workspace content (connections, SQL editors, query results) is completely hidden from
 * screen capture, Alt+Tab/Mission Control thumbnails, and shoulder surfing while locked.
 */
class AppLockOverlay final : public QWidget {
    Q_OBJECT

public:
    explicit AppLockOverlay(QWidget *parent = nullptr);

    void setLockContext(const QString &reasonText,
                        bool pauseMcp,
                        bool showSystemAuth,
                        const QString &systemAuthLabel);
    void setErrorText(const QString &text);
    void setCooldownSeconds(int seconds);
    void clearAndFocus();
    void setSystemAuthBusy(bool busy);
    void refreshTheme();

    QLineEdit *passwordInput() const { return passwordInput_; }
    QPushButton *unlockButton() const { return unlockBtn_; }
    QPushButton *systemAuthButton() const { return systemAuthBtn_; }
    QPushButton *forgotButton() const { return forgotBtn_; }

signals:
    void unlockRequested(const QString &passcode);
    void systemAuthRequested();
    void forgotPasswordRequested();

private:
    void buildUi();
    void applyThemeColors();

    QFrame *card_ = nullptr;
    QLabel *iconLabel_ = nullptr;
    QLabel *titleLabel_ = nullptr;
    QLabel *reasonLabel_ = nullptr;
    QLabel *mcpBadge_ = nullptr;
    QLineEdit *passwordInput_ = nullptr;
    QPushButton *unlockBtn_ = nullptr;
    QPushButton *systemAuthBtn_ = nullptr;
    QLabel *errorLabel_ = nullptr;
    QPushButton *forgotBtn_ = nullptr;
    int cooldownSeconds_ = 0;
};

} // namespace quesail::ui
