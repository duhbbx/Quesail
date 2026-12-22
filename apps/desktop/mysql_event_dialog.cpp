#include "mysql_event_dialog.hpp"
#include "connection_form.hpp"
#include "editor.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_service.hpp"
#include "sql_formatting.hpp"

#include <QClipboard>
#include <QDateTimeEdit>
#include <QFontMetrics>
#include <QFormLayout>
#include <QFrame>
#include <QPointer>
#include <QScrollArea>
#include <QShowEvent>
#include <QStyle>
#include <QTextCursor>
#include <QTimer>
#include <QUuid>
#include <exception>

using namespace quesail;
namespace ui = quesail::ui;
namespace formStyle = quesail::ui::connectionForm;

namespace {

ui::TextInput *textInput(const char *name, const QString &value = {}, const QString &placeholder = {}) {
    auto *field = new ui::TextInput;
    field->setObjectName(QString::fromLatin1(name));
    field->setText(value);
    field->setPlaceholderText(placeholder);
    return field;
}

ui::Select *selection(const char *name) {
    auto *field = new ui::Select;
    field->setObjectName(QString::fromLatin1(name));
    return field;
}

QWidget *eventTimeField(ui::TextInput *input, const QString &label) {
    auto *row = new QWidget;
    auto *layout = formStyle::inlineRow(row);
    layout->addWidget(input, 1);
    row->setFocusProxy(input);
    input->setAccessibleName(label);
    auto *choose = new ui::Button("选择", input->objectName() + "Picker");
    choose->setAccessibleName(quesail::trText(QStringLiteral("选择%1")).arg(label));
    layout->addWidget(choose);
    QObject::connect(choose, &QToolButton::clicked, input, [input, label] {
        ui::Dialog picker(input->window());
        picker.setWindowTitle(quesail::trText(QStringLiteral("选择%1")).arg(label));
        auto *layout = new QFormLayout(&picker);
        auto date = QDate::fromString(input->text().left(10), Qt::ISODate);
        auto time = QTime::fromString(input->text().mid(11), "HH:mm:ss");
        auto *dateEdit = new QDateEdit(date.isValid() ? date : QDate::currentDate());
        dateEdit->setCalendarPopup(true);
        dateEdit->setDisplayFormat("yyyy-MM-dd");
        auto *timeEdit = new QTimeEdit(time.isValid() ? time : QTime::currentTime());
        timeEdit->setDisplayFormat("HH:mm:ss");
        layout->addRow("日期", dateEdit);
        layout->addRow("时间", timeEdit);
        auto *buttons = new ui::FormButtons;
        buttons->button(QDialogButtonBox::Save)->setText("应用");
        layout->addRow(buttons);
        QObject::connect(buttons, &QDialogButtonBox::accepted, &picker, &QDialog::accept);
        QObject::connect(buttons, &QDialogButtonBox::rejected, &picker, &QDialog::reject);
        if (picker.exec() == QDialog::Accepted)
            input->setText(dateEdit->date().toString(Qt::ISODate) + QLatin1Char(' ') +
                           timeEdit->time().toString("HH:mm:ss"));
    });
    return row;
}

QWidget *optionsScrollPage(QVBoxLayout *&cardsColumn, QWidget *&bodyOut) {
    auto *scroll = new QScrollArea;
    scroll->setObjectName("eventOptionsScroll");
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    auto *canvas = new QWidget;
    canvas->setObjectName("eventOptionsPage");
    auto *outer = new QHBoxLayout(canvas);
    outer->setContentsMargins(18, 18, 18, 18);
    outer->setSpacing(0);

    auto *body = new QWidget(canvas);
    body->setMaximumWidth(680);
    body->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    cardsColumn = new QVBoxLayout(body);
    cardsColumn->setContentsMargins(0, 0, 0, 0);
    cardsColumn->setSpacing(12);
    cardsColumn->setAlignment(Qt::AlignTop);

    outer->addWidget(body, 1, Qt::AlignTop);
    outer->addStretch();
    scroll->setWidget(canvas);
    bodyOut = body;
    return scroll;
}

} // namespace

