#include "query_pane.hpp"
#include "data_pane.hpp"
#include "grid_column_freeze.hpp"
#include "grid_fk_peek.hpp"
#include "grid_selection_stats.hpp"
#include "result_pivot_dialog.hpp"
#include "query_result_profile_controller.hpp"
#include "read_only_guard_dialog.hpp"
#include "result_diff_dialog.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/result_filter.hpp"
#include "theme_style.hpp"
#include <QDateTime>
#include <QAbstractButton>
#include <QClipboard>
#include <QEvent>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QStyle>
#include <QTextBlock>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>
#include <utility>

namespace {

constexpr int kMaxResultTabTitleLength = 48;

QString clampResultTabTitle(QString name) {
    name = name.trimmed();
    if (name.size() > kMaxResultTabTitleLength) {
        int len = kMaxResultTabTitleLength;
        if (len > 0 && name.at(len - 1).isHighSurrogate())
            --len;
        name = name.left(len).trimmed();
    }
    return name;
}

QString stripLeadingSqlCommentsRaw(const QString &sql) {
    const int n = sql.size();
    int i = 0;
    while (i < n) {
        while (i < n && sql.at(i).isSpace())
            ++i;
        if (i + 1 < n && sql.at(i) == QLatin1Char('-') && sql.at(i + 1) == QLatin1Char('-')) {
            i += 2;
            while (i < n && sql.at(i) != QLatin1Char('\n'))
                ++i;
            continue;
        }
        if (i < n && sql.at(i) == QLatin1Char('#')) {
            ++i;
            while (i < n && sql.at(i) != QLatin1Char('\n'))
                ++i;
            continue;
        }
        if (i + 1 < n && sql.at(i) == QLatin1Char('/') && sql.at(i + 1) == QLatin1Char('*')) {
            const int closeIdx = sql.indexOf(QLatin1String("*/"), i + 2);
            i = closeIdx >= 0 ? (closeIdx + 2) : n;
            continue;
        }
        break;
    }
    return sql.mid(i).trimmed();
}

QString stripLeadingSqlCommentsForPreview(const QString &sql) {
    const QString body = stripLeadingSqlCommentsRaw(sql).simplified();
    return body.isEmpty() ? sql.simplified() : body;
}

QString formatSqlToolTipPreview(const QString &sql, int startLine, bool isPinned) {
    QString header;
    if (startLine > 0 && isPinned)
        header = quesail::trText(QStringLiteral("快照 · 第 %1 行")).arg(startLine);
    else if (startLine > 0)
        header = quesail::trText(QStringLiteral("第 %1 行")).arg(startLine);
    else
        header = quesail::trText(QStringLiteral("SQL 快照"));

    QStringList lines;
    for (const QString &raw : sql.split(QLatin1Char('\n'))) {
        const QString trimmed = raw.trimmed();
        if (!trimmed.isEmpty())
            lines.append(raw.trimmed());
        if (lines.size() >= 6)
            break;
    }
    QString body = lines.join(QLatin1Char('\n'));
    const int totalNonEmpty = [&sql] {
        int c = 0;
        for (const QString &raw : sql.split(QLatin1Char('\n'))) {
            if (!raw.trimmed().isEmpty())
                ++c;
        }
        return c;
    }();
    constexpr int kMaxPreviewChars = 320;
    bool truncated = totalNonEmpty > lines.size();
    if (body.size() > kMaxPreviewChars) {
        int len = kMaxPreviewChars;
        if (len > 0 && body.at(len - 1).isHighSurrogate())
            --len;
        body = body.left(len).trimmed();
        truncated = true;
    }
    if (truncated && !body.isEmpty())
        body += QStringLiteral(" …");
    return body.isEmpty() ? header : (header + QLatin1Char('\n') + body);
}

class SqlOriginPreviewButton final : public QAbstractButton {
public:
    explicit SqlOriginPreviewButton(QWidget *parent = nullptr) : QAbstractButton(parent) {
        setObjectName(QStringLiteral("resultSqlPreview"));
        setProperty("i18nSkip", true);
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        setFixedHeight(22);
        QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        const qreal basePt = font().pointSizeF();
        if (basePt > 0.0)
            mono.setPointSizeF(qMax<qreal>(10.0, basePt - 0.5));
        setFont(mono);
        setAttribute(Qt::WA_Hover, true);
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const auto &c = quesail::activeThemeSpec().colors;
        if (underMouse() || hasFocus()) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(c.bgHover));
            p.drawRoundedRect(rect().adjusted(0, 1, 0, -1), 4, 4);
        }
        p.setPen(QColor(underMouse() ? c.textPrimary : c.textSecondary));
        p.setFont(font());
        const QRect textRect = rect().adjusted(6, 0, -6, 0);
        const QString elided = p.fontMetrics().elidedText(text(), Qt::ElideRight, qMax(0, textRect.width()));
        p.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, elided);
    }
};

class ResultSqlOriginBarWidget final : public QWidget {
public:
    explicit ResultSqlOriginBarWidget(QWidget *parent = nullptr) : QWidget(parent) {
        setObjectName(QStringLiteral("resultSqlOriginBar"));
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    }

    QToolButton *linePill = nullptr;
    SqlOriginPreviewButton *previewBtn = nullptr;
    QToolButton *locateBtn = nullptr;
    QToolButton *inspectBtn = nullptr;
    QToolButton *copyBtn = nullptr;
    QPointer<SqlReadOnlyView> drawerView;
    std::function<void()> onRefreshUi;

protected:
    void changeEvent(QEvent *ev) override {
        QWidget::changeEvent(ev);
        switch (ev->type()) {
        case QEvent::LanguageChange:
        case QEvent::StyleChange:
        case QEvent::PaletteChange:
        case QEvent::ApplicationPaletteChange:
            if (drawerView && ev->type() != QEvent::LanguageChange)
                drawerView->refreshTheme();
            if (onRefreshUi)
                onRefreshUi();
            break;
        default:
            break;
        }
    }
};

