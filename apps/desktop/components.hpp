#pragma once
#include "popup_surface.hpp"
#include "quesail/database_types.hpp"
#include "quick_action_icons.hpp"
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProxyStyle>
#include <QPushButton>
#include <QRadioButton>
#include <QResizeEvent>
#include <QScreen>
#include <QShowEvent>
#include <QSpinBox>
#include <QStyleFactory>
#include <QStyleOption>
#include <QStyledItemDelegate>
#include <QStyleHints>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <functional>
#include <utility>
class QSortFilterProxyModel;
class QStandardItemModel;

// Native Qt controls, central theme and consistent defaults. No browser runtime.
namespace quesail::ui {
// Non-activating hint placement shared by editor completion and diagnostics.
// Keep the entire caret line clear, including when Qt flips a popup upwards.
inline bool placeEditorHint(QWidget *hint, const QRect &caret, int gap) {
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
class DiagnosticCard final : public PopupSurface {
    QLabel *title_, *body_, *footer_;
    QTimer expiry_;
    QString fullMessage_;

public:
    explicit DiagnosticCard(QWidget *owner) : PopupSurface(owner, Qt::Tool | Qt::WindowDoesNotAcceptFocus) {
        setObjectName("sqlDiagnosticCard");
        setFocusPolicy(Qt::NoFocus);
        setAttribute(Qt::WA_ShowWithoutActivating);
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(15, 12, 15, 11);
        layout->setSpacing(7);
        title_ = new QLabel(this);
        title_->setObjectName("diagnosticCardTitle");
        body_ = new QLabel(this);
        body_->setObjectName("diagnosticCardBody");
        body_->setWordWrap(true);
        footer_ = new QLabel(this);
        footer_->setObjectName("diagnosticCardFooter");
        footer_->setWordWrap(true);
        for (auto *label : {title_, body_, footer_}) {
            label->setTextFormat(Qt::PlainText);
            layout->addWidget(label);
        }
        body_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        auto *copy = new QPushButton("复制详情", this);
        copy->setObjectName("copySqlDiagnostic");
        copy->setFocusPolicy(Qt::NoFocus);
        layout->addWidget(copy, 0, Qt::AlignRight);
        connect(copy, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(fullMessage_); });
        setStyleSheet("QLabel{background:transparent;border:0;color:#263b50;font-size:12px;}"
                      "QLabel#diagnosticCardTitle{font-size:13px;font-weight:600;}"
                      "QLabel#diagnosticCardFooter{color:#718095;font-size:11px;}");
        expiry_.setSingleShot(true);
        connect(&expiry_, &QTimer::timeout, this, &QWidget::hide);
    }
    void present(const QString &title, const QString &body, const QString &footer, bool error, const QRect &caret) {
        title_->setText((error ? QString::fromUtf8("●  ") : QString::fromUtf8("ℹ  ")) + title);
        title_->setStyleSheet(error ? "color:#c03948" : "color:#a56a24");
        fullMessage_ = body.left(32768);
        body_->setText(body.size() <= 1600 ? body : body.left(1600) + "…");
        footer_->setText(footer);
        auto *screen = QGuiApplication::screenAt(caret.center());
        const int width = qMax(160, qMin(440, screen ? screen->availableGeometry().width() - 32 : 440));
        setFixedWidth(width);
        adjustSize();
        if (placeEditorHint(this, caret, 10)) {
            show();
            expiry_.start(12000);
        }
    }
    void leaveEditor() {
        if (isVisible() && !underMouse())
            expiry_.start(450);
    }

protected:
    bool event(QEvent *event) override {
        if (event->type() == QEvent::Enter)
            expiry_.stop();
        if (event->type() == QEvent::Leave)
            expiry_.start(450);
        return QFrame::event(event);
    }
};
inline QIcon databaseIcon(quesail::DatabaseKind kind) {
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
        color = QColor("#388db3");
        label = "M";
        break;
    case K::MariaDB:
        color = QColor("#86634b");
        label = "m";
        break;
    case K::PostgreSQL:
        color = QColor("#426c97");
        label = "P";
        break;
    case K::Oracle:
        color = QColor("#cf5553");
        label = "O";
        break;
    case K::SQLServer:
        color = QColor("#9c5b63");
        label = "T";
        break;
    case K::SQLite:
        color = QColor("#459bb9");
        label = "S";
        break;
    case K::Dameng:
        color = QColor("#287e81");
        label = "DM";
        break;
    case K::TiDB:
        color = QColor("#986346");
        label = "Ti";
        break;
    case K::OceanBaseOracle:
    case K::OceanBase:
        color = QColor("#7469ad");
        label = "B";
        break;
    case K::AliyunOss:
        color = QColor("#e67e22");
        label = "OSS";
        break;
    case K::TencentCos:
        color = QColor("#1f80d8");
        label = "COS";
        break;
    case K::AmazonS3:
        color = QColor("#c86428");
        label = "S3";
        break;
    case K::QiniuKodo:
        color = QColor("#0096c7");
        label = "QN";
        break;
    case K::Telnet:
        color = QColor("#5d7085");
        label = "TEL";
        break;
    case K::SerialPort:
        color = QColor("#3c8d7a");
        label = "COM";
        break;
    case K::TcpSocket:
        color = QColor("#5468b5");
        label = "TCP";
        break;
    case K::Kubernetes:
        color = QColor("#326ce5");
        label = "K8s";
        break;
    case K::Ldap:
        color = QColor("#7a59a8");
        label = "DIR";
        break;
    default:
        color = QColor("#748491");
        label = "?";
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

// Connection pickers retain the native combo box icon slot and menu layout.
inline QIcon connectionListIcon(quesail::DatabaseKind kind) {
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

class EnlargedItemIconDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        QStyleOptionViewItem item(option);
        initStyleOption(&item, index);
        const auto *style = item.widget ? item.widget->style() : QApplication::style();
        const auto decoration = style->subElementRect(QStyle::SE_ItemViewItemDecoration, &item, item.widget);
        if (item.icon.isNull() || decoration.isEmpty()) {
            paintItemContents(painter, *style, item, index);
            return;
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

protected:
    virtual void paintItemContents(QPainter *painter, const QStyle &style, const QStyleOptionViewItem &option,
                                   const QModelIndex &) const {
        style.drawControl(QStyle::CE_ItemViewItem, &option, painter, option.widget);
    }

    virtual QRect artworkRect(const QRect &decoration) const { return decoration.adjusted(-2, -2, 2, 2); }

    virtual QIcon artworkForPainting(const QStyleOptionViewItem &item, const QModelIndex &) const { return item.icon; }
};
#ifdef Q_OS_MACOS
void syncNativeMouseButtons(QWidget *anchor = nullptr, bool flushEvents = true);
void installNativeMouseSyncFilter(QCoreApplication *app);
void injectNativeRightMouseDownForTest(QWidget *target, const QPoint &localPos);
#endif
inline QIcon objectIcon(const QString &kind, bool expandable = false) {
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
                                             {"trigger", Icon::Automation},
                                             {"triggers", Icon::Automation},
                                             {"columns", Icon::Columns},
                                             {"parameter", Icon::Settings},
                                             {"parameters", Icon::Settings},
                                             {"package", Icon::Functions},
                                             {"packages", Icon::Functions},
                                             {"packageSpec", Icon::Functions},
                                             {"packageBody", Icon::Procedures},
                                             {"sequence", Icon::Sequence},
                                             {"sequences", Icon::Sequence},
                                             {"querySnippets", Icon::Query},
                                             {"querySnippet", Icon::Document},
                                             {"snippetGroup", Icon::Folder},
                                             {"tableGroup", Icon::Folder},
                                             {"users", Icon::Users},
                                             {"events", Icon::Events},
                                             {"event", Icon::Events},
                                             {"mongoCollection", Icon::Tables},
                                             {"mongoCollections", Icon::Tables},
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
                                             {"ssh_monitor", Icon::Bi},
                                             {"ssh_systemd", Icon::Settings},
                                             {"ssh_nginx", Icon::Document},
                                             {"ssh_docker", Icon::Tables},
                                             {"ssh_frp", Icon::Link},
                                             {"storage_bucket", Icon::Folder},
                                             {"k8s_namespace", Icon::Folder},
                                             {"k8s_resource_kind", Icon::Tables},
                                             {"ldap_entry", Icon::Users}};
    const auto glyph = glyphs.constFind(kind);
    return quickActionIcon(glyph != glyphs.cend() ? *glyph : expandable ? Icon::Folder : Icon::Document, false);
}
inline void setActionIcon(QAction *action, QuickActionIcon icon) {
    action->setIcon(quickActionIcon(icon, false));
    action->setIconVisibleInMenu(true);
}
template <class... Args> QAction *addIconAction(QMenu &menu, QuickActionIcon icon, Args &&...args) {
    auto *action = menu.addAction(std::forward<Args>(args)...);
    setActionIcon(action, icon);
    return action;
}
inline QMenu *addIconMenu(QMenu &menu, QuickActionIcon icon, const QString &title) {
    auto *submenu = menu.addMenu(title);
    setActionIcon(submenu->menuAction(), icon);
    return submenu;
}
inline void setTextMenuIcons(QMenu &menu) {
    using Icon = QuickActionIcon;
    static const QHash<QString, Icon> icons{{"edit-undo", Icon::Undo},       {"edit-redo", Icon::Redo},
                                            {"edit-cut", Icon::Cut},         {"edit-copy", Icon::Copy},
                                            {"edit-paste", Icon::Paste},     {"edit-delete", Icon::Remove},
                                            {"select-all", Icon::SelectAll}, {"edit-select-all", Icon::SelectAll}};
    for (auto *action : menu.actions()) {
        const auto icon = icons.constFind(action->objectName());
        if (icon != icons.cend())
            setActionIcon(action, *icon);
    }
}
inline void setButtonIcon(QToolButton *button, QuickActionIcon icon, const QColor &foreground = {}) {
    button->setIcon(quickActionIcon(icon, false, foreground));
    button->setIconSize(QSize(15, 15));
    // Qt 会在带文字按钮的 sizeHint 里给文字加两个空格的宽度。
    // 图标和文字从起始边绘制时，这段留白落在文字末端，从左到右排列时在右侧。
    button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
}
class Button : public QToolButton {
public:
    Button(const QString &text, const QString &name = {}, QWidget *parent = nullptr) : QToolButton(parent) {
        setText(text);
        setObjectName(name);
        setCursor(Qt::PointingHandCursor);
        setToolButtonStyle(Qt::ToolButtonTextOnly);
    }
    Button(const QString &text, const QString &name, QuickActionIcon icon, QWidget *parent = nullptr)
        : Button(text, name, parent) {
        setButtonIcon(this, icon);
    }

    QSize sizeHint() const override {
        auto hint = QToolButton::sizeHint();
        QStyleOptionToolButton option;
        initStyleOption(&option);
        const auto reserved =
            QStyleOptionToolButton::HasMenu | QStyleOptionToolButton::MenuButtonPopup | QStyleOptionToolButton::Arrow;
        if (option.toolButtonStyle == Qt::ToolButtonTextBesideIcon && !option.icon.isNull() && !option.text.isEmpty() &&
            !(option.features & reserved)) {
            // 扣除 Qt 在文字末端多计的两个空格，保留样式表定义的内边距和最小宽度。
            const int extra = 2 * option.fontMetrics.horizontalAdvance(QLatin1Char(' '));
            hint.setWidth(qMax(minimumWidth(), hint.width() - extra));
        }
        return hint;
    }
};
class ToolbarMenu final : public QMenu {
public:
    explicit ToolbarMenu(QToolButton *anchor, Qt::AlignmentFlag alignment)
        : QMenu(anchor), anchor_(anchor), alignment_(alignment) {
        setObjectName("toolbarPopup");
        setSeparatorsCollapsible(true);
    }

protected:
    void showEvent(QShowEvent *event) override {
        QMenu::showEvent(event);
        if (!anchor_->isVisible())
            return; // Qt places nested menus opened from overflow.
        const auto anchor = QRect(anchor_->mapToGlobal(QPoint{}), anchor_->size());
        const auto *display = QGuiApplication::screenAt(anchor.center());
        if (!display)
            return;
        const auto screen = display->availableGeometry().adjusted(4, 4, -4, -4);
        constexpr int gap = 4;
        const int left = alignment_ == Qt::AlignRight ? anchor.right() + 1 - width() : anchor.left();
        const int below = anchor.bottom() + 1 + gap;
        const int above = anchor.top() - height() - gap;
        const int top = below + height() > screen.bottom() + 1 && above >= screen.top() ? above : below;
        move(qBound(screen.left(), left, qMax(screen.left(), screen.right() + 1 - width())),
             qBound(screen.top(), top, qMax(screen.top(), screen.bottom() + 1 - height())));
    }

private:
    QToolButton *anchor_;
    Qt::AlignmentFlag alignment_;
};
inline QMenu *attachToolbarMenu(QToolButton *button, Qt::AlignmentFlag alignment = Qt::AlignLeft) {
    button->setProperty("toolbarMenu", true);
    auto *menu = new ToolbarMenu(button, alignment);
    button->setMenu(menu);
    button->setPopupMode(QToolButton::InstantPopup);
    return menu;
}
inline void compactToolbarRow(QHBoxLayout *row, int top = 2, int bottom = 2, int sides = 4) {
    // 整行内容距离工具栏四周的外边距，顺序为左、上、右、下。
    row->setContentsMargins(sides, top, sides, bottom);
    // 相邻控件边框之间的间隙。按钮本身的内边距由 applyTheme 中的 padding 控制。
    row->setSpacing(1);
    if (auto *toolbar = row->parentWidget())
        toolbar->setProperty("compactToolbar", true);
}
// Compact command row with reachable overflow actions at narrow window sizes.
class OverflowStrip : public QWidget {
    QHBoxLayout *row_;
    Button *more_;
    QMenu *menu_;
    QList<QToolButton *> buttons_;
    QWidget *status_ = nullptr;
    bool pending_ = false;
    void schedule() {
        if (pending_)
            return;
        pending_ = true;
        QTimer::singleShot(0, this, [this] {
            pending_ = false;
            fit();
        });
    }
    void fit() {
        if (buttons_.isEmpty())
            return;
        const auto margins = row_->contentsMargins();
        const int gap = row_->spacing();
        const int available = width() - margins.left() - margins.right() + gap;
        int needed = status_ ? qMin(180, status_->sizeHint().width()) + gap : 0;
        for (int i = 0; i < row_->count(); ++i) {
            auto *widget = row_->itemAt(i)->widget();
            if (widget && widget != more_ && widget != status_ && !widget->isHidden() &&
                !buttons_.contains(qobject_cast<QToolButton *>(widget)))
                needed += qMax(widget->sizeHint().width(), widget->minimumWidth()) + gap;
        }
        QList<QToolButton *> eligible;
        for (auto *button : buttons_) {
            if (button->property("overflowExcluded").toBool()) {
                button->hide();
                continue;
            }
            eligible.append(button);
            needed += button->sizeHint().width() + gap;
        }
        int visible = eligible.size();
        if (visible && needed > available) {
            needed += more_->sizeHint().width() + gap;
            while (visible && needed > available)
                needed -= eligible[--visible]->sizeHint().width() + gap;
        }
        for (int i = 0; i < eligible.size(); ++i)
            eligible[i]->setVisible(i < visible);
        if (status_) {
            status_->setMaximumWidth(180);
            status_->setVisible(needed <= available);
        }
        more_->setVisible(visible < eligible.size());
    }

protected:
    void resizeEvent(QResizeEvent *e) override {
        QWidget::resizeEvent(e);
        schedule();
    }
    bool event(QEvent *e) override {
        if (e->type() == QEvent::LayoutRequest)
            schedule();
        return QWidget::event(e);
    }

public:
    explicit OverflowStrip(QWidget *parent = nullptr) : QWidget(parent) {
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        row_ = new QHBoxLayout(this);
        row_->setSizeConstraint(QLayout::SetNoConstraint);
        compactToolbarRow(row_);
        more_ = new Button("更多", "queryToolbarMore", this);
        menu_ = attachToolbarMenu(more_, Qt::AlignRight);
        more_->hide();
        connect(menu_, &QMenu::aboutToShow, this, [this] {
            menu_->clear();
            for (auto *button : buttons_)
                if (button->isHidden() && !button->property("overflowExcluded").toBool()) {
                    auto *action = button->menu() ? menu_->addMenu(button->menu()) : menu_->addAction(button->text());
                    action->setText(button->text());
                    action->setIcon(button->icon());
                    action->setIconVisibleInMenu(true);
                    action->setEnabled(button->isEnabled());
                    action->setToolTip(button->toolTip());
                    if (!button->menu()) {
                        action->setCheckable(button->isCheckable());
                        action->setChecked(button->isChecked());
                        if (button->isChecked())
                            setActionIcon(action, QuickActionIcon::Check);
                        QPointer<QToolButton> target(button);
                        connect(action, &QAction::triggered, this, [target] {
                            if (target)
                                target->click();
                        });
                    }
                }
        });
    }
    QHBoxLayout *row() const { return row_; }
    void complete(QList<QToolButton *> buttons, QWidget *status = nullptr) {
        buttons_ = std::move(buttons);
        status_ = status;
        if (status_)
            status_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        row_->addWidget(more_);
        schedule();
    }
    QSize minimumSizeHint() const override { return {100, QWidget::minimumSizeHint().height()}; }
};
class CategoryList : public QListWidget {
public:
    explicit CategoryList(QWidget *parent = nullptr) : QListWidget(parent) {
        setSelectionMode(QAbstractItemView::SingleSelection);
        setUniformItemSizes(true);
        setStyleSheet("QListWidget { border: 1px solid #d3dbe3; background: #f3f6f9; } QListWidget::item { padding: "
                      "12px 10px; } QListWidget::item:selected { background: #d9e9f7; color: #234d70; }");
    }
};
class TextInput : public QLineEdit {
public:
    using QLineEdit::QLineEdit;
};
class MultiLineInput : public QPlainTextEdit {
public:
    explicit MultiLineInput(QWidget *parent = nullptr) : QPlainTextEdit(parent) {
        setProperty("multiLineInput", true);
        setStyleSheet("QPlainTextEdit[multiLineInput=\"true\"] { background:#fff; border:1px solid #b7c6d5; "
                      "border-radius:4px; padding:5px 7px; } "
                      "QPlainTextEdit[multiLineInput=\"true\"]:focus { border-color:#2473aa; }");
    }
};
enum class ThemeMode { Light, Dark };

inline ThemeMode &themeModeStorage() {
    static ThemeMode mode = ThemeMode::Light;
    return mode;
}

inline ThemeMode currentThemeMode() { return themeModeStorage(); }
inline void setCurrentThemeMode(ThemeMode mode) { themeModeStorage() = mode; }

inline bool detectSystemDarkTheme() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    if (const auto *hints = QGuiApplication::styleHints()) {
        const auto scheme = hints->colorScheme();
        if (scheme == Qt::ColorScheme::Dark)
            return true;
        if (scheme == Qt::ColorScheme::Light)
            return false;
    }
#endif
    if (qApp)
        return qApp->palette().color(QPalette::Window).lightness() < 128;
    return false;
}

inline ThemeMode resolveThemeMode(const QString &setting,
                                  std::optional<bool> osDarkOverride = std::nullopt) {
    const QString lower = setting.trimmed().toLower();
    if (lower == QLatin1String("dark"))
        return ThemeMode::Dark;
    if (lower == QLatin1String("light"))
        return ThemeMode::Light;
    if (lower == QLatin1String("system") || lower == QLatin1String("auto")) {
        const bool isDark = osDarkOverride.has_value() ? *osDarkOverride : detectSystemDarkTheme();
        return isDark ? ThemeMode::Dark : ThemeMode::Light;
    }
    return ThemeMode::Light;
}

inline void drawChevron(QPainter &painter, const QRect &bounds, const QColor &color, Qt::ArrowType arrow,
                        qreal maxHalfMajor = 3.5, qreal maxHalfMinor = 1.8) {
    if (!bounds.isValid() || bounds.width() < 4 || bounds.height() < 4)
        return;
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    const QRectF r(bounds);
    const QPointF c = r.center();
    QPolygonF points;
    if (arrow == Qt::RightArrow || arrow == Qt::LeftArrow) {
        const qreal hw = qMin(maxHalfMinor, r.width() * 0.25);
        const qreal hh = qMin(maxHalfMajor, r.height() * 0.36);
        const qreal dir = (arrow == Qt::RightArrow) ? 1.0 : -1.0;
        points << QPointF(c.x() - dir * hw, c.y() - hh)
               << QPointF(c.x() + dir * hw, c.y())
               << QPointF(c.x() - dir * hw, c.y() + hh);
    } else {
        const qreal hw = qMin(maxHalfMajor, r.width() * 0.35);
        const qreal hh = qMin(maxHalfMinor, r.height() * 0.28);
        const qreal dir = (arrow == Qt::DownArrow) ? 1.0 : -1.0;
        points << QPointF(c.x() - hw, c.y() - dir * hh)
               << QPointF(c.x(), c.y() + dir * hh)
               << QPointF(c.x() + hw, c.y() - dir * hh);
    }
    painter.drawPolyline(points);
    painter.restore();
}

inline QColor indicatorStrokeColor(const QStyleOption *option, const QWidget *widget, bool isMenu) {
    if (!option || !(option->state & QStyle::State_Enabled)) {
        if (option) {
            const QColor disabled = option->palette.color(QPalette::Disabled, QPalette::Text);
            if (disabled.isValid())
                return disabled;
        }
        return QColor(QStringLiteral("#99a6b4"));
    }
    if (isMenu && (option->state & QStyle::State_Selected)) {
        if (widget && widget->objectName() == QLatin1String("toolbarPopup") &&
            currentThemeMode() == ThemeMode::Light) {
            return QColor(QStringLiteral("#194c79"));
        }
        return QColor(QStringLiteral("#ffffff"));
    }
    return QColor(currentThemeMode() == ThemeMode::Dark ? QStringLiteral("#94a3b8")
                                                        : QStringLiteral("#52677d"));
}

inline bool drawIndicatorPrimitive(QStyle::PrimitiveElement element, const QStyleOption *option,
                                   QPainter *painter, const QWidget *widget) {
    if (!option || !painter)
        return false;
    const bool isMenu = qobject_cast<const QMenu *>(widget) != nullptr;
    switch (element) {
    case QStyle::PE_IndicatorArrowRight:
        drawChevron(*painter, option->rect, indicatorStrokeColor(option, widget, isMenu), Qt::RightArrow, 4.0, 2.3);
        return true;
    case QStyle::PE_IndicatorArrowLeft:
        drawChevron(*painter, option->rect, indicatorStrokeColor(option, widget, isMenu), Qt::LeftArrow, 4.0, 2.3);
        return true;
    case QStyle::PE_IndicatorArrowDown:
        drawChevron(*painter, option->rect, indicatorStrokeColor(option, widget, isMenu), Qt::DownArrow, 3.5, 1.8);
        return true;
    case QStyle::PE_IndicatorArrowUp:
        drawChevron(*painter, option->rect, indicatorStrokeColor(option, widget, isMenu), Qt::UpArrow, 3.5, 1.8);
        return true;
    case QStyle::PE_IndicatorSpinUp:
        drawChevron(*painter, option->rect, indicatorStrokeColor(option, widget, false), Qt::UpArrow, 2.6, 1.4);
        return true;
    case QStyle::PE_IndicatorSpinDown:
        drawChevron(*painter, option->rect, indicatorStrokeColor(option, widget, false), Qt::DownArrow, 2.6, 1.4);
        return true;
    case QStyle::PE_IndicatorMenuCheckMark: {
        const QRectF r(option->rect);
        if (!r.isValid() || r.width() < 6 || r.height() < 6)
            return false;
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(indicatorStrokeColor(option, widget, isMenu), 1.6, Qt::SolidLine,
                             Qt::RoundCap, Qt::RoundJoin));
        const QPointF c = r.center();
        const qreal s = qMin(1.0, qMin(r.width(), r.height()) / 12.0);
        QPolygonF check;
        check << QPointF(c.x() - 3.6 * s, c.y() + 0.2 * s)
              << QPointF(c.x() - 0.9 * s, c.y() + 2.8 * s)
              << QPointF(c.x() + 4.0 * s, c.y() - 2.6 * s);
        painter->drawPolyline(check);
        painter->restore();
        return true;
    }
    default:
        return false;
    }
}

