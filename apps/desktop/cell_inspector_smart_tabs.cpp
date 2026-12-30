// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cell_inspector_smart_tabs.hpp"
#include "components.hpp"
#include "geo_preview_widget.hpp"
#include "theme_style.hpp"
#include "quesail/cell_smart_decode.hpp"
#include "quesail/i18n.hpp"

#include <QClipboard>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QTabWidget>
#include <QVBoxLayout>

namespace quesail::ui {

CellInspectorSmartTabs::CellInspectorSmartTabs(QTabWidget *tabs, QWidget *parent)
    : QObject(parent), tabs_(tabs) {
    if (!tabs_)
        return;

    smartTab_ = new QWidget(tabs_);
    smartTab_->setObjectName(QStringLiteral("cellInspectorSmartTab"));
    auto *smartLayout = new QVBoxLayout(smartTab_);
    smartLayout->setContentsMargins(6, 6, 6, 6);
    smartLayout->setSpacing(6);

    auto *header = new QHBoxLayout;
    header->setContentsMargins(0, 0, 0, 0);
    header->setSpacing(8);
    smartKindLabel_ = new QLabel(smartTab_);
    smartKindLabel_->setObjectName(QStringLiteral("sectionTitle"));
    header->addWidget(smartKindLabel_);

    smartBadgeLabel_ = new QLabel(smartTab_);
    smartBadgeLabel_->setObjectName(QStringLiteral("cellInspectorSmartBadge"));
    smartBadgeLabel_->hide();
    header->addWidget(smartBadgeLabel_);
    header->addStretch(1);

    smartCopyBtn_ = new Button(quesail::trText(QStringLiteral("复制解码结果")),
                               QStringLiteral("cellInspectorCopySmart"), QuickActionIcon::Copy);
    header->addWidget(smartCopyBtn_);
    smartLayout->addLayout(header);

    smartMetaLabel_ = new QLabel(smartTab_);
    smartMetaLabel_->setObjectName(QStringLiteral("muted"));
    smartMetaLabel_->setWordWrap(true);
    smartMetaLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    smartMetaLabel_->setProperty("i18nSkip", true);
    smartLayout->addWidget(smartMetaLabel_);

    smartImageLabel_ = new QLabel(smartTab_);
    smartImageLabel_->setObjectName(QStringLiteral("cellInspectorSmartImage"));
    smartImageLabel_->setAlignment(Qt::AlignCenter);
    smartImageLabel_->setMinimumHeight(80);
    smartImageLabel_->setMaximumHeight(220);
    smartImageLabel_->hide();
    smartLayout->addWidget(smartImageLabel_);

    smartTextEdit_ = new QPlainTextEdit(smartTab_);
    smartTextEdit_->setObjectName(QStringLiteral("cellInspectorSmartText"));
    smartTextEdit_->setReadOnly(true);
    smartTextEdit_->setLineWrapMode(QPlainTextEdit::NoWrap);
    smartTextEdit_->setProperty("i18nSkip", true);
    smartLayout->addWidget(smartTextEdit_, 1);

    smartTabIndex_ = tabs_->addTab(smartTab_, quesail::trText(QStringLiteral("智能解析")));
    tabs_->setTabVisible(smartTabIndex_, false);

    geoWidget_ = new GeoPreviewWidget(tabs_);
    geoTabIndex_ = tabs_->addTab(geoWidget_, quesail::trText(QStringLiteral("地理图形")));
    tabs_->setTabVisible(geoTabIndex_, false);

    connect(smartCopyBtn_, &QToolButton::clicked, this, [this] {
        if (!copyPayload_.isEmpty()) {
            if (auto *cb = QGuiApplication::clipboard())
                cb->setText(copyPayload_);
        }
    });

    bindThemeRefresh(smartTab_, [this] { applyBadgeTone(lastTone_); });
}

void CellInspectorSmartTabs::applyBadgeTone(int tone) {
    lastTone_ = tone;
    if (!smartBadgeLabel_)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    QString bg = c.bgSubtle;
    QString fg = c.textSecondary;
    if (tone == 1) {
        bg = c.badgeDevBg;
        fg = c.badgeDevFg;
    } else if (tone == 2) {
        bg = c.badgeStagingBg;
        fg = c.badgeStagingFg;
    } else if (tone == 3) {
        bg = c.badgeProdBg;
        fg = c.badgeProdFg;
    }
    smartBadgeLabel_->setStyleSheet(
        QStringLiteral("QLabel { background:%1; color:%2; border-radius:2px; padding:1px 7px; font-size:11px; font-weight:600; }")
            .arg(bg, fg));
}

QString CellInspectorSmartTabs::smartSummaryText() const {
    return smartKindLabel_ ? smartKindLabel_->text() : QString{};
}

void CellInspectorSmartTabs::clear() {
    hasSmartDecode_ = false;
    hasGeoPreview_ = false;
    copyPayload_.clear();
    if (smartKindLabel_)
        smartKindLabel_->clear();
    if (smartBadgeLabel_) {
        smartBadgeLabel_->clear();
        smartBadgeLabel_->hide();
    }
    if (smartMetaLabel_)
        smartMetaLabel_->clear();
    if (smartImageLabel_) {
        smartImageLabel_->clear();
        smartImageLabel_->hide();
    }
    if (smartTextEdit_)
        smartTextEdit_->clear();
    if (geoWidget_)
        geoWidget_->clear();
    if (tabs_) {
        if (smartTabIndex_ >= 0)
            tabs_->setTabVisible(smartTabIndex_, false);
        if (geoTabIndex_ >= 0)
            tabs_->setTabVisible(geoTabIndex_, false);
    }
}

void CellInspectorSmartTabs::updateForValue(const QVariant &value, const QString &columnTypeHint) {
    clear();
    if (!tabs_ || !value.isValid() || value.isNull())
        return;

    const auto ts = quesail::decodeSmartTimestamp(value, columnTypeHint);
    if (ts.valid) {
        hasSmartDecode_ = true;
        smartKindLabel_->setText(quesail::trText(QStringLiteral("Unix 时间戳（%1）")).arg(ts.unitLabel));
        smartBadgeLabel_->setText(ts.relativeText);
        smartBadgeLabel_->show();
        applyBadgeTone(0);
        const QString text = quesail::trText(QStringLiteral("本地时间: %1\nUTC ISO:  %2\nRFC 2822: %3\n毫秒时间戳: %4\n原始值:   %5"))
                                 .arg(ts.localIso, ts.utcIso, ts.rfc2822)
                                 .arg(ts.epochMs)
                                 .arg(ts.rawValue);
        smartMetaLabel_->setText(quesail::trText(QStringLiteral("相对时间：%1")).arg(ts.relativeText));
        smartTextEdit_->setPlainText(text);
        smartTextEdit_->show();
        copyPayload_ = ts.utcIso;
        smartCopyBtn_->setEnabled(true);
        tabs_->setTabVisible(smartTabIndex_, true);
        return;
    }

    if (value.userType() != QMetaType::QString)
        return;
    const QString rawText = value.toString();

    const auto jwt = quesail::decodeSmartJwt(rawText);
    if (jwt.valid) {
        hasSmartDecode_ = true;
        smartKindLabel_->setText(quesail::trText(QStringLiteral("JWT 令牌")));
        smartBadgeLabel_->setText(jwt.expirySummary);
        smartBadgeLabel_->show();
        const int tone = jwt.expiryState == quesail::JwtExpiryState::Valid ? 1
                       : jwt.expiryState == quesail::JwtExpiryState::NotYetValid ? 2
                       : jwt.expiryState == quesail::JwtExpiryState::Expired ? 3
                                                                              : 0;
        applyBadgeTone(tone);
        QStringList meta;
        if (!jwt.algorithm.isEmpty())
            meta.append(QStringLiteral("alg=%1").arg(jwt.algorithm));
        if (!jwt.tokenType.isEmpty())
            meta.append(QStringLiteral("typ=%1").arg(jwt.tokenType));
        if (!jwt.issuer.isEmpty())
            meta.append(QStringLiteral("iss=%1").arg(jwt.issuer));
        if (!jwt.subject.isEmpty())
            meta.append(QStringLiteral("sub=%1").arg(jwt.subject));
        if (!jwt.audience.isEmpty())
            meta.append(QStringLiteral("aud=%1").arg(jwt.audience));
        if (!jwt.issuedAtIso.isEmpty())
            meta.append(QStringLiteral("iat=%1").arg(jwt.issuedAtIso));
        if (!jwt.expiresAtIso.isEmpty())
            meta.append(QStringLiteral("exp=%1").arg(jwt.expiresAtIso));
        smartMetaLabel_->setText(meta.join(QStringLiteral("  ·  ")));
        const QString full = QStringLiteral("=== Header ===\n%1\n=== Payload ===\n%2\n=== Signature ===\n%3 bytes")
                                 .arg(jwt.headerJson.trimmed(), jwt.payloadJson.trimmed())
                                 .arg(jwt.signatureBytes);
        smartTextEdit_->setPlainText(full);
        smartTextEdit_->show();
        copyPayload_ = jwt.payloadJson;
        smartCopyBtn_->setEnabled(true);
        tabs_->setTabVisible(smartTabIndex_, true);
        return;
    }

    const auto geo = quesail::parseSmartGeoGeometry(rawText);
    if (geo.valid) {
        hasGeoPreview_ = true;
        geoWidget_->setScene(geo);
        tabs_->setTabVisible(geoTabIndex_, true);
        return;
    }

    const auto b64 = quesail::decodeSmartBase64(rawText);
    if (b64.valid) {
        hasSmartDecode_ = true;
        smartKindLabel_->setText(b64.summary);
        smartBadgeLabel_->setText(b64.mimeType);
        smartBadgeLabel_->show();
        applyBadgeTone(1);
        QStringList meta;
        meta.append(b64.isDataUri ? QStringLiteral("Data URI")
                  : b64.isBase64Url ? QStringLiteral("Base64URL")
                                    : QStringLiteral("Base64"));
        meta.append(quesail::trText(QStringLiteral("%1 字节%2"))
                        .arg(b64.decodedBytes)
                        .arg(b64.truncated ? quesail::trText(QStringLiteral("（已截断）")) : QString{}));
        smartMetaLabel_->setText(meta.join(QStringLiteral(" · ")));

        if (b64.kind == quesail::SmartBase64Kind::Image) {
            QPixmap pix;
            if (pix.loadFromData(b64.rawBytes)) {
                smartImageLabel_->setPixmap(pix.scaled(420, 210, Qt::KeepAspectRatio, Qt::SmoothTransformation));
                smartImageLabel_->show();
            }
            smartTextEdit_->setPlainText(quesail::trText(QStringLiteral("图片类型：%1\n解码体积：%2 字节"))
                                             .arg(b64.mimeType)
                                             .arg(b64.decodedBytes));
            copyPayload_ = rawText;
        } else if (b64.kind == quesail::SmartBase64Kind::Binary) {
            smartImageLabel_->hide();
            smartTextEdit_->setPlainText(QString::fromLatin1(b64.rawBytes.left(512).toHex(' ')));
            copyPayload_ = QString::fromLatin1(b64.rawBytes.toHex());
        } else {
            smartImageLabel_->hide();
            smartTextEdit_->setPlainText(b64.prettyText);
            copyPayload_ = b64.prettyText;
        }
        smartCopyBtn_->setEnabled(!copyPayload_.isEmpty());
        tabs_->setTabVisible(smartTabIndex_, true);
    }
}

} // namespace quesail::ui
