// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "schema_registry_pane.hpp"

#include "background_job.hpp"
#include "chrome_buttons.hpp"
#include "quesail/i18n.hpp"
#include "quick_action_icons.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QColor>
#include <QCoreApplication>
#include <QEvent>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSplitter>
#include <QStyle>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTextBlockFormat>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QThread>
#include <QVBoxLayout>

#include <functional>

namespace {

QFont fixedMonospaceFont(qreal delta = 0.0) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QFont base = QFontDatabase::systemFont(QFontDatabase::FixedFont);
#else
    QFontDatabase fdb;
    QFont base = fdb.systemFont(QFontDatabase::FixedFont);
#endif
    return quesail::ui::adjustedFont(base, delta, 10.0);
}

QColor blendColors(const QColor &base, const QColor &tint, qreal ratio) {
    if (!base.isValid())
        return tint;
    if (!tint.isValid())
        return base;
    const qreal clamped = qBound<qreal>(0.0, ratio, 1.0);
    const qreal inv = 1.0 - clamped;
    return QColor::fromRgbF(
        base.redF() * inv + tint.redF() * clamped,
        base.greenF() * inv + tint.greenF() * clamped,
        base.blueF() * inv + tint.blueF() * clamped,
        1.0);
}

void runAsyncTask(QObject *owner, std::function<void()> task) {
    QPointer<QObject> guard(owner);
    QThread *thread = quesail::ui::createGuardedThread("schema-registry", [guard, task = std::move(task)]() {
        Q_UNUSED(guard);
        task();
    });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void postToGui(const QPointer<SchemaRegistryPane> &self, std::function<void()> fn) {
    QCoreApplication *app = QCoreApplication::instance();
    if (!app)
        return;
    QMetaObject::invokeMethod(
        app,
        [self, fn = std::move(fn)]() {
            if (!self)
                return;
            fn();
        },
        Qt::QueuedConnection);
}

void polishWidgetStyle(QWidget *widget) {
    if (!widget || !widget->style())
        return;
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
    widget->update();
}

} // namespace

SchemaRegistryPane::SchemaRegistryPane(const quesail::ConnectionProfile &profile, QWidget *parent)
    : WorkspacePane(parent), profile_(profile) {
    kind = quesail::WorkspaceTabKind::Query;
    profileId = profile.id;
    database = profile.database;

    setupUi();
    applyTheme();
    quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
    updateActionStates();
}

