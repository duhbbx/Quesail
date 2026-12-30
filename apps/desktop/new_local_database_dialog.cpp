// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "new_local_database_dialog.hpp"

#include "export_paths.hpp"
#include "firebird_embedded_installer.hpp"
#include "local_database_create_panel.hpp"
#include "message_dialog.hpp"
#include "sqlcipher_installer.hpp"
#include "theme_style.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/firebird_embedded.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sqlite_ops.hpp"
#include "quesail/ui_theme.hpp"

#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPainter>
#include <QPainterPath>
#include <QProgressBar>
#include <QScopeGuard>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QVBoxLayout>

namespace {

struct EngineMeta {
    quesail::DatabaseKind kind;
    bool sqlCipher;
    const char* idKey;
    const char* title;
    const char* desc;
};

const QVector<EngineMeta>& localEngines() {
    static const QVector<EngineMeta> engines = {
        {quesail::DatabaseKind::SQLite, false, "sqlite", "SQLite", "单文件轻量关系库"},
        {quesail::DatabaseKind::SQLite, true, "sqlcipher", "SQLCipher", "AES-256 加密 SQLite"},
        {quesail::DatabaseKind::DuckDb, false, "duckdb", "DuckDB", "本地 CSV / Parquet 分析"},
        {quesail::DatabaseKind::H2, false, "h2", "H2", "Java 生态单文件库"},
        {quesail::DatabaseKind::H2Legacy, false, "h2_legacy", "H2 2.1 Legacy", "兼容 H2 1.4/2.1 单文件库"},
        {quesail::DatabaseKind::HsqlDb, false, "hsqldb", "HSQLDB", "Java 嵌入式目录库"},
        {quesail::DatabaseKind::Derby, false, "derby", "Apache Derby", "纯 Java 嵌入式库"},
        {quesail::DatabaseKind::Firebird, false, "firebird", "Firebird", "嵌入式单文件关系库 (.fdb)"},
        {quesail::DatabaseKind::Access, false, "access", "Microsoft Access", "本地 .accdb / .mdb 库"},
    };
    return engines;
}

bool engineReady(quesail::DatabaseKind kind, bool sqlCipher, const QString& customJar,
                 const QString& firebirdRoot, const QString& sqlCipherLib, QString* hint = nullptr) {
    if (kind == quesail::DatabaseKind::SQLite && sqlCipher) {
        const QString lib = quesail::sqliteCipherProbeLibrary(sqlCipherLib);
        if (hint) {
            *hint = lib.isEmpty()
                        ? quesail::trText(QStringLiteral("未检测到 SQLCipher 动态库（libsqlcipher）。可点击「一键下载 SQLCipher 驱动」自动安装，或在下方指定本地路径。"))
                        : quesail::trText(QStringLiteral("已检测到 SQLCipher 动态库：%1")).arg(lib);
        }
        return !lib.isEmpty();
    }
    if (kind == quesail::DatabaseKind::SQLite) {
        if (hint) *hint = quesail::trText(QStringLiteral("内置原生引擎，无需额外驱动。"));
        return true;
    }
    if (kind == quesail::DatabaseKind::Firebird) {
        const auto probe = quesail::probeFirebirdEmbeddedRuntime(firebirdRoot);
        if (hint) *hint = probe.detail;
        return probe.available;
    }
    if (kind == quesail::DatabaseKind::DuckDb) {
        for (const auto& d : quesail::driverRegistry()) {
            if (d.id == kind) {
                if (hint) *hint = d.ready ? quesail::trText(QStringLiteral("DuckDB 驱动已就绪。"))
                                          : quesail::trText(QStringLiteral("尚未安装 DuckDB 驱动。"));
                return d.ready;
            }
        }
        return false;
    }
#ifdef QUESAIL_HAS_JDBC
    if (!quesail::jdbcBridgeSupported()) {
        if (hint) *hint = quesail::trText(QStringLiteral("当前平台不支持嵌入式 JDBC 运行时。"));
        return false;
    }
    const QString jar = quesail::jdbcJarPath(kind, customJar);
    const bool ok = !jar.isEmpty() && QFileInfo(jar).isFile();
    if (hint) {
        if (kind == quesail::DatabaseKind::Access) {
            *hint = ok ? quesail::trText(QStringLiteral("UCanAccess JDBC 驱动已就绪。"))
                       : quesail::trText(QStringLiteral("尚未安装 Microsoft Access (UCanAccess) JDBC 驱动。"));
        } else if (kind == quesail::DatabaseKind::H2Legacy) {
            *hint = ok ? quesail::trText(QStringLiteral("H2 2.1 Legacy JDBC 驱动已就绪。"))
                       : quesail::trText(QStringLiteral("尚未安装 H2 2.1 Legacy JDBC 驱动。"));
        } else {
            *hint = ok ? quesail::trText(QStringLiteral("JDBC 驱动已就绪。"))
                       : quesail::trText(QStringLiteral("尚未安装对应 JDBC 驱动。"));
        }
    }
    return ok;
#else
    if (hint) *hint = quesail::trText(QStringLiteral("当前构建未启用 JDBC 支持。"));
    return false;
#endif
}

QString defaultLocalDir() {
    const QString docs = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    return docs.isEmpty() ? QDir::homePath() : docs;
}

class LocalEngineCardButton final : public quesail::ui::PushButton {
public:
    LocalEngineCardButton(const QIcon& icon, const QString& title, const QString& desc,
                          bool lockBadge = false, QWidget* parent = nullptr)
        : quesail::ui::PushButton(QString{}, parent), icon_(icon), title_(title), desc_(desc), lockBadge_(lockBadge) {
        setCheckable(true);
        setAutoDefault(false);
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
        setAttribute(Qt::WA_LayoutUsesWidgetRect, true);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setFixedHeight(preferredHeight());
        setAccessibleName(title_ + QLatin1Char(' ') + desc_);
        setToolTip(title_ + QLatin1Char('\n') + desc_);
    }

    QSize sizeHint() const override {
        return QSize(196, preferredHeight());
    }

    QSize minimumSizeHint() const override {
        return QSize(148, preferredHeight());
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);

        const auto& c = quesail::activeThemeSpec().colors;
        const bool enabled = isEnabled();
        const bool checked = isChecked();
        const bool hovered = enabled && underMouse();

        const QColor bg = !enabled ? QColor(c.bgDisabled)
                        : checked  ? QColor(c.accentSoft)
                        : hovered  ? QColor(c.bgHover)
                                   : QColor(c.bgSubtle);
        const QColor border = !enabled ? QColor(c.borderSubtle)
                            : checked  ? QColor(c.accent)
                            : hovered  ? QColor(c.accentBorder)
                                       : QColor(c.border);
        const qreal penWidth = checked ? 1.5 : 1.0;

        const QRectF cardRect = QRectF(rect()).adjusted(0.75, 0.75, -0.75, -0.75);
        QPainterPath path;
        path.addRoundedRect(cardRect, 3.0, 3.0);
        p.fillPath(path, bg);
        p.setPen(QPen(border, penWidth));
        p.drawPath(path);

        if (hasFocus() && enabled) {
            p.setPen(QPen(QColor(c.borderFocus), 1.0));
            p.drawRoundedRect(cardRect.adjusted(2.0, 2.0, -2.0, -2.0), 2.5, 2.5);
        }

        // Icon badge keeps dark logos crisp on both light and dark themes.
        const int badgeSize = 32;
        const QRectF badgeRect(11.0, (height() - badgeSize) / 2.0, badgeSize, badgeSize);
        p.setBrush(QColor(c.bgSurface));
        p.setPen(QPen(QColor(checked ? c.accentBorder : c.borderSubtle), 1.0));
        p.drawRoundedRect(badgeRect, 2.0, 2.0);
        if (!icon_.isNull()) {
            const int iconSz = 20;
            const QPixmap pm = icon_.pixmap(iconSz, iconSz, enabled ? QIcon::Normal : QIcon::Disabled);
            p.drawPixmap(int(badgeRect.center().x() - iconSz / 2.0),
                         int(badgeRect.center().y() - iconSz / 2.0),
                         iconSz, iconSz, pm);
        }
        if (lockBadge_) {
            const QColor lockBg(enabled ? c.accent : c.textDisabled);
            const QRectF pill(badgeRect.right() - 10.5, badgeRect.bottom() - 10.5, 11.5, 11.5);
            p.setBrush(QColor(c.bgSurface));
            p.setPen(Qt::NoPen);
            p.drawEllipse(pill.adjusted(-1.0, -1.0, 1.0, 1.0));
            p.setPen(QPen(lockBg, 1.2));
            p.setBrush(Qt::NoBrush);
            p.drawArc(QRectF(pill.left() + 3.0, pill.top() + 1.5, 5.5, 5.0), 0, 180 * 16);
            p.setBrush(lockBg);
            p.setPen(Qt::NoPen);
            p.drawRoundedRect(QRectF(pill.left() + 1.8, pill.top() + 4.4, 7.9, 5.8), 1.4, 1.4);
        }

