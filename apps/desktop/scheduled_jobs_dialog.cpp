#include "scheduled_jobs_dialog.hpp"
#include "editor.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "result_grid.hpp"
#include "search_highlights.hpp"

#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QSortFilterProxyModel>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QUuid>
#include <QVBoxLayout>
#include <exception>
#include <limits>

using namespace quesail;
namespace ui = quesail::ui;
namespace {
using Action = ScheduledJobAction;
using Kind = DatabaseKind;

ui::TextInput *input(const char *objectName, const QString &placeholder = {}, QWidget *parent = nullptr) {
    auto *field = new ui::TextInput(parent);
    field->setObjectName(QString::fromLatin1(objectName));
    field->setPlaceholderText(placeholder);
    return field;
}

QString displayName(const ScheduledJob &job) {
    return job.name.isEmpty() ? "#" + job.key : job.name;
}

bool isOpenGaussJobKind(Kind kind) {
    return kind == Kind::OpenGauss || kind == Kind::MogDb || kind == Kind::GaussDb ||
           kind == Kind::Vastbase || kind == Kind::GBase8c;
}

class ScheduledJobFilterProxy final : public QSortFilterProxyModel {
public:
    explicit ScheduledJobFilterProxy(QObject *parent = nullptr) : QSortFilterProxyModel(parent) {}

    void setFilterText(const QString &text) {
        if (filterText_ == text) return;
        filterText_ = text;
        invalidateFilter();
    }

    void setStateFilter(int mode) {
        if (stateMode_ == mode) return;
        stateMode_ = mode;
        invalidateFilter();
    }

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override {
        const auto *model = sourceModel();
        if (!model) return false;
        const auto first = model->index(sourceRow, 0, sourceParent);
        if (stateMode_ != 0) {
            const bool enabled = first.data(Qt::UserRole + 1).toBool();
            if (stateMode_ == 1 && !enabled) return false;
            if (stateMode_ == 2 && enabled) return false;
        }
        if (filterText_.isEmpty()) return true;
        for (int col = 0; col < model->columnCount(sourceParent); ++col) {
            if (model->index(sourceRow, col, sourceParent).data(Qt::DisplayRole).toString()
                    .contains(filterText_, Qt::CaseInsensitive))
                return true;
        }
        return false;
    }

private:
    QString filterText_;
    int stateMode_ = 0;
};

QFrame *createContextHeader(const ConnectionProfile &profile, const QString &database,
                            const char *headerName, const char *iconName,
                            const char *connName, const char *badgeName,
                            QLabel *&iconOut, QLabel *&connOut, QLabel *&dbOut, QLabel *&badgeOut,
                            QHBoxLayout *&layoutOut, QWidget *parent) {
    auto *header = new QFrame(parent);
    header->setObjectName(QString::fromLatin1(headerName));
    auto *row = new QHBoxLayout(header);
    row->setContentsMargins(14, 9, 14, 9);
    row->setSpacing(8);

    iconOut = new QLabel(header);
    iconOut->setObjectName(QString::fromLatin1(iconName));
    iconOut->setPixmap(ui::databaseIcon(profile.driver).pixmap(18, 18));
    row->addWidget(iconOut);

    connOut = new QLabel(profile.name, header);
    connOut->setObjectName(QString::fromLatin1(connName));
    connOut->setProperty("i18nSkip", true);
    connOut->setTextFormat(Qt::PlainText);
    row->addWidget(connOut);

    dbOut = nullptr;
    if (!database.isEmpty()) {
        dbOut = new QLabel(database, header);
        dbOut->setObjectName(QStringLiteral("scheduledJobsDbBadge"));
        dbOut->setProperty("i18nSkip", true);
        dbOut->setTextFormat(Qt::PlainText);
        row->addWidget(dbOut);
    }

    const QString engine = scheduledJobsName(profile.driver);
    badgeOut = nullptr;
    if (!engine.isEmpty()) {
        badgeOut = new QLabel(quesail::trText(engine), header);
        badgeOut->setObjectName(QString::fromLatin1(badgeName));
        badgeOut->setTextFormat(Qt::PlainText);
        row->addWidget(badgeOut);
    }
    layoutOut = row;
    return header;
}

} // namespace