MysqlEventPane::MysqlEventPane(ConnectionProfile profile, MysqlEventDefinition original,
                               QueryService &service, EventProfileProvider auth, QWidget *parent)
    : EventEditorPane(parent), profile_(std::move(profile)), original_(std::move(original)), service_(service),
      authenticate_(std::move(auth)),
      requestId_(QUuid::createUuid().toString(QUuid::WithoutBraces)) {
    const auto &initial = original_.draft;
    profileId = profile_.id;
    database = original_.database;
    setObjectName("mysqlEventPane");

    ui::bindThemeRefresh(this, [this] {
        const auto spec = activeThemeSpec();
        const auto &c = spec.colors;
        setStyleSheet(
            QStringLiteral(R"(
                QWidget#eventDesignIdentity { background:%1; border-bottom:1px solid %2; }
                QFrame#eventDesignContext { background:%3; border:1px solid %4; border-radius:6px; }
                QLabel#eventDesignContextText { color:%5; background:transparent; border:0; }
                QTabWidget#mysqlEventTabs, QTabBar#eventDesignTabs, QWidget#eventOptionsPage,
                QScrollArea#eventOptionsScroll { background:%6; }
                QTabWidget#mysqlEventTabs::pane { border:0; border-top:1px solid %2; background:%7; }
                QTabBar#eventDesignTabs::tab { background:transparent; border:0; border-bottom:2px solid transparent;
                                               padding:7px 12px 5px; min-width:0; color:%5; }
                QTabBar#eventDesignTabs::tab:selected { background:%7; border-color:%8; color:%9; }
                QTabBar#eventDesignTabs::tab:!selected:hover { background:%10; }
            )")
                .arg(c.bgPanelHeader, c.borderSubtle, c.bgSubtle, c.border, c.textSecondary,
                     c.bgCanvas, c.bgSurface, c.accentBorder, c.accentText)
                .arg(c.bgHover) +
            QStringLiteral(R"(
                QFrame#connectionSection { background:%1; border:1px solid %2; border-radius:9px; }
                QLabel#connectionSectionTitle, QLabel#eventNameLabel, QLabel#eventBodyTitle {
                    font-weight:600; color:%3; background:transparent; border:0;
                }
                QWidget#eventBodyHeader { background:%4; border-bottom:1px solid %2; }
                QLabel#eventBodyHint, QLabel#eventFieldHint { color:%5; font-size:12px; background:transparent; border:0; }
                QLabel#eventTimeZoneValue { color:%6; background:transparent; border:0; }
                QWidget#eventOptionsPage QLineEdit {
                    background:%1; border:1px solid %7; color:%3;
                    border-radius:6px; padding:5px 9px; min-height:22px;
                }
                QWidget#eventOptionsPage QLineEdit:focus { border-color:%8; }
            )")
                .arg(c.bgSurface, c.borderSubtle, c.textPrimary, c.bgPanelHeader,
                     c.textMuted, c.textSecondary, c.border, c.borderFocus) +
            QStringLiteral(R"(
                QFrame#eventDesignFeedback { background:%1; border:1px solid %2; border-radius:7px; }
                QLabel#mysqlEventFeedback { color:%3; background:transparent; border:0; }
                QFrame#eventDesignFeedback[level="warning"] { background:%4; border-color:%5; }
                QLabel#mysqlEventFeedback[level="warning"] { color:%5; }
                QFrame#eventDesignFeedback[level="error"] { background:%6; border-color:%7; }
                QLabel#mysqlEventFeedback[level="error"] { color:%7; }
            )")
                .arg(c.accentSoft, c.accentBorder, c.textSecondary,
                     c.badgeTestBg, c.badgeTestFg, c.badgeProdBg, c.badgeProdFg));
        if (feedbackBar_ && feedbackIcon_) {
            const auto level = feedback_->property("level").toString();
            const Feedback fb = level == QLatin1String("error") ? Feedback::Error
                              : level == QLatin1String("warning") ? Feedback::Warning
                                                                  : Feedback::Info;
            const auto icon = fb == Feedback::Error ? ui::QuickActionIcon::Close : ui::QuickActionIcon::Info;
            const QColor iconColor(fb == Feedback::Error ? c.danger : fb == Feedback::Warning ? c.warning : c.accentText);
            feedbackIcon_->setPixmap(ui::quickActionIcon(icon, false, iconColor).pixmap(16, 16));
        }
    });

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // 1. Top Toolbar (Table-Designer style)
    auto *toolbar = new QWidget(this);
    toolbar->setObjectName("mysqlEventToolbar");
    auto *tools = new QHBoxLayout(toolbar);
    ui::compactToolbarRow(tools, 4, 4);
    saveBtn_ = new ui::Button("保存", "saveMysqlEvent", toolbar);
    saveBtn_->setProperty("primary", true);
    ui::setButtonIcon(saveBtn_, ui::QuickActionIcon::Save, Qt::white);
    insertBlockBtn_ = new ui::Button("插入块模板", "insertMysqlEventBlock", ui::QuickActionIcon::Add, toolbar);
    formatBtn_ = new ui::Button("格式化 SQL", "formatMysqlEventSql", ui::QuickActionIcon::Format, toolbar);
    copy_ = new ui::Button("复制 SQL", "copyMysqlEventSql", ui::QuickActionIcon::Copy, toolbar);
    closeBtn_ = new ui::Button("关闭", "closeMysqlEvent", ui::QuickActionIcon::Close, toolbar);
    tools->addWidget(saveBtn_);
    tools->addWidget(insertBlockBtn_);
    tools->addWidget(formatBtn_);
    tools->addWidget(copy_);
    tools->addWidget(closeBtn_);
    tools->addStretch();
    layout->addWidget(toolbar);

    // 2. Identity Bar with event name and connection / database context pill
    auto *identityBar = new QWidget(this);
    identityBar->setObjectName("eventDesignIdentity");
    auto *identityLayout = new QHBoxLayout(identityBar);
    identityLayout->setContentsMargins(14, 8, 14, 8);
    identityLayout->setSpacing(9);

    auto *eventIcon = new QLabel(identityBar);
    eventIcon->setPixmap(ui::quickActionIcon(ui::QuickActionIcon::Events, false).pixmap(17, 17));
    identityLayout->addWidget(eventIcon);

    auto *nameLabel = new QLabel(quesail::trText(QStringLiteral("事件名")), identityBar);
    nameLabel->setObjectName("eventNameLabel");
    identityLayout->addWidget(nameLabel);

    name_ = textInput("mysqlEventName", initial.name, quesail::trText(QStringLiteral("输入事件名称，最多 64 个字符")));
    name_->setMaximumWidth(480);
    nameLabel->setBuddy(name_);
    identityLayout->addWidget(name_, 1);
    identityLayout->addStretch();

    QStringList scopeParts;
    if (!profile_.name.isEmpty())
        scopeParts << profile_.name;
    if (!original_.database.isEmpty())
        scopeParts << original_.database;
    if (!original_.schema.isEmpty() && original_.schema != original_.database)
        scopeParts << original_.schema;
    if (!scopeParts.isEmpty()) {
        const QString scopeText = scopeParts.join(QStringLiteral(" / "));
        auto *contextPill = new QFrame(identityBar);
        contextPill->setObjectName("eventDesignContext");
        auto *contextLayout = new QHBoxLayout(contextPill);
        contextLayout->setContentsMargins(8, 4, 8, 4);
        contextLayout->setSpacing(6);
        auto *dbIcon = new QLabel(contextPill);
        dbIcon->setPixmap(ui::databaseIcon(profile_.driver).pixmap(15, 15));
        contextLayout->addWidget(dbIcon);
        auto *contextText = new QLabel(contextPill);
        contextText->setObjectName("eventDesignContextText");
        contextText->setProperty("i18nSkip", true);
        contextText->setTextFormat(Qt::PlainText);
        contextText->setWordWrap(false);
        contextText->setText(QFontMetrics(contextText->font()).elidedText(scopeText, Qt::ElideRight, 380));
        contextPill->setToolTip(scopeText);
        contextLayout->addWidget(contextText);
        identityLayout->addWidget(contextPill);
    }
    layout->addWidget(identityBar);

    // 3. Section Tabs
    tabs_ = new QTabWidget(this);
    tabs_->setObjectName("mysqlEventTabs");
    tabs_->tabBar()->setObjectName("eventDesignTabs");
    tabs_->tabBar()->setDrawBase(false);
    tabs_->tabBar()->setExpanding(false);
    tabs_->setUsesScrollButtons(true);
    tabs_->setIconSize(QSize(16, 16));
    layout->addWidget(tabs_, 1);

    // Tab 0: Definition (with full SQL editor + metadata completion)
    auto *definition = new QWidget(tabs_);
    auto *definitionLayout = new QVBoxLayout(definition);
    definitionLayout->setContentsMargins(0, 0, 0, 0);
    definitionLayout->setSpacing(0);

    auto *bodyHeader = new QWidget(definition);
    bodyHeader->setObjectName("eventBodyHeader");
    auto *bodyHeaderLayout = new QHBoxLayout(bodyHeader);
    bodyHeaderLayout->setContentsMargins(14, 7, 14, 7);
    bodyHeaderLayout->setSpacing(10);
    auto *bodyTitle = new QLabel(quesail::trText(QStringLiteral("事件体 SQL")), bodyHeader);
    bodyTitle->setObjectName("eventBodyTitle");
    auto *bodyHint = new QLabel(
        quesail::trText(QStringLiteral("支持单条语句或 BEGIN ... END 复合语句，自动提供表与列元数据补全")),
        bodyHeader);
    bodyHint->setObjectName("eventBodyHint");
    bodyHint->setTextFormat(Qt::PlainText);
    bodyHeaderLayout->addWidget(bodyTitle);
    bodyHeaderLayout->addWidget(bodyHint, 1);
    definitionLayout->addWidget(bodyHeader);

    body_ = new SqlEditor(definition);
    body_->setObjectName("mysqlEventBody");
    body_->setDatabaseContext(profile_, original_.database, original_.schema);
    body_->setSqlToolsEnabled(false, false);
    body_->setPlainText(initial.body);
    body_->setPlaceholderText(quesail::trText(QStringLiteral("例如 CALL refresh_daily_summary(); 或 BEGIN ... END;")));
    bodyTitle->setBuddy(body_);
    definitionLayout->addWidget(body_, 1);
    tabs_->addTab(definition, formStyle::icon("file-code"), "定义");

    // Tab 1: Schedule (compact left-aligned cards)
    QVBoxLayout *scheduleCards = nullptr;
    QWidget *scheduleBody = nullptr;
    auto *schedulePage = optionsScrollPage(scheduleCards, scheduleBody);

    scheduleForm_ = formStyle::section(scheduleCards, quesail::trText(QStringLiteral("执行计划")), "timer");
    schedule_ = selection("mysqlEventSchedule");
    schedule_->addItem("定期执行（EVERY）", int(MysqlEventSchedule::Recurring));
    schedule_->addItem("执行一次（AT）", int(MysqlEventSchedule::Once));
    schedule_->setCurrentIndex(schedule_->findData(int(initial.schedule)));
    scheduleForm_->addRow("调度方式", schedule_);

    intervalRow_ = new QWidget;
    auto *intervalLayout = formStyle::inlineRow(intervalRow_);
    interval_ = textInput("mysqlEventInterval", initial.interval);
    interval_->setFixedWidth(110);
    unit_ = selection("mysqlEventUnit");
    unit_->addItems(mysqlEventUnits(profile_.driver));
    if (!initial.unit.isEmpty() && unit_->findText(initial.unit) < 0)
        unit_->addItem(initial.unit);
    unit_->setCurrentText(initial.unit);
    unit_->setMinimumWidth(160);
    intervalLayout->addWidget(interval_);
    intervalLayout->addWidget(unit_);
    intervalLayout->addStretch();
    intervalRow_->setFocusProxy(interval_);
    scheduleForm_->addRow(quesail::trText(QStringLiteral("执行间隔")), intervalRow_);

    const QString optDateFormat = quesail::trText(QStringLiteral("可选，YYYY-MM-DD HH:mm:ss"));
    const QString reqDateFormat = QStringLiteral("YYYY-MM-DD HH:mm:ss");
    starts_ = textInput("mysqlEventStarts", initial.starts, optDateFormat);
    ends_ = textInput("mysqlEventEnds", initial.ends, optDateFormat);
    executeAt_ = textInput("mysqlEventExecuteAt", initial.executeAt, reqDateFormat);
    startsRow_ = eventTimeField(starts_, "开始时间");
    endsRow_ = eventTimeField(ends_, "结束时间");
    executeAtRow_ = eventTimeField(executeAt_, "执行时间");
    scheduleForm_->addRow("开始时间", startsRow_);
    scheduleForm_->addRow("结束时间", endsRow_);
    scheduleForm_->addRow("执行时间", executeAtRow_);

    auto *policyForm = formStyle::section(scheduleCards, quesail::trText(QStringLiteral("状态与策略")), "sliders-horizontal");
    status_ = selection("mysqlEventStatus");
    status_->addItem("启用", int(MysqlEventStatus::Enabled));
    status_->addItem("停用", int(MysqlEventStatus::Disabled));
    if ((profile_.driver != DatabaseKind::OceanBase && profile_.driver != DatabaseKind::Dolt &&
         profile_.driver != DatabaseKind::GBase8a && !usesGaussEvents(profile_.driver)) ||
        initial.status == MysqlEventStatus::ReplicaDisabled)
        status_->addItem("在副本上停用", int(MysqlEventStatus::ReplicaDisabled));
    status_->setCurrentIndex(status_->findData(int(initial.status)));
    policyForm->addRow("状态", status_);

    completion_ = selection("mysqlEventCompletion");
    completion_->addItem("执行完后保留", true);
    completion_->addItem("执行完后删除", false);
    completion_->setCurrentIndex(completion_->findData(initial.preserve));
    policyForm->addRow("完成策略", completion_);

    auto *zone = new QLabel;
    zone->setObjectName("eventTimeZoneValue");
    zone->setTextFormat(Qt::PlainText);
    if (original_.timeZone.isEmpty()) {
        zone->setText(quesail::trText(QStringLiteral("使用会话默认时区")));
    } else {
        zone->setProperty("i18nSkip", true);
        zone->setText(original_.timeZone);
    }
    policyForm->addRow("时区", zone);

    if (!original_.definer.isEmpty()) {
        auto *definerLabel = new QLabel;
        definerLabel->setObjectName("eventTimeZoneValue");
        definerLabel->setProperty("i18nSkip", true);
        definerLabel->setTextFormat(Qt::PlainText);
        definerLabel->setText(original_.definer);
        policyForm->addRow(quesail::trText(QStringLiteral("定义者")), definerLabel);
    }

    formStyle::alignLabels(scheduleBody);
    tabs_->addTab(schedulePage, formStyle::icon("timer"), "计划");

    // Tab 2: Comment (aligned with Table Design comment page; length enforced by database server)
    comment_ = new ui::MultiLineInput(this);
    comment_->setObjectName("mysqlEventComment");
    comment_->setPlainText(initial.comment);
    comment_->setPlaceholderText(quesail::trText(QStringLiteral("事件注释（可选；MySQL 等数据库服务端通常限制最多 64 个字符）")));
    auto *commentPage = new QWidget(tabs_);
    auto *commentLayout = new QVBoxLayout(commentPage);
    commentLayout->setContentsMargins(18, 18, 18, 18);
    commentLayout->addWidget(comment_);
    tabs_->addTab(commentPage, ui::quickActionIcon(ui::QuickActionIcon::Message, false), "注释");

    // Tab 3: SQL Preview (aligned with Table Design preview actions)
    preview_ = new SqlReadOnlyView(tabs_);
    preview_->setObjectName("mysqlEventSqlPreview");
    preview_->setDatabaseKind(profile_.driver);
    preview_->setPlaceholderText("填写事件定义和计划后预览 SQL。");
    tabs_->addTab(preview_->withActions(), formStyle::icon("file-code"), "SQL 预览");

    // 4. Bottom Feedback Bar (Table-Designer style)
    auto *footer = new QVBoxLayout;
    footer->setContentsMargins(12, 8, 12, 9);
    feedbackBar_ = new QFrame(this);
    feedbackBar_->setObjectName("eventDesignFeedback");
    auto *feedbackLayout = new QHBoxLayout(feedbackBar_);
    feedbackLayout->setContentsMargins(10, 6, 10, 6);
    feedbackLayout->setSpacing(8);
    feedbackIcon_ = new QLabel(feedbackBar_);
    feedbackIcon_->setObjectName("eventDesignFeedbackIcon");
    feedbackLayout->addWidget(feedbackIcon_, 0, Qt::AlignTop);
    feedback_ = new QLabel(feedbackBar_);
    feedback_->setObjectName("mysqlEventFeedback");
    feedback_->setTextFormat(Qt::PlainText);
    feedback_->setWordWrap(true);
    feedback_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    feedbackLayout->addWidget(feedback_, 1);
    footer->addWidget(feedbackBar_);
    layout->addLayout(footer);

    // Sync schedule row visibility after widgets are attached to this pane.
    syncScheduleFields();

    connect(saveBtn_, &QToolButton::clicked, this, &MysqlEventPane::save);
    connect(insertBlockBtn_, &QToolButton::clicked, this, &MysqlEventPane::insertBlockTemplate);
    connect(formatBtn_, &QToolButton::clicked, this, [this] { formatSql({}); });
    connect(copy_, &QToolButton::clicked, this, &MysqlEventPane::copySql);
    connect(closeBtn_, &QToolButton::clicked, this, [this] { if (closeRequested) closeRequested(); });
    connect(tabs_, &QTabWidget::currentChanged, this, [this] { updateActionStates(); });
    connect(schedule_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        syncScheduleFields();
        updatePreview();
    });
    for (auto *field : {name_, interval_, starts_, ends_, executeAt_})
        connect(field, &QLineEdit::textChanged, this, &MysqlEventPane::updatePreview);
    for (auto *field : {unit_, completion_, status_})
        connect(field, qOverload<int>(&QComboBox::currentIndexChanged), this, &MysqlEventPane::updatePreview);
    connect(body_, &QPlainTextEdit::textChanged, this, &MysqlEventPane::updatePreview);
    connect(comment_, &QPlainTextEdit::textChanged, this, &MysqlEventPane::updatePreview);

    if (profile_.readOnly) {
        scheduleBody->setEnabled(false);
        insertBlockBtn_->setEnabled(false);
        name_->setReadOnly(true);
        comment_->setReadOnly(true);
        body_->setReadOnly(true);
    }

    connect(&service_, &QueryService::mysqlEventCompleted, this, [this](const QString &id, const MysqlEventResult &result) {
        if (id != requestId_ || !saving_)
            return;
        saving_ = false;
        if (result.error.isEmpty() && !result.cancelled) {
            saved_ = true;
            if (saved) saved();
            return;
        }
        tabs_->setEnabled(true);
        name_->setEnabled(true);
        insertBlockBtn_->setEnabled(!profile_.readOnly);
        closeBtn_->setEnabled(true);
        updatePreview();
        setFeedback(result.cancelled ? "事件保存已停止。" : result.error,
                    result.cancelled ? Feedback::Warning : Feedback::Error);
    });

    initialFocusPending_ = original_.draft.name.isEmpty() && !profile_.readOnly;
    updatePreview();
}