int findSqlOccurrenceInEditorText(const QString &fullText, const QString &statementSql, int &matchLen) {
    matchLen = 0;
    const QString trimmed = statementSql.trimmed();
    if (trimmed.isEmpty() || fullText.isEmpty())
        return -1;
    QStringList candidates;
    candidates.append(trimmed);
    QString noSemi = trimmed;
    while (noSemi.endsWith(QLatin1Char(';')))
        noSemi.chop(1);
    noSemi = noSemi.trimmed();
    if (!noSemi.isEmpty() && !candidates.contains(noSemi))
        candidates.append(noSemi);
    const QString stripped = stripLeadingSqlCommentsRaw(trimmed);
    if (!stripped.isEmpty() && !candidates.contains(stripped))
        candidates.append(stripped);
    QString strippedNoSemi = stripped;
    while (strippedNoSemi.endsWith(QLatin1Char(';')))
        strippedNoSemi.chop(1);
    strippedNoSemi = strippedNoSemi.trimmed();
    if (!strippedNoSemi.isEmpty() && !candidates.contains(strippedNoSemi))
        candidates.append(strippedNoSemi);
    for (const QString &cand : candidates) {
        const int pos = fullText.indexOf(cand);
        if (pos >= 0) {
            matchLen = cand.size();
            return pos;
        }
    }
    return -1;
}

class ResultTabRenameDialog final : public quesail::ui::Dialog {
public:
    ResultTabRenameDialog(const QString &currentTitle, const QString &defaultTitle,
                          bool canResetToDefault, QWidget *parent = nullptr)
        : quesail::ui::Dialog(parent), defaultTitle_(defaultTitle), canReset_(canResetToDefault) {
        setObjectName(QStringLiteral("resultTabRenameDialog"));
        setWindowTitle(quesail::trText(QStringLiteral("重命名结果标签")));
        setMinimumWidth(440);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(20, 18, 20, 16);
        root->setSpacing(14);

        auto *header = new QHBoxLayout;
        header->setSpacing(12);
        auto *iconLbl = new QLabel(this);
        iconLbl->setObjectName(QStringLiteral("resultTabRenameIcon"));
        iconLbl->setFixedSize(32, 32);
        iconLbl->setPixmap(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Edit, true).pixmap(32, 32));
        header->addWidget(iconLbl, 0, Qt::AlignTop);

        auto *titleCol = new QVBoxLayout;
        titleCol->setSpacing(2);
        auto *titleLbl = new QLabel(quesail::trText(QStringLiteral("重命名结果标签")), this);
        titleLbl->setObjectName(QStringLiteral("resultTabRenameTitle"));
        titleLbl->setTextFormat(Qt::PlainText);
        quesail::ui::applyRelativeFont(titleLbl, 3, true);
        titleCol->addWidget(titleLbl);
        auto *subtitleLbl = new QLabel(quesail::trText(QStringLiteral("自定义当前结果集标签名称，最多 48 个字符")), this);
        subtitleLbl->setObjectName(QStringLiteral("muted"));
        subtitleLbl->setTextFormat(Qt::PlainText);
        subtitleLbl->setWordWrap(true);
        titleCol->addWidget(subtitleLbl);
        header->addLayout(titleCol, 1);
        root->addLayout(header);

        auto *inputCol = new QVBoxLayout;
        inputCol->setSpacing(6);
        auto *labelRow = new QHBoxLayout;
        labelRow->setSpacing(8);
        auto *nameLbl = new QLabel(quesail::trText(QStringLiteral("标签名称")), this);
        nameLbl->setObjectName(QStringLiteral("resultTabRenameLabel"));
        nameLbl->setTextFormat(Qt::PlainText);
        labelRow->addWidget(nameLbl);
        labelRow->addStretch(1);
        counterLbl_ = new QLabel(this);
        counterLbl_->setObjectName(QStringLiteral("muted"));
        counterLbl_->setProperty("i18nSkip", true);
        counterLbl_->setTextFormat(Qt::PlainText);
        labelRow->addWidget(counterLbl_);
        inputCol->addLayout(labelRow);

        input_ = new quesail::ui::TextInput(this);
        input_->setObjectName(QStringLiteral("resultTabRenameInput"));
        input_->setMinimumHeight(34);
        input_->setMaxLength(kMaxResultTabTitleLength);
        input_->setClearButtonEnabled(true);
        input_->setPlaceholderText(quesail::trText(canReset_
            ? QStringLiteral("输入标签名称，留空将恢复默认名称")
            : QStringLiteral("输入标签名称")));
        input_->setText(currentTitle);
        inputCol->addWidget(input_);
        root->addLayout(inputCol);