class ChromeStyle : public QProxyStyle {
public:
    ChromeStyle() {
        if (const auto *base = baseStyle())
            setObjectName(base->objectName());
    }
    void drawPrimitive(PrimitiveElement element, const QStyleOption *option, QPainter *painter,
                       const QWidget *widget = nullptr) const override {
        if (drawIndicatorPrimitive(element, option, painter, widget))
            return;
        QProxyStyle::drawPrimitive(element, option, painter, widget);
    }
};

class Select : public QComboBox {
public:
    explicit Select(QWidget *parent = nullptr);
    void enableTextFilter();
    void showPopup() override;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void paintEvent(QPaintEvent *event) override {
        QStyleOptionComboBox option;
        initStyleOption(&option);
        if (property("elideCurrentText").toBool() && !isEditable()) {
            QPainter painter(this);
            style()->drawComplexControl(QStyle::CC_ComboBox, &option, &painter, this);
            const auto label =
                style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxEditField, this);
            const int iconWidth = option.currentIcon.isNull() ? 0 : option.iconSize.width() + 4;
            option.currentText =
                fontMetrics().elidedText(option.currentText, Qt::ElideRight, qMax(0, label.width() - iconWidth - 2));
            style()->drawControl(QStyle::CE_ComboBoxLabel, &option, &painter, this);
        } else {
            QComboBox::paintEvent(event);
        }
        const auto rect = style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxArrow, this);
        QStyleOption arrowOpt;
        arrowOpt.rect = rect;
        arrowOpt.state = isEnabled() ? QStyle::State_Enabled : QStyle::State_None;
        QPainter painter(this);
        drawChevron(painter, rect, isEnabled()
                        ? QColor(currentThemeMode() == ThemeMode::Dark ? QStringLiteral("#94a3b8")
                                                                       : QStringLiteral("#52677d"))
                        : QColor(currentThemeMode() == ThemeMode::Dark ? QStringLiteral("#64748b")
                                                                       : QStringLiteral("#a1adba")),
                    Qt::DownArrow, 3.5, 1.75);
    }
};
class ContextSelect : public Select {
public:
    enum class View { List, Tree };
    explicit ContextSelect(QWidget *parent = nullptr, View view = View::List);