ScheduledJobsPane::ScheduledJobsPane(ConnectionProfile profile, QueryService &service,
                                     EventProfileProvider auth, QWidget *parent)
    : WorkspacePane(parent), profile_(std::move(profile)), service_(service), authenticate_(std::move(auth)) {
    profileId = profile_.id;
    database = profile_.database;
    setObjectName(QStringLiteral("scheduledJobsPane"));
    setAttribute(Qt::WA_StyledBackground, true);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // 1. Header bar with database icon, connection name, engine badge, count pill, and filters.
    QHBoxLayout *headerLayout = nullptr;
    header_ = createContextHeader(profile_, database, "scheduledJobsHeader", "scheduledJobsDbIcon",
                                  "scheduledJobsConnName", "scheduledJobsEngineBadge",
                                  dbIcon_, connNameLabel_, dbBadge_, engineBadge_, headerLayout, this);

    countBadge_ = new QLabel(quesail::trText(QStringLiteral("0 项")), header_);
    countBadge_->setObjectName(QStringLiteral("scheduledJobsCountBadge"));
    countBadge_->setTextFormat(Qt::PlainText);
    headerLayout->addWidget(countBadge_);
    headerLayout->addStretch(1);

    filter_ = new ui::TextInput(header_);
    filter_->setObjectName(QStringLiteral("scheduledJobsFilter"));
    filter_->setPlaceholderText(quesail::trText(QStringLiteral("筛选任务名称、所有者或计划")));
    filter_->setClearButtonEnabled(true);
    filter_->setMaximumWidth(240);
    filter_->setMinimumWidth(180);
    filter_->addAction(ui::quickActionIcon(ui::QuickActionIcon::Search, false), QLineEdit::LeadingPosition);
    headerLayout->addWidget(filter_);

    stateFilter_ = new ui::Select(header_);
    stateFilter_->setObjectName(QStringLiteral("scheduledJobsStateFilter"));
    stateFilter_->setAccessibleName(quesail::trText(QStringLiteral("按状态筛选任务")));
    stateFilter_->addItem(quesail::trText(QStringLiteral("全部状态")), 0);
    stateFilter_->addItem(quesail::trText(QStringLiteral("仅启用")), 1);
    stateFilter_->addItem(quesail::trText(QStringLiteral("仅停用")), 2);
    headerLayout->addWidget(stateFilter_);
    stateFilter_->setVisible(supportsScheduledJobToggle(profile_.driver));
    layout->addWidget(header_);

    // 2. Action toolbar.
    toolbar_ = new QFrame(this);
    toolbar_->setObjectName(QStringLiteral("scheduledJobsToolbar"));
    auto *tools = new QHBoxLayout(toolbar_);
    ui::compactToolbarRow(tools, 12, 6);
    create_ = new ui::Button("新建任务", "newScheduledJob", ui::QuickActionIcon::Add, toolbar_);
    edit_ = new ui::Button("查看 / 编辑", "editScheduledJob", ui::QuickActionIcon::Edit, toolbar_);
    toggle_ = new ui::Button("启用", "toggleScheduledJob", ui::QuickActionIcon::Run, toolbar_);
    remove_ = new ui::Button("删除", "removeScheduledJob", ui::QuickActionIcon::Remove, toolbar_);
    reload_ = new ui::Button("刷新", "refreshScheduledJobs", ui::QuickActionIcon::Refresh, toolbar_);
    for (auto *button : {create_, edit_, toggle_, remove_})
        tools->addWidget(button);
    tools->addStretch(1);
    tools->addWidget(reload_);
    toggle_->setVisible(supportsScheduledJobToggle(profile_.driver));
    layout->addWidget(toolbar_);

    // 3. Inline status / warning banner.
    banner_ = new QFrame(this);
    banner_->setObjectName(QStringLiteral("scheduledJobsBanner"));
    auto *bannerRow = new QHBoxLayout(banner_);
    bannerRow->setContentsMargins(14, 7, 14, 7);
    bannerRow->setSpacing(8);
    bannerIcon_ = new QLabel(banner_);
    bannerIcon_->setFixedSize(16, 16);
    bannerRow->addWidget(bannerIcon_, 0, Qt::AlignTop);
    feedback_ = new QLabel(banner_);
    feedback_->setObjectName(QStringLiteral("scheduledJobsFeedback"));
    feedback_->setTextFormat(Qt::PlainText);
    feedback_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    feedback_->setWordWrap(true);
    bannerRow->addWidget(feedback_, 1);
    banner_->hide();
    layout->addWidget(banner_);

    // 4. Content stack: table grid vs centered empty/uninitialized/error state card.
    stack_ = new QStackedWidget(this);
    stack_->setObjectName(QStringLiteral("scheduledJobsStack"));

    table_ = new ui::ObjectGrid(stack_);
    table_->setObjectName(QStringLiteral("scheduledJobsTable"));
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    table_->setSortingEnabled(true);
    model_ = new QStandardItemModel(table_);
    QStringList columns{quesail::trText(QStringLiteral("任务")),
                        quesail::trText(QStringLiteral("所有者")),
                        quesail::trText(QStringLiteral("状态"))};
    const bool openGaussJob = isOpenGaussJobKind(profile_.driver);
    if (usesOracleScheduler(profile_.driver) || profile_.driver == Kind::Kingbase || openGaussJob)
        columns << quesail::trText(QStringLiteral("运行状态"))
                << quesail::trText(QStringLiteral("下次执行"))
                << quesail::trText(QStringLiteral("计划"));
    else if (supportsPgCron(profile_.driver))
        columns << quesail::trText(QStringLiteral("执行数据库"))
                << quesail::trText(QStringLiteral("计划"));
    else if (profile_.driver == Kind::Db2)
        columns << quesail::trText(QStringLiteral("计划"));
    else if (profile_.driver == Kind::Dameng)
        columns << quesail::trText(QStringLiteral("描述"));
    model_->setHorizontalHeaderLabels(columns);

    auto *filterProxy = new ScheduledJobFilterProxy(table_);
    filterProxy->setSourceModel(model_);
    filterProxy->setSortCaseSensitivity(Qt::CaseInsensitive);
    proxy_ = filterProxy;
    table_->setModel(proxy_);
    table_->horizontalHeader()->setStretchLastSection(true);
    table_->horizontalHeader()->setMinimumSectionSize(72);
    table_->horizontalHeader()->resizeSection(0, 200);
    table_->horizontalHeader()->resizeSection(1, 130);
    table_->horizontalHeader()->resizeSection(2, 92);
    table_->verticalHeader()->hide();
    ui::bindViewSearchHighlight(table_, filter_);
    stack_->addWidget(table_);

    // Centered empty / uninitialized / error card page.
    statePage_ = new QWidget(stack_);
    statePage_->setObjectName(QStringLiteral("scheduledJobsStatePage"));
    auto *stateOuter = new QVBoxLayout(statePage_);
    stateOuter->setContentsMargins(24, 32, 24, 32);
    stateOuter->addStretch(1);

    auto *centerRow = new QHBoxLayout;
    centerRow->addStretch(1);
    stateCard_ = new QFrame(statePage_);
    stateCard_->setObjectName(QStringLiteral("scheduledJobsStateCard"));
    stateCard_->setMinimumWidth(360);
    stateCard_->setMaximumWidth(520);
    auto *cardLayout = new QVBoxLayout(stateCard_);
    cardLayout->setContentsMargins(24, 24, 24, 24);
    cardLayout->setSpacing(12);

    auto *titleRow = new QHBoxLayout;
    titleRow->setSpacing(10);
    stateIcon_ = new QLabel(stateCard_);
    stateIcon_->setObjectName(QStringLiteral("scheduledJobsStateIcon"));
    stateIcon_->setAlignment(Qt::AlignCenter);
    stateIcon_->setFixedSize(36, 36);
    titleRow->addWidget(stateIcon_);
    stateTitle_ = new QLabel(stateCard_);
    stateTitle_->setObjectName(QStringLiteral("scheduledJobsStateTitle"));
    stateTitle_->setTextFormat(Qt::PlainText);
    stateTitle_->setWordWrap(true);
    titleRow->addWidget(stateTitle_, 1);
    cardLayout->addLayout(titleRow);

    stateDetail_ = new QLabel(stateCard_);
    stateDetail_->setObjectName(QStringLiteral("scheduledJobsStateDetail"));
    stateDetail_->setTextFormat(Qt::PlainText);
    stateDetail_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    stateDetail_->setWordWrap(true);
    cardLayout->addWidget(stateDetail_);

    initSqlCard_ = new QFrame(stateCard_);
    initSqlCard_->setObjectName(QStringLiteral("scheduledJobsInitSqlCard"));
    auto *sqlRow = new QHBoxLayout(initSqlCard_);
    sqlRow->setContentsMargins(12, 9, 12, 9);
    sqlRow->setSpacing(8);
    initSqlLabel_ = new QLabel(initSqlCard_);
    initSqlLabel_->setObjectName(QStringLiteral("scheduledJobsInitSql"));
    initSqlLabel_->setProperty("i18nSkip", true);
    initSqlLabel_->setTextFormat(Qt::PlainText);
    initSqlLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    initSqlLabel_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    sqlRow->addWidget(initSqlLabel_, 1);
    cardLayout->addWidget(initSqlCard_);
    initSqlCard_->hide();

    auto *cardActions = new QHBoxLayout;
    cardActions->setSpacing(8);
    initBtn_ = new ui::Button("初始化作业环境", "initScheduledJobs", ui::QuickActionIcon::Repair, stateCard_);
    initBtn_->setProperty("primary", true);
    ui::setButtonIcon(initBtn_, ui::QuickActionIcon::Repair, Qt::white);
    copyInitSqlBtn_ = new ui::Button("复制初始化 SQL", "copyScheduledJobsInitSql", ui::QuickActionIcon::Copy, stateCard_);
    stateCreateBtn_ = new ui::Button("新建任务", "stateNewScheduledJob", ui::QuickActionIcon::Add, stateCard_);
    stateCreateBtn_->setProperty("primary", true);
    ui::setButtonIcon(stateCreateBtn_, ui::QuickActionIcon::Add, Qt::white);
    stateRetryBtn_ = new ui::Button("重试", "retryScheduledJobs", ui::QuickActionIcon::Refresh, stateCard_);
    cardActions->addWidget(initBtn_);
    cardActions->addWidget(copyInitSqlBtn_);
    cardActions->addWidget(stateCreateBtn_);
    cardActions->addWidget(stateRetryBtn_);
    cardActions->addStretch(1);
    initBtn_->hide();
    copyInitSqlBtn_->hide();
    stateCreateBtn_->hide();
    stateRetryBtn_->hide();
    cardLayout->addLayout(cardActions);

    centerRow->addWidget(stateCard_);
    centerRow->addStretch(1);
    stateOuter->addLayout(centerRow);
    stateOuter->addStretch(2);
    stack_->addWidget(statePage_);
    layout->addWidget(stack_, 1);

    connect(filter_, &QLineEdit::textChanged, this, [this](const QString &text) {
        static_cast<ScheduledJobFilterProxy *>(proxy_)->setFilterText(text);
        updateCountBadge();
        updateButtons();
    });
    connect(stateFilter_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        static_cast<ScheduledJobFilterProxy *>(proxy_)->setStateFilter(stateFilter_->currentData().toInt());
        updateCountBadge();
        updateButtons();
    });
    connect(reload_, &QToolButton::clicked, this, &ScheduledJobsPane::refresh);
    connect(stateRetryBtn_, &QToolButton::clicked, this, &ScheduledJobsPane::refresh);
    connect(create_, &QToolButton::clicked, this, [this] { if (editRequested) editRequested({}); });
    connect(stateCreateBtn_, &QToolButton::clicked, this, [this] { if (editRequested) editRequested({}); });
    connect(initBtn_, &QToolButton::clicked, this, &ScheduledJobsPane::requestInitialize);
    connect(copyInitSqlBtn_, &QToolButton::clicked, this, [this] {
        if (!initSql_.isEmpty() && QApplication::clipboard()) {
            QApplication::clipboard()->setText(initSql_);
            setBanner(quesail::trText(QStringLiteral("已复制初始化 SQL。")));
        }
    });
    const auto read = [this] {
        if (edit_->isEnabled())
            submit({Action::Read, currentJob(), {}});
    };
    connect(edit_, &QToolButton::clicked, this, read);
    connect(table_, &QTableView::doubleClicked, this, read);
    connect(table_->selectionModel(), &QItemSelectionModel::currentChanged, this, &ScheduledJobsPane::updateButtons);
    connect(toggle_, &QToolButton::clicked, this, [this] {
        requestControl(currentJob().enabled ? Action::Disable : Action::Enable);
    });
    connect(remove_, &QToolButton::clicked, this, [this] { requestControl(Action::Remove); });
    connect(&service_, &QueryService::scheduledJobsCompleted, this,
        [this](const QString &id, const ScheduledJobResult &result) {
            if (busy_ && id == requestId_) completed(result);
        });

    ui::bindThemeRefresh(this, [this] { refreshThemeStyles(); });
    updateCountBadge();
    updateStateView();
    updateButtons();
}