        auto *footer = new QHBoxLayout;
        footer->setSpacing(8);
        if (canReset_) {
            resetBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("恢复默认")), this);
            resetBtn_->setObjectName(QStringLiteral("resultTabRenameReset"));
            resetBtn_->setAutoDefault(false);
            footer->addWidget(resetBtn_);
            connect(resetBtn_, &QPushButton::clicked, this, [this] {
                input_->setText(defaultTitle_);
                input_->selectAll();
                input_->setFocus();
            });
        }
        footer->addStretch(1);
        auto *cancelBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("取消")), this);
        cancelBtn->setObjectName(QStringLiteral("resultTabRenameCancel"));
        cancelBtn->setAutoDefault(false);
        okBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("确定")), this);
        okBtn_->setObjectName(QStringLiteral("resultTabRenameConfirm"));
        okBtn_->setProperty("primary", true);
        okBtn_->setDefault(true);
        footer->addWidget(cancelBtn);
        footer->addWidget(okBtn_);
        root->addLayout(footer);

        const auto updateState = [this] {
            const QString raw = input_->text();
            const QString trimmed = raw.trimmed();
            counterLbl_->setText(QStringLiteral("%1 / %2").arg(raw.size()).arg(kMaxResultTabTitleLength));
            if (resetBtn_)
                resetBtn_->setEnabled(trimmed != defaultTitle_);
            okBtn_->setEnabled(canReset_ || !trimmed.isEmpty());
        };
        connect(input_, &QLineEdit::textChanged, this, updateState);
        connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
        connect(okBtn_, &QPushButton::clicked, this, [this] {
            if (okBtn_->isEnabled())
                accept();
        });
        connect(input_, &QLineEdit::returnPressed, this, [this] {
            if (okBtn_->isEnabled())
                accept();
        });

        quesail::ui::applyTheme(this, quesail::activeThemeSpec());
        updateState();
        input_->selectAll();
        input_->setFocus();
    }

    QString titleText() const { return clampResultTabTitle(input_->text()); }

private:
    QString defaultTitle_;
    bool canReset_ = false;
    quesail::ui::TextInput *input_ = nullptr;
    QLabel *counterLbl_ = nullptr;
    QPushButton *resetBtn_ = nullptr;
    QPushButton *okBtn_ = nullptr;
};

} // namespace

void QueryPane::compareResults() {
    comparePageResults(activeResultPage());
}

void QueryPane::comparePageResults(QueryResultPage *preferredLeft) {
    if (!resultTabs)
        return;
    QVector<quesail::ui::ResultDiffSource> sources;
    int leftIdx = 0;
    int rightIdx = 1;
    for (int i = 0; i < resultTabs->count(); ++i) {
        auto *page = qobject_cast<QueryResultPage *>(resultTabs->widget(i));
        if (!page)
            continue;
        quesail::QueryResult snapshot;
        if (!page->initialized) {
            if (page->pendingResult)
                snapshot = *page->pendingResult;
        } else if (page->editor && page->editor->model()) {
            snapshot = page->editor->model()->exportResult();
        } else if (page->model) {
            snapshot = page->model->displayedResult();
        }
        if (snapshot.columns.isEmpty())
            continue;
        if (page == preferredLeft)
            leftIdx = sources.size();
        QString tabTitle = resultTabs->tabText(i).trimmed();
        if (tabTitle.isEmpty())
            tabTitle = quesail::trText(QStringLiteral("结果 %1")).arg(sources.size() + 1);
        sources.append({tabTitle, std::move(snapshot)});
    }
    if (sources.size() < 2) {
        summary->setText(quesail::trText(QStringLiteral("至少需要 2 个非空结果集才可进行对比（可先固定一个结果后再执行）")));
        return;
    }
    if (leftIdx == rightIdx)
        rightIdx = (leftIdx + 1) % sources.size();
    quesail::ui::ResultDiffDialog dialog(sources, leftIdx, rightIdx, this);
    dialog.exec();
}

void QueryPane::pinPageResult(QueryResultPage *page) {
    if (!page || !page->initialized || !page->grid)
        return;
    quesail::QueryResult snapshot;
    if (auto *rm = dynamic_cast<ResultModel *>(page->grid->model()))
        snapshot = rm->displayedResult();
    else if (page->editor)
        snapshot = page->editor->model()->exportResult();
    if (snapshot.columns.isEmpty())
        return;
    constexpr int maxPinnedTabs = 8;
    if (pinnedResultTabs_.size() >= maxPinnedTabs) {
        summary->setText(quesail::trText(QString("最多同时固定 %1 个结果快照，请先关闭不需要的固定结果页。")).arg(maxPinnedTabs));
        return;
    }
    auto *pinnedPage = new QueryResultPage(false, true,
                                           kind == quesail::WorkspaceTabKind::Query,
                                           kind == quesail::WorkspaceTabKind::Definition,
                                           resultTabs);
    pinnedPage->ensureInitialized();
    wireResultPage(pinnedPage);
    pinnedPage->unmaskedResult = snapshot;
    pinnedPage->statementSource = page->statementSource;
    pinnedPage->statementBegin = page->statementBegin;
    pinnedPage->statementEnd = page->statementEnd;
    pinnedPage->statementSql = page->statementSql;
    pinnedPage->statementStartLine = page->statementStartLine;
    pinnedPage->grid->setObjectName("pinnedResultTable");
    pinnedPage->grid->setProperty("quesailDialect", int(resultExportDriver));
    pinnedPage->grid->setProperty("quesailMinimalQuoting", minimalQuoting_);
    pinnedPage->model->setProperty("isPinnedSnapshot", true);
    pinnedPage->model->setShowColumnComments(showColumnComments_);
    pinnedPage->model->setTypeColorCodingEnabled(typeColorCoding_);
    pinnedPage->model->setPageSize(100);
    pinnedPage->model->setResult(std::move(snapshot));
    quesail::ui::configureResultGrid(pinnedPage->grid, [this, pinnedPage](QMenu &menu, const QModelIndex &) {
        menu.addSeparator();
        quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Close, "关闭固定结果", pinnedPage, [this, pinnedPage] {
            pinnedResultTabs_.removeAll(pinnedPage);
            const int idx = resultTabs->indexOf(pinnedPage);
            if (idx >= 0) resultTabs->removeTab(idx);
            pinnedPage->deleteLater();
            QTimer::singleShot(0, this, [this] { updateResultColumnActions(); });
        });
    });
    quesail::ui::autoFitGridColumns(pinnedPage->grid, maxGridColumnWidth_);
    hookGridSelection(pinnedPage->grid);
    pinnedPage->grid->horizontalHeader()->setSortIndicatorShown(true);
    pinnedPage->grid->horizontalHeader()->setSortIndicator(-1, Qt::AscendingOrder);
    connect(pinnedPage->grid->horizontalHeader(), &QHeaderView::sectionClicked, this, [this, pinnedPage](int column) {
        if (!pinnedPage->model || column < 0 || column >= pinnedPage->model->columnCount())
            return;
        const auto order = pinnedPage->grid->horizontalHeader()->sortIndicatorSection() == column
            ? pinnedPage->grid->horizontalHeader()->sortIndicatorOrder() : Qt::AscendingOrder;
        pinnedPage->model->setSortColumn(column, order, false);
        updatePageColumnActions(pinnedPage);
    });
    retranslatePageControls(pinnedPage);
    if (page->summaryLabel && pinnedPage->summaryLabel)
        pinnedPage->summaryLabel->setText(page->summaryLabel->text());
    const int sourceIdx = resultTabs->indexOf(page);
    const QString sourceTitle = sourceIdx >= 0 ? resultTabs->tabText(sourceIdx) : resultTabs->tabText(resultTabs->currentIndex());
    const int insertAt = resultTabs->indexOf(messages);
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    const int tabIndex = resultTabs->insertTab(insertAt >= 0 ? insertAt : resultTabs->count(),
                                             pinnedPage,
                                             quesail::trText(QStringLiteral("固定 · %1 (%2)")).arg(sourceTitle, stamp));
    pinnedResultTabs_.append(pinnedPage);
    updateResultSqlOriginBar(pinnedPage);
    updateResultTabToolTip(pinnedPage);
    resultTabs->setCurrentIndex(tabIndex);
    updateResultColumnActions();
}

