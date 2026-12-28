// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/schema_payload_codec.hpp"

#include <QDialog>
#include <QString>

class QLabel;
class QListWidget;
class QPlainTextEdit;

namespace quesail::ui {

class Button;
class NumberInput;
class PushButton;
class Select;
class TextInput;

class SchemaPayloadDialog final : public QDialog {
    Q_OBJECT

public:
    explicit SchemaPayloadDialog(QWidget *parent = nullptr);
    ~SchemaPayloadDialog() override;

    void setSamplePayload(const QByteArray &raw);
    void refreshTheme();

private slots:
    void onSchemaSelected(int row);
    void onAddSchema();
    void onImportFile();
    void onRemoveSchema();
    void onSaveCurrent();
    void onFetchRegistry();
    void onRunTestDecode();

private:
    void reloadSchemaList(const QString &selectName = {});
    void populateEditor(const SchemaEntry &entry);
    void clearEditor();
    void setStatus(const QString &text, bool isError = false);
    void applyPaletteFromTheme();

    QListWidget *schemaList_ = nullptr;
    TextInput *nameEdit_ = nullptr;
    Select *formatSelect_ = nullptr;
    NumberInput *registryIdInput_ = nullptr;
    TextInput *subjectEdit_ = nullptr;
    QPlainTextEdit *schemaSourceEdit_ = nullptr;

    Button *addBtn_ = nullptr;
    Button *importBtn_ = nullptr;
    Button *removeBtn_ = nullptr;
    Button *saveBtn_ = nullptr;

    Select *registryKindSelect_ = nullptr;
    TextInput *registryUrlEdit_ = nullptr;
    NumberInput *fetchIdInput_ = nullptr;
    TextInput *fetchSubjectEdit_ = nullptr;
    Button *fetchBtn_ = nullptr;

    Select *testInputModeSelect_ = nullptr;
    Select *testFormatSelect_ = nullptr;
    QPlainTextEdit *testInputEdit_ = nullptr;
    QPlainTextEdit *testOutputEdit_ = nullptr;
    Button *decodeBtn_ = nullptr;

    QLabel *statusLabel_ = nullptr;
    PushButton *closeBtn_ = nullptr;
    bool fetching_ = false;
    bool updatingForm_ = false;
};

} // namespace quesail::ui