void ScheduledJobsPane::refreshThemeStyles() {
    const auto spec = activeThemeSpec();
    const auto &c = spec.colors;
    setStyleSheet(QStringLiteral(R"(
        QWidget#scheduledJobsPane { background:%1; }
        QFrame#scheduledJobsHeader { background:%2; border-bottom:1px solid %3; }
        QLabel#scheduledJobsConnName { color:%4; font-weight:600; font-size:13px; background:transparent; }
        QLabel#scheduledJobsDbBadge, QLabel#scheduledJobsEngineBadge, QLabel#scheduledJobsCountBadge {
            color:%5; background:%6; border:1px solid %7; border-radius:4px; padding:1px 7px; font-size:11px;
        }
        QFrame#scheduledJobsToolbar { background:%8; border-bottom:1px solid %3; }
        QFrame#scheduledJobsBanner { background:%9; border-bottom:1px solid %10; }
        QFrame#scheduledJobsBanner[level="warning"] { background:%11; border-bottom:1px solid %12; }
        QFrame#scheduledJobsBanner[level="error"] { background:%13; border-bottom:1px solid %14; }
        QLabel#scheduledJobsFeedback { color:%5; background:transparent; }
        QLabel#scheduledJobsFeedback[level="warning"] { color:%12; }
        QLabel#scheduledJobsFeedback[level="error"] { color:%14; }
        QWidget#scheduledJobsStatePage { background:%1; }
        QFrame#scheduledJobsStateCard { background:%8; border:1px solid %7; border-radius:3px; }
        QLabel#scheduledJobsStateIcon { background:%6; border:1px solid %7; border-radius:18px; } /* radius-allow: circular status icon */
        QLabel#scheduledJobsStateIcon[state="uninitialized"] { background:%11; border-color:%12; }
        QLabel#scheduledJobsStateIcon[state="error"] { background:%13; border-color:%14; }
        QLabel#scheduledJobsStateTitle { color:%4; font-size:15px; font-weight:600; background:transparent; }
        QLabel#scheduledJobsStateDetail { color:%5; font-size:12px; background:transparent; }
        QFrame#scheduledJobsInitSqlCard { background:%6; border:1px solid %7; border-radius:3px; }
        QLabel#scheduledJobsInitSql { color:%4; background:transparent; }
    )")
        .arg(c.bgCanvas, c.bgPanelHeader, c.borderSubtle, c.textPrimary,
             c.textSecondary, c.bgSubtle, c.border, c.bgSurface)
        .arg(c.accentSoft, c.accentBorder, c.badgeTestBg, c.badgeTestFg, c.badgeProdBg, c.badgeProdFg));
    dbIcon_->setPixmap(ui::databaseIcon(profile_.driver).pixmap(18, 18));
    applyStatusColors();
    const auto level = banner_->property("level").toString();
    const QColor bColor(level == QLatin1String("error") ? c.danger
                        : level == QLatin1String("warning") ? c.warning : c.accentText);
    const auto bIcon = level == QLatin1String("error") ? ui::QuickActionIcon::Close : ui::QuickActionIcon::Info;
    bannerIcon_->setPixmap(ui::quickActionIcon(bIcon, false, bColor).pixmap(15, 15));
    updateStateView();
    updateButtons();
}

