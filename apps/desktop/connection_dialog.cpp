#include "quesail/vector_service.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "quesail/search_index.hpp"
#include "cluster_probe_dialog.hpp"
#include "connection_dialog.hpp"
#include "connection_dialog_scope.hpp"
#include "connection_jdbc_fill.hpp"
#include "quesail/jdbc_url_parser.hpp"
#include "quesail/sql_dialect_override.hpp"
#include "expired_password_dialog.hpp"
#include "connection_transport_tester.hpp"
#include "ssh_jump_route_dialog.hpp"
#include "local_database_create_panel.hpp"
#include "quesail/driver_packages.hpp"
#include "connection_search.hpp"
#include "cloud_secret_dialog.hpp"
#include "connection_categories.hpp"
#include "connection_form.hpp"
#include "export_paths.hpp"
#include "quesail/comm_tools.hpp"
#include "quesail/http_services.hpp"
#include "quesail/k8s_ldap_tools.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "quesail/native_wire_profiles.hpp"
#include "quesail/object_storage.hpp"
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontInfo>
#include <QGridLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QTreeWidget>
#include <QUrl>
#include <QListWidget>
#include <QMouseEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QResizeEvent>
#include <QStyle>
#include <QTextDocument>
#include <QTextLayout>
#include <QUuid>
#include "message_dialog.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/ssh_tunnel.hpp"
#include <QVBoxLayout>
#include <QCompleter>
#include <QStringListModel>
#include <functional>
#include <utility>

class ConnectionStatusLabel final : public QLabel {
public:
    explicit ConnectionStatusLabel(QWidget* parent) : QLabel(parent) {
        setObjectName("connectionTestResult");
        setTextFormat(Qt::PlainText);
        setTextInteractionFlags(Qt::TextSelectableByMouse);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        setFixedHeight(20);
    }

    void setMessageColor(const QString& color) {
        const auto& c = quesail::activeThemeSpec().colors;
        const QString tone = color == c.success ? QStringLiteral("success") : color == c.danger ? QStringLiteral("danger") : color == c.warning ? QStringLiteral("warning") : QString{};
        auto colors = palette();
        colors.setColor(QPalette::WindowText, color.isEmpty() ? QColor(c.textSecondary) : QColor(color));
        if (colors != palette()) setPalette(colors);
        if (property("resultTone").toString() != tone) { setProperty("resultTone", tone); if (auto* st = style()) { st->unpolish(this); st->polish(this); } update(); }
    }
    void setMessage(const QString& message) {
        message_ = message.simplified();
        setAccessibleDescription(message);
        setToolTip(message.isEmpty() ? QString{} : Qt::convertFromPlainText(message, Qt::WhiteSpaceNormal));
        updateText();
    }
protected:
    void resizeEvent(QResizeEvent* event) override { QLabel::resizeEvent(event); updateText(); }
private:
    void updateText() { setText(fontMetrics().elidedText(message_, Qt::ElideRight, contentsRect().width())); }
    QString message_;
};

namespace {
using K=quesail::DatabaseKind;
bool initialDatabaseOnOwnTab(K kind) {
    return quesail::isMySqlFamily(kind) || quesail::isAnalyticalMySql(kind) || kind == K::SQLServer;
}
bool listsInitialDatabases(K kind) {
    return initialDatabaseOnOwnTab(kind) || quesail::usesNativePostgres(kind) ||
        quesail::usesPostgresDatabaseCatalogJdbc(kind) || quesail::isMongoFamily(kind) ||
        kind == K::ClickHouse || kind == K::Databend;
}
using namespace quesail::ui::connectionForm;
using quesail::ui::ConnectionCategory;
using quesail::ui::connectionCategories;
using quesail::ui::connectionCategory;

QString formatDriverNote(const quesail::DriverInfo& info) {
    const QString provider = quesail::trText(info.provider);
    const QString status = quesail::trText(info.status);
    return status.isEmpty() ? provider : (provider + QLatin1Char('\n') + status);
}

class ConnectionTypeCard final : public quesail::ui::Button {
public:
    ConnectionTypeCard(K kind, std::function<void()> advance)
        : Button(quesail::databaseKindName(kind), "choose_" + quesail::databaseKindKey(kind)),
          advance_(std::move(advance)) {
        setProperty("connectionCard",true);
        setIcon(quesail::ui::databaseIcon(kind));
        setIconSize(QSize(48,48));
        setToolTip(text());
        setCheckable(true);
        setAutoExclusive(true);
        setMinimumSize(105,108);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
    }

    QSize sizeHint() const override { return minimumSize(); }

protected:
    void mouseDoubleClickEvent(QMouseEvent* event) override {
        if (event->button() != Qt::LeftButton || !hitButton(event->pos())) {
            Button::mouseDoubleClickEvent(event);
            return;
        }
        event->accept();
        setChecked(true);
        advance_();
    }

    void paintEvent(QPaintEvent*) override {
        QStyleOptionToolButton option;
        initStyleOption(&option);
        option.icon = {};
        option.text.clear();
        QPainter painter(this);
        style()->drawComplexControl(QStyle::CC_ToolButton, &option, &painter, this);

        const QSize imageSize = iconSize();
        const QRect image((width() - imageSize.width()) / 2, 12,
                          imageSize.width(), imageSize.height());
        icon().paint(&painter, image.adjusted(-2, -2, 2, 2), Qt::AlignCenter,
                     isEnabled() ? QIcon::Normal : QIcon::Disabled);
        const QRect captionRect = rect().adjusted(6, image.bottom() + 7, -6, -8);
        QTextLayout caption(text(), font(), this);
        QTextOption textOption(Qt::AlignHCenter);
        textOption.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        caption.setTextOption(textOption);

        QFont captionFont = font();
        qreal captionHeight;
        // Fit long names into two lines at the narrowest card width.
        for (int pixelSize = QFontInfo(captionFont).pixelSize(); ; --pixelSize) {
            caption.beginLayout();
            captionHeight = 0;
            for (QTextLine line = caption.createLine(); line.isValid(); line = caption.createLine()) {
                line.setLineWidth(captionRect.width());
                line.setPosition(QPointF(0, captionHeight));
                captionHeight += line.height();
            }
            caption.endLayout();
            if (caption.lineCount() <= 2 || pixelSize <= 1)
                break;
            captionFont.setPixelSize(pixelSize - 1);
            caption.setFont(captionFont);
        }
        painter.setPen(option.palette.color(QPalette::ButtonText));
        caption.draw(&painter, QPointF(captionRect.left(),
                                       captionRect.top() + (captionRect.height() - captionHeight) / 2));
    }

private:
    std::function<void()> advance_;
};

class ConnectionDiagram final : public QWidget {
public:
    explicit ConnectionDiagram(QWidget* parent):QWidget(parent){setFixedHeight(122);}
protected:
    void paintEvent(QPaintEvent*) override {
        const auto &col = quesail::activeThemeSpec().colors;
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);const int c=width()/2;
        p.setPen(QPen(QColor(col.border),2));p.drawLine(c-70,46,c+70,46);p.setBrush(QColor(col.border));p.drawEllipse(QPointF(c,46),3,3);
        p.setPen(QPen(QColor(col.textMuted),2));p.setBrush(QColor(col.bgSubtle));p.drawRoundedRect(QRectF(c-110,25,40,35),5,5);p.drawLine(c-100,69,c-80,69);p.drawLine(c-90,60,c-90,69);
        p.drawRect(QRectF(c+70,31,40,29));p.drawEllipse(QRectF(c+70,51,40,17));p.setBrush(QColor(col.bgHover));p.drawEllipse(QRectF(c+70,23,40,17));
        p.setPen(QColor(col.textSecondary));p.drawText(QRect(c-130,80,80,22),Qt::AlignCenter,"Quesail");p.drawText(QRect(c+50,80,80,22),Qt::AlignCenter,quesail::trText(QStringLiteral("数据库")));
    }
};

inline void applyConnectionDialogTheme(QWidget* dialog) {
    if (!dialog)
        return;
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;
    const QString css =
        QStringLiteral(R"(
            QDialog#connectionDialog { background:%1; color:%2; }
            QDialog#connectionDialog QWidget { font-size:13px; color:%2; }
            QWidget#connectionHeader, QWidget#connectionFooter { background:%3; border:0; }
            QWidget#connectionFooter { border-top:1px solid %4; }
            QDialog#connectionDialog QLabel#connectionTitle { font-size:22px; font-weight:650; color:%2; }
            QLabel#connectionBadge { background:%5; border:1px solid %6; border-radius:2px; }
            QDialog#connectionDialog QLabel#connectionSectionTitle { font-size:14px; font-weight:650; color:%2; }
            QDialog#connectionDialog QLabel#connectionHint, QDialog#connectionDialog QLabel#driverStatus,
            QDialog#connectionDialog QLabel#connectionTypeCount { color:%7; font-size:12px; }
            QFrame#connectionSection { background:%3; border:1px solid %4; border-radius:3px; }
            QWidget#connectionFormCanvas, QScrollArea#connectionFormScroll { background:%1; }
            QWidget#connectionFilters { background:%8; }
        )")
            .arg(c.bgCanvas, c.textPrimary, c.bgSurface, c.borderSubtle,
                 c.accentSoft, c.accentBorder, c.textSecondary, c.bgSubtle) +
        QStringLiteral("QDialog#connectionDialog QLabel#connectionTestResult, QDialog#connectionDialog QLabel#sshTestResult, QDialog#connectionDialog QLabel#sslTestResult { color:%1; } QDialog#connectionDialog QLabel#connectionTestResult[resultTone=\"success\"], QDialog#connectionDialog QLabel#sshTestResult[resultTone=\"success\"], QDialog#connectionDialog QLabel#sslTestResult[resultTone=\"success\"] { color:%2; font-weight:500; } QDialog#connectionDialog QLabel#connectionTestResult[resultTone=\"danger\"], QDialog#connectionDialog QLabel#sshTestResult[resultTone=\"danger\"], QDialog#connectionDialog QLabel#sslTestResult[resultTone=\"danger\"] { color:%3; font-weight:500; } QDialog#connectionDialog QLabel#connectionTestResult[resultTone=\"warning\"], QDialog#connectionDialog QLabel#sshTestResult[resultTone=\"warning\"], QDialog#connectionDialog QLabel#sslTestResult[resultTone=\"warning\"] { color:%4; font-weight:500; }").arg(c.textSecondary, c.success, c.danger, c.warning) +
        QStringLiteral(R"(
            QDialog#connectionDialog QLineEdit, QDialog#connectionDialog QComboBox,
            QDialog#connectionDialog QSpinBox, QDialog#connectionDialog QPlainTextEdit {
                padding:3px 8px; min-height:18px; border:1px solid %1;
                border-radius:3px; background:%2; color:%3;
                selection-background-color:%4; selection-color:%5;
            }
            QDialog#connectionDialog QComboBox { padding-right:28px; }
            QDialog#connectionDialog QSpinBox { padding-right:23px; }
            QDialog#connectionDialog QComboBox QLineEdit, QDialog#connectionDialog QSpinBox QLineEdit {
                padding:0; min-height:0; border:0; background:transparent;
            }
            QDialog#connectionDialog QComboBox::drop-down {
                subcontrol-origin:padding; subcontrol-position:top right; width:26px; border:0;
            }
            QDialog#connectionDialog QComboBox::down-arrow { image:none; width:0; height:0; }
            QDialog#connectionDialog QSpinBox::up-button, QDialog#connectionDialog QSpinBox::down-button {
                subcontrol-origin:border; width:20px; border:0; background:transparent;
            }
            QDialog#connectionDialog QSpinBox::up-button { subcontrol-position:top right; }
            QDialog#connectionDialog QSpinBox::down-button { subcontrol-position:bottom right; }
            QDialog#connectionDialog QSpinBox::up-arrow {
                image:url(:/action-icons/chevron-up.png); width:11px; height:11px;
            }
            QDialog#connectionDialog QSpinBox::down-arrow {
                image:url(:/action-icons/chevron-down.png); width:11px; height:11px;
            }
            QDialog#connectionDialog QLineEdit:focus, QDialog#connectionDialog QComboBox:focus,
            QDialog#connectionDialog QSpinBox:focus, QDialog#connectionDialog QPlainTextEdit:focus { border-color:%6; }
            QDialog#connectionDialog QLineEdit:disabled, QDialog#connectionDialog QComboBox:disabled,
            QDialog#connectionDialog QSpinBox:disabled { background:%7; color:%8; }
        )")
            .arg(c.border, c.bgSurface, c.textPrimary, ed.selectionBg, ed.selectionFg,
                 c.borderFocus, c.bgDisabled, c.textDisabled) +
        QStringLiteral(R"(
            QDialog#connectionDialog QCheckBox { spacing:6px; color:%1; }
            QDialog#connectionDialog QCheckBox:disabled { color:%2; }
            QDialog#connectionDialog QCheckBox::indicator {
                width:12px; height:12px; border:1px solid %3; border-radius:3px; background:%4;
            }
            QDialog#connectionDialog QCheckBox::indicator:hover, QDialog#connectionDialog QCheckBox::indicator:focus {
                border-color:%5;
            }
            QDialog#connectionDialog QCheckBox::indicator:checked {
                background:%5; border-color:%5; image:url(:/connection/icons/check.png);
            }
            QDialog#connectionDialog QCheckBox::indicator:disabled { background:%6; border-color:%7; }
            QDialog#connectionDialog QCheckBox::indicator:checked:disabled { background:%8; border-color:%8; }
            QScrollArea#connectionFormScroll QScrollBar:vertical {
                background:transparent; width:7px; margin:3px 1px 3px 0;
            }
            QScrollArea#connectionFormScroll QScrollBar::handle:vertical {
                background:%9; border-radius:2px; min-height:24px;
            }
            QScrollArea#connectionFormScroll QScrollBar::handle:vertical:disabled { background:transparent; }
            QScrollArea#connectionFormScroll QScrollBar::add-line:vertical,
            QScrollArea#connectionFormScroll QScrollBar::sub-line:vertical { height:0; }
            QScrollArea#connectionFormScroll QScrollBar::add-page:vertical,
            QScrollArea#connectionFormScroll QScrollBar::sub-page:vertical { background:transparent; }
        )")
            .arg(c.textPrimary, c.textDisabled, c.border, c.bgSurface, c.accent,
                 c.bgDisabled, c.borderSubtle, c.accentDisabledBg, c.scrollHandle) +
        QStringLiteral(R"(
            QDialog#connectionDialog QPushButton {
                padding:3px 10px; min-height:18px; border:1px solid %1;
                border-radius:3px; background:%2; color:%3;
            }
            QDialog#connectionDialog QPushButton:hover { background:%4; border-color:%5; }
            QDialog#connectionDialog QPushButton:focus { border-color:%5; }
            QDialog#connectionDialog QPushButton[primary="true"] {
                background:%6; border-color:%6; color:white; font-weight:600;
            }
            QDialog#connectionDialog QPushButton[primary="true"]:hover { background:%7; border-color:%7; }
            QDialog#connectionDialog QPushButton[primary="true"]:focus { border-color:%5; }
            QDialog#connectionDialog QPushButton:disabled { color:%8; background:%9; border-color:%1; }
            QDialog#connectionDialog QPushButton[connectionIconOnly="true"] { padding:3px 6px; }
        )")
            .arg(c.border, c.bgSurface, c.textPrimary, c.bgHover, c.borderFocus,
                 c.accent, c.accentHover, c.textDisabled, c.bgDisabled) +
        QStringLiteral(R"(
            QDialog#connectionDialog QTabWidget::tab-bar { alignment:center; }
            QDialog#connectionDialog QTabWidget::pane { border:0; border-top:1px solid %1; background:%2; }
            QDialog#connectionDialog QTabBar::tab {
                background:transparent; border:1px solid transparent; border-radius:3px;
                padding:7px 13px; margin:8px 2px 7px 2px; color:%3;
            }
            QDialog#connectionDialog QTabBar::tab:hover { background:%4; }
            QDialog#connectionDialog QTabBar::tab:selected {
                background:%5; border-color:%6; color:%7; font-weight:600;
            }
            QDialog#connectionDialog QTabBar::tab:focus { border-color:%8; }
            QDialog#connectionDialog QScrollArea#connectionCardScroll QScrollBar:vertical:disabled { background:transparent; }
            QDialog#connectionDialog QScrollArea#connectionCardScroll QScrollBar::handle:vertical:disabled { background:transparent; }
        )")
            .arg(c.borderSubtle, c.bgCanvas, c.textSecondary, c.bgHover,
                 c.accentSoft, c.accentBorder, c.accentText, c.borderFocus) +
        QStringLiteral(R"(
            QDialog#connectionDialog QToolButton[connectionCard="true"] {
                border:1px solid %1; border-radius:3px; padding:10px 4px; background:%2; color:%3;
            }
            QDialog#connectionDialog QToolButton[connectionCard="true"]:hover { background:%4; border-color:%5; }
            QDialog#connectionDialog QToolButton[connectionCard="true"]:checked { background:%6; border-color:%7; }
            QDialog#connectionDialog QToolButton[connectionCard="true"]:focus { border-color:%5; }
            QDialog#connectionDialog QListWidget#connectionCategories {
                background:%8; border:1px solid %9; border-radius:3px; padding:5px; color:%3;
            }
            QDialog#connectionDialog QListWidget#connectionCategories::item {
                padding:8px 11px; border:1px solid transparent; border-radius:4px;
            }
            QDialog#connectionDialog QListWidget#connectionCategories::item:hover { background:%4; }
            QDialog#connectionDialog QListWidget#connectionCategories::item:selected {
                background:%6; border-color:%7; color:%7; font-weight:600;
            }
            QDialog#connectionDialog QListWidget#connectionCategories::item:focus { border-color:%5; }
        )")
            .arg(c.borderSubtle, c.bgSurface, c.textPrimary, c.bgHover, c.borderFocus,
                 c.accentSoft, c.accentText, c.bgSubtle, c.border);
    dialog->setPalette(quesail::ui::buildThemePalette(spec));
    dialog->setStyleSheet(css);
}
}

ConnectionDialog::ConnectionDialog(const quesail::ConnectionProfile& original,bool editing,const QVector<quesail::ConnectionGroup>& groups,quesail::QueryService& service,QWidget* parent,bool chooseTypeFirst,bool readOnlyView)
    :Dialog(parent),original_(original),groups_(groups),service_(service),editing_(editing),readOnlyView_(readOnlyView) {
    setObjectName("connectionDialog");
    setWindowTitle(readOnlyView_ ? "查看连接" : editing ? "编辑连接" : "新建连接");
    resize(900, 714);
    setMinimumSize(850, 570);
    quesail::ui::bindThemeRefresh(this, [this] { applyConnectionDialogTheme(this); });
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(0);
    pages_=new QStackedWidget;pages_->setObjectName("connectionWizardPages");layout->addWidget(pages_);
    if (!readOnlyView_ && (!editing_ || original_.driver == K::Unknown))
        buildPicker();
    if (!readOnlyView_ && picker_ && ((!editing_ && chooseTypeFirst) || original_.driver == K::Unknown)) {
        showPicker();
        return;
    }
    buildSettings();
    chooseDriver(original_.driver);
    showSettings();
}