    std::function<void()> opening;
    void setSearchPlaceholder(const QString &text);
    void setNamesCopyable(bool copyable);
    void addTreeItem(const QIcon &, const QString &label, const QString &path, const QString &id,
                     const QString &parentId, const QString &detail = {}, bool showIcon = true);
    void setGroupedPopupFooter(QWidget *footer);
    QSize sizeHint() const override;
    void refreshDisplay();
    void showPopup() override;
    void hidePopup() override;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void updatePopupModel();
    void refreshLabel();
    void layoutPopup(bool fitWidth = true);
    void selectRow(const QModelIndex &index);

    QFrame *popup_;
    QLineEdit *search_;
    QAbstractItemView *options_;
    QTreeView *tree_;
    QStandardItemModel *treeModel_;
    QLabel *empty_;
    QSortFilterProxyModel *filter_;
    QWidget *footer_ = nullptr;
};
class DecimalInput : public QDoubleSpinBox {
public:
    using QDoubleSpinBox::QDoubleSpinBox;
};
class NumberInput : public QSpinBox {
public:
    using QSpinBox::QSpinBox;
};
class CheckBox : public QCheckBox {
public:
    using QCheckBox::QCheckBox;
};
class RadioButton : public QRadioButton {
public:
    using QRadioButton::QRadioButton;
};
class PushButton : public QPushButton {
public:
    using QPushButton::QPushButton;
};
class Dialog : public QDialog {
public:
    explicit Dialog(QWidget *parent = nullptr) : QDialog(parent) { setMinimumWidth(490); }
};
class DatabaseErrorDialog final : public Dialog {
    QPlainTextEdit *details_;
    QLabel *titleLabel_, *copiedHint_;

