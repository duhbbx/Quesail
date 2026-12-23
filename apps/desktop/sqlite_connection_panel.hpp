// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/connection_options.hpp"
#include <QWidget>
#include <functional>

namespace quesail::ui {
class CheckBox;
class NumberInput;
class PushButton;
class Select;
class TextInput;
}

class QPlainTextEdit;

class SqliteConnectionPanel final : public QWidget {
public:
    explicit SqliteConnectionPanel(QWidget *parent = nullptr);

    void load(const quesail::SqliteConnectionOptions &opt);
    void apply(quesail::SqliteConnectionOptions &opt) const;
    bool sqlCipherEnabled() const;
    bool inMemory() const;

    std::function<void()> onChanged;

private:
    void updateCipherVisibility();

    quesail::ui::CheckBox *inMemory_ = nullptr;
    quesail::ui::CheckBox *immutable_ = nullptr;
    quesail::ui::CheckBox *foreignKeys_ = nullptr;
    quesail::ui::NumberInput *busyTimeoutMs_ = nullptr;
    quesail::ui::Select *journalMode_ = nullptr;
    QPlainTextEdit *attachedDbs_ = nullptr;
    QPlainTextEdit *extensions_ = nullptr;

    quesail::ui::CheckBox *sqlCipherEnabled_ = nullptr;
    QWidget *cipherBox_ = nullptr;
    quesail::ui::Select *cipherCompat_ = nullptr;
    quesail::ui::NumberInput *cipherKdfIter_ = nullptr;
    quesail::ui::Select *cipherPageSize_ = nullptr;
    quesail::ui::TextInput *cipherLibraryPath_ = nullptr;
    quesail::ui::PushButton *cipherBrowse_ = nullptr;
};