void ConnectionDialog::buildPicker() {
    // The profile registries in the core are initialized before the wizard opens.
    static const auto kinds = [] {
        QVector<K> result{
            K::MySQL, K::PostgreSQL, K::SQLServer, K::Oracle, K::SQLite, K::OceanBase,
            K::MariaDB, K::TiDB, K::Dameng, K::H2, K::Kingbase, K::UxDb, K::Redis, K::Valkey, K::AliyunTair, K::Dragonfly, K::Garnet, K::FalkorDb, K::Kvrocks,
            K::PolarDbMySql, K::PolarDbPostgres, K::GaussDb, K::Db2, K::DuckDb,
            K::ClickHouse, K::MongoDb, K::DocumentDb, K::OpenGauss, K::Doris, K::StarRocks,
            K::CockroachDb, K::YugabyteDb, K::Firebird, K::RabbitMq, K::Etcd, K::EtcdV2,
            K::Trino, K::PrestoSql, K::Databend, K::Kafka, K::ZooKeeper, K::CnosDb,
            K::Access, K::Tdengine, K::Ignite2, K::Ignite3, K::Hive, K::SparkSql,
            K::Cassandra, K::ScyllaDb, K::IoTDb, K::Neo4j, K::Memgraph, K::Iris, K::Cache, K::RocketMq,
            K::Spanner, K::SpannerPostgres, K::BigQuery, K::NebulaGraph, K::Mqtt, K::Nats, K::Ssh,
            K::AliyunOss, K::TencentCos, K::AmazonS3, K::QiniuKodo, K::MinIo, K::RustFs, K::CephRgw, K::HuaweiObs, K::CloudflareR2, K::CustomS3, K::WebDav, K::AzureBlob, K::GoogleCloudStorage, K::WebHdfs, K::Ftp, K::Smb, K::Sftp, K::BackblazeB2, K::Wasabi, K::BaiduBos, K::JdOss, K::Jaeger, K::GrafanaTempo, K::SchemaRegistry, K::DockerRegistry, K::Nessie, K::UnityCatalog, K::LanceDb, K::Supabase, K::Neon, K::PocketBase, K::FeishuBitable, K::NotionDb, K::Airtable, K::GoogleSheets, K::Alertmanager, K::Grafana, K::Sentry, K::Pyroscope, K::ArgoCd, K::Apisix, K::Kong, K::Keycloak, K::Airflow, K::DolphinScheduler, K::Temporal, K::XxlJob, K::Vespa, K::Dgraph, K::TiKvPd, K::Emqx, K::Jenkins, K::DataFiles, K::Memcached, K::ByteHouse, K::Docker, K::HttpApi, K::WebSocket, K::Grpc, K::RocksDb, K::LevelDb, K::BoltDb, K::BadgerDb, K::Lmdb, K::Rdp, K::Vnc,
            K::Telnet, K::SerialPort, K::TcpSocket,
            K::Kubernetes, K::Ldap
        };
        for (const auto &service : quesail::httpServiceInfos())
            result << service.kind;
        for (const auto &preset : quesail::nativeWireProfiles())
            result << preset.kind;
        for (const auto &preset : quesail::manualJdbcProfiles())
            result << preset.kind;
        return result;
    }();

    picker_ = new QWidget(pages_);
    pages_->addWidget(picker_);
    auto* pickerLayout = new QVBoxLayout(picker_);
    pickerLayout->setContentsMargins(18,14,18,12);
    pickerLayout->setSpacing(12);
    auto* pickerTitle = new QLabel("新建连接");
    pickerTitle->setObjectName("connectionTitle");
    pickerLayout->addWidget(pickerTitle);

    auto* heading = new QHBoxLayout;
    auto* search = new quesail::ui::TextInput;
    search->setObjectName("connectionTypeSearch");
    search->setPlaceholderText("搜索连接类型");
    search->setClearButtonEnabled(true);
    search->setFixedWidth(270);
    search->addAction(icon("search"), QLineEdit::LeadingPosition);
    heading->addWidget(search);
    auto* favoritesOnly = new quesail::ui::PushButton("仅看常用");
    favoritesOnly->setObjectName("connectionFavoritesOnly");
    favoritesOnly->setCheckable(true);
    favoritesOnly->setToolTip("仅显示已收藏的常用连接类型");
    heading->addWidget(favoritesOnly);
    heading->addStretch();
    const auto totalLabel = quesail::trText(QString("%1 个连接类型")).arg(kinds.size());
    auto* typeCount = new QLabel(totalLabel);
    typeCount->setObjectName("connectionTypeCount");
    heading->addWidget(typeCount);
    pickerLayout->addLayout(heading);

    auto* body = new QHBoxLayout;
    body->setSpacing(12);
    pickerLayout->addLayout(body, 1);
    auto* categories = new quesail::ui::CategoryList;
    categories->setObjectName("connectionCategories");
    categories->setAccessibleName("连接类型分类");
    categories->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    categories->setSpacing(2);
    for (const auto& [category, label] : connectionCategories) {
        const QString sourceKey = QString::fromUtf8(label);
        const QString translated = quesail::trText(sourceKey);
        auto* item = new QListWidgetItem(translated, categories);
        item->setData(Qt::UserRole, static_cast<int>(category));
        item->setData(Qt::UserRole + 701, sourceKey);
        item->setData(Qt::UserRole + 702, translated);
        item->setToolTip(translated);
    }
    const auto updateCategoryWidth = [this, categories] {
        int maxText = 0;
        const QFontMetrics metrics = categories->fontMetrics();
        for (int i = 0; i < categories->count(); ++i) {
            if (auto* item = categories->item(i)) {
                item->setToolTip(item->text());
                maxText = qMax(maxText, metrics.horizontalAdvance(item->text()));
            }
        }
        const int target = qBound(164, maxText + 56, 420);
        categories->setFixedWidth(target);
        const int extra = qMax(0, target - 164);
        setMinimumWidth(850 + extra);
        if (width() < 900 + extra)
            resize(900 + extra, height());
    };
    updateCategoryWidth();
    class CategoryWidthSync final : public QObject {
    public:
        CategoryWidthSync(std::function<void()> update, QObject* parent)
            : QObject(parent), update_(std::move(update)) {}
        bool eventFilter(QObject* obj, QEvent* ev) override {
            if (ev->type() == QEvent::LanguageChange || ev->type() == QEvent::FontChange ||
                ev->type() == QEvent::StyleChange || ev->type() == QEvent::Polish ||
                ev->type() == QEvent::Show)
                update_();
            return QObject::eventFilter(obj, ev);
        }
    private:
        std::function<void()> update_;
    };
    categories->installEventFilter(new CategoryWidthSync(updateCategoryWidth, categories));
    categories->setCurrentRow(0);
    body->addWidget(categories);

    auto* content = new QStackedWidget;
    body->addWidget(content, 1);
    auto* cardScroll = new QScrollArea(content);
    cardScroll->setObjectName("connectionCardScroll");
    cardScroll->setWidgetResizable(true);
    cardScroll->setFrameShape(QFrame::NoFrame);
    cardScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // Reserve the scrollbar width before the first layout and while filtering.
    cardScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    auto* scrollbar = cardScroll->verticalScrollBar();
    scrollbar->setEnabled(false);
    connect(scrollbar, &QScrollBar::rangeChanged, scrollbar, [scrollbar](int minimum, int maximum) {
        scrollbar->setEnabled(maximum > minimum);
    });
    auto* cardPanel = new QWidget;
    auto* grid = new QGridLayout(cardPanel);
    grid->setAlignment(Qt::AlignTop);
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(10);
    grid->setContentsMargins(0,0,6,0);
    constexpr int columns = 5;
    for (int column = 0; column < columns; ++column)
        grid->setColumnStretch(column, 1);
    auto* empty = new QLabel("没有匹配的连接类型", content);
    empty->setAlignment(Qt::AlignCenter);
    content->addWidget(cardScroll);
    content->addWidget(empty);

    auto* pickerFooter = new QHBoxLayout;
    pickerFooter->setSpacing(8);
    auto* selectionIcon = new QLabel;
    selectionIcon->setObjectName("connectionTypeSelectionIcon");
    selectionIcon->setFixedSize(24, 24);
    selectionIcon->setAlignment(Qt::AlignCenter);
    selectionIcon->hide();
    pickerFooter->addWidget(selectionIcon);
    auto* selection = new QLabel;
    selection->setObjectName("connectionTypeSelection");
    selection->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    selection->setProperty("i18nSkip", true);
    const auto updateSelectionElide = [selection] {
        const QString full = selection->property("fullSelectionText").toString();
        selection->setToolTip(full);
        if (full.isEmpty()) {
            selection->clear();
            return;
        }
        const int avail = qMax(80, selection->width() - 4);
        selection->setText(selection->fontMetrics().elidedText(full, Qt::ElideRight, avail));
    };
    class SelectionElideFilter final : public QObject {
    public:
        SelectionElideFilter(std::function<void()> update, QObject* parent)
            : QObject(parent), update_(std::move(update)) {}
        bool eventFilter(QObject* obj, QEvent* ev) override {
            if (ev->type() == QEvent::Resize || ev->type() == QEvent::FontChange)
                update_();
            return QObject::eventFilter(obj, ev);
        }
    private:
        std::function<void()> update_;
    };
    selection->installEventFilter(new SelectionElideFilter(updateSelectionElide, selection));
    pickerFooter->addWidget(selection, 1);
    auto* favoriteBtn = new quesail::ui::PushButton("收藏到常用");
    favoriteBtn->setObjectName("connectionFavoriteToggle");
    favoriteBtn->setEnabled(false);
    favoriteBtn->hide();
    pickerFooter->addWidget(favoriteBtn);
    auto* cancel = new quesail::ui::PushButton("取消");
    pickerFooter->addWidget(cancel);
    next_ = new quesail::ui::PushButton("下一步");
    next_->setObjectName("connectionNext");
    next_->setProperty("primary",true);
    next_->setEnabled(false);
    auto nextIcon = icon("arrow-right");
    auto disabledArrow = nextIcon.pixmap(QSize(32, 32));
    {
        QPainter painter(&disabledArrow);
        painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
        painter.fillRect(disabledArrow.rect(), QColor(quesail::activeThemeSpec().colors.textDisabled));
    }
    nextIcon.addPixmap(disabledArrow, QIcon::Disabled);
    next_->setIcon(nextIcon);
    next_->setIconSize(QSize(16, 16));
    pickerFooter->addWidget(next_);
    pickerLayout->addLayout(pickerFooter);
    connect(cancel, &QPushButton::clicked, this, &ConnectionDialog::reject);
    connect(next_, &QPushButton::clicked, this, &ConnectionDialog::showSettings);

    static const auto providers = [] {
        QHash<K, QString> map;
        for (const auto& info : quesail::driverRegistry())
            map.insert(info.id, info.provider);
        return map;
    }();
    QVector<ConnectionTypeCard*> cards;
    const auto updateFavoriteButton = [this, favoriteBtn] {
        if (pendingKind_ == K::Unknown) {
            favoriteBtn->setEnabled(false);
            favoriteBtn->hide();
            return;
        }
        const bool fav = favoriteDrivers().contains(pendingKind_);
        favoriteBtn->setText(quesail::trText(fav ? QStringLiteral("取消常用") : QStringLiteral("收藏到常用")));
        favoriteBtn->setEnabled(true);
        favoriteBtn->show();
    };
    for (int i = 0; i < kinds.size(); ++i) {
        const auto kind = kinds[i];
        const auto provider = providers.value(kind);
        auto* card = new ConnectionTypeCard(kind, [this] { showSettings(); });
        card->setContextMenuPolicy(Qt::CustomContextMenu);
        if (!provider.isEmpty())
            card->setAccessibleDescription(quesail::trText(provider));
        grid->addWidget(card, i / columns, i % columns);
        cards << card;
        connect(card, &QToolButton::toggled, this, [this, card, kind, provider, selectionIcon, selection, updateSelectionElide, updateFavoriteButton](bool checked) {
            if (checked) {
                pendingKind_ = kind;
                selectionIcon->setPixmap(card->icon().pixmap(selectionIcon->size()));
                selectionIcon->show();
                const QString translatedProvider = quesail::trText(provider);
                const QString fullText = translatedProvider.isEmpty()
                    ? quesail::trText(QString("已选择 %1")).arg(card->text())
                    : quesail::trText(QString("已选择 %1  ·  %2")).arg(card->text(), translatedProvider);
                selection->setProperty("fullSelectionText", fullText);
                updateSelectionElide();
                next_->setEnabled(true);
                updateFavoriteButton();
            } else if (pendingKind_ == kind) {
                pendingKind_ = K::Unknown;
                selectionIcon->hide();
                selectionIcon->clear();
                selection->setProperty("fullSelectionText", QString{});
                updateSelectionElide();
                next_->setEnabled(false);
                updateFavoriteButton();
            }
        });
    }
    cardScroll->setWidget(cardPanel);
    const auto filter = [search, categories, favoritesOnly, cards, grid, content, cardScroll, empty,
                         typeCount, totalLabel, scrollbar] {
        const auto* selectedCategory = categories->currentItem();
        const auto category = selectedCategory
            ? static_cast<ConnectionCategory>(selectedCategory->data(Qt::UserRole).toInt())
            : ConnectionCategory::All;
        const auto text = search->text().trimmed();
        const bool onlyFavorites = favoritesOnly->isChecked() || category == ConnectionCategory::Favorites;
        const auto favorites = onlyFavorites ? favoriteDrivers() : QSet<K>{};
        int count = 0;
        for (int i = 0; i < cards.size(); ++i) {
            auto* card = cards[i];
            const auto provider = providers.value(kinds[i]);
            const auto translatedProvider = quesail::trText(provider);
            grid->removeWidget(card);
            const bool categoryMatch = category == ConnectionCategory::All ||
                                       category == connectionCategory(kinds[i]);
            const bool favoriteMatch = !onlyFavorites || favorites.contains(kinds[i]);
            const bool show = categoryMatch && favoriteMatch &&
                              quesail::ui::matchesConnectionTypeQuery(
                                  card->text(), provider, translatedProvider, text, quesail::currentUiLanguage());
            if (!show && card->isChecked()) {
                card->setAutoExclusive(false);
                card->setChecked(false);
                card->setAutoExclusive(true);
            }
            card->setVisible(show);
            if (show) {
                grid->addWidget(card, count / columns, count % columns);
                ++count;
            }
        }
        scrollbar->setValue(scrollbar->minimum());
        if (count == 0) {
            empty->setText(quesail::trText(onlyFavorites && text.isEmpty()
                               ? QStringLiteral("暂无常用连接，右键或点击下方按钮收藏")
                               : QStringLiteral("没有匹配的连接类型")));
            content->setCurrentWidget(empty);
        } else {
            content->setCurrentWidget(cardScroll);
        }
        typeCount->setText(count == cards.size()
                               ? totalLabel
                               : quesail::trText(QString("显示 %1 / %2 个连接类型")).arg(count).arg(cards.size()));
    };
    connect(favoritesOnly, &QPushButton::toggled, this, filter);
    connect(favoriteBtn, &QPushButton::clicked, this, [this, favoritesOnly, categories, filter, updateFavoriteButton] {
        if (pendingKind_ == K::Unknown)
            return;
        toggleFavoriteDriver(pendingKind_);
        updateFavoriteButton();
        const auto* selectedCategory = categories->currentItem();
        if (favoritesOnly->isChecked() || (selectedCategory &&
            static_cast<ConnectionCategory>(selectedCategory->data(Qt::UserRole).toInt()) == ConnectionCategory::Favorites))
            filter();
    });
    for (int i = 0; i < cards.size(); ++i) {
        auto* card = cards[i];
        const auto kind = kinds[i];
        connect(card, &QWidget::customContextMenuRequested, card, [this, card, kind, favoritesOnly, categories, filter, updateFavoriteButton](const QPoint& pos) {
            quesail::ui::ContextMenu menu(card);
            const bool fav = favoriteDrivers().contains(kind);
            menu.addAction(fav ? QStringLiteral("取消常用") : QStringLiteral("收藏到常用"), card, [this, kind, favoritesOnly, categories, filter, updateFavoriteButton] {
                toggleFavoriteDriver(kind);
                updateFavoriteButton();
                const auto* selectedCategory = categories->currentItem();
                if (favoritesOnly->isChecked() || (selectedCategory &&
                    static_cast<ConnectionCategory>(selectedCategory->data(Qt::UserRole).toInt()) == ConnectionCategory::Favorites))
                    filter();
            });
            menu.execAt(card->mapToGlobal(pos), card);
        });
    }
    connect(search, &QLineEdit::textChanged, this, [categories, filter](const QString& text) {
        if (!text.trimmed().isEmpty() && categories->currentRow() != 0)
            categories->setCurrentRow(0); // Category change refreshes the results.
        else
            filter();
    });
    connect(categories, &QListWidget::currentItemChanged, this, filter);
}