void ScheduledJobsPane::applyStatusColors() {
    const auto &c = activeThemeSpec().colors;
    for (int row = 0; row < model_->rowCount(); ++row) {
        auto *statusItem = model_->item(row, statusColumn_);
        auto *firstItem = model_->item(row, 0);
        if (!statusItem || !firstItem) continue;
        const bool enabled = firstItem->data(Qt::UserRole + 1).toBool();
        if (profile_.driver != Kind::Db2)
            statusItem->setForeground(QColor(enabled ? c.success : c.textMuted));
    }
}

void ScheduledJobsPane::setBanner(const QString &text, bool isError, bool isWarning) {
    const QString level = isError ? QStringLiteral("error")
                        : isWarning ? QStringLiteral("warning") : QStringLiteral("info");
    banner_->setProperty("level", level);
    feedback_->setProperty("level", level);
    feedback_->setText(text);
    const bool show = !text.trimmed().isEmpty();
    banner_->setVisible(show);
    if (show) {
        const auto &c = activeThemeSpec().colors;
        const QColor color(isError ? c.danger : isWarning ? c.warning : c.accentText);
        const auto icon = isError ? ui::QuickActionIcon::Close : ui::QuickActionIcon::Info;
        bannerIcon_->setPixmap(ui::quickActionIcon(icon, false, color).pixmap(15, 15));
    }
    banner_->style()->unpolish(banner_);
    banner_->style()->polish(banner_);
    feedback_->style()->unpolish(feedback_);
    feedback_->style()->polish(feedback_);
}

void ScheduledJobsPane::updateCountBadge() {
    const int total = jobs_.size();
    const int visible = proxy_ ? proxy_->rowCount() : total;
    int enabledCount = 0;
    for (const auto &job : jobs_)
        if (job.enabled) ++enabledCount;
    if (total == 0) {
        countBadge_->setText(quesail::trText(QStringLiteral("0 项")));
    } else if (visible != total) {
        countBadge_->setText(quesail::trText(QStringLiteral("%1 / %2 项")).arg(visible).arg(total));
    } else if (supportsScheduledJobToggle(profile_.driver)) {
        countBadge_->setText(quesail::trText(QStringLiteral("%1 项 · %2 启用")).arg(total).arg(enabledCount));
    } else {
        countBadge_->setText(quesail::trText(QStringLiteral("%1 项")).arg(total));
    }
}

void ScheduledJobsPane::updateStateView() {
    const auto &c = activeThemeSpec().colors;
    if (!jobs_.isEmpty() || (busy_ && !loaded_)) {
        stack_->setCurrentWidget(table_);
        return;
    }
    const bool canInit = uninitialized_ && !initSql_.isEmpty() && supportsScheduledJobInit(profile_.driver);
    const bool hasError = !lastError_.isEmpty();
    if (uninitialized_) {
        stateIcon_->setProperty("state", QStringLiteral("uninitialized"));
        stateIcon_->setPixmap(ui::quickActionIcon(ui::QuickActionIcon::Repair, false, QColor(c.warning)).pixmap(18, 18));
        stateTitle_->setText(quesail::trText(QStringLiteral("达梦作业环境尚未初始化")));
        stateDetail_->setText(lastError_);
        initSqlLabel_->setText(initSql_);
        initSqlCard_->setVisible(!initSql_.isEmpty());
        initBtn_->setVisible(canInit);
        initBtn_->setEnabled(!busy_ && !profile_.readOnly);
        initBtn_->setToolTip(profile_.readOnly ? quesail::trText(QStringLiteral("只读连接无法初始化作业环境。")) : QString{});
        copyInitSqlBtn_->setVisible(!initSql_.isEmpty());
        stateCreateBtn_->hide();
        stateRetryBtn_->setText(quesail::trText(QStringLiteral("重新检查")));
        stateRetryBtn_->setVisible(true);
        stateRetryBtn_->setEnabled(!busy_);
    } else if (hasError) {
        stateIcon_->setProperty("state", QStringLiteral("error"));
        stateIcon_->setPixmap(ui::quickActionIcon(ui::QuickActionIcon::Info, false, QColor(c.danger)).pixmap(18, 18));
        stateTitle_->setText(quesail::trText(QStringLiteral("查询计划任务失败")));
        stateDetail_->setText(lastError_);
        initSqlCard_->hide();
        initBtn_->hide();
        copyInitSqlBtn_->hide();
        stateCreateBtn_->hide();
        stateRetryBtn_->setText(quesail::trText(QStringLiteral("重试")));
        stateRetryBtn_->setVisible(true);
        stateRetryBtn_->setEnabled(!busy_);
    } else {
        stateIcon_->setProperty("state", QStringLiteral("empty"));
        stateIcon_->setPixmap(ui::quickActionIcon(ui::QuickActionIcon::Events, false, QColor(c.textMuted)).pixmap(18, 18));
        stateTitle_->setText(quesail::trText(QStringLiteral("暂无计划任务")));
        stateDetail_->setText(loaded_
            ? quesail::trText(QStringLiteral("当前连接没有可见的计划任务。点击「新建任务」创建新的调度任务。"))
            : quesail::trText(QStringLiteral("点击「刷新」读取服务器上的计划任务列表。")));
        initSqlCard_->hide();
        initBtn_->hide();
        copyInitSqlBtn_->hide();
        stateCreateBtn_->setVisible(loaded_ && !profile_.readOnly);
        stateCreateBtn_->setEnabled(!busy_ && !profile_.readOnly);
        stateRetryBtn_->setText(quesail::trText(QStringLiteral("刷新")));
        stateRetryBtn_->setVisible(true);
        stateRetryBtn_->setEnabled(!busy_);
    }
    stateIcon_->style()->unpolish(stateIcon_);
    stateIcon_->style()->polish(stateIcon_);
    stack_->setCurrentWidget(statePage_);
}

void ScheduledJobsPane::refresh() { submit({}); }

ScheduledJob ScheduledJobsPane::currentJob() const {
    const auto idx = table_->currentIndex();
    if (!idx.isValid()) return {};
    const auto source = proxy_->mapToSource(idx);
    bool ok = false;
    const int jobIndex = model_->index(source.row(), 0).data(Qt::UserRole).toInt(&ok);
    return ok ? jobs_.value(jobIndex) : ScheduledJob{};
}

