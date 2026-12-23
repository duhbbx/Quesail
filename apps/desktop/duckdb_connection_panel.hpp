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
class TextInput;
}

class QPlainTextEdit;

class DuckDbConnectionPanel final : public QWidget {
public:
    explicit DuckDbConnectionPanel(QWidget *parent = nullptr);

    void load(const quesail::DuckDbConnectionOptions &opt);
    void apply(quesail::DuckDbConnectionOptions &opt) const;
    bool inMemory() const;
    bool motherDuck() const;
    bool encrypted() const;

    std::function<void()> onChanged;

private:
    quesail::ui::CheckBox *inMemory_ = nullptr;
    quesail::ui::CheckBox *motherDuck_ = nullptr;
    quesail::ui::CheckBox *encrypted_ = nullptr;
    quesail::ui::TextInput *memoryLimit_ = nullptr;
    quesail::ui::NumberInput *threads_ = nullptr;
    quesail::ui::TextInput *tempDirectory_ = nullptr;
    quesail::ui::PushButton *tempDirBrowse_ = nullptr;
    quesail::ui::CheckBox *preserveInsertionOrder_ = nullptr;
    quesail::ui::CheckBox *autoLoadExtensions_ = nullptr;
    quesail::ui::CheckBox *autoInstallExtensions_ = nullptr;
    quesail::ui::CheckBox *allowUnsignedExtensions_ = nullptr;
    QPlainTextEdit *preloadExtensions_ = nullptr;
    QPlainTextEdit *attachedDbs_ = nullptr;
};
