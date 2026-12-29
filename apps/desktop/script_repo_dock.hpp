// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QWidget>

class QLabel;
class QToolButton;
class ScriptRepoSidebar;

class ScriptRepoDock final : public QWidget {
    Q_OBJECT

public:
    explicit ScriptRepoDock(const QString &dataDirectory, QWidget *parent = nullptr);

    ScriptRepoSidebar *scriptRepos() const { return scriptRepos_; }

signals:
    void closeRequested();

protected:
    void changeEvent(QEvent *event) override;

private:
    void refreshTheme();
    void retranslate();

    QLabel *iconLabel_ = nullptr;
    QLabel *titleLabel_ = nullptr;
    QToolButton *closeBtn_ = nullptr;
    ScriptRepoSidebar *scriptRepos_ = nullptr;
};