void MysqlEventPane::showEvent(QShowEvent *event) {
    EventEditorPane::showEvent(event);
    if (initialFocusPending_) {
        QTimer::singleShot(0, this, [self = QPointer<MysqlEventPane>(this)] {
            if (self)
                self->focusInitialField();
        });
    }
}

void MysqlEventPane::focusInitialField() {
    if (!initialFocusPending_ || !name_ || profile_.readOnly || !name_->isEnabled())
        return;
    initialFocusPending_ = false;
    name_->setFocus(Qt::OtherFocusReason);
}

bool MysqlEventPane::canFormatSql() const {
    if (saving_ || !tabs_ || !body_ || !preview_)
        return false;
    if (tabs_->currentIndex() == 3)
        return !preview_->toPlainText().trimmed().isEmpty();
    return !profile_.readOnly && !body_->toPlainText().trimmed().isEmpty();
}

void MysqlEventPane::formatSql(const QString &globalConfig) {
    if (saving_ || !tabs_ || !body_ || !preview_)
        return;
    if (tabs_->currentIndex() == 3) {
        preview_->setDisplayMode(SqlReadOnlyView::DdlDisplayMode::Formatted);
        return;
    }
    if (profile_.readOnly || body_->toPlainText().trimmed().isEmpty())
        return;
    QString configPath = globalConfig;
    if (configPath.isEmpty()) {
        for (QWidget *ancestor = this; ancestor; ancestor = ancestor->parentWidget()) {
            const auto prop = ancestor->property("quesailSqlPreviewFormattingPath");
            if (prop.isValid() && !prop.toString().isEmpty()) {
                configPath = prop.toString();
                break;
            }
        }
    }
    const auto dialect = quesail::compilerDialectFor(profile_.driver)
                             .value_or(quesail::sql::compiler::Dialect::MySQL);
    formatEditorAsync(
        body_, dialect, configPath, {},
        [self = QPointer<MysqlEventPane>(this)] {
            return self && !self->saving_ && !self->profile_.readOnly;
        },
        [self = QPointer<MysqlEventPane>(this)](const QString &msg) {
            if (self && !msg.isEmpty())
                self->setFeedback(msg, Feedback::Info);
        });
}