        // Right two-line text stack.
        const QFont tf = titleFont();
        const QFont df = descFont();
        const QFontMetrics tfm(tf);
        const QFontMetrics dfm(df);
        constexpr int textGap = 2;
        const int totalH = tfm.height() + textGap + dfm.height();
        const int textX = 53;
        const int textW = qMax(0, width() - textX - 12);
        const int topY = (height() - totalH) / 2;

        p.setFont(tf);
        p.setPen(QColor(!enabled ? c.textDisabled : (checked ? c.accentText : c.textPrimary)));
        p.drawText(QRect(textX, topY, textW, tfm.height()),
                   Qt::AlignLeft | Qt::AlignVCenter,
                   tfm.elidedText(title_, Qt::ElideRight, textW));

        p.setFont(df);
        p.setPen(QColor(!enabled ? c.textDisabled : c.textSecondary));
        p.drawText(QRect(textX, topY + tfm.height() + textGap, textW, dfm.height()),
                   Qt::AlignLeft | Qt::AlignVCenter,
                   dfm.elidedText(desc_, Qt::ElideRight, textW));
    }

private:
    QFont titleFont() const {
        QFont f = font();
        f.setWeight(QFont::DemiBold);
        return f;
    }

    QFont descFont() const {
        return quesail::ui::adjustedFont(font(), -1.5, 10.0);
    }

    int preferredHeight() const {
        const QFontMetrics tfm(titleFont());
        const QFontMetrics dfm(descFont());
        return qMax(58, tfm.height() + dfm.height() + 24);
    }

    QIcon icon_;
    QString title_;
    QString desc_;
    bool lockBadge_ = false;
};

} // namespace

NewLocalDatabaseDialog::NewLocalDatabaseDialog(const QVector<quesail::ConnectionGroup>& groups,
                                               const QString& defaultGroupId,
                                               QWidget* parent)
    : quesail::ui::Dialog(parent) {
    setObjectName(QStringLiteral("newLocalDatabaseDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("新建本地数据库")));
    resize(740, 740);
    setMinimumSize(660, 680);
    buildUi(groups, defaultGroupId);
    applyTheme();
    selectEngine(quesail::DatabaseKind::SQLite, false);
    if (layout()) {
        layout()->activate();
        const QSize minHint = layout()->minimumSize();
        setMinimumSize(qMax(680, minHint.width()), qMax(700, minHint.height()));
        resize(qMax(740, minimumWidth()), qMax(780, minimumHeight()));
    }
}

void NewLocalDatabaseDialog::changeEvent(QEvent* event) {
    if (event && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange))
        applyTheme();
    quesail::ui::Dialog::changeEvent(event);
}

void NewLocalDatabaseDialog::applyTheme() {
    if (applyingTheme_)
        return;
    const auto spec = quesail::activeThemeSpec();
    const auto& c = spec.colors;
    const QString key = spec.id + QLatin1Char('|') + c.bgCanvas + QLatin1Char('|')
                        + c.bgSurface + QLatin1Char('|') + c.accent + QLatin1Char('|') + c.textPrimary;
    if (appliedThemeKey_ == key)
        return;
    appliedThemeKey_ = key;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    setPalette(quesail::ui::buildThemePalette(spec));
    setStyleSheet(
        QStringLiteral(R"(
            QDialog#newLocalDatabaseDialog { background:%1; color:%2; }
            QFrame#localDbCard, QFrame[localDbCardRole="true"] { background:%3; border:1px solid %4; border-radius:3px; }
            QLabel#localDbSectionTitle { font-size:13px; font-weight:650; color:%2; }
            QLabel#localDbMuted { color:%5; }
            QLabel#localDbPathPreview { color:%6; font-weight:500; }
            QPushButton[localEngineCard="true"] {
                min-height:58px; padding:0px; margin:0px; border:0px; background:transparent;
            }
            QListWidget#duckDbImportList {
                background:%7; border:1px solid %4; border-radius:3px; color:%2;
            }
        )")
            .arg(c.bgCanvas, c.textPrimary, c.bgSurface, c.border, c.textSecondary,
                 c.accentText, c.bgSubtle));
    for (auto* btn : std::as_const(engineButtons_)) {
        if (btn)
            btn->update();
    }
    if (auto* driverRowHost = findChild<QWidget*>(QStringLiteral("localDbDriverRow"))) {
        if (openDriversBtn_)
            driverRowHost->setMinimumHeight(qMax(28, openDriversBtn_->sizeHint().height()));
    }
}

