// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include <QWidget>

class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;

namespace quesail::ui {

class ApiClientPane final : public QWidget {
    Q_OBJECT
public:
    explicit ApiClientPane(const quesail::ConnectionProfile &profile, QWidget *parent = nullptr);

private:
    void sendRequest();

    quesail::ConnectionProfile profile_;
    QComboBox *methodCombo_ = nullptr;
    QLineEdit *urlEdit_ = nullptr;
    QPlainTextEdit *bodyEdit_ = nullptr;
    QPlainTextEdit *responseEdit_ = nullptr;
    QLabel *statusLabel_ = nullptr;
};

} // namespace quesail::ui