void SchemaRegistryPane::setupUi() {
    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(8, 8, 8, 6);
    rootLayout->setSpacing(6);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);
    rootLayout->addWidget(splitter, 1);

    // Left sidebar: searchable Subject list + refresh button
    auto *sidebar = new QWidget(splitter);
    sidebar->setMinimumWidth(220);
    sidebar->setMaximumWidth(360);
    auto *sidebarLayout = new QVBoxLayout(sidebar);
    sidebarLayout->setContentsMargins(0, 0, 6, 0);
    sidebarLayout->setSpacing(6);

    auto *searchRow = new QHBoxLayout();
    searchRow->setContentsMargins(0, 0, 0, 0);
    searchRow->setSpacing(6);

    subjectSearchInput_ = new quesail::ui::TextInput(sidebar);
    subjectSearchInput_->setObjectName(QStringLiteral("schemaRegistrySearchInput"));
    subjectSearchInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索 Subject")));
    subjectSearchInput_->setClearButtonEnabled(true);
    subjectSearchInput_->addAction(
        quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Search, false),
        QLineEdit::LeadingPosition);
    searchRow->addWidget(subjectSearchInput_, 1);

    refreshBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("刷新")),
                                          QStringLiteral("schemaRegistryRefreshBtn"),
                                          quesail::ui::QuickActionIcon::Refresh,
                                          sidebar);
    searchRow->addWidget(refreshBtn_);
    sidebarLayout->addLayout(searchRow);

    subjectCountLabel_ = new QLabel(quesail::trText(QStringLiteral("0 个 Subject")), sidebar);
    subjectCountLabel_->setObjectName(QStringLiteral("muted"));
    subjectCountLabel_->setProperty("i18nSkip", true);
    subjectCountLabel_->setFont(quesail::ui::adjustedFont(subjectCountLabel_->font(), -1.0));
    sidebarLayout->addWidget(subjectCountLabel_);

    subjectTable_ = new QTableWidget(0, 1, sidebar);
    subjectTable_->setObjectName(QStringLiteral("schemaRegistrySubjectTable"));
    subjectTable_->setHorizontalHeaderLabels(QStringList{QStringLiteral("Subject")});
    subjectTable_->horizontalHeader()->setStretchLastSection(true);
    subjectTable_->horizontalHeader()->setVisible(false);
    subjectTable_->verticalHeader()->setVisible(false);
    subjectTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    subjectTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    subjectTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    subjectTable_->setAlternatingRowColors(true);
    subjectTable_->setShowGrid(false);
    subjectTable_->setWordWrap(false);
    sidebarLayout->addWidget(subjectTable_, 1);

    splitter->addWidget(sidebar);

    // Right side: Header card + Tabs
    auto *rightPane = new QWidget(splitter);
    auto *rightLayout = new QVBoxLayout(rightPane);
    rightLayout->setContentsMargins(6, 0, 0, 0);
    rightLayout->setSpacing(6);

    headerCard_ = new QFrame(rightPane);
    quesail::ui::styleCardPanel(headerCard_);
    auto *headerLayout = new QVBoxLayout(headerCard_);
    headerLayout->setContentsMargins(10, 8, 10, 8);
    headerLayout->setSpacing(6);

    auto *titleRow = new QHBoxLayout();
    titleRow->setContentsMargins(0, 0, 0, 0);
    titleRow->setSpacing(8);

    subjectTitleLabel_ = new QLabel(quesail::trText(QStringLiteral("未选择 Subject")), headerCard_);
    subjectTitleLabel_->setObjectName(QStringLiteral("schemaRegistrySubjectTitle"));
    subjectTitleLabel_->setProperty("i18nSkip", true);
    subjectTitleLabel_->setTextFormat(Qt::PlainText);
    QFont titleFont = quesail::ui::adjustedFont(subjectTitleLabel_->font(), 1.5);
    titleFont.setBold(true);
    subjectTitleLabel_->setFont(titleFont);
    titleRow->addWidget(subjectTitleLabel_);

    compatLevelBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("COMPAT: --"),
                                                    QStringLiteral("default"),
                                                    headerCard_);
    compatLevelBadge_->setObjectName(QStringLiteral("schemaRegistryCompatBadge"));
    compatLevelBadge_->setProperty("i18nSkip", true);
    compatLevelBadge_->setTextFormat(Qt::PlainText);
    titleRow->addWidget(compatLevelBadge_);
    titleRow->addStretch(1);
    headerLayout->addLayout(titleRow);

    auto *controlsRow = new QHBoxLayout();
    controlsRow->setContentsMargins(0, 0, 0, 0);
    controlsRow->setSpacing(8);

    auto *versionLabel = new QLabel(quesail::trText(QStringLiteral("版本")), headerCard_);
    controlsRow->addWidget(versionLabel);
    versionSelect_ = new quesail::ui::Select(headerCard_);
    versionSelect_->setObjectName(QStringLiteral("schemaRegistryVersionSelect"));
    versionSelect_->setMinimumWidth(96);
    controlsRow->addWidget(versionSelect_);

    auto *compareLabel = new QLabel(quesail::trText(QStringLiteral("对比版本")), headerCard_);
    controlsRow->addWidget(compareLabel);
    compareSelect_ = new quesail::ui::Select(headerCard_);
    compareSelect_->setObjectName(QStringLiteral("schemaRegistryCompareSelect"));
    compareSelect_->setMinimumWidth(96);
    controlsRow->addWidget(compareSelect_);

    controlsRow->addStretch(1);

    deleteVersionBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("删除版本")),
                                                QStringLiteral("schemaRegistryDeleteVersionBtn"),
                                                quesail::ui::QuickActionIcon::Remove,
                                                headerCard_);
    controlsRow->addWidget(deleteVersionBtn_);
    headerLayout->addLayout(controlsRow);

    rightLayout->addWidget(headerCard_);

    tabs_ = new QTabWidget(rightPane);
    tabs_->setObjectName(QStringLiteral("schemaRegistryTabs"));
    rightLayout->addWidget(tabs_, 1);

    // Tab 1: Schema 定义
    auto *defTab = new QWidget(tabs_);
    auto *defLayout = new QVBoxLayout(defTab);
    defLayout->setContentsMargins(8, 8, 8, 8);
    defLayout->setSpacing(6);

    auto *defToolbar = new QHBoxLayout();
    defToolbar->setContentsMargins(0, 0, 0, 0);
    defToolbar->setSpacing(8);

    auto *typeLabel = new QLabel(quesail::trText(QStringLiteral("Schema 类型")), defTab);
    defToolbar->addWidget(typeLabel);

    schemaTypeSelect_ = new quesail::ui::Select(defTab);
    schemaTypeSelect_->setObjectName(QStringLiteral("schemaRegistryTypeSelect"));
    schemaTypeSelect_->addItem(QStringLiteral("AVRO"), QStringLiteral("AVRO"));
    schemaTypeSelect_->addItem(QStringLiteral("JSON"), QStringLiteral("JSON"));
    schemaTypeSelect_->addItem(QStringLiteral("PROTOBUF"), QStringLiteral("PROTOBUF"));
    schemaTypeSelect_->setMinimumWidth(112);
    defToolbar->addWidget(schemaTypeSelect_);

    schemaIdLabel_ = new QLabel(QStringLiteral("ID: --"), defTab);
    schemaIdLabel_->setObjectName(QStringLiteral("muted"));
    schemaIdLabel_->setProperty("i18nSkip", true);
    schemaIdLabel_->setTextFormat(Qt::PlainText);
    defToolbar->addWidget(schemaIdLabel_);
    defToolbar->addStretch(1);

    formatBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("格式化")),
                                         QStringLiteral("schemaRegistryFormatBtn"),
                                         quesail::ui::QuickActionIcon::Format,
                                         defTab);
    defToolbar->addWidget(formatBtn_);

    registerBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("注册新版本")),
                                           QStringLiteral("schemaRegistryRegisterBtn"),
                                           quesail::ui::QuickActionIcon::Save,
                                           defTab);
    registerBtn_->setProperty("primary", true);
    defToolbar->addWidget(registerBtn_);
    defLayout->addLayout(defToolbar);

    schemaEditor_ = new QPlainTextEdit(defTab);
    schemaEditor_->setObjectName(QStringLiteral("schemaRegistryEditor"));
    schemaEditor_->setFont(fixedMonospaceFont());
    schemaEditor_->setLineWrapMode(QPlainTextEdit::NoWrap);
    schemaEditor_->setPlaceholderText(quesail::trText(QStringLiteral("选择 Subject 查看定义，或编辑后注册新版本")));
    defLayout->addWidget(schemaEditor_, 1);

    tabs_->addTab(defTab, quesail::trText(QStringLiteral("Schema 定义")));

    // Tab 2: 版本对比
    auto *diffTab = new QWidget(tabs_);
    auto *diffLayout = new QVBoxLayout(diffTab);
    diffLayout->setContentsMargins(8, 8, 8, 8);
    diffLayout->setSpacing(6);

    diffSummaryLabel_ = new QLabel(quesail::trText(QStringLiteral("选择两个版本以查看行级差异")), diffTab);
    diffSummaryLabel_->setObjectName(QStringLiteral("muted"));
    diffSummaryLabel_->setProperty("i18nSkip", true);
    diffSummaryLabel_->setTextFormat(Qt::PlainText);
    diffLayout->addWidget(diffSummaryLabel_);

    diffView_ = new QPlainTextEdit(diffTab);
    diffView_->setObjectName(QStringLiteral("schemaRegistryDiffView"));
    diffView_->setFont(fixedMonospaceFont());
    diffView_->setReadOnly(true);
    diffView_->setLineWrapMode(QPlainTextEdit::NoWrap);
    diffLayout->addWidget(diffView_, 1);

    tabs_->addTab(diffTab, quesail::trText(QStringLiteral("版本对比")));

    // Tab 3: 兼容性检测
    auto *compatTab = new QWidget(tabs_);
    auto *compatLayout = new QVBoxLayout(compatTab);
    compatLayout->setContentsMargins(8, 8, 8, 8);
    compatLayout->setSpacing(6);

    auto *compatToolbar = new QHBoxLayout();
    compatToolbar->setContentsMargins(0, 0, 0, 0);
    compatToolbar->setSpacing(8);

    auto *targetLabel = new QLabel(quesail::trText(QStringLiteral("目标版本")), compatTab);
    compatToolbar->addWidget(targetLabel);

    compatTargetSelect_ = new quesail::ui::Select(compatTab);
    compatTargetSelect_->setObjectName(QStringLiteral("schemaRegistryCompatTargetSelect"));
    compatTargetSelect_->addItem(QStringLiteral("latest"), QStringLiteral("latest"));
    compatTargetSelect_->setMinimumWidth(100);
    compatToolbar->addWidget(compatTargetSelect_);
    compatToolbar->addStretch(1);

    checkCompatBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("检测兼容性")),
                                              QStringLiteral("schemaRegistryCheckCompatBtn"),
                                              quesail::ui::QuickActionIcon::Check,
                                              compatTab);
    checkCompatBtn_->setProperty("primary", true);
    compatToolbar->addWidget(checkCompatBtn_);
    compatLayout->addLayout(compatToolbar);

    compatBanner_ = new QFrame(compatTab);
    compatBanner_->setObjectName(QStringLiteral("schemaRegistryCompatBanner"));
    compatBanner_->setFrameShape(QFrame::StyledPanel);
    compatBanner_->setAutoFillBackground(true);
    auto *bannerLayout = new QHBoxLayout(compatBanner_);
    bannerLayout->setContentsMargins(10, 6, 10, 6);
    compatBannerLabel_ = new QLabel(quesail::trText(QStringLiteral("输入候选 Schema 后点击检测兼容性")), compatBanner_);
    compatBannerLabel_->setTextFormat(Qt::PlainText);
    compatBannerLabel_->setWordWrap(true);
    bannerLayout->addWidget(compatBannerLabel_, 1);
    compatLayout->addWidget(compatBanner_);

    auto *compatSplitter = new QSplitter(Qt::Vertical, compatTab);
    compatSplitter->setChildrenCollapsible(false);

    compatEditor_ = new QPlainTextEdit(compatSplitter);
    compatEditor_->setObjectName(QStringLiteral("schemaRegistryCompatEditor"));
    compatEditor_->setFont(fixedMonospaceFont());
    compatEditor_->setLineWrapMode(QPlainTextEdit::NoWrap);
    compatEditor_->setPlaceholderText(quesail::trText(QStringLiteral("粘贴待校验的候选 Schema 内容")));
    compatSplitter->addWidget(compatEditor_);

    compatDetailsView_ = new QPlainTextEdit(compatSplitter);
    compatDetailsView_->setObjectName(QStringLiteral("schemaRegistryCompatDetails"));
    compatDetailsView_->setFont(fixedMonospaceFont(-0.5));
    compatDetailsView_->setReadOnly(true);
    compatDetailsView_->setPlaceholderText(quesail::trText(QStringLiteral("服务端兼容性明细将显示在此处")));
    compatDetailsView_->setMaximumHeight(160);
    compatSplitter->addWidget(compatDetailsView_);
    compatSplitter->setStretchFactor(0, 3);
    compatSplitter->setStretchFactor(1, 1);

    compatLayout->addWidget(compatSplitter, 1);
    tabs_->addTab(compatTab, quesail::trText(QStringLiteral("兼容性检测")));

    splitter->addWidget(rightPane);
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes(QList<int>{260, 740});

    statusLabel_ = new quesail::ui::SingleLineStatusLabel(quesail::trText(QStringLiteral("就绪")), this);
    statusLabel_->setObjectName(QStringLiteral("schemaRegistryStatusLabel"));
    rootLayout->addWidget(statusLabel_);

    // Wire signals
    connect(subjectSearchInput_, &QLineEdit::textChanged, this, [this] { applySubjectFilter(); });
    connect(refreshBtn_, &QToolButton::clicked, this, [this] { refreshSubjects(); });
    connect(subjectTable_, &QTableWidget::itemSelectionChanged, this, [this] {
        onSubjectSelectionChanged();
    });
    connect(versionSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (populatingSelectors_)
            return;
        loadSelectedVersion();
    });
    connect(compareSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (populatingSelectors_)
            return;
        loadCompareDiff();
    });
    connect(formatBtn_, &QToolButton::clicked, this, [this] { formatSchemaEditor(); });
    connect(registerBtn_, &QToolButton::clicked, this, [this] { registerNewVersion(); });
    connect(deleteVersionBtn_, &QToolButton::clicked, this, [this] { deleteCurrentVersion(); });
    connect(checkCompatBtn_, &QToolButton::clicked, this, [this] { runCompatibilityCheck(); });
}