void ScheduledJobsPane::setJobs(QVector<ScheduledJob> jobs, bool truncated) {
    uninitialized_ = false;
    initSql_.clear();
    lastError_.clear();
    model_->removeRows(0, model_->rowCount());
    jobs_ = std::move(jobs);
    const bool openGaussJob = isOpenGaussJobKind(profile_.driver);
    for (int i = 0; i < jobs_.size(); ++i) {
        const auto &job = jobs_[i];
        const auto status = profile_.driver == Kind::Db2 ? job.state : job.enabled ? QString("启用") : QString("停用");
        QStringList fields{displayName(job), job.owner, status};
        if (usesOracleScheduler(profile_.driver) || profile_.driver == Kind::Kingbase || openGaussJob)
            fields << job.state << job.nextRun << job.schedule;
        else if (supportsPgCron(profile_.driver))
            fields << job.database << job.schedule;
        else if (profile_.driver == Kind::Db2)
            fields << job.schedule;
        else if (profile_.driver == Kind::Dameng)
            fields << job.comment;
        QList<QStandardItem *> row;
        for (int c = 0; c < fields.size(); ++c) {
            auto *item = new QStandardItem(fields[c]);
            if (c == 0) {
                item->setData(i, Qt::UserRole);
                item->setData(job.enabled, Qt::UserRole + 1);
            } else if (c == statusColumn_) {
                QFont f = item->font();
                f.setWeight(QFont::DemiBold);
                item->setFont(f);
            }
            row << item;
        }
        model_->appendRow(row);
    }
    applyStatusColors();
    if (proxy_->rowCount() > 0)
        table_->selectRow(0);
    ui::autoFitGridColumns(table_, 360, 88, 200);
    table_->horizontalHeader()->setStretchLastSection(true);
    updateCountBadge();
    setBanner(truncated ? quesail::trText(QStringLiteral("仅显示前 500 项任务。")) : QString{}, false, truncated);
    updateStateView();
    updateButtons();
}

void ScheduledJobsPane::applyLoadResult(const ScheduledJobResult &result) {
    if (result.cancelled) {
        setBanner(quesail::trText(QStringLiteral("任务操作已停止。")), false, true);
        updateStateView();
        updateButtons();
        return;
    }
    if (result.uninitialized) {
        jobs_.clear();
        model_->removeRows(0, model_->rowCount());
        loaded_ = false;
        uninitialized_ = true;
        initSql_ = result.initSql;
        lastError_ = result.error;
        updateCountBadge();
        setBanner(QString{});
        updateStateView();
        updateButtons();
        return;
    }
    if (!result.error.isEmpty()) {
        uninitialized_ = false;
        initSql_.clear();
        lastError_ = result.error;
        setBanner(jobs_.isEmpty() ? QString{} : result.error, !jobs_.isEmpty(), false);
        updateStateView();
        updateButtons();
        return;
    }
    loaded_ = true;
    setJobs(result.jobs, result.truncated);
}

void ScheduledJobsPane::submit(ScheduledJobRequest request) {
    if (busy_)
        return;
    const auto target = authenticate_ ? authenticate_() : std::optional<ConnectionProfile>(profile_);
    if (!target) return;
    requestId_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    pending_ = request.action;
    if (!service_.scheduledJobs(*target, request, requestId_)) {
        setBanner(quesail::trText(QStringLiteral("有数据库操作正在运行，请稍后重试。")), false, true);
        return;
    }
    busy_ = true;
    const QString text = pending_ == Action::Initialize
        ? quesail::trText(QStringLiteral("正在初始化作业环境…"))
        : (pending_ == Action::List || pending_ == Action::Read)
            ? quesail::trText(QStringLiteral("正在读取任务…"))
            : quesail::trText(QStringLiteral("正在保存任务…"));
    setBanner(text);
    updateStateView();
    updateButtons();
}

void ScheduledJobsPane::completed(const ScheduledJobResult &result) {
    busy_ = false;
    updateButtons();
    if (pending_ == Action::List) {
        applyLoadResult(result);
        return;
    }
    if (!result.error.isEmpty() || result.cancelled) {
        setBanner(result.cancelled ? quesail::trText(QStringLiteral("任务操作已停止。")) : result.error,
                  !result.cancelled, result.cancelled);
        return;
    }
    if (pending_ == Action::Read) {
        setBanner(QString{});
        if (editRequested && !result.jobs.isEmpty()) editRequested(result.jobs.front());
    } else if (pending_ == Action::Initialize) {
        uninitialized_ = false;
        initSql_.clear();
        lastError_.clear();
        refresh();
    } else {
        refresh();
    }
}

void ScheduledJobsPane::updateButtons() {
    const auto job = currentJob();
    const auto hasSelection = !job.key.isEmpty();
    const auto canWrite = !busy_ && !profile_.readOnly;
    reload_->setEnabled(!busy_);
    create_->setEnabled(canWrite && loaded_);
    edit_->setEnabled(!busy_ && hasSelection);
    toggle_->setText(job.enabled ? "停用" : "启用");
    ui::setButtonIcon(toggle_, job.enabled ? ui::QuickActionIcon::Pause : ui::QuickActionIcon::Run);
    toggle_->setEnabled(supportsScheduledJobToggle(profile_.driver) && canWrite && hasSelection);
    remove_->setEnabled(canWrite && hasSelection);
    if (initBtn_) initBtn_->setEnabled(canWrite && uninitialized_);
    if (stateCreateBtn_) stateCreateBtn_->setEnabled(canWrite && loaded_);
    if (stateRetryBtn_) stateRetryBtn_->setEnabled(!busy_);
}