void QueryPane::ensureResultSqlOriginBar(QueryResultPage *page) {
    if (!page || !page->initialized || !page->queryTab || page->sqlOriginBar)
        return;
    auto *root = qobject_cast<QVBoxLayout *>(page->layout());
    if (!root)
        return;

    auto *bar = new ResultSqlOriginBarWidget(page);
    auto *lay = new QHBoxLayout(bar);
    lay->setContentsMargins(10, 3, 10, 3);
    lay->setSpacing(6);

    auto *pill = new QToolButton(bar);
    pill->setObjectName(QStringLiteral("resultSqlLinePill"));
    pill->setCursor(Qt::PointingHandCursor);
    pill->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    pill->setIconSize(QSize(12, 12));
    pill->setAutoRaise(false);
    lay->addWidget(pill, 0, Qt::AlignVCenter);

    auto *preview = new SqlOriginPreviewButton(bar);
    lay->addWidget(preview, 1, Qt::AlignVCenter);

    auto *locateBtn = new QToolButton(bar);
    locateBtn->setObjectName(QStringLiteral("resultLocateSqlBtn"));
    locateBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    locateBtn->setIconSize(QSize(13, 13));
    locateBtn->setCursor(Qt::PointingHandCursor);
    locateBtn->setAutoRaise(true);
    lay->addWidget(locateBtn, 0, Qt::AlignVCenter);

    auto *inspectBtn = new QToolButton(bar);
    inspectBtn->setObjectName(QStringLiteral("resultInspectSqlBtn"));
    inspectBtn->setCheckable(true);
    inspectBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    inspectBtn->setIconSize(QSize(13, 13));
    inspectBtn->setCursor(Qt::PointingHandCursor);
    inspectBtn->setAutoRaise(true);
    lay->addWidget(inspectBtn, 0, Qt::AlignVCenter);

    auto *copyBtn = new QToolButton(bar);
    copyBtn->setObjectName(QStringLiteral("resultCopySqlBtn"));
    copyBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    copyBtn->setIconSize(QSize(13, 13));
    copyBtn->setCursor(Qt::PointingHandCursor);
    copyBtn->setAutoRaise(true);
    lay->addWidget(copyBtn, 0, Qt::AlignVCenter);

    auto *drawer = new QWidget(page);
    drawer->setObjectName(QStringLiteral("resultSqlOriginDrawer"));
    drawer->setFixedHeight(132);
    auto *drawerLay = new QVBoxLayout(drawer);
    drawerLay->setContentsMargins(10, 6, 10, 6);
    drawerLay->setSpacing(0);
    auto *view = new SqlReadOnlyView(drawer);
    view->setObjectName(QStringLiteral("resultOriginSqlView"));
    view->setProperty("i18nSkip", true);
    view->setReadOnly(true);
    view->setFormattingEnabled(false);
    drawerLay->addWidget(view, 1);

    bar->linePill = pill;
    bar->previewBtn = preview;
    bar->locateBtn = locateBtn;
    bar->inspectBtn = inspectBtn;
    bar->copyBtn = copyBtn;
    bar->drawerView = view;
    bar->onRefreshUi = [this, p = QPointer<QueryResultPage>(page)] {
        if (p)
            updateResultSqlOriginBar(p);
    };

    const int headerIdx = page->header ? root->indexOf(page->header) : -1;
    const int insertAt = headerIdx >= 0 ? (headerIdx + 1) : 1;
    root->insertWidget(insertAt, bar);
    root->insertWidget(insertAt + 1, drawer);
    bar->hide();
    drawer->hide();

    page->sqlOriginBar = bar;
    page->sqlOriginDrawer = drawer;

    const auto triggerLocate = [this, p = QPointer<QueryResultPage>(page)] {
        if (p)
            locateResultStatementInEditor(p, true);
    };
    connect(pill, &QToolButton::clicked, this, triggerLocate);
    connect(preview, &QAbstractButton::clicked, this, triggerLocate);
    connect(locateBtn, &QToolButton::clicked, this, triggerLocate);
    connect(inspectBtn, &QToolButton::toggled, this, [this, p = QPointer<QueryResultPage>(page)](bool checked) {
        if (!p || !p->sqlOriginDrawer)
            return;
        if (checked && p->sqlOriginBar) {
            auto *b = static_cast<ResultSqlOriginBarWidget *>(p->sqlOriginBar);
            if (b->drawerView) {
                const auto drv = statementDriver_ != quesail::DatabaseKind::Unknown
                    ? statementDriver_ : resultExportDriver;
                b->drawerView->setDatabaseKind(drv);
                if (b->drawerView->sourceSql() != p->statementSql)
                    b->drawerView->setSourceSql(p->statementSql);
            }
        }
        p->sqlOriginDrawer->setVisible(checked);
    });
    connect(copyBtn, &QToolButton::clicked, this, [this, p = QPointer<QueryResultPage>(page)] {
        if (!p || p->statementSql.isEmpty())
            return;
        QGuiApplication::clipboard()->setText(p->statementSql);
        emit statusRequested(quesail::trText(QStringLiteral("已复制该结果对应的 SQL 语句")));
    });
}