void NewLocalDatabaseDialog::buildUi(const QVector<quesail::ConnectionGroup>& groups,
                                     const QString& defaultGroupId) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    // 1. Engine selection card
    auto* engineCard = new QFrame(this);
    engineCard->setObjectName(QStringLiteral("localDbCard"));
    engineCard->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto* engineLay = new QVBoxLayout(engineCard);
    engineLay->setContentsMargins(14, 10, 14, 10);
    engineLay->setSpacing(8);
    auto* eTitle = new QLabel(quesail::trText(QStringLiteral("选择数据库引擎")), engineCard);
    eTitle->setObjectName(QStringLiteral("localDbSectionTitle"));
    engineLay->addWidget(eTitle);

    auto* cardsHost = new QWidget(engineCard);
    auto* cardsCol = new QVBoxLayout(cardsHost);
    cardsCol->setContentsMargins(0, 0, 0, 0);
    cardsCol->setSpacing(8);
    const auto& engines = localEngines();
    constexpr int kCols = 3;
    const int rowCount = (engines.size() + kCols - 1) / kCols;
    int totalCardsH = 0;
    for (int r = 0; r < rowCount; ++r) {
        auto* rowWidget = new QWidget(cardsHost);
        auto* rowLay = new QHBoxLayout(rowWidget);
        rowLay->setContentsMargins(0, 0, 0, 0);
        rowLay->setSpacing(10);
        int rowHeight = 58;
        for (int c = 0; c < kCols; ++c) {
            const int i = r * kCols + c;
            if (i < engines.size()) {
                const auto& meta = engines.at(i);
                auto* btn = new LocalEngineCardButton(
                    quesail::ui::connectionListIcon(meta.kind),
                    QString::fromUtf8(meta.title),
                    quesail::trText(QString::fromUtf8(meta.desc)),
                    meta.sqlCipher,
                    rowWidget);
                btn->setObjectName(QStringLiteral("localEngine_%1").arg(QString::fromLatin1(meta.idKey)));
                btn->setProperty("localEngineCard", true);
                btn->setProperty("engineKind", int(meta.kind));
                btn->setProperty("engineSqlCipher", meta.sqlCipher);
                rowHeight = qMax(rowHeight, btn->minimumHeight());
                connect(btn, &QPushButton::clicked, this,
                        [this, kind = meta.kind, sqlCipher = meta.sqlCipher] {
                            selectEngine(kind, sqlCipher);
                        });
                engineButtons_.append(btn);
                rowLay->addWidget(btn, 1);
            } else {
                auto* spacer = new QWidget(rowWidget);
                spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
                rowLay->addWidget(spacer, 1);
            }
        }
        rowWidget->setFixedHeight(rowHeight);
        totalCardsH += rowHeight;
        if (r > 0)
            totalCardsH += 8;
        cardsCol->addWidget(rowWidget);
    }
    cardsHost->setFixedHeight(totalCardsH);
    engineLay->addWidget(cardsHost);

    auto* driverRowHost = new QWidget(engineCard);
    driverRowHost->setObjectName(QStringLiteral("localDbDriverRow"));
    driverRowHost->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    auto* driverRow = new QHBoxLayout(driverRowHost);
    driverRow->setContentsMargins(0, 0, 0, 0);
    driverRow->setSpacing(10);
    driverStatusLabel_ = new QLabel(driverRowHost);
    driverStatusLabel_->setObjectName(QStringLiteral("localDbMuted"));
    driverStatusLabel_->setWordWrap(true);
    openDriversBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("打开驱动管理")), driverRowHost);
    openDriversBtn_->setObjectName(QStringLiteral("localDbOpenDriversBtn"));
    connect(openDriversBtn_, &QPushButton::clicked, this, [this] {
        if (!busy_) done(ManageDrivers);
    });
    downloadFirebirdBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("一键下载 Firebird 5 Embedded")), driverRowHost);
    downloadFirebirdBtn_->setObjectName(QStringLiteral("localDbDownloadFirebirdBtn"));
    downloadFirebirdBtn_->setProperty("primary", true);
    connect(downloadFirebirdBtn_, &QPushButton::clicked, this, [this] {
        startFirebirdEmbeddedDownload();
    });
    cancelFirebirdDownloadBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("取消下载")), driverRowHost);
    cancelFirebirdDownloadBtn_->setObjectName(QStringLiteral("localDbCancelFirebirdDownloadBtn"));
    connect(cancelFirebirdDownloadBtn_, &QPushButton::clicked, this, [this] {
        if (firebirdInstaller_)
            firebirdInstaller_->cancel();
    });
    downloadSqlCipherBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("一键下载 SQLCipher 驱动")), driverRowHost);
    downloadSqlCipherBtn_->setObjectName(QStringLiteral("localDbDownloadSqlCipherBtn"));
    downloadSqlCipherBtn_->setProperty("primary", true);
    connect(downloadSqlCipherBtn_, &QPushButton::clicked, this, [this] {
        startSqlCipherDownload();
    });
    cancelSqlCipherDownloadBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("取消下载")), driverRowHost);
    cancelSqlCipherDownloadBtn_->setObjectName(QStringLiteral("localDbCancelSqlCipherDownloadBtn"));
    connect(cancelSqlCipherDownloadBtn_, &QPushButton::clicked, this, [this] {
        if (sqlCipherInstaller_)
            sqlCipherInstaller_->cancel();
    });
    driverRow->addWidget(driverStatusLabel_, 1, Qt::AlignVCenter);
    driverRow->addWidget(openDriversBtn_, 0, Qt::AlignVCenter);
    driverRow->addWidget(downloadFirebirdBtn_, 0, Qt::AlignVCenter);
    driverRow->addWidget(cancelFirebirdDownloadBtn_, 0, Qt::AlignVCenter);
    driverRow->addWidget(downloadSqlCipherBtn_, 0, Qt::AlignVCenter);
    driverRow->addWidget(cancelSqlCipherDownloadBtn_, 0, Qt::AlignVCenter);
    driverRowHost->setMinimumHeight(qMax(28, qMax(qMax(openDriversBtn_->sizeHint().height(), downloadFirebirdBtn_->sizeHint().height()),
                                                  downloadSqlCipherBtn_->sizeHint().height())));
    engineLay->addWidget(driverRowHost);
    firebirdDownloadProgress_ = new QProgressBar(engineCard);
    firebirdDownloadProgress_->setObjectName(QStringLiteral("localDbFirebirdDownloadProgress"));
    firebirdDownloadProgress_->setTextVisible(false);
    firebirdDownloadProgress_->setFixedHeight(6);
    firebirdDownloadProgress_->setRange(0, 100);
    engineLay->addWidget(firebirdDownloadProgress_);
    openDriversBtn_->hide();
    downloadFirebirdBtn_->hide();
    cancelFirebirdDownloadBtn_->hide();
    downloadSqlCipherBtn_->hide();
    cancelSqlCipherDownloadBtn_->hide();
    firebirdDownloadProgress_->hide();
    engineCard->setObjectName(QStringLiteral("localDbEngineCard"));
    engineCard->setProperty("localDbCardRole", true);
    root->addWidget(engineCard);

    // 2. Location & connection name card
    auto* locCard = new QFrame(this);
    locCard->setObjectName(QStringLiteral("localDbCard"));
    locCard->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    auto* locLay = new QVBoxLayout(locCard);
    locLay->setContentsMargins(14, 10, 14, 10);
    locLay->setSpacing(8);
    auto* lTitle = new QLabel(quesail::trText(QStringLiteral("数据库位置与连接信息")), locCard);
    lTitle->setObjectName(QStringLiteral("localDbSectionTitle"));
    locLay->addWidget(lTitle);

    auto* grid = new QGridLayout;
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(8);
    grid->setColumnMinimumWidth(0, 88);
    grid->setColumnStretch(1, 1);

    dbNameInput_ = new quesail::ui::TextInput(QStringLiteral("local_db"), locCard);
    dbNameInput_->setObjectName(QStringLiteral("localDbNameInput"));
    dirInput_ = new quesail::ui::TextInput(defaultLocalDir(), locCard);
    dirInput_->setObjectName(QStringLiteral("localDbDirInput"));
    dirBrowseBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("选择目录")), locCard);
    dirBrowseBtn_->setObjectName(QStringLiteral("localDbDirBrowseBtn"));
    dirBrowseBtn_->setIcon(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Folder, false));
    auto* dirRow = new QHBoxLayout;
    dirRow->setContentsMargins(0, 0, 0, 0);
    dirRow->setSpacing(6);
    dirRow->addWidget(dirInput_, 1);
    dirRow->addWidget(dirBrowseBtn_);

    connNameInput_ = new quesail::ui::TextInput(locCard);
    connNameInput_->setObjectName(QStringLiteral("localDbConnNameInput"));
    connNameInput_->setPlaceholderText(quesail::trText(QStringLiteral("留空则与数据库名称相同")));

    groupSelect_ = new quesail::ui::Select(locCard);
    groupSelect_->setObjectName(QStringLiteral("localDbGroupSelect"));
    groupSelect_->addItem(quesail::trText(QStringLiteral("我的连接")), QString{});
    for (const auto& g : groups)
        groupSelect_->addItem(g.name, g.id);
    const int gIdx = groupSelect_->findData(defaultGroupId);
    if (gIdx >= 0) groupSelect_->setCurrentIndex(gIdx);

    pathPreview_ = new QLabel(locCard);
    pathPreview_->setObjectName(QStringLiteral("localDbPathPreview"));
    pathPreview_->setWordWrap(true);
    pathPreview_->setProperty("i18nSkip", true);

    grid->addWidget(new QLabel(quesail::trText(QStringLiteral("数据库名称")), locCard), 0, 0);
    grid->addWidget(dbNameInput_, 0, 1);
    grid->addWidget(new QLabel(quesail::trText(QStringLiteral("保存目录")), locCard), 1, 0);
    grid->addLayout(dirRow, 1, 1);
    grid->addWidget(new QLabel(quesail::trText(QStringLiteral("连接名称")), locCard), 2, 0);
    grid->addWidget(connNameInput_, 2, 1);
    grid->addWidget(new QLabel(quesail::trText(QStringLiteral("所属分组")), locCard), 3, 0);
    grid->addWidget(groupSelect_, 3, 1);
    grid->addWidget(new QLabel(quesail::trText(QStringLiteral("生成路径")), locCard), 4, 0);
    grid->addWidget(pathPreview_, 4, 1);
    locLay->addLayout(grid);
    root->addWidget(locCard);

    // 3. Engine-specific options card
    auto* optCard = new QFrame(this);
    optCard->setObjectName(QStringLiteral("localDbCard"));
    optCard->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    auto* optLay = new QVBoxLayout(optCard);
    optLay->setContentsMargins(14, 10, 14, 10);
    optLay->setSpacing(6);
    auto* oTitle = new QLabel(quesail::trText(QStringLiteral("引擎选项")), optCard);
    oTitle->setObjectName(QStringLiteral("localDbSectionTitle"));
    optLay->addWidget(oTitle);

    optionsStack_ = new QStackedWidget(optCard);

    // Page 0: SQLite
    auto* sqPage = new QWidget(optionsStack_);
    auto* sqLay = new QVBoxLayout(sqPage);
    sqLay->setContentsMargins(0, 0, 0, 0);
    sqLay->setSpacing(6);
    auto* sqRow = new QHBoxLayout;
    sqRow->addWidget(new QLabel(quesail::trText(QStringLiteral("日志模式")), sqPage));
    sqliteJournal_ = new quesail::ui::Select(sqPage);
    sqliteJournal_->addItem(QStringLiteral("DELETE"), int(quesail::SqliteJournalMode::Delete));
    sqliteJournal_->addItem(QStringLiteral("WAL"), int(quesail::SqliteJournalMode::Wal));
    sqRow->addWidget(sqliteJournal_);
    sqRow->addSpacing(12);
    sqRow->addWidget(new QLabel(quesail::trText(QStringLiteral("页大小")), sqPage));
    sqlitePageSize_ = new quesail::ui::Select(sqPage);
    for (int sz : {4096, 8192, 16384, 32768})
        sqlitePageSize_->addItem(QString::number(sz), sz);
    sqRow->addWidget(sqlitePageSize_);
    sqRow->addStretch();
    sqLay->addLayout(sqRow);
    sqLay->addSpacing(4);
    sqliteForeignKeys_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("连接时默认启用外键约束")), sqPage);
    sqliteForeignKeys_->setChecked(true);
    sqLay->addWidget(sqliteForeignKeys_);
    sqLay->addStretch(1);
    optionsStack_->addWidget(sqPage);

    // Page 1: SQLCipher (encrypted SQLite)
    auto* scPage = new QWidget(optionsStack_);
    auto* scGrid = new QGridLayout(scPage);
    scGrid->setContentsMargins(0, 0, 0, 0);
    scGrid->setHorizontalSpacing(10);
    scGrid->setVerticalSpacing(6);
    scGrid->setColumnMinimumWidth(0, 88);
    scGrid->setColumnStretch(1, 1);
    sqlCipherPassword_ = new quesail::ui::TextInput(scPage);
    sqlCipherPassword_->setObjectName(QStringLiteral("localDbSqlCipherPassword"));
    sqlCipherPassword_->setEchoMode(QLineEdit::Password);
    sqlCipherPassword_->setPlaceholderText(quesail::trText(QStringLiteral("必填，不保存到日志或明文配置")));
    sqlCipherConfirmPassword_ = new quesail::ui::TextInput(scPage);
    sqlCipherConfirmPassword_->setObjectName(QStringLiteral("localDbSqlCipherConfirmPassword"));
    sqlCipherConfirmPassword_->setEchoMode(QLineEdit::Password);
    sqlCipherConfirmPassword_->setPlaceholderText(quesail::trText(QStringLiteral("再次输入加密密钥以确认")));
    auto* scPwdRow = new QHBoxLayout;
    scPwdRow->setContentsMargins(0, 0, 0, 0);
    scPwdRow->setSpacing(8);
    scPwdRow->addWidget(sqlCipherPassword_, 1);
    scPwdRow->addWidget(new QLabel(quesail::trText(QStringLiteral("确认密钥")), scPage));
    scPwdRow->addWidget(sqlCipherConfirmPassword_, 1);
    sqlCipherCompat_ = new quesail::ui::Select(scPage);
    sqlCipherCompat_->setObjectName(QStringLiteral("localDbSqlCipherCompat"));
    sqlCipherCompat_->addItem(QStringLiteral("SQLCipher 4"), 4);
    sqlCipherCompat_->addItem(QStringLiteral("SQLCipher 3"), 3);
    sqlCipherJournal_ = new quesail::ui::Select(scPage);
    sqlCipherJournal_->setObjectName(QStringLiteral("localDbSqlCipherJournal"));
    sqlCipherJournal_->addItem(QStringLiteral("DELETE"), int(quesail::SqliteJournalMode::Delete));
    sqlCipherJournal_->addItem(QStringLiteral("WAL"), int(quesail::SqliteJournalMode::Wal));
    sqlCipherPageSize_ = new quesail::ui::Select(scPage);
    sqlCipherPageSize_->setObjectName(QStringLiteral("localDbSqlCipherPageSize"));
    sqlCipherPageSize_->addItem(quesail::trText(QStringLiteral("默认")), 0);
    for (int sz : {4096, 1024, 2048, 8192, 16384, 32768, 65536})
        sqlCipherPageSize_->addItem(QString::number(sz), sz);
    auto* scRow1 = new QHBoxLayout;
    scRow1->setContentsMargins(0, 0, 0, 0);
    scRow1->setSpacing(8);
    scRow1->addWidget(sqlCipherCompat_);
    scRow1->addSpacing(8);
    scRow1->addWidget(new QLabel(quesail::trText(QStringLiteral("日志模式")), scPage));
    scRow1->addWidget(sqlCipherJournal_);
    scRow1->addSpacing(8);
    scRow1->addWidget(new QLabel(quesail::trText(QStringLiteral("加密页大小")), scPage));
    scRow1->addWidget(sqlCipherPageSize_);
    scRow1->addStretch();
    sqlCipherKdfIter_ = new quesail::ui::NumberInput(scPage);
    sqlCipherKdfIter_->setObjectName(QStringLiteral("localDbSqlCipherKdfIter"));
    sqlCipherKdfIter_->setRange(0, 2000000);
    sqlCipherKdfIter_->setSpecialValueText(quesail::trText(QStringLiteral("默认")));
    sqlCipherForeignKeys_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("连接时默认启用外键约束")), scPage);
    sqlCipherForeignKeys_->setChecked(true);
    auto* scRow2 = new QHBoxLayout;
    scRow2->setContentsMargins(0, 0, 0, 0);
    scRow2->setSpacing(8);
    scRow2->addWidget(sqlCipherKdfIter_);
    scRow2->addSpacing(12);
    scRow2->addWidget(sqlCipherForeignKeys_);
    scRow2->addStretch();
    sqlCipherLibPath_ = new quesail::ui::TextInput(scPage);
    sqlCipherLibPath_->setObjectName(QStringLiteral("localDbSqlCipherLibPath"));
    sqlCipherLibPath_->setPlaceholderText(quesail::trText(QStringLiteral("留空自动探测 libsqlcipher")));
    sqlCipherLibBrowseBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("选择文件")), scPage);
    sqlCipherLibBrowseBtn_->setObjectName(QStringLiteral("localDbSqlCipherLibBrowseBtn"));
    sqlCipherLibBrowseBtn_->setIcon(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Folder, false));
    auto* scLibRow = new QHBoxLayout;
    scLibRow->setContentsMargins(0, 0, 0, 0);
    scLibRow->setSpacing(6);
    scLibRow->addWidget(sqlCipherLibPath_, 1);
    scLibRow->addWidget(sqlCipherLibBrowseBtn_);
    scGrid->addWidget(new QLabel(quesail::trText(QStringLiteral("加密密钥")), scPage), 0, 0);
    scGrid->addLayout(scPwdRow, 0, 1);
    scGrid->addWidget(new QLabel(quesail::trText(QStringLiteral("兼容版本")), scPage), 1, 0);
    scGrid->addLayout(scRow1, 1, 1);
    scGrid->addWidget(new QLabel(quesail::trText(QStringLiteral("KDF 迭代")), scPage), 2, 0);
    scGrid->addLayout(scRow2, 2, 1);
    scGrid->addWidget(new QLabel(quesail::trText(QStringLiteral("动态库路径")), scPage), 3, 0);
    scGrid->addLayout(scLibRow, 3, 1);
    scGrid->setRowStretch(4, 1);
    optionsStack_->addWidget(scPage);

    // Page 2: DuckDB + initial file import
    auto* dkPage = new QWidget(optionsStack_);
    auto* dkLay = new QVBoxLayout(dkPage);
    dkLay->setContentsMargins(0, 0, 0, 0);
    dkLay->setSpacing(6);
    auto* dkHint = new QLabel(quesail::trText(QStringLiteral("可选：创建时顺便导入本地 CSV / TSV / Parquet / JSON 文件作为表")), dkPage);
    dkHint->setObjectName(QStringLiteral("localDbMuted"));
    dkHint->setWordWrap(true);
    dkLay->addWidget(dkHint);
    duckImportList_ = new QListWidget(dkPage);
    duckImportList_->setObjectName(QStringLiteral("duckDbImportList"));
    duckImportList_->setProperty("i18nSkip", true);
    duckImportList_->setMinimumHeight(56);
    duckImportList_->setMaximumHeight(84);
    dkLay->addWidget(duckImportList_);
    auto* dkBtns = new QHBoxLayout;
    duckAddBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("添加数据文件")), dkPage);
    duckAddBtn_->setObjectName(QStringLiteral("duckDbAddImportFileBtn"));
    duckRemoveBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("移除")), dkPage);
    duckClearBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("清空")), dkPage);
    dkBtns->addWidget(duckAddBtn_);
    dkBtns->addWidget(duckRemoveBtn_);
    dkBtns->addWidget(duckClearBtn_);
    dkBtns->addStretch();
    dkLay->addLayout(dkBtns);
    dkLay->addStretch(1);
    optionsStack_->addWidget(dkPage);

    // Page 3: H2
    auto* h2Page = new QWidget(optionsStack_);
    auto* h2Grid = new QGridLayout(h2Page);
    h2Grid->setContentsMargins(0, 0, 0, 0);
    h2Grid->setHorizontalSpacing(10);
    h2Grid->setVerticalSpacing(6);
    h2Grid->setColumnMinimumWidth(0, 88);
    h2Grid->setColumnStretch(1, 1);
    h2CompatMode_ = new quesail::ui::Select(h2Page);
    h2CompatMode_->addItem(quesail::trText(QStringLiteral("默认")), QString{});
    h2CompatMode_->addItem(QStringLiteral("MySQL"), QStringLiteral("MySQL"));
    h2CompatMode_->addItem(QStringLiteral("PostgreSQL"), QStringLiteral("PostgreSQL"));
    h2CompatMode_->addItem(QStringLiteral("Oracle"), QStringLiteral("Oracle"));
    h2User_ = new quesail::ui::TextInput(QStringLiteral("sa"), h2Page);
    h2Password_ = new quesail::ui::TextInput(h2Page);
    h2Password_->setEchoMode(QLineEdit::Password);
    h2Password_->setPlaceholderText(quesail::trText(QStringLiteral("可选，不保存到日志或明文配置")));
    h2Grid->addWidget(new QLabel(quesail::trText(QStringLiteral("兼容模式")), h2Page), 0, 0);
    h2Grid->addWidget(h2CompatMode_, 0, 1);
    h2Grid->addWidget(new QLabel(quesail::trText(QStringLiteral("用户名")), h2Page), 1, 0);
    h2Grid->addWidget(h2User_, 1, 1);
    h2Grid->addWidget(new QLabel(quesail::trText(QStringLiteral("密码")), h2Page), 2, 0);
    h2Grid->addWidget(h2Password_, 2, 1);
    h2Grid->setRowStretch(3, 1);
    optionsStack_->addWidget(h2Page);

    // Page 4: H2 2.1 Legacy
    auto* h2LegPage = new QWidget(optionsStack_);
    auto* h2LegGrid = new QGridLayout(h2LegPage);
    h2LegGrid->setContentsMargins(0, 0, 0, 0);
    h2LegGrid->setHorizontalSpacing(10);
    h2LegGrid->setVerticalSpacing(6);
    h2LegGrid->setColumnMinimumWidth(0, 88);
    h2LegGrid->setColumnStretch(1, 1);
    h2LegacyCompatMode_ = new quesail::ui::Select(h2LegPage);
    h2LegacyCompatMode_->setObjectName(QStringLiteral("localDbH2LegacyCompatMode"));
    h2LegacyCompatMode_->addItem(quesail::trText(QStringLiteral("H2 1.x Legacy")), QStringLiteral("LEGACY"));
    h2LegacyCompatMode_->addItem(quesail::trText(QStringLiteral("默认")), QString{});
    h2LegacyCompatMode_->addItem(QStringLiteral("MySQL"), QStringLiteral("MySQL"));
    h2LegacyCompatMode_->addItem(QStringLiteral("PostgreSQL"), QStringLiteral("PostgreSQL"));
    h2LegacyCompatMode_->addItem(QStringLiteral("Oracle"), QStringLiteral("Oracle"));
    h2LegacyUser_ = new quesail::ui::TextInput(QStringLiteral("sa"), h2LegPage);
    h2LegacyPassword_ = new quesail::ui::TextInput(h2LegPage);
    h2LegacyPassword_->setEchoMode(QLineEdit::Password);
    h2LegacyPassword_->setPlaceholderText(quesail::trText(QStringLiteral("可选，不保存到日志或明文配置")));
    auto* h2LegNote = new QLabel(quesail::trText(QStringLiteral("使用 H2 2.1 Legacy JDBC 驱动（h2-2.1.214.jar）创建兼容老版格式的 .mv.db 单文件库。")), h2LegPage);
    h2LegNote->setObjectName(QStringLiteral("localDbMuted"));
    h2LegNote->setWordWrap(true);
    h2LegGrid->addWidget(new QLabel(quesail::trText(QStringLiteral("兼容模式")), h2LegPage), 0, 0);
    h2LegGrid->addWidget(h2LegacyCompatMode_, 0, 1);
    h2LegGrid->addWidget(new QLabel(quesail::trText(QStringLiteral("用户名")), h2LegPage), 1, 0);
    h2LegGrid->addWidget(h2LegacyUser_, 1, 1);
    h2LegGrid->addWidget(new QLabel(quesail::trText(QStringLiteral("密码")), h2LegPage), 2, 0);
    h2LegGrid->addWidget(h2LegacyPassword_, 2, 1);
    h2LegGrid->addWidget(h2LegNote, 3, 0, 1, 2);
    h2LegGrid->setRowStretch(4, 1);
    optionsStack_->addWidget(h2LegPage);

    // Page 5: HSQLDB
    auto* hsqlPage = new QWidget(optionsStack_);
    auto* hsqlGrid = new QGridLayout(hsqlPage);
    hsqlGrid->setContentsMargins(0, 0, 0, 0);
    hsqlGrid->setHorizontalSpacing(10);
    hsqlGrid->setVerticalSpacing(6);
    hsqlGrid->setColumnMinimumWidth(0, 88);
    hsqlGrid->setColumnStretch(1, 1);
    hsqlUser_ = new quesail::ui::TextInput(QStringLiteral("SA"), hsqlPage);
    hsqlPassword_ = new quesail::ui::TextInput(hsqlPage);
    hsqlPassword_->setEchoMode(QLineEdit::Password);
    hsqlPassword_->setPlaceholderText(quesail::trText(QStringLiteral("可选")));
    auto* hsqlNote = new QLabel(quesail::trText(QStringLiteral("将在目标子目录中生成 .properties / .script 等多文件数据库。")), hsqlPage);
    hsqlNote->setObjectName(QStringLiteral("localDbMuted"));
    hsqlNote->setWordWrap(true);
    hsqlGrid->addWidget(new QLabel(quesail::trText(QStringLiteral("用户名")), hsqlPage), 0, 0);
    hsqlGrid->addWidget(hsqlUser_, 0, 1);
    hsqlGrid->addWidget(new QLabel(quesail::trText(QStringLiteral("密码")), hsqlPage), 1, 0);
    hsqlGrid->addWidget(hsqlPassword_, 1, 1);
    hsqlGrid->addWidget(hsqlNote, 2, 0, 1, 2);
    hsqlGrid->setRowStretch(3, 1);
    optionsStack_->addWidget(hsqlPage);

    // Page 6: Derby
    auto* derbyPage = new QWidget(optionsStack_);
    auto* derbyGrid = new QGridLayout(derbyPage);
    derbyGrid->setContentsMargins(0, 0, 0, 0);
    derbyGrid->setHorizontalSpacing(10);
    derbyGrid->setVerticalSpacing(6);
    derbyGrid->setColumnMinimumWidth(0, 88);
    derbyGrid->setColumnStretch(1, 1);
    derbyUser_ = new quesail::ui::TextInput(derbyPage);
    derbyUser_->setPlaceholderText(quesail::trText(QStringLiteral("可选")));
    derbyPassword_ = new quesail::ui::TextInput(derbyPage);
    derbyPassword_->setEchoMode(QLineEdit::Password);
    derbyPassword_->setPlaceholderText(quesail::trText(QStringLiteral("可选")));
    auto* derbyNote = new QLabel(quesail::trText(QStringLiteral("将在目标目录中创建 Apache Derby 嵌入式数据库目录结构。")), derbyPage);
    derbyNote->setObjectName(QStringLiteral("localDbMuted"));
    derbyNote->setWordWrap(true);
    derbyGrid->addWidget(new QLabel(quesail::trText(QStringLiteral("用户名")), derbyPage), 0, 0);
    derbyGrid->addWidget(derbyUser_, 0, 1);
    derbyGrid->addWidget(new QLabel(quesail::trText(QStringLiteral("密码")), derbyPage), 1, 0);
    derbyGrid->addWidget(derbyPassword_, 1, 1);
    derbyGrid->addWidget(derbyNote, 2, 0, 1, 2);
    derbyGrid->setRowStretch(3, 1);
    optionsStack_->addWidget(derbyPage);

    // Page 7: Firebird Embedded
    auto* fbPage = new QWidget(optionsStack_);
    auto* fbGrid = new QGridLayout(fbPage);
    fbGrid->setContentsMargins(0, 0, 0, 0);
    fbGrid->setHorizontalSpacing(10);
    fbGrid->setVerticalSpacing(6);
    fbGrid->setColumnMinimumWidth(0, 88);
    fbGrid->setColumnStretch(1, 1);
    firebirdCharset_ = new quesail::ui::Select(fbPage);
    firebirdCharset_->setObjectName(QStringLiteral("localDbFirebirdCharset"));
    firebirdCharset_->addItem(QStringLiteral("UTF8"), QStringLiteral("UTF8"));
    firebirdCharset_->addItem(QStringLiteral("NONE"), QStringLiteral("NONE"));
    firebirdCharset_->addItem(QStringLiteral("ISO8859_1"), QStringLiteral("ISO8859_1"));
    firebirdPageSize_ = new quesail::ui::Select(fbPage);
    firebirdPageSize_->setObjectName(QStringLiteral("localDbFirebirdPageSize"));
    for (int sz : {4096, 8192, 16384, 32768})
        firebirdPageSize_->addItem(QString::number(sz), sz);
    firebirdPageSize_->setCurrentIndex(1); // 8192 default
    auto* fbTopRow = new QHBoxLayout;
    fbTopRow->setContentsMargins(0, 0, 0, 0);
    fbTopRow->setSpacing(8);
    fbTopRow->addWidget(firebirdCharset_);
    fbTopRow->addSpacing(12);
    fbTopRow->addWidget(new QLabel(quesail::trText(QStringLiteral("页大小")), fbPage));
    fbTopRow->addWidget(firebirdPageSize_);
    fbTopRow->addStretch();
    firebirdRuntimeDir_ = new quesail::ui::TextInput(fbPage);
    firebirdRuntimeDir_->setObjectName(QStringLiteral("localDbFirebirdRuntimeDir"));
    firebirdRuntimeDir_->setPlaceholderText(quesail::trText(QStringLiteral("留空自动检测，或选择 Firebird 安装目录")));
    firebirdRuntimeBrowseBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("选择目录")), fbPage);
    firebirdRuntimeBrowseBtn_->setObjectName(QStringLiteral("localDbFirebirdRuntimeBrowseBtn"));
    firebirdRuntimeBrowseBtn_->setIcon(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Folder, false));
    auto* fbRuntimeRow = new QHBoxLayout;
    fbRuntimeRow->setContentsMargins(0, 0, 0, 0);
    fbRuntimeRow->setSpacing(6);
    fbRuntimeRow->addWidget(firebirdRuntimeDir_, 1);
    fbRuntimeRow->addWidget(firebirdRuntimeBrowseBtn_);
    auto* fbNote = new QLabel(quesail::trText(QStringLiteral("使用 Firebird Engine13 原生嵌入式模式直接打开或创建本地 .fdb 文件（免启动服务）。")), fbPage);
    fbNote->setObjectName(QStringLiteral("localDbMuted"));
    fbNote->setWordWrap(true);
    fbGrid->addWidget(new QLabel(quesail::trText(QStringLiteral("字符集")), fbPage), 0, 0);
    fbGrid->addLayout(fbTopRow, 0, 1);
    fbGrid->addWidget(new QLabel(quesail::trText(QStringLiteral("运行目录")), fbPage), 1, 0);
    fbGrid->addLayout(fbRuntimeRow, 1, 1);
    fbGrid->addWidget(fbNote, 2, 0, 1, 2);
    fbGrid->setRowStretch(3, 1);
    optionsStack_->addWidget(fbPage);

    // Page 8: Microsoft Access
    auto* accessPage = new QWidget(optionsStack_);
    auto* accessGrid = new QGridLayout(accessPage);
    accessGrid->setContentsMargins(0, 0, 0, 0);
    accessGrid->setHorizontalSpacing(10);
    accessGrid->setVerticalSpacing(6);
    accessGrid->setColumnMinimumWidth(0, 88);
    accessGrid->setColumnStretch(1, 1);
    accessFormat_ = new quesail::ui::Select(accessPage);
    accessFormat_->setObjectName(QStringLiteral("localDbAccessFormat"));
    accessFormat_->addItem(QStringLiteral("Access 2010+ (.accdb)"), QStringLiteral("V2010"));
    accessFormat_->addItem(QStringLiteral("Access 2007 (.accdb)"), QStringLiteral("V2007"));
    accessFormat_->addItem(QStringLiteral("Access 2003 (.mdb)"), QStringLiteral("V2003"));
    accessFormat_->addItem(QStringLiteral("Access 2000 (.mdb)"), QStringLiteral("V2000"));
    auto* accessNote = new QLabel(
        quesail::trText(QStringLiteral("通过 UCanAccess JDBC 跨平台创建标准空 Access 文件（无需安装 Microsoft Office）。")),
        accessPage);
    accessNote->setObjectName(QStringLiteral("localDbMuted"));
    accessNote->setWordWrap(true);
    accessGrid->addWidget(new QLabel(quesail::trText(QStringLiteral("文件格式")), accessPage), 0, 0);
    accessGrid->addWidget(accessFormat_, 0, 1);
    accessGrid->addWidget(accessNote, 1, 0, 1, 2);
    accessGrid->setRowStretch(2, 1);
    optionsStack_->addWidget(accessPage);

    optLay->addWidget(optionsStack_);
    root->addWidget(optCard, 1);

    // Footer
    resultLabel_ = new QLabel(this);
    resultLabel_->setObjectName(QStringLiteral("localDbResultLabel"));
    resultLabel_->setWordWrap(true);
    resultLabel_->hide();
    root->addWidget(resultLabel_);

    auto* footer = new QHBoxLayout;
    preflightBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("预检")), this);
    preflightBtn_->setObjectName(QStringLiteral("localDbPreflightBtn"));
    cancelBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("取消")), this);
    createBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("创建并保存")), this);
    createBtn_->setObjectName(QStringLiteral("localDbCreateSubmitBtn"));
    createBtn_->setProperty("primary", true);
    footer->addWidget(preflightBtn_);
    footer->addStretch();
    footer->addWidget(cancelBtn_);
    footer->addWidget(createBtn_);
    root->addLayout(footer);

    connect(dirBrowseBtn_, &QPushButton::clicked, this, [this] {
        const QString dir = QFileDialog::getExistingDirectory(
            this, quesail::trText(QStringLiteral("选择保存目录")),
            dirInput_->text().trimmed().isEmpty() ? defaultLocalDir() : dirInput_->text().trimmed());
        if (!dir.isEmpty())
            dirInput_->setText(dir);
    });
    connect(dbNameInput_, &QLineEdit::textChanged, this, [this] { updatePathPreview(); });
    connect(dirInput_, &QLineEdit::textChanged, this, [this] { updatePathPreview(); });
    connect(duckAddBtn_, &QPushButton::clicked, this, [this] {
        const QStringList files = QFileDialog::getOpenFileNames(
            this, quesail::trText(QStringLiteral("选择待导入的数据文件")),
            quesail::ui::defaultOpenDirectory(this, dirInput_->text()),
            quesail::trText(QStringLiteral("数据文件 (*.csv *.tsv *.parquet *.json *.ndjson *.jsonl);;所有文件 (*)")));
        for (const QString& f : files) {
            if (duckImportList_->findItems(f, Qt::MatchExactly).isEmpty())
                duckImportList_->addItem(f);
        }
    });
    connect(duckRemoveBtn_, &QPushButton::clicked, this, [this] {
        for (auto* item : duckImportList_->selectedItems())
            delete item;
    });
    connect(duckClearBtn_, &QPushButton::clicked, duckImportList_, &QListWidget::clear);
    connect(firebirdRuntimeBrowseBtn_, &QPushButton::clicked, this, [this] {
        const QString dir = QFileDialog::getExistingDirectory(
            this, quesail::trText(QStringLiteral("选择 Firebird Embedded 安装目录")),
            firebirdRuntimeDir_->text().trimmed());
        if (!dir.isEmpty())
            firebirdRuntimeDir_->setText(dir);
    });
    connect(firebirdRuntimeDir_, &QLineEdit::textChanged, this, [this] {
        if (selectedDriver_ == quesail::DatabaseKind::Firebird)
            refreshDriverStatus();
    });
    connect(sqlCipherLibBrowseBtn_, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, quesail::trText(QStringLiteral("选择 SQLCipher 动态库")),
            sqlCipherLibPath_->text().trimmed(),
            QStringLiteral("Dynamic Library (*.dylib *.so* *.dll);;*"));
        if (!path.isEmpty())
            sqlCipherLibPath_->setText(path);
    });
    connect(sqlCipherLibPath_, &QLineEdit::textChanged, this, [this] {
        if (selectedDriver_ == quesail::DatabaseKind::SQLite && selectedSqlCipher_)
            refreshDriverStatus();
    });
    connect(accessFormat_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        if (selectedDriver_ == quesail::DatabaseKind::Access)
            updatePathPreview();
    });
    connect(preflightBtn_, &QPushButton::clicked, this, [this] {
        const auto& c = quesail::activeThemeSpec().colors;
        if (selectedDriver_ == quesail::DatabaseKind::SQLite && selectedSqlCipher_ &&
            sqlCipherPassword_->text() != sqlCipherConfirmPassword_->text()) {
            setFeedback(quesail::trText(QStringLiteral("两次输入的加密密钥不一致。")), c.danger);
            return;
        }
        const auto check = quesail::preflightLocalDatabaseCreate(buildOptions());
        setFeedback(check.message, check.ok ? c.success : c.danger);
    });
    connect(cancelBtn_, &QPushButton::clicked, this, &NewLocalDatabaseDialog::reject);
    connect(createBtn_, &QPushButton::clicked, this, &NewLocalDatabaseDialog::handleCreateClicked);
}

