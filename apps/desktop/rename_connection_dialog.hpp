// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/database.hpp"
#include <QStringList>

class QLabel;

class RenameConnectionDialog final : public quesail::ui::Dialog {
    Q_OBJECT
public:
    explicit RenameConnectionDialog(const quesail::ConnectionProfile &profile,
                                    const QStringList &otherConnectionNames,
                                    QWidget *parent = nullptr);
    QString connectionName() const;

protected:
    void showEvent(QShowEvent *event) override;

private:
    void updateValidation();

    QString originalName_;
    QStringList otherNames_;
    quesail::ui::TextInput *input_ = nullptr;
    QLabel *errorLabel_ = nullptr;
    quesail::ui::PushButton *confirmButton_ = nullptr;
};