void ConnectionDialog::buildSettings() {
    using namespace quesail::ui;
    settings_ = new QWidget(pages_);
    auto* settingsLayout = new QVBoxLayout(settings_);
    settingsLayout->setContentsMargins(0, 0, 0, 0);
    settingsLayout->setSpacing(0);
    pages_->addWidget(settings_);

    auto* header = new QWidget;
    header->setObjectName("connectionHeader");
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(26, 15, 26, 15);
    headerLayout->setSpacing(12);
    badge_ = new QLabel;
    badge_->setObjectName("connectionBadge");
    badge_->setFixedSize(44, 44);
    badge_->setAlignment(Qt::AlignCenter);
    title_ = new QLabel;
    title_->setObjectName("connectionTitle");
    headerLayout->addWidget(badge_);
    headerLayout->addWidget(title_, 1);
    settingsLayout->addWidget(header);

    tabs_ = new QTabWidget;
    tabs_->setObjectName("connectionSettingsTabs");
    tabs_->setIconSize(QSize(15, 15));
    settingsLayout->addWidget(tabs_, 1);

    QVBoxLayout* generalColumn;
    generalPage_ = page(generalColumn, settings_);
    general_ = section(generalColumn, "连接地址", "server");
    redisMode_ = new Select;
    redisMode_->setObjectName("redisConnectionMode");
    redisMode_->addItems({"单机", "Sentinel", "Cluster"});
    redisMaster_ = new TextInput;
    redisMaster_->setObjectName("redisSentinelMaster");
    redisMaster_->setMaxLength(255);
    redisSeeds_ = new TextInput;
    redisSeeds_->setObjectName("redisExtraSeeds");
    redisSeeds_->setPlaceholderText("主机:端口，多个用逗号分隔");
    redisSentinelUser_ = new TextInput;
    redisSentinelUser_->setObjectName("redisSentinelUser");
    redisSentinelPassword_ = new PasswordInput;
    redisSentinelPassword_->setObjectName("redisSentinelPassword");
    redisSentinelAuth_ = new CheckBox("Sentinel 需要认证");
    redisSentinelAuth_->setObjectName("redisSentinelAuth");
    general_->addRow("连接模式", redisMode_);
    general_->addRow("备用节点", redisSeeds_);
    general_->addRow("Sentinel 主节点名", redisMaster_);
    general_->addRow(redisSentinelAuth_);
    general_->addRow("Sentinel 用户", redisSentinelUser_);
    general_->addRow("Sentinel 密码", redisSentinelPassword_);
    redisSentinelPassword_->setToolTip("仅在本次会话中使用");
    const auto updateRedisMode = [this] {
        const bool redis = quesail::isRedisFamily(kind_);
        const bool sentinel = redis && redisMode_->currentIndex() == int(quesail::RedisMode::Sentinel);
        showRow(general_, redisMode_, redis);
        showRow(general_, redisSeeds_, redis && redisMode_->currentIndex() != int(quesail::RedisMode::Standalone));
        showRow(general_, redisMaster_, sentinel);
        showRow(general_, redisSentinelAuth_, sentinel);
        showRow(general_, redisSentinelUser_, sentinel && redisSentinelAuth_->isChecked());
        showRow(general_, redisSentinelPassword_, sentinel && redisSentinelAuth_->isChecked());
    };
    connect(redisMode_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, updateRedisMode);
    connect(redisSentinelAuth_, &QCheckBox::toggled, this, updateRedisMode);
    credentials_ = section(generalColumn, "身份验证", "user-round");
    name_ = new TextInput;
    name_->setObjectName("connectionName");
    name_->setPlaceholderText("例如：本地开发库");
    host_ = new TextInput;
    host_->setObjectName("connectionHost");
    host_->setAccessibleName("主机");
    host_->setPlaceholderText("主机名或 IP 地址");
    port_ = new NumberInput;
    port_->setObjectName("connectionPort");
    port_->setAccessibleName("端口");
    port_->setRange(1, 65535);
    port_->setFixedSize(101, 34);
    host_->setFixedHeight(34);
    endpoint_ = new QWidget;
    auto* endpointLayout = inlineRow(endpoint_);
    endpointLayout->addWidget(host_, 1);
    endpointLayout->addWidget(port_);
    redisUri_ = new Button("URI", "redisConnectionUri", QuickActionIcon::Link);
    redisUri_->hide();
    endpointLayout->addWidget(redisUri_);
    jdbcUriFillBtn_ = new Button("JDBC URL", "jdbcUrlQuickFill", QuickActionIcon::Link);
    jdbcUriFillBtn_->setToolTip("粘贴 JDBC URL 并自动补全表单中缺失的参数"); jdbcUriFillBtn_->hide();
    endpointLayout->addWidget(jdbcUriFillBtn_);
    connect(jdbcUriFillBtn_, &QToolButton::clicked, this, [this] { if (const QString pasted = quesail::ui::promptJdbcUrlDialog(this, kind_); !pasted.isEmpty()) applyJdbcUrlFill(pasted); });
    connect(redisUri_, &QToolButton::clicked, this, [this] {
        bool accepted = false;
        const bool valkey=kind_==K::Valkey;
        const auto input = QInputDialog::getText(this, valkey ? "导入 Valkey URI" : "导入 Redis URI",
            valkey ? "输入 valkey:// 或 valkeys:// 地址。也支持 Redis URI。" : "输入 redis:// 或 rediss:// 地址。URI 可以包含凭据。",
            QLineEdit::Password, {}, &accepted);
        if (!accepted) return;
        const QUrl url(input.trimmed(), QUrl::StrictMode);
        const auto path = url.path(QUrl::FullyDecoded);
        const auto index = path.mid(1);
        bool numeric = false;
        const auto db = index.toInt(&numeric);
        const auto scheme=url.scheme();
        const bool acceptedScheme=scheme=="redis" || scheme=="rediss" ||
            (valkey && (scheme=="valkey" || scheme=="valkeys"));
        if (!url.isValid() || !acceptedScheme ||
            url.host().isEmpty() || url.port(6379) < 1 || url.port(6379) > 65535 ||
            url.hasQuery() || url.hasFragment() ||
            (!path.isEmpty() && path != "/" && (!path.startsWith('/') || !numeric || db < 0))) {
            setResult("URI 无效。请检查主机、端口和可选的数据库编号。");
            return;
        }
        host_->setText(url.host());
        port_->setValue(url.port(6379));
        database_->setText(numeric ? QString::number(db) : QStringLiteral("0"));
        user_->setText(url.userName(QUrl::FullyDecoded));
        password_->setText(url.password(QUrl::FullyDecoded));
        passwordless_->setChecked(false);
        extra_->savePassword->setChecked(false);
        const bool tls=scheme=="rediss" || scheme=="valkeys";
        tls_->setChecked(tls);
        setResult(tls ? "已填入地址。TLS 将校验服务器身份。" : "已填入连接地址。");
    });
    database_ = new TextInput;
    database_->setObjectName("databasePath");
    user_ = new TextInput;
    user_->setObjectName("connectionUser");
    password_ = new PasswordInput;
    password_->setObjectName("connectionPassword");
    passwordless_ = new CheckBox("此连接无需密码");
    passwordless_->setObjectName("connectionPasswordless");
    path_ = new QWidget;
    auto* pathLayout = inlineRow(path_);
    pathLayout->addWidget(database_, 1);
    browse_ = new PushButton("浏览");
    browse_->setObjectName("browseDatabase");
    buttonIcon(browse_, "folder-open");
    pathLayout->addWidget(browse_);
    generalDatabases_ = new Button("获取数据库列表", "loadGeneralDatabases", QuickActionIcon::Refresh);
    pathLayout->addWidget(generalDatabases_);
    databaseLabel_ = new QLabel;
    databaseLabel_->setBuddy(database_);

    extra_ = new ConnectionOptionsEditor(this); transportTester_ = new quesail::ui::ConnectionTransportTester(this);
    extra_->testTransportRequested = [this](quesail::TransportTestKind kind) { runTransportTest(kind); };
    extra_->setSshDefaults(sshDefaults_);
    sshEnvironment_ = new quesail::ui::Select(extra_->sshPage);
    sshEnvironment_->setObjectName("sshEnvironmentSelect");
    sshEnvironment_->addItems({"按连接分组", "开发", "测试", "生产"});
    extra_->sshForm->addRow("环境", sshEnvironment_);
    editSshRoute_ = new quesail::ui::PushButton("配置跳板", extra_->sshPage);
    editSshRoute_->setObjectName("editSshRoute");
    extra_->sshForm->addRow("跳板链路", editSshRoute_);
    connect(editSshRoute_, &QPushButton::clicked, this, &ConnectionDialog::editSshRoute);
    updateSshRouteLabel();
    for (auto* formPage : {extra_->advancedPage, extra_->sslPage, extra_->sshPage,
                           extra_->httpPage, extra_->proxyPage, extra_->notesPage}) formPage->hide();
    advancedPage_ = extra_->advancedPage;
    auto* advanced = extra_->advancedForm;
    sslPage_ = extra_->sslPage;
    tls_ = extra_->tls;
    tls_->setObjectName("connectionTls");
    extra_->outputContext = [this] {
        quesail::ConnectionProfile value;
        value.name = name_->text();
        value.driver = kind_;
        value.database = database_->text();
        return quesail::ui::exportContext(value);
    };

    oceanBaseMode_ = new Select;
    oceanBaseMode_->setObjectName("oceanBaseTenantMode");
    oceanBaseMode_->addItem("MySQL 模式", QVariant::fromValue(K::OceanBase));
    oceanBaseMode_->addItem("Oracle 模式", QVariant::fromValue(K::OceanBaseOracle));
    h2Mode_ = new Select;
    h2Mode_->setObjectName("h2ConnectionMode");
    h2Mode_->addItems({"TCP 服务", "本地文件"});
    general_->addRow("名称", name_);
    environmentField_ = new QWidget;
    environmentField_->setObjectName("connectionEnvironmentField");
    auto* envContainerLayout = new QVBoxLayout(environmentField_);
    envContainerLayout->setContentsMargins(0, 0, 0, 0);
    envContainerLayout->setSpacing(5);
    auto* envControlRow = new QHBoxLayout;
    envControlRow->setContentsMargins(0, 0, 0, 0);
    envControlRow->setSpacing(6);
    envDevBtn_ = new Button("开发", "envTierDevBtn", QuickActionIcon::Check);
    envTestBtn_ = new Button("测试", "envTierTestBtn", QuickActionIcon::Info);
    envProdBtn_ = new Button("生产", "envTierProdBtn", QuickActionIcon::Protection);
    for (auto* tierBtn : {envDevBtn_, envTestBtn_, envProdBtn_}) {
        tierBtn->setCheckable(true);
        tierBtn->setProperty("envTierChip", true);
        envControlRow->addWidget(tierBtn);
    }
    environment_ = new quesail::ui::Select;
    environment_->setObjectName("connectionEnvironment");
    environment_->addItem(quesail::trText(QStringLiteral("开发（Development）")), int(quesail::ConnectionEnvironment::Development));
    environment_->addItem(quesail::trText(QStringLiteral("测试（Testing）")), int(quesail::ConnectionEnvironment::Testing));
    environment_->addItem(quesail::trText(QStringLiteral("生产（Production）")), int(quesail::ConnectionEnvironment::Production));
    environment_->addItem(quesail::trText(QStringLiteral("未指定（默认）")), int(quesail::ConnectionEnvironment::Unspecified));
    environment_->addItem(quesail::trText(QStringLiteral("预发（Staging · 兼容）")), int(quesail::ConnectionEnvironment::Staging));
    envControlRow->addWidget(environment_, 1);
    envContainerLayout->addLayout(envControlRow);
    environmentPolicyHint_ = new QLabel;
    environmentPolicyHint_->setObjectName("connectionEnvironmentPolicyHint");
    environmentPolicyHint_->setWordWrap(true);
    environmentPolicyHint_->setTextFormat(Qt::PlainText);
    envContainerLayout->addWidget(environmentPolicyHint_);
    general_->addRow("环境级别", environmentField_);
    connect(envDevBtn_, &QToolButton::clicked, this, [this] { selectEnvironmentTier(quesail::ConnectionEnvironment::Development); });
    connect(envTestBtn_, &QToolButton::clicked, this, [this] { selectEnvironmentTier(quesail::ConnectionEnvironment::Testing); });
    connect(envProdBtn_, &QToolButton::clicked, this, [this] { selectEnvironmentTier(quesail::ConnectionEnvironment::Production); });
    connect(environment_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { updateEnvironmentPolicyHint(); });
    bindThemeRefresh(this, [this] { applyConnectionDialogTheme(this); updateEnvironmentPolicyHint(); });
    updateEnvironmentPolicyHint();
    const QString tenantHelp = quesail::trText(QStringLiteral("选择目标 OceanBase 租户的兼容模式。MySQL 兼容租户请选择 MySQL 模式，Oracle 兼容租户请选择 Oracle 模式。此选项决定客户端使用的连接方式与 SQL 方言。"));
    auto* tenantLabel = new QWidget;
    auto* tenantLabelLayout = inlineRow(tenantLabel);
    tenantLabelLayout->setSpacing(5);
    auto* tenantName = new QLabel("租户模式");
    tenantName->setBuddy(oceanBaseMode_);
    auto* tenantHint = new QLabel;
    oceanBaseTenantHint_ = tenantHint;
    tenantHint->setObjectName("oceanBaseTenantModeHelp");
    tenantHint->setPixmap(quickActionIcon(QuickActionIcon::Help, false).pixmap(QSize(15, 15)));
    tenantHint->setToolTip(Qt::convertFromPlainText(quesail::trText(tenantHelp), Qt::WhiteSpaceNormal));
    tenantHint->setAccessibleName("租户模式说明");
    tenantHint->setAccessibleDescription(tenantHelp);
    oceanBaseMode_->setAccessibleName("租户模式");
    oceanBaseMode_->setAccessibleDescription(tenantHelp);
    tenantLabelLayout->addWidget(tenantName);
    tenantLabelLayout->addWidget(tenantHint);
    tenantLabelLayout->addStretch();
    general_->addRow(tenantLabel, oceanBaseMode_);
    general_->addRow("连接方式", h2Mode_);
    jdbcMode_ = new Select; jdbcMode_->setObjectName("jdbcConnectionMode"); jdbcMode_->addItems({"主机与端口", "JDBC URL"});
    general_->addRow("连接方式", jdbcMode_);
    connect(jdbcMode_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { if (!testing_) updateDriver(); });
    general_->addRow("驱动模式", extra_->oracleDriverMode);
    general_->addRow("连接类型", extra_->oracleAddress);
    auto* endpointLabel = new QLabel("主机与端口");
    endpointLabel->setBuddy(host_);
    general_->addRow(endpointLabel, endpoint_);
    jdbcUrlRow_ = new QWidget;
    auto* jdbcUrlLayout = new QVBoxLayout(jdbcUrlRow_); jdbcUrlLayout->setContentsMargins(0, 0, 0, 0); jdbcUrlLayout->setSpacing(6);
    jdbcUrl_ = new MultiLineInput(jdbcUrlRow_); jdbcUrl_->setObjectName("connectionJdbcUrl"); jdbcUrl_->setFixedHeight(66);
    jdbcUrl_->setToolTip("支持单节点及 ZooKeeper HA 多节点 JDBC URL。账号、密码和令牌请填写在凭据栏。");
    jdbcUrlLayout->addWidget(jdbcUrl_);
    auto* jdbcBtnRow = new QHBoxLayout; jdbcBtnRow->setContentsMargins(0, 0, 0, 0);
    parseJdbcUrlBtn_ = new Button("解析补全", "parseJdbcUrlBtn", QuickActionIcon::Link);
    parseJdbcUrlBtn_->setToolTip("解析 JDBC URL 参数并补全表单中缺失的字段，不会覆盖已有配置");
    jdbcBtnRow->addWidget(parseJdbcUrlBtn_); jdbcBtnRow->addStretch(); jdbcUrlLayout->addLayout(jdbcBtnRow);
    general_->addRow("JDBC URL", jdbcUrlRow_);
    connect(parseJdbcUrlBtn_, &QToolButton::clicked, this, [this] { applyJdbcUrlFill(jdbcUrl_->toPlainText()); });
    sqlDialect_ = new Select; sqlDialect_->setObjectName("connectionSqlDialect");
    general_->addRow("SQL 方言", sqlDialect_);
    oracleIdentity_ = new QWidget;
    auto* identityLayout = inlineRow(oracleIdentity_);
    identityLayout->addWidget(extra_->serviceName);
    identityLayout->addWidget(extra_->sid);
    identityLayout->addStretch();
    general_->addRow("连接标识", oracleIdentity_);
    localCreate_ = new LocalDatabaseCreatePanel; general_->addRow("文件模式", localCreate_);
    general_->addRow(databaseLabel_, path_);

    credentials_->addRow("用户名", user_);
    credentials_->addRow("密码", password_);
    auto* passwordOptions = new QWidget;
    auto* passwordOptionsLayout = new QVBoxLayout(passwordOptions);
    passwordOptionsLayout->setContentsMargins(0, 0, 0, 0);
    passwordOptionsLayout->setSpacing(7);
    passwordOptionsLayout->addWidget(passwordless_);
    passwordOptionsLayout->addWidget(extra_->savePassword);
    credentials_->addRow(QString{}, passwordOptions);
    credentials_->addRow("角色", extra_->oracleRole);
    credentials_->addRow(QString{}, extra_->externalAuthentication);
    cloudSecretRow_ = new QWidget;
    auto* cloudSecretLayout = inlineRow(cloudSecretRow_);
    cloudSecretButton_ = new PushButton("云认证与密钥库");
    cloudSecretButton_->setObjectName("configureCloudSecret");
    buttonIcon(cloudSecretButton_, "key-round");
    cloudSecretStatus_ = new QLabel("未启用");
    cloudSecretStatus_->setObjectName("connectionHint");
    cloudSecretStatus_->setTextFormat(Qt::PlainText);
    cloudSecretLayout->addWidget(cloudSecretButton_);
    cloudSecretLayout->addWidget(cloudSecretStatus_, 1);
    credentials_->addRow("外部凭据", cloudSecretRow_);
    connect(cloudSecretButton_, &QPushButton::clicked, this, [this] {
        CloudSecretDialog dialog(cloudAuth_, secretRef_, this);
        if (dialog.exec() != QDialog::Accepted) return;
        cloudAuth_ = dialog.cloudAuthSpec();
        secretRef_ = dialog.secretReference();
        updateCloudSecretSummary();
        updateCredentialInputStates();
        if (!testing_) setResult({});
    });

    // Object Storage section (OSS / COS / S3 / Kodo)
    objectStorageForm_ = section(generalColumn, "对象存储参数", "database");
    storageRegion_ = new TextInput; storageRegion_->setObjectName("storageRegion");
    storageRegion_->setPlaceholderText("例如 cn-hangzhou / ap-guangzhou / us-east-1");
    storageBucket_ = new TextInput; storageBucket_->setObjectName("storageBucket");
    storageBucket_->setPlaceholderText("可选，留空列出所有 Bucket");
    storageCustomDomain_ = new TextInput; storageCustomDomain_->setObjectName("storageCustomDomain");
    storageCustomDomain_->setPlaceholderText("可选 CDN 或外链域名，例如 cdn.example.com");
    storageTls_ = new CheckBox("启用 HTTPS (TLS)"); storageTls_->setObjectName("storageUseTls"); storageTls_->setChecked(true);
    storagePathStyle_ = new CheckBox("使用 Path-Style 请求格式"); storagePathStyle_->setObjectName("storagePathStyle");
    storageIgnoreSsl_ = new CheckBox("允许自签名 HTTPS 证书"); storageIgnoreSsl_->setObjectName("storageIgnoreSsl");
    objectStorageForm_->addRow("Region 区域", storageRegion_);
    objectStorageForm_->addRow("默认存储桶", storageBucket_);
    objectStorageForm_->addRow("自定义域名", storageCustomDomain_);
    objectStorageForm_->addRow(storageTls_); objectStorageForm_->addRow(storagePathStyle_); objectStorageForm_->addRow(storageIgnoreSsl_);
    objectStorageForm_->parentWidget()->hide();

    // Communication protocols section (Telnet / SerialPort / TcpSocket)
    commForm_ = section(generalColumn, "通信协议参数", "network");
    commMode_ = new Select;
    commMode_->setObjectName("commTcpMode");
    commMode_->addItem("客户端 (TCP Client)", QStringLiteral("client"));
    commMode_->addItem("服务端监听 (TCP Server)", QStringLiteral("server"));
    commForm_->addRow("工作模式", commMode_);

    serialDeviceRow_ = new QWidget;
    auto *serialRowLayout = inlineRow(serialDeviceRow_);
    serialDevice_ = new Select;
    serialDevice_->setObjectName("commSerialDevice");
    serialDevice_->setEditable(true);
    if (serialDevice_->lineEdit()) serialDevice_->lineEdit()->setPlaceholderText("/dev/cu.usbserial-0001 或 COM3");
    serialRowLayout->addWidget(serialDevice_, 1);
    auto *refreshSerialBtn = new Button("刷新串口", "refreshSerialPorts", QuickActionIcon::Refresh);
    serialRowLayout->addWidget(refreshSerialBtn);
    connect(refreshSerialBtn, &QToolButton::clicked, this, [this] { refreshSerialDevices(); });
    commForm_->addRow("串口设备", serialDeviceRow_);

    commBaud_ = new Select;
    commBaud_->setObjectName("commSerialBaud");
    for (int baud : {9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600})
        commBaud_->addItem(QString::number(baud), baud);
    commForm_->addRow("波特率", commBaud_);

    commDataBits_ = new Select;
    commDataBits_->setObjectName("commSerialDataBits");
    for (int bits : {5, 6, 7, 8}) commDataBits_->addItem(QString::number(bits), bits);
    commForm_->addRow("数据位", commDataBits_);

    commStopBits_ = new Select;
    commStopBits_->setObjectName("commSerialStopBits");
    for (int sb : {1, 2}) commStopBits_->addItem(QString::number(sb), sb);
    commForm_->addRow("停止位", commStopBits_);

    commParity_ = new Select;
    commParity_->setObjectName("commSerialParity");
    commParity_->addItem("N (无校验)", QStringLiteral("N"));
    commParity_->addItem("E (偶校验)", QStringLiteral("E"));
    commParity_->addItem("O (奇校验)", QStringLiteral("O"));
    commForm_->addRow("校验位", commParity_);

    commLineEnding_ = new Select;
    commLineEnding_->setObjectName("commLineEnding");
    commLineEnding_->addItem("CRLF (\\r\\n)", 2);
    commLineEnding_->addItem("LF (\\n)", 1);
    commLineEnding_->addItem("无换行符", 0);
    commForm_->addRow("发送行尾", commLineEnding_);

    commHexDisplay_ = new CheckBox("默认以 Hex 显示收发报文");
    commHexDisplay_->setObjectName("commHexDisplay");
    commForm_->addRow(commHexDisplay_);
    commForm_->parentWidget()->hide();

    // Kubernetes section
    kubeForm_ = section(generalColumn, "Kubernetes 集群配置", "server");
    kubeconfigRow_ = new QWidget;
    auto *kubeRowLayout = inlineRow(kubeconfigRow_);
    kubeconfigPath_ = new TextInput;
    kubeconfigPath_->setObjectName("kubeconfigPath");
    kubeconfigPath_->setPlaceholderText("默认 ~/.kube/config 或指定文件路径");
    kubeRowLayout->addWidget(kubeconfigPath_, 1);
    auto *kubeBrowse = new PushButton("浏览");
    kubeBrowse->setObjectName("browseKubeconfig");
    buttonIcon(kubeBrowse, "folder-open");
    kubeRowLayout->addWidget(kubeBrowse);
    auto *kubeParse = new Button("解析上下文", "parseKubeconfig", QuickActionIcon::Refresh);
    kubeRowLayout->addWidget(kubeParse);
    connect(kubeBrowse, &QPushButton::clicked, this, [this] {
        const QString preferred = kubeconfigPath_->text().trimmed().isEmpty()
            ? QDir::home().filePath(QStringLiteral(".kube"))
            : kubeconfigPath_->text().trimmed();
        const auto file = quesail::ui::chooseOpenFile(this, "选择 Kubeconfig 文件", preferred, {}, true);
        if (!file.isEmpty()) {
            kubeconfigPath_->setText(file);
            refreshKubeContexts(true);
        }
    });
    connect(kubeParse, &QToolButton::clicked, this, [this] { refreshKubeContexts(true); });
    kubeForm_->addRow("Kubeconfig 文件", kubeconfigRow_);

    kubeContext_ = new Select;
    kubeContext_->setObjectName("kubeContextSelect");
    kubeContext_->setEditable(true);
    if (kubeContext_->lineEdit()) kubeContext_->lineEdit()->setPlaceholderText("默认使用 current-context");
    kubeForm_->addRow("集群 Context", kubeContext_);

    kubeNamespace_ = new TextInput;
    kubeNamespace_->setObjectName("kubeDefaultNamespace");
    kubeNamespace_->setPlaceholderText("default");
    kubeForm_->addRow("默认 Namespace", kubeNamespace_);

    kubeSkipTls_ = new CheckBox("跳过 TLS 证书校验（仅建议用于测试集群）");
    kubeSkipTls_->setObjectName("kubeSkipTls");
    kubeForm_->addRow(kubeSkipTls_);
    kubeForm_->parentWidget()->hide();

    // LDAP section
    ldapForm_ = section(generalColumn, "LDAP 目录服务配置", "users");
    ldapBaseDn_ = new TextInput;
    ldapBaseDn_->setObjectName("ldapBaseDn");
    ldapBaseDn_->setPlaceholderText("例如 dc=example,dc=com");
    ldapForm_->addRow("Base DN", ldapBaseDn_);

    ldapFilter_ = new TextInput;
    ldapFilter_->setObjectName("ldapDefaultFilter");
    ldapFilter_->setPlaceholderText("(objectClass=*)");
    ldapForm_->addRow("默认检索过滤", ldapFilter_);

    ldapLdaps_ = new CheckBox("使用 LDAPS 加密连接 (端口 636)");
    ldapLdaps_->setObjectName("ldapLdaps");
    ldapStartTls_ = new CheckBox("在普通连接上启用 StartTLS");
    ldapStartTls_->setObjectName("ldapStartTls");
    ldapMaskSecrets_ = new CheckBox("默认脱敏敏感属性值");
    ldapMaskSecrets_->setObjectName("ldapMaskSecrets");
    ldapMaskSecrets_->setChecked(true);
    ldapForm_->addRow(ldapLdaps_);
    ldapForm_->addRow(ldapStartTls_);
    ldapForm_->addRow(ldapMaskSecrets_);
    connect(ldapLdaps_, &QCheckBox::toggled, this, [this](bool ldaps) {
        if (kind_ == K::Ldap) {
            if (ldaps && port_->value() == 389) port_->setValue(636);
            else if (!ldaps && port_->value() == 636) port_->setValue(389);
        }
        ldapStartTls_->setEnabled(!ldaps);
        if (ldaps) ldapStartTls_->setChecked(false);
        if (!testing_) setResult({});
    });
    ldapForm_->parentWidget()->hide();

    // SSH Port Forwards tab page
    sshForwardPage_ = new QWidget(tabs_);
    auto *fwdLayout = new QVBoxLayout(sshForwardPage_);
    fwdLayout->setContentsMargins(16, 12, 16, 12);
    fwdLayout->setSpacing(8);
    auto *fwdToolbar = new QHBoxLayout;
    auto *addFwd = new Button("新增转发规则", "addSshForwardRule", QuickActionIcon::Add);
    auto *editFwd = new Button("编辑规则", "editSshForwardRule", QuickActionIcon::Edit);
    auto *delFwd = new Button("删除规则", "removeSshForwardRule", QuickActionIcon::Remove);
    fwdToolbar->addWidget(addFwd);
    fwdToolbar->addWidget(editFwd);
    fwdToolbar->addWidget(delFwd);
    fwdToolbar->addStretch();
    fwdLayout->addLayout(fwdToolbar);
    sshForwardTree_ = new QTreeWidget(sshForwardPage_);
    sshForwardTree_->setObjectName("connectionSshForwardsTree");
    sshForwardTree_->setRootIsDecorated(false);
    sshForwardTree_->setUniformRowHeights(true);
    sshForwardTree_->setAlternatingRowColors(true);
    sshForwardTree_->setHeaderLabels({"模式", "绑定地址:端口", "目标地址:端口", "连接时启用", "备注"});
    sshForwardTree_->header()->setStretchLastSection(true);
    fwdLayout->addWidget(sshForwardTree_, 1);
    auto *fwdHint = new QLabel("配置随 SSH 连接保存的本地 (-L)、远程 (-R) 与动态 SOCKS5 (-D) 端口转发规则。", sshForwardPage_);
    fwdHint->setWordWrap(true);
    fwdHint->setObjectName("connectionHint");
    fwdLayout->addWidget(fwdHint);
    connect(addFwd, &QToolButton::clicked, this, [this] { editSshForwardRule(-1); });
    connect(editFwd, &QToolButton::clicked, this, [this] {
        auto *item = sshForwardTree_->currentItem();
        if (item) editSshForwardRule(item->data(0, Qt::UserRole).toInt());
    });
    connect(delFwd, &QToolButton::clicked, this, [this] {
        auto *item = sshForwardTree_->currentItem();
        if (!item) return;
        const int idx = item->data(0, Qt::UserRole).toInt();
        if (idx >= 0 && idx < sshPortForwards_.size()) {
            sshPortForwards_.removeAt(idx);
            refreshSshForwardTable();
            if (!testing_) setResult({});
        }
    });
    sshForwardPage_->hide();
    connect(h2Mode_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this]{
        if(kind_==K::H2 || kind_==K::Firebird){
            database_->clear();
            updateDriver();
        }
    });
    connect(oceanBaseMode_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this](int index){
        if(index<0 || !quesail::isOceanBase(kind_)) return;
        const auto target=oceanBaseMode_->itemData(index).value<K>();
        if(target!=kind_) chooseDriver(target);
    });
    group_=new quesail::ui::Select;group_->setObjectName("connectionGroup");group_->addItem("我的连接",QString{});for(const auto& g:groups_)group_->addItem(g.name,g.id);advanced->addRow("所属分组",group_);
    version_=new quesail::ui::Select;version_->setObjectName("versionSelect");advanced->addRow("服务端版本",version_);readOnly_=new quesail::ui::CheckBox("使用只读会话");readOnly_->setObjectName("connectionReadOnly");extra_->sessionForm->addRow(readOnly_);
    mongoAuthDatabase_ = new quesail::ui::TextInput;
    mongoAuthDatabase_->setObjectName("mongoAuthDatabase");
    mongoAuthDatabase_->setPlaceholderText("admin");
    advanced->addRow("认证数据库", mongoAuthDatabase_);
    driverNote_=new QLabel;driverNote_->setObjectName("driverStatus");driverNote_->setWordWrap(true);driverNote_->setTextFormat(Qt::PlainText);advanced->addRow("官方驱动",driverNote_);
    QVBoxLayout* databaseColumn;
    databasePage_ = page(databaseColumn, tabs_);
    databasePage_->hide();
    auto* databaseForm = section(databaseColumn, "默认数据库", "database");
    initialDatabase_ = new TextInput;
    initialDatabase_->setObjectName("initialDatabase");
    initialDatabase_->setPlaceholderText("可留空，连接后浏览数据库");
    auto* initialDatabaseRow = new QWidget;
    auto* initialDatabaseLayout = inlineRow(initialDatabaseRow);
    initialDatabaseLayout->addWidget(initialDatabase_, 1);
    initialDatabases_ = new Button("获取数据库列表", "loadInitialDatabases", QuickActionIcon::Refresh);
    initialDatabaseLayout->addWidget(initialDatabases_);
    databaseForm->addRow("初始数据库", initialDatabaseRow);
    const auto clearDatabaseNames = [this] {
        for (auto* edit : {initialDatabase_, database_})
            static_cast<QStringListModel*>(edit->completer()->model())->setStringList({});
    };
    for (auto* edit : {initialDatabase_, database_}) {
        auto* completer = new QCompleter(edit);
        completer->setModel(new QStringListModel(completer));
        completer->setCaseSensitivity(Qt::CaseInsensitive);
        completer->setCompletionMode(QCompleter::UnfilteredPopupCompletion);
        edit->setCompleter(completer);
        quesail::ui::stylePopupList(*completer->popup());
    }
    for (auto* endpoint : {host_, user_, password_})
        connect(endpoint, &QLineEdit::textChanged, this, clearDatabaseNames);
    connect(port_, QOverload<int>::of(&QSpinBox::valueChanged), this, clearDatabaseNames);
    for (auto* refresh : {generalDatabases_, initialDatabases_})
        connect(refresh, &QToolButton::clicked, this, [this] { loadInitialDatabases(); });
    connect(&service_, &quesail::QueryService::catalogCompleted, this,
            [this](const QString& id, const quesail::CatalogResult& outcome) {
        if (id != databaseListId_ || !databaseListProfile_) return;
        databaseListId_.clear();
        const auto requested = std::exchange(databaseListProfile_, std::nullopt);
        setTesting(false);
        if (*requested != profile()) {
            setResult("连接设置已修改，请刷新数据库列表。");
            return;
        }
        if (outcome.cancelled || !outcome.error.isEmpty()) {
            setResult(outcome.cancelled ? quesail::trText(QStringLiteral("已停止读取数据库列表"))
                                        : quesail::trText(QStringLiteral("读取数据库列表失败：%1")).arg(outcome.error),
                      outcome.cancelled ? QString{} : quesail::activeThemeSpec().colors.danger);
            return;
        }
        QStringList databases;
        for (const auto& node : outcome.nodes)
            if (node.kind == "database" && !node.name.isEmpty())
                databases << node.name;
        databases.removeDuplicates();
        databases.sort(Qt::CaseInsensitive);
        auto* field = initialDatabaseOnOwnTab(kind_) ? initialDatabase_ : database_;
        auto* completer = field->completer();
        static_cast<QStringListModel*>(completer->model())->setStringList(databases);
        setResult(databases.isEmpty()
                      ? quesail::trText(QStringLiteral("服务器没有返回可用的数据库"))
                      : quesail::trText(outcome.truncated
                                            ? QStringLiteral("已读取 %1 个数据库（列表已截断）")
                                            : QStringLiteral("已读取 %1 个数据库")).arg(databases.size()));
        if (!databases.isEmpty()) {
            field->setFocus();
            completer->setCompletionPrefix({});
            completer->complete();
        }
    });

    auto* actions = new QWidget;
    actions->setObjectName("connectionFooter");
    auto* actionsLayout = new QVBoxLayout(actions);
    actionsLayout->setContentsMargins(22, 11, 22, 11);
    actionsLayout->setSpacing(6);
    settingsLayout->addWidget(actions);
    result_ = new ConnectionStatusLabel(actions);
    actionsLayout->addWidget(result_);
    auto* footer = new QHBoxLayout;
    footer->setSpacing(8);
    actionsLayout->addLayout(footer);

    back_ = new PushButton("上一步", actions);
    back_->setObjectName("connectionBack");
    buttonIcon(back_, "arrow-left");
    if (editing_) back_->hide();
    footer->addWidget(back_);
    drivers_ = new PushButton("驱动与运行时", actions); drivers_->setObjectName("manageConnectionDriver"); buttonIcon(drivers_, "settings-2"); footer->addWidget(drivers_); footer->addStretch();
    auto* settingsCancel = new PushButton(readOnlyView_ ? "关闭" : "取消", actions); settingsCancel->setObjectName("cancelConnection"); cancel_ = settingsCancel; footer->addWidget(settingsCancel);
    connect(settingsCancel, &QPushButton::clicked, this, &ConnectionDialog::reject);
    test_ = new PushButton("测试连接", actions); test_->setObjectName("testConnection"); buttonIcon(test_, "plug-zap"); footer->addWidget(test_);
    auto *probeClusterBtn = new PushButton(quesail::trText(QStringLiteral("探测集群")), actions); probeClusterBtn->setObjectName(QStringLiteral("probeClusterSeedsBtn")); probeClusterBtn->hide(); footer->addWidget(probeClusterBtn);
    auto syncProbeBtn = [this, probeClusterBtn] { probeClusterBtn->setVisible(host_->text().contains(QLatin1Char(',')) || (jdbcUrl_ && jdbcUrl_->toPlainText().contains(QLatin1Char(',')))); };
    connect(host_, &QLineEdit::textChanged, probeClusterBtn, syncProbeBtn); connect(jdbcUrl_, &QPlainTextEdit::textChanged, probeClusterBtn, syncProbeBtn);
    connect(probeClusterBtn, &QPushButton::clicked, this, [this] { if (!testing_) quesail::ui::openClusterSeedProbeDialog(profile(), this); });
    save_ = new PushButton("保存连接", actions); save_->setObjectName("saveConnection"); save_->setProperty("primary", true); buttonIcon(save_, "check"); footer->addWidget(save_);
    for (auto* button : {back_, drivers_, settingsCancel, test_, probeClusterBtn, save_}) {
        button->setAutoDefault(button == save_);
        // Use the painted widget bounds instead of macOS style layout insets.
        button->setAttribute(Qt::WA_LayoutUsesWidgetRect);
        footer->setAlignment(button, Qt::AlignVCenter);
    }
    connect(drivers_, &QPushButton::clicked, this, [this] {
        if (!testing_) {
            autoDownloadDriver_ = false;
            done(ManageDrivers);
        }
    });
    connect(back_,&QPushButton::clicked,this,&ConnectionDialog::showPicker);connect(passwordless_,&QCheckBox::toggled,this,[this](bool){
        updateCredentialInputStates();
    });
    connect(database_, &QLineEdit::textChanged, localCreate_, &LocalDatabaseCreatePanel::updatePathPreview);
    connect(localCreate_, &LocalDatabaseCreatePanel::modeChanged, this, [this](bool) { updateDriver(); });
    connect(browse_, &QPushButton::clicked, this, [this] { const auto f = localCreate_->browseFile(this, kind_, (kind_ == K::H2 || kind_ == K::Firebird) && h2Mode_->currentIndex() == 1, database_->text()); if (!f.isEmpty()) { database_->setText(f); if (localCreate_->isCreateMode() && name_->text().trimmed().isEmpty()) name_->setText(quesail::suggestedConnectionNameForLocalPath(kind_, f)); } });
    connect(save_, &QPushButton::clicked, this, [this] { handleSaveClicked(); });
    connect(test_, &QPushButton::clicked, this, [this] {
        if (testing_) return;
        if (localCreate_->isCreateMode()) { const auto c = profile(); if (!promptMissingDriverIfNeeded(c)) localCreate_->showPreflightFeedback(c, [this](const QString& m, const QString& col) { setResult(m, col); }); return; }
        if (!validate(false)) return;
        auto candidate = profile(); const auto overrides = candidate.ssh.sessionOptions;
        if ((candidate.driver == K::Ssh || (candidate.ssh.enabled && !candidate.ssh.jumpIds.isEmpty())) && resolveSshRoute_ && !resolveSshRoute_(candidate, true)) return;
        const auto id = QUuid::createUuid().toString();
        if (!service_.testConnection(candidate, id)) { setResult("正在处理其他数据库操作，请稍后重试。"); return; }
        testId_ = id; candidate.ssh.sessionOptions = overrides; testedProfile_ = std::move(candidate); setTesting(true); setResult("正在测试连接…");
    });
    connect(&service_, &quesail::QueryService::connectionTestCompleted, this,
            [this](const QString& id, const quesail::QueryOutcome& outcome) {
        if (id != testId_ || !testedProfile_) return;
        testId_.clear();
        const auto tested = std::exchange(testedProfile_, std::nullopt);
        setTesting(false);
        if (*tested != profile()) {
            setResult("连接设置已修改，请重新测试。");
            return;
        }
        if (outcome.result.cancelled) {
            setResult("测试已停止");
            return;
        }
        if (!outcome.sshHostKey.isEmpty()) {
            const int hop = outcome.sshHostKeyHop;
            const auto &host = hop >= 0 ? tested->sshJumps.at(hop) : tested->ssh;
            const auto warning = quesail::trText(outcome.sshHostKeyMismatch
                ? QStringLiteral("SSH 服务器：%1:%2\n指纹：%3\n\n请通过可信渠道核对指纹。已保存的密钥发生变化。是否替换并重新测试？")
                : QStringLiteral("SSH 服务器：%1:%2\n指纹：%3\n\n请通过可信渠道核对指纹。是否信任此密钥并重新测试？"))
                .arg(host.host).arg(host.port).arg(outcome.sshFingerprint);
            if (quesail::ui::MessageDialog::warning(this, "核对 SSH 主机密钥", warning,
                                     QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes) {
                if (hop < 0) extra_->hostKey = outcome.sshHostKey;
                const QString hopId = (hop >= 0 && hop < tested->sshJumps.size() &&
                                       !tested->sshJumps.at(hop).hopProfileId.isEmpty())
                    ? tested->sshJumps.at(hop).hopProfileId
                    : tested->ssh.jumpIds.value(hop);
                if (hop < 0 || trustJumpHopHostKey(hopId, outcome.sshHostKey)) {
                    test_->click();
                    return;
                }
            }
        }
        if (outcome.result.error.isEmpty())
            setResult(quesail::trText(QString("连接成功 · %1 · %2 ms")).arg(outcome.serverVersion)
                      .arg(outcome.result.elapsedMs), quesail::activeThemeSpec().colors.success);
        else {
            const auto check = quesail::checkMissingDriverForConnection(*tested);
            if (check.reason == quesail::MissingDriverReason::JdbcJar ||
                check.reason == quesail::MissingDriverReason::JavaRuntime ||
                check.reason == quesail::MissingDriverReason::RedisLibrary) {
                promptMissingDriverIfNeeded(*tested);
                return;
            }
            QString newPwd, expReason;
            const auto expFlow = quesail::ui::runExpiredPasswordFlow(*tested, outcome.result.error, this, &newPwd, &expReason);
            if (expFlow == quesail::ui::ExpiredPasswordFlow::RetestWithNewPassword) { password_->setText(newPwd); test_->click(); return; }
            if (expFlow == quesail::ui::ExpiredPasswordFlow::ShowReason) {
                setResult(quesail::trText(QStringLiteral("连接失败：%1")).arg(outcome.result.error) + QLatin1Char('\n') + expReason,
                          quesail::activeThemeSpec().colors.danger);
                return;
            }
            setResult(quesail::trText(QStringLiteral("连接失败：%1")).arg(outcome.result.error),
                      quesail::activeThemeSpec().colors.danger);
        }
    });
    extra_->changed=[this]{if(!testing_)setResult({});
        showRow(extra_->sshForm, editSshRoute_, kind_ == K::Ssh || extra_->sshEnabled());
        if (kind_==K::SQLite || kind_==K::DuckDb) { const bool remote=kind_==K::SQLite && extra_->sshEnabled(); const bool mem=kind_==K::SQLite?extra_->sqliteInMemory():extra_->duckDbInMemory(); const bool md=kind_==K::DuckDb && extra_->duckDbMotherDuck(); const bool hideFile=remote || mem || md; browse_->setVisible(!hideFile); databaseLabel_->setText(remote?"远端数据库文件：":md?"MotherDuck 数据库：":mem?"内存数据库：":"数据库文件："); if (mem && database_->text().trimmed().isEmpty()) database_->setText(QStringLiteral(":memory:")); else if (md && database_->text().trimmed().isEmpty()) database_->setText(QStringLiteral("md:")); showRow(general_, localCreate_, localCreate_->updateForDriver(kind_, false, editing_, hideFile)); localCreate_->syncHostControls(browse_, save_, database_, readOnly_, kind_, false, hideFile); }
        bool oracle=kind_==K::Oracle;bool tns=oracle && extra_->oracleAddress->currentIndex()==1;host_->setEnabled(!tns);port_->setEnabled(!tns);oracleIdentity_->setEnabled(!tns);if(oracle)databaseLabel_->setText(tns?"网络服务名：":extra_->sid->isChecked()?"SID：":"服务名称：");
        updateCredentialInputStates();};
    extra_->changed();
    alignLabels(this);
    auto invalidate=[this]{if(!testing_)setResult({});};
    for(auto* edit:{host_,database_,initialDatabase_,user_,password_,
                    storageRegion_,storageBucket_,kubeconfigPath_,kubeNamespace_,ldapBaseDn_,ldapFilter_})
        connect(edit,&QLineEdit::textChanged,this,invalidate);
    connect(port_,QOverload<int>::of(&QSpinBox::valueChanged),this,invalidate);
    for(auto* box:{tls_,readOnly_,passwordless_,storageTls_,storagePathStyle_,commHexDisplay_,kubeSkipTls_,ldapStartTls_,ldapMaskSecrets_})
        connect(box,&QCheckBox::toggled,this,invalidate);
    for(auto* sel:{commMode_,serialDevice_,commBaud_,commDataBits_,commStopBits_,commParity_,commLineEnding_,kubeContext_}) {
        connect(sel, QOverload<int>::of(&QComboBox::currentIndexChanged), this, invalidate);
        if (sel->isEditable()) connect(sel, &QComboBox::editTextChanged, this, invalidate);
    }
    connect(serialDevice_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        if (kind_ == K::SerialPort && serialDevice_->currentData().isValid()) {
            const QString path = serialDevice_->currentData().toString();
            if (!path.isEmpty() && serialDevice_->currentText() != path) {
                const QSignalBlocker b(serialDevice_);
                serialDevice_->setCurrentText(path);
            }
        }
    });
}
void ConnectionDialog::resumeAfterDriverManagement(const QString& jar) {
    autoDownloadDriver_ = false;
    if (!jar.isEmpty()) extra_->setJdbcDriverJar(jar);
    for (const auto& entry : quesail::driverRegistry()) if (entry.id == kind_) {
        driverNote_->setText(formatDriverNote(entry));
        driverReady_ = entry.ready;
        const bool canGuide =
            ((quesail::usesJdbcDriver(kind_) || kind_ == K::Oracle || kind_ == K::SQLServer) &&
             quesail::jdbcBridgeSupported()) ||
            (quesail::isRedisFamily(kind_) && quesail::managedRedisSupported());
        test_->setEnabled((driverReady_ || canGuide) && !testing_);
        break;
    }
    if (!testing_) setResult({});
}

