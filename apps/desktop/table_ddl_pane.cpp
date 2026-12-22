#include "table_ddl_pane.hpp"

#include "components.hpp"
#include "editor.hpp"
#include "quesail/extended_objects.hpp"
#include "quesail/i18n.hpp"
#include "quesail/node_actions.hpp"

#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

QString formatNotice(const quesail::CatalogObjectDetails &details) {
    QStringList parts;
    for (const auto &prop : details.properties) {
        if (prop.first == QStringLiteral("SQL 来源") && !prop.second.trimmed().isEmpty()) {
            parts << quesail::trText(prop.second);
            break;
        }
    }
    if (!details.warning.trimmed().isEmpty())
        parts << details.warning.trimmed();
    return parts.join(QLatin1Char('\n'));
}

} // namespace

TableDdlPane::TableDdlPane(const quesail::ConnectionProfile &profile,
                           const quesail::CatalogNode &node,
                           QWidget *parent)
    : WorkspacePane(parent),
      profile_(profile),
      node_(node),
      placeholderKey_(QStringLiteral("读取定义")) {
    using Icon = quesail::ui::QuickActionIcon;
    kind = quesail::WorkspaceTabKind::Definition;
    profileId = profile_.id;
    database = node_.database;
    setObjectName(QStringLiteral("tableDdlPane"));

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *toolbar = new QHBoxLayout;
    quesail::ui::compactToolbarRow(toolbar);

    contextLabel_ = new QLabel(this);
    contextLabel_->setObjectName(QStringLiteral("tableDdlContext"));
    contextLabel_->setProperty("i18nSkip", true);
    contextLabel_->setTextFormat(Qt::PlainText);
    contextLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    updateContextText();
    toolbar->addWidget(contextLabel_, 1);

    reload_ = new quesail::ui::Button(QStringLiteral("刷新"), QStringLiteral("reloadTableDdl"), Icon::Refresh);
    toolbar->addWidget(reload_);
    connect(reload_, &QToolButton::clicked, this, &TableDdlPane::reloadRequested);

    openInQuery_ = new quesail::ui::Button(QStringLiteral("在新查询中打开"), QStringLiteral("openTableDdlInQuery"), Icon::NewQuery);
    toolbar->addWidget(openInQuery_);
    connect(openInQuery_, &QToolButton::clicked, this, [this] {
        const QString sql = currentSql();
        if (!sql.trimmed().isEmpty())
            emit openInQueryRequested(sql);
    });

    if (!profile_.readOnly && quesail::supportsExtendedObjectEdit(profile_.driver, node_.kind)) {
        editDefinition_ = new quesail::ui::Button(QStringLiteral("编辑定义"), QStringLiteral("editObjectDefinitionFromDdl"), Icon::Edit);
        toolbar->addWidget(editDefinition_);
        connect(editDefinition_, &QToolButton::clicked, this, [this] {
            emit editDefinitionRequested(currentSql());
        });
    }

    if (!quesail::isGenericJdbc(profile_.driver) &&
        quesail::nodeActions(node_, true, profile_.driver).contains(quesail::NodeAction::AlterTable)) {
        tableDesign_ = new quesail::ui::Button(QStringLiteral("表结构"), QStringLiteral("editTableStructureFromDdl"), Icon::EditTable);
        toolbar->addWidget(tableDesign_);
        connect(tableDesign_, &QToolButton::clicked, this, &TableDdlPane::tableDesignRequested);
    }

    properties_ = new quesail::ui::Button(QStringLiteral("属性"), QStringLiteral("showTablePropertiesFromDdl"), Icon::Info);
    toolbar->addWidget(properties_);
    connect(properties_, &QToolButton::clicked, this, &TableDdlPane::propertiesRequested);

    layout->addLayout(toolbar);

    view_ = new SqlReadOnlyView(this);
    view_->setObjectName(QStringLiteral("returnedDefinitionSql"));
    view_->setDatabaseKind(profile_.driver);
    view_->setPlaceholderText(quesail::trText(placeholderKey_));
    layout->addWidget(view_->withActions(true), 1);

    notice_ = new QLabel(this);
    notice_->setObjectName(QStringLiteral("tableDdlNotice"));
    notice_->setTextFormat(Qt::PlainText);
    notice_->setWordWrap(true);
    notice_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    notice_->setContentsMargins(10, 6, 10, 6);
    layout->addWidget(notice_);
    notice_->hide();

    updateButtons();
}