void SchemaRegistryPane::changeEvent(QEvent *event) {
    WorkspacePane::changeEvent(event);
    if (event && event->type() == QEvent::PaletteChange)
        applyTheme();
}

void SchemaRegistryPane::applyTheme() {
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &e = spec.editor;

    const QColor editorBg(e.background);
    const QColor editorFg(e.foreground);
    const auto applyEditorPalette = [&](QPlainTextEdit *edit) {
        if (!edit)
            return;
        QPalette pal = edit->palette();
        pal.setColor(QPalette::Base, editorBg);
        pal.setColor(QPalette::Text, editorFg);
        pal.setColor(QPalette::Highlight, QColor(e.selectionBg));
        pal.setColor(QPalette::HighlightedText, QColor(e.selectionFg));
        edit->setPalette(pal);
    };
    applyEditorPalette(schemaEditor_);
    applyEditorPalette(diffView_);
    applyEditorPalette(compatEditor_);
    applyEditorPalette(compatDetailsView_);

    if (compatBanner_) {
        QColor tint(c.bgSubtle);
        QColor fg(c.textPrimary);
        if (compatBannerState_ == CompatBannerState::Compatible) {
            tint = blendColors(QColor(c.bgSurface), QColor(c.success), spec.isDark ? 0.24 : 0.14);
            fg = QColor(c.success);
        } else if (compatBannerState_ == CompatBannerState::Incompatible ||
                   compatBannerState_ == CompatBannerState::Error) {
            tint = blendColors(QColor(c.bgSurface), QColor(c.danger), spec.isDark ? 0.24 : 0.12);
            fg = QColor(c.danger);
        }
        QPalette bPal = compatBanner_->palette();
        bPal.setColor(QPalette::Window, tint);
        bPal.setColor(QPalette::WindowText, fg);
        compatBanner_->setPalette(bPal);
        if (compatBannerLabel_) {
            QPalette lPal = compatBannerLabel_->palette();
            lPal.setColor(QPalette::WindowText, fg);
            compatBannerLabel_->setPalette(lPal);
        }
    }

    renderDiffLines();
}