void ScheduledJobsPane::requestControl(Action action) {
    const auto job = currentJob();
    if (job.key.isEmpty() || busy_ || profile_.readOnly)
        return;
    const QString label = action == Action::Remove ? QStringLiteral("删除") : action == Action::Enable ? QStringLiteral("启用") : QStringLiteral("停用");
    const QString title = action == Action::Remove ? quesail::trText(QStringLiteral("删除任务"))
                        : action == Action::Enable ? quesail::trText(QStringLiteral("启用任务"))
                                                   : quesail::trText(QStringLiteral("停用任务"));
    if (quesail::ui::MessageDialog::question(this, title,
            quesail::trText(QString("确定%1任务「%2」？")).arg(label, displayName(job)),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes) {
        submit({action, job, {}});
    }
}

void ScheduledJobsPane::requestInitialize() {
    if (busy_ || profile_.readOnly || !supportsScheduledJobInit(profile_.driver))
        return;
    const QString sql = initSql_.isEmpty() ? QStringLiteral("CALL SP_INIT_JOB_SYS(1);") : initSql_;
    const QString message = quesail::trText(
        QStringLiteral("将在当前连接上执行以下命令以初始化达梦作业环境（SYSJOB），需要 DBA 权限：\n\n%1\n\n是否继续？"))
        .arg(sql);
    if (ui::MessageDialog::question(this, quesail::trText(QStringLiteral("初始化作业环境")), message,
                                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes) {
        submit({Action::Initialize, {}, {}});
    }
}

QJsonObject ScheduledJobsPane::sessionState() const {
    return {{"kind", "scheduledJobs"}, {"profileId", profileId}, {"database", database},
            {"schema", property("eventSchema").toString()}};
}

namespace {
QJsonObject jobFields(const ScheduledJob &j) {
    return {{"key", j.key}, {"name", j.name}, {"owner", j.owner}, {"database", j.database},
            {"body", j.body}, {"schedule", j.schedule}, {"start", j.startAt}, {"end", j.endAt}, {"comment", j.comment},
            {"enabled", j.enabled}, {"preserve", j.preserve}, {"editable", j.editable}, {"once", j.once},
            {"days", j.intervalDays}, {"stepId", j.stepId}, {"scheduleId", j.scheduleId},
            {"program", j.program}, {"programSchema", j.programSchema}, {"revision", j.revision},
            {"stepName", j.stepName}, {"scheduleName", j.scheduleName}, {"maxInvocations", j.maxInvocations}};
}

ScheduledJob readJob(const QJsonObject &o) {
    ScheduledJob j;
    j.key = o["key"].toString();
    j.name = o["name"].toString();
    j.owner = o["owner"].toString();
    j.database = o["database"].toString();
    j.body = o["body"].toString();
    j.schedule = o["schedule"].toString();
    j.startAt = o["start"].toString();
    j.endAt = o["end"].toString();
    j.comment = o["comment"].toString();
    j.enabled = o["enabled"].toBool();
    j.preserve = o["preserve"].toBool(true);
    j.editable = o["editable"].toBool(true);
    j.once = o["once"].toBool();
    j.intervalDays = o["days"].toInt(1);
    j.stepId = o["stepId"].toInt();
    j.scheduleId = o["scheduleId"].toInt();
    j.program = o["program"].toString();
    j.programSchema = o["programSchema"].toString();
    j.revision = o["revision"].toString();
    j.stepName = o["stepName"].toString();
    j.scheduleName = o["scheduleName"].toString();
    j.maxInvocations = o["maxInvocations"].toInt(-1);
    return j;
}
} // namespace

ScheduledJobEditor::ScheduledJobEditor(ConnectionProfile profile, ScheduledJob original,
                                       QueryService &service, EventProfileProvider auth, QWidget *parent)
    : EventEditorPane(parent), profile_(std::move(profile)), service_(service), authenticate_(std::move(auth)),
      original_(std::move(original)) {
    profileId = profile_.id;
    database = profile_.database;
    setObjectName(QStringLiteral("scheduledJobPane"));
    setAttribute(Qt::WA_StyledBackground, true);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    QLabel *connLabel = nullptr, *dbLabel = nullptr, *badgeLabel = nullptr;
    QHBoxLayout *headerLayout = nullptr;
    header_ = createContextHeader(profile_, database, "scheduledJobHeader", "scheduledJobDbIcon",
                                  "scheduledJobConnName", "scheduledJobEngineBadge",
                                  dbIcon_, connLabel, dbLabel, badgeLabel, headerLayout, this);
    headerLayout->addStretch(1);
    layout->addWidget(header_);

    auto *content = new QWidget(this);
    auto *contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(14, 10, 14, 12);
    contentLayout->setSpacing(10);
    contentLayout->addWidget(createEditor(), 1);

    feedbackBar_ = new QFrame(content);
    feedbackBar_->setObjectName(QStringLiteral("scheduledJobFeedbackBar"));
    auto *fbRow = new QHBoxLayout(feedbackBar_);
    fbRow->setContentsMargins(10, 7, 10, 7);
    fbRow->setSpacing(8);
    feedbackIcon_ = new QLabel(feedbackBar_);
    feedbackIcon_->setFixedSize(16, 16);
    fbRow->addWidget(feedbackIcon_, 0, Qt::AlignTop);
    feedback_ = new QLabel(feedbackBar_);
    feedback_->setObjectName(QStringLiteral("scheduledJobFeedback"));
    feedback_->setTextFormat(Qt::PlainText);
    feedback_->setWordWrap(true);
    fbRow->addWidget(feedback_, 1);
    feedbackBar_->hide();
    contentLayout->addWidget(feedbackBar_);
    layout->addWidget(content, 1);

    auto initial = original_;
    if (initial.key.isEmpty()) {
        initial.database = database;
        if (supportsPgCron(profile_.driver))
            initial.schedule = "0 2 * * *";
    }
    loadFields(initial);
    initialFields_ = jobFields(editRequest().draft);
    ui::bindThemeRefresh(this, [this] { refreshThemeStyles(); });

    connect(&service_, &QueryService::scheduledJobsCompleted, this,
        [this](const QString &id, const ScheduledJobResult &result) {
            if (!saving_ || id != requestId_) return;
            saving_ = false;
            if (result.error.isEmpty() && !result.cancelled) {
                saved_ = true;
                if (saved) saved();
                return;
            }
            editor_->setEnabled(true);
            back_->setEnabled(true);
            updatePreview();
            setFeedback(result.cancelled ? quesail::trText(QStringLiteral("任务保存已停止。")) : result.error,
                        !result.cancelled);
        });
}

void ScheduledJobEditor::refreshThemeStyles() {
    const auto spec = activeThemeSpec();
    const auto &c = spec.colors;
    setStyleSheet(QStringLiteral(R"(
        QWidget#scheduledJobPane { background:%1; }
        QFrame#scheduledJobHeader { background:%2; border-bottom:1px solid %3; }
        QLabel#scheduledJobConnName { color:%4; font-weight:600; font-size:13px; background:transparent; }
        QLabel#scheduledJobsDbBadge, QLabel#scheduledJobEngineBadge {
            color:%5; background:%6; border:1px solid %7; border-radius:4px; padding:1px 7px; font-size:11px;
        }
        QFrame#scheduledJobFeedbackBar { background:%8; border:1px solid %9; border-radius:3px; }
        QFrame#scheduledJobFeedbackBar[level="error"] { background:%10; border-color:%11; }
        QLabel#scheduledJobFeedback { color:%5; background:transparent; }
        QLabel#scheduledJobFeedback[level="error"] { color:%11; }
    )")
        .arg(c.bgCanvas, c.bgPanelHeader, c.borderSubtle, c.textPrimary, c.textSecondary,
             c.bgSubtle, c.border, c.accentSoft, c.accentBorder, c.badgeProdBg, c.badgeProdFg));
    dbIcon_->setPixmap(ui::databaseIcon(profile_.driver).pixmap(18, 18));
    const bool isError = feedbackBar_->property("level").toString() == QLatin1String("error");
    feedbackIcon_->setPixmap(ui::quickActionIcon(
        isError ? ui::QuickActionIcon::Close : ui::QuickActionIcon::Info,
        false, QColor(isError ? c.danger : c.accentText)).pixmap(15, 15));
}

void ScheduledJobEditor::setFeedback(const QString &text, bool isError) {
    const QString level = isError ? QStringLiteral("error") : QStringLiteral("info");
    feedbackBar_->setProperty("level", level);
    feedback_->setProperty("level", level);
    feedback_->setText(text);
    const bool show = !text.trimmed().isEmpty();
    feedbackBar_->setVisible(show);
    if (show) {
        const auto &c = activeThemeSpec().colors;
        feedbackIcon_->setPixmap(ui::quickActionIcon(
            isError ? ui::QuickActionIcon::Close : ui::QuickActionIcon::Info,
            false, QColor(isError ? c.danger : c.accentText)).pixmap(15, 15));
    }
    feedbackBar_->style()->unpolish(feedbackBar_);
    feedbackBar_->style()->polish(feedbackBar_);
    feedback_->style()->unpolish(feedback_);
    feedback_->style()->polish(feedback_);
}

QWidget *ScheduledJobEditor::createEditor() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);
    editor_ = new QTabWidget(page);
    editor_->setObjectName("scheduledJobEditor");
    layout->addWidget(editor_, 1);
    const auto kind = profile_.driver;
    const auto oracle = usesOracleScheduler(kind);
    const auto db2 = kind == Kind::Db2;
    const auto kingbase = kind == Kind::Kingbase;
    const auto dameng = kind == Kind::Dameng;
    const auto openGaussJob = isOpenGaussJobKind(kind);

    auto *definition = new QWidget(editor_);
    auto *definitionLayout = new QVBoxLayout(definition);
    auto *identity = new QFormLayout;
    name_ = input("scheduledJobName", {}, definition);
    database_ = input("scheduledJobDatabase", {}, definition);
    program_ = input("scheduledJobProgram", {}, definition);
    programSchema_ = input("scheduledJobProgramSchema", {}, definition);
    identity->addRow("任务名称", name_);
    if (!supportsPgCron(kind) && kind != Kind::SQLServer) {
        database_->hide();
    } else {
        identity->addRow("执行数据库", database_);
    }
    if (db2) identity->addRow("存储过程 Schema", programSchema_);
    else programSchema_->hide();
    if (db2 || kingbase) identity->addRow(db2 ? "存储过程名称" : "已有调度程序", program_);
    else program_->hide();
    definitionLayout->addLayout(identity);

    body_ = new SqlEditor(definition);
    body_->setObjectName("scheduledJobBody");
    body_->setDiagnosticContext(kind, profile_.database, {}, false);
    body_->setSqlToolsEnabled(false, false);
    body_->setPlaceholderText(db2 ? "可选，例如 VALUES (1)" :
        oracle ? "例如 BEGIN refresh_summary; END;" : "输入到点时执行的 SQL");
    auto *bodyLabel = new QLabel(db2 ? "存储过程参数查询（可选，返回一行）" :
        oracle ? "PL/SQL 内容" : "SQL 内容", definition);
    bodyLabel->setBuddy(body_);
    definitionLayout->addWidget(bodyLabel);
    definitionLayout->addWidget(body_, 1);
    if (kingbase && original_.key.isEmpty()) {
        bodyLabel->hide();
        body_->hide();
        definitionLayout->addStretch();
    }
    editor_->addTab(definition, "定义");

    auto *timing = new QWidget(editor_);
    auto *form = new QFormLayout(timing);
    schedule_ = input("scheduledJobSchedule", kingbase ? QString{} : supportsPgCron(kind) || db2
        ? "0 2 * * *" : "FREQ=DAILY;BYHOUR=2;BYMINUTE=0;BYSECOND=0", timing);
    const QString timeFormat = oracle ? "YYYY-MM-DD HH:mm:ss +HH:mm" : "YYYY-MM-DD HH:mm:ss";
    start_ = input("scheduledJobStart", timeFormat, timing);
    end_ = input("scheduledJobEnd", dameng ? "YYYY-MM-DD" : timeFormat, timing);
    enabled_ = new ui::CheckBox("允许按计划运行", timing);
    enabled_->setObjectName("scheduledJobEnabled");
    preserve_ = new ui::CheckBox("执行完成后保留", timing);
    frequency_ = new ui::Select(timing);
    frequency_->setObjectName("scheduledJobFrequency");
    frequency_->addItem("按天执行", false);
    frequency_->addItem("单次执行", true);
    days_ = new ui::NumberInput(timing);
    days_->setObjectName("scheduledJobIntervalDays");
    days_->setRange(1, dameng ? 100 : 365);
    runs_ = new ui::NumberInput(timing);
    runs_->setObjectName("scheduledJobMaxInvocations");
    runs_->setRange(-1, std::numeric_limits<int>::max());
    runs_->setSpecialValueText("不限");
    const QVector<QWidget *> timingFields{schedule_, start_, end_, preserve_, frequency_, days_, runs_, enabled_};
    for (auto *field : timingFields) field->hide();
    if (supportsPgCron(kind)) {
        form->addRow("Cron 表达式", schedule_); schedule_->show();
    } else if (oracle) {
        form->addRow("重复规则（留空为单次）", schedule_); schedule_->show();
        form->addRow("开始时间", start_); start_->show();
        form->addRow("结束时间（可选）", end_); end_->show();
        form->addRow("完成策略", preserve_); preserve_->show();
    } else if (kingbase) {
        form->addRow("已有计划名称", schedule_); schedule_->show();
    } else if (db2) {
        form->addRow("Cron 表达式（留空为单次）", schedule_); schedule_->show();
        form->addRow("开始时间（服务器本地时间）", start_); start_->show();
        form->addRow("结束时间（可选）", end_); end_->show();
        form->addRow("Cron 最大执行次数（0 表示暂停）", runs_); runs_->show();
    } else if (openGaussJob) {
        form->addRow("重复间隔表达式", schedule_); schedule_->show();
        form->addRow("下次运行时间（可选）", start_); start_->show();
    } else {
        form->addRow("调度方式", frequency_); frequency_->show();
        form->addRow("间隔天数", days_); days_->show();
        form->addRow("开始时间（服务器本地时间）", start_); start_->show();
        if (dameng) { form->addRow("结束日期（仅按天执行时使用）", end_); end_->show(); }
    }
    if (!db2) { form->addRow("状态", enabled_); enabled_->show(); }
    editor_->addTab(timing, "计划");

    auto *comments = new QWidget(editor_);
    auto *commentForm = new QFormLayout(comments);
    comment_ = input("scheduledJobComment", "可选注释", comments);
    commentForm->addRow("注释", comment_);
    editor_->addTab(comments, "注释");
    editor_->setTabVisible(editor_->indexOf(comments), !supportsPgCron(kind));

    auto *sql = new QWidget(editor_);
    auto *sqlLayout = new QVBoxLayout(sql);
    auto *previewToolbar = new QHBoxLayout;
    previewToolbar->addStretch();
    copy_ = new ui::Button("复制 SQL", "copyScheduledJobSql", ui::QuickActionIcon::Copy, sql);
    previewToolbar->addWidget(copy_);
    sqlLayout->addLayout(previewToolbar);
    preview_ = new SqlReadOnlyView(sql);
    preview_->setObjectName("scheduledJobSqlPreview");
    preview_->setDatabaseKind(kind);
    preview_->setFormattingEnabled(false);
    preview_->setPlaceholderText("填写任务定义和计划后预览 SQL。");
    sqlLayout->addWidget(preview_, 1);
    editor_->addTab(sql, "SQL 预览");

    auto *actions = new QHBoxLayout;
    actions->addStretch();
    back_ = new ui::PushButton("取消", page);
    save_ = new ui::PushButton("保存", page);
    save_->setObjectName("saveScheduledJob");
    save_->setProperty("primary", true);
    actions->addWidget(back_);
    actions->addWidget(save_);
    layout->addLayout(actions);
    connect(back_, &QPushButton::clicked, this, [this] { if (closeRequested) closeRequested(); });
    connect(save_, &QPushButton::clicked, this, &ScheduledJobEditor::save);
    connect(copy_, &QToolButton::clicked, preview_, &SqlReadOnlyView::copySql);
    for (auto *field : {name_, database_, schedule_, start_, end_, comment_, program_, programSchema_})
        connect(field, &QLineEdit::textChanged, this, &ScheduledJobEditor::updatePreview);
    for (auto *field : {enabled_, preserve_})
        connect(field, &QCheckBox::toggled, this, &ScheduledJobEditor::updatePreview);
    connect(body_, &QPlainTextEdit::textChanged, this, &ScheduledJobEditor::updatePreview);
    connect(frequency_, qOverload<int>(&QComboBox::currentIndexChanged), this, &ScheduledJobEditor::updatePreview);
    connect(days_, qOverload<int>(&QSpinBox::valueChanged), this, &ScheduledJobEditor::updatePreview);
    connect(runs_, qOverload<int>(&QSpinBox::valueChanged), this, &ScheduledJobEditor::updatePreview);
    return page;
}