void ConnectionDialog::chooseDriver(K kind) {
    if(kind==K::Unknown)return;
    if(kind_!=K::Unknown)drafts_[int(kind_)]=profile();
    auto p=drafts_.value(int(kind),original_);
    if(!drafts_.contains(int(kind)) && quesail::isOceanBase(kind) && quesail::isOceanBase(kind_)) {
        p=drafts_.value(int(kind_));
        p.driver=kind;
        p.database.clear();
        p.user.clear();
        p.password.clear();
        p.advanced.initialSql.clear();
        p.advanced.socketFile.clear();
        p.advanced.charset.clear();
        p.advanced.keepAlive=false;
        p.advanced.compression=false;
        p.ssl.serverName.clear();
        p.http={};
        p.readOnly=false;
        p.savePassword=false;
        p.credentialSource=quesail::CredentialSource::Prompt;
    } else if(!drafts_.contains(int(kind)) && kind!=original_.driver){p.driver=kind;p.database.clear();p.password.clear();p.advanced={};p.ssl={};p.ssh={};p.http={};p.proxy={};p.oracle={};p.cloudAuth={};p.secretReference={};p.jdbcDriverJar.clear();p.jdbcConnectionUrl.clear();p.sqlDialectOverride.clear();p.cacheJava.clear();p.h2File=false;p.firebirdEmbedded=false;p.firebirdEmbeddedRoot.clear();p.iotdbTable=false;p.mongoAuthDatabase.clear();p.databendWarehouse.clear();p.kafkaSasl.clear();p.cnosTenant.clear();p.tdWsLibrary.clear();p.hiveHttpPath.clear();p.hivePrincipal.clear();p.hiveJava.clear();p.hiveKrb5Config.clear();p.cassandraConsistency.clear();p.cassandraContactPoints.clear();p.cassandraLocalDc.clear();p.cassandraSecureBundle.clear();p.savePassword=false;if(kind==K::SQLServer || kind==K::Oracle)p.ssl.verification=quesail::SslVerification::Identity;p.version=quesail::DatabaseVersion::Auto;p.user=(kind==K::MySQL || kind==K::MariaDB || kind==K::TiDB)?"root":quesail::usesNativePostgres(kind)?"postgres":kind==K::H2?"sa":"";p.credentialSource=quesail::CredentialSource::Prompt;for(const auto& d:quesail::driverRegistry())if(d.id==kind)p.port=d.defaultPort?d.defaultPort:5432;if(quesail::usesNativePostgres(kind))p.database="postgres";if(kind==K::Oracle)p.database="ORCL";
        if(kind==K::ClickHouse){p.user="default";p.database="default";p.tls=false;}
        if(kind==K::Nats || kind==K::PubSub || kind==K::ServiceBus || kind==K::Sqs || kind==K::Artemis) p.readOnly=true;
        if(kind==K::RocketMq){p.tls=false;p.readOnly=true;p.credentialSource=quesail::CredentialSource::Passwordless;}
        if(kind==K::Kafka || kind==K::ZooKeeper || quesail::isCqlFamily(kind))p.tls=false;
        if(quesail::isHiveThrift(kind))p.database="default";
        if(kind==K::Ignite2 || kind==K::Ignite3){p.database="PUBLIC";p.tls=false;}
        if(kind==K::BigQuery){p.host="bigquery.googleapis.com";p.tls=true;}
        if(quesail::isSpanner(kind)){p.host="spanner.googleapis.com";p.tls=true;p.credentialSource=quesail::CredentialSource::Passwordless;}
        if(quesail::isInterSystems(kind)){p.database="USER";p.tls=false;}
        if(kind==K::Neo4j){p.user="neo4j";p.database="neo4j";p.tls=false;}
        if(kind==K::NebulaGraph){p.user="root";p.tls=false;}
        if (const auto wire=quesail::nativeWireProfile(kind)) {
            p.user=QString::fromLatin1(wire->user);
            p.database=QString::fromLatin1(wire->database);
            p.tls=kind!=K::QuestDb && kind!=K::ManticoreSearch;
        }
        if(quesail::isHttpMetadataService(kind)){
            p.user.clear();
            p.tls=kind==K::Salesforce || kind==K::CloudflareD1 || kind==K::DynamoDb || kind==K::Turso;
            if(kind==K::CloudflareD1)p.host="api.cloudflare.com";
            if(kind==K::ServiceBus){p.host="management.azure.com";p.tls=true;}
            if(kind==K::PubSub){p.host="pubsub.googleapis.com";p.tls=true;}
            if(kind==K::Sqs){p.host="sqs.us-east-1.amazonaws.com";p.database="us-east-1";p.tls=true;}
            if(kind==K::DynamoDb){p.host="dynamodb.us-east-1.amazonaws.com";p.database="us-east-1";}
        }
        if(kind==K::Mqtt){p.user.clear();p.tls=false;p.readOnly=true;}
        if(kind==K::IoTDb){p.user="root";p.tls=false;}
        if(kind==K::Tdengine){p.user="root";p.tls=false;}
        if(kind==K::Access){p.tls=false;p.readOnly=true;p.credentialSource=quesail::CredentialSource::Passwordless;}
        if(kind==K::CnosDb){p.user="root";p.database="public";p.tls=false;}
        if(kind==K::Databend){p.user="root";p.database="default";p.tls=false;}
        if(kind==K::DocumentDb)p.tls=true;
        if(kind==K::MongoDb || kind==K::RabbitMq || quesail::isEtcd(kind) || quesail::isTrinoFamily(kind))p.tls=false;
        if(kind==K::Firebird){p.user="SYSDBA";p.tls=false;}
        if(kind==K::CockroachDb){p.user="root";p.database="defaultdb";}
        if(kind==K::YugabyteDb){p.user="yugabyte";p.database="yugabyte";}
        if(kind==K::OpenGauss)p.database="postgres";
        if(quesail::isAnalyticalMySql(kind))p.user="root";
        if(kind==K::DuckDb)p.tls=false;if((quesail::usesJdbcDriver(kind) && !quesail::isSpanner(kind)) || quesail::isRedisFamily(kind))p.tls=false;
        if (quesail::isObjectStorage(kind)) {
            const auto provider = quesail::objectStorageProviderForKind(kind);
            p.objectStorage.region = quesail::objectStorageDefaultRegion(provider);
            p.host = quesail::objectStorageDefaultEndpointHint(provider);
            p.port = quesail::objectStorageDefaultPort(provider);
            p.tls = quesail::objectStorageDefaultTls(provider);
            p.objectStorage.pathStyle = quesail::objectStorageDefaultPathStyle(provider);
        } else if (kind == K::Telnet) {
            p.host = QStringLiteral("127.0.0.1");
            p.port = 23;
            p.tls = false;
            p.comm.lineEnding = 2;
        } else if (kind == K::SerialPort) {
            p.host.clear();
            p.port = 1;
            p.tls = false;
            p.comm.baudRate = 115200;
            p.comm.dataBits = 8;
            p.comm.stopBits = 1;
            p.comm.parity = QStringLiteral("N");
            p.comm.lineEnding = 2;
        } else if (kind == K::TcpSocket) {
            p.comm.mode = QStringLiteral("client");
            p.host = QStringLiteral("127.0.0.1");
            p.port = 8080;
            p.tls = false;
            p.comm.lineEnding = 2;
        } else if (kind == K::Kubernetes) {
            p.port = 6443;
            p.tls = true;
            p.kubernetes.defaultNamespace = QStringLiteral("default");
        } else if (kind == K::Ldap) {
            p.host = QStringLiteral("127.0.0.1");
            p.port = 389;
            p.tls = false;
            p.ldap.defaultFilter = QStringLiteral("(objectClass=*)");
            p.ldap.maskSecrets = true;
        }}
    kind_=kind;
    redisMode_->setCurrentIndex(int(p.redis.mode));
    redisSeeds_->setText(p.redis.extraSeeds.join(", "));
    redisMaster_->setText(p.redis.sentinelMaster);
    redisSentinelAuth_->setChecked(p.redis.sentinelAuthentication);
    redisSentinelUser_->setText(p.redis.sentinelUser);
    redisSentinelPassword_->setText(p.redis.sentinelPassword);
    sshJumpIds_ = p.ssh.jumpIds;
    sshInlineJumps_ = p.ssh.inlineJumps;
    sshPortForwards_ = p.ssh.portForwards;
    refreshSshForwardTable();
    sshEnvironment_->setCurrentIndex(int(p.ssh.environment));
    cloudAuth_ = p.cloudAuth;
    secretRef_ = p.secretReference;
    updateSshRouteLabel();
    updateCloudSecretSummary();

    // Populate infra widgets cleanly
    storageRegion_->setText(p.objectStorage.region); storageBucket_->setText(p.objectStorage.bucket);
    storageCustomDomain_->setText(p.objectStorage.customDomain);
    storageTls_->setChecked(p.tls); storagePathStyle_->setChecked(p.objectStorage.pathStyle); storageIgnoreSsl_->setChecked(p.objectStorage.ignoreSslErrors);

    {
        const QSignalBlocker bMode(commMode_), bDev(serialDevice_), bBaud(commBaud_),
                             bData(commDataBits_), bStop(commStopBits_), bPar(commParity_), bLine(commLineEnding_);
        commMode_->setCurrentIndex(qMax(0, commMode_->findData(
            p.comm.mode.isEmpty() ? QStringLiteral("client") : p.comm.mode)));
        if (kind == K::SerialPort && serialDevice_->count() == 0) refreshSerialDevices();
        serialDevice_->setCurrentText(p.host);
        commBaud_->setCurrentIndex(qMax(0, commBaud_->findData(p.comm.baudRate)));
        commDataBits_->setCurrentIndex(qMax(0, commDataBits_->findData(p.comm.dataBits)));
        commStopBits_->setCurrentIndex(qMax(0, commStopBits_->findData(p.comm.stopBits)));
        commParity_->setCurrentIndex(qMax(0, commParity_->findData(
            p.comm.parity.isEmpty() ? QStringLiteral("N") : p.comm.parity)));
        commLineEnding_->setCurrentIndex(qMax(0, commLineEnding_->findData(p.comm.lineEnding)));
    }
    commHexDisplay_->setChecked(p.comm.hexDisplay);

    kubeconfigPath_->setText(p.kubernetes.kubeconfigPath);
    if (kind == K::Kubernetes && kubeContext_->count() == 0) refreshKubeContexts(false);
    kubeContext_->setCurrentText(p.kubernetes.context);
    kubeNamespace_->setText(p.kubernetes.defaultNamespace.isEmpty()
                                ? QStringLiteral("default") : p.kubernetes.defaultNamespace);
    kubeSkipTls_->setChecked(p.kubernetes.insecureSkipTlsVerify);

    ldapBaseDn_->setText(p.ldap.baseDn);
    ldapFilter_->setText(p.ldap.defaultFilter.isEmpty()
                             ? QStringLiteral("(objectClass=*)") : p.ldap.defaultFilter);
    {
        const QSignalBlocker bLdaps(ldapLdaps_);
        ldapLdaps_->setChecked(p.tls);
    }
    ldapStartTls_->setChecked(!p.tls && p.ldap.startTls);
    ldapStartTls_->setEnabled(!p.tls);
    ldapMaskSecrets_->setChecked(p.ldap.maskSecrets);
    {QSignalBlocker block(h2Mode_);h2Mode_->setCurrentIndex((p.h2File || p.firebirdEmbedded)?1:0);}
    {QSignalBlocker block(jdbcMode_);jdbcMode_->setCurrentIndex(quesail::supportsDirectJdbcUrlMode(kind) && !quesail::isManualJdbc(kind) && !p.jdbcConnectionUrl.trimmed().isEmpty()?1:0);}
    jdbcUrl_->setPlainText(p.jdbcConnectionUrl);
    {QSignalBlocker block(sqlDialect_);sqlDialect_->clear();for(const auto& ch:quesail::availableDialectChoices(kind))sqlDialect_->addItem(quesail::trText(ch.label),ch.key);sqlDialect_->setCurrentIndex(qMax(0,sqlDialect_->findData(p.sqlDialectOverride.trimmed().toLower())));}
    updateDriver();extra_->setProfile(p);mongoAuthDatabase_->setText(p.mongoAuthDatabase);name_->setText(p.name);host_->setText(p.host);port_->setValue(p.port);database_->setText(p.database);initialDatabase_->setText(p.database);user_->setText(p.user);password_->setText(p.password);version_->setCurrentIndex(qMax(0,version_->findData(QVariant::fromValue(p.version))));ConnectionDialogScopeAccess::loadScopeFromProfile(*this,p);group_->setCurrentIndex(qMax(0,group_->findData(p.groupId)));if(environment_)environment_->setCurrentIndex(qMax(0,environment_->findData(int(p.environment))));updateEnvironmentPolicyHint();tls_->setChecked(p.tls);readOnly_->setChecked(p.readOnly && readOnlySupported_);passwordless_->setChecked(p.credentialSource==quesail::CredentialSource::Passwordless);updateCredentialInputStates();
    if (picker_) {
        const auto cardKind = quesail::isOceanBase(kind) ? K::OceanBase : kind;
        if (auto* card = picker_->findChild<QToolButton*>("choose_" + quesail::databaseKindKey(cardKind)))
            card->setChecked(true);
    }
    if (readOnlyView_) applyReadOnlyView();
}
void ConnectionDialog::updateDriver() {
    const bool standaloneSsh = kind_ == K::Ssh;
    const bool isStorage = quesail::isObjectStorage(kind_);
    const bool isComm = quesail::isCommProtocol(kind_);
    const bool isK8s = kind_ == K::Kubernetes;
    const bool isLdap = kind_ == K::Ldap;
    const bool isInfra = isStorage || isComm || isK8s || isLdap;

    showRow(extra_->sshForm, sshEnvironment_, standaloneSsh);
    showRow(extra_->sshForm, editSshRoute_, standaloneSsh || extra_->sshEnabled());
    auto moveField = [this, standaloneSsh](QWidget* field, QFormLayout* normal, const QString& label, int sshRow) {
        auto* source = standaloneSsh ? normal : extra_->sshForm;
        auto* target = standaloneSsh ? extra_->sshForm : normal;
        if (!source->labelForField(field)) return;
        auto row = source->takeRow(field);
        delete row.labelItem->widget();
        delete row.labelItem;
        delete row.fieldItem;
        if (standaloneSsh) target->insertRow(sshRow, label, field);
        else if (field == name_) target->insertRow(0, label, field);
        else if (field == environmentField_) target->insertRow(1, label, field);
        else {
            int position = target->rowCount();
            QFormLayout::ItemRole role;
            target->getWidgetPosition(version_, &position, &role);
            target->insertRow(position, label, field);
        }
    };
    moveField(name_, general_, "名称", 0); moveField(group_, extra_->advancedForm, "所属分组", 1); ConnectionDialogScopeAccess::installScopeSelector(*this, extra_->advancedForm);
    moveField(environmentField_, general_, "环境级别", 2);
    name_->setPlaceholderText(standaloneSsh ? "例如：开发服务器"
        : isStorage ? "例如：生产环境 OSS 存储"
        : isK8s ? "例如：生产 K8s 集群"
        : isLdap ? "例如：企业统一目录"
        : isComm ? "例如：核心网关终端"
        : "例如：本地开发库");
    alignLabels(extra_->sshPage);

    objectStorageForm_->parentWidget()->setVisible(isStorage);
    commForm_->parentWidget()->setVisible(isComm);
    kubeForm_->parentWidget()->setVisible(isK8s);
    ldapForm_->parentWidget()->setVisible(isLdap);

    const bool h2=kind_==K::H2, fb=kind_==K::Firebird, h2File=h2 && h2Mode_->currentIndex()==1, fbFile=fb && h2Mode_->currentIndex()==1, fileMode=h2File || fbFile;
    const bool local=quesail::isFileDatabase(kind_), dbTab=initialDatabaseOnOwnTab(kind_);
    generalDatabases_->setVisible(!isInfra && !dbTab && listsInitialDatabases(kind_));
    for (auto* field : {initialDatabase_, database_})
        static_cast<QStringListModel*>(field->completer()->model())->setStringList({});
    mongoAuthDatabase_->setVisible(!isInfra && quesail::isMongoFamily(kind_));
    extra_->advancedForm->labelForField(mongoAuthDatabase_)->setVisible(!isInfra && quesail::isMongoFamily(kind_));
    {
        QSignalBlocker block(oceanBaseMode_);
        oceanBaseMode_->setCurrentIndex(kind_==K::OceanBaseOracle?1:0);
        showRow(general_, oceanBaseMode_, quesail::isOceanBase(kind_));
    }
    h2Mode_->setVisible(h2 || fb);
    general_->labelForField(h2Mode_)->setVisible(h2 || fb);
    user_->setPlaceholderText(quesail::isOceanBase(kind_)?"用户@租户 或 用户@租户#集群"
        : isLdap ? QStringLiteral("例如 cn=admin,dc=example,dc=com（留空则匿名绑定）")
        : isStorage ? QStringLiteral("Access Key ID")
        : QString{});
    badge_->setPixmap(quesail::ui::databaseIcon(kind_).pixmap(QSize(31, 31)));
    const QString titleKey = readOnlyView_
        ? QStringLiteral("查看连接（%1）")
        : editing_ ? QStringLiteral("编辑连接（%1）") : QStringLiteral("新建连接（%1）");
    title_->setText(quesail::trText(titleKey).arg(quesail::trText(quesail::databaseKindName(kind_))));
    while (tabs_->count()) tabs_->removeTab(0);
    if (standaloneSsh) { readOnlySupported_ = false;
        for (auto* page : {generalPage_, advancedPage_, sslPage_, databasePage_, extra_->httpPage, extra_->proxyPage})
            page->hide();
        sshForwardPage_->show();
        tabs_->addTab(extra_->sshPage, icon("terminal"), "SSH");
        tabs_->addTab(sshForwardPage_, icon("network"), "端口转发");
        tabs_->addTab(extra_->notesPage, icon("sticky-note"), "备注");
        extra_->updateKind(kind_);
        drivers_->hide();
        driverReady_ = quesail::sshAvailable();
        test_->setEnabled(!testing_ && driverReady_);
        if (!testing_) setResult(driverReady_ ? QString{} : QStringLiteral("此构建未包含 SSH 支持"));
        return;
    }
    sshForwardPage_->hide();
    if (isInfra) { readOnlySupported_ = false;
        showRow(general_, jdbcMode_, false); showRow(general_, jdbcUrlRow_, false); showRow(general_, sqlDialect_, false); jdbcUriFillBtn_->hide();
        for (auto* page : {advancedPage_, sslPage_, databasePage_, extra_->sshPage, extra_->httpPage, extra_->proxyPage})
            page->hide();
        generalPage_->show();
        extra_->notesPage->show();
        tabs_->addTab(generalPage_, icon("server"), "常规");
        tabs_->addTab(extra_->notesPage, icon("sticky-note"), "备注");
        drivers_->hide();
        redisUri_->hide();
        showRow(general_, redisMode_, false);
        showRow(general_, redisSeeds_, false);
        showRow(general_, redisMaster_, false);
        showRow(general_, redisSentinelAuth_, false);
        showRow(general_, redisSentinelUser_, false);
        showRow(general_, redisSentinelPassword_, false);
        showRow(general_, extra_->oracleDriverMode, false);
        showRow(general_, extra_->oracleAddress, false);
        showRow(general_, oracleIdentity_, false);
        showRow(general_, path_, false);
        showRow(general_, endpoint_, kind_ != K::SerialPort);
        if (auto *epLabel = qobject_cast<QLabel *>(general_->labelForField(endpoint_))) {
            epLabel->setText(isK8s ? QStringLiteral("API 地址（可选）：") : QStringLiteral("主机与端口："));
        }
        host_->setPlaceholderText(isK8s ? QStringLiteral("留空使用 Kubeconfig，或填写 https://host:6443")
            : kind_ == K::TcpSocket ? QStringLiteral("127.0.0.1（服务端模式可填 0.0.0.0）")
            : isStorage ? QStringLiteral("对象存储 Endpoint 域名")
            : QStringLiteral("主机名或 IP 地址"));

        if (isComm) {
            showRow(commForm_, commMode_, kind_ == K::TcpSocket);
            const bool isSerial = kind_ == K::SerialPort;
            showRow(commForm_, serialDeviceRow_, isSerial);
            showRow(commForm_, commBaud_, isSerial);
            showRow(commForm_, commDataBits_, isSerial);
            showRow(commForm_, commStopBits_, isSerial);
            showRow(commForm_, commParity_, isSerial);
            showRow(commForm_, commLineEnding_, true);
            showRow(commForm_, commHexDisplay_, true);
        }

        const bool hasCreds = isStorage || isK8s || isLdap;
        credentials_->parentWidget()->setVisible(hasCreds);
        if (hasCreds) {
            showRow(credentials_, user_, isStorage || isLdap);
            showRow(credentials_, password_, true);
            if (auto *uLabel = qobject_cast<QLabel *>(credentials_->labelForField(user_)))
                uLabel->setText(isStorage ? QStringLiteral("Access Key ID：")
                                          : QStringLiteral("Bind DN："));
            if (auto *pLabel = qobject_cast<QLabel *>(credentials_->labelForField(password_)))
                pLabel->setText(isStorage ? QStringLiteral("Secret Access Key：")
                                          : isK8s ? QStringLiteral("Bearer Token（可选）：")
                                          : QStringLiteral("Bind 密码："));
            showRow(credentials_, extra_->oracleRole, false);
            showRow(credentials_, extra_->externalAuthentication, false);
            showRow(credentials_, cloudSecretRow_, false);
            passwordless_->setVisible(false);
            extra_->savePassword->setVisible(true);
            extra_->savePassword->setEnabled(quesail::localSecretStoreAvailable());
            user_->setEnabled(true);
            password_->setEnabled(true);
        }

        driverReady_ = true;
        for (const auto &d : quesail::driverRegistry()) {
            if (d.id == kind_) { driverReady_ = d.ready; break; }
        }
        back_->setEnabled(!testing_);
        test_->setEnabled(!testing_ && driverReady_);
        if (!testing_) setResult({});
        return;
    }
    if (auto *epLabel = qobject_cast<QLabel *>(general_->labelForField(endpoint_)))
        epLabel->setText(QStringLiteral("主机与端口："));
    host_->setPlaceholderText(quesail::ui::clusterHostPlaceholderFor(kind_));
    passwordless_->setVisible(true);
    drivers_->show();
    tabs_->addTab(generalPage_, icon("server"), "常规");
    tabs_->addTab(advancedPage_, icon("sliders-horizontal"), "高级");
    if (dbTab) tabs_->addTab(databasePage_, icon("database"), "数据库");
    if (!quesail::isManualJdbc(kind_) && !local && kind_!=K::Firebird && kind_!=K::ZooKeeper && kind_!=K::RocketMq && kind_!=K::Ignite3 && kind_!=K::IoTDb && (!quesail::usesJdbcCatalog(kind_) || quesail::isSpanner(kind_)) && !quesail::isHiveThrift(kind_))
        tabs_->addTab(sslPage_, icon("shield-check"), "SSL");
    if (!quesail::isManualJdbc(kind_) && (kind_==K::SQLite || !local) && !fileMode && kind_!=K::Kafka && kind_!=K::RocketMq && !quesail::isSpanner(kind_) && kind_!=K::BigQuery) tabs_->addTab(extra_->sshPage, icon("terminal"), "SSH");
    if (quesail::isMySqlFamily(kind_) || quesail::usesNativePostgres(kind_) || kind_ == K::SQLite)
        tabs_->addTab(extra_->httpPage, icon("globe"), "HTTP");
    if (quesail::supportsConnectionProxy(kind_))
        tabs_->addTab(extra_->proxyPage, icon("network"), "代理");
    tabs_->addTab(extra_->notesPage, icon("sticky-note"), "备注");
    extra_->updateKind(kind_);
    version_->clear();version_->addItem("自动检测",QVariant::fromValue(quesail::DatabaseVersion::Auto));for(const auto& v:quesail::versionsFor(kind_))version_->addItem(v.name,QVariant::fromValue(v.version));
    const auto httpService = quesail::httpServiceInfo(kind_);
    const bool searchAuthentication = httpService && httpService->auth == quesail::HttpServiceAuth::BasicOrApiKey;
    const bool httpToken = httpService && !searchAuthentication && httpService->auth != quesail::HttpServiceAuth::Basic &&
        httpService->auth != quesail::HttpServiceAuth::Dynamo && httpService->auth != quesail::HttpServiceAuth::Nacos &&
        httpService->auth != quesail::HttpServiceAuth::Influx;
    const bool hasCredentials = !local && kind_ != K::RocketMq && kind_ != K::RavenDb && !quesail::isSpanner(kind_);
    redisUri_->setVisible(quesail::isRedisFamily(kind_));
    const bool redis = quesail::isRedisFamily(kind_);
    const bool sentinel = redis && redisMode_->currentIndex() == int(quesail::RedisMode::Sentinel);
    showRow(general_, redisMode_, redis);
    showRow(general_, redisSeeds_, redis && redisMode_->currentIndex() != int(quesail::RedisMode::Standalone));
    showRow(general_, redisMaster_, sentinel);
    showRow(general_, redisSentinelAuth_, sentinel);
    showRow(general_, redisSentinelUser_, sentinel && redisSentinelAuth_->isChecked());
    showRow(general_, redisSentinelPassword_, sentinel && redisSentinelAuth_->isChecked());
    const bool manualJdbc = quesail::isManualJdbc(kind_);
    const bool directJdbcCapable = quesail::supportsDirectJdbcUrlMode(kind_) && !manualJdbc && !local && !fileMode;
    const bool inUrlMode = manualJdbc || (directJdbcCapable && jdbcMode_ && jdbcMode_->currentIndex() == 1);
    showRow(general_, jdbcMode_, directJdbcCapable); showRow(general_, jdbcUrlRow_, inUrlMode); showRow(general_, endpoint_, !local && !fileMode && !inUrlMode); showRow(general_, sqlDialect_, quesail::supportsUserDialectSelection(kind_));
    if (const auto* manual = quesail::manualJdbcProfile(kind_)) jdbcUrl_->setPlaceholderText(kind_ == K::Kyuubi ? QStringLiteral("jdbc:kyuubi://host:10009/default（支持 ZooKeeper HA：jdbc:kyuubi://zk1:2181,zk2:2181/db;serviceDiscoveryMode=zooKeeper;zooKeeperNamespace=kyuubi）") : QString::fromLatin1(manual->exampleUrl));
    else if (kind_ == K::Hive || kind_ == K::SparkSql) jdbcUrl_->setPlaceholderText(QStringLiteral("jdbc:hive2://zk1:2181,zk2:2181/default;serviceDiscoveryMode=zooKeeper;zooKeeperNamespace=hiveserver2"));
    else jdbcUrl_->setPlaceholderText(kind_ == K::Dameng ? QStringLiteral("jdbc:dm://host1:5236,host2:5236/DMSERVER") : kind_ == K::OpenGauss ? QStringLiteral("jdbc:opengauss://host1:5432,host2:5432/postgres?targetServerType=master") : kind_ == K::GaussDb ? QStringLiteral("jdbc:gaussdb://host1:8000,host2:8000/postgres?targetServerType=master") : QStringLiteral("jdbc:<protocol>://host:port/database"));
    if (jdbcUriFillBtn_) jdbcUriFillBtn_->setVisible(!local && !fileMode && !redis && !inUrlMode && !standaloneSsh);
    credentials_->parentWidget()->setVisible(hasCredentials);
    if (auto* label = qobject_cast<QLabel*>(credentials_->labelForField(user_)))
        label->setText((kind_ == K::DynamoDb || kind_ == K::Sqs) ? "Access Key ID：" : "用户名：");
    showRow(credentials_, user_, kind_ != K::BigQuery && !httpToken);
    user_->setToolTip(searchAuthentication ? "填写用户名可使用密码认证，留空时使用 API 密钥。" : QString{});
    if (auto* label = qobject_cast<QLabel*>(credentials_->labelForField(password_)))
        label->setText(kind_==K::ServiceBus?"Azure ARM 令牌：":kind_==K::BigQuery?"OAuth 访问令牌：":(kind_==K::DynamoDb || kind_==K::Sqs)?"Secret Access Key：":
                       kind_==K::InfluxDb?"密码或 API 令牌：":searchAuthentication?"密码或 API 密钥：":httpToken?"API 密钥或令牌：":"密码：");
    const bool initialPath=kind_!=K::ManticoreSearch && !dbTab && (!httpService || httpService->resourceLabel) && kind_!=K::Mqtt && kind_!=K::Nats && !inUrlMode && !(kind_==K::OceanBaseOracle || kind_==K::Dameng || kind_==K::RabbitMq || kind_==K::Kafka || kind_==K::RocketMq);
    port_->setToolTip(kind_==K::RocketMq ? "NameServer 端口，默认 9876。需要连通返回的 Broker 地址。" : kind_==K::RabbitMq ? "Management HTTP 端口，默认 15672。HTTPS 请填写管理端监听端口。" : QString{});
    showRow(general_, path_, initialPath);browse_->setVisible(local || h2File || kind_==K::Firebird);quesail::ConnectionProfile tmpRemote;extra_->apply(tmpRemote);const bool remoteOrHttp=tmpRemote.ssh.enabled || tmpRemote.http.enabled;showRow(general_, localCreate_, localCreate_->updateForDriver(kind_, fileMode, editing_, remoteOrHttp));localCreate_->syncHostControls(browse_, save_, database_, readOnly_, kind_, fileMode, remoteOrHttp);databaseLabel_->setText(httpService && httpService->resourceLabel?QString::fromUtf8(httpService->resourceLabel):(local || fileMode)?"数据库文件：":kind_==K::Oracle?"服务名称：":quesail::isRedisFamily(kind_)?"数据库编号：":(kind_==K::Ignite2 || kind_==K::Ignite3 || quesail::isHiveThrift(kind_))?"初始 Schema：":kind_==K::NebulaGraph?"初始图空间：":kind_==K::BigQuery?"项目与数据集：":quesail::isSpanner(kind_)?"数据库资源：":quesail::isInterSystems(kind_)?"Namespace：":quesail::isCqlFamily(kind_)?"初始 Keyspace：":kind_==K::ZooKeeper?"起始节点：":quesail::isEtcd(kind_)?"起始键前缀：":quesail::isTrinoFamily(kind_)?"初始 Catalog：":"初始数据库：");database_->setPlaceholderText(kind_==K::Apollo?"可选，填写默认 AppId":kind_==K::Nacos?"可选，填写有权限的命名空间 ID":kind_==K::Consul?"留空浏览全部键，或输入前缀":kind_==K::ChromaDb?"留空使用默认租户和数据库，或输入租户/数据库":kind_==K::VictoriaMetrics?"单节点留空，集群输入 accountID[:projectID]":kind_==K::InfluxDb3?"查询使用的默认数据库":kind_==K::InfluxDb?"默认组织（2.x）或数据库名称（1.x）":localCreate_->isCreateMode()?database_->placeholderText():h2File?"选择现有 .mv.db 文件":fbFile?"选择现有 .fdb 或 .gdb 文件":kind_==K::DuckDb?"选择现有 DuckDB 文件":kind_==K::Access?"选择现有 MDB 或 ACCDB 文件":local?"选择现有 SQLite 数据库文件":kind_==K::Oracle?"例如 FREEPDB1":quesail::isRedisFamily(kind_)?"默认 0":kind_==K::IoTDb?"可选，树模型使用完整路径":kind_==K::BigQuery?"项目，或项目.数据集":quesail::isSpanner(kind_)?"projects/项目/instances/实例/databases/数据库":quesail::isInterSystems(kind_)?"例如 USER 或 %SYS":quesail::isCqlFamily(kind_)?"可选，留空浏览所有 Keyspace":kind_==K::ZooKeeper?"默认 /，请输入绝对 znode 路径":quesail::isEtcd(kind_)?"留空浏览根，或输入前缀":quesail::isTrinoFamily(kind_)?"可选，例如 tpch":kind_==K::Firebird?"服务端数据库别名或文件路径":quesail::isHiveThrift(kind_)?"默认 default":quesail::usesJdbcCatalog(kind_)?"输入数据库名称":"postgres");
    readOnly_->setText(kind_==K::Neo4j?"只读路由":"只读连接");
    readOnly_->setToolTip(kind_==K::Dameng ? "以只读会话模式连接达梦；建议同时配合数据库只读账号" : QString{});
    readOnlySupported_ = (kind_==K::Mqtt || kind_==K::PubSub || kind_==K::ServiceBus || kind_==K::Sqs || kind_==K::Artemis || kind_==K::Nats || kind_==K::RabbitMq || kind_==K::RocketMq || kind_==K::Kafka || kind_==K::Pulsar || kind_==K::ZooKeeper || kind_==K::Nacos || kind_==K::Apollo || kind_==K::Consul || quesail::isEtcd(kind_) || quesail::supportsVectorService(kind_) || kind_==K::ManticoreSearch || kind_==K::Access || kind_==K::DynamoDb || kind_==K::InfluxDb3 || kind_==K::Dameng || (kind_ != K::Dolt && !quesail::usesPostgresDatabaseCatalogJdbc(kind_) && kind_ != K::TdSql && (quesail::isRedisFamily(kind_) || quesail::supportsSearchIndexManagement(kind_) || kind_==K::Neo4j || (!quesail::isManualJdbc(kind_) && (!quesail::nativeWireProfile(kind_) || quesail::isMySqlFamily(kind_) || quesail::usesPostgresCatalogDdl(kind_)) && kind_!=K::IoTDb && kind_!=K::Tdengine && kind_!=K::Access && kind_!=K::CnosDb && kind_!=K::Databend && !quesail::isTrinoFamily(kind_) && !quesail::usesSchemaAtConnection(kind_) && kind_!=K::SQLServer && !quesail::isCommandDatabase(kind_) && kind_!=K::ClickHouse)))) && !localCreate_->isCreateMode();readOnly_->setEnabled(readOnlySupported_);if(!readOnlySupported_)readOnly_->setChecked(false);
    const bool oracle = kind_ == K::Oracle;
    showRow(general_, extra_->oracleDriverMode, oracle);
    showRow(general_, extra_->oracleAddress, oracle);
    showRow(general_, oracleIdentity_, oracle);
    showRow(credentials_, extra_->oracleRole, oracle);
    showRow(credentials_, extra_->externalAuthentication, oracle);
    showRow(credentials_, cloudSecretRow_, hasCredentials);
    extra_->savePassword->setVisible(hasCredentials);

    driverReady_ = false;
    for (const auto& driver : quesail::driverRegistry()) {
        if (driver.id != kind_) continue;
        driverNote_->setText(fbFile ? QStringLiteral("%1").arg(driver.name) : formatDriverNote(driver));
        driverReady_ = driver.ready;
        break;
    }
    back_->setEnabled(!testing_);
    const bool canGuide =
        ((quesail::usesJdbcDriver(kind_) || kind_ == K::Oracle || kind_ == K::SQLServer) &&
         quesail::jdbcBridgeSupported()) ||
        (quesail::isRedisFamily(kind_) && quesail::managedRedisSupported());
    test_->setEnabled(!testing_ && (driverReady_ || canGuide));
    if (!testing_) setResult({});
}
void ConnectionDialog::applyReadOnlyView() {
    setWindowTitle("查看连接");
    if (back_) back_->hide();
    if (drivers_) drivers_->hide();
    if (test_) test_->show();
    if (save_) { save_->hide(); save_->setEnabled(false); save_->setAutoDefault(false); save_->setDefault(false); }
    if (cancel_) { cancel_->setText("关闭"); cancel_->setAutoDefault(true); cancel_->setDefault(true); }
    if (browse_) browse_->hide();
    if (redisUri_) redisUri_->hide();
    if (generalDatabases_) generalDatabases_->hide();
    if (initialDatabases_) initialDatabases_->hide();
    if (tabs_) {
        for (int i = 0; i < tabs_->count(); ++i) {
            auto* page = tabs_->widget(i);
            if (!page) continue;
            for (auto* edit : page->findChildren<QLineEdit*>()) edit->setReadOnly(true);
            for (auto* edit : page->findChildren<QPlainTextEdit*>()) edit->setReadOnly(true);
            for (auto* spin : page->findChildren<QAbstractSpinBox*>()) {
                spin->setReadOnly(true);
                spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
            }
            for (auto* combo : page->findChildren<QComboBox*>()) combo->setEnabled(false);
            for (auto* button : page->findChildren<QAbstractButton*>()) button->setEnabled(false);
            for (auto* view : page->findChildren<QAbstractItemView*>()) view->setEditTriggers(QAbstractItemView::NoEditTriggers);
        }
    }
}
void ConnectionDialog::showSettings() {
    if (picker_ && pages_->currentWidget() == picker_) {
        if (pendingKind_ == K::Unknown)
            return;
        if (!settings_)
            buildSettings();
        const auto activeCard = quesail::isOceanBase(kind_) ? K::OceanBase : kind_;
        if (pendingKind_ != activeCard)
            chooseDriver(pendingKind_);
        next_->setDefault(false);
    }
    pages_->setCurrentWidget(settings_);
    if (readOnlyView_) {
        applyReadOnlyView();
        if (cancel_) cancel_->setFocus();
    } else {
        name_->setFocus();
        save_->setDefault(true);
    }
}

