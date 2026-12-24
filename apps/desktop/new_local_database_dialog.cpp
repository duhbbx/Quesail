// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "new_local_database_dialog.hpp"

#include "export_paths.hpp"
#include "firebird_embedded_installer.hpp"
#include "local_database_create_panel.hpp"
#include "message_dialog.hpp"
#include "theme_style.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/firebird_embedded.hpp"
#include "quesail/i18n.hpp"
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
    const char* title;
    const char* desc;
};

const QVector<EngineMeta>& localEngines() {
    static const QVector<EngineMeta> engines = {
        {quesail::DatabaseKind::SQLite, "SQLite", "单文件轻量关系库"},
        {quesail::DatabaseKind::DuckDb, "DuckDB", "本地 CSV / Parquet 分析"},
        {quesail::DatabaseKind::H2, "H2", "Java 生态单文件库"},
        {quesail::DatabaseKind::HsqlDb, "HSQLDB", "Java 嵌入式目录库"},
        {quesail::DatabaseKind::Derby, "Apache Derby", "纯 Java 嵌入式库"},
        {quesail::DatabaseKind::Firebird, "Firebird", "嵌入式单文件关系库 (.fdb)"},
    };
    return engines;
}

bool engineReady(quesail::DatabaseKind kind, const QString& customJar,
                 const QString& firebirdRoot, QString* hint = nullptr) {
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
        *hint = ok ? quesail::trText(QStringLiteral("JDBC 驱动已就绪。"))
                   : quesail::trText(QStringLiteral("尚未安装对应 JDBC 驱动。"));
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
                          QWidget* parent = nullptr)
        : quesail::ui::PushButton(QString{}, parent), icon_(icon), title_(title), desc_(desc) {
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
        path.addRoundedRect(cardRect, 8.0, 8.0);
        p.fillPath(path, bg);
        p.setPen(QPen(border, penWidth));
        p.drawPath(path);

        if (hasFocus() && enabled) {
            p.setPen(QPen(QColor(c.borderFocus), 1.0));
            p.drawRoundedRect(cardRect.adjusted(2.0, 2.0, -2.0, -2.0), 6.5, 6.5);
        }

        // Icon badge keeps dark logos crisp on both light and dark themes.
        const int badgeSize = 32;
        const QRectF badgeRect(11.0, (height() - badgeSize) / 2.0, badgeSize, badgeSize);
        p.setBrush(QColor(c.bgSurface));
        p.setPen(QPen(QColor(checked ? c.accentBorder : c.borderSubtle), 1.0));
        p.drawRoundedRect(badgeRect, 7.0, 7.0);
        if (!icon_.isNull()) {
            const int iconSz = 20;
            const QPixmap pm = icon_.pixmap(iconSz, iconSz, enabled ? QIcon::Normal : QIcon::Disabled);
            p.drawPixmap(int(badgeRect.center().x() - iconSz / 2.0),
                         int(badgeRect.center().y() - iconSz / 2.0),
                         iconSz, iconSz, pm);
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
};

} // namespace