    static QPixmap errorIcon() {
        QPixmap tile(76, 76);
        tile.setDevicePixelRatio(2);
        tile.fill(Qt::transparent);
        QPainter painter(&tile);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor("#fdecec"));
        painter.drawRoundedRect(QRectF(0, 0, 38, 38), 9, 9);
        painter.setPen(QPen(QColor("#b93832"), 1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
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

public:
    explicit DatabaseErrorDialog(QWidget *parent) : Dialog(parent) {
        setObjectName("databaseErrorDialog");
        setWindowModality(Qt::NonModal);
        setWindowFlag(Qt::WindowContextHelpButtonHint, false);
        resize(620, 320);
        setMinimumSize(490, 250);
        setStyleSheet(R"(
            QDialog#databaseErrorDialog { color:#20384f; background:#ffffff; }
            QWidget#databaseErrorHeader, QWidget#databaseErrorBody { background:#ffffff; }
            QLabel#databaseErrorTitle { font-size:16px; font-weight:600; color:#20384f; background:transparent; border:0; }
            QLabel#databaseErrorSubtitle { font-size:12px; color:#5b7085; background:transparent; border:0; }
            QLabel#databaseErrorCopied { font-size:12px; color:#245f96; background:transparent; border:0; }
            QPlainTextEdit#databaseErrorDetails {
                background:#f6f9fc; border:1px solid #d5e0ec; border-radius:7px;
                padding:10px 12px; color:#1f3347;
                selection-background-color:#9ec5fe; selection-color:#102136;
            }
            QWidget#databaseErrorFooter { background:#f2f6fa; border-top:1px solid #d9e4ef; }
            QDialog#databaseErrorDialog QPushButton {
                background:#ffffff; border:1px solid #c7d6e5; border-radius:6px;
                min-height:20px; min-width:64px; padding:5px 14px; color:#23435f;
            }
            QDialog#databaseErrorDialog QPushButton:hover { background:#e8f1f9; border-color:#abc4dc; }
            QDialog#databaseErrorDialog QPushButton:pressed { background:#dceaf7; }
            QDialog#databaseErrorDialog QPushButton:focus { border:2px solid #6e9dca; padding:4px 13px; }
            QDialog#databaseErrorDialog QPushButton[primary="true"] {
                background:#245f96; border-color:#245f96; color:#ffffff;
            }
            QDialog#databaseErrorDialog QPushButton[primary="true"]:hover {
                background:#1c4e7e; border-color:#1c4e7e;
            }
        )");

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
        auto *subtitle = new QLabel("操作未能完成，可查看下方详细信息或复制完整错误。", header);
        subtitle->setObjectName("databaseErrorSubtitle");
        subtitle->setTextFormat(Qt::PlainText);
        subtitle->setWordWrap(true);
        titleColumn->addWidget(titleLabel_);
        titleColumn->addWidget(subtitle);
        heading->addLayout(titleColumn, 1);
        layout->addWidget(header);

        auto *body = new QWidget(this);
        body->setObjectName("databaseErrorBody");
        auto *bodyLayout = new QVBoxLayout(body);
        bodyLayout->setContentsMargins(20, 0, 20, 16);
        details_ = new QPlainTextEdit(body);
        details_->setObjectName("databaseErrorDetails");
        details_->setAccessibleName("错误详情");
        details_->setReadOnly(true);
        details_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
        details_->setMinimumHeight(110);
        bodyLayout->addWidget(details_, 1);
        layout->addWidget(body, 1);

        auto *footer = new QWidget(this);
        footer->setObjectName("databaseErrorFooter");
        footer->setAttribute(Qt::WA_StyledBackground);
        auto *actions = new QHBoxLayout(footer);
        actions->setContentsMargins(16, 11, 16, 11);
        actions->setSpacing(10);
        auto *copy = new PushButton("复制完整错误", footer);
        copy->setObjectName("copyDatabaseError");
        copy->setAutoDefault(false);
        copiedHint_ = new QLabel("已复制", footer);
        copiedHint_->setObjectName("databaseErrorCopied");
        copiedHint_->setTextFormat(Qt::PlainText);
        copiedHint_->hide();
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok, footer);
        if (auto *ok = buttons->button(QDialogButtonBox::Ok)) {
            ok->setText("确定");
            ok->setProperty("primary", true);
            ok->setDefault(true);
        }
        actions->addWidget(copy);
        actions->addWidget(copiedHint_);
        actions->addStretch();
        actions->addWidget(buttons);
        layout->addWidget(footer);

        connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(this, &QDialog::finished, this, [this] {
            details_->clear();
            copiedHint_->hide();
        });
        connect(copy, &QPushButton::clicked, this, [this] {
            QApplication::clipboard()->setText(details_->toPlainText());
            copiedHint_->show();
        });
    }

    void setError(const QString &title, const QString &detail) {
        setWindowTitle(title);
        titleLabel_->setText(title);
        copiedHint_->hide();
        details_->setPlainText(detail);
        details_->moveCursor(QTextCursor::Start);
    }
};
class FormButtons : public QDialogButtonBox {
public:
    explicit FormButtons(QWidget *parent = nullptr) : QDialogButtonBox(Save | Cancel, parent) {
        button(Save)->setText("保存");
        button(Save)->setDefault(true);
        button(Save)->setProperty("primary", true);
        button(Cancel)->setText("取消");
    }
};
class ContextMenu : public QMenu {
public:
    explicit ContextMenu(QWidget *parent = nullptr) : QMenu(parent) {
        setMinimumWidth(200);
        setSeparatorsCollapsible(true);
        setToolTipsVisible(false);
    }
    void execAt(const QPoint &globalPosition, QWidget *anchor, bool fitScreen = false) {
        auto position = globalPosition;
        const auto *screen = QGuiApplication::screenAt(position);
        if (!screen && anchor)
            screen = anchor->screen();
        if (!screen)
            screen = QGuiApplication::primaryScreen();
        if (screen) {
            const auto available = screen->availableGeometry().adjusted(4, 4, -4, -4);
            if (fitScreen) {
                const auto preferred = sizeHint();
                const bool useColumns =
                    preferred.height() > available.height() || actions().size() * 22 > available.height();
                if (useColumns) {
                    auto *columnStyle = new ColumnStyle;
                    columnStyle->setParent(this);
                    setStyle(columnStyle);
                }
            }
            const auto menuSize = sizeHint();
            position.setX(qBound(available.left(), position.x(),
                                 qMax(available.left(), available.right() - menuSize.width() + 1)));
            position.setY(qBound(available.top(), position.y(),
                                 qMax(available.top(), available.bottom() - menuSize.height() + 1)));
        }
        exec(position);
    }

private:
    class ColumnStyle final : public QProxyStyle {
    public:
        ColumnStyle() : QProxyStyle(QStyleFactory::create("Fusion")) {}
        int styleHint(StyleHint hint, const QStyleOption *option, const QWidget *widget,
                      QStyleHintReturn *result) const override {
            return hint == SH_Menu_Scrollable ? 0 : QProxyStyle::styleHint(hint, option, widget, result);
        }
        void drawPrimitive(PrimitiveElement element, const QStyleOption *option, QPainter *painter,
                           const QWidget *widget = nullptr) const override {
            if (drawIndicatorPrimitive(element, option, painter, widget))
                return;
            QProxyStyle::drawPrimitive(element, option, painter, widget);
        }
    };
};
class ObjectTree : public QTreeWidget {
public:
    using QTreeWidget::indexFromItem;
    using QTreeWidget::itemFromIndex;
    using QTreeWidget::QTreeWidget;
    void afterDoubleClick(QTreeWidgetItem *item, std::function<void(QTreeWidgetItem *)> action) {
        if (!handlingDoubleClick_) {
            action(item);
            return;
        }
        const QPersistentModelIndex index = indexFromItem(item);
        afterRelease_ = [this, index, action = std::move(action)] {
            if (index.isValid())
                action(itemFromIndex(index));
        };
    }

protected:
    void mousePressEvent(QMouseEvent *event) override {
        afterRelease_ = {};
        QTreeWidget::mousePressEvent(event);
    }
    void mouseDoubleClickEvent(QMouseEvent *event) override {
        afterRelease_ = {};
        handlingDoubleClick_ = event->button() == Qt::LeftButton;
        QTreeWidget::mouseDoubleClickEvent(event);
        handlingDoubleClick_ = false;
    }
    void mouseReleaseEvent(QMouseEvent *event) override {
        const bool context = event->button() == Qt::RightButton
#ifdef Q_OS_MACOS
                             || (event->button() == Qt::LeftButton && event->modifiers().testFlag(Qt::MetaModifier))
#endif
            ;
        QTreeWidget::mouseReleaseEvent(event);
        // Tab changes and credential dialogs can move focus. Run them after
        // the double-click gesture has delivered its final release.
        if (event->button() == Qt::LeftButton && afterRelease_) {
            QTimer::singleShot(0, this, std::move(afterRelease_));
            afterRelease_ = {};
        }
        // Some native/assisted input paths deliver a secondary mouse click
        // without a QContextMenuEvent. Use the same viewport coordinates on
        // every platform; consume the later native event to avoid two menus.
        if (context && contextMenuPolicy() == Qt::CustomContextMenu && viewport()->rect().contains(event->pos())) {
            event->accept();
            const auto point = event->pos();
            QTimer::singleShot(0, this, [this, point] {
                if (isVisible() && contextMenuPolicy() == Qt::CustomContextMenu)
                    emit customContextMenuRequested(point);
            });
        }
    }
    bool viewportEvent(QEvent *event) override {
        if (event->type() == QEvent::ContextMenu && contextMenuPolicy() == Qt::CustomContextMenu) {
            // QAbstractScrollArea can emit the custom menu signal directly for
            // a viewport event. Mouse releases already queue that signal.
            contextMenuEvent(static_cast<QContextMenuEvent *>(event));
            return true;
        }
        return QTreeWidget::viewportEvent(event);
    }
    void contextMenuEvent(QContextMenuEvent *event) override {
        if (contextMenuPolicy() != Qt::CustomContextMenu) {
            QTreeWidget::contextMenuEvent(event);
            return;
        }
        if (event->reason() == QContextMenuEvent::Keyboard)
            showKeyboardMenu();
        event->accept();
    }
    void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_Menu ||
            (event->key() == Qt::Key_F10 && event->modifiers().testFlag(Qt::ShiftModifier))) {
            showKeyboardMenu();
            event->accept();
            return;
        }
        QTreeWidget::keyPressEvent(event);
    }