void NewLocalDatabaseDialog::selectEngine(quesail::DatabaseKind kind, bool sqlCipher) {
    selectedDriver_ = kind;
    selectedSqlCipher_ = (kind == quesail::DatabaseKind::SQLite && sqlCipher);
    for (auto* btn : std::as_const(engineButtons_)) {
        if (btn) {
            btn->setChecked(btn->property("engineKind").toInt() == int(kind) &&
                            btn->property("engineSqlCipher").toBool() == selectedSqlCipher_);
        }
    }
    const int pageIdx = (kind == quesail::DatabaseKind::SQLite && !selectedSqlCipher_) ? 0
                      : (kind == quesail::DatabaseKind::SQLite && selectedSqlCipher_) ? 1
                      : kind == quesail::DatabaseKind::DuckDb ? 2
                      : kind == quesail::DatabaseKind::H2 ? 3
                      : kind == quesail::DatabaseKind::H2Legacy ? 4
                      : kind == quesail::DatabaseKind::HsqlDb ? 5
                      : kind == quesail::DatabaseKind::Derby ? 6
                      : kind == quesail::DatabaseKind::Firebird ? 7
                      : 8;
    optionsStack_->setCurrentIndex(pageIdx);
    refreshDriverStatus();
    updatePathPreview();
    setFeedback({});
}