void ScheduledJobEditor::loadFields(const ScheduledJob &job) {
    const bool existing = !original_.key.isEmpty();
    const bool writable = !profile_.readOnly && original_.editable;
    const auto kind = profile_.driver;
    setFeedback(QString{});
    editor_->setCurrentIndex(0);
    name_->setText(job.name);
    name_->setReadOnly(!writable || (existing && profile_.driver != Kind::SQLServer));
    database_->setText(job.database);
    schedule_->setText(job.schedule);
    start_->setText(job.startAt);
    end_->setText(job.endAt);
    comment_->setText(job.comment);
    program_->setText(job.program);
    programSchema_->setText(job.programSchema);
    enabled_->setChecked(job.enabled);
    preserve_->setChecked(job.preserve);
    frequency_->setCurrentIndex(frequency_->findData(job.once));
    days_->setValue(job.intervalDays);
    runs_->setValue(job.maxInvocations);
    body_->setPlainText(job.body);
    body_->setReadOnly(!writable || (kind == Kind::Db2 && existing) || kind == Kind::Kingbase);
    for (auto *field : {database_, schedule_, start_, end_, comment_})
        field->setReadOnly(!writable);
    for (auto *field : {program_, programSchema_})
        field->setReadOnly(!writable || existing);
    if (kind == Kind::Dameng && existing) comment_->setReadOnly(true);
    const QVector<QWidget *> choices{enabled_, preserve_, frequency_, runs_};
    for (auto *field : choices)
        field->setEnabled(writable);
    const bool openGaussJob = isOpenGaussJobKind(kind);
    if ((usesOracleScheduler(kind) || kind == Kind::Dameng || openGaussJob) && existing) {
        enabled_->setEnabled(false);
        enabled_->setToolTip("在任务列表中启用或停用现有任务。");
    } else {
        enabled_->setToolTip({});
    }
    updatePreview();
    name_->setFocus();
}