void MysqlEventPane::copySql() {
    if (!tabs_ || !body_ || !preview_)
        return;
    const bool hasPreview = !preview_->toPlainText().isEmpty();
    if (tabs_->currentIndex() == 3 || (tabs_->currentIndex() != 0 && hasPreview)) {
        preview_->copySql();
        return;
    }
    if (body_->textCursor().hasSelection()) {
        QString selected = body_->textCursor().selectedText();
        selected.replace(QChar::ParagraphSeparator, QLatin1Char('\n'))
            .replace(QChar::LineSeparator, QLatin1Char('\n'));
        QApplication::clipboard()->setText(selected);
    } else if (hasPreview) {
        preview_->copySql();
    } else if (!body_->toPlainText().trimmed().isEmpty()) {
        QApplication::clipboard()->setText(body_->selectedSqlOrAll());
    }
}

void MysqlEventPane::updateActionStates() {
    const bool hasSql = (preview_ && !preview_->toPlainText().isEmpty()) ||
                        (body_ && !body_->toPlainText().trimmed().isEmpty());
    if (copy_)
        copy_->setEnabled(hasSql);
    if (formatBtn_)
        formatBtn_->setEnabled(canFormatSql());
}

WorkspacePane::MetadataEditor MysqlEventPane::metadataEditor() const {
    if (!body_)
        return {};
    return {body_, original_.schema, false, original_.database};
}