void QueryPane::updateResultTabToolTip(QueryResultPage *page) {
    if (!page || !resultTabs)
        return;
    const int idx = resultTabs->indexOf(page);
    if (idx < 0)
        return;
    if (page->statementSql.trimmed().isEmpty()) {
        resultTabs->setTabToolTip(idx, QString{});
        return;
    }
    resultTabs->setTabToolTip(idx, formatSqlToolTipPreview(page->statementSql, page->statementStartLine, page->isPinned));
}

void QueryPane::updateResultSqlOriginBar(QueryResultPage *page) {
    updateResultTabToolTip(page);
    if (!page || !page->initialized || !page->queryTab)
        return;
    if (!page->sqlOriginBar) {
        if (page->statementSql.trimmed().isEmpty())
            return;
        ensureResultSqlOriginBar(page);
    }
    auto *bar = static_cast<ResultSqlOriginBarWidget *>(page->sqlOriginBar);
    if (!bar)
        return;
    if (page->statementSql.trimmed().isEmpty()) {
        bar->hide();
        if (page->sqlOriginDrawer)
            page->sqlOriginDrawer->hide();
        if (bar->inspectBtn) {
            const QSignalBlocker block(bar->inspectBtn);
            bar->inspectBtn->setChecked(false);
        }
        return;
    }

    const bool stale = !editor || !editor->document()
        || page->statementSource.document != editor->document()
        || page->statementSource.revision != editor->document()->revision();
    const auto &colors = quesail::activeThemeSpec().colors;
    const QColor secFg(colors.textSecondary);
    const QColor accentFg(colors.accentText);
    using Icon = quesail::ui::QuickActionIcon;

    if (bar->linePill) {
        const QString pillText = page->statementStartLine > 0
            ? (page->isPinned
                ? quesail::trText(QStringLiteral("快照 · 第 %1 行")).arg(page->statementStartLine)
                : quesail::trText(QStringLiteral("第 %1 行")).arg(page->statementStartLine))
            : quesail::trText(QStringLiteral("SQL 快照"));
        bar->linePill->setText(pillText);
        bar->linePill->setIcon(quesail::ui::quickActionIcon(Icon::Locate, false, stale ? secFg : accentFg));
        if (bar->linePill->property("sqlOriginStale").toBool() != stale) {
            bar->linePill->setProperty("sqlOriginStale", stale);
            bar->linePill->style()->unpolish(bar->linePill);
            bar->linePill->style()->polish(bar->linePill);
        }
        bar->linePill->setToolTip(quesail::trText(stale
            ? QStringLiteral("编辑器内容已变更，点击按语句内容查找定位")
            : QStringLiteral("点击定位并居中显示该结果对应的 SQL 语句")));
    }
    if (bar->previewBtn) {
        bar->previewBtn->setText(stripLeadingSqlCommentsForPreview(page->statementSql));
        QString tip = page->statementSql.trimmed();
        if (tip.size() > 1200) {
            int len = 1200;
            if (len > 0 && tip.at(len - 1).isHighSurrogate())
                --len;
            tip = tip.left(len).trimmed() + QStringLiteral(" …");
        }
        bar->previewBtn->setToolTip(tip);
        bar->previewBtn->update();
    }
    if (bar->locateBtn) {
        bar->locateBtn->setText(quesail::trText(QStringLiteral("定位 SQL")));
        bar->locateBtn->setIcon(quesail::ui::quickActionIcon(Icon::Locate, false, secFg));
        bar->locateBtn->setToolTip(quesail::trText(QStringLiteral("在上方编辑器中选中并居中显示对应的 SQL 语句")));
    }
    if (bar->inspectBtn) {
        bar->inspectBtn->setText(quesail::trText(QStringLiteral("查看 SQL")));
        bar->inspectBtn->setIcon(quesail::ui::quickActionIcon(Icon::Document, false,
            bar->inspectBtn->isChecked() ? accentFg : secFg));
        bar->inspectBtn->setToolTip(quesail::trText(QStringLiteral("展开或收起执行时捕获的完整 SQL 快照")));
    }
    if (bar->copyBtn) {
        bar->copyBtn->setText(quesail::trText(QStringLiteral("复制 SQL")));
        bar->copyBtn->setIcon(quesail::ui::quickActionIcon(Icon::Copy, false, secFg));
        bar->copyBtn->setToolTip(quesail::trText(QStringLiteral("复制该结果对应的完整 SQL 语句")));
    }
    if (bar->drawerView) {
        const auto drv = statementDriver_ != quesail::DatabaseKind::Unknown
            ? statementDriver_ : resultExportDriver;
        bar->drawerView->setDatabaseKind(drv);
        if (bar->drawerView->sourceSql() != page->statementSql)
            bar->drawerView->setSourceSql(page->statementSql);
    }
    bar->setVisible(true);
}

