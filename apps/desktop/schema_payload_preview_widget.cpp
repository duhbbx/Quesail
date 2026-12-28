// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "schema_payload_preview_widget.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "quick_action_icons.hpp"
#include "schema_payload_dialog.hpp"

#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QPalette>
#include <QPlainTextEdit>
#include <QStyle>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

QColor resolvePreviewColor(const QString &primary, const QString &fallback) {
    QColor c(primary);
    if (!c.isValid())
        c = QColor(fallback);
    return c;
}

} // namespace

SchemaPayloadPreviewWidget::SchemaPayloadPreviewWidget(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("schemaPayloadPreviewWidget"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);

    auto *toolbar = new QWidget(this);
    auto *bar = new QHBoxLayout(toolbar);
    quesail::ui::compactToolbarRow(bar, 0, 0, 0);

    formatSelect_ = new Select(toolbar);
    formatSelect_->setObjectName(QStringLiteral("schemaPreviewFormatSelect"));
    formatSelect_->addItem(quesail::trText(QStringLiteral("自动检测")), int(SchemaPayloadFormat::Auto));
    formatSelect_->addItem(QStringLiteral("Protobuf (Schema)"), int(SchemaPayloadFormat::ProtobufSchema));
    formatSelect_->addItem(quesail::trText(QStringLiteral("Protobuf (原始字段)")), int(SchemaPayloadFormat::ProtobufRaw));
    formatSelect_->addItem(QStringLiteral("Avro (Schema)"), int(SchemaPayloadFormat::AvroSchema));
    formatSelect_->addItem(QStringLiteral("Avro OCF"), int(SchemaPayloadFormat::AvroOcf));
    formatSelect_->addItem(QStringLiteral("CBOR"), int(SchemaPayloadFormat::Cbor));
    formatSelect_->addItem(QStringLiteral("MsgPack"), int(SchemaPayloadFormat::MsgPack));
    formatSelect_->addItem(QStringLiteral("UTF-8 / JSON"), int(SchemaPayloadFormat::Utf8Json));

    schemaSelect_ = new Select(toolbar);
    schemaSelect_->setObjectName(QStringLiteral("schemaPreviewSchemaSelect"));

    statusBadge_ = new QLabel(toolbar);
    statusBadge_->setObjectName(QStringLiteral("muted"));
    statusBadge_->setProperty("i18nSkip", true);
    statusBadge_->setTextFormat(Qt::PlainText);

    manageBtn_ = new Button(quesail::trText(QStringLiteral("管理 Schema")),
                            QStringLiteral("schemaPreviewManageBtn"),
                            QuickActionIcon::Settings, toolbar);

    bar->addWidget(formatSelect_);
    bar->addWidget(schemaSelect_, 1);
    bar->addWidget(statusBadge_);
    bar->addWidget(manageBtn_);
    root->addWidget(toolbar);

    outputEdit_ = new QPlainTextEdit(this);
    outputEdit_->setObjectName(QStringLiteral("schemaPreviewOutput"));
    outputEdit_->setProperty("i18nSkip", true);
    outputEdit_->setReadOnly(true);
    outputEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    root->addWidget(outputEdit_, 1);

    connect(formatSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &SchemaPayloadPreviewWidget::decodeNow);
    connect(schemaSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &SchemaPayloadPreviewWidget::decodeNow);
    connect(manageBtn_, &QToolButton::clicked,
            this, &SchemaPayloadPreviewWidget::openSchemaManager);

    quesail::ui::bindThemeRefresh(this, [this] { refreshTheme(); });
    refreshTheme();
    reloadSchemas();
}

SchemaPayloadPreviewWidget::~SchemaPayloadPreviewWidget() = default;

void SchemaPayloadPreviewWidget::setData(const QByteArray &raw) {
    data_ = raw;
    decodeNow();
}

void SchemaPayloadPreviewWidget::clear() {
    data_.clear();
    outputEdit_->clear();
    statusBadge_->clear();
}

void SchemaPayloadPreviewWidget::setPreferredFormat(SchemaPayloadFormat format) {
    const int idx = formatSelect_->findData(int(format));
    if (idx >= 0)
        formatSelect_->setCurrentIndex(idx);
}

SchemaPayloadFormat SchemaPayloadPreviewWidget::preferredFormat() const {
    return static_cast<SchemaPayloadFormat>(formatSelect_->currentData().toInt());
}

void SchemaPayloadPreviewWidget::reloadSchemas() {
    const QString prev = schemaSelect_->currentData().toString();
    const bool blocked = schemaSelect_->blockSignals(true);
    schemaSelect_->clear();
    schemaSelect_->addItem(quesail::trText(QStringLiteral("自动匹配 Schema")), QString());
    const QVector<SchemaEntry> list = SchemaPayloadRegistry::instance().list();
    int restoreIdx = 0;
    for (int i = 0; i < int(list.size()); ++i) {
        const SchemaEntry &e = list.at(i);
        const QString label = (e.registryId >= 0)
                                  ? QStringLiteral("%1 [#%2]").arg(e.name).arg(e.registryId)
                                  : e.name;
        schemaSelect_->addItem(label, e.name);
        if (!prev.isEmpty() && e.name == prev)
            restoreIdx = i + 1;
    }
    schemaSelect_->setCurrentIndex(restoreIdx);
    schemaSelect_->blockSignals(blocked);
}

void SchemaPayloadPreviewWidget::refreshTheme() {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;
    QPalette pal = outputEdit_->palette();
    pal.setColor(QPalette::Base, resolvePreviewColor(ed.background, c.bgSurface));
    pal.setColor(QPalette::Text, resolvePreviewColor(ed.foreground, c.textPrimary));
    pal.setColor(QPalette::Highlight, resolvePreviewColor(ed.selectionBg, c.accent));
    pal.setColor(QPalette::HighlightedText, resolvePreviewColor(ed.selectionFg, c.textSelected));
    outputEdit_->setPalette(pal);
}

void SchemaPayloadPreviewWidget::decodeNow() {
    if (data_.isEmpty()) {
        outputEdit_->clear();
        statusBadge_->setText(quesail::trText(QStringLiteral("空数据")));
        statusBadge_->setProperty("sqlSeverity", QString());
        return;
    }
    SchemaDecodeRequest req;
    req.format = preferredFormat();
    req.schemaName = schemaSelect_->currentData().toString();
    const SchemaDecodeResult res = decodeBinaryPayloadWithSchema(data_, req);
    if (!res.ok) {
        outputEdit_->clear();
        statusBadge_->setText(res.error);
        statusBadge_->setProperty("sqlSeverity", QStringLiteral("error"));
    } else {
        outputEdit_->setPlainText(res.jsonText);
        QString badge = res.format;
        if (!res.schemaName.isEmpty())
            badge += QStringLiteral(" · ") + res.schemaName;
        if (res.schemaId >= 0)
            badge += QStringLiteral(" (#%1)").arg(res.schemaId);
        if (res.truncated)
            badge += quesail::trText(QStringLiteral(" · 已截断"));
        statusBadge_->setText(badge);
        statusBadge_->setProperty("sqlSeverity", QString());
    }
    if (statusBadge_->style()) {
        statusBadge_->style()->unpolish(statusBadge_);
        statusBadge_->style()->polish(statusBadge_);
    }
}

void SchemaPayloadPreviewWidget::openSchemaManager() {
    SchemaPayloadDialog dlg(this);
    dlg.setSamplePayload(data_);
    dlg.exec();
    reloadSchemas();
    decodeNow();
}

} // namespace quesail::ui