void SchemaRegistryPane::setStatusMessage(const QString &message, const QString &tone) {
    if (!statusLabel_)
        return;
    statusLabel_->setText(message);
    quesail::ui::setStatusLabelTone(statusLabel_, tone);
}

void SchemaRegistryPane::setCompatibilityBadge(const QString &level) {
    if (!compatLevelBadge_)
        return;
    const QString upper = level.trimmed().toUpper();
    if (upper.isEmpty()) {
        compatLevelBadge_->setText(QStringLiteral("COMPAT: --"));
        compatLevelBadge_->setProperty("badgeKind", QStringLiteral("default"));
    } else if (upper == QLatin1String("NONE")) {
        compatLevelBadge_->setText(QStringLiteral("COMPAT: %1").arg(upper));
        compatLevelBadge_->setProperty("badgeKind", QStringLiteral("warning"));
    } else if (upper.contains(QLatin1String("FULL"))) {
        compatLevelBadge_->setText(QStringLiteral("COMPAT: %1").arg(upper));
        compatLevelBadge_->setProperty("badgeKind", QStringLiteral("success"));
    } else {
        compatLevelBadge_->setText(QStringLiteral("COMPAT: %1").arg(upper));
        compatLevelBadge_->setProperty("badgeKind", QStringLiteral("staging"));
    }
    polishWidgetStyle(compatLevelBadge_);
}