void QueryPane::bindResultStatementSource(QueryResultPage *page, const quesail::QueryOutcome &outcome,
                                          const quesail::QueryResult &result, int resultIndex,
                                          bool primaryOnly, const QueryMessageSource &source) {
    if (!page)
        return;
    page->statementSource = {};
    page->statementBegin = 0;
    page->statementEnd = 0;
    page->statementSql.clear();
    page->statementStartLine = 0;
    if (kind != quesail::WorkspaceTabKind::Query)
        return;
    const int targetIdx = result.statementIndex >= 0 ? result.statementIndex : resultIndex;
    auto it = std::find_if(outcome.statementTrace.cbegin(), outcome.statementTrace.cend(),
                           [targetIdx](const auto &t) { return t.index == targetIdx; });
    if (it == outcome.statementTrace.cend() && primaryOnly && outcome.statementTrace.size() == 1)
        it = outcome.statementTrace.cbegin();
    if (source.document) {
        if (it != outcome.statementTrace.cend() && it->end > it->begin) {
            page->statementSource = source;
            page->statementBegin = it->begin;
            page->statementEnd = it->end;
        } else if (outcome.statementTrace.isEmpty() && source.length > 0) {
            page->statementSource = source;
            page->statementBegin = 0;
            page->statementEnd = source.length;
        }
    }
    if (it != outcome.statementTrace.cend() && !it->sql.trimmed().isEmpty()) {
        page->statementSql = it->sql.trimmed();
    } else if (targetIdx >= 0 && targetIdx < outcome.statements.size() && !outcome.statements.at(targetIdx).trimmed().isEmpty()) {
        page->statementSql = outcome.statements.at(targetIdx).trimmed();
    } else if (editor && source.document == editor->document() && source.revision == editor->document()->revision()
               && page->statementEnd > page->statementBegin) {
        const QString fullText = editor->toPlainText();
        const int startPos = source.start + page->statementBegin;
        const int len = page->statementEnd - page->statementBegin;
        if (startPos >= 0 && startPos + len <= fullText.size())
            page->statementSql = fullText.mid(startPos, len).trimmed();
    } else if (page->dataSource && !page->dataSource->sourceSql.trimmed().isEmpty()) {
        page->statementSql = page->dataSource->sourceSql.trimmed();
    } else if (page->pendingDataSource && !page->pendingDataSource->sourceSql.trimmed().isEmpty()) {
        page->statementSql = page->pendingDataSource->sourceSql.trimmed();
    }
    if (source.document && page->statementEnd > page->statementBegin) {
        const int startPos = source.start + page->statementBegin;
        if (startPos >= 0 && startPos < source.document->characterCount())
            page->statementStartLine = source.document->findBlock(startPos).blockNumber() + 1;
    }
    if (page->initialized)
        updateResultSqlOriginBar(page);
    QTimer::singleShot(0, this, [this, p = QPointer<QueryResultPage>(page)] {
        if (p)
            updateResultTabToolTip(p);
    });
}

bool QueryPane::locateResultStatementInEditor(QueryResultPage *page, bool unmaximizeIfNeeded) {
    if (kind != quesail::WorkspaceTabKind::Query || !page || !editor ||
        editor->largeDocument() || !scriptReady())
        return false;
    if (unmaximizeIfNeeded && resultPanelMaximized)
        setResultPanelMaximized(false);
    auto *doc = editor->document();
    if (!doc)
        return false;
    if (page->statementSource.document == doc && page->statementSource.revision == doc->revision()) {
        const int start = page->statementSource.start + page->statementBegin;
        const int end = page->statementSource.start + page->statementEnd;
        if (start >= 0 && end > start && start < doc->characterCount() && end <= doc->characterCount()) {
            editor->centerRangeInViewport(start, qMin(end, doc->characterCount() - 1), true);
            if (unmaximizeIfNeeded)
                editor->setFocus();
            return true;
        }
    }
    if (unmaximizeIfNeeded && !page->statementSql.trimmed().isEmpty()) {
        int matchLen = 0;
        const int pos = findSqlOccurrenceInEditorText(editor->toPlainText(), page->statementSql, matchLen);
        if (pos >= 0 && matchLen > 0) {
            editor->centerRangeInViewport(pos, qMin(pos + matchLen, doc->characterCount() - 1), true);
            editor->setFocus();
            return true;
        }
        ensureResultSqlOriginBar(page);
        if (auto *bar = static_cast<ResultSqlOriginBarWidget *>(page->sqlOriginBar); bar && bar->inspectBtn)
            bar->inspectBtn->setChecked(true);
        emit statusRequested(quesail::trText(QStringLiteral("编辑器中未找到对应语句，已展开执行时的 SQL 快照")));
    }
    return false;
}

void QueryPane::locateResultTabStatement(int index) {
    if (!resultTabs || index < 0 || index >= resultTabs->count())
        return;
    auto *page = qobject_cast<QueryResultPage *>(resultTabs->widget(index));
    if (!page)
        return;
    if (page->initialized && page->queryTab)
        updateResultSqlOriginBar(page);
    locateResultStatementInEditor(page, false);
}