void MysqlEventPane::setFeedback(const QString &text, Feedback level) {
    const auto state = level == Feedback::Error ? "error" : level == Feedback::Warning ? "warning" : "info";
    if (feedbackBar_->property("level").toString() != QLatin1String(state)) {
        for (auto *widget : {static_cast<QWidget *>(feedbackBar_), static_cast<QWidget *>(feedback_)}) {
            widget->setProperty("level", state);
            widget->style()->unpolish(widget);
            widget->style()->polish(widget);
        }
    }
    const auto &tc = activeThemeSpec().colors;
    const auto icon = level == Feedback::Error ? ui::QuickActionIcon::Close : ui::QuickActionIcon::Info;
    const QColor iconColor(level == Feedback::Error ? tc.danger : level == Feedback::Warning ? tc.warning : tc.accentText);
    feedbackIcon_->setPixmap(ui::quickActionIcon(icon, false, iconColor).pixmap(16, 16));
    feedback_->setText(quesail::trText(text));
}

void MysqlEventPane::syncScheduleFields() {
    if (!scheduleForm_ || !schedule_)
        return;
    const bool recurring = static_cast<MysqlEventSchedule>(schedule_->currentData().toInt()) ==
                           MysqlEventSchedule::Recurring;
    formStyle::showRow(scheduleForm_, intervalRow_, recurring);
    formStyle::showRow(scheduleForm_, startsRow_, recurring);
    formStyle::showRow(scheduleForm_, endsRow_, recurring);
    formStyle::showRow(scheduleForm_, executeAtRow_, !recurring);
}