void NewLocalDatabaseDialog::refreshDriverStatus() {
    QString hint;
    const QString fbRoot = firebirdRuntimeDir_ ? firebirdRuntimeDir_->text().trimmed() : QString{};
    const QString cipherLib = sqlCipherLibPath_ ? sqlCipherLibPath_->text().trimmed() : QString{};
    const bool ready = engineReady(selectedDriver_, selectedSqlCipher_, customJdbcJar_, fbRoot, cipherLib, &hint);
    const bool fbDownloading = firebirdInstaller_ && firebirdInstaller_->isRunning();
    const bool scDownloading = sqlCipherInstaller_ && sqlCipherInstaller_->isRunning();
    auto refreshGeometry = [this] {
        if (auto* driverRowHost = findChild<QWidget*>(QStringLiteral("localDbDriverRow")))
            driverRowHost->updateGeometry();
        if (auto* engineCard = findChild<QWidget*>(QStringLiteral("localDbEngineCard")))
            engineCard->updateGeometry();
        if (auto* lay = layout())
            lay->activate();
    };
    if (selectedDriver_ == quesail::DatabaseKind::Firebird) {
        openDriversBtn_->hide();
        downloadSqlCipherBtn_->hide();
        cancelSqlCipherDownloadBtn_->hide();
        if (!fbDownloading)
            driverStatusLabel_->setText(hint);
        const bool canAutoDownload = !quesail::driverDownload(quesail::DriverPackage::FirebirdEmbedded).asset.isEmpty();
        downloadFirebirdBtn_->setVisible(!fbDownloading && !ready && canAutoDownload);
        cancelFirebirdDownloadBtn_->setVisible(fbDownloading);
        firebirdDownloadProgress_->setVisible(fbDownloading);
        refreshGeometry();
        return;
    }
    if (selectedDriver_ == quesail::DatabaseKind::SQLite && selectedSqlCipher_) {
        openDriversBtn_->hide();
        downloadFirebirdBtn_->hide();
        cancelFirebirdDownloadBtn_->hide();
        if (!scDownloading)
            driverStatusLabel_->setText(hint);
        const bool canAutoDownload = !quesail::driverDownload(quesail::DriverPackage::SqlCipher).asset.isEmpty();
        downloadSqlCipherBtn_->setVisible(!scDownloading && !ready && canAutoDownload);
        cancelSqlCipherDownloadBtn_->setVisible(scDownloading);
        firebirdDownloadProgress_->setVisible(scDownloading);
        refreshGeometry();
        return;
    }
    driverStatusLabel_->setText(hint);
    downloadFirebirdBtn_->hide();
    cancelFirebirdDownloadBtn_->hide();
    downloadSqlCipherBtn_->hide();
    cancelSqlCipherDownloadBtn_->hide();
    firebirdDownloadProgress_->hide();
    openDriversBtn_->setVisible(!ready);
    refreshGeometry();
}

