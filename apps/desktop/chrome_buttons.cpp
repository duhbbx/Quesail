#include "chrome_buttons.hpp"
#include "connector_brand_badges.hpp"
#include "select.hpp"

#include "quesail/ui_theme.hpp"
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDynamicPropertyChangeEvent>
#include <QFile>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScreen>
#include <QStyle>
#include <QStyleOptionToolButton>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QVBoxLayout>

namespace quesail::ui {

bool placeEditorHint(QWidget *hint, const QRect &caret, int gap) {
    auto *screen = QGuiApplication::screenAt(caret.center());
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    if (!screen)
        return false;
    const auto available = screen->availableGeometry().adjusted(8, 8, -8, -8);
    const int below = qMax(0, available.bottom() - caret.bottom() - gap);
    const int above = qMax(0, caret.top() - gap - available.top());
    const bool down = below >= hint->height() || below >= above;
    const int room = down ? below : above;
    if (room < 28) {
        hint->hide();
        return false;
    }
    hint->resize(qMin(hint->width(), available.width()), qMin(hint->height(), room));
    const int x = qBound(available.left(), caret.left(), qMax(available.left(), available.right() - hint->width() + 1));
    const int y = down ? caret.bottom() + gap + 1 : caret.top() - gap - hint->height();
    hint->move(x, y);
    return true;
}

DiagnosticCard::DiagnosticCard(QWidget *owner) : PopupSurface(owner, Qt::Tool | Qt::WindowDoesNotAcceptFocus) {
    setObjectName("sqlDiagnosticCard");
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_ShowWithoutActivating);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(15, 12, 15, 11);
    layout->setSpacing(7);
    title_ = new QLabel(this);
    title_->setObjectName("diagnosticCardTitle");
    subtitle_ = new QLabel(this);
    subtitle_->setObjectName("diagnosticCardSubtitle");
    subtitle_->setWordWrap(true);
    subtitle_->setProperty("i18nSkip", true);
    meta_ = new QLabel(this);
    meta_->setObjectName("diagnosticCardMeta");
    meta_->setWordWrap(true);
    meta_->setProperty("i18nSkip", true);
    tableFrame_ = new QFrame(this);
    tableFrame_->setObjectName("diagnosticCardTable");
    tableLayout_ = new QGridLayout(tableFrame_);
    tableLayout_->setContentsMargins(0, 0, 0, 0);
    tableLayout_->setHorizontalSpacing(0);
    tableLayout_->setVerticalSpacing(0);
    body_ = new QLabel(this);
    body_->setObjectName("diagnosticCardBody");
    body_->setWordWrap(true);
    footer_ = new QLabel(this);
    footer_->setObjectName("diagnosticCardFooter");
    footer_->setWordWrap(true);
    for (auto *label : {title_, subtitle_, meta_}) {
        label->setTextFormat(Qt::PlainText);
        layout->addWidget(label);
    }
    subtitle_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    meta_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    subtitle_->hide();
    meta_->hide();
    layout->addWidget(tableFrame_);
    tableFrame_->hide();
    for (auto *label : {body_, footer_}) {
        label->setTextFormat(Qt::PlainText);
        layout->addWidget(label);
    }
    body_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    fixBar_ = new QWidget(this);
    fixBar_->setObjectName("diagnosticQuickFixBar");
    fixLayout_ = new QHBoxLayout(fixBar_);
    fixLayout_->setContentsMargins(0, 0, 0, 0);
    fixLayout_->setSpacing(6);
    fixBar_->hide();
    layout->addWidget(fixBar_);
    auto *copy = new QPushButton("复制详情", this);
    copy->setObjectName("copySqlDiagnostic");
    copy->setFocusPolicy(Qt::NoFocus);
    auto *actionsRow = new QHBoxLayout();
    actionsRow->setContentsMargins(0, 0, 0, 0);
    locateBtn_ = new QToolButton(this); locateBtn_->setObjectName("locateSqlObject"); locateBtn_->setIcon(quickActionIcon(QuickActionIcon::Locate)); locateBtn_->setIconSize(QSize(14, 14)); locateBtn_->setAutoRaise(true); locateBtn_->setFocusPolicy(Qt::NoFocus); locateBtn_->setCursor(Qt::PointingHandCursor); locateBtn_->setToolTip(quesail::trText(QStringLiteral("在左侧导航中定位"))); locateBtn_->hide();
    connect(locateBtn_, &QToolButton::clicked, this, [this] { auto cb = locateCallback_; hide(); if (cb) cb(); });
    actionsRow->addWidget(locateBtn_); actionsRow->addStretch(1); actionsRow->addWidget(copy); layout->addLayout(actionsRow);
    connect(copy, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(fullMessage_); });
    applyCardTheme();
    expiry_.setSingleShot(true);
    connect(&expiry_, &QTimer::timeout, this, &QWidget::hide);
}

