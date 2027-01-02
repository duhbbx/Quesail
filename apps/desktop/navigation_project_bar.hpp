// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include <QFrame>
#include <QIcon>
#include <QString>
#include <QVector>

namespace quesail::ui {
class Button;
class ToolbarMenu;
} // namespace quesail::ui

QIcon projectBadgeDotIcon(const QString &colorKey, int sizePx = 10);
QString projectBadgeColorDisplayName(const QString &colorKey);

class NavigationProjectBar final : public QFrame {
    Q_OBJECT

public:
    explicit NavigationProjectBar(QWidget *parent = nullptr);

    void setState(const QVector<quesail::ConnectionProject> &projects,
                  const QVector<quesail::ConnectionProfile> &allProfiles,
                  const QString &activeProjectId);
    void refreshTheme();
    void openPopup();

signals:
    void projectSelected(const QString &projectId);
    void createProjectRequested();
    void manageProjectsRequested();
    void openProjectInNewWindowRequested(const QString &projectId);

protected:
    void changeEvent(QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    void rebuildMenu();
    void syncButtonAppearance();

    QVector<quesail::ConnectionProject> projects_;
    QVector<quesail::ConnectionProfile> allProfiles_;
    QString activeProjectId_;
    quesail::ui::Button *switcherBtn_ = nullptr;
    quesail::ui::ToolbarMenu *switcherMenu_ = nullptr;
};