void MysqlEventPane::insertBlockTemplate() {
    if (!body_ || profile_.readOnly)
        return;
    tabs_->setCurrentIndex(0);
    if (body_->toPlainText().trimmed().isEmpty()) {
        body_->setPlainText(QStringLiteral("BEGIN\n    \nEND;"));
        QTextCursor cursor = body_->textCursor();
        cursor.setPosition(int(QStringLiteral("BEGIN\n    ").size()));
        body_->setTextCursor(cursor);
    } else {
        QTextCursor cursor = body_->textCursor();
        const QString selected = cursor.selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n')).trimmed();
        if (!selected.isEmpty()) {
            const QString wrapped = QStringLiteral("BEGIN\n    ") +
                                    QString(selected).replace(QLatin1Char('\n'), QStringLiteral("\n    ")) +
                                    QStringLiteral("\nEND;");
            cursor.insertText(wrapped);
        } else {
            const int start = cursor.position();
            cursor.insertText(QStringLiteral("BEGIN\n    \nEND;"));
            cursor.setPosition(start + int(QStringLiteral("BEGIN\n    ").size()));
            body_->setTextCursor(cursor);
        }
    }
    body_->setFocus();
}

MysqlEventDraft MysqlEventPane::draft() const {
    MysqlEventDraft edited;
    edited.name = name_->text();
    edited.body = body_->textSnapshot();
    edited.comment = comment_->toPlainText();
    edited.schedule = static_cast<MysqlEventSchedule>(schedule_->currentData().toInt());
    edited.interval = interval_->text().trimmed();
    edited.unit = unit_->currentText();
    edited.executeAt = executeAt_->text().trimmed();
    edited.starts = starts_->text().trimmed();
    edited.ends = ends_->text().trimmed();
    edited.preserve = completion_->currentData().toBool();
    edited.status = static_cast<MysqlEventStatus>(status_->currentData().toInt());
    return edited;
}

