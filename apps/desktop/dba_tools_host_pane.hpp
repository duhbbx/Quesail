// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include "workspace_pane.hpp"

#include <QJsonObject>
#include <QPointer>
#include <QString>
#include <functional>

class MainWindow;
class QDialog;
class QEvent;
class QWidget;

namespace quesail::ui {

class DbaToolsHostPane final : public WorkspacePane {
    Q_OBJECT

public:
    DbaToolsHostPane(const ConnectionProfile &profile,
                     const QString &toolKey,
                     const std::function<QDialog *(QWidget *)> &factory,
                     QWidget *parent = nullptr);

    QString toolKey() const { return toolKey_; }
    QString connectionKey() const { return connectionKey_; }
    DatabaseKind driver() const { return driver_; }
    QDialog *embeddedDialog() const { return embedded_.data(); }

    bool selectPageByObjectName(const QString &pageObjectName);
    QJsonObject sessionState() const override;

signals:
    void closeTabRequested();

protected:
    bool eventFilter(QObject *obj, QEvent *event) override;

private:
    QString toolKey_;
    QString connectionKey_;
    DatabaseKind driver_ = DatabaseKind::Unknown;
    QPointer<QDialog> embedded_;
};

void openDbaToolsHostPane(MainWindow *window,
                          const ConnectionProfile &profile,
                          const QString &toolKey,
                          const QString &tabTitle,
                          const std::function<QDialog *(QWidget *)> &factory,
                          const QString &initialPageObjectName = {});

} // namespace quesail::ui