void DiagnosticCard::clearTableLayout() {
    if (!tableLayout_)
        return;
    while (QLayoutItem *item = tableLayout_->takeAt(0)) {
        if (QWidget *w = item->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete item;
    }
}

void DiagnosticCard::clearFixBar() {
    if (!fixBar_ || !fixLayout_)
        return;
    while (QLayoutItem *item = fixLayout_->takeAt(0)) {
        if (QWidget *w = item->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete item;
    }
    fixBar_->hide();
}

void DiagnosticCard::applyCardTheme() {
    if (locateBtn_) locateBtn_->setIcon(quickActionIcon(QuickActionIcon::Locate));
    const auto &c = activeThemeSpec().colors;
    const QString sig = c.textPrimary + QLatin1Char('|') + c.textSecondary + QLatin1Char('|') +
                        c.textMuted + QLatin1Char('|') + c.bgSubtle + QLatin1Char('|') +
                        c.borderSubtle + QLatin1Char('|') + c.accent;
    if (appliedThemeSig_ == sig)
        return;
    appliedThemeSig_ = sig;
    setStyleSheet(QStringLiteral(
                      "QLabel{background:transparent;border:0;color:%1;font-size:12px;}"
                      "QLabel#diagnosticCardTitle{font-size:13px;font-weight:600;}"
                      "QLabel#diagnosticCardSubtitle{color:%2;font-size:12px;}"
                      "QLabel#diagnosticCardMeta{color:%6;font-size:11px;font-weight:600;}"
                      "QLabel#diagnosticCardFooter{color:%3;font-size:11px;}"
                      "QFrame#diagnosticCardTable{background:transparent;border:1px solid %5;border-radius:2px;}"
                      "QLabel[tableHeader=\"true\"]{background:%4;color:%2;font-size:11px;font-weight:600;padding:5px 10px;border:0;border-bottom:1px solid %5;}"
                      "QLabel[tableHeaderFirst=\"true\"]{border-top-left-radius:4px;}"
                      "QLabel[tableHeaderLast=\"true\"]{border-top-right-radius:4px;}"
                      "QLabel[tableCell=\"true\"]{background:transparent;border:0;border-bottom:1px solid %5;padding:4px 10px;font-size:11px;}"
                      "QLabel[tableCellLastRow=\"true\"]{background:transparent;border:0;border-bottom:1px solid transparent;padding:4px 10px;font-size:11px;}"
                      "QWidget[tablePkCell=\"true\"]{background:transparent;border:0;border-bottom:1px solid %5;padding:0px;}"
                      "QWidget[tablePkCellLastRow=\"true\"]{background:transparent;border:0;border-bottom:1px solid transparent;padding:0px;}"
                      "QLabel[tableCellMuted=\"true\"]{color:%2;}"
                      "QLabel[tableCellPk=\"true\"]{color:%1;font-weight:600;padding:0px;border:0;font-size:11px;}"
                      "QLabel[tablePkBadge=\"true\"]{color:%6;border:1px solid %6;border-radius:3px;padding:0px 4px;font-size:10px;font-weight:600;}")
                      .arg(c.textPrimary, c.textSecondary, c.textMuted, c.bgSubtle, c.borderSubtle, c.accent));
}

void DiagnosticCard::present(const QString &title, const QString &body, const QString &footer, bool error, const QRect &caret,
                             const QVector<QPair<QString, std::function<void()>>> &fixes, std::function<void()> onLocate) {
    applyCardTheme(); locateCallback_ = std::move(onLocate); if (locateBtn_) locateBtn_->setVisible(bool(locateCallback_));
    const auto &c = activeThemeSpec().colors;
    const QString titleColor = error ? c.danger : c.warning;
    title_->setProperty("i18nSkip", false);
    title_->setText((error ? QString::fromUtf8("●  ") : QString::fromUtf8("ℹ  ")) + title);
    if (appliedTitleColor_ != titleColor) {
        appliedTitleColor_ = titleColor;
        title_->setStyleSheet(QStringLiteral("color:%1").arg(titleColor));
    }
    subtitle_->clear();
    subtitle_->hide();
    meta_->clear();
    meta_->hide();
    clearTableLayout();
    tableFrame_->hide();
    fullMessage_ = body.left(32768);
    body_->setText(body.size() <= 1600 ? body : body.left(1600) + "…");
    body_->show();
    footer_->setText(footer);
    footer_->show();
    clearFixBar();
    if (fixBar_ && fixLayout_) {
        const int maxFixes = qMin(fixes.size(), 3);
        for (int i = 0; i < maxFixes; ++i) {
            auto *btn = new QPushButton(fixes.at(i).first, fixBar_);
            btn->setFocusPolicy(Qt::NoFocus);
            btn->setProperty("i18nSkip", true);
            const auto cb = fixes.at(i).second;
            connect(btn, &QPushButton::clicked, this, [this, cb] {
                hide();
                if (cb) cb();
            });
            fixLayout_->addWidget(btn);
        }
        fixLayout_->addStretch(1);
        fixBar_->setVisible(maxFixes > 0);
    }
    auto *screen = QGuiApplication::screenAt(caret.center());
    const int width = qMax(160, qMin(440, screen ? screen->availableGeometry().width() - 32 : 440));
    setFixedWidth(width);
    adjustSize();
    if (placeEditorHint(this, caret, 10)) {
        show();
        expiry_.start(12000);
    }
}

void DiagnosticCard::presentObject(const ObjectPreview &preview, const QRect &caret) {
    applyCardTheme(); locateCallback_ = preview.onLocate; if (locateBtn_) locateBtn_->setVisible(bool(locateCallback_));
    const auto &c = activeThemeSpec().colors;
    title_->setProperty("i18nSkip", true);
    title_->setText(preview.title);
    if (appliedTitleColor_ != c.textPrimary) {
        appliedTitleColor_ = c.textPrimary;
        title_->setStyleSheet(QStringLiteral("color:%1").arg(c.textPrimary));
    }
    subtitle_->setText(preview.comment);
    subtitle_->setVisible(!preview.comment.isEmpty());
    if (!preview.metaLine.isEmpty()) {
        meta_->setText(preview.metaLine);
        meta_->show();
    } else if (!preview.primaryKey.isEmpty()) {
        meta_->setText(quesail::trText(QStringLiteral("主键")) + QStringLiteral("：") +
                       preview.primaryKey.join(QStringLiteral(", ")));
        meta_->show();
    } else {
        meta_->clear();
        meta_->hide();
    }
    clearTableLayout();
    if (!preview.columns.isEmpty()) {
        const QString headers[3] = {
            quesail::trText(QStringLiteral("字段名")),
            quesail::trText(QStringLiteral("类型")),
            quesail::trText(QStringLiteral("注释"))
        };
        for (int colIdx = 0; colIdx < 3; ++colIdx) {
            auto *hdr = new QLabel(headers[colIdx], tableFrame_);
            hdr->setTextFormat(Qt::PlainText);
            hdr->setIndent(0);
            hdr->setMargin(0);
            hdr->setProperty("tableHeader", true);
            if (colIdx == 0)
                hdr->setProperty("tableHeaderFirst", true);
            else if (colIdx == 2)
                hdr->setProperty("tableHeaderLast", true);
            hdr->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            tableLayout_->addWidget(hdr, 0, colIdx);
        }
        const int rowCount = preview.columns.size();
        for (int i = 0; i < rowCount; ++i) {
            const auto &col = preview.columns.at(i);
            const bool isLast = (i + 1 == rowCount);
            const char *rowProp = isLast ? "tableCellLastRow" : "tableCell";
            const char *pkRowProp = isLast ? "tablePkCellLastRow" : "tablePkCell";
            if (col.primaryKey) {
                auto *cell = new QWidget(tableFrame_);
                cell->setAttribute(Qt::WA_StyledBackground, true);
                cell->setProperty(pkRowProp, true);
                auto *rowLayout = new QHBoxLayout(cell);
                rowLayout->setContentsMargins(10, 4, 10, 4);
                rowLayout->setSpacing(5);
                auto *nameLbl = new QLabel(col.name, cell);
                nameLbl->setTextFormat(Qt::PlainText);
                nameLbl->setIndent(0);
                nameLbl->setMargin(0);
                nameLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
                nameLbl->setProperty("i18nSkip", true);
                nameLbl->setProperty("tableCellPk", true);
                auto *pkBadge = new QLabel(QStringLiteral("PK"), cell);
                pkBadge->setTextFormat(Qt::PlainText);
                pkBadge->setIndent(0);
                pkBadge->setMargin(0);
                pkBadge->setProperty("i18nSkip", true);
                pkBadge->setProperty("tablePkBadge", true);
                rowLayout->addWidget(nameLbl);
                rowLayout->addWidget(pkBadge);
                rowLayout->addStretch(1);
                tableLayout_->addWidget(cell, i + 1, 0);
            } else {
                auto *nameLbl = new QLabel(col.name, tableFrame_);
                nameLbl->setTextFormat(Qt::PlainText);
                nameLbl->setIndent(0);
                nameLbl->setMargin(0);
                nameLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
                nameLbl->setProperty("i18nSkip", true);
                nameLbl->setProperty(rowProp, true);
                nameLbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
                tableLayout_->addWidget(nameLbl, i + 1, 0);
            }
            auto *typeLbl = new QLabel(col.type.isEmpty() ? QStringLiteral("-") : col.type, tableFrame_);
            typeLbl->setTextFormat(Qt::PlainText);
            typeLbl->setIndent(0);
            typeLbl->setMargin(0);
            typeLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
            typeLbl->setProperty("i18nSkip", true);
            typeLbl->setProperty(rowProp, true);
            typeLbl->setProperty("tableCellMuted", true);
            typeLbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            tableLayout_->addWidget(typeLbl, i + 1, 1);

            auto *commentLbl = new QLabel(col.comment, tableFrame_);
            commentLbl->setTextFormat(Qt::PlainText);
            commentLbl->setIndent(0);
            commentLbl->setMargin(0);
            commentLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
            commentLbl->setWordWrap(true);
            commentLbl->setProperty("i18nSkip", true);
            commentLbl->setProperty(rowProp, true);
            commentLbl->setProperty("tableCellMuted", true);
            commentLbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            tableLayout_->addWidget(commentLbl, i + 1, 2);
        }
        tableLayout_->setColumnStretch(0, 0);
        tableLayout_->setColumnStretch(1, 0);
        tableLayout_->setColumnStretch(2, 1);
        tableFrame_->show();
    } else {
        tableFrame_->hide();
    }
    fullMessage_ = preview.copyText.left(32768);
    body_->setText(preview.body.size() <= 1600 ? preview.body : preview.body.left(1600) + QChar(0x2026));
    body_->setVisible(!preview.body.isEmpty());
    footer_->setText(preview.footer);
    footer_->setVisible(!preview.footer.isEmpty());
    clearFixBar();
    auto *screen = QGuiApplication::screenAt(caret.center());
    const int maxW = preview.columns.isEmpty() ? 460 : 560;
    const int width = qMax(260, qMin(maxW, screen ? screen->availableGeometry().width() - 32 : maxW));
    setFixedWidth(width);
    adjustSize();
    if (placeEditorHint(this, caret, 10)) {
        show();
        expiry_.start(12000);
    }
}

void DiagnosticCard::leaveEditor() {
    if (isVisible() && !underMouse())
        expiry_.start(450);
}

bool DiagnosticCard::event(QEvent *event) {
    if (event->type() == QEvent::Enter)
        expiry_.stop();
    if (event->type() == QEvent::Leave)
        expiry_.start(450);
    return QFrame::event(event);
}

void DiagnosticCard::changeEvent(QEvent *event) {
    PopupSurface::changeEvent(event);
    if (event && (event->type() == QEvent::ApplicationPaletteChange ||
                  event->type() == QEvent::PaletteChange)) {
        applyCardTheme();
        update();
    }
}

QIcon databaseIcon(quesail::DatabaseKind kind) {
    using K = quesail::DatabaseKind;
    if (kind == K::Ssh)
        return quickActionIcon(QuickActionIcon::Terminal);
    auto artwork = quesail::databaseKindKey(kind);
    switch (kind) {
    case K::CustomJdbc:
        artwork = "jdbcx";
        break;
    case K::CustomMySql:
        artwork = "mysql";
        break;
    case K::IvorySql:
    case K::CustomPostgres:
        artwork = "postgres";
        break;
    case K::Doltgres:
        artwork = "dolt";
        break;
    case K::PolarDbX:
    case K::PolarDbXStandard:
        artwork = "polardb";
        break;
    case K::HsqlDb:
    case K::Derby:
        artwork = "jdbcx";
        break;
    case K::H2Legacy:
        artwork = "h2";
        break;
    case K::DatabricksSql:
        artwork = "databricks";
        break;
    case K::SapHana:
        artwork = "saphana";
        break;
    case K::Kylin:
        artwork = "apache-kylin";
        break;
    case K::GBase8a:
    case K::GBase8s:
    case K::GBase8c:
        artwork = "gbase";
        break;
    case K::XuguDb:
        artwork = "xugu";
        break;
    case K::Inceptor:
        artwork = "transwarp-inceptor";
        break;
    case K::ArgoDb:
        artwork = "hive";
        break;
    case K::InfluxDb3:
        artwork = "influxdb";
        break;
    case K::Cache:
        artwork = "iris";
        break;
    case K::SparkSql:
        artwork = "spark-logo";
        break;
    case K::Ignite2:
    case K::Ignite3:
        artwork = "apache-ignite";
        break;
    case K::NebulaGraph:
        artwork = "nebula";
        break;
    case K::SpannerPostgres:
        artwork = "spanner";
        break;
    case K::PrestoSql:
        artwork = "presto";
        break;
    case K::EtcdV2:
        artwork = "etcd";
        break;
    case K::PolarDbMySql:
    case K::PolarDbPostgres:
        artwork = "polardb";
        break;
    case K::OceanBaseOracle:
        artwork = "oceanbase";
        break;
    case K::Dameng:
        artwork = "dm";
        break;
    default:
        break;
    }
    const auto resource = ":/database-icons/" + artwork + ".png";
    if (QFile::exists(resource))
        return QIcon(resource);

    QColor color;
    QString label;
    switch (kind) {
    case K::MySQL:
        color = QColor("#388db3"); // theme-allow: database brand icon fallback
        label = "M";
        break;
    case K::MariaDB:
        color = QColor("#86634b"); // theme-allow: database brand icon fallback
        label = "m";
        break;
    case K::PostgreSQL:
        color = QColor("#426c97"); // theme-allow: database brand icon fallback
        label = "P";
        break;
    case K::Oracle:
        color = QColor("#cf5553"); // theme-allow: database brand icon fallback
        label = "O";
        break;
    case K::SQLServer:
        color = QColor("#9c5b63"); // theme-allow: database brand icon fallback
        label = "T";
        break;
    case K::SQLite:
        color = QColor("#459bb9"); // theme-allow: database brand icon fallback
        label = "S";
        break;
    case K::Dameng:
        color = QColor("#287e81"); // theme-allow: database brand icon fallback
        label = "DM";
        break;
    case K::TiDB:
        color = QColor("#986346"); // theme-allow: database brand icon fallback
        label = "Ti";
        break;
    case K::OceanBaseOracle:
    case K::OceanBase:
        color = QColor("#7469ad"); // theme-allow: database brand icon fallback
        label = "B";
        break;
    case K::AliyunOss:
        color = QColor("#e67e22"); // theme-allow: database brand icon fallback
        label = "OSS";
        break;
    case K::AliyunTair:
        color = QColor("#ff6a00"); // theme-allow: database brand icon fallback
        label = "Tair";
        break;
    case K::TencentCos:
        color = QColor("#1f80d8"); // theme-allow: database brand icon fallback
        label = "COS";
        break;
    case K::AmazonS3:
        color = QColor("#c86428"); // theme-allow: database brand icon fallback
        label = "S3";
        break;
    case K::QiniuKodo:
        color = QColor("#0096c7"); // theme-allow: database brand icon fallback
        label = "QN";
        break;
    case K::MinIo:
        color = QColor("#c72e49"); // theme-allow: database brand icon fallback
        label = "MinIO";
        break;
    case K::RustFs:
        color = QColor("#b7410e"); // theme-allow: database brand icon fallback
        label = "RFS";
        break;
    case K::CephRgw:
        color = QColor("#ef5c55"); // theme-allow: database brand icon fallback
        label = "CEPH";
        break;
    case K::HuaweiObs:
        color = QColor("#cf0a2c"); // theme-allow: database brand icon fallback
        label = "OBS";
        break;
    case K::CloudflareR2:
        color = QColor("#f38020"); // theme-allow: database brand icon fallback
        label = "R2";
        break;
    case K::CustomS3:
        color = QColor("#4a6fa5"); // theme-allow: database brand icon fallback
        label = "S3+";
        break;
    case K::WebDav:
        color = QColor("#2d7d9a"); // theme-allow: database brand icon fallback
        label = "DAV";
        break;
    case K::Telnet:
        color = QColor("#5d7085"); // theme-allow: database brand icon fallback
        label = "TEL";
        break;
    case K::SerialPort:
        color = QColor("#3c8d7a"); // theme-allow: database brand icon fallback
        label = "COM";
        break;
    case K::TcpSocket:
        color = QColor("#5468b5"); // theme-allow: database brand icon fallback
        label = "TCP";
        break;
    case K::Kubernetes:
        color = QColor("#326ce5"); // theme-allow: database brand icon fallback
        label = "K8s";
        break;
    case K::Ldap:
        color = QColor("#7a59a8"); // theme-allow: database brand icon fallback
        label = "DIR";
        break;
    default:
        if (const auto b = extendedConnectorBrandBadge(kind)) { color = QColor(b->colorHex); label = b->label; }
        else { color = QColor("#748491"); label = "?"; } // theme-allow: database brand icon fallback
        break;
    }
    QPixmap pixmap(64, 64);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.scale(2, 2);
    p.setPen(QPen(color.darker(120), 1));
    p.setBrush(color.lighter(155));
    p.drawRect(QRectF(5, 8, 22, 17));
    p.drawEllipse(QRectF(5, 20, 22, 9));
    p.setBrush(color);
    p.drawEllipse(QRectF(5, 4, 22, 10));
    p.setPen(color.darker(170));
    p.setFont(QFont("Arial", 11, QFont::Bold));
    p.drawText(QRectF(5, 11, 22, 17), Qt::AlignCenter, label);
    return QIcon(pixmap);
}

QIcon connectionListIcon(quesail::DatabaseKind kind) {
    static QHash<int, QIcon> icons;
    const auto key = static_cast<int>(kind);
    const auto existing = icons.constFind(key);
    if (existing != icons.cend())
        return existing.value();
    const auto artwork = databaseIcon(kind).pixmap(128, 128);
    const int margin = qMin(artwork.width(), artwork.height()) / 16;
    const QIcon icon(artwork.copy(artwork.rect().adjusted(margin, margin, -margin, -margin)));
    icons.insert(key, icon);
    return icon;
}

QSize EnlargedItemIconDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const {
    QSize sz = QStyledItemDelegate::sizeHint(option, index);
    if (targetIconTextGap() >= 0 && !index.data(Qt::DecorationRole).isNull())
        sz.setWidth(sz.width() + 4);
    return sz;
}

void EnlargedItemIconDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const {
    QStyleOptionViewItem item(option);
    initStyleOption(&item, index);
    const auto *style = item.widget ? item.widget->style() : QApplication::style();
    const auto decoration = style->subElementRect(QStyle::SE_ItemViewItemDecoration, &item, item.widget);
    if (item.icon.isNull() || decoration.isEmpty()) {
        paintItemContents(painter, *style, item, index);
        return;
    }
    if (const int targetGap = targetIconTextGap(); targetGap >= 0) {
        const auto rawText = style->subElementRect(QStyle::SE_ItemViewItemText, &item, item.widget);
        if (!rawText.isEmpty()) {
            const int textMargin = style->pixelMetric(QStyle::PM_FocusFrameHMargin, &item, item.widget) + 1;
            const int rawGap = (item.direction == Qt::RightToLeft)
                ? (decoration.left() - (rawText.right() + 1 - textMargin))
                : ((rawText.left() + textMargin) - (decoration.right() + 1));
            const int delta = targetGap - rawGap;
            item.decorationSize.setWidth(qMax(4, item.decorationSize.width() + delta));
        }
    }
    const auto text = style->subElementRect(QStyle::SE_ItemViewItemText, &item, item.widget);
    const auto artwork = artworkForPainting(item, index);
    static const QIcon emptyIcon = [] {
        QPixmap pixmap(64, 64);
        pixmap.fill(Qt::transparent);
        return QIcon(pixmap);
    }();
    item.icon = emptyIcon;
    paintItemContents(painter, *style, item, index);

    auto clip = item.rect;
    if (!item.text.isEmpty() && !text.isEmpty()) {
        if (decoration.right() < text.left())
            clip.setRight(text.left() - 1);
        else if (decoration.left() > text.right())
            clip.setLeft(text.right() + 1);
    }
    const auto mode = !(item.state & QStyle::State_Enabled)   ? QIcon::Disabled
                      : (item.state & QStyle::State_Selected) ? QIcon::Selected
                                                              : QIcon::Normal;
    const auto state = item.state & QStyle::State_Open ? QIcon::On : QIcon::Off;
    painter->save();
    painter->setClipRect(clip, Qt::IntersectClip);
    artwork.paint(painter, artworkRect(decoration), Qt::AlignCenter, mode, state);
    painter->restore();
}

QIcon decorateIconWithHealthBadge(const QIcon &baseIcon,
                                  quesail::CatalogObjectHealth health,
                                  const quesail::ThemeSpec &themeSpec) {
    if (baseIcon.isNull() || health == quesail::CatalogObjectHealth::Normal)
        return baseIcon;
    constexpr int kLogical = 32;
    constexpr qreal kDpr = 2.0;
    QPixmap canvas(int(kLogical * kDpr), int(kLogical * kDpr));
    canvas.setDevicePixelRatio(kDpr);
    canvas.fill(Qt::transparent);

    QPainter painter(&canvas);
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    baseIcon.paint(&painter, QRect(0, 0, kLogical, kLogical), Qt::AlignCenter, QIcon::Normal, QIcon::Off);

    const QColor badgeFill = health == quesail::CatalogObjectHealth::Invalid
        ? QColor(themeSpec.colors.danger)
        : QColor(themeSpec.colors.warning);
    const QColor haloColor(themeSpec.colors.bgSurface);
    const QColor optLight(themeSpec.colors.menuPopupSelectedFg);
    const QColor optDark(themeSpec.colors.textPrimary);
    const QColor glyphColor =
        quesail::computeWcagContrastRatio(optLight, badgeFill) >=
                quesail::computeWcagContrastRatio(optDark, badgeFill)
            ? optLight
            : optDark;

    const QPointF center(22.5, 22.5);
    constexpr qreal radius = 8.4;
    painter.setPen(QPen(haloColor, 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(badgeFill);
    painter.drawEllipse(center, radius, radius);

    painter.setPen(QPen(glyphColor, 2.6, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(QPointF(center.x(), center.y() - 4.7), QPointF(center.x(), center.y() + 0.9));
    painter.setPen(Qt::NoPen);
    painter.setBrush(glyphColor);
    painter.drawEllipse(QPointF(center.x(), center.y() + 4.0), 1.55, 1.55);
    return QIcon(canvas);
}

QIcon objectIcon(const QString &kind, bool expandable) {
    using Icon = QuickActionIcon;
    static const QHash<QString, Icon> glyphs{{"connection", Icon::Plug},
                                             {"database", Icon::Database},
                                             {"schema", Icon::Folder},
                                             {"table", Icon::Tables},
                                             {"tables", Icon::Tables},
                                             {"newTable", Icon::NewTable},
                                             {"alterTable", Icon::EditTable},
                                             {"view", Icon::Views},
                                             {"views", Icon::Views},
                                             {"materializedView", Icon::Views},
                                             {"materializedViews", Icon::Views},
                                             {"function", Icon::Functions},
                                             {"functions", Icon::Functions},
                                             {"procedure", Icon::Procedures},
                                             {"procedures", Icon::Procedures},
                                             {"query", Icon::Query},
                                             {"refresh", Icon::Refresh},
                                             {"column", Icon::Columns},
                                             {"index", Icon::Key},
                                             {"indexes", Icon::Key},
                                             {"primaryKey", Icon::Key},
                                             {"uniqueKey", Icon::Key},
                                             {"redisKey", Icon::Key},
                                             {"redisKeys", Icon::Key},
                                             {"keys", Icon::Key},
                                             {"foreignKey", Icon::Link},
                                             {"foreignKeys", Icon::Link},
                                             {"check", Icon::Check},
                                             {"checks", Icon::Check},
                                             {"trigger", Icon::Triggers},
                                             {"triggers", Icon::Triggers},
                                             {"columns", Icon::Columns},
                                             {"parameter", Icon::Settings},
                                             {"parameters", Icon::Settings},
                                             {"package", Icon::Functions},
                                             {"packages", Icon::Functions},
                                             {"packageSpec", Icon::Functions},
                                             {"packageBody", Icon::Procedures},
                                             {"sequence", Icon::Sequence},
                                             {"sequences", Icon::Sequence},
                                             {"type", Icon::Type},
                                             {"types", Icon::Type},
                                             {"querySnippets", Icon::Query},
                                             {"querySnippet", Icon::Document},
                                             {"snippetGroup", Icon::Folder},
                                             {"tableGroup", Icon::Folder},
                                             {"users", Icon::Users},
                                             {"events", Icon::Events},
                                             {"event", Icon::Events},
                                             {"mongoCollection", Icon::Tables},
                                             {"mongoCollections", Icon::Tables},
                                             {"searchIndexes", Icon::Tables},
                                             {"searchIndex", Icon::Tables},
                                             {"searchAliases", Icon::Link},
                                             {"searchAlias", Icon::Link},
                                             {"searchTemplates", Icon::Document},
                                             {"searchTemplate", Icon::Document},
                                             {"constraints", Icon::Check},
                                             {"vectorDatabase", Icon::Database},
                                             {"vectorCollection", Icon::Tables},
                                             {"vectorField", Icon::Columns},
                                             {"vectorIndex", Icon::Key},
                                             {"vectorPartition", Icon::Folder},
                                             {"vectorAlias", Icon::Link},
                                             {"vectorTenant", Icon::Users},
                                             {"vectorPropertyIndex", Icon::Key},
                                             {"hivePartition", Icon::Tables},
                                             {"hivePartitions", Icon::Tables},
                                             {"tdChildren", Icon::Tables},
                                             {"tdStables", Icon::Tables},
                                             {"iotdbDevice", Icon::Network},
                                             {"iotdbDevices", Icon::Network},
                                             {"iotdbMeasurements", Icon::Bi},
                                             {"neoLabel", Icon::Network},
                                             {"neoLabels", Icon::Network},
                                             {"neoType", Icon::Link},
                                             {"neoTypes", Icon::Link},
                                             {"nebulaSpace", Icon::Network},
                                             {"nebulaTag", Icon::Network},
                                             {"nebulaTags", Icon::Network},
                                             {"nebulaEdge", Icon::Link},
                                             {"nebulaEdges", Icon::Link},
                                             {"etcdDirectory", Icon::Folder},
                                             {"etcdKey", Icon::Key},
                                             {"etcdKeys", Icon::Key},
                                             {"consulKeys", Icon::Key},
                                             {"consulKey", Icon::Key},
                                             {"consulPrefix", Icon::Folder},
                                             {"nacosNamespaces", Icon::Folder},
                                             {"nacosNamespace", Icon::Folder},
                                             {"nacosConfig", Icon::Document},
                                             {"consulAcl", Icon::Protection},
                                             {"consulToken", Icon::Key},
                                             {"consulTokens", Icon::Key},
                                             {"consulRole", Icon::Users},
                                             {"consulRoles", Icon::Users},
                                             {"consulPolicy", Icon::Document},
                                             {"consulPolicies", Icon::Document},
                                             {"etcdStatus", Icon::Bi},
                                             {"zooNode", Icon::Network},
                                             {"zooStatus", Icon::Bi},
                                             {"nativeWireInfo", Icon::Plug},
                                             {"httpServiceInfo", Icon::Info},
                                             {"kafkaBrokers", Icon::Network},
                                             {"kafkaGroup", Icon::Users},
                                             {"kafkaGroups", Icon::Users},
                                             {"kafkaPartition", Icon::Tables},
                                             {"kafkaTopic", Icon::Message},
                                             {"kafkaTopics", Icon::Message},
                                             {"pulsarTenants", Icon::Users},
                                             {"pulsarTenant", Icon::Users},
                                             {"pulsarNamespace", Icon::Folder},
                                             {"pulsarTopic", Icon::Message},
                                             {"pulsarTopics", Icon::Message},
                                             {"pulsarPartitions", Icon::Tables},
                                             {"pulsarPartition", Icon::Tables},
                                             {"pulsarSubscriptions", Icon::Users},
                                             {"pulsarSubscription", Icon::Users},
                                             {"rocketQueue", Icon::Message},
                                             {"rabbitConsumers", Icon::Users},
                                             {"rocketBrokers", Icon::Network},
                                             {"rocketGroup", Icon::Users},
                                             {"rocketGroups", Icon::Users},
                                             {"rocketTopic", Icon::Message},
                                             {"rocketTopics", Icon::Message},
                                             {"rocketQueues", Icon::Sequence},
                                             {"rocketOffsets", Icon::Sequence},
                                             {"salesforceObjects", Icon::Tables},
                                             {"salesforceObject", Icon::Tables},
                                             {"salesforceField", Icon::Columns},
                                             {"mqttTopics", Icon::Message},
                                             {"mqttTopic", Icon::Message},
                                             {"pubSubTopic", Icon::Message},
                                             {"pubSubSubscription", Icon::Message},
                                             {"serviceBusQueue", Icon::Message},
                                             {"sqsQueue", Icon::Message},
                                             {"artemisQueue", Icon::Message},
                                             {"artemisAddress", Icon::Message},
                                             {"natsInfo", Icon::Info},
                                             {"natsStream", Icon::Message},
                                             {"natsConsumer", Icon::Message},
                                             {"rabbitQueue", Icon::Message},
                                             {"rabbitQueues", Icon::Message},
                                             {"rabbitBindings", Icon::Link},
                                             {"rabbitExchange", Icon::Compare},
                                             {"rabbitExchanges", Icon::Compare},
                                             {"rabbitOverview", Icon::Bi},
                                             {"rabbitVhost", Icon::Network},
                                             {"rabbitVhosts", Icon::Network},
                                             {"ssh_terminal", Icon::Terminal},
                                             {"ssh_sftp", Icon::Folder},
                                             {"ssh_forwards", Icon::Network},
                                             {"ssh_processes", Icon::Bi},
                                             {"ssh_monitor", Icon::Bi},
                                             {"ssh_systemd", Icon::Settings},
                                             {"ssh_nginx", Icon::Document},
                                             {"ssh_docker", Icon::Tables},
                                             {"ssh_frp", Icon::Link},
                                             {"ssh_dns", Icon::Network},
                                             {"ssh_firewall", Icon::Protection},
                                             {"ssh_python", Icon::Functions},
                                             {"ssh_updates", Icon::Refresh},
                                             {"ssh_file_search", Icon::Search},
                                             {"storage_bucket", Icon::Folder},
                                             {"k8s_namespace", Icon::Folder},
                                             {"k8s_resource_kind", Icon::Tables},
                                             {"ldap_entry", Icon::Users}};
    const auto glyph = glyphs.constFind(kind);
    return quickActionIcon(glyph != glyphs.cend() ? *glyph : expandable ? Icon::Folder : Icon::Document, false);
}

void setActionIcon(QAction *action, QuickActionIcon icon) {
    action->setIcon(quickActionIcon(icon, false));
    action->setIconVisibleInMenu(true);
}

QMenu *addIconMenu(QMenu &menu, QuickActionIcon icon, const QString &title) {
    auto *submenu = menu.addMenu(quesail::trText(title));
    submenu->menuAction()->setProperty("i18nKey", title);
    setActionIcon(submenu->menuAction(), icon);
    return submenu;
}

QString translateErrorText(const QString &text) {
    if (text.isEmpty())
        return text;
    const QString direct = quesail::trText(text);
    if (direct != text)
        return direct;
    const auto translateLine = [](const QString &line) -> QString {
        if (line.isEmpty())
            return line;
        const QString translated = quesail::trText(line);
        if (translated != line)
            return translated;
        // Pack keys for appended status lines (e.g. "\n本次修改已回滚。") start with a leading newline.
        const QString prefixedKey = QLatin1Char('\n') + line;
        const QString prefixed = quesail::trText(prefixedKey);
        if (prefixed != prefixedKey)
            return prefixed.startsWith(QLatin1Char('\n')) ? prefixed.mid(1) : prefixed;
        return line;
    };
    if (!text.contains(QLatin1Char('\n')))
        return translateLine(text);
    QStringList lines = text.split(QLatin1Char('\n'));
    for (QString &line : lines)
        line = translateLine(line);
    return lines.join(QLatin1Char('\n'));
}

void setTextMenuIcons(QMenu &menu) {
    using Icon = QuickActionIcon;
    struct StandardTextAction {
        Icon icon;
        const char *i18nKey;
    };
    static const QHash<QString, StandardTextAction> actions{
        {"edit-undo", {Icon::Undo, "撤销"}},
        {"edit-redo", {Icon::Redo, "重做"}},
        {"edit-cut", {Icon::Cut, "剪切"}},
        {"edit-copy", {Icon::Copy, "复制"}},
        {"edit-paste", {Icon::Paste, "粘贴"}},
        {"edit-delete", {Icon::Remove, "删除"}},
        {"select-all", {Icon::SelectAll, "全选"}},
        {"edit-select-all", {Icon::SelectAll, "全选"}},
    };
    for (auto *action : menu.actions()) {
        const auto it = actions.constFind(action->objectName());
        if (it == actions.cend())
            continue;
        setActionIcon(action, it->icon);
        const QString key = QString::fromUtf8(it->i18nKey);
        const QString existingText = action->text();
        const int tabPos = existingText.indexOf(QLatin1Char('\t'));
        const QString shortcutSuffix = tabPos >= 0 ? existingText.mid(tabPos) : QString{};
        action->setProperty("i18nKey", key);
        action->setText(quesail::trText(key) + shortcutSuffix);
    }
}

void setButtonIcon(QToolButton *button, QuickActionIcon icon, const QColor &foreground) {
    button->setProperty("_qActionIcon", int(icon));
    button->setProperty("_qActionIconExplicitFg", foreground.isValid());
    const bool inv = button->property("primary").toBool() || button->property("destructive").toBool() || button->objectName() == QLatin1String("runQuery");
    button->setIcon(quickActionIcon(icon, false, foreground.isValid() ? foreground : (inv ? QColor(Qt::white) : QColor())));
    button->setIconSize(QSize(15, 15));
    button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
}
Button::Button(const QString &text, const QString &name, QWidget *parent) : QToolButton(parent) {
    setText(text); setObjectName(name); setCursor(Qt::PointingHandCursor); setToolButtonStyle(Qt::ToolButtonTextOnly);
}
Button::Button(const QString &text, const QString &name, QuickActionIcon icon, QWidget *parent) : Button(text, name, parent) {
    setButtonIcon(this, icon);
}

QSize Button::sizeHint() const {
    auto hint = QToolButton::sizeHint();
    QStyleOptionToolButton option;
    initStyleOption(&option);
    const auto reserved =
        QStyleOptionToolButton::HasMenu | QStyleOptionToolButton::MenuButtonPopup | QStyleOptionToolButton::Arrow;
    if (option.toolButtonStyle == Qt::ToolButtonTextBesideIcon && !option.icon.isNull() && !option.text.isEmpty() &&
        !(option.features & reserved)) {
        const int extra = 2 * option.fontMetrics.horizontalAdvance(QLatin1Char(' '));
        hint.setWidth(qMax(minimumWidth(), hint.width() - extra));
    }
    return hint;
}
bool Button::event(QEvent *event) {
    if (event && event->type() == QEvent::DynamicPropertyChange &&
        property("_qActionIcon").isValid() && !property("_qActionIconExplicitFg").toBool()) {
        const auto prop = static_cast<QDynamicPropertyChangeEvent *>(event)->propertyName();
        if (prop == "primary" || prop == "destructive") {
            const bool inv = property("primary").toBool() || property("destructive").toBool() || objectName() == QLatin1String("runQuery");
            setIcon(quickActionIcon(static_cast<QuickActionIcon>(property("_qActionIcon").toInt()), false, inv ? QColor(Qt::white) : QColor()));
        }
    }
    return QToolButton::event(event);
}

QPixmap DatabaseErrorDialog::errorIcon() {
    const auto c = activeThemeSpec().colors;
    QPixmap tile(76, 76);
    tile.setDevicePixelRatio(2);
    tile.fill(Qt::transparent);
    QPainter painter(&tile);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(c.badgeProdBg));
    painter.drawRoundedRect(QRectF(0, 0, 38, 38), 4, 4);
    painter.setPen(QPen(QColor(c.danger), 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    QPainterPath outline;
    outline.moveTo(17, 10.5);
    outline.quadTo(19, 7, 21, 10.5);
    outline.lineTo(29.5, 25);
    outline.quadTo(31.2, 28, 27.5, 28);
    outline.lineTo(10.5, 28);
    outline.quadTo(6.8, 28, 8.5, 25);
    outline.closeSubpath();
    painter.drawPath(outline);
    painter.drawLine(QPointF(19, 15.5), QPointF(19, 20.5));
    painter.drawPoint(QPointF(19, 24));
    return tile;
}

void DatabaseErrorDialog::applyErrorTheme() {
    const auto spec = activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;
    const QString sig = spec.id + QLatin1Char('|') + c.bgSurface + QLatin1Char('|') +
                        c.textPrimary + QLatin1Char('|') + c.accent + QLatin1Char('|') +
                        c.accentSoft + QLatin1Char('|') + c.borderSubtle + QLatin1Char('|') +
                        ed.selectionBg;
    if (appliedThemeSig_ == sig)
        return;
    appliedThemeSig_ = sig;
    setStyleSheet(QStringLiteral(R"(
        QDialog#databaseErrorDialog { color:%1; background:%2; }
        QWidget#databaseErrorHeader, QWidget#databaseErrorBody { background:%2; }
        QWidget#databaseErrorJumpBar { background:%2; }
        QLabel#databaseErrorTitle { font-size:16px; font-weight:600; color:%1; background:transparent; border:0; }
        QLabel#databaseErrorSubtitle { font-size:12px; color:%3; background:transparent; border:0; }
        QLabel#databaseErrorJumpSummary { font-size:12px; color:%3; background:transparent; border:0; }
        QComboBox#databaseErrorJumpCombo {
            background:%5; border:1px solid %10; border-radius:3px;
            min-height:18px; padding:3px 8px; font-size:12px; color:%1;
        }
        QComboBox#databaseErrorJumpCombo:hover { border-color:%12; }
        QComboBox#databaseErrorJumpCombo:focus { border:1px solid %12; }
        QLabel#databaseErrorCopied { font-size:12px; color:%4; background:transparent; border:0; }
        QPlainTextEdit#databaseErrorDetails {
            background:%5; border:1px solid %6; border-radius:3px;
            padding:10px 12px; color:%1;
            selection-background-color:%7; selection-color:%8;
        }
        QWidget#databaseErrorFooter { background:%9; border-top:1px solid %6; }
        QDialog#databaseErrorDialog QPushButton {
            background:%2; border:1px solid %10; border-radius:3px;
            min-height:18px; min-width:56px; padding:3px 10px; color:%1;
        }
        QDialog#databaseErrorDialog QPushButton:hover { background:%11; border-color:%12; }
        QDialog#databaseErrorDialog QPushButton:pressed { background:%13; }
        QDialog#databaseErrorDialog QPushButton:focus { border:2px solid %12; padding:2px 9px; }
        QDialog#databaseErrorDialog QPushButton[primary="true"] {
            background:%14; border-color:%14; color:white;
        }
        QDialog#databaseErrorDialog QPushButton[primary="true"]:hover {
            background:%15; border-color:%15;
        }
        QDialog#databaseErrorDialog QPushButton[jumpChip="true"] {
            background:%16; border:1px solid %17; border-radius:3px;
            min-height:18px; min-width:0px; padding:3px 8px;
            font-size:12px; color:%4;
        }
        QDialog#databaseErrorDialog QPushButton[jumpChip="true"]:hover {
            background:%11; border-color:%12;
        }
        QDialog#databaseErrorDialog QPushButton[jumpChip="true"]:focus {
            border:1px solid %12; padding:3px 8px;
        }
    )")
                      .arg(c.textPrimary, c.bgSurface, c.textSecondary, c.accentText,
                           c.bgCanvas, c.borderSubtle, ed.selectionBg, ed.selectionFg,
                           c.bgPanelHeader, c.border, c.bgHover, c.borderFocus,
                           c.bgPressed, c.accent, c.accentHover,
                           c.accentSoft, c.accentBorder));
    highlightMappedBlocks();
}