void ConnectionDialog::showPicker() {
    if (!picker_ || testing_)
        return;
    pages_->setCurrentWidget(picker_);
    if (settings_)
        save_->setDefault(false);
    next_->setDefault(true);
}

quesail::ConnectionProfile ConnectionDialog::profile() const {
    if (!settings_) {
        auto profile = original_;
        profile.driver = K::Unknown;
        return profile;
    }
    if (kind_ == K::Ssh) {
        quesail::ConnectionProfile p;
        p.driver = K::Ssh;
        extra_->apply(p);
        p.ssh.jumpIds = sshJumpIds_;
        p.ssh.inlineJumps = sshInlineJumps_;
        p.ssh.portForwards = sshPortForwards_;
        p.ssh.environment = quesail::SshEnvironment(sshEnvironment_->currentIndex());
        p.id = original_.id;
        p.name = name_->text().trimmed();
        p.groupId = group_->currentData().toString();
        if (environment_)
            p.environment = static_cast<quesail::ConnectionEnvironment>(environment_->currentData().toInt());
        p.credentialStorePath = original_.credentialStorePath;
        p.host = p.ssh.host;
        p.port = p.ssh.port;
        p.user = p.ssh.user;
        p.tls = false;
        p.credentialSource = p.ssh.savePassword || p.ssh.savePassphrase
            ? quesail::CredentialSource::LocalEncrypted : quesail::CredentialSource::Prompt;
        p.secretsLoaded = original_.secretsLoaded || p.ssh.password != original_.ssh.password ||
            p.ssh.passphrase != original_.ssh.passphrase;
        return p;
    }
    if (quesail::isObjectStorage(kind_) || quesail::isCommProtocol(kind_) || quesail::isInfraService(kind_)) {
        auto p = original_;
        p.driver = kind_;
        p.id = original_.id;
        p.name = name_->text().trimmed();
        p.groupId = group_->currentData().toString();
        if (environment_)
            p.environment = static_cast<quesail::ConnectionEnvironment>(environment_->currentData().toInt());
        p.notes = extra_->notesPage ? QString{} : p.notes;
        extra_->apply(p);
        p.ssh = {};
        p.http = {};
        p.oracle = {};
        p.advanced = {};
        p.ssl = {};
        p.host = kind_ == K::SerialPort ? serialDevice_->currentText().trimmed() : host_->text().trimmed();
        p.port = kind_ == K::SerialPort ? 1 : port_->value();
        p.user = user_->text().trimmed();
        p.password = password_->text();
        p.readOnly = false;
        p.version = quesail::DatabaseVersion::Auto;
        if (quesail::isObjectStorage(kind_)) {
            p.tls = storageTls_->isChecked();
            p.objectStorage.region = storageRegion_->text().trimmed(); p.objectStorage.bucket = storageBucket_->text().trimmed();
            p.objectStorage.customDomain = storageCustomDomain_->text().trimmed();
            p.objectStorage.pathStyle = storagePathStyle_->isChecked(); p.objectStorage.ignoreSslErrors = storageIgnoreSsl_->isChecked();
            p.credentialSource = p.savePassword ? quesail::CredentialSource::LocalEncrypted : quesail::CredentialSource::Prompt;
        } else if (quesail::isCommProtocol(kind_)) {
            p.tls = false;
            p.savePassword = false;
            p.credentialSource = quesail::CredentialSource::Passwordless;
            p.comm.mode = kind_ == K::TcpSocket ? commMode_->currentData().toString() : QString{};
            p.comm.baudRate = commBaud_->currentData().toInt();
            p.comm.dataBits = commDataBits_->currentData().toInt();
            p.comm.stopBits = commStopBits_->currentData().toInt();
            p.comm.parity = commParity_->currentData().toString();
            p.comm.lineEnding = commLineEnding_->currentData().toInt();
            p.comm.hexDisplay = commHexDisplay_->isChecked();
        } else if (kind_ == K::Kubernetes) {
            p.kubernetes.kubeconfigPath = kubeconfigPath_->text().trimmed();
            p.kubernetes.context = kubeContext_->currentText().trimmed();
            p.kubernetes.defaultNamespace = kubeNamespace_->text().trimmed();
            p.kubernetes.insecureSkipTlsVerify = kubeSkipTls_->isChecked();
            p.tls = !p.kubernetes.insecureSkipTlsVerify;
            p.credentialSource = p.savePassword && !p.password.isEmpty()
                ? quesail::CredentialSource::LocalEncrypted
                : (p.password.isEmpty() ? quesail::CredentialSource::Passwordless : quesail::CredentialSource::Prompt);
        } else if (kind_ == K::Ldap) {
            p.tls = ldapLdaps_->isChecked();
            p.ldap.startTls = !p.tls && ldapStartTls_->isChecked();
            p.ldap.baseDn = ldapBaseDn_->text().trimmed();
            p.ldap.defaultFilter = ldapFilter_->text().trimmed();
            p.ldap.maskSecrets = ldapMaskSecrets_->isChecked();
            p.credentialSource = p.savePassword && !p.password.isEmpty()
                ? quesail::CredentialSource::LocalEncrypted
                : (p.user.isEmpty() ? quesail::CredentialSource::Passwordless : quesail::CredentialSource::Prompt);
        }
        if (p.driver != original_.driver) {
            p.detectedVersion = quesail::DatabaseVersion::Unknown;
            p.serverVersion.clear();
        }
        p.secretsLoaded = original_.secretsLoaded || password_->isModified() || p.password != original_.password;
        return p;
    }
    auto p=original_;
    p.redis = {};
    if (quesail::isRedisFamily(kind_)) {
        p.redis.mode = quesail::RedisMode(redisMode_->currentIndex());
        if (p.redis.mode != quesail::RedisMode::Standalone) {
            for (const auto &seed : redisSeeds_->text().split(','))
                if (!seed.trimmed().isEmpty()) p.redis.extraSeeds << seed.trimmed();
        }
        if (p.redis.mode == quesail::RedisMode::Sentinel) {
            p.redis.sentinelMaster = redisMaster_->text().trimmed();
            p.redis.sentinelAuthentication = redisSentinelAuth_->isChecked();
            p.redis.sentinelUser = redisSentinelUser_->text().trimmed();
            if (p.redis.sentinelAuthentication) p.redis.sentinelPassword = redisSentinelPassword_->text();
        }
    }
    extra_->apply(p);
    const bool keepJdbcUrl = quesail::isManualJdbc(kind_) || (quesail::supportsDirectJdbcUrlMode(kind_) && !quesail::isFileDatabase(kind_) && !(kind_==K::H2 && h2Mode_->currentIndex()==1) && !(kind_==K::Firebird && h2Mode_->currentIndex()==1) && jdbcMode_ && jdbcMode_->currentIndex() == 1);
    p.jdbcConnectionUrl = keepJdbcUrl && jdbcUrl_ ? jdbcUrl_->toPlainText().trimmed() : QString{};
    p.sqlDialectOverride = quesail::supportsUserDialectSelection(kind_) && sqlDialect_ ? sqlDialect_->currentData().toString().trimmed().toLower() : QString{};
    if (p.ssh.enabled) { p.ssh.jumpIds = sshJumpIds_; p.ssh.inlineJumps = sshInlineJumps_; }
    else { p.ssh.jumpIds.clear(); p.ssh.inlineJumps.clear(); }
    p.name=name_->text().trimmed();ConnectionDialogScopeAccess::applyScopeToProfile(*this,p);p.groupId=group_->currentData().toString();if(environment_)p.environment=static_cast<quesail::ConnectionEnvironment>(environment_->currentData().toInt());p.driver=kind_;p.h2File=kind_==K::H2 && h2Mode_->currentIndex()==1;p.firebirdEmbedded=kind_==K::Firebird && h2Mode_->currentIndex()==1;p.version=version_->currentData().value<quesail::DatabaseVersion>();p.host=host_->text().trimmed();p.port=port_->value();p.database=(quesail::isMySqlFamily(kind_) || quesail::isAnalyticalMySql(kind_) || kind_==K::SQLServer?initialDatabase_:database_)->text().trimmed();p.mongoAuthDatabase=quesail::isMongoFamily(kind_)?mongoAuthDatabase_->text().trimmed():QString{};p.user=user_->text().trimmed();p.password=password_->text();p.cloudAuth=cloudAuth_;p.secretReference=secretRef_;p.tls=tls_->isChecked();p.readOnly=readOnlySupported_ && readOnly_->isChecked();const bool snowflakeSso=p.driver==K::Snowflake && p.advanced.snowflakeAuthMode==quesail::SnowflakeAuthMode::ExternalBrowserSso;if(snowflakeSso || quesail::usesDynamicCredentials(p))p.password.clear();p.savePassword=p.savePassword && !passwordless_->isChecked() && !(p.driver==K::Oracle && p.oracle.externalAuthentication) && !quesail::sqlServerUsesExternalAuth(p) && !snowflakeSso && !quesail::usesDynamicCredentials(p);p.credentialSource=passwordless_->isChecked()?quesail::CredentialSource::Passwordless:(p.savePassword || p.ssh.savePassword || p.ssh.savePassphrase || p.http.savePassword || p.proxy.savePassword || p.ssl.saveDamengKeystorePassword || p.secretReference.saveVaultAuthSecret)?quesail::CredentialSource::LocalEncrypted:quesail::usesExternalDatabaseAuth(p)?quesail::CredentialSource::Passwordless:quesail::CredentialSource::Prompt;p.secretsLoaded=original_.secretsLoaded || password_->isModified() || p.password!=original_.password || p.ssh.password!=original_.ssh.password || p.ssh.passphrase!=original_.ssh.passphrase || p.http.password!=original_.http.password || p.proxy.password!=original_.proxy.password || p.ssl.damengKeystorePassword!=original_.ssl.damengKeystorePassword || p.secretReference.vaultAuthSecret!=original_.secretReference.vaultAuthSecret;p.credentialContainer.clear();p.credentialVariable.clear();if(p.driver==K::OceanBaseOracle || p.driver==K::Dameng || p.driver==K::ManticoreSearch || quesail::isManualJdbc(p.driver))p.database.clear();if(p.driver!=original_.driver){p.detectedVersion=quesail::DatabaseVersion::Unknown;p.serverVersion.clear();}if(quesail::usesNativePostgres(p.driver) && p.database.isEmpty())p.database="postgres";if(p.h2File || p.firebirdEmbedded){p.ssh.enabled=false;if(!p.database.isEmpty())p.database=QFileInfo(p.database).absoluteFilePath();}if((quesail::usesJdbcCatalog(p.driver) && !quesail::isSpanner(p.driver)) || p.driver==K::Firebird)p.tls=false;if(quesail::isFileDatabase(p.driver) && !p.http.enabled && !p.ssh.enabled && !p.database.isEmpty())p.database=QFileInfo(p.database).absoluteFilePath();if(localCreated_)localCreate_->applyCreatedProfileDefaults(p);return p;
}