void MysqlEventPane::updatePreview() {
    if (saving_)
        return;
    QString sql, error;
    try {
        sql = mysqlEventSql(profile_.driver, original_, draft());
        if (sql.isEmpty() && profile_.readOnly && !original_.draft.name.isEmpty()) {
            auto empty = original_;
            empty.draft = {};
            sql = mysqlEventSql(profile_.driver, empty, draft());
        }
    } catch (const std::exception &exception) {
        error = QString::fromUtf8(exception.what());
    }
    preview_->setSourceSql(sql);
    preview_->setPlaceholderText(!original_.draft.name.isEmpty() && error.isEmpty()
        ? "修改事件后预览 ALTER EVENT。" : "填写事件定义和计划后预览 SQL。");
    saveBtn_->setEnabled(!profile_.readOnly && !sql.isEmpty());
    updateActionStates();
    if (!error.isEmpty()) {
        setFeedback(error, Feedback::Error);
    } else if (!sql.isEmpty()) {
        setFeedback(original_.draft.name.isEmpty()
                        ? quesail::trText(QStringLiteral("事件定义已就绪，点击「保存」创建事件。"))
                        : quesail::trText(QStringLiteral("已生成变更 SQL，点击「保存」更新事件。")),
                    Feedback::Info);
    } else {
        setFeedback("没有待保存的修改", Feedback::Info);
    }
}