void NewLocalDatabaseDialog::startFirebirdEmbeddedDownload() {
    if (busy_ || (firebirdInstaller_ && firebirdInstaller_->isRunning()))
        return;
    if (!firebirdInstaller_) {
        firebirdInstaller_ = new quesail::ui::FirebirdEmbeddedInstaller(this);
        connect(firebirdInstaller_, &quesail::ui::FirebirdEmbeddedInstaller::progressChanged, this,
                [this](int percent, const QString& statusText) {
                    driverStatusLabel_->setText(statusText);
                    if (percent < 0) {
                        firebirdDownloadProgress_->setRange(0, 0);
                    } else {
                        firebirdDownloadProgress_->setRange(0, 100);
                        firebirdDownloadProgress_->setValue(percent);
                    }
                });
        connect(firebirdInstaller_, &quesail::ui::FirebirdEmbeddedInstaller::finished, this,
                [this](bool ok, const QString& rootDir, const QString& message) {
                    setBusy(false);
                    const auto& c = quesail::activeThemeSpec().colors;
                    if (ok && !rootDir.isEmpty() && firebirdRuntimeDir_)
                        firebirdRuntimeDir_->clear();
                    refreshDriverStatus();
                    setFeedback(message, ok ? c.success : c.danger);
                });
    }
    setFeedback({});
    setBusy(true);
    firebirdDownloadProgress_->setRange(0, 100);
    firebirdDownloadProgress_->setValue(0);
    downloadFirebirdBtn_->hide();
    cancelFirebirdDownloadBtn_->show();
    firebirdDownloadProgress_->show();
    firebirdInstaller_->start();
}

