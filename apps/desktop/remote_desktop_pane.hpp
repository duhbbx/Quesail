// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include <QWidget>

class QLabel;
class QPlainTextEdit;

namespace quesail::ui {

class RemoteDesktopPane final : public QWidget {
    Q_OBJECT
public:
    explicit RemoteDesktopPane(const quesail::ConnectionProfile &profile, QWidget *parent = nullptr);

private:
    void probe();
    void exportRdpFile();

    quesail::ConnectionProfile profile_;
    QLabel *statusLabel_ = nullptr;
    QPlainTextEdit *previewEdit_ = nullptr;
};

} // namespace quesail::ui