void DatabaseErrorDialog::clearJumpControls() {
    jumpTargets_.clear();
    blockTargetIndex_.clear();
    if (jumpLayout_) {
        while (auto *item = jumpLayout_->takeAt(0)) {
            if (auto *widget = item->widget()) {
                widget->hide();
                widget->setParent(nullptr);
                widget->deleteLater();
            }
            delete item;
        }
    }
    if (jumpBar_)
        jumpBar_->hide();
    if (locateButton_)
        locateButton_->hide();
    actionCallback_ = {};
    if (actionButton_) {
        actionButton_->hide();
        actionButton_->setDefault(false);
        if (actionButton_->property("primary").toBool()) {
            actionButton_->setProperty("primary", false);
            actionButton_->style()->unpolish(actionButton_);
            actionButton_->style()->polish(actionButton_);
        }
    }
    if (okButton_) {
        const bool wasPrimary = okButton_->property("primary").toBool();
        okButton_->setDefault(true);
        if (!wasPrimary) {
            okButton_->setProperty("primary", true);
            okButton_->style()->unpolish(okButton_);
            okButton_->style()->polish(okButton_);
        }
    }
    if (details_ && details_->viewport())
        details_->viewport()->setCursor(Qt::IBeamCursor);
}

void DatabaseErrorDialog::highlightMappedBlocks() {
    if (!details_ || !details_->document() || blockTargetIndex_.isEmpty())
        return;
    details_->setUpdatesEnabled(false);
    const auto restore = qScopeGuard([this] { if (details_) details_->setUpdatesEnabled(true); });
    const auto &c = activeThemeSpec().colors;
    QTextCharFormat linkFmt;
    linkFmt.setForeground(QColor(c.accent));
    linkFmt.setFontUnderline(true);
    QTextDocument *doc = details_->document();
    for (auto it = blockTargetIndex_.cbegin(); it != blockTargetIndex_.cend(); ++it) {
        const QTextBlock block = doc->findBlockByNumber(it.key());
        if (!block.isValid() || block.length() <= 1)
            continue;
        QTextCursor cursor(block);
        cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        cursor.mergeCharFormat(linkFmt);
    }
}