private:
    bool handlingDoubleClick_ = false;
    std::function<void()> afterRelease_;
    void showKeyboardMenu() {
        emit customContextMenuRequested(currentItem() ? visualItemRect(currentItem()).center() : QPoint(8, 8));
    }
};
template <typename View> class DeferredItemView : public View {
public:
    using View::View;

    void afterDoubleClick(const QModelIndex &item, std::function<void(const QModelIndex &)> action) {
        if (!handlingDoubleClick_) {
            action(item);
            return;
        }
        const QPersistentModelIndex index(item);
        afterRelease_ = [this, index, action = std::move(action)] {
            if (this->isVisible() && index.isValid())
                action(index);
        };
    }

protected:
    void mousePressEvent(QMouseEvent *event) override {
        afterRelease_ = {};
        View::mousePressEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override {
        afterRelease_ = {};
        handlingDoubleClick_ = event->button() == Qt::LeftButton;
        View::mouseDoubleClickEvent(event);
        handlingDoubleClick_ = false;
    }

    void mouseReleaseEvent(QMouseEvent *event) override {
        View::mouseReleaseEvent(event);
        if (event->button() == Qt::LeftButton && afterRelease_) {
            QTimer::singleShot(0, this, std::move(afterRelease_));
            afterRelease_ = {};
        }
    }

private:
    bool handlingDoubleClick_ = false;
    std::function<void()> afterRelease_;
};

using ObjectList = DeferredItemView<QListView>;

class ObjectGrid : public DeferredItemView<QTableView> {
public:
    using DeferredItemView<QTableView>::DeferredItemView;
    bool isEditingCell() const { return state() == QAbstractItemView::EditingState; }

protected:
    void mouseReleaseEvent(QMouseEvent *event) override {
        const bool context = event->button() == Qt::RightButton
#ifdef Q_OS_MACOS
                             || (event->button() == Qt::LeftButton && event->modifiers().testFlag(Qt::MetaModifier))
#endif
            ;
        DeferredItemView<QTableView>::mouseReleaseEvent(event);
        if (context && contextMenuPolicy() == Qt::CustomContextMenu && viewport()->rect().contains(event->pos())) {
            event->accept();
            const auto point = event->pos();
            QTimer::singleShot(0, this, [this, point] {
                if (isVisible() && contextMenuPolicy() == Qt::CustomContextMenu)
                    emit customContextMenuRequested(point);
            });
        }
    }
    bool viewportEvent(QEvent *event) override {
        if (event->type() == QEvent::ContextMenu && contextMenuPolicy() == Qt::CustomContextMenu) {
            contextMenuEvent(static_cast<QContextMenuEvent *>(event));
            return true;
        }
        return QTableView::viewportEvent(event);
    }
    void contextMenuEvent(QContextMenuEvent *event) override {
        if (contextMenuPolicy() != Qt::CustomContextMenu) {
            QTableView::contextMenuEvent(event);
            return;
        }
        if (event->reason() == QContextMenuEvent::Keyboard)
            showKeyboardMenu();
        event->accept();
    }
    void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_Menu ||
            (event->key() == Qt::Key_F10 && event->modifiers().testFlag(Qt::ShiftModifier))) {
            showKeyboardMenu();
            event->accept();
            return;
        }
        QTableView::keyPressEvent(event);
    }

private:
    void showKeyboardMenu() {
        emit customContextMenuRequested(currentIndex().isValid() ? visualRect(currentIndex()).center() : QPoint(8, 8));
    }
};
struct ThemePalette {
    QString bgCanvas, bgSurface, bgSubtle, bgHover, bgSelected;
    QString border, borderFocus;
    QString textPrimary, textSecondary, textMuted;
    QString accent, accentHover, danger, warning, success;
    QString badgeProdBg, badgeProdFg;
    QString badgeStagingBg, badgeStagingFg;
    QString badgeTestBg, badgeTestFg;
    QString badgeDevBg, badgeDevFg;
};

inline ThemePalette themePalette(ThemeMode mode) {
    if (mode == ThemeMode::Dark) {
        return {
            "#0f172a", "#162033", "#1e293b", "#273549", "#1d3b5f",
            "#334155", "#60a5fa",
            "#e2e8f0", "#cbd5e1", "#94a3b8",
            "#2563eb", "#1d4ed8", "#dc2626", "#d97706", "#16a34a",
            "#451a1d", "#fca5a5",
            "#432818", "#fdba74",
            "#422006", "#fde047",
            "#143326", "#86efac",
        };
    }
    return {
        "#f8fafc", "#ffffff", "#f1f5f9", "#e7edf5", "#dce8f5",
        "#ccd7e3", "#628cba",
        "#253548", "#52677d", "#7e8fa2",
        "#295f9b", "#214e80", "#aa3834", "#b45309", "#1f7a4c",
        "#fde8e8", "#9b1c1c",
        "#ffedd5", "#9a3412",
        "#fef3c7", "#92400e",
        "#dcfce7", "#166534",
    };
}