void ConnectionDialog::updateCloudSecretSummary() {
    if (!cloudSecretStatus_) return;
    QStringList parts;
    if (cloudAuth_.provider != quesail::CloudAuthProvider::None)
        parts << quesail::cloudAuthProviderLabel(cloudAuth_.provider);
    if (secretRef_.kind != quesail::SecretManagerKind::None)
        parts << (secretRef_.kind == quesail::SecretManagerKind::HashiCorpVault ? quesail::secretManagerKindLabel(secretRef_.kind) + (secretRef_.vaultTransport == quesail::VaultTransportMode::HttpApi ? QStringLiteral(" (HTTP API)") : QStringLiteral(" (CLI)")) : quesail::secretManagerKindLabel(secretRef_.kind));
    cloudSecretStatus_->setText(parts.isEmpty() ? QStringLiteral("未启用") : parts.join(QStringLiteral(" · ")));
}

void ConnectionDialog::updateCredentialInputStates() {
    if (!password_ || !user_ || !passwordless_ || !extra_) return;
    const bool oracle = kind_ == K::Oracle;
    const bool oracleExternal = oracle && extra_->externalAuthentication->isChecked();
    const bool sqlServerNoUser = kind_ == K::SQLServer &&
        extra_->sqlServerAuthMode() == quesail::SqlServerAuthMode::WindowsIntegrated;
    const bool sqlServerNoPwd = kind_ == K::SQLServer &&
        (extra_->sqlServerAuthMode() == quesail::SqlServerAuthMode::WindowsIntegrated ||
         extra_->sqlServerAuthMode() == quesail::SqlServerAuthMode::AzureEntraInteractive ||
         extra_->sqlServerAuthMode() == quesail::SqlServerAuthMode::AzureEntraDefault);
    const bool snowflakeSso = kind_ == K::Snowflake &&
        extra_->snowflakeAuthMode() == quesail::SnowflakeAuthMode::ExternalBrowserSso;
    const bool snowflakeKeyPair = kind_ == K::Snowflake &&
        extra_->snowflakeAuthMode() == quesail::SnowflakeAuthMode::KeyPair;
    const bool dynamicCreds = cloudAuth_.provider != quesail::CloudAuthProvider::None ||
                              secretRef_.kind != quesail::SecretManagerKind::None;
    user_->setEnabled(!oracleExternal && !sqlServerNoUser);
    const bool pwdDisabled = passwordless_->isChecked() || (kind_ == K::SQLite && !extra_->sqliteEncrypted()) || (kind_ == K::DuckDb && !extra_->duckDbNeedsCredential()) ||
                             oracleExternal || sqlServerNoPwd || snowflakeSso || dynamicCreds;
    password_->setEnabled(!pwdDisabled);
    password_->setPlaceholderText(snowflakeKeyPair ? QStringLiteral("私钥口令（可选）") : (kind_ == K::DuckDb && extra_->duckDbNeedsCredential()) ? quesail::trText(QStringLiteral("MotherDuck Token 或加密密钥")) : QString{});
    extra_->savePassword->setEnabled(!pwdDisabled && quesail::localSecretStoreAvailable());
    if (passwordless_->isChecked() || snowflakeSso || dynamicCreds)
        extra_->savePassword->setChecked(false);
}