void SchemaRegistryPane::setCompatBanner(CompatBannerState state,
                                         const QString &text,
                                         const QStringList &details) {
    compatBannerState_ = state;
    if (compatBannerLabel_)
        compatBannerLabel_->setText(text);
    if (compatDetailsView_)
        compatDetailsView_->setPlainText(details.join(QLatin1Char('\n')));
    applyTheme();
}

void SchemaRegistryPane::updateActionStates() {
    const bool hasSubject = !activeSubject_.isEmpty();
    const bool hasVersion = activeVersion_ > 0;
    refreshBtn_->setEnabled(!busy_);
    deleteVersionBtn_->setEnabled(!busy_ && hasSubject && hasVersion);
    formatBtn_->setEnabled(!busy_);
    registerBtn_->setEnabled(!busy_ && hasSubject);
    checkCompatBtn_->setEnabled(!busy_ && hasSubject);
    versionSelect_->setEnabled(!busy_ && !activeVersions_.isEmpty());
    compareSelect_->setEnabled(!busy_ && !activeVersions_.isEmpty());
}

void SchemaRegistryPane::refreshSubjects() {
    const quint64 gen = ++subjectsGeneration_;
    const quesail::ConnectionProfile profileCopy = profile_;
    const QString prevSubject = activeSubject_;
    busy_ = true;
    updateActionStates();
    setStatusMessage(quesail::trText(QStringLiteral("正在加载 Subject 列表")), QStringLiteral("muted"));

    QPointer<SchemaRegistryPane> self(this);
    runAsyncTask(this, [self, gen, profileCopy, prevSubject]() {
        QString error;
        const QStringList subjects = quesail::listSchemaSubjects(profileCopy, &error);
        postToGui(self, [self, gen, subjects, error, prevSubject]() {
            if (!self || gen != self->subjectsGeneration_)
                return;
            self->busy_ = false;
            if (!error.isEmpty()) {
                self->updateActionStates();
                self->setStatusMessage(error, QStringLiteral("error"));
                return;
            }
            self->allSubjects_ = subjects;
            self->applySubjectFilter();
            self->setStatusMessage(
                quesail::trText(QStringLiteral("已加载 %1 个 Subject")).arg(int(subjects.size())),
                QStringLiteral("success"));

            if (!prevSubject.isEmpty() && self->allSubjects_.contains(prevSubject)) {
                for (int row = 0; row < self->subjectTable_->rowCount(); ++row) {
                    const QTableWidgetItem *item = self->subjectTable_->item(row, 0);
                    if (item && item->text() == prevSubject) {
                        self->subjectTable_->setCurrentCell(row, 0);
                        break;
                    }
                }
            }
            self->updateActionStates();
        });
    });
}

void SchemaRegistryPane::applySubjectFilter() {
    const QString query = subjectSearchInput_->text().trimmed();
    QStringList filtered;
    filtered.reserve(int(allSubjects_.size()));
    for (int i = 0; i < int(allSubjects_.size()); ++i) {
        const QString &name = allSubjects_.at(i);
        if (query.isEmpty() || name.contains(query, Qt::CaseInsensitive))
            filtered.append(name);
    }

    subjectTable_->blockSignals(true);
    subjectTable_->setRowCount(int(filtered.size()));
    for (int row = 0; row < int(filtered.size()); ++row) {
        auto *item = new QTableWidgetItem(filtered.at(row));
        item->setToolTip(filtered.at(row));
        subjectTable_->setItem(row, 0, item);
    }
    subjectTable_->blockSignals(false);

    if (query.isEmpty()) {
        subjectCountLabel_->setText(
            quesail::trText(QStringLiteral("%1 个 Subject")).arg(int(allSubjects_.size())));
    } else {
        subjectCountLabel_->setText(
            quesail::trText(QStringLiteral("匹配 %1 / %2 个 Subject"))
                .arg(int(filtered.size()))
                .arg(int(allSubjects_.size())));
    }
}

void SchemaRegistryPane::onSubjectSelectionChanged() {
    const int row = subjectTable_->currentRow();
    if (row < 0 || row >= subjectTable_->rowCount())
        return;
    const QTableWidgetItem *item = subjectTable_->item(row, 0);
    if (!item)
        return;
    const QString subject = item->text();
    if (subject.isEmpty() || subject == activeSubject_)
        return;

    activeSubject_ = subject;
    subjectTitleLabel_->setText(subject);
    loadSubjectMetadata(subject, 0);
}