NewLocalDatabaseDialog::NewLocalDatabaseDialog(const QVector<quesail::ConnectionGroup>& groups,
                                               const QString& defaultGroupId,
                                               QWidget* parent)
    : quesail::ui::Dialog(parent) {
    setObjectName(QStringLiteral("newLocalDatabaseDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("新建本地数据库")));
    resize(720, 680);
    setMinimumSize(640, 640);
    buildUi(groups, defaultGroupId);
    applyTheme();
    selectEngine(quesail::DatabaseKind::SQLite);
    if (layout()) {
        layout()->activate();
        const QSize minHint = layout()->minimumSize();
        setMinimumSize(qMax(660, minHint.width()), qMax(680, minHint.height()));
        resize(qMax(720, minimumWidth()), qMax(720, minimumHeight()));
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
            QFrame#localDbCard, QFrame[localDbCardRole="true"] { background:%3; border:1px solid %4; border-radius:10px; }
            QLabel#localDbSectionTitle { font-size:13px; font-weight:650; color:%2; }
            QLabel#localDbMuted { color:%5; }
            QLabel#localDbPathPreview { color:%6; font-weight:500; }
            QPushButton[localEngineCard="true"] {
                min-height:58px; padding:0px; margin:0px; border:0px; background:transparent;
            }
            QListWidget#duckDbImportList {
                background:%7; border:1px solid %4; border-radius:6px; color:%2;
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
    engineLay->setContentsMargins(14, 12, 14, 12);
    engineLay->setSpacing(10);
    auto* eTitle = new QLabel(quesail::trText(QStringLiteral("选择数据库引擎")), engineCard);
    eTitle->setObjectName(QStringLiteral("localDbSectionTitle"));
    engineLay->addWidget(eTitle);

    auto* cardsHost = new QWidget(engineCard);
    auto* cardsCol = new QVBoxLayout(cardsHost);
    cardsCol->setContentsMargins(0, 0, 0, 0);
    cardsCol->setSpacing(10);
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
                    rowWidget);
                btn->setObjectName(QStringLiteral("localEngine_%1").arg(quesail::databaseKindKey(meta.kind)));
                btn->setProperty("localEngineCard", true);
                btn->setProperty("engineKind", int(meta.kind));
                rowHeight = qMax(rowHeight, btn->minimumHeight());
                connect(btn, &QPushButton::clicked, this, [this, kind = meta.kind] { selectEngine(kind); });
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
            totalCardsH += 10;
        cardsCol->addWidget(rowWidget);
    }
    cardsHost->setFixedHeight(totalCardsH);
    engineLay->addWidget(cardsHost);

    auto* driverRowHost = new QWidget(engineCard);
    driverRowHost->setObjectName(QStringLiteral("localDbDriverRow"));
    driverRowHost->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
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
    driverRow->addWidget(driverStatusLabel_, 1, Qt::AlignVCenter);
    driverRow->addWidget(openDriversBtn_, 0, Qt::AlignVCenter);
    driverRow->addWidget(downloadFirebirdBtn_, 0, Qt::AlignVCenter);
    driverRow->addWidget(cancelFirebirdDownloadBtn_, 0, Qt::AlignVCenter);
    driverRowHost->setMinimumHeight(qMax(28, qMax(openDriversBtn_->sizeHint().height(), downloadFirebirdBtn_->sizeHint().height())));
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

    // Page 1: DuckDB + initial file import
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

    // Page 2: H2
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

    // Page 3: HSQLDB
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

    // Page 4: Derby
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

    // Page 5: Firebird Embedded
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
    connect(preflightBtn_, &QPushButton::clicked, this, [this] {
        const auto check = quesail::preflightLocalDatabaseCreate(buildOptions());
        const auto& c = quesail::activeThemeSpec().colors;
        setFeedback(check.message, check.ok ? c.success : c.danger);
    });
    connect(cancelBtn_, &QPushButton::clicked, this, &NewLocalDatabaseDialog::reject);
    connect(createBtn_, &QPushButton::clicked, this, &NewLocalDatabaseDialog::handleCreateClicked);
}

void NewLocalDatabaseDialog::selectEngine(quesail::DatabaseKind kind) {
    selectedDriver_ = kind;
    for (auto* btn : std::as_const(engineButtons_)) {
        if (btn)
            btn->setChecked(btn->property("engineKind").toInt() == int(kind));
    }
    const int pageIdx = kind == quesail::DatabaseKind::SQLite ? 0
                      : kind == quesail::DatabaseKind::DuckDb ? 1
                      : kind == quesail::DatabaseKind::H2 ? 2
                      : kind == quesail::DatabaseKind::HsqlDb ? 3
                      : kind == quesail::DatabaseKind::Derby ? 4
                      : 5;
    optionsStack_->setCurrentIndex(pageIdx);
    refreshDriverStatus();
    updatePathPreview();
    setFeedback({});
}

void NewLocalDatabaseDialog::refreshDriverStatus() {
    QString hint;
    const QString fbRoot = firebirdRuntimeDir_ ? firebirdRuntimeDir_->text().trimmed() : QString{};
    const bool ready = engineReady(selectedDriver_, customJdbcJar_, fbRoot, &hint);
    const bool fbDownloading = firebirdInstaller_ && firebirdInstaller_->isRunning();
    if (selectedDriver_ == quesail::DatabaseKind::Firebird) {
        openDriversBtn_->hide();
        if (!fbDownloading)
            driverStatusLabel_->setText(hint);
        const bool canAutoDownload = !quesail::driverDownload(quesail::DriverPackage::FirebirdEmbedded).asset.isEmpty();
        downloadFirebirdBtn_->setVisible(!fbDownloading && !ready && canAutoDownload);
        cancelFirebirdDownloadBtn_->setVisible(fbDownloading);
        firebirdDownloadProgress_->setVisible(fbDownloading);
        return;
    }
    driverStatusLabel_->setText(hint);
    downloadFirebirdBtn_->hide();
    cancelFirebirdDownloadBtn_->hide();
    firebirdDownloadProgress_->hide();
    openDriversBtn_->setVisible(!ready);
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
    const QString norm = quesail::normalizeLocalDatabasePath(selectedDriver_, raw);
    pathPreview_->setText(norm);
}

quesail::LocalDatabaseCreateOptions NewLocalDatabaseDialog::buildOptions() const {
    quesail::LocalDatabaseCreateOptions opts;
    opts.driver = selectedDriver_;
    const QString name = dbNameInput_->text().trimmed();
    const QString dir = dirInput_->text().trimmed();
    opts.targetPath = (name.isEmpty() || dir.isEmpty()) ? QString{} : QDir(dir).filePath(name);
    opts.sqliteJournalMode = static_cast<quesail::SqliteJournalMode>(sqliteJournal_->currentData().toInt());
    opts.sqlitePageSize = sqlitePageSize_->currentData().toInt();
    opts.sqliteForeignKeys = sqliteForeignKeys_->isChecked();
    opts.jdbcDriverJar = customJdbcJar_;
    if (selectedDriver_ == quesail::DatabaseKind::DuckDb) {
        for (int i = 0; i < duckImportList_->count(); ++i)
            opts.duckDbImportFiles.append(duckImportList_->item(i)->text());
    } else if (selectedDriver_ == quesail::DatabaseKind::H2) {
        opts.h2CompatibilityMode = h2CompatMode_->currentData().toString();
        opts.user = h2User_->text().trimmed().isEmpty() ? QStringLiteral("sa") : h2User_->text().trimmed();
        opts.password = h2Password_->text();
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
    auto opts = buildOptions();
    auto check = quesail::preflightLocalDatabaseCreate(opts);
    const auto& c = quesail::activeThemeSpec().colors;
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
    if (cancel_)
        cancel_->store(true);
    quesail::ui::Dialog::reject();
}