inline QString menuStyleSheet(ThemeMode mode) {
    if (mode == ThemeMode::Dark) {
        const auto p = themePalette(mode);
        return QStringLiteral(
                   "QMenu { background:%1; border:1px solid %2; border-radius:%3px; padding:5px; font-size:13px; color:%4; }\n"
                   "QMenu::item { padding:4px 26px 4px 10px; margin:1px 0px; border-radius:5px; color:%4; }\n"
                   "QMenu::item:selected { background:%5; color:#ffffff; }\n"
                   "QMenu::item:disabled { color:%6; }\n"
                   "QMenu::item:disabled:selected { background:transparent; color:%6; }\n"
                   "QMenu::right-arrow { width:10px; height:10px; subcontrol-origin:padding; subcontrol-position:right center; right:7px; }\n"
                   "QMenu::indicator { width:14px; height:14px; }\n"
                   "QMenu::separator { height:1px; background:%2; margin:5px 8px; }\n"
                   "QMenu#toolbarPopup { font-size:12px; }\n"
                   "QMenu#toolbarPopup::item { color:%4; border-radius:5px; padding:6px 24px 6px 8px; margin:1px 0px; }\n"
                   "QMenu#toolbarPopup::item:selected { background:%7; color:#eff6ff; }\n"
                   "QMenu#toolbarPopup::item:disabled { color:%6; }\n"
                   "QMenu#toolbarPopup::item:disabled:selected { background:transparent; color:%6; }")
            .arg(p.bgSurface, p.border)
            .arg(popupCornerRadius)
            .arg(p.textPrimary, p.accent, p.textMuted, p.bgSelected);
    }
    return QStringLiteral(
               "QMenu { %1 padding:5px; font-size:13px; color:#253548; }\n"
               "QMenu::item { padding:4px 26px 4px 10px; margin:1px 0px; border-radius:5px; color:#253548; }\n"
               "QMenu::item:selected { background:#2878d8; color:#ffffff; }\n"
               "QMenu::item:disabled { color:#99a6b4; }\n"
               "QMenu::item:disabled:selected { background:transparent; color:#99a6b4; }\n"
               "QMenu::right-arrow { width:10px; height:10px; subcontrol-origin:padding; subcontrol-position:right center; right:7px; }\n"
               "QMenu::indicator { width:14px; height:14px; }\n"
               "QMenu::separator { height:1px; background:#dce4ed; margin:5px 8px; }\n"
               "QMenu#toolbarPopup { font-size:12px; }\n"
               "QMenu#toolbarPopup::item { color:#253548; border-radius:5px; padding:6px 24px 6px 8px; margin:1px 0px; }\n"
               "QMenu#toolbarPopup::item:selected { background:#e6f1fb; color:#194c79; }\n"
               "QMenu#toolbarPopup::item:disabled { color:#8795a5; }\n"
               "QMenu#toolbarPopup::item:disabled:selected { background:transparent; color:#8795a5; }")
        .arg(popupSurfaceStyle());
}

inline QLabel *makeBadgeLabel(const QString &text, const QString &kind, QWidget *parent = nullptr) {
    const auto p = themePalette(currentThemeMode());
    QString bg = p.bgSubtle, fg = p.textSecondary, border = p.border;
    if (kind == QLatin1String("prod") || kind == QLatin1String("danger")) {
        bg = p.badgeProdBg;
        fg = p.badgeProdFg;
        border = fg;
    } else if (kind == QLatin1String("staging")) {
        bg = p.badgeStagingBg;
        fg = p.badgeStagingFg;
        border = fg;
    } else if (kind == QLatin1String("test") || kind == QLatin1String("warning")) {
        bg = p.badgeTestBg;
        fg = p.badgeTestFg;
        border = fg;
    } else if (kind == QLatin1String("dev") || kind == QLatin1String("success")) {
        bg = p.badgeDevBg;
        fg = p.badgeDevFg;
        border = fg;
    }
    auto *label = new QLabel(text, parent);
    label->setProperty("badgeKind", kind);
    label->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                                        "border-radius:9px; padding:1px 8px; font-size:11px; font-weight:600; }")
                             .arg(bg, fg, border));
    return label;
}

inline void styleCardPanel(QFrame *frame, ThemeMode mode = currentThemeMode()) {
    if (!frame)
        return;
    const auto p = themePalette(mode);
    frame->setFrameShape(QFrame::StyledPanel);
    frame->setProperty("cardPanel", true);
    frame->setStyleSheet(QStringLiteral("QFrame[cardPanel=\"true\"] { background:%1; border:1px solid %2; "
                                        "border-radius:8px; }")
                             .arg(p.bgSurface, p.border));
}