void SchemaRegistryPane::loadSubjectMetadata(const QString &subject, int preferredVersion) {
    const quint64 gen = ++versionsGeneration_;
    const quesail::ConnectionProfile profileCopy = profile_;
    setCompatibilityBadge({});
    setStatusMessage(quesail::trText(QStringLiteral("正在加载 %1 版本信息")).arg(subject),
                     QStringLiteral("muted"));
    updateActionStates();

    QPointer<SchemaRegistryPane> self(this);
    runAsyncTask(this, [self, gen, profileCopy, subject, preferredVersion]() {
        QString verError;
        const QVector<int> versions = quesail::listSubjectVersions(profileCopy, subject, &verError);
        QString compatError;
        const QString compatLevel = quesail::fetchSubjectCompatibilityLevel(profileCopy, subject, &compatError);
        postToGui(self, [self, gen, subject, preferredVersion, versions, verError, compatLevel]() {
            if (!self || gen != self->versionsGeneration_ || subject != self->activeSubject_)
                return;

            self->setCompatibilityBadge(compatLevel);
            if (!verError.isEmpty()) {
                self->activeVersions_.clear();
                self->activeVersion_ = 0;
                self->compareVersion_ = 0;
                self->populatingSelectors_ = true;
                self->versionSelect_->clear();
                self->compareSelect_->clear();
                self->populatingSelectors_ = false;
                self->updateActionStates();
                self->setStatusMessage(verError, QStringLiteral("error"));
                return;
            }

            self->activeVersions_ = versions;
            self->populatingSelectors_ = true;
            self->versionSelect_->clear();
            self->compareSelect_->clear();
            self->compatTargetSelect_->clear();
            self->compatTargetSelect_->addItem(QStringLiteral("latest"), QStringLiteral("latest"));

            for (int i = int(versions.size()) - 1; i >= 0; --i) {
                const int v = versions.at(i);
                const QString label = QStringLiteral("v%1").arg(v);
                self->versionSelect_->addItem(label, v);
                self->compareSelect_->addItem(label, v);
                self->compatTargetSelect_->addItem(label, QString::number(v));
            }

            int targetIdx = 0;
            if (preferredVersion > 0) {
                const int found = self->versionSelect_->findData(preferredVersion);
                if (found >= 0)
                    targetIdx = found;
            }
            if (self->versionSelect_->count() > 0)
                self->versionSelect_->setCurrentIndex(targetIdx);
            if (self->compareSelect_->count() > 1)
                self->compareSelect_->setCurrentIndex(qMin(targetIdx + 1, self->compareSelect_->count() - 1));
            else if (self->compareSelect_->count() == 1)
                self->compareSelect_->setCurrentIndex(0);
            self->populatingSelectors_ = false;

            self->updateActionStates();
            self->loadSelectedVersion();
        });
    });
}

void SchemaRegistryPane::loadSelectedVersion() {
    if (activeSubject_.isEmpty() || versionSelect_->count() == 0) {
        activeVersion_ = 0;
        schemaIdLabel_->setText(QStringLiteral("ID: --"));
        schemaEditor_->clear();
        cachedDiffLines_.clear();
        renderDiffLines();
        updateActionStates();
        return;
    }

    const int version = versionSelect_->currentData().toInt();
    activeVersion_ = version;
    const quint64 gen = ++schemaGeneration_;
    const quesail::ConnectionProfile profileCopy = profile_;
    const QString subject = activeSubject_;
    updateActionStates();

    QPointer<SchemaRegistryPane> self(this);
    runAsyncTask(this, [self, gen, profileCopy, subject, version]() {
        QString error;
        const quesail::SchemaVersionRecord rec = quesail::fetchSchemaVersion(profileCopy, subject, version, &error);
        postToGui(self, [self, gen, subject, version, rec, error]() {
            if (!self || gen != self->schemaGeneration_ || subject != self->activeSubject_)
                return;
            if (!error.isEmpty()) {
                self->setStatusMessage(error, QStringLiteral("error"));
                return;
            }
            self->currentRecord_ = rec;
            self->activeVersion_ = rec.version > 0 ? rec.version : version;
            self->schemaIdLabel_->setText(QStringLiteral("ID: %1").arg(rec.schemaId));

            const int typeIdx = self->schemaTypeSelect_->findData(rec.schemaType.toUpper());
            if (typeIdx >= 0)
                self->schemaTypeSelect_->setCurrentIndex(typeIdx);

            const QString formatted = quesail::prettyFormatSchemaText(rec.schemaType, rec.schemaText);
            self->schemaEditor_->setPlainText(formatted);
            if (self->compatEditor_->toPlainText().trimmed().isEmpty())
                self->compatEditor_->setPlainText(formatted);

            self->setStatusMessage(
                quesail::trText(QStringLiteral("已加载 %1 v%2")).arg(subject).arg(self->activeVersion_),
                QStringLiteral("success"));
            self->updateActionStates();
            self->loadCompareDiff();
        });
    });
}