void QueryPane::renameResultTab(int index) {
    if (index < 0 || index >= resultTabs->count())
        return;
    QWidget *widget = resultTabs->widget(index);
    if (!widget || widget == messages || widget == analysis || widget == astView ||
        widget == generatedSqlPage_ || widget == planView || widget == chartView)
        return;
    auto *resultPage = qobject_cast<QueryResultPage *>(widget);
    if (widget != primaryPage_ && !pinnedResultTabs_.contains(widget) && !resultPage)
        return;
    QString defaultTitle;
    bool canResetToDefault = false;
    if (widget == primaryPage_) {
        canResetToDefault = true;
        defaultTitle = (primaryPage_ && !primaryPage_->unmaskedResult.title.isEmpty())
            ? primaryPage_->unmaskedResult.title
            : quesail::trText(QStringLiteral("结果 %1")).arg(1);
    } else if (resultPage && !resultPage->isPinned) {
        canResetToDefault = true;
        int ordinal = 0;
        for (int i = 0; i <= index; ++i) {
            if (auto *rp = qobject_cast<QueryResultPage *>(resultTabs->widget(i)); rp && !rp->isPinned)
                ++ordinal;
        }
        const QString resTitle = !resultPage->unmaskedResult.title.isEmpty()
            ? resultPage->unmaskedResult.title
            : (resultPage->pendingResult ? resultPage->pendingResult->title : QString{});
        defaultTitle = !resTitle.isEmpty()
            ? resTitle
            : quesail::trText(QStringLiteral("结果 %1")).arg(qMax(1, ordinal));
    }
    ResultTabRenameDialog dialog(resultTabs->tabText(index), defaultTitle, canResetToDefault, this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    const QString name = dialog.titleText();
    if (widget == primaryPage_) {
        customPrimaryResultTitle_ = (name.isEmpty() || name == defaultTitle) ? QString{} : name;
        resultTabs->setTabText(index, !name.isEmpty() ? name : defaultTitle);
    } else if (canResetToDefault) {
        resultTabs->setTabText(index, !name.isEmpty() ? name : defaultTitle);
    } else if (!name.isEmpty()) {
        resultTabs->setTabText(index, name);
    }
    relayoutResultTabBar();
}

void QueryPane::updateResultSearchHighlight(QueryResultPage *page) {
    if (!page)
        page = activeResultPage();
    if (!page || !page->searchCount)
        return;
    auto* grid = page->grid;
    auto* rm = grid ? dynamic_cast<ResultModel*>(grid->model()) : nullptr;
    auto* dm = grid ? dynamic_cast<DataGridModel*>(grid->model()) : nullptr;
    const QString query = page->searchInput ? page->searchInput->text() : QString{};
    if (!rm && !dm) {
        page->searchCount->setText(quesail::trText(QStringLiteral("0 匹配")));
        if (page->searchPrevBtn) page->searchPrevBtn->setEnabled(false);
        if (page->searchNextBtn) page->searchNextBtn->setEnabled(false);
        return;
    }
    if (rm) rm->setSearchHighlight(query, false);
    else dm->setSearchHighlight(query, false);
    const auto& matches = rm ? rm->searchMatches() : dm->searchMatches();
    const int curIdx = rm ? rm->currentSearchMatchIndex() : dm->currentSearchMatchIndex();
    if (matches.isEmpty()) {
        page->searchCount->setText(quesail::trText(query.isEmpty() ? QStringLiteral("0 匹配") : QStringLiteral("无匹配")));
        if (page->searchPrevBtn) page->searchPrevBtn->setEnabled(false);
        if (page->searchNextBtn) page->searchNextBtn->setEnabled(false);
        return;
    }
    page->searchCount->setText(QStringLiteral("%1 / %2").arg(curIdx + 1).arg(matches.size()));
    if (page->searchPrevBtn) page->searchPrevBtn->setEnabled(true);
    if (page->searchNextBtn) page->searchNextBtn->setEnabled(true);
    if (curIdx >= 0 && curIdx < matches.size()) {
        const auto m = matches.at(curIdx);
        const QModelIndex idx = grid->model()->index(m.row, m.column);
        if (idx.isValid()) {
            grid->setCurrentIndex(idx);
            grid->scrollTo(idx, QAbstractItemView::PositionAtCenter);
        }
    }
}

void QueryPane::stepResultSearchMatch(int delta, QueryResultPage *page) {
    if (!page)
        page = activeResultPage();
    if (!page)
        return;
    auto* grid = page->grid;
    auto* rm = grid ? dynamic_cast<ResultModel*>(grid->model()) : nullptr;
    auto* dm = grid ? dynamic_cast<DataGridModel*>(grid->model()) : nullptr;
    if ((!rm && !dm) || !page->searchCount)
        return;
    const auto next = rm ? rm->navigateSearchMatch(delta) : dm->navigateSearchMatch(delta);
    if (!next)
        return;
    const auto& matches = rm ? rm->searchMatches() : dm->searchMatches();
    const int curIdx = rm ? rm->currentSearchMatchIndex() : dm->currentSearchMatchIndex();
    page->searchCount->setText(QStringLiteral("%1 / %2").arg(curIdx + 1).arg(matches.size()));
    const QModelIndex idx = grid->model()->index(next->row, next->column);
    if (idx.isValid()) {
        grid->setCurrentIndex(idx);
        grid->scrollTo(idx, QAbstractItemView::PositionAtCenter);
    }
}

void QueryPane::hookGridSelection(QTableView *grid) {
    if (!grid || !grid->selectionModel())
        return;
    quesail::ui::ensureGridColumnFreeze(grid);
    quesail::ui::installSmartCellHoverPreview(grid);
    if (auto *page = pageForGrid(grid)) {
        if (page->selectionSummary)
            quesail::ui::installSelectionStatsCopyMenu(grid, page->selectionSummary, 50000);
        if (page->header && page->header->layout() &&
            !page->header->findChild<QToolButton *>(QStringLiteral("queryResultPivot"))) {
            auto *pivotBtn = new quesail::ui::Button(
                quesail::trText(QStringLiteral("透视聚合")),
                QStringLiteral("queryResultPivot"),
                quesail::ui::QuickActionIcon::Bi,
                page->header);
            pivotBtn->setToolTip(quesail::trText(QStringLiteral("对当前结果集进行一键透视/分组聚合与图表分析")));
            page->header->layout()->addWidget(pivotBtn);
            connect(pivotBtn, &QToolButton::clicked, this, [this, p = QPointer<QueryResultPage>(page)] {
                if (!p || !p->model)
                    return;
                const quesail::QueryResult snapshot = p->model->result();
                if (snapshot.columns.isEmpty())
                    return;
                quesail::ui::openResultPivotDialog(
                    this,
                    snapshot,
                    p->titleLabel ? p->titleLabel->text() : QString(),
                    p->dataSource.has_value() ? p->dataSource->object : QString());
            });
        }
        quesail::ui::attachQueryResultPageProfiler(this, page);
        quesail::ui::GridFkPeekController::attach(grid, {
            [this, p = QPointer<QueryResultPage>(page)](int col, const QVariant &val) -> std::optional<quesail::FkJumpTarget> {
                if (!p || !p->model || col < 0 || col >= p->model->columnCount() || !editor)
                    return std::nullopt;
                const QString colName = p->model->headerData(col, Qt::Horizontal, Qt::UserRole).toString();
                const QString tableHint = p->dataSource.has_value() ? p->dataSource->object : QString();
                return quesail::ui::resolveQueryResultForeignKey(
                    editor->compilerMetadataSnapshot(),
                    database,
                    schema,
                    tableHint,
                    p->statementSql,
                    colName,
                    val,
                    resultExportDriver);
            },
            [this]() -> std::optional<quesail::ConnectionProfile> {
                if (const auto b = quesail::ui::queryPaneFkPeekBackend(this); b && b->profileProvider)
                    return b->profileProvider();
                return std::nullopt;
            },
            [this](const quesail::FkJumpTarget &target, const QVariant &val,
                   quesail::ui::FkInlinePreviewPopup::FetchDoneCallback done) {
                if (const auto b = quesail::ui::queryPaneFkPeekBackend(this); b && b->fetchRow) {
                    b->fetchRow(target, val, std::move(done));
                    return;
                }
                if (done) done({}, {});
            },
            [this](const quesail::FkJumpTarget &t, const QVariant &val) {
                if (const auto b = quesail::ui::queryPaneFkPeekBackend(this); b && b->openInNewTab) {
                    b->openInNewTab(t, val);
                    return;
                }
                if (editor)
                    emit editor->objectNavigationRequested(t.targetSchema, t.targetTable, false, QStringLiteral("table"));
            },
        });
    }
    auto *sel = grid->selectionModel();
    if (!sel || sel->property("_quesailSelectionHooked").toBool())
        return;
    sel->setProperty("_quesailSelectionHooked", true);
    quesail::ui::bindReadOnlyGridGuardForQueryPane(grid, this);
    connect(sel, &QItemSelectionModel::selectionChanged, this,
            [this, g = QPointer<QTableView>(grid)](const QItemSelection &, const QItemSelection &) {
                if (g) updateSelectionInspector(g);
            });
    connect(sel, &QItemSelectionModel::currentChanged, this,
            [this, g = QPointer<QTableView>(grid)](const QModelIndex &, const QModelIndex &) {
                if (g) updateSelectionInspector(g);
            });
}

void QueryPane::applyDeferredResultSources(const QVector<std::optional<quesail::QueryDataSource>> &sources,
                                           const std::optional<quesail::QueryDataSource> &primarySource) {
    if (executing || kind != quesail::WorkspaceTabKind::Query || sessionContextChanged ||
        hasResultEdits() || committingResultEdits()) {
        return;
    }
    const auto pages = resultPages();
    for (int idx = 0; idx < int(pages.size()); ++idx) {
        auto *page = pages.at(idx);
        if (!page)
            continue;
        std::optional<quesail::QueryDataSource> ds;
        if (idx < int(sources.size()))
            ds = sources.at(idx);
        else if (idx == 0 && sources.isEmpty())
            ds = primarySource;
        if (!ds && !page->statementSql.trimmed().isEmpty()) {
            for (const auto &cand : sources) {
                if (cand && cand->sourceSql == page->statementSql) {
                    ds = cand;
                    break;
                }
            }
        }
        if (!ds)
            continue;
        if (!page->initialized) {
            page->pendingDataSource = ds;
            continue;
        }
        if (page->editor || page->refreshingAfterCommit)
            continue;
        page->dataSource = ds;
        const bool masked = page->piiMaskBtn && page->piiMaskBtn->isChecked() &&
            piiMaskConfig_.enabled && !analysisOutcome_.explained;
        if (ds->editableSnapshot && resultTabs->currentWidget() == page && !masked) {
            const QPointer<QWidget> guardedPage(page);
            const bool prevUpdates = page->updatesEnabled();
            const QModelIndex savedCur = page->grid ? page->grid->currentIndex() : QModelIndex{};
            const int savedV = page->grid && page->grid->verticalScrollBar() ? page->grid->verticalScrollBar()->value() : 0;
            const int savedH = page->grid && page->grid->horizontalScrollBar() ? page->grid->horizontalScrollBar()->value() : 0;
            page->setUpdatesEnabled(false);
            const auto restore = qScopeGuard([guardedPage, prevUpdates] {
                if (guardedPage) guardedPage->setUpdatesEnabled(prevUpdates);
            });
            emit autoEditResultRequested(*page->dataSource, page);
            if (page->grid) {
                if (savedCur.isValid() && page->grid->model() &&
                    savedCur.row() < page->grid->model()->rowCount() &&
                    savedCur.column() < page->grid->model()->columnCount()) {
                    page->grid->setCurrentIndex(page->grid->model()->index(savedCur.row(), savedCur.column()));
                }
                if (auto *vb = page->grid->verticalScrollBar()) vb->setValue(savedV);
                if (auto *hb = page->grid->horizontalScrollBar()) hb->setValue(savedH);
            }
        }
    }
    updateResultColumnActions();
}