ScheduledJobRequest ScheduledJobEditor::editRequest() const {
    auto draft = original_;
    draft.name = name_->text().trimmed();
    draft.database = database_->text().trimmed();
    draft.body = body_->textSnapshot();
    draft.schedule = schedule_->text().trimmed();
    draft.startAt = start_->text().trimmed();
    draft.endAt = end_->text().trimmed();
    draft.comment = comment_->text();
    draft.program = program_->text().trimmed();
    draft.programSchema = programSchema_->text().trimmed();
    draft.maxInvocations = runs_->value();
    draft.enabled = enabled_->isChecked();
    draft.preserve = preserve_->isChecked();
    draft.once = frequency_->currentData().toBool();
    draft.intervalDays = days_->value();
    return {Action::Save, original_, std::move(draft)};
}

void ScheduledJobEditor::updatePreview() {
    if (!feedback_ || saving_)
        return;
    QString preview, error;
    const bool writable = !profile_.readOnly && original_.editable;
    days_->setEnabled(writable && !frequency_->currentData().toBool());
    if (profile_.driver == Kind::Dameng)
        end_->setEnabled(writable && !frequency_->currentData().toBool());
    if (profile_.driver == Kind::Db2)
        runs_->setEnabled(writable && !schedule_->text().trimmed().isEmpty());
    if (writable) {
        try {
            preview = scheduledJobSql(profile_.driver, editRequest());
        } catch (const std::exception &exception) {
            error = QString::fromUtf8(exception.what());
        }
    } else {
        error = profile_.readOnly ? "当前连接为只读。" : profile_.driver == Kind::Kingbase
            ? "现有 KingbaseES 任务可在列表中启用、停用或删除。"
            : "这个任务使用了表单未覆盖的步骤或调度类型。";
    }
    preview_->setSourceSql(preview);
    copy_->setEnabled(!preview.isEmpty());
    save_->setEnabled(writable && !preview.isEmpty());
    setFeedback(error, !error.isEmpty());
}

void ScheduledJobEditor::save() {
    if (!save_->isEnabled() || saving_) return;
    const auto target = authenticate_ ? authenticate_() : std::optional<ConnectionProfile>(profile_);
    if (!target) return;
    requestId_ = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!service_.scheduledJobs(*target, editRequest(), requestId_)) {
        setFeedback(quesail::trText(QStringLiteral("有数据库操作正在运行，请稍后重试。")), false);
        return;
    }
    saving_ = true;
    editor_->setEnabled(false);
    back_->setEnabled(false);
    save_->setEnabled(false);
    setFeedback(quesail::trText(QStringLiteral("正在保存任务…")));
}

QJsonObject ScheduledJobEditor::sessionState() const {
    return {{"kind", "scheduledJobEditor"}, {"profileId", profileId}, {"database", database},
            {"schema", property("eventSchema").toString()}, {"original", jobFields(original_)},
            {"eventDraft", jobFields(editRequest().draft)}, {"selectedPage", editor_->currentIndex()}};
}

ScheduledJob ScheduledJobEditor::restoredJob(const QJsonObject &state) {
    return readJob(state["original"].toObject());
}

void ScheduledJobEditor::restoreDraft(const QJsonObject &state) {
    loadFields(readJob(state["eventDraft"].toObject()));
    editor_->setCurrentIndex(qBound(0, state["selectedPage"].toInt(), editor_->count() - 1));
}

bool ScheduledJobEditor::hasDraftChanges() const {
    return !saved_ && jobFields(editRequest().draft) != initialFields_;
}