void SchemaRegistryPane::loadCompareDiff() {
    if (activeSubject_.isEmpty() || compareSelect_->count() == 0) {
        compareVersion_ = 0;
        cachedDiffLines_.clear();
        renderDiffLines();
        return;
    }

    const int cmpVersion = compareSelect_->currentData().toInt();
    compareVersion_ = cmpVersion;
    if (cmpVersion == currentRecord_.version && !currentRecord_.schemaText.isEmpty()) {
        compareRecord_ = currentRecord_;
        const QString formatted = quesail::prettyFormatSchemaText(
            currentRecord_.schemaType, currentRecord_.schemaText);
        cachedDiffLines_ = quesail::computeSchemaLineDiff(formatted, formatted);
        renderDiffLines();
        return;
    }

    const quint64 gen = ++diffGeneration_;
    const quesail::ConnectionProfile profileCopy = profile_;
    const QString subject = activeSubject_;

    QPointer<SchemaRegistryPane> self(this);
    runAsyncTask(this, [self, gen, profileCopy, subject, cmpVersion]() {
        QString error;
        const quesail::SchemaVersionRecord rec = quesail::fetchSchemaVersion(profileCopy, subject, cmpVersion, &error);
        postToGui(self, [self, gen, subject, cmpVersion, rec, error]() {
            if (!self || gen != self->diffGeneration_ || subject != self->activeSubject_)
                return;
            if (!error.isEmpty()) {
                self->diffSummaryLabel_->setText(error);
                return;
            }
            self->compareRecord_ = rec;
            const QString oldText = quesail::prettyFormatSchemaText(rec.schemaType, rec.schemaText);
            const QString newText = quesail::prettyFormatSchemaText(
                self->currentRecord_.schemaType, self->currentRecord_.schemaText);
            self->cachedDiffLines_ = quesail::computeSchemaLineDiff(oldText, newText);
            self->renderDiffLines();
        });
    });
}

void SchemaRegistryPane::renderDiffLines() {
    if (!diffView_ || !diffSummaryLabel_)
        return;

    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &e = spec.editor;
    const QColor baseBg(e.background);
    const QColor addedBg = blendColors(baseBg, QColor(c.success), spec.isDark ? 0.24 : 0.14);
    const QColor removedBg = blendColors(baseBg, QColor(c.danger), spec.isDark ? 0.24 : 0.13);
    const QColor addedFg(c.success);
    const QColor removedFg(c.danger);
    const QColor contextFg(e.foreground);

    diffView_->clear();
    if (cachedDiffLines_.isEmpty()) {
        diffSummaryLabel_->setText(quesail::trText(QStringLiteral("选择两个版本以查看行级差异")));
        return;
    }

    int added = 0;
    int removed = 0;
    QTextCursor cursor(diffView_->document());
    cursor.beginEditBlock();
    for (int i = 0; i < int(cachedDiffLines_.size()); ++i) {
        const quesail::SchemaDiffLine &line = cachedDiffLines_.at(i);
        QTextBlockFormat blockFmt;
        QTextCharFormat charFmt;
        QChar prefix = QLatin1Char(' ');

        if (line.kind == quesail::SchemaDiffLineKind::Added) {
            prefix = QLatin1Char('+');
            blockFmt.setBackground(addedBg);
            charFmt.setForeground(addedFg);
            ++added;
        } else if (line.kind == quesail::SchemaDiffLineKind::Removed) {
            prefix = QLatin1Char('-');
            blockFmt.setBackground(removedBg);
            charFmt.setForeground(removedFg);
            ++removed;
        } else {
            blockFmt.setBackground(baseBg);
            charFmt.setForeground(contextFg);
        }

        if (i > 0)
            cursor.insertBlock(blockFmt, charFmt);
        else {
            cursor.setBlockFormat(blockFmt);
            cursor.setCharFormat(charFmt);
        }
        cursor.insertText(QStringLiteral("%1 %2").arg(prefix).arg(line.text), charFmt);
    }
    cursor.endEditBlock();
    diffView_->moveCursor(QTextCursor::Start);

    diffSummaryLabel_->setText(
        QStringLiteral("v%1 -> v%2   +%3 / -%4")
            .arg(compareVersion_)
            .arg(activeVersion_)
            .arg(added)
            .arg(removed));
}

void SchemaRegistryPane::formatSchemaEditor() {
    const QString raw = schemaEditor_->toPlainText();
    if (raw.trimmed().isEmpty())
        return;
    const QString schemaType = schemaTypeSelect_->currentData().toString();
    schemaEditor_->setPlainText(quesail::prettyFormatSchemaText(schemaType, raw));
    setStatusMessage(quesail::trText(QStringLiteral("已格式化 Schema 定义")), QStringLiteral("success"));
}

