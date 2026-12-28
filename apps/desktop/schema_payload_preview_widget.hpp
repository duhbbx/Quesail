// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/schema_payload_codec.hpp"

#include <QByteArray>
#include <QWidget>

class QLabel;
class QPlainTextEdit;

namespace quesail::ui {

class Button;
class Select;

class SchemaPayloadPreviewWidget final : public QWidget {
    Q_OBJECT

public:
    explicit SchemaPayloadPreviewWidget(QWidget *parent = nullptr);
    ~SchemaPayloadPreviewWidget() override;

    void setData(const QByteArray &raw);
    void clear();
    void setPreferredFormat(SchemaPayloadFormat format);
    SchemaPayloadFormat preferredFormat() const;
    void reloadSchemas();

public slots:
    void refreshTheme();

private slots:
    void decodeNow();
    void openSchemaManager();

private:
    QByteArray data_;
    Select *formatSelect_ = nullptr;
    Select *schemaSelect_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    Button *manageBtn_ = nullptr;
    QPlainTextEdit *outputEdit_ = nullptr;
};

} // namespace quesail::ui