inline void applyTheme(QWidget *widget, ThemeMode mode) {
    const auto menuCss = menuStyleSheet(mode);
    if (auto *app = qobject_cast<QApplication *>(QCoreApplication::instance()))
        app->setStyleSheet(menuCss);
    if (mode == ThemeMode::Dark) {
        const auto p = themePalette(mode);
        widget->setStyleSheet(QStringLiteral(R"(
            QMainWindow, QDialog { background:%2; color:%7; }
            QWidget { font-family:"PingFang SC","Segoe UI","Noto Sans CJK SC",sans-serif; font-size:12px; color:%7; }
            QToolButton, QPushButton { padding:4px 9px; border:1px solid transparent; border-radius:4px; background:transparent; color:%7; }
            QToolButton:hover, QPushButton:hover { background:%5; border-color:%6; }
            QToolButton:disabled, QPushButton:disabled { color:%9; }
            QToolButton#runQuery { background:%10; color:white; padding:4px 14px; }
            QToolButton#runQuery:hover { background:%11; }
            QToolButton#runQuery:disabled { background:#334155; color:#94a3b8; }
            QToolButton#stopQuery { color:#f87171; }
            QToolButton#stopQuery:disabled { color:%9; }
            QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox, QDateEdit, QTimeEdit, QDateTimeEdit { border:1px solid %6; border-radius:4px; background:%3; color:%7; padding:3px 7px; min-height:18px; }
            QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus, QDateEdit:focus, QTimeEdit:focus, QDateTimeEdit:focus { border-color:%12; }
            QSpinBox, QDoubleSpinBox, QDateEdit, QTimeEdit, QDateTimeEdit { padding-right:22px; }
            QSpinBox::up-button, QSpinBox::down-button, QDoubleSpinBox::up-button, QDoubleSpinBox::down-button, QDateEdit::up-button, QDateEdit::down-button, QTimeEdit::up-button, QTimeEdit::down-button, QDateTimeEdit::up-button, QDateTimeEdit::down-button { subcontrol-origin:border; width:20px; border:0; background:transparent; }
            QSpinBox::up-button, QDoubleSpinBox::up-button, QDateEdit::up-button, QTimeEdit::up-button, QDateTimeEdit::up-button { subcontrol-position:top right; }
            QSpinBox::down-button, QDoubleSpinBox::down-button, QDateEdit::down-button, QTimeEdit::down-button, QDateTimeEdit::down-button { subcontrol-position:bottom right; }
            QSpinBox::up-arrow, QDoubleSpinBox::up-arrow, QDateEdit::up-arrow, QTimeEdit::up-arrow, QDateTimeEdit::up-arrow { image:url(:/action-icons/chevron-up.png); width:9px; height:9px; }
            QSpinBox::down-arrow, QDoubleSpinBox::down-arrow, QDateEdit::down-arrow, QTimeEdit::down-arrow, QDateTimeEdit::down-arrow { image:url(:/action-icons/chevron-down.png); width:9px; height:9px; }
            QComboBox { padding-right:25px; }
            QComboBox::drop-down { border:0; width:22px; }
            QComboBox::down-arrow { image:none; width:0; height:0; }
            QComboBox QAbstractItemView { background:%3; color:%7; border:1px solid %6; selection-background-color:%13; selection-color:%7; }
            QCheckBox, QRadioButton { spacing:7px; color:%7; }
            QGroupBox { border:1px solid %6; border-radius:6px; margin-top:8px; padding-top:10px; color:%8; }
            QGroupBox::title { subcontrol-origin:margin; left:10px; padding:0 4px; }
            QTreeWidget, QListWidget, QListView { border:0; background:%4; color:%7; outline:0; }
            QTreeWidget::item, QListWidget::item, QListView::item { padding:2px 3px; }
            QTreeWidget::item:selected, QListWidget::item:selected, QListView::item:selected { background:%13; color:#eff6ff; }
            QTreeWidget::item:hover, QListWidget::item:hover, QListView::item:hover { background:%5; }
            QTabWidget::tab-bar { alignment:left; }
            QToolButton#closeWorkspaceTab { font-size:15px; min-width:14px; padding:0px 2px; margin:0px; }
            QWidget#globalToolbar { background:%3; border-bottom:1px solid %6; }
            QWidget[compactToolbar="true"] QToolButton, QWidget[compactToolbar="true"] QPushButton { padding:4px 4px; }
            QWidget#globalToolbar QToolButton { border-radius:6px; min-width:38px; padding:4px 4px; }
            QWidget#globalToolbar QToolButton[categorySelected="true"] { background:%13; border-color:%12; color:#eff6ff; }
            QWidget#globalToolbar QToolButton:hover { background:%5; border-color:%6; }
            QToolButton[toolbarMenu="true"] { border-radius:6px; padding-left:9px; padding-right:22px; }
            QWidget[compactToolbar="true"] QToolButton[toolbarMenu="true"] { padding-left:4px; padding-right:18px; }
            QWidget#globalToolbar QToolButton[toolbarMenu="true"] { padding-right:18px; }
            QToolButton[toolbarMenu="true"]:pressed, QToolButton[toolbarMenu="true"]:open { background:%13; border-color:%12; }
            QToolButton::menu-indicator { width:10px; height:10px; subcontrol-origin:padding; subcontrol-position:right center; right:5px; }
            QToolButton[toolbarMenu="true"]::menu-indicator { width:10px; height:10px; subcontrol-origin:padding; subcontrol-position:right center; right:6px; }
            QToolButton#openModels::menu-indicator { subcontrol-position:right bottom; right:8px; bottom:6px; }
            QToolButton#queryToolbarMore { background:%4; border:1px solid %6; }
            QToolButton#queryToolbarMore:hover, QToolButton#queryToolbarMore:open { background:%5; border-color:%12; }
            QWidget#queryToolbar QToolButton#runQuery { padding:4px 7px; }
            QWidget#queryViewToolbar QToolButton:checked { background:%13; border-color:%12; }
            QToolButton[primary="true"] { background:%10; color:white; }
            QToolButton[primary="true"]:disabled { background:#334155; color:#94a3b8; }
            QDialog QPushButton, QDialogButtonBox QPushButton { background:%3; border:1px solid %6; border-radius:6px; min-height:20px; padding:5px 14px; color:%7; }
            QDialog QPushButton:hover, QDialogButtonBox QPushButton:hover { background:%5; border-color:%12; }
            QDialog QPushButton:pressed, QDialogButtonBox QPushButton:pressed { background:%13; }
            QDialog QPushButton:focus, QDialogButtonBox QPushButton:focus { border-color:%12; }
            QDialog QPushButton:disabled, QDialogButtonBox QPushButton:disabled { background:%4; border-color:%6; color:%9; }
            QPushButton[primary="true"], QDialog QPushButton[primary="true"] { background:%10; border-color:%10; color:white; }
            QPushButton[primary="true"]:hover, QDialog QPushButton[primary="true"]:hover { background:%11; border-color:%11; }
            QPushButton[primary="true"]:disabled, QDialog QPushButton[primary="true"]:disabled { background:#334155; border-color:#334155; color:#94a3b8; }
            QDialog QPushButton[destructive="true"], QPushButton[destructive="true"] { background:#dc2626; border-color:#dc2626; color:#ffffff; }
            QDialog QPushButton[destructive="true"]:hover, QPushButton[destructive="true"]:hover { background:#b91c1c; border-color:#b91c1c; }
            QDialog QListWidget, QDialog QListView, QDialog QTreeWidget, QDialog QTableView { background:%3; border:1px solid %6; border-radius:6px; outline:0; }
            QDialog QTabWidget::pane { border:1px solid %6; border-radius:6px; background:%3; }
            QLineEdit:disabled, QComboBox:disabled, QSpinBox:disabled, QDoubleSpinBox:disabled, QDateEdit:disabled, QTimeEdit:disabled, QDateTimeEdit:disabled { background:%4; color:%9; }
            %1
            QTabWidget::pane { border:0; background:%3; }
            QTabBar::tab { background:%4; color:%8; padding:5px 12px; border-right:1px solid %6; min-width:65px; }
            QTabBar::tab:selected { background:%3; color:#93c5fd; border-top:2px solid %12; padding-top:3px; }
            QTabBar#workspaceTabBar[compactWorkspaceTabs="true"]::tab { padding:3px 6px; min-width:22px; }
            QTabBar#workspaceTabBar[compactWorkspaceTabs="true"]::tab:selected { padding-top:1px; }
            QToolButton#workspaceNewTab, QToolButton#workspaceTabPicker { padding:3px 5px; }
            QPlainTextEdit { background:%3; color:%7; border:0; selection-background-color:%13; selection-color:#ffffff; padding:10px 4px; }
            QDialog QPlainTextEdit { background:%2; border:1px solid %6; border-radius:6px; padding:8px 10px; }
            QPlainTextEdit[sqlTextViewport="true"], QDialog QPlainTextEdit[sqlTextViewport="true"] { background:%3; border:0; padding:0; margin:0; }
            QTableView { background:%3; alternate-background-color:%4; color:%7; border:0; gridline-color:%6; selection-background-color:%13; selection-color:#ffffff; }
            QTableView::item:selected:!active { background:%13; color:#ffffff; }
            QHeaderView::section { background:%4; color:%8; border:0; border-right:1px solid %6; border-bottom:1px solid %6; padding:4px 7px; }
            QHeaderView::section:checked { background:%13; color:#ffffff; font-weight:600; }
            QSplitter::handle { background:%6; height:4px; width:1px; }
            QStatusBar { background:%3; border-top:1px solid %6; color:%8; }
            QStatusBar::item { border:0; }
            QLabel#muted { color:%9; }
            QLabel#brand { font-size:18px; font-weight:600; letter-spacing:-0.2px; }
            QLabel#sectionTitle { font-weight:600; }
            QWidget#appHeader { background:%3; border-bottom:1px solid %6; }
            QWidget#queryViewToolbar, QWidget#objectsToolbar, QWidget#queryToolbar, QWidget#tableToolbar, QWidget#dataToolbar, QWidget#dataFilterToolbar, QWidget#resultHeader { background:%4; border-bottom:1px solid %6; }
            QWidget#snippetMetadata { background:%2; border-bottom:1px solid %6; }
            QWidget#snippetEditorToolbar { background:%4; border-bottom:1px solid %6; }
            QWidget#snippetDatabaseScope { background:%4; border:1px solid %6; border-radius:5px; }
            QLabel#snippetFieldLabel { font-weight:600; color:%8; }
            QLabel#snippetEditorHint { color:%9; border-bottom:1px solid %6; }
            QWidget#snippetEditorToolbar QToolButton:checked { background:%13; border-color:%12; color:#eff6ff; }
            QFrame#objectBrowserDetails { background:%4; border-left:1px solid %6; }
            QLabel#objectInspectorName { font-size:15px; font-weight:650; color:%7; }
            QLabel#objectInspectorScope, QLabel#objectDefinitionStatus, QLabel#objectPropertyKey { color:%8; }
            QLabel#objectPropertySection { font-weight:650; color:#93c5fd; padding-top:6px; }
            QScrollBar:vertical { width:10px; background:%2; }
            QScrollBar::handle:vertical { background:#475569; min-height:30px; border-radius:4px; margin:2px; }
            QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height:0; }
        )")
                                  .arg(menuCss, p.bgCanvas, p.bgSurface, p.bgSubtle, p.bgHover, p.border,
                                       p.textPrimary, p.textSecondary, p.textMuted, p.accent, p.accentHover,
                                       p.borderFocus, p.bgSelected));
        return;
    }
    widget->setStyleSheet(QStringLiteral(R"(
        QMainWindow, QDialog { background:#f8fafc; color:#253548; }
        QWidget { font-family:"PingFang SC","Segoe UI","Noto Sans CJK SC",sans-serif; font-size:12px; color:#253548; }
        /* 普通按钮的内边距。两个值依次是上下、左右，作用于边框与图标、文字之间。 */
        QToolButton, QPushButton { padding:4px 9px; border:1px solid transparent; border-radius:3px; background:transparent; }
        QToolButton:hover, QPushButton:hover { background:#e7edf5; border-color:#d1dbe7; }
        QToolButton:disabled, QPushButton:disabled { color:#a1adba; }
        QToolButton#runQuery { background:#295f9b; color:white; padding:4px 14px; }
        QToolButton#runQuery:hover { background:#214e80; }
        QToolButton#runQuery:disabled { background:#99b1cb; }
        QToolButton#stopQuery { color:#ad4d42; }
        QToolButton#stopQuery:disabled { color:#a1adba; }
        QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox, QDateEdit, QTimeEdit, QDateTimeEdit { border:1px solid #ccd7e3; border-radius:3px; background:white; padding:3px 7px; min-height:18px; }
        QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus, QDateEdit:focus, QTimeEdit:focus, QDateTimeEdit:focus { border-color:#628cba; }
        QSpinBox, QDoubleSpinBox, QDateEdit, QTimeEdit, QDateTimeEdit { padding-right:22px; }
        QSpinBox::up-button, QSpinBox::down-button, QDoubleSpinBox::up-button, QDoubleSpinBox::down-button, QDateEdit::up-button, QDateEdit::down-button, QTimeEdit::up-button, QTimeEdit::down-button, QDateTimeEdit::up-button, QDateTimeEdit::down-button { subcontrol-origin:border; width:20px; border:0; background:transparent; }
        QSpinBox::up-button, QDoubleSpinBox::up-button, QDateEdit::up-button, QTimeEdit::up-button, QDateTimeEdit::up-button { subcontrol-position:top right; }
        QSpinBox::down-button, QDoubleSpinBox::down-button, QDateEdit::down-button, QTimeEdit::down-button, QDateTimeEdit::down-button { subcontrol-position:bottom right; }
        QSpinBox::up-arrow, QDoubleSpinBox::up-arrow, QDateEdit::up-arrow, QTimeEdit::up-arrow, QDateTimeEdit::up-arrow { image:url(:/action-icons/chevron-up.png); width:9px; height:9px; }
        QSpinBox::down-arrow, QDoubleSpinBox::down-arrow, QDateEdit::down-arrow, QTimeEdit::down-arrow, QDateTimeEdit::down-arrow { image:url(:/action-icons/chevron-down.png); width:9px; height:9px; }
        QComboBox { padding-right:25px; }
        QComboBox::drop-down { border:0; width:22px; }
        QComboBox::down-arrow { image:none; width:0; height:0; }
        QCheckBox { spacing:7px; }
        QTreeWidget { border:0; background:#f1f5f9; outline:0; }
        QTreeWidget::item { padding:2px 3px; }
        QTreeWidget::item:selected { background:#dce8f5; color:#244f7e; }
        QTreeWidget::item:hover { background:#e6eef7; }
        QTabWidget::tab-bar { alignment:left; }
        QToolButton#closeWorkspaceTab { font-size:15px; min-width:14px; padding:0px 2px; margin:0px; }
        QWidget#globalToolbar { background:#f0f1f3; border-bottom:1px solid #cbd2d9; }
        /* compactToolbarRow 标记的工具栏按钮使用紧凑内边距，每边 4px。 */
        QWidget[compactToolbar="true"] QToolButton, QWidget[compactToolbar="true"] QPushButton { padding:4px 4px; }
        QWidget#globalToolbar QToolButton { border-radius:6px; min-width:38px; padding:4px 4px; }
        QWidget#globalToolbar QToolButton[categorySelected="true"] { background:#deedf9; border-color:#bdd8ed; color:#194c79; }
        QWidget#globalToolbar QToolButton:hover { background:#e7eff6; border-color:#cadceb; }
        /* 下拉工具按钮单独设置左右内边距，右侧留给菜单箭头。 */
        QToolButton[toolbarMenu="true"] { border-radius:6px; padding-left:9px; padding-right:22px; }
        QWidget[compactToolbar="true"] QToolButton[toolbarMenu="true"] { padding-left:4px; padding-right:18px; }
        QWidget#globalToolbar QToolButton[toolbarMenu="true"] { padding-right:18px; }
        QToolButton[toolbarMenu="true"]:pressed, QToolButton[toolbarMenu="true"]:open { background:#deedf9; border-color:#bdd8ed; }
        QToolButton::menu-indicator {
            width:10px; height:10px;
            subcontrol-origin:padding; subcontrol-position:right center; right:5px;
        }
        QToolButton[toolbarMenu="true"]::menu-indicator {
            width:10px; height:10px;
            subcontrol-origin:padding; subcontrol-position:right center; right:6px;
        }
        QToolButton#openModels::menu-indicator { subcontrol-position:right bottom; right:8px; bottom:6px; }
        QToolButton#queryToolbarMore { background:#f8fafc; border:1px solid #d6e2eb; }
        QToolButton#queryToolbarMore:hover, QToolButton#queryToolbarMore:open { background:#e7f0f8; border-color:#bcd5e9; }
        /* 查询 Pane 的运行按钮覆盖紧凑样式，左右内边距为 7px。 */
        QWidget#queryToolbar QToolButton#runQuery { padding:4px 7px; }
        QWidget#queryViewToolbar QToolButton:checked { background:#e6f0f9; border-color:#c8daea; }
        QToolButton[primary="true"] { background:#245f96; color:white; }
        QToolButton[primary="true"]:disabled { background:#aebdca; }
        QDialog QPushButton, QDialogButtonBox QPushButton {
            background:#ffffff; border:1px solid #c7d6e5; border-radius:6px;
            min-height:20px; padding:5px 14px; color:#23435f;
        }
        QDialog QPushButton:hover, QDialogButtonBox QPushButton:hover { background:#e8f1f9; border-color:#abc4dc; }
        QDialog QPushButton:pressed, QDialogButtonBox QPushButton:pressed { background:#dceaf7; }
        QDialog QPushButton:focus, QDialogButtonBox QPushButton:focus { border-color:#4c83b8; }
        QDialog QPushButton:disabled, QDialogButtonBox QPushButton:disabled {
            background:#edf2f7; border-color:#d8e2ec; color:#8fa0b2;
        }
        QPushButton[primary="true"], QDialog QPushButton[primary="true"] {
            background:#245f96; border-color:#245f96; color:white;
        }
        QPushButton[primary="true"]:hover, QDialog QPushButton[primary="true"]:hover {
            background:#1c4e7e; border-color:#1c4e7e;
        }
        QPushButton[primary="true"]:disabled, QDialog QPushButton[primary="true"]:disabled {
            background:#9eb7cf; border-color:#9eb7cf; color:#eef4fa;
        }
        QDialog QPushButton[destructive="true"], QPushButton[destructive="true"] {
            background:#aa3834; border-color:#aa3834; color:#ffffff;
        }
        QDialog QPushButton[destructive="true"]:hover, QPushButton[destructive="true"]:hover {
            background:#912c29; border-color:#912c29;
        }
        QDialog QPushButton[destructive="true"]:disabled, QPushButton[destructive="true"]:disabled {
            background:#e7edf3; border-color:#d4dfe8; color:#60758a;
        }
        QDialog QListWidget, QDialog QListView, QDialog QTreeWidget, QDialog QTableView {
            background:#ffffff; border:1px solid #d5e0ec; border-radius:6px; outline:0;
        }
        QDialog QListWidget::item, QDialog QListView::item, QDialog QTreeWidget::item {
            padding:4px 6px; border-radius:4px;
        }
        QDialog QListWidget::item:selected, QDialog QListView::item:selected, QDialog QTreeWidget::item:selected {
            background:#dce8f5; color:#1b436c;
        }
        QDialog QTabWidget::pane {
            border:1px solid #d5e0ec; border-radius:6px; background:#ffffff;
        }
        QLineEdit:disabled, QComboBox:disabled, QSpinBox:disabled, QDoubleSpinBox:disabled, QDateEdit:disabled, QTimeEdit:disabled, QDateTimeEdit:disabled { background:#edf2f7; color:#8795a5; }
        %1
        QTabWidget::pane { border:0; background:white; }
        QTabBar::tab { background:#edf2f7; padding:5px 12px; border-right:1px solid #dce4ec; min-width:65px; }
        QTabBar::tab:selected { background:white; color:#245c99; border-top:2px solid #3674b8; padding-top:3px; }
        QTabBar#workspaceTabBar[compactWorkspaceTabs="true"]::tab { padding:3px 6px; min-width:22px; }
        QTabBar#workspaceTabBar[compactWorkspaceTabs="true"]::tab:selected { padding-top:1px; }
        QToolButton#workspaceNewTab, QToolButton#workspaceTabPicker { padding:3px 5px; }
        QPlainTextEdit { background:white; border:0; selection-background-color:#9ec5fe; selection-color:#102136; padding:10px 4px; }
        QDialog QPlainTextEdit { background:#f8fafc; border:1px solid #d5e0ec; border-radius:6px; padding:8px 10px; }
        QPlainTextEdit[sqlTextViewport="true"], QDialog QPlainTextEdit[sqlTextViewport="true"] {
            background:white; border:0; padding:0; margin:0;
        }
        QTableView { background:white; alternate-background-color:#f8fafc; border:0; gridline-color:#e5ebf1; selection-background-color:#8cbcff; selection-color:#081c36; }
        QTableView::item:selected:!active { background:#b3d4ff; color:#0b1f38; }
        QHeaderView::section { background:#edf2f7; color:#52677d; border:0; border-right:1px solid #dce4ec; border-bottom:1px solid #d5dfe9; padding:4px 7px; }
        QHeaderView::section:checked { background:#9ec5fe; color:#081c36; font-weight:600; }
        QSplitter::handle { background:#dce4ed; height:4px; width:1px; }
        QStatusBar { background:#eaf0f6; border-top:1px solid #d5dfe9; }
        QStatusBar::item { border:0; }
        QLabel#muted { color:#7e8fa2; }
        QLabel#brand { font-size:18px; font-weight:600; letter-spacing:-0.2px; }
        QLabel#sectionTitle { font-weight:600; }
        QWidget#appHeader { background:#ffffff; border-bottom:1px solid #dce4ed; }
        QWidget#queryViewToolbar, QWidget#objectsToolbar, QWidget#queryToolbar, QWidget#tableToolbar, QWidget#dataToolbar, QWidget#dataFilterToolbar, QWidget#resultHeader { background:#f2f4f6; border-bottom:1px solid #dce4ed; }
        QWidget#snippetMetadata { background:#f8fafc; border-bottom:1px solid #dce4ed; }
        QWidget#snippetEditorToolbar { background:#f2f5f8; border-bottom:1px solid #dce4ed; }
        QWidget#snippetDatabaseScope { background:#edf3f8; border:1px solid #d6e2ec; border-radius:5px; }
        QLabel#snippetFieldLabel { font-weight:600; color:#385671; }
        QLabel#snippetEditorHint { color:#586e83; border-bottom:1px solid #e0e8ef; }
        QWidget#snippetEditorToolbar QToolButton:checked { background:#e0effb; border-color:#bdd6ed; color:#245c92; }
        QFrame#objectBrowserDetails { background:#f2f6fa; border-left:1px solid #d9e4ee; }
        QLabel#objectInspectorName { font-size:15px; font-weight:650; color:#244462; }
        QLabel#objectInspectorScope, QLabel#objectDefinitionStatus, QLabel#objectPropertyKey { color:#536d85; }
        QLabel#objectPropertySection { font-weight:650; color:#395d7c; padding-top:6px; }
        QScrollBar:vertical { width:10px; background:#f4f7fa; }
        QScrollBar::handle:vertical { background:#c3cfdb; min-height:30px; border-radius:4px; margin:2px; }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height:0; }
    )")
                              .arg(menuCss));
}

inline void applyTheme(QWidget *widget) {
    applyTheme(widget, currentThemeMode());
}
} // namespace quesail::ui