void DatabaseErrorDialog::triggerJump(int targetIndex, bool closeDialog) {
    if (targetIndex < 0 || targetIndex >= jumpTargets_.size())
        return;
    auto callback = jumpTargets_.at(targetIndex).jump;
    if (!callback)
        return;
    if (closeDialog)
        accept();
    callback();
}

int DatabaseErrorDialog::targetIndexAtViewportPos(const QPoint &pos) const {
    if (!details_ || blockTargetIndex_.isEmpty())
        return -1;
    const QTextCursor cursor = details_->cursorForPosition(pos);
    const QTextBlock block = cursor.block();
    if (!block.isValid())
        return -1;
    const auto it = blockTargetIndex_.constFind(block.blockNumber());
    if (it == blockTargetIndex_.cend())
        return -1;
    const QRect cr = details_->cursorRect(cursor);
    if (pos.y() < cr.top() - 4 || pos.y() > cr.bottom() + 4)
        return -1;
    return it.value();
}

bool DatabaseErrorDialog::eventFilter(QObject *watched, QEvent *event) {
    if (details_ && watched == details_->viewport() && !blockTargetIndex_.isEmpty()) {
        if (event->type() == QEvent::MouseMove) {
            auto *mouse = static_cast<QMouseEvent *>(event);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            const QPoint vpPos = mouse->position().toPoint();
#else
            const QPoint vpPos = mouse->pos();
#endif
            details_->viewport()->setCursor(targetIndexAtViewportPos(vpPos) >= 0 ? Qt::PointingHandCursor
                                                                                : Qt::IBeamCursor);
        } else if (event->type() == QEvent::MouseButtonRelease) {
            auto *mouse = static_cast<QMouseEvent *>(event);
            if (mouse->button() == Qt::LeftButton && !details_->textCursor().hasSelection()) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
                const QPoint vpPos = mouse->position().toPoint();
#else
                const QPoint vpPos = mouse->pos();
#endif
                const int targetIdx = targetIndexAtViewportPos(vpPos);
                if (targetIdx >= 0) {
                    triggerJump(targetIdx, jumpTargets_.size() == 1);
                    return true;
                }
            }
        }
    }
    return Dialog::eventFilter(watched, event);
}