void ConnectionDialog::configureSshRoutes(const QVector<quesail::ConnectionProfile> &profiles, const QString &id,
        std::function<bool(quesail::ConnectionProfile &, bool)> resolve,
        std::function<bool(const QString &, const QString &)> trust) {
    resolveSshRoute_ = std::move(resolve);
    trustSshHop_ = std::move(trust);
    for (const auto &candidate : profiles)
        if (candidate.driver == K::Ssh && candidate.id != id)
            sshRouteChoices_.insert(candidate.id, QString("%1  (%2@%3:%4)")
                .arg(candidate.name, candidate.ssh.user, candidate.ssh.host).arg(candidate.ssh.port));
    updateSshRouteLabel();
}

void ConnectionDialog::setSshDefaults(const quesail::SshSessionOptions &options) {
    sshDefaults_ = options;
    if (extra_) extra_->setSshDefaults(options);
}

void ConnectionDialog::updateSshRouteLabel() {
    if (!editSshRoute_) return;
    QStringList chain{quesail::trText(QStringLiteral("本机"))};
    for (const auto &id : sshJumpIds_) {
        if (sshRouteChoices_.contains(id)) {
            chain << sshRouteChoices_.value(id);
        } else {
            const auto found = std::find_if(sshInlineJumps_.cbegin(), sshInlineJumps_.cend(),
                                            [&](const auto &hop) { return hop.id == id; });
            chain << (found != sshInlineJumps_.cend()
                          ? quesail::ui::formatSshInlineJumpLabel(*found)
                          : quesail::trText(QStringLiteral("连接已移除")));
        }
    }
    chain << quesail::trText(QStringLiteral("目标主机"));
    const auto route = chain.join("  →  ");
    editSshRoute_->setText(sshJumpIds_.isEmpty() ? quesail::trText(QStringLiteral("直连 · 配置跳板"))
        : quesail::trText(QString("%1 层跳板 · 编辑链路")).arg(sshJumpIds_.size()));
    editSshRoute_->setToolTip(Qt::convertFromPlainText(route));
    editSshRoute_->setAccessibleDescription(route);
}

bool ConnectionDialog::trustJumpHopHostKey(const QString &hopId, const QString &key) {
    for (auto &hop : sshInlineJumps_) {
        if (hop.id == hopId) {
            hop.hostKey = key;
            return true;
        }
    }
    return trustSshHop_ && trustSshHop_(hopId, key);
}

void ConnectionDialog::editSshRoute() {
    if (!quesail::ui::editSshJumpRouteDialog(this, sshRouteChoices_, sshJumpIds_, sshInlineJumps_, readOnlyView_))
        return;
    updateSshRouteLabel();
    setResult({});
}

void ConnectionDialog::selectEnvironmentTier(quesail::ConnectionEnvironment env) {
    if (!environment_)
        return;
    const int idx = environment_->findData(int(env));
    if (idx >= 0)
        environment_->setCurrentIndex(idx);
    updateEnvironmentPolicyHint();
}

void ConnectionDialog::updateEnvironmentPolicyHint() {
    if (!environment_ || !environmentPolicyHint_)
        return;
    const auto env = static_cast<quesail::ConnectionEnvironment>(environment_->currentData().toInt());
    if (envDevBtn_)
        envDevBtn_->setChecked(env == quesail::ConnectionEnvironment::Development);
    if (envTestBtn_)
        envTestBtn_->setChecked(env == quesail::ConnectionEnvironment::Testing);
    if (envProdBtn_)
        envProdBtn_->setChecked(env == quesail::ConnectionEnvironment::Production);

    const auto &c = quesail::activeThemeSpec().colors;
    QString bg = c.bgSubtle;
    QString fg = c.textSecondary;
    QString border = c.border;
    QString hint;

    switch (env) {
    case quesail::ConnectionEnvironment::Development:
        bg = c.badgeDevBg;
        fg = c.badgeDevFg;
        border = c.badgeDevFg;
        hint = quesail::trText(QStringLiteral(
            "开发策略：允许直接执行 DDL/DML，仅对无 WHERE 整表删除等极高危语句轻量提示；默认不强制只读，无生产水印。"));
        break;
    case quesail::ConnectionEnvironment::Testing:
        bg = c.badgeTestBg;
        fg = c.badgeTestFg;
        border = c.badgeTestFg;
        hint = quesail::trText(QStringLiteral(
            "测试策略：高危写操作与 DDL 变更弹出二次确认并提示回滚脚本；SSH 高危运维命令需二次确认放行；无生产水印。"));
        break;
    case quesail::ConnectionEnvironment::Production:
        bg = c.badgeProdBg;
        fg = c.badgeProdFg;
        border = c.badgeProdFg;
        hint = quesail::trText(QStringLiteral(
            "生产策略：建议启用只读连接与高危语句拦截护栏；查询、网格、设计器与 SSH 视图将叠加「生产环境 · PRODUCTION」防误操作水印。"));
        break;
    case quesail::ConnectionEnvironment::Staging:
        bg = c.badgeStagingBg;
        fg = c.badgeStagingFg;
        border = c.badgeStagingFg;
        hint = quesail::trText(QStringLiteral(
            "预发兼容策略：向下兼容已有 Staging 配置，按准生产策略执行高危操作二次确认与回滚提示。"));
        break;
    case quesail::ConnectionEnvironment::Unspecified:
        hint = quesail::trText(QStringLiteral(
            "未指定环境：使用通用默认安全提示；建议明确选择「开发 / 测试 / 生产」以启用三级防呆策略与生产水印。"));
        break;
    }

    environmentPolicyHint_->setText(hint);
    environmentPolicyHint_->setStyleSheet(
        QStringLiteral("QLabel#connectionEnvironmentPolicyHint {"
                       " background:%1; color:%2; border:1px solid %3; border-radius:3px;"
                       " padding:5px 8px; font-size:11px; }")
            .arg(bg, fg, border));

    auto styleTier = [&](quesail::ui::Button *btn, const QString &tierBg, const QString &tierFg) {
        if (!btn)
            return;
        btn->setStyleSheet(
            QStringLiteral("QToolButton[envTierChip=\"true\"] {"
                           " background:%1; color:%2; border:1px solid %3; border-radius:2px; padding:3px 9px; }"
                           "QToolButton[envTierChip=\"true\"]:checked {"
                           " background:%4; color:%5; border:1px solid %5; font-weight:600; }"
                           "QToolButton[envTierChip=\"true\"]:hover { border-color:%6; }")
                .arg(c.bgSubtle, c.textSecondary, c.border, tierBg, tierFg, c.borderFocus));
    };
    styleTier(envDevBtn_, c.badgeDevBg, c.badgeDevFg);
    styleTier(envTestBtn_, c.badgeTestBg, c.badgeTestFg);
    styleTier(envProdBtn_, c.badgeProdBg, c.badgeProdFg);
}
void ConnectionDialog::refreshSerialDevices() {
    if (!serialDevice_) return;
    const QString prev = serialDevice_->currentText().trimmed();
    const QSignalBlocker block(serialDevice_);
    serialDevice_->clear();
    for (const auto &info : quesail::listSerialPorts()) {
        serialDevice_->addItem(QStringLiteral("%1 (%2)").arg(info.devicePath, info.displayName), info.devicePath);
    }
    serialDevice_->setCurrentText(prev);
}