void MysqlEventPane::save() {
    if (saving_ || !saveBtn_->isEnabled())
        return;
    const auto target = authenticate_ ? authenticate_() : std::optional<ConnectionProfile>(profile_);
    if (!target)
        return;
    if (!service_.saveMysqlEvent(*target, original_, draft(), requestId_)) {
        setFeedback("此时有数据库操作正在运行，请稍后重试。", Feedback::Warning);
        return;
    }
    saving_ = true;
    tabs_->setEnabled(false);
    name_->setEnabled(false);
    saveBtn_->setEnabled(false);
    insertBlockBtn_->setEnabled(false);
    if (formatBtn_)
        formatBtn_->setEnabled(false);
    closeBtn_->setEnabled(false);
    setFeedback("正在保存事件…", Feedback::Info);
}

namespace {
QJsonObject eventDraftJson(const MysqlEventDraft &d) {
    return {{"name", d.name}, {"body", d.body}, {"comment", d.comment}, {"interval", d.interval},
            {"unit", d.unit}, {"executeAt", d.executeAt}, {"starts", d.starts}, {"ends", d.ends},
            {"once", d.schedule == MysqlEventSchedule::Once}, {"preserve", d.preserve}, {"status", int(d.status)}};
}

MysqlEventDraft readEventDraft(const QJsonObject &o) {
    MysqlEventDraft d;
    d.name = o["name"].toString();
    d.body = o["body"].toString();
    d.comment = o["comment"].toString();
    d.interval = o["interval"].toString("1");
    d.unit = o["unit"].toString("DAY");
    d.executeAt = o["executeAt"].toString();
    d.starts = o["starts"].toString();
    d.ends = o["ends"].toString();
    d.schedule = o["once"].toBool() ? MysqlEventSchedule::Once : MysqlEventSchedule::Recurring;
    d.preserve = o["preserve"].toBool(true);
    const auto status = o["status"].toInt(int(MysqlEventStatus::Disabled));
    if (status >= int(MysqlEventStatus::Enabled) && status <= int(MysqlEventStatus::ReplicaDisabled))
        d.status = static_cast<MysqlEventStatus>(status);
    return d;
}
} // namespace

QJsonObject MysqlEventPane::sessionState() const {
    return {{"kind", "mysqlEventEditor"}, {"profileId", profileId}, {"database", database}, {"schema", original_.schema},
            {"original", eventDraftJson(original_.draft)}, {"eventDraft", eventDraftJson(draft())},
            {"timeZone", original_.timeZone}, {"sqlMode", original_.sqlMode}, {"definer", original_.definer},
            {"replicaKeyword", original_.replicaKeyword}, {"selectedPage", tabs_->currentIndex()}};
}

MysqlEventDefinition MysqlEventPane::restoredDefinition(const QJsonObject &state) {
    MysqlEventDefinition definition;
    definition.database = state["database"].toString();
    definition.schema = state["schema"].toString();
    definition.draft = readEventDraft(state["original"].toObject());
    definition.timeZone = state["timeZone"].toString();
    definition.sqlMode = state["sqlMode"].toString();
    definition.definer = state["definer"].toString();
    definition.replicaKeyword = state["replicaKeyword"].toBool();
    return definition;
}

void MysqlEventPane::restoreDraft(const QJsonObject &state) {
    initialFocusPending_ = false;
    const auto d = readEventDraft(state["eventDraft"].toObject());
    name_->setText(d.name);
    body_->setPlainText(d.body);
    comment_->setPlainText(d.comment);
    schedule_->setCurrentIndex(schedule_->findData(int(d.schedule)));
    unit_->setCurrentText(d.unit);
    interval_->setText(d.interval);
    executeAt_->setText(d.executeAt);
    starts_->setText(d.starts);
    ends_->setText(d.ends);
    completion_->setCurrentIndex(completion_->findData(d.preserve));
    status_->setCurrentIndex(status_->findData(int(d.status)));
    tabs_->setCurrentIndex(qBound(0, state["selectedPage"].toInt(), tabs_->count() - 1));
    syncScheduleFields();
    updatePreview();
}

bool MysqlEventPane::hasDraftChanges() const {
    return !saved_ && eventDraftJson(draft()) != eventDraftJson(original_.draft);
}