void DatabaseErrorDialog::changeEvent(QEvent *event) {
    Dialog::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)
        applyErrorTheme();
}

DatabaseErrorDialog::DatabaseErrorDialog(QWidget *parent) : Dialog(parent) {
    setObjectName("databaseErrorDialog");
    setWindowModality(Qt::NonModal);
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(640, 360);
    setMinimumSize(490, 250);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *header = new QWidget(this);
    header->setObjectName("databaseErrorHeader");
    auto *heading = new QHBoxLayout(header);
    heading->setContentsMargins(20, 16, 20, 12);
    heading->setSpacing(12);
    auto *artwork = new QLabel(header);
    artwork->setPixmap(errorIcon());
    heading->addWidget(artwork, 0, Qt::AlignTop);

    auto *titleColumn = new QVBoxLayout;
    titleColumn->setSpacing(2);
    titleLabel_ = new QLabel(header);
    titleLabel_->setObjectName("databaseErrorTitle");
    titleLabel_->setTextFormat(Qt::PlainText);
    titleLabel_->setWordWrap(true);
    subtitleLabel_ = new QLabel(quesail::trText(QStringLiteral("操作未能完成，可查看下方详细信息或复制完整错误。")), header);
    subtitleLabel_->setObjectName("databaseErrorSubtitle");
    subtitleLabel_->setTextFormat(Qt::PlainText);
    subtitleLabel_->setWordWrap(true);
    titleColumn->addWidget(titleLabel_);
    titleColumn->addWidget(subtitleLabel_);
    heading->addLayout(titleColumn, 1);
    layout->addWidget(header);

    auto *body = new QWidget(this);
    body->setObjectName("databaseErrorBody");
    auto *bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(20, 0, 20, 16);
    bodyLayout->setSpacing(8);

    jumpBar_ = new QWidget(body);
    jumpBar_->setObjectName("databaseErrorJumpBar");
    jumpLayout_ = new QHBoxLayout(jumpBar_);
    jumpLayout_->setContentsMargins(0, 0, 0, 2);
    jumpLayout_->setSpacing(8);
    jumpBar_->hide();
    bodyLayout->addWidget(jumpBar_);

    details_ = new QPlainTextEdit(body);
    details_->setObjectName("databaseErrorDetails");
    details_->setAccessibleName(quesail::trText(QStringLiteral("错误详情")));
    details_->setReadOnly(true);
    details_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    details_->setMinimumHeight(110);
    details_->viewport()->setMouseTracking(true);
    details_->viewport()->installEventFilter(this);
    bodyLayout->addWidget(details_, 1);
    layout->addWidget(body, 1);

    auto *footer = new QWidget(this);
    footer->setObjectName("databaseErrorFooter");
    footer->setAttribute(Qt::WA_StyledBackground);
    auto *actions = new QHBoxLayout(footer);
    actions->setContentsMargins(16, 11, 16, 11);
    actions->setSpacing(10);
    locateButton_ = new PushButton(quesail::trText(QStringLiteral("定位到语句")), footer);
    locateButton_->setObjectName("locateDatabaseError");
    locateButton_->setAutoDefault(false);
    locateButton_->hide();
    auto *copy = new PushButton(quesail::trText(QStringLiteral("复制完整错误")), footer);
    copy->setObjectName("copyDatabaseError");
    copy->setAutoDefault(false);
    copiedHint_ = new QLabel(quesail::trText(QStringLiteral("已复制")), footer);
    copiedHint_->setObjectName("databaseErrorCopied");
    copiedHint_->setTextFormat(Qt::PlainText);
    copiedHint_->hide();
    actionButton_ = new PushButton(QString{}, footer);
    actionButton_->setObjectName("databaseErrorActionButton");
    actionButton_->setAutoDefault(false);
    actionButton_->setCursor(Qt::PointingHandCursor);
    actionButton_->hide();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok, footer);
    okButton_ = buttons->button(QDialogButtonBox::Ok);
    if (okButton_) {
        okButton_->setText(quesail::trText(QStringLiteral("确定")));
        okButton_->setProperty("primary", true);
        okButton_->setDefault(true);
    }
    actions->addWidget(locateButton_);
    actions->addWidget(copy);
    actions->addWidget(copiedHint_);
    actions->addStretch();
    actions->addWidget(actionButton_);
    actions->addWidget(buttons);
    layout->addWidget(footer);

    applyErrorTheme();

    connect(locateButton_, &QPushButton::clicked, this, [this] {
        triggerJump(0, true);
    });
    connect(actionButton_, &QPushButton::clicked, this, [this] {
        auto cb = std::move(actionCallback_);
        accept();
        if (cb)
            cb();
    });
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(this, &QDialog::finished, this, [this] {
        details_->clear();
        copiedHint_->hide();
        clearJumpControls();
    });
    connect(copy, &QPushButton::clicked, this, [this] {
        QApplication::clipboard()->setText(details_->toPlainText());
        copiedHint_->show();
    });
}