void SchemaRegistryPane::registerNewVersion() {
    if (activeSubject_.isEmpty())
        return;
    const QString schemaType = schemaTypeSelect_->currentData().toString();
    const QString schemaText = schemaEditor_->toPlainText().trimmed();
    if (schemaText.isEmpty()) {
        setStatusMessage(quesail::trText(QStringLiteral("Schema 定义不能为空")), QStringLiteral("error"));
        return;
    }

    busy_ = true;
    updateActionStates();
    setStatusMessage(quesail::trText(QStringLiteral("正在注册新版本")), QStringLiteral("muted"));
    const quesail::ConnectionProfile profileCopy = profile_;
    const QString subject = activeSubject_;

    QPointer<SchemaRegistryPane> self(this);
    runAsyncTask(this, [self, profileCopy, subject, schemaType, schemaText]() {
        const quesail::SchemaOpResult res = quesail::registerSchemaVersion(
            profileCopy, subject, schemaType, schemaText);
        postToGui(self, [self, subject, res]() {
            if (!self)
                return;
            self->busy_ = false;
            if (!res.ok) {
                self->updateActionStates();
                self->setStatusMessage(res.error, QStringLiteral("error"));
                return;
            }
            self->setStatusMessage(res.message, QStringLiteral("success"));
            self->loadSubjectMetadata(subject, 0);
        });
    });
}

void SchemaRegistryPane::deleteCurrentVersion() {
    if (activeSubject_.isEmpty() || activeVersion_ <= 0)
        return;

    const auto reply = QMessageBox::question(
        this,
        quesail::trText(QStringLiteral("确认删除版本")),
        quesail::trText(QStringLiteral("确定要删除 %1 的版本 v%2 吗？此操作无法撤销。"))
            .arg(activeSubject_)
            .arg(activeVersion_),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (reply != QMessageBox::Yes)
        return;

    busy_ = true;
    updateActionStates();
    const quesail::ConnectionProfile profileCopy = profile_;
    const QString subject = activeSubject_;
    const int version = activeVersion_;

    QPointer<SchemaRegistryPane> self(this);
    runAsyncTask(this, [self, profileCopy, subject, version]() {
        const quesail::SchemaOpResult res = quesail::deleteSubjectVersion(
            profileCopy, subject, version);
        postToGui(self, [self, subject, res]() {
            if (!self)
                return;
            self->busy_ = false;
            if (!res.ok) {
                self->updateActionStates();
                self->setStatusMessage(res.error, QStringLiteral("error"));
                return;
            }
            self->setStatusMessage(res.message, QStringLiteral("success"));
            self->loadSubjectMetadata(subject, 0);
        });
    });
}

void SchemaRegistryPane::runCompatibilityCheck() {
    if (activeSubject_.isEmpty())
        return;
    const QString candidate = compatEditor_->toPlainText().trimmed();
    if (candidate.isEmpty()) {
        setCompatBanner(CompatBannerState::Error,
                        quesail::trText(QStringLiteral("待检测 Schema 内容不能为空")));
        return;
    }

    const QString schemaType = schemaTypeSelect_->currentData().toString();
    const QString targetVersion = compatTargetSelect_->currentData().toString();
    busy_ = true;
    updateActionStates();
    setStatusMessage(quesail::trText(QStringLiteral("正在检测兼容性")), QStringLiteral("muted"));

    const quesail::ConnectionProfile profileCopy = profile_;
    const QString subject = activeSubject_;

    QPointer<SchemaRegistryPane> self(this);
    runAsyncTask(this, [self, profileCopy, subject, schemaType, candidate, targetVersion]() {
        const quesail::SchemaCompatibilityResult res = quesail::checkSchemaCompatibility(
            profileCopy, subject, schemaType, candidate, targetVersion);
        postToGui(self, [self, res]() {
            if (!self)
                return;
            self->busy_ = false;
            self->updateActionStates();
            if (!res.ok) {
                self->setCompatBanner(CompatBannerState::Error, res.error);
                self->setStatusMessage(res.error, QStringLiteral("error"));
                return;
            }
            if (res.compatible) {
                self->setCompatBanner(CompatBannerState::Compatible,
                                      quesail::trText(QStringLiteral("兼容性检测通过：与目标版本兼容")),
                                      res.messages);
                self->setStatusMessage(quesail::trText(QStringLiteral("兼容性检测通过")),
                                       QStringLiteral("success"));
            } else {
                self->setCompatBanner(CompatBannerState::Incompatible,
                                      quesail::trText(QStringLiteral("兼容性检测未通过：存在不兼容变更")),
                                      res.messages);
                self->setStatusMessage(quesail::trText(QStringLiteral("存在不兼容变更")),
                                       QStringLiteral("error"));
            }
        });
    });
}

QJsonObject SchemaRegistryPane::sessionState() const {
    QJsonObject state;
    state.insert(QStringLiteral("kind"), QStringLiteral("schema_registry"));
    state.insert(QStringLiteral("profileId"), profileId);
    state.insert(QStringLiteral("subject"), activeSubject_);
    state.insert(QStringLiteral("version"), activeVersion_);
    state.insert(QStringLiteral("compareVersion"), compareVersion_);
    return state;
}