void NewLocalDatabaseDialog::startSqlCipherDownload() {
    if (busy_ || (sqlCipherInstaller_ && sqlCipherInstaller_->isRunning()))
        return;
    if (!sqlCipherInstaller_) {
        sqlCipherInstaller_ = new quesail::ui::SqlCipherInstaller(this);
        connect(sqlCipherInstaller_, &quesail::ui::SqlCipherInstaller::progressChanged, this,
                [this](int percent, const QString& statusText) {
                    driverStatusLabel_->setText(statusText);
                    if (percent < 0) {
                        firebirdDownloadProgress_->setRange(0, 0);
                    } else {
                        firebirdDownloadProgress_->setRange(0, 100);
                        firebirdDownloadProgress_->setValue(percent);
                    }
                });
        connect(sqlCipherInstaller_, &quesail::ui::SqlCipherInstaller::finished, this,
                [this](bool ok, const QString& libPath, const QString& message) {
                    setBusy(false);
                    const auto& c = quesail::activeThemeSpec().colors;
                    if (ok && !libPath.isEmpty() && sqlCipherLibPath_)
                        sqlCipherLibPath_->clear();
                    refreshDriverStatus();
                    setFeedback(message, ok ? c.success : c.danger);
                });
    }
    setFeedback({});
    setBusy(true);
    firebirdDownloadProgress_->setRange(0, 100);
    firebirdDownloadProgress_->setValue(0);
    downloadSqlCipherBtn_->hide();
    cancelSqlCipherDownloadBtn_->show();
    firebirdDownloadProgress_->show();
    sqlCipherInstaller_->start();
}

