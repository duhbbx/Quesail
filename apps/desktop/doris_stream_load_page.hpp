// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/doris_stream_load.hpp"
#include "quesail/types.hpp"

#include <QWidget>
#include <functional>

namespace quesail::ui {

class CheckBox;
class DecimalInput;
class NumberInput;
class PushButton;
class Select;
class TextInput;

class DorisStreamLoadPage final : public QWidget {
public:
    explicit DorisStreamLoadPage(const ConnectionProfile &profile,
                                 std::function<void(const DorisStreamLoadRequest &)> onPreviewCurl,
                                 std::function<void(const DorisStreamLoadRequest &)> onExecute,
                                 QWidget *parent = nullptr);

    DorisStreamLoadRequest buildRequest() const;
    void setTarget(const QString &dbName, const QString &tableName, const QString &filePath = {});
    void setBusy(bool busy);

private:
    ConnectionProfile profile_;
    std::function<void(const DorisStreamLoadRequest &)> onPreviewCurl_;
    std::function<void(const DorisStreamLoadRequest &)> onExecute_;

    NumberInput *portSpin_ = nullptr;
    CheckBox *httpsCheck_ = nullptr;
    TextInput *dbInput_ = nullptr;
    TextInput *tableInput_ = nullptr;
    TextInput *fileInput_ = nullptr;
    PushButton *browseBtn_ = nullptr;
    Select *formatSelect_ = nullptr;
    TextInput *separatorInput_ = nullptr;
    TextInput *lineDelimInput_ = nullptr;
    TextInput *labelInput_ = nullptr;
    TextInput *columnsInput_ = nullptr;
    CheckBox *strictCheck_ = nullptr;
    DecimalInput *maxFilterSpin_ = nullptr;
    NumberInput *timeoutSpin_ = nullptr;
    PushButton *previewBtn_ = nullptr;
    PushButton *executeBtn_ = nullptr;
};

} // namespace quesail::ui