void DatabaseErrorDialog::setError(const QString &title, const QString &detail,
                                   QVector<DatabaseErrorJumpTarget> jumpTargets,
                                   std::optional<DatabaseErrorAction> action) {
    applyErrorTheme();
    clearJumpControls();
    const QString translatedTitle = quesail::trText(title);
    setWindowTitle(translatedTitle);
    titleLabel_->setText(translatedTitle);
    copiedHint_->hide();
    details_->setPlainText(translateErrorText(detail));

    for (auto &target : jumpTargets) {
        if (target.jump)
            jumpTargets_.append(std::move(target));
    }
    const bool hasJumps = !jumpTargets_.isEmpty();
    subtitleLabel_->setText(hasJumps
                                ? quesail::trText(QStringLiteral("点击报错行或下方按钮可直接定位到对应 SQL 语句。"))
                                : quesail::trText(QStringLiteral("操作未能完成，可查看下方详细信息或复制完整错误。")));
    locateButton_->setVisible(hasJumps);

    if (jumpTargets_.size() > 1) {
        const auto formatLabel = [this](int i) {
            const auto &t = jumpTargets_.at(i);
            if (t.statementNumber > 0 && t.lineNumber > 0)
                return quesail::trText(QStringLiteral("#%1 · 第 %2 行")).arg(t.statementNumber).arg(t.lineNumber);
            if (t.statementNumber > 0)
                return QStringLiteral("#%1").arg(t.statementNumber);
            if (t.lineNumber > 0)
                return quesail::trText(QStringLiteral("第 %1 行")).arg(t.lineNumber);
            return QStringLiteral("#%1").arg(i + 1);
        };
        if (jumpTargets_.size() <= 4) {
            for (int i = 0; i < jumpTargets_.size(); ++i) {
                auto *chip = new PushButton(formatLabel(i), jumpBar_);
                chip->setObjectName(QStringLiteral("databaseErrorJumpChip_%1").arg(i));
                chip->setProperty("jumpChip", true);
                chip->setCursor(Qt::PointingHandCursor);
                chip->setAutoDefault(false);
                connect(chip, &QPushButton::clicked, this, [this, i] {
                    triggerJump(i, false);
                });
                jumpLayout_->addWidget(chip);
            }
            jumpLayout_->addStretch(1);
        } else {
            auto *summary = new QLabel(
                quesail::trText(QStringLiteral("共 %1 条失败")).arg(jumpTargets_.size()),
                jumpBar_);
            summary->setObjectName("databaseErrorJumpSummary");
            summary->setTextFormat(Qt::PlainText);
            jumpLayout_->addWidget(summary);

            auto *combo = new Select(jumpBar_);
            combo->setObjectName("databaseErrorJumpCombo");
            combo->setMinimumWidth(190);
            combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            combo->setMaxVisibleItems(12);
            for (int i = 0; i < jumpTargets_.size(); ++i)
                combo->addItem(formatLabel(i));
            connect(combo, QOverload<int>::of(&QComboBox::activated), this, [this](int idx) {
                triggerJump(idx, false);
            });
            jumpLayout_->addWidget(combo);

            const int total = int(jumpTargets_.size());
            auto *prevBtn = new PushButton(quesail::trText(QStringLiteral("上一条")), jumpBar_);
            prevBtn->setObjectName("databaseErrorJumpPrev");
            prevBtn->setProperty("jumpChip", true);
            prevBtn->setCursor(Qt::PointingHandCursor);
            prevBtn->setAutoDefault(false);
            connect(prevBtn, &QPushButton::clicked, this, [this, combo, total] {
                const int cur = combo->currentIndex();
                const int next = (cur > 0) ? (cur - 1) : (total - 1);
                combo->setCurrentIndex(next);
                triggerJump(next, false);
            });
            jumpLayout_->addWidget(prevBtn);

            auto *nextBtn = new PushButton(quesail::trText(QStringLiteral("下一条")), jumpBar_);
            nextBtn->setObjectName("databaseErrorJumpNext");
            nextBtn->setProperty("jumpChip", true);
            nextBtn->setCursor(Qt::PointingHandCursor);
            nextBtn->setAutoDefault(false);
            connect(nextBtn, &QPushButton::clicked, this, [this, combo, total] {
                const int cur = combo->currentIndex();
                const int next = (cur + 1) % total;
                combo->setCurrentIndex(next);
                triggerJump(next, false);
            });
            jumpLayout_->addWidget(nextBtn);
            jumpLayout_->addStretch(1);
        }
        jumpBar_->show();
    }

    if (hasJumps) {
        QVector<QRegularExpression> patterns;
        const auto addTemplatePattern = [&patterns](const QString &rawTemplate) {
            const QString trimmed = rawTemplate.trimmed();
            const int p1 = trimmed.indexOf(QStringLiteral("%1"));
            if (p1 < 0)
                return;
            const QString prefix = trimmed.left(p1);
            QString suffix = trimmed.mid(p1 + 2);
            const int p2 = suffix.indexOf(QStringLiteral("%2"));
            if (p2 >= 0)
                suffix = suffix.left(p2);
            const QString pattern = QStringLiteral("^") + QRegularExpression::escape(prefix) +
                                    QStringLiteral("(\\d+)") + QRegularExpression::escape(suffix);
            patterns.append(QRegularExpression(pattern, QRegularExpression::CaseInsensitiveOption));
        };
        addTemplatePattern(quesail::trText(QStringLiteral("第 %1 条语句失败：\n")));
        addTemplatePattern(quesail::trText(QStringLiteral("第 %1 条语句失败：%2")));
        addTemplatePattern(QStringLiteral("第 %1 条语句失败：\n"));
        addTemplatePattern(QStringLiteral("第 %1 条语句失败：%2"));
        patterns.append(QRegularExpression(QStringLiteral("^Statement\\s+(\\d+)\\s+failed"),
                                           QRegularExpression::CaseInsensitiveOption));

        QHash<int, int> stmtToTarget;
        for (int i = 0; i < jumpTargets_.size(); ++i) {
            if (jumpTargets_.at(i).statementNumber > 0)
                stmtToTarget.insert(jumpTargets_.at(i).statementNumber, i);
        }

        QTextBlock block = details_->document()->begin();
        int firstNonEmptyBlock = -1;
        while (block.isValid()) {
            const QString line = block.text().trimmed();
            if (!line.isEmpty()) {
                if (firstNonEmptyBlock < 0)
                    firstNonEmptyBlock = block.blockNumber();
                for (const auto &re : patterns) {
                    const auto match = re.match(line);
                    if (!match.hasMatch())
                        continue;
                    const int stmtNum = match.captured(1).toInt();
                    const auto it = stmtToTarget.constFind(stmtNum);
                    if (it != stmtToTarget.cend()) {
                        blockTargetIndex_.insert(block.blockNumber(), it.value());
                        break;
                    }
                }
            }
            block = block.next();
        }
        if (blockTargetIndex_.isEmpty() && jumpTargets_.size() == 1 && firstNonEmptyBlock >= 0)
            blockTargetIndex_.insert(firstNonEmptyBlock, 0);
        highlightMappedBlocks();
    }

    details_->moveCursor(QTextCursor::Start);
    if (action && action->trigger && !action->label.isEmpty()) {
        actionCallback_ = std::move(action->trigger);
        actionButton_->setText(quesail::trText(action->label));
        if (actionButton_->property("primary").toBool() != action->primary) {
            actionButton_->setProperty("primary", action->primary);
            actionButton_->style()->unpolish(actionButton_);
            actionButton_->style()->polish(actionButton_);
        }
        actionButton_->show();
        if (action->primary && okButton_) {
            okButton_->setDefault(false);
            if (okButton_->property("primary").toBool()) {
                okButton_->setProperty("primary", false);
                okButton_->style()->unpolish(okButton_);
                okButton_->style()->polish(okButton_);
            }
            actionButton_->setDefault(true);
        }
        if (!hasJumps && !action->subtitle.isEmpty())
            subtitleLabel_->setText(quesail::trText(action->subtitle));
    }
}

} // namespace quesail::ui