void NewLocalDatabaseDialog::resumeAfterDriverManagement(const QString& jar) {
    if (!jar.trimmed().isEmpty())
        customJdbcJar_ = jar.trimmed();
    refreshDriverStatus();
}

void NewLocalDatabaseDialog::updatePathPreview() {
    const QString name = dbNameInput_->text().trimmed();
    const QString dir = dirInput_->text().trimmed();
    if (name.isEmpty() || dir.isEmpty()) {
        pathPreview_->setText(quesail::trText(QStringLiteral("请填写数据库名称并选择保存目录。")));
        return;
    }
    const QString raw = QDir(dir).filePath(name);
    const QString norm = quesail::normalizeLocalDatabasePathForOptions(buildOptions());
    pathPreview_->setText(norm);
}

quesail::LocalDatabaseCreateOptions NewLocalDatabaseDialog::buildOptions() const {
    quesail::LocalDatabaseCreateOptions opts;
    opts.driver = selectedDriver_;
    const QString name = dbNameInput_->text().trimmed();
    const QString dir = dirInput_->text().trimmed();
    opts.targetPath = (name.isEmpty() || dir.isEmpty()) ? QString{} : QDir(dir).filePath(name);
    opts.jdbcDriverJar = customJdbcJar_;
    if (selectedDriver_ == quesail::DatabaseKind::SQLite) {
        if (selectedSqlCipher_) {
            opts.sqliteEncrypt = true;
            opts.sqliteJournalMode = static_cast<quesail::SqliteJournalMode>(sqlCipherJournal_->currentData().toInt());
            opts.sqliteForeignKeys = sqlCipherForeignKeys_->isChecked();
            opts.sqlCipherCompatibility = sqlCipherCompat_->currentData().toInt();
            opts.sqlCipherPageSize = sqlCipherPageSize_->currentData().toInt();
            opts.sqlCipherKdfIter = sqlCipherKdfIter_->value();
            opts.sqlCipherLibraryPath = sqlCipherLibPath_->text().trimmed();
            opts.password = sqlCipherPassword_->text();
        } else {
            opts.sqliteJournalMode = static_cast<quesail::SqliteJournalMode>(sqliteJournal_->currentData().toInt());
            opts.sqlitePageSize = sqlitePageSize_->currentData().toInt();
            opts.sqliteForeignKeys = sqliteForeignKeys_->isChecked();
        }
    } else if (selectedDriver_ == quesail::DatabaseKind::DuckDb) {
        for (int i = 0; i < duckImportList_->count(); ++i)
            opts.duckDbImportFiles.append(duckImportList_->item(i)->text());
    } else if (selectedDriver_ == quesail::DatabaseKind::H2) {
        opts.h2CompatibilityMode = h2CompatMode_->currentData().toString();
        opts.user = h2User_->text().trimmed().isEmpty() ? QStringLiteral("sa") : h2User_->text().trimmed();
        opts.password = h2Password_->text();
    } else if (selectedDriver_ == quesail::DatabaseKind::H2Legacy) {
        opts.h2CompatibilityMode = h2LegacyCompatMode_->currentData().toString();
        opts.user = h2LegacyUser_->text().trimmed().isEmpty() ? QStringLiteral("sa") : h2LegacyUser_->text().trimmed();
        opts.password = h2LegacyPassword_->text();
    } else if (selectedDriver_ == quesail::DatabaseKind::HsqlDb) {
        opts.user = hsqlUser_->text().trimmed().isEmpty() ? QStringLiteral("SA") : hsqlUser_->text().trimmed();
        opts.password = hsqlPassword_->text();
    } else if (selectedDriver_ == quesail::DatabaseKind::Derby) {
        opts.user = derbyUser_->text().trimmed();
        opts.password = derbyPassword_->text();
    } else if (selectedDriver_ == quesail::DatabaseKind::Firebird) {
        opts.user = QStringLiteral("SYSDBA");
        opts.firebirdCharset = firebirdCharset_ ? firebirdCharset_->currentData().toString() : QStringLiteral("UTF8");
        opts.firebirdPageSize = firebirdPageSize_ ? firebirdPageSize_->currentData().toInt() : 8192;
        opts.firebirdEmbeddedRoot = firebirdRuntimeDir_ ? firebirdRuntimeDir_->text().trimmed() : QString{};
    } else if (selectedDriver_ == quesail::DatabaseKind::Access) {
        opts.accessFormatVersion = accessFormat_ ? accessFormat_->currentData().toString() : QStringLiteral("V2010");
    }
    return opts;
}

void NewLocalDatabaseDialog::setBusy(bool busy) {
    busy_ = busy;
    createBtn_->setEnabled(!busy);
    preflightBtn_->setEnabled(!busy);
    openDriversBtn_->setEnabled(!busy);
    if (downloadFirebirdBtn_)
        downloadFirebirdBtn_->setEnabled(!busy);
    if (downloadSqlCipherBtn_)
        downloadSqlCipherBtn_->setEnabled(!busy);
    for (auto* btn : std::as_const(engineButtons_)) {
        if (btn) btn->setEnabled(!busy);
    }
}

void NewLocalDatabaseDialog::setFeedback(const QString& text, const QString& color) {
    resultLabel_->setText(text);
    resultLabel_->setVisible(!text.isEmpty());
    if (color.isEmpty())
        resultLabel_->setStyleSheet({});
    else
        resultLabel_->setStyleSheet(QStringLiteral("color:%1;").arg(color));
}

void NewLocalDatabaseDialog::handleCreateClicked() {
    if (busy_)
        return;
    const auto& c = quesail::activeThemeSpec().colors;
    if (selectedDriver_ == quesail::DatabaseKind::SQLite && selectedSqlCipher_ &&
        sqlCipherPassword_->text() != sqlCipherConfirmPassword_->text()) {
        setFeedback(quesail::trText(QStringLiteral("两次输入的加密密钥不一致。")), c.danger);
        return;
    }
    auto opts = buildOptions();
    auto check = quesail::preflightLocalDatabaseCreate(opts);
    if (!check.ok) {
        if (!check.normalizedPath.isEmpty() && QFileInfo::exists(check.normalizedPath)) {
            const auto choice = quesail::ui::MessageDialog::question(
                this,
                quesail::trText(QStringLiteral("覆盖已有数据库")),
                quesail::trText(QStringLiteral("目标位置已存在：\n%1\n是否覆盖并创建新的数据库？")).arg(check.normalizedPath),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No);
            if (choice != QMessageBox::Yes)
                return;
            opts.overwriteExisting = true;
            check = quesail::preflightLocalDatabaseCreate(opts);
            if (!check.ok) {
                setFeedback(check.message, c.danger);
                return;
            }
        } else {
            setFeedback(check.message, c.danger);
            return;
        }
    }
    cancel_ = quesail::cancellation();
    setBusy(true);
    setFeedback(quesail::trText(QStringLiteral("正在创建本地数据库")));
    const QString connName = connNameInput_->text().trimmed();
    const QString groupId = groupSelect_->currentData().toString();
    LocalDatabaseCreatePanel::runCreateAsync(
        this, opts, cancel_,
        [this, opts, connName, groupId, danger = c.danger](const quesail::LocalDatabaseCreateResult& res) {
            setBusy(false);
            cancel_.reset();
            if (!res.ok) {
                setFeedback(res.message, danger);
                return;
            }
            createdProfile_ = quesail::buildCreatedLocalConnectionProfile(opts, res, connName, groupId);
            importedTables_ = res.importedTables;
            accept();
        });
}

void NewLocalDatabaseDialog::reject() {
    if (firebirdInstaller_ && firebirdInstaller_->isRunning())
        firebirdInstaller_->cancel();
    if (sqlCipherInstaller_ && sqlCipherInstaller_->isRunning())
        sqlCipherInstaller_->cancel();
    if (cancel_)
        cancel_->store(true);
    quesail::ui::Dialog::reject();
}