QString TableDdlPane::currentSql() const {
    if (!view_)
        return {};
    const QString displayed = view_->toPlainText();
    return displayed.trimmed().isEmpty() ? view_->sourceSql() : displayed;
}

QString TableDdlPane::tabTitle() const {
    const QString name = node_.name.isEmpty() ? node_.object : node_.name;
    return name + QStringLiteral(" · ") + quesail::trText(QStringLiteral("定义"));
}

void TableDdlPane::beginLoading(const QString &requestId) {
    requestId_ = requestId;
    loading_ = true;
    placeholderKey_ = QStringLiteral("正在读取对象定义…");
    view_->setPlaceholderText(quesail::trText(placeholderKey_));
    showNotice({});
    updateButtons();
}

void TableDdlPane::applyDetails(const quesail::CatalogObjectDetails &details) {
    requestId_.clear();
    loading_ = false;
    loaded_ = true;
    if (details.cancelled) {
        view_->setSourceSql({});
        placeholderKey_ = QStringLiteral("读取已取消");
        view_->setPlaceholderText(quesail::trText(placeholderKey_));
        showNotice(quesail::trText(QStringLiteral("读取已取消")));
    } else if (!details.error.isEmpty()) {
        view_->setSourceSql({});
        placeholderKey_ = QStringLiteral("服务器目录未提供此对象的独立 SQL 定义");
        view_->setPlaceholderText(quesail::trText(placeholderKey_));
        showNotice(details.error);
    } else {
        view_->setSourceSql(details.sql);
        placeholderKey_ = QStringLiteral("服务器目录未提供此对象的独立 SQL 定义");
        view_->setPlaceholderText(quesail::trText(placeholderKey_));
        showNotice(formatNotice(details));
    }
    updateButtons();
}

void TableDdlPane::applyError(const QString &message) {
    requestId_.clear();
    loading_ = false;
    placeholderKey_ = QStringLiteral("服务器目录未提供此对象的独立 SQL 定义");
    view_->setPlaceholderText(quesail::trText(placeholderKey_));
    showNotice(message);
    updateButtons();
}

void TableDdlPane::setBusy(bool busy) {
    serviceBusy_ = busy;
    updateButtons();
}

QJsonObject TableDdlPane::sessionState() const {
    QJsonObject state{
        {QStringLiteral("kind"), QStringLiteral("tableDdl")},
        {QStringLiteral("nodeKind"), node_.kind},
        {QStringLiteral("profileId"), profileId},
        {QStringLiteral("database"), node_.database},
        {QStringLiteral("schema"), node_.schema},
        {QStringLiteral("object"), node_.object},
        {QStringLiteral("key"), node_.key},
        {QStringLiteral("title"), tabTitle()},
    };
    const QString tbl = node_.tableProperties.value(QStringLiteral("table")).toString();
    if (!tbl.isEmpty())
        state.insert(QStringLiteral("table"), tbl);
    return state;
}

void TableDdlPane::changeEvent(QEvent *event) {
    WorkspacePane::changeEvent(event);
    if (event && event->type() == QEvent::LanguageChange) {
        view_->setPlaceholderText(quesail::trText(placeholderKey_));
        if (!noticeText_.isEmpty())
            notice_->setText(noticeText_);
    }
}

void TableDdlPane::updateButtons() {
    if (reload_)
        reload_->setEnabled(!serviceBusy_ && !loading_);
    if (openInQuery_)
        openInQuery_->setEnabled(!currentSql().trimmed().isEmpty());
    if (editDefinition_)
        editDefinition_->setEnabled(!serviceBusy_ && !loading_);
    if (tableDesign_)
        tableDesign_->setEnabled(!serviceBusy_);
    if (properties_)
        properties_->setEnabled(!serviceBusy_);
}

void TableDdlPane::updateContextText() {
    QStringList parts;
    if (!profile_.name.isEmpty())
        parts << profile_.name;
    if (!node_.database.isEmpty())
        parts << node_.database;
    if (!node_.schema.isEmpty() && node_.schema != node_.database)
        parts << node_.schema;
    const QString name = node_.object.isEmpty() ? node_.name : node_.object;
    if (!name.isEmpty())
        parts << name;
    contextLabel_->setText(parts.join(QStringLiteral(" / ")));
}

void TableDdlPane::showNotice(const QString &text) {
    noticeText_ = text;
    notice_->setText(noticeText_);
    notice_->setVisible(!noticeText_.isEmpty());
}