void ConnectionDialog::refreshKubeContexts(bool notifyIfEmpty) {
    if (!kubeContext_) return;
    QString cfgPath = kubeconfigPath_->text().trimmed();
    if (cfgPath.isEmpty()) cfgPath = QDir::home().filePath(QStringLiteral(".kube/config"));
    QFile f(cfgPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        if (notifyIfEmpty) setResult(quesail::trText(QStringLiteral("无法读取 Kubeconfig 文件：%1")).arg(cfgPath), quesail::activeThemeSpec().colors.danger);
        return;
    }
    QString currentCtx;
    const auto contexts = quesail::parseKubeconfigYaml(QString::fromUtf8(f.read(512 * 1024)), &currentCtx);
    const QString prev = kubeContext_->currentText().trimmed();
    const QSignalBlocker block(kubeContext_);
    kubeContext_->clear();
    for (const auto &c : contexts) {
        kubeContext_->addItem(c.name, c.defaultNamespace);
    }
    if (!prev.isEmpty()) kubeContext_->setCurrentText(prev);
    else if (!currentCtx.isEmpty()) kubeContext_->setCurrentText(currentCtx);
    if (notifyIfEmpty) {
        setResult(contexts.isEmpty() ? QStringLiteral("未在 Kubeconfig 中解析到 Context")
                                     : quesail::trText(QStringLiteral("已加载 %1 个集群 Context")).arg(contexts.size()),
                  contexts.isEmpty() ? QString{} : QStringLiteral("#24734b"));
    }
}

void ConnectionDialog::refreshSshForwardTable() {
    if (!sshForwardTree_) return;
    sshForwardTree_->clear();
    for (int i = 0; i < sshPortForwards_.size(); ++i) {
        const auto &rule = sshPortForwards_.at(i);
        const QString bindText = QStringLiteral("%1:%2")
            .arg(rule.bindHost.trimmed().isEmpty()
                     ? (rule.mode == quesail::SshForwardMode::Remote ? QStringLiteral("0.0.0.0") : QStringLiteral("127.0.0.1"))
                     : rule.bindHost.trimmed())
            .arg(rule.bindPort == 0 ? quesail::trText(QStringLiteral("自动")) : QString::number(rule.bindPort));
        const QString targetText = rule.mode == quesail::SshForwardMode::Dynamic
            ? quesail::trText(QStringLiteral("SOCKS5 动态目标"))
            : QStringLiteral("%1:%2").arg(rule.targetHost).arg(rule.targetPort);
        auto *item = new QTreeWidgetItem(sshForwardTree_, {
            quesail::sshForwardModeLabel(rule.mode),
            bindText,
            targetText,
            quesail::trText(rule.autoStart ? QStringLiteral("是") : QStringLiteral("否")),
            rule.name
        });
        item->setData(0, Qt::UserRole, i);
    }
}

void ConnectionDialog::editSshForwardRule(int index) {
    using namespace quesail::ui;
    const bool editingRule = index >= 0 && index < sshPortForwards_.size();
    quesail::SshPortForwardRule initial = editingRule ? sshPortForwards_.at(index) : quesail::SshPortForwardRule{};
    Dialog dialog(this);
    dialog.setWindowTitle(editingRule ? QStringLiteral("编辑端口转发规则") : QStringLiteral("新增端口转发规则"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;

    auto *mode = new Select(&dialog);
    mode->addItem(quesail::sshForwardModeLabel(quesail::SshForwardMode::Local), int(quesail::SshForwardMode::Local));
    mode->addItem(quesail::sshForwardModeLabel(quesail::SshForwardMode::Remote), int(quesail::SshForwardMode::Remote));
    mode->addItem(quesail::sshForwardModeLabel(quesail::SshForwardMode::Dynamic), int(quesail::SshForwardMode::Dynamic));
    mode->setCurrentIndex(qMax(0, mode->findData(int(initial.mode))));

    auto *bindHost = new TextInput(&dialog);
    bindHost->setText(initial.bindHost.isEmpty() ? QStringLiteral("127.0.0.1") : initial.bindHost);

    auto *localPort = new NumberInput(&dialog);
    localPort->setRange(1, 65535);
    localPort->setValue(initial.bindPort > 0 ? initial.bindPort : 15432);

    auto *targetHost = new TextInput(&dialog);
    targetHost->setText(initial.targetHost.isEmpty() ? QStringLiteral("127.0.0.1") : initial.targetHost);

    auto *targetPort = new NumberInput(&dialog);
    targetPort->setRange(1, 65535);
    targetPort->setValue(initial.targetPort > 0 ? initial.targetPort : 5432);

    auto *desc = new TextInput(&dialog);
    desc->setText(initial.name);

    auto *enabled = new CheckBox(QStringLiteral("连接时自动启动"), &dialog);
    enabled->setChecked(initial.autoStart);

    form->addRow(QStringLiteral("转发模式"), mode);
    form->addRow(QStringLiteral("绑定地址"), bindHost);
    form->addRow(QStringLiteral("监听端口"), localPort);
    form->addRow(QStringLiteral("目标主机"), targetHost);
    form->addRow(QStringLiteral("目标端口"), targetPort);
    form->addRow(QStringLiteral("备注"), desc);
    form->addRow(QString(), enabled);
    layout->addLayout(form);

    const auto syncMode = [&] {
        const bool isDyn = static_cast<quesail::SshForwardMode>(mode->currentData().toInt()) == quesail::SshForwardMode::Dynamic;
        targetHost->setEnabled(!isDyn);
        targetPort->setEnabled(!isDyn);
    };
    connect(mode, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog, syncMode);
    syncMode();

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(QStringLiteral("确定"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto m = static_cast<quesail::SshForwardMode>(mode->currentData().toInt());
        if (m != quesail::SshForwardMode::Dynamic && targetHost->text().trimmed().isEmpty()) {
            targetHost->setFocus();
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &Dialog::reject);
    layout->addWidget(buttons);

    if (dialog.exec() != QDialog::Accepted) return;
    quesail::SshPortForwardRule out = initial;
    if (out.id.isEmpty()) out.id = QUuid::createUuid().toString(QUuid::Id128);
    out.mode = static_cast<quesail::SshForwardMode>(mode->currentData().toInt());
    out.bindHost = bindHost->text().trimmed();
    out.bindPort = localPort->value();
    out.targetHost = out.mode == quesail::SshForwardMode::Dynamic ? QString{} : targetHost->text().trimmed();
    out.targetPort = out.mode == quesail::SshForwardMode::Dynamic ? 0 : targetPort->value();
    out.name = desc->text().trimmed();
    out.autoStart = enabled->isChecked();
    if (editingRule) sshPortForwards_[index] = out;
    else sshPortForwards_.append(out);
    refreshSshForwardTable();
    if (!testing_) setResult({});
}

bool ConnectionDialog::promptMissingDriverIfNeeded(const quesail::ConnectionProfile& p) {
    const auto check = quesail::checkMissingDriverForConnection(p);
    if (check.reason != quesail::MissingDriverReason::JdbcJar &&
        check.reason != quesail::MissingDriverReason::JavaRuntime &&
        check.reason != quesail::MissingDriverReason::RedisLibrary) {
        return false;
    }
    quesail::ui::MessageDialog prompt(
        QMessageBox::Question,
        quesail::trText(QStringLiteral("缺少数据库驱动或运行时")),
        check.message,
        QMessageBox::NoButton,
        this);
    auto* goBtn = prompt.addButton(
        check.managedDownloadAvailable
            ? quesail::trText(QStringLiteral("前往下载并安装"))
            : quesail::trText(QStringLiteral("前往驱动管理")),
        QMessageBox::AcceptRole);
    prompt.addButton(quesail::trText(QStringLiteral("取消")), QMessageBox::RejectRole);
    prompt.setDefaultButton(goBtn);
    prompt.exec();
    if (prompt.clickedButton() == goBtn) {
        autoDownloadDriver_ = check.managedDownloadAvailable;
        done(ManageDrivers);
    } else {
        setResult(check.message, quesail::activeThemeSpec().colors.danger);
    }
    return true;
}

bool ConnectionDialog::validate(bool requireName) {
    auto p=profile();QString error;QWidget* focus=nullptr;
    if(requireName && p.name.isEmpty()){error="请填写连接名称。";focus=name_;}
    else if(kind_==K::Unknown){showPicker();return false;}
    else if(p.driver==K::Ssh){tabs_->setCurrentWidget(extra_->sshPage);}
    else if(quesail::isObjectStorage(p.driver) || quesail::isCommProtocol(p.driver) || quesail::isInfraService(p.driver)) {
        if (p.driver == K::SerialPort && p.host.isEmpty()) { error = "请选择或填写串口设备路径。"; focus = serialDevice_; }
        else if ((quesail::isObjectStorage(p.driver) || p.driver == K::Telnet || p.driver == K::TcpSocket || p.driver == K::Ldap) && p.host.isEmpty()) {
            error = "请填写主机或服务地址。"; focus = host_;
        }
    }
    else if(p.driver==K::SQLite && !p.http.enabled && !p.ssh.enabled && !p.sqlite.inMemory && (database_->text().trimmed().isEmpty() || !QFileInfo(p.database).isFile())){error="请选择已存在的 SQLite 数据库文件。";focus=database_;}else if(!quesail::isFileDatabase(p.driver) && !p.h2File && p.host.isEmpty() && !quesail::isManualJdbc(p.driver) && !(quesail::supportsDirectJdbcUrlMode(p.driver) && !p.jdbcConnectionUrl.trimmed().isEmpty()) && !(p.driver==K::Oracle && p.oracle.addressKind==quesail::OracleAddressKind::TNS)){error="请填写主机。";focus=host_;}else if(p.driver==K::Oracle && p.database.isEmpty() && p.jdbcConnectionUrl.trimmed().isEmpty()){error="请填写 Oracle 服务名称。";focus=database_;}
    if (error.isEmpty() && promptMissingDriverIfNeeded(p)) { return false; }
    if(error.isEmpty()){try{quesail::validateConnectionOptions(p);return true;}catch(const std::exception& e){error=QString::fromUtf8(e.what());}}tabs_->setCurrentWidget(p.driver==K::Ssh?extra_->sshPage:p.driver==K::Dameng && error.contains(".keystore")?sslPage_:error.contains("代理") && tabs_->indexOf(extra_->proxyPage)>=0?extra_->proxyPage:(error.contains("JDBC URL") || error.contains("凭据字段"))?generalPage_:quesail::usesJdbcDriver(p.driver) && (quesail::isManualJdbc(p.driver) || error.contains("JDBC JAR") || error.contains("Snowflake"))?advancedPage_:generalPage_);setResult(error, quesail::activeThemeSpec().colors.danger);if(focus)focus->setFocus();return false;
}
void ConnectionDialog::applyJdbcUrlFill(const QString &rawUrl) {
    quesail::ui::JdbcFormFillTargets targets; targets.kind = kind_;
    for (const auto &d : quesail::driverRegistry()) if (d.id == kind_) targets.defaultPort = d.defaultPort;
    targets.isManualJdbc = quesail::isManualJdbc(kind_); targets.inUrlMode = targets.isManualJdbc || (quesail::supportsDirectJdbcUrlMode(kind_) && jdbcMode_ && jdbcMode_->currentIndex() == 1);
    targets.name = name_; targets.host = host_; targets.port = port_; targets.database = (quesail::isMySqlFamily(kind_) || quesail::isAnalyticalMySql(kind_) || kind_ == K::SQLServer) ? initialDatabase_ : database_;
    targets.user = user_; targets.password = password_; targets.passwordless = passwordless_; targets.tls = tls_; targets.jdbcUrl = jdbcUrl_; targets.sqlDialect = sqlDialect_;
    if (extra_) { targets.hiveHttpPath = extra_->hiveHttpPathEdit(); targets.hivePrincipal = extra_->hivePrincipalEdit(); targets.connectTimeout = extra_->connectTimeoutSpin(); targets.charset = extra_->charsetSelect(); targets.extraOptions = extra_->extraOptionsEdit(); }
    const auto outcome = quesail::ui::applyParsedJdbcUrlToMissingFields(rawUrl, targets);
    if (!outcome.ok) { setResult(outcome.message, quesail::activeThemeSpec().colors.danger); return; }
    updateCredentialInputStates();
    QString msg = outcome.message;
    if (outcome.detectedDriver != K::Unknown && outcome.detectedDriver != kind_) msg += quesail::trText(QStringLiteral("（URL 协议对应 %1，如需切换请返回上一步选择）")).arg(quesail::trText(quesail::databaseKindName(outcome.detectedDriver)));
    setResult(msg);
}
void ConnectionDialog::setResult(const QString& text, const QString& color) {
    result_->setMessageColor(color);
    result_->setMessage(text);
}

void ConnectionDialog::loadInitialDatabases() {
    if (testing_ || !listsInitialDatabases(kind_) || !validate(false)) return;
    const auto requested = profile();
    auto discovery = requested;
    discovery.database = quesail::usesNativePostgres(kind_) ? "postgres" : QString{};
    if (quesail::usesPostgresDatabaseCatalogJdbc(kind_))
        discovery.database = requested.database;
    discovery.advanced.initialSql.clear();
    quesail::CatalogNode root;
    root.kind = "connection";
    const auto id = QUuid::createUuid().toString();
    if (!service_.catalog(discovery, root, id, true)) {
        setResult("正在处理其他数据库操作，请稍后刷新。");
        return;
    }
    databaseListId_ = id;
    databaseListProfile_ = requested;
    setTesting(true);
    setResult("正在读取数据库列表…");
}

void ConnectionDialog::setTesting(bool value) {
    testing_ = value;
    back_->setEnabled(!value && !readOnlyView_);
    drivers_->setEnabled(!value && !readOnlyView_);
    save_->setEnabled(!value && !readOnlyView_);
    const bool canGuide =
        ((quesail::usesJdbcDriver(kind_) || kind_ == K::Oracle || kind_ == K::SQLServer) &&
         quesail::jdbcBridgeSupported()) ||
        (quesail::isRedisFamily(kind_) && quesail::managedRedisSupported());
    if (extra_) extra_->setTransportTesting(value);
    test_->setEnabled(!value && (driverReady_ || canGuide));
    generalDatabases_->setEnabled(!value && !readOnlyView_ && driverReady_);
    initialDatabases_->setEnabled(!value && !readOnlyView_ && driverReady_);
}
void ConnectionDialog::handleSaveClicked() {
    if (readOnlyView_ || testing_) return;
    if (!localCreate_->isCreateMode()) { if (validate()) accept(); return; }
    auto c = profile(); if (c.name.isEmpty()) { setResult("请填写连接名称。", quesail::activeThemeSpec().colors.danger); name_->setFocus(); return; }
    if (!promptMissingDriverIfNeeded(c)) { createCancel_ = quesail::cancellation(); localCreate_->beginCreateSave(this, c, createCancel_, [this](bool b) { setTesting(b); }, [this](const QString& m, const QString& col) { setResult(m, col); }, [this](const QString& norm) { createCancel_.reset(); database_->setText(norm); localCreated_ = true; localCreate_->resetToOpenMode(); accept(); }); }
}
void ConnectionDialog::reject(){if(createCancel_)createCancel_->store(true);if(transportTester_)transportTester_->cancel();if(testing_)service_.cancel();Dialog::reject();}
void ConnectionDialog::runTransportTest(quesail::TransportTestKind kind) {
    if (testing_ || !transportTester_) return;
    auto c = profile(); if ((kind == quesail::TransportTestKind::Ssh || kind == quesail::TransportTestKind::Ssl) && (c.driver == K::Ssh || c.ssh.enabled) && !c.ssh.jumpIds.isEmpty() && resolveSshRoute_ && !resolveSshRoute_(c, true)) return;
    transportTester_->executeForDialog(this, kind, c, extra_->hostKey, [this](const QString &hopId, const QString &key) { return trustJumpHopHostKey(hopId, key); }, [this](bool b) { setTesting(b); }, [this, kind](const QString &m, const QString &hex, const QString &det) { extra_->setTransportTestResult(kind, m, hex, det); setResult(m, hex); }, [this, kind] { runTransportTest(kind); });
}

namespace { constexpr auto kFavoriteDriversKey = "connectionDialog/favoriteDrivers"; }
QSet<quesail::DatabaseKind> ConnectionDialog::favoriteDrivers() {
    QSettings settings; QSet<quesail::DatabaseKind> result;
    for (const QString& key : settings.value(QLatin1String(kFavoriteDriversKey)).toStringList())
        if (const auto kind = quesail::databaseKindFromKey(key); kind != quesail::DatabaseKind::Unknown) result.insert(kind);
    return result;
}
void ConnectionDialog::setFavoriteDrivers(const QSet<quesail::DatabaseKind>& kinds) {
    QStringList keys; keys.reserve(kinds.size());
    for (const auto kind : kinds) if (kind != quesail::DatabaseKind::Unknown) keys << quesail::databaseKindKey(kind);
    std::sort(keys.begin(), keys.end());
    QSettings().setValue(QLatin1String(kFavoriteDriversKey), keys);
}
bool ConnectionDialog::toggleFavoriteDriver(quesail::DatabaseKind kind) {
    if (kind == quesail::DatabaseKind::Unknown) return false;
    auto current = favoriteDrivers(); const bool added = !current.contains(kind);
    if (added) current.insert(kind); else current.remove(kind);
    setFavoriteDrivers(current); return added;
}

void ConnectionDialog::changeEvent(QEvent *event) {
    QDialog::changeEvent(event);
    if (event && event->type() == QEvent::LanguageChange) {
        updateSshRouteLabel();
        if (environment_) {
            const auto updateComboText = [&](quesail::ConnectionEnvironment env, const QString &key) {
                const int idx = environment_->findData(int(env));
                if (idx >= 0)
                    environment_->setItemText(idx, quesail::trText(key));
            };
            updateComboText(quesail::ConnectionEnvironment::Development, QStringLiteral("开发（Development）"));
            updateComboText(quesail::ConnectionEnvironment::Testing, QStringLiteral("测试（Testing）"));
            updateComboText(quesail::ConnectionEnvironment::Production, QStringLiteral("生产（Production）"));
            updateComboText(quesail::ConnectionEnvironment::Unspecified, QStringLiteral("未指定（默认）"));
            updateComboText(quesail::ConnectionEnvironment::Staging, QStringLiteral("预发（Staging · 兼容）"));
        }
        updateEnvironmentPolicyHint();
        if (oceanBaseTenantHint_) {
            const QString tenantHelp = QStringLiteral(
                "选择目标 OceanBase 租户的兼容模式。MySQL 兼容租户请选择 MySQL 模式，"
                "Oracle 兼容租户请选择 Oracle 模式。此选项决定客户端使用的连接方式与 SQL 方言。");
            oceanBaseTenantHint_->setToolTip(
                Qt::convertFromPlainText(quesail::trText(tenantHelp), Qt::WhiteSpaceNormal));
        }
    }
}
