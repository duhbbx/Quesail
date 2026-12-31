#include "db_monitor_pane.hpp"
#include "lineage_plan_pane.hpp"
#include "background_job.hpp"
#include "quesail/i18n.hpp"
#include "quesail/mariadb_ops.hpp"
#include "components.hpp"
#include "search_highlights.hpp"
#include "message_dialog.hpp"

#include <QAbstractTableModel>
#include <QAction>
#include <QApplication>
#include <QBrush>
#include <QClipboard>
#include <QColor>
#include <QDateTime>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTableView>
#include <QThread>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

#include <algorithm>
#include <memory>
#include <stdexcept>

namespace {

constexpr int kMaxCellDisplayChars = 200;
constexpr int kMaxTooltipChars = 1024;
constexpr int kMaxSqlPreviewChars = 65536;
constexpr int kMaxSparklinePoints = 60;

QString elideText(const QString &text, int maxChars) {
    QString single = text;
    single.replace(QLatin1Char('\r'), QLatin1Char(' '));
    single.replace(QLatin1Char('\n'), QLatin1Char(' '));
    single = single.simplified();
    if (single.size() <= maxChars)
        return single;
    return single.left(maxChars) + QStringLiteral("…");
}

QString boundPreviewText(const QString &text) {
    if (text.size() <= kMaxSqlPreviewChars)
        return text;
    return quesail::trText(QStringLiteral("%1\n-- [内容已截断]")).arg(text.left(kMaxSqlPreviewChars));
}

bool sessionLooksRunning(const quesail::DbSessionInfo &s) {
    const QString cmd = s.command.trimmed().toLower();
    const QString state = s.state.trimmed().toLower();
    if (state == QLatin1String("active") || state == QLatin1String("running"))
        return true;
    if (cmd == QLatin1String("sleep") || cmd == QLatin1String("sleeping") ||
        cmd == QLatin1String("daemon") || state == QLatin1String("idle") ||
        state == QLatin1String("inactive")) {
        return false;
    }
    return !s.sqlText.trimmed().isEmpty();
}

QPlainTextEdit *createSqlPreview(const char *objectName, QWidget *parent = nullptr) {
    auto *edit = new QPlainTextEdit(parent);
    edit->setObjectName(QString::fromLatin1(objectName));
    edit->setReadOnly(true);
    edit->setProperty("sqlTextViewport", true);
    edit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    edit->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    return edit;
}

QString formatDuration(qint64 ms) {
    if (ms < 1000)
        return QStringLiteral("%1 ms").arg(ms);
    if (ms < 60000)
        return QStringLiteral("%1 s").arg(QString::number(static_cast<double>(ms) / 1000.0, 'f', 2));
    const qint64 sec = ms / 1000;
    const qint64 min = sec / 60;
    const qint64 rem = sec % 60;
    return QStringLiteral("%1m %2s").arg(min).arg(rem);
}

QFrame *makeKpiCard(const QString &title, QLabel **valueLabelOut, QLabel **subLabelOut, QWidget *parent) {
    auto *card = new QFrame(parent);
    quesail::ui::styleCardPanel(card);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(12, 9, 12, 9);
    layout->setSpacing(3);

    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());

    auto *titleLabel = new QLabel(title, card);
    titleLabel->setTextFormat(Qt::PlainText);
    titleLabel->setStyleSheet(QStringLiteral("QLabel { color:%1; font-size:11px; font-weight:600; border:0; background:transparent; }")
                                  .arg(p.textSecondary));

    auto *valueLabel = new QLabel(QStringLiteral("--"), card);
    valueLabel->setTextFormat(Qt::PlainText);
    valueLabel->setStyleSheet(QStringLiteral("QLabel { color:%1; font-size:20px; font-weight:700; border:0; background:transparent; }")
                                  .arg(p.textPrimary));

    auto *subLabel = new QLabel(QStringLiteral("等待采样"), card);
    subLabel->setTextFormat(Qt::PlainText);
    subLabel->setStyleSheet(QStringLiteral("QLabel { color:%1; font-size:11px; border:0; background:transparent; }")
                                .arg(p.textMuted));

    layout->addWidget(titleLabel);
    layout->addWidget(valueLabel);
    layout->addWidget(subLabel);

    *valueLabelOut = valueLabel;
    *subLabelOut = subLabel;
    return card;
}

} // namespace

class DbMonitorPane::SessionTableModel final : public QAbstractTableModel {
public:
    explicit SessionTableModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setSessions(const QVector<quesail::DbSessionInfo> &sessions) {
        beginResetModel();
        all_ = sessions;
        rebuildFilter();
        endResetModel();
    }

    void setFilter(const QString &text, bool onlyRunning) {
        const QString trimmed = text.trimmed();
        if (filterText_ == trimmed && onlyRunning_ == onlyRunning)
            return;
        beginResetModel();
        filterText_ = trimmed;
        onlyRunning_ = onlyRunning;
        rebuildFilter();
        endResetModel();
    }

    const quesail::DbSessionInfo *sessionAt(int row) const {
        if (row < 0 || row >= visible_.size())
            return nullptr;
        return &all_[visible_[row]];
    }

    int totalCount() const { return all_.size(); }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : visible_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 10;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("会话 ID"));
        case 1: return quesail::trText(QStringLiteral("用户"));
        case 2: return quesail::trText(QStringLiteral("主机"));
        case 3: return quesail::trText(QStringLiteral("数据库"));
        case 4: return quesail::trText(QStringLiteral("命令"));
        case 5: return quesail::trText(QStringLiteral("状态"));
        case 6: return quesail::trText(QStringLiteral("耗时"));
        case 7: return quesail::trText(QStringLiteral("等待事件"));
        case 8: return quesail::trText(QStringLiteral("阻塞源"));
        case 9: return quesail::trText(QStringLiteral("SQL 摘要"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= visible_.size())
            return {};
        const auto &s = all_[visible_[index.row()]];

        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0: return s.sessionId;
            case 1: return s.user;
            case 2: return s.host;
            case 3: return s.database;
            case 4: return s.command;
            case 5: return s.state;
            case 6: return formatDuration(s.durationMs);
            case 7: return s.waitEvent;
            case 8: return s.blockingSessionId;
            case 9: return elideText(s.sqlText, kMaxCellDisplayChars);
            default: return {};
            }
        }
        if (role == Qt::ToolTipRole) {
            if (index.column() == 9 && !s.sqlText.isEmpty())
                return s.sqlText.left(kMaxTooltipChars);
            if (!s.blockingSessionId.isEmpty())
                return quesail::trText(QStringLiteral("被会话 %1 阻塞")).arg(s.blockingSessionId);
        }
        if (role == Qt::TextAlignmentRole && index.column() == 6)
            return QVariant(Qt::AlignRight | Qt::AlignVCenter);
        if (role == Qt::ForegroundRole && !s.blockingSessionId.isEmpty()) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            return QBrush(QColor(p.danger));
        }
        if (role == Qt::BackgroundRole && !s.blockingSessionId.isEmpty()) {
            const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
            return QBrush(QColor(p.badgeProdBg));
        }
        return {};
    }

private:
    void rebuildFilter() {
        visible_.clear();
        for (int i = 0; i < all_.size(); ++i) {
            const auto &s = all_[i];
            if (onlyRunning_ && !sessionLooksRunning(s))
                continue;
            if (!filterText_.isEmpty()) {
                const bool matched =
                    s.sessionId.contains(filterText_, Qt::CaseInsensitive) ||
                    s.user.contains(filterText_, Qt::CaseInsensitive) ||
                    s.host.contains(filterText_, Qt::CaseInsensitive) ||
                    s.database.contains(filterText_, Qt::CaseInsensitive) ||
                    s.command.contains(filterText_, Qt::CaseInsensitive) ||
                    s.state.contains(filterText_, Qt::CaseInsensitive) ||
                    s.waitEvent.contains(filterText_, Qt::CaseInsensitive) ||
                    s.blockingSessionId.contains(filterText_, Qt::CaseInsensitive) ||
                    s.sqlText.contains(filterText_, Qt::CaseInsensitive);
                if (!matched)
                    continue;
            }
            visible_.append(i);
        }
    }

    QVector<quesail::DbSessionInfo> all_;
    QVector<int> visible_;
    QString filterText_;
    bool onlyRunning_ = false;
};

class DbMonitorPane::SlowQueryTableModel final : public QAbstractTableModel {
public:
    explicit SlowQueryTableModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setEntries(const QVector<quesail::DbSlowQueryEntry> &entries) {
        beginResetModel();
        entries_ = entries;
        endResetModel();
    }

    const quesail::DbSlowQueryEntry *entryAt(int row) const {
        if (row < 0 || row >= entries_.size())
            return nullptr;
        return &entries_[row];
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : entries_.size();
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 5;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("SQL 摘要"));
        case 1: return quesail::trText(QStringLiteral("执行次数"));
        case 2: return quesail::trText(QStringLiteral("总耗时 (ms)"));
        case 3: return quesail::trText(QStringLiteral("最大耗时 (ms)"));
        case 4: return quesail::trText(QStringLiteral("扫描行数"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= entries_.size())
            return {};
        const auto &e = entries_[index.row()];
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0: return elideText(e.sqlDigest, kMaxCellDisplayChars);
            case 1: return e.execCount;
            case 2: return QString::number(e.totalTimeMs, 'f', 2);
            case 3: return QString::number(e.maxTimeMs, 'f', 2);
            case 4: return e.rowsExamined;
            default: return {};
            }
        }
        if (role == Qt::ToolTipRole && index.column() == 0 && !e.sqlDigest.isEmpty())
            return e.sqlDigest.left(kMaxTooltipChars);
        if (role == Qt::TextAlignmentRole && index.column() > 0)
            return QVariant(Qt::AlignRight | Qt::AlignVCenter);
        return {};
    }

private:
    QVector<quesail::DbSlowQueryEntry> entries_;
};

class DbMonitorPane::SparklineStrip final : public QWidget {
public:
    struct Sample {
        qint64 activeConnections = 0;
        qint64 activeQueries = 0;
        qint64 blockedSessions = 0;
    };

    explicit SparklineStrip(QWidget *parent = nullptr) : QWidget(parent) {
        setMinimumHeight(52);
        setMaximumHeight(64);
    }

    void pushSample(const quesail::DbMetricSnapshot &metrics) {
        if (samples_.size() >= kMaxSparklinePoints)
            samples_.removeFirst();
        samples_.append({metrics.activeConnections, metrics.activeQueries, metrics.blockedSessions});
        update();
    }

    void clear() {
        samples_.clear();
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);

        const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
        const QRectF r = rect().adjusted(8, 6, -8, -6);

        // Legend strip at top-left
        QFont legendFont = painter.font();
        legendFont.setPointSize(10);
        painter.setFont(legendFont);

        const QColor connColor(p.accent);
        const QColor queryColor(p.success);
        const QColor blockColor(p.danger);

        auto drawLegendItem = [&](qreal x, const QColor &c, const QString &label) -> qreal {
            painter.setPen(Qt::NoPen);
            painter.setBrush(c);
            painter.drawEllipse(QRectF(x, r.top() + 3, 7, 7));
            painter.setPen(QColor(p.textSecondary));
            const int textW = painter.fontMetrics().horizontalAdvance(label) + 4;
            const QRect textRect(qRound(x + 11), qRound(r.top() - 1), textW, 16);
            painter.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, label);
            return x + 11 + textW + 14;
        };

        qreal lx = r.left();
        lx = drawLegendItem(lx, connColor, quesail::trText(QStringLiteral("活跃连接")));
        lx = drawLegendItem(lx, queryColor, quesail::trText(QStringLiteral("运行中查询")));
        drawLegendItem(lx, blockColor, quesail::trText(QStringLiteral("阻塞会话")));

        const QRectF plot = r.adjusted(0, 17, 0, 0);
        if (plot.width() <= 8 || plot.height() <= 8)
            return;

        // Baseline grid
        painter.setPen(QPen(QColor(p.border), 1, Qt::DotLine));
        painter.drawLine(QPointF(plot.left(), plot.bottom()), QPointF(plot.right(), plot.bottom()));
        painter.drawLine(QPointF(plot.left(), plot.center().y()), QPointF(plot.right(), plot.center().y()));

        if (samples_.isEmpty()) {
            painter.setPen(QColor(p.textMuted));
            painter.drawText(plot, Qt::AlignCenter, quesail::trText(QStringLiteral("暂无趋势采样")));
            return;
        }

        qint64 maxVal = 1;
        for (const auto &s : samples_) {
            maxVal = qMax(maxVal, s.activeConnections);
            maxVal = qMax(maxVal, s.activeQueries);
            maxVal = qMax(maxVal, s.blockedSessions);
        }

        const int count = samples_.size();
        const qreal stepX = count > 1 ? plot.width() / static_cast<qreal>(kMaxSparklinePoints - 1) : 0.0;
        const qreal startX = plot.right() - stepX * static_cast<qreal>(count - 1);

        auto drawSeries = [&](auto extractor, const QColor &color, bool fillArea) {
            QPainterPath linePath;
            QPainterPath areaPath;
            for (int i = 0; i < count; ++i) {
                const qreal x = (count == 1) ? plot.right() : startX + stepX * i;
                const qreal norm = static_cast<qreal>(extractor(samples_[i])) / static_cast<qreal>(maxVal);
                const qreal y = plot.bottom() - norm * (plot.height() - 2);
                if (i == 0) {
                    linePath.moveTo(x, y);
                    areaPath.moveTo(x, plot.bottom());
                    areaPath.lineTo(x, y);
                } else {
                    linePath.lineTo(x, y);
                    areaPath.lineTo(x, y);
                }
            }
            if (count == 1) {
                const QPointF pt = linePath.currentPosition();
                painter.setPen(Qt::NoPen);
                painter.setBrush(color);
                painter.drawEllipse(pt, 2.5, 2.5);
                return;
            }
            if (fillArea) {
                QColor fill = color;
                fill.setAlpha(36);
                areaPath.lineTo(linePath.currentPosition().x(), plot.bottom());
                areaPath.closeSubpath();
                painter.setPen(Qt::NoPen);
                painter.setBrush(fill);
                painter.drawPath(areaPath);
            }
            painter.setPen(QPen(color, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.setBrush(Qt::NoBrush);
            painter.drawPath(linePath);
        };

        drawSeries([](const Sample &s) { return s.activeConnections; }, connColor, true);
        drawSeries([](const Sample &s) { return s.activeQueries; }, queryColor, false);
        drawSeries([](const Sample &s) { return s.blockedSessions; }, blockColor, false);

        painter.setPen(QColor(p.textMuted));
        painter.drawText(QRectF(r.right() - 120, r.top() - 1, 120, 16), Qt::AlignRight | Qt::AlignVCenter,
                         quesail::trText(QStringLiteral("峰值: %1  样本: %2")).arg(maxVal).arg(count));
    }

private:
    QVector<Sample> samples_;
};

DbMonitorPane::DbMonitorPane(const QVector<quesail::ConnectionProfile> *profiles,
                             std::function<std::optional<quesail::ConnectionProfile>(const QString &)> authenticate,
                             QWidget *parent)
    : WorkspacePane(parent),
      profiles_(profiles),
      authenticate_(std::move(authenticate)),
      cancel_(quesail::cancellation()),
      autoTimer_(new QTimer(this)) {
    using namespace quesail::ui;
    using Icon = QuickActionIcon;

    kind = quesail::WorkspaceTabKind::Definition;
    setObjectName(QStringLiteral("dbMonitorPane"));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(12, 10, 12, 10);
    root->setSpacing(8);

    // Top toolbar
    auto *topRow = new QHBoxLayout;
    compactToolbarRow(topRow, 0, 0, 0);
    topRow->setSpacing(6);

    topRow->addWidget(new QLabel(QStringLiteral("监控连接")));
    connSelect_ = new Select(this);
    connSelect_->setObjectName(QStringLiteral("dbMonitorConnSelect"));
    connSelect_->setMinimumWidth(240);
    connSelect_->setProperty("elideCurrentText", true);
    connSelect_->setSearchMode(Select::SearchMode::Always);
    topRow->addWidget(connSelect_);

    topRow->addWidget(new QLabel(QStringLiteral("刷新频率")));
    intervalSelect_ = new Select(this);
    intervalSelect_->setObjectName(QStringLiteral("dbMonitorIntervalSelect"));
    intervalSelect_->addItem(QStringLiteral("手动"), 0);
    intervalSelect_->addItem(QStringLiteral("3 秒"), 3000);
    intervalSelect_->addItem(QStringLiteral("5 秒"), 5000);
    intervalSelect_->addItem(QStringLiteral("10 秒"), 10000);
    topRow->addWidget(intervalSelect_);

    refreshBtn_ = new Button(QStringLiteral("立即刷新"), QStringLiteral("dbMonitorRefresh"), Icon::Refresh, this);
    refreshBtn_->setProperty("primary", true);
    stopBtn_ = new Button(QStringLiteral("停止"), QStringLiteral("dbMonitorStop"), Icon::Stop, this);
    stopBtn_->setEnabled(false);
    topRow->addWidget(refreshBtn_);
    topRow->addWidget(stopBtn_);
    topRow->addStretch();

    statusLabel_ = new quesail::ui::SingleLineStatusLabel(QStringLiteral("请选择数据库连接"), this);
    statusLabel_->setObjectName(QStringLiteral("dbMonitorStatus"));
    topRow->addWidget(statusLabel_);
    root->addLayout(topRow);

    // KPI Summary Cards + Sparkline Strip
    auto *kpiRow = new QHBoxLayout;
    kpiRow->setSpacing(8);
    kpiConnectionsCard_ = makeKpiCard(QStringLiteral("活跃连接"), &kpiConnectionsVal_, &kpiConnectionsSub_, this);
    kpiQueriesCard_ = makeKpiCard(QStringLiteral("运行中查询"), &kpiQueriesVal_, &kpiQueriesSub_, this);
    kpiBlockedCard_ = makeKpiCard(QStringLiteral("阻塞会话"), &kpiBlockedVal_, &kpiBlockedSub_, this);
    kpiCacheHitCard_ = makeKpiCard(QStringLiteral("缓存命中率"), &kpiCacheHitVal_, &kpiCacheHitSub_, this);

    kpiRow->addWidget(kpiConnectionsCard_, 1);
    kpiRow->addWidget(kpiQueriesCard_, 1);
    kpiRow->addWidget(kpiBlockedCard_, 1);
    kpiRow->addWidget(kpiCacheHitCard_, 1);
    root->addLayout(kpiRow);

    sparklineCard_ = new QFrame(this);
    styleCardPanel(sparklineCard_);
    auto *sparkLayout = new QVBoxLayout(sparklineCard_);
    sparkLayout->setContentsMargins(4, 2, 4, 2);
    sparkline_ = new SparklineStrip(sparklineCard_);
    sparkLayout->addWidget(sparkline_);
    root->addWidget(sparklineCard_);

    // Warnings bar (hidden when no warnings)
    warningBar_ = new QFrame(this);
    warningBar_->setObjectName(QStringLiteral("dbMonitorWarningBar"));
    const auto pal = themePalette(currentThemeMode());
    warningBar_->setStyleSheet(QStringLiteral("QFrame#dbMonitorWarningBar { background:%1; border:1px solid %2; border-radius:3px; }")
                                   .arg(pal.badgeTestBg, pal.warning));
    auto *warnLayout = new QHBoxLayout(warningBar_);
    warnLayout->setContentsMargins(10, 5, 10, 5);
    warningLabel_ = new QLabel(warningBar_);
    warningLabel_->setObjectName(QStringLiteral("dbMonitorWarningLabel"));
    warningLabel_->setTextFormat(Qt::PlainText);
    warningLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    warningLabel_->setWordWrap(true);
    warningLabel_->setStyleSheet(QStringLiteral("QLabel { color:%1; border:0; background:transparent; }").arg(pal.badgeTestFg));
    warnLayout->addWidget(warningLabel_, 1);
    auto *copyWarningBtn = new Button(quesail::trText(QStringLiteral("复制")),
                                      QStringLiteral("dbMonitorCopyWarning"), Icon::Copy, warningBar_);
    connect(copyWarningBtn, &QToolButton::clicked, this, [this] {
        if (auto *clipboard = QApplication::clipboard())
            clipboard->setText(warningLabel_->text());
    });
    warnLayout->addWidget(copyWarningBtn, 0, Qt::AlignTop);
    warningBar_->hide();
    root->addWidget(warningBar_);

    // 3 Tabs: Active Sessions, Lock Wait Tree, Slow Queries
    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("dbMonitorTabs"));

    // Tab 1: Active Sessions
    auto *sessionsPage = new QWidget(tabs_);
    auto *sessionsLayout = new QVBoxLayout(sessionsPage);
    sessionsLayout->setContentsMargins(6, 6, 6, 6);
    sessionsLayout->setSpacing(6);

    auto *sessionTools = new QHBoxLayout;
    sessionTools->setSpacing(6);
    sessionFilterEdit_ = new TextInput(sessionsPage);
    sessionFilterEdit_->setObjectName(QStringLiteral("dbMonitorSessionFilter"));
    sessionFilterEdit_->setPlaceholderText(QStringLiteral("搜索会话 ID / 用户 / 数据库 / SQL..."));
    sessionFilterEdit_->setClearButtonEnabled(true);
    sessionTools->addWidget(sessionFilterEdit_, 1);

    onlyRunningCheck_ = new CheckBox(QStringLiteral("仅显示运行中查询"), sessionsPage);
    onlyRunningCheck_->setObjectName(QStringLiteral("dbMonitorOnlyRunning"));
    sessionTools->addWidget(onlyRunningCheck_);

    cancelQueryBtn_ = new Button(QStringLiteral("终止查询"), QStringLiteral("dbMonitorCancelQuery"), Icon::Pause, sessionsPage);
    killSessionBtn_ = new Button(QStringLiteral("断开会话"), QStringLiteral("dbMonitorKillSession"), Icon::Disconnect, sessionsPage);
    killSessionBtn_->setProperty("destructive", true);
    sessionAnalyzePlanBtn_ = new Button(QStringLiteral("查看执行计划与 AI 优化"),
                                        QStringLiteral("dbMonitorSessionAnalyzePlan"),
                                        Icon::Outline,
                                        sessionsPage);
    sessionAnalyzePlanBtn_->setProperty("primary", true);
    sessionTools->addWidget(sessionAnalyzePlanBtn_);
    sessionTools->addWidget(cancelQueryBtn_);
    sessionTools->addWidget(killSessionBtn_);
    sessionsLayout->addLayout(sessionTools);

    auto *sessionSplitter = new QSplitter(Qt::Vertical, sessionsPage);
    sessionSplitter->setChildrenCollapsible(false);

    sessionModel_ = new SessionTableModel(this);
    sessionTable_ = new ObjectGrid(sessionSplitter);
    sessionTable_->setObjectName(QStringLiteral("dbMonitorSessionTable"));
    sessionTable_->setModel(sessionModel_);
    bindViewSearchHighlight(sessionTable_, sessionFilterEdit_);
    sessionTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    sessionTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    sessionTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    sessionTable_->setAlternatingRowColors(true);
    sessionTable_->verticalHeader()->hide();
    sessionTable_->horizontalHeader()->setStretchLastSection(true);
    sessionTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    sessionSplitter->addWidget(sessionTable_);

    sessionSqlPreview_ = createSqlPreview("dbMonitorSessionSqlPreview", sessionSplitter);
    sessionSqlPreview_->setPlaceholderText(QStringLiteral("选中会话后在此显示完整 SQL 语句"));
    sessionSplitter->addWidget(sessionSqlPreview_);
    sessionSplitter->setStretchFactor(0, 3);
    sessionSplitter->setStretchFactor(1, 1);
    sessionsLayout->addWidget(sessionSplitter, 1);
    tabs_->addTab(sessionsPage, QStringLiteral("活动会话"));

    // Tab 2: Lock Wait Tree
    auto *locksPage = new QWidget(tabs_);
    auto *locksLayout = new QVBoxLayout(locksPage);
    locksLayout->setContentsMargins(6, 6, 6, 6);
    locksLayout->setSpacing(6);

    auto *lockSplitter = new QSplitter(Qt::Vertical, locksPage);
    lockSplitter->setChildrenCollapsible(false);

    lockTree_ = new QTreeWidget(lockSplitter);
    lockTree_->setObjectName(QStringLiteral("dbMonitorLockTree"));
    lockTree_->setAlternatingRowColors(true);
    lockTree_->setUniformRowHeights(true);
    lockTree_->setHeaderLabels({QStringLiteral("会话 ID"), QStringLiteral("等待类型"),
                                QStringLiteral("等待资源"), QStringLiteral("等待时长"),
                                QStringLiteral("状态"), QStringLiteral("SQL 摘要")});
    lockTree_->header()->setStretchLastSection(true);
    lockSplitter->addWidget(lockTree_);

    lockSqlPreview_ = createSqlPreview("dbMonitorLockSqlPreview", lockSplitter);
    lockSqlPreview_->setPlaceholderText(QStringLiteral("选中锁树节点后在此显示相关 SQL"));
    lockSplitter->addWidget(lockSqlPreview_);
    lockSplitter->setStretchFactor(0, 3);
    lockSplitter->setStretchFactor(1, 1);
    locksLayout->addWidget(lockSplitter, 1);
    tabs_->addTab(locksPage, QStringLiteral("锁等待树"));

    // Tab 3: Slow Queries
    auto *slowPage = new QWidget(tabs_);
    auto *slowLayout = new QVBoxLayout(slowPage);
    slowLayout->setContentsMargins(6, 6, 6, 6);
    slowLayout->setSpacing(6);

    auto *slowTools = new QHBoxLayout;
    slowTools->setSpacing(6);
    auto *slowHint = new QLabel(QStringLiteral("选中慢查询后可发送至执行计划与 AI 优化工作台进行算子 Diff 与索引分析"), slowPage);
    slowHint->setObjectName(QStringLiteral("muted"));
    slowHint->setTextFormat(Qt::PlainText);
    slowTools->addWidget(slowHint, 1);
    slowAnalyzePlanBtn_ = new Button(QStringLiteral("查看执行计划与 AI 优化"),
                                     QStringLiteral("dbMonitorSlowAnalyzePlan"),
                                     Icon::Outline,
                                     slowPage);
    slowAnalyzePlanBtn_->setProperty("primary", true);
    slowTools->addWidget(slowAnalyzePlanBtn_);
    slowLayout->addLayout(slowTools);

    auto *slowSplitter = new QSplitter(Qt::Vertical, slowPage);
    slowSplitter->setChildrenCollapsible(false);

    slowQueryModel_ = new SlowQueryTableModel(this);
    slowQueryTable_ = new ObjectGrid(slowSplitter);
    slowQueryTable_->setObjectName(QStringLiteral("dbMonitorSlowQueryTable"));
    slowQueryTable_->setModel(slowQueryModel_);
    slowQueryTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    slowQueryTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    slowQueryTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    slowQueryTable_->setAlternatingRowColors(true);
    slowQueryTable_->verticalHeader()->hide();
    slowQueryTable_->horizontalHeader()->setStretchLastSection(false);
    slowQueryTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    slowQueryTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
    slowQueryTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Interactive);
    slowQueryTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Interactive);
    slowQueryTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Interactive);
    slowQueryTable_->setColumnWidth(1, 84);
    slowQueryTable_->setColumnWidth(2, 96);
    slowQueryTable_->setColumnWidth(3, 96);
    slowQueryTable_->setColumnWidth(4, 96);
    slowSplitter->addWidget(slowQueryTable_);

    slowQuerySqlPreview_ = createSqlPreview("dbMonitorSlowSqlPreview", slowSplitter);
    slowQuerySqlPreview_->setPlaceholderText(QStringLiteral("选中慢查询后在此显示完整 SQL 摘要"));
    slowSplitter->addWidget(slowQuerySqlPreview_);
    slowSplitter->setStretchFactor(0, 3);
    slowSplitter->setStretchFactor(1, 1);
    slowLayout->addWidget(slowSplitter, 1);
    tabs_->addTab(slowPage, QStringLiteral("慢查询排行"));

    root->addWidget(tabs_, 1);

    // Connections & signals
    connect(connSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        onConnectionChanged();
    });
    connect(intervalSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        onIntervalChanged();
    });
    connect(refreshBtn_, &QToolButton::clicked, this, [this] { startRefresh(false); });
    connect(stopBtn_, &QToolButton::clicked, this, &DbMonitorPane::stopMonitoring);
    connect(autoTimer_, &QTimer::timeout, this, &DbMonitorPane::onAutoRefreshTick);

    connect(sessionFilterEdit_, &QLineEdit::textChanged, this, [this](const QString &) {
        sessionModel_->setFilter(sessionFilterEdit_->text(), onlyRunningCheck_->isChecked());
        updateSessionSqlPreview();
        updateActionStates();
    });
    connect(onlyRunningCheck_, &QCheckBox::toggled, this, [this](bool) {
        sessionModel_->setFilter(sessionFilterEdit_->text(), onlyRunningCheck_->isChecked());
        updateSessionSqlPreview();
        updateActionStates();
    });
    connect(sessionTable_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex &, const QModelIndex &) {
                updateSessionSqlPreview();
                updateActionStates();
            });
    connect(cancelQueryBtn_, &QToolButton::clicked, this, [this] { requestTerminateSession(true); });
    connect(killSessionBtn_, &QToolButton::clicked, this, [this] { requestTerminateSession(false); });
    connect(sessionAnalyzePlanBtn_, &QToolButton::clicked, this,
            [this] { openSelectedSqlInPlanOptimizer(false); });
    sessionTable_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(sessionTable_, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        const QModelIndex idx = sessionTable_->indexAt(pos);
        if (!idx.isValid())
            return;
        sessionTable_->setCurrentIndex(idx);
        const auto *s = sessionModel_->sessionAt(idx.row());
        if (!s)
            return;
        const bool hasSql = !s->sqlText.trimmed().isEmpty();
        bool okId = false;
        const qint64 tid = s->sessionId.trimmed().toLongLong(&okId);
        const bool canShowExplain = (activeDriver_ == quesail::DatabaseKind::MariaDB) && okId && tid > 0;
        if (!hasSql && !canShowExplain)
            return;
        ContextMenu menu(this);
        if (hasSql) {
            auto *act = addIconAction(menu, Icon::Outline, QStringLiteral("查看执行计划与 AI 优化"),
                                      this, [this] { openSelectedSqlInPlanOptimizer(false); });
            act->setObjectName(QStringLiteral("dbMonitorContextSessionAnalyzePlan"));
        }
        if (canShowExplain) {
            auto *expAct = addIconAction(menu, Icon::Outline, quesail::trText(QStringLiteral("查看活跃线程计划")),
                                         this, [this, tid] {
                const auto prof = resolveProfile(selectedProfileId());
                if (!prof)
                    return;
                const quesail::ConnectionProfile copy = *prof;
                const quesail::Cancellation c = quesail::cancellation();
                QPointer<DbMonitorPane> self(this);
                auto *th = QThread::create([self, copy, tid, c] {
                    QString text;
                    QString err;
                    try {
                        text = quesail::runMariaDbShowExplainForThread(copy, tid, c);
                    } catch (const std::exception &ex) {
                        err = QString::fromUtf8(ex.what());
                    } catch (...) {
                        err = quesail::trText(QStringLiteral("发生未知错误"));
                    }
                    if (!self)
                        return;
                    QMetaObject::invokeMethod(self.data(), [self, tid, text, err] {
                        if (!self)
                            return;
                        const QString title = quesail::trText(QStringLiteral("MariaDB 线程 %1 实时执行计划")).arg(tid);
                        if (err.isEmpty())
                            quesail::ui::MessageDialog::information(self.data(), title, text);
                        else
                            quesail::ui::MessageDialog::warning(self.data(), title, err);
                    }, Qt::QueuedConnection);
                });
                connect(th, &QThread::finished, th, &QObject::deleteLater);
                th->start();
            });
            expAct->setObjectName(QStringLiteral("dbMonitorContextMariaDbShowExplain"));
        }
        menu.execAt(sessionTable_->viewport()->mapToGlobal(pos), sessionTable_);
    });

    connect(lockTree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *, QTreeWidgetItem *) {
        updateLockTreeSqlPreview();
    });
    connect(slowQueryTable_->selectionModel(), &QItemSelectionModel::currentRowChanged, this,
            [this](const QModelIndex &, const QModelIndex &) {
                updateSlowQuerySqlPreview();
                updateActionStates();
            });
    connect(slowAnalyzePlanBtn_, &QToolButton::clicked, this,
            [this] { openSelectedSqlInPlanOptimizer(true); });
    slowQueryTable_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(slowQueryTable_, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        const QModelIndex idx = slowQueryTable_->indexAt(pos);
        if (!idx.isValid())
            return;
        slowQueryTable_->setCurrentIndex(idx);
        const auto *entry = slowQueryModel_->entryAt(idx.row());
        if (!entry || entry->sqlDigest.trimmed().isEmpty())
            return;
        ContextMenu menu(this);
        auto *act = addIconAction(menu, Icon::Outline, QStringLiteral("查看执行计划与 AI 优化"),
                                  this, [this] { openSelectedSqlInPlanOptimizer(true); });
        act->setObjectName(QStringLiteral("dbMonitorContextSlowAnalyzePlan"));
        menu.execAt(slowQueryTable_->viewport()->mapToGlobal(pos), slowQueryTable_);
    });

    populateConnections();
    updateActionStates();
}

DbMonitorPane::~DbMonitorPane() {
    autoTimer_->stop();
    if (cancel_)
        cancel_->store(true);
    if (activeThread_ && activeThread_->isRunning())
        activeThread_->wait();
}

void DbMonitorPane::setBusy(bool busy) {
    externalBusy_ = busy;
    updateActionStates();
}

void DbMonitorPane::refreshConnections() {
    populateConnections(selectedProfileId());
}

void DbMonitorPane::selectConnection(const QString &profileId) {
    if (profileId.isEmpty())
        return;
    const int idx = connSelect_->findData(profileId);
    if (idx >= 0 && idx != connSelect_->currentIndex())
        connSelect_->setCurrentIndex(idx);
}

void DbMonitorPane::populateConnections(const QString &preferredId) {
    const QSignalBlocker blocker(connSelect_);
    connSelect_->clear();

    if (profiles_) {
        for (const auto &p : *profiles_) {
            if (quesail::isNonDatabaseConnection(p.driver) || quesail::isCommandDatabase(p.driver))
                continue;
            const QString endpoint = quesail::isFileDatabase(p.driver)
                                         ? p.database
                                         : QStringLiteral("%1:%2").arg(p.host).arg(p.port);
            const QString label = QStringLiteral("%1 (%2 · %3)")
                                      .arg(p.name, quesail::databaseKindName(p.driver), endpoint);
            connSelect_->addItem(quesail::ui::connectionListIcon(p.driver), label, p.id);
        }
    }

    if (!preferredId.isEmpty()) {
        const int idx = connSelect_->findData(preferredId);
        if (idx >= 0)
            connSelect_->setCurrentIndex(idx);
    }
    onConnectionChanged();
}

QString DbMonitorPane::selectedProfileId() const {
    return connSelect_->currentData().toString();
}

std::optional<quesail::ConnectionProfile> DbMonitorPane::findProfile(const QString &profileId) const {
    if (!profiles_ || profileId.isEmpty())
        return std::nullopt;
    for (const auto &p : *profiles_) {
        if (p.id == profileId)
            return p;
    }
    return std::nullopt;
}

std::optional<quesail::ConnectionProfile> DbMonitorPane::resolveProfile(const QString &profileId) {
    if (profileId.isEmpty())
        return std::nullopt;
    const auto cached = cachedAuthProfiles_.constFind(profileId);
    if (cached != cachedAuthProfiles_.cend())
        return cached.value();

    if (authenticate_) {
        if (auto resolved = authenticate_(profileId)) {
            cachedAuthProfiles_.insert(profileId, *resolved);
            return resolved;
        }
        return std::nullopt;
    }
    return findProfile(profileId);
}

void DbMonitorPane::onConnectionChanged() {
    if (cancel_)
        cancel_->store(true);
    consecutiveErrors_ = 0;
    autoPausedByErrors_ = false;
    const QString id = selectedProfileId();
    profileId = id;
    activeDriver_ = quesail::DatabaseKind::Unknown;
    if (auto p = findProfile(id)) {
        activeDriver_ = p->driver;
        database = p->database;
    } else {
        database.clear();
    }
    resetDisplayedData();
    if (id.isEmpty())
        statusLabel_->setText(QStringLiteral("暂无可用数据库连接"));
    else if (!quesail::supportsDbMonitor(activeDriver_))
        statusLabel_->setText(QStringLiteral("当前驱动暂不支持实时监控"));
    else
        statusLabel_->setText(QStringLiteral("点击“立即刷新”开始采样"));
    updateActionStates();
}

void DbMonitorPane::onIntervalChanged() {
    const int ms = intervalSelect_->currentData().toInt();
    consecutiveErrors_ = 0;
    autoPausedByErrors_ = false;
    if (ms <= 0) {
        autoTimer_->stop();
    } else {
        autoTimer_->start(ms);
        if (!refreshInFlight_ && !terminateInFlight_ && !selectedProfileId().isEmpty())
            startRefresh(true);
    }
    updateActionStates();
}

void DbMonitorPane::onAutoRefreshTick() {
    if (refreshInFlight_ || terminateInFlight_ || externalBusy_)
        return;
    if (selectedProfileId().isEmpty())
        return;
    startRefresh(true);
}

void DbMonitorPane::stopMonitoring() {
    autoTimer_->stop();
    {
        const QSignalBlocker blocker(intervalSelect_);
        intervalSelect_->setCurrentIndex(0);
    }
    if (cancel_)
        cancel_->store(true);
    statusLabel_->setText(QStringLiteral("监控已停止"));
    updateActionStates();
}

void DbMonitorPane::startRefresh(bool fromTimer) {
    if (refreshInFlight_ || terminateInFlight_)
        return;
    if (!fromTimer) {
        consecutiveErrors_ = 0;
        autoPausedByErrors_ = false;
    }

    const QString id = selectedProfileId();
    if (id.isEmpty()) {
        statusLabel_->setText(QStringLiteral("请先选择数据库连接"));
        return;
    }

    auto profile = resolveProfile(id);
    if (!profile) {
        if (fromTimer) {
            autoTimer_->stop();
            const QSignalBlocker blocker(intervalSelect_);
            intervalSelect_->setCurrentIndex(0);
        }
        statusLabel_->setText(QStringLiteral("未提供连接凭据，已取消"));
        updateActionStates();
        return;
    }

    activeDriver_ = profile->driver;
    cancel_ = quesail::cancellation();
    refreshInFlight_ = true;
    statusLabel_->setText(QStringLiteral("正在采集监控数据..."));
    updateActionStates();

    struct JobResult {
        std::optional<quesail::DbMonitorSnapshot> snapshot;
        QString error;
    };
    auto result = std::make_shared<JobResult>();
    auto token = cancel_;
    auto prof = *profile;

    QThread *thread = QThread::create([result, prof, token] {
        try {
            result->snapshot = quesail::collectDbMonitorSnapshot(prof, token);
        } catch (const std::exception &ex) {
            result->error = QString::fromUtf8(ex.what());
        } catch (...) {
            result->error = quesail::trText(QStringLiteral("未知内部异常"));
        }
    });
    activeThread_ = thread;

    QPointer<DbMonitorPane> self(this);
    connect(thread, &QThread::finished, this, [self, id, result] {
        if (!self)
            return;
        self->refreshInFlight_ = false;
        self->activeThread_ = nullptr;

        if (!result->error.isEmpty()) {
            self->cachedAuthProfiles_.remove(id);
            ++self->consecutiveErrors_;
            QString msg = result->error;
            if (self->autoTimer_->isActive() &&
                quesail::shouldPauseMonitorAutoRefresh(true, result->error, self->consecutiveErrors_, 3)) {
                self->autoTimer_->stop();
                {
                    const QSignalBlocker blocker(self->intervalSelect_);
                    self->intervalSelect_->setCurrentIndex(0);
                }
                self->autoPausedByErrors_ = true;
                msg = quesail::isAuthenticationFailureError(result->error)
                    ? quesail::trText(QStringLiteral("认证失败，已自动暂停刷新以避免触发安全风控：%1")).arg(result->error)
                    : quesail::trText(QStringLiteral("连续采样失败 3 次，已自动暂停刷新：%1")).arg(result->error);
            }
            quesail::ui::setStatusLabelText(self->statusLabel_, quesail::trText(QStringLiteral("采样失败: %1")).arg(elideText(msg, 80)), quesail::ui::StatusTone::Error);
            self->warningLabel_->setText(msg);
            self->warningBar_->show();
        } else if (result->snapshot) {
            if (result->snapshot->cancelled) {
                quesail::ui::setStatusLabelText(self->statusLabel_, QStringLiteral("已取消采样"), quesail::ui::StatusTone::Warning);
            } else {
                self->consecutiveErrors_ = 0;
                self->autoPausedByErrors_ = false;
                self->applySnapshot(*result->snapshot);
            }
        }
        self->updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DbMonitorPane::applySnapshot(const quesail::DbMonitorSnapshot &snapshot) {
    currentSnapshot_ = snapshot;

    updateKpiCards(snapshot.metrics, snapshot.locks.size());
    sparkline_->pushSample(snapshot.metrics);

    sessionModel_->setSessions(snapshot.sessions);
    sessionModel_->setFilter(sessionFilterEdit_->text(), onlyRunningCheck_->isChecked());
    updateSessionSqlPreview();

    populateBlockingTree(snapshot.blockingTree);
    updateLockTreeSqlPreview();

    slowQueryModel_->setEntries(snapshot.slowQueries);
    updateSlowQuerySqlPreview();

    if (snapshot.warnings.isEmpty()) {
        warningBar_->hide();
        warningLabel_->clear();
    } else {
        warningLabel_->setText(snapshot.warnings.join(QStringLiteral("\n")));
        warningBar_->show();
    }

    const QString ts = QDateTime::fromMSecsSinceEpoch(snapshot.metrics.capturedAtUtcMs)
                           .toString(QStringLiteral("HH:mm:ss"));
    statusLabel_->setText(quesail::trText(QStringLiteral("最近更新 %1 · 会话 %2 · 锁边 %3 · 慢查询 %4"))
                              .arg(ts)
                              .arg(snapshot.sessions.size())
                              .arg(snapshot.locks.size())
                              .arg(snapshot.slowQueries.size()));
}

void DbMonitorPane::updateKpiCards(const quesail::DbMetricSnapshot &metrics, int lockCount) {
    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());

    kpiConnectionsVal_->setText(QString::number(metrics.activeConnections));
    kpiConnectionsSub_->setText(quesail::trText(QStringLiteral("QPS 估算: %1"))
                                    .arg(metrics.qpsEstimate > 0.0
                                             ? QString::number(metrics.qpsEstimate, 'f', 1)
                                             : QStringLiteral("--")));

    kpiQueriesVal_->setText(QString::number(metrics.activeQueries));
    kpiQueriesSub_->setText(QStringLiteral("当前活跃执行中"));

    kpiBlockedVal_->setText(QString::number(metrics.blockedSessions));
    kpiBlockedVal_->setStyleSheet(
        QStringLiteral("QLabel { color:%1; font-size:20px; font-weight:700; border:0; background:transparent; }")
            .arg(metrics.blockedSessions > 0 ? p.danger : p.textPrimary));
    kpiBlockedSub_->setText(quesail::trText(QStringLiteral("锁等待边: %1")).arg(lockCount));

    if (metrics.bufferHitRatio < 0.0) {
        kpiCacheHitVal_->setText(QStringLiteral("--"));
        kpiCacheHitSub_->setText(QStringLiteral("当前驱动未提供"));
    } else {
        kpiCacheHitVal_->setText(QStringLiteral("%1%").arg(QString::number(metrics.bufferHitRatio, 'f', 1)));
        kpiCacheHitSub_->setText(QStringLiteral("缓冲池命中率"));
    }
}

void DbMonitorPane::populateBlockingTree(const QVector<quesail::DbBlockingNode> &nodes) {
    lockTree_->clear();
    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());

    std::function<void(const quesail::DbBlockingNode &, QTreeWidgetItem *)> addNode =
        [&](const quesail::DbBlockingNode &node, QTreeWidgetItem *parentItem) {
            auto *item = new QTreeWidgetItem;
            const QString idLabel = node.cycleDetected
                                        ? quesail::trText(QStringLiteral("%1 [死锁环]")).arg(node.sessionId)
                                        : node.sessionId;
            item->setText(0, idLabel);
            item->setText(1, node.waitType);
            item->setText(2, node.waitResource);
            item->setText(3, node.waitMs > 0 ? formatDuration(node.waitMs) : QStringLiteral("--"));
            item->setText(4, node.cycleDetected ? QStringLiteral("死锁循环") : (parentItem ? QStringLiteral("等待中") : QStringLiteral("阻塞根因")));
            item->setText(5, elideText(node.sqlText, kMaxCellDisplayChars));
            item->setData(0, Qt::UserRole, node.sqlText);

            if (node.cycleDetected) {
                item->setForeground(0, QBrush(QColor(p.danger)));
                item->setForeground(4, QBrush(QColor(p.danger)));
            } else if (!parentItem) {
                item->setForeground(4, QBrush(QColor(p.warning)));
            }

            if (parentItem)
                parentItem->addChild(item);
            else
                lockTree_->addTopLevelItem(item);

            for (const auto &child : node.children)
                addNode(child, item);
        };

    for (const auto &root : nodes)
        addNode(root, nullptr);

    lockTree_->expandAll();
}

void DbMonitorPane::updateSessionSqlPreview() {
    const QModelIndex idx = sessionTable_->currentIndex();
    const auto *s = idx.isValid() ? sessionModel_->sessionAt(idx.row()) : nullptr;
    sessionSqlPreview_->setPlainText(s ? boundPreviewText(s->sqlText) : QString());
}

void DbMonitorPane::updateLockTreeSqlPreview() {
    QTreeWidgetItem *item = lockTree_->currentItem();
    lockSqlPreview_->setPlainText(item ? boundPreviewText(item->data(0, Qt::UserRole).toString()) : QString());
}

void DbMonitorPane::updateSlowQuerySqlPreview() {
    const QModelIndex idx = slowQueryTable_->currentIndex();
    const auto *entry = idx.isValid() ? slowQueryModel_->entryAt(idx.row()) : nullptr;
    slowQuerySqlPreview_->setPlainText(entry ? boundPreviewText(entry->sqlDigest) : QString());
}

void DbMonitorPane::requestTerminateSession(bool queryOnly) {
    if (terminateInFlight_ || refreshInFlight_)
        return;
    const QModelIndex idx = sessionTable_->currentIndex();
    const auto *session = idx.isValid() ? sessionModel_->sessionAt(idx.row()) : nullptr;
    if (!session)
        return;

    const QString id = selectedProfileId();
    auto profile = resolveProfile(id);
    if (!profile)
        return;

    QString sql;
    try {
        sql = quesail::killSessionSql(profile->driver, session->sessionId, queryOnly);
    } catch (const std::exception &ex) {
        quesail::ui::MessageDialog::warning(this, QStringLiteral("无法终止会话"),
                                            QString::fromUtf8(ex.what()));
        return;
    }

    const QString title = queryOnly ? QStringLiteral("确认终止查询") : QStringLiteral("确认断开会话");
    const QString prompt = quesail::trText(QStringLiteral("确定对会话 %1（用户: %2）执行以下操作吗？\n\n%3"))
                               .arg(session->sessionId,
                                    session->user.isEmpty() ? QStringLiteral("-") : session->user,
                                    sql);
    if (quesail::ui::MessageDialog::question(this, title, prompt) != QMessageBox::Yes)
        return;

    terminateInFlight_ = true;
    cancel_ = quesail::cancellation();
    statusLabel_->setText(queryOnly ? QStringLiteral("正在终止查询...") : QStringLiteral("正在断开会话..."));
    updateActionStates();

    struct KillResult {
        QString message;
        QString exceptionError;
    };
    auto res = std::make_shared<KillResult>();
    auto prof = *profile;
    const QString sid = session->sessionId;
    auto token = cancel_;

    QThread *thread = QThread::create([res, prof, sid, queryOnly, token] {
        try {
            res->message = quesail::terminateDbSession(prof, sid, queryOnly, token);
        } catch (const std::exception &ex) {
            res->exceptionError = QString::fromUtf8(ex.what());
        } catch (...) {
            res->exceptionError = quesail::trText(QStringLiteral("未知内部异常"));
        }
    });
    activeThread_ = thread;

    QPointer<DbMonitorPane> self(this);
    connect(thread, &QThread::finished, this, [self, res, sid] {
        if (!self)
            return;
        self->terminateInFlight_ = false;
        self->activeThread_ = nullptr;

        const QString err = !res->exceptionError.isEmpty() ? res->exceptionError : res->message;
        if (!err.isEmpty()) {
            quesail::ui::setStatusLabelText(self->statusLabel_, QStringLiteral("操作失败"), quesail::ui::StatusTone::Error);
            quesail::ui::MessageDialog::warning(self, QStringLiteral("会话操作失败"), err);
            self->updateActionStates();
            return;
        }
        quesail::ui::setStatusLabelText(self->statusLabel_, quesail::trText(QStringLiteral("已向会话 %1 发送终止指令")).arg(sid), quesail::ui::StatusTone::Success);
        self->updateActionStates();
        self->startRefresh(false);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DbMonitorPane::resetDisplayedData() {
    currentSnapshot_ = {};
    sessionModel_->setSessions({});
    lockTree_->clear();
    slowQueryModel_->setEntries({});
    sessionSqlPreview_->clear();
    lockSqlPreview_->clear();
    slowQuerySqlPreview_->clear();
    sparkline_->clear();
    warningBar_->hide();
    warningLabel_->clear();

    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    kpiConnectionsVal_->setText(QStringLiteral("--"));
    kpiConnectionsSub_->setText(QStringLiteral("等待采样"));
    kpiQueriesVal_->setText(QStringLiteral("--"));
    kpiQueriesSub_->setText(QStringLiteral("等待采样"));
    kpiBlockedVal_->setText(QStringLiteral("--"));
    kpiBlockedVal_->setStyleSheet(
        QStringLiteral("QLabel { color:%1; font-size:20px; font-weight:700; border:0; background:transparent; }")
            .arg(p.textPrimary));
    kpiBlockedSub_->setText(QStringLiteral("等待采样"));
    kpiCacheHitVal_->setText(QStringLiteral("--"));
    kpiCacheHitSub_->setText(QStringLiteral("等待采样"));
}

void DbMonitorPane::updateActionStates() {
    const bool hasConn = !selectedProfileId().isEmpty();
    const bool busy = refreshInFlight_ || terminateInFlight_ || externalBusy_;
    const bool autoRunning = autoTimer_->isActive();

    connSelect_->setEnabled(!busy);
    refreshBtn_->setEnabled(hasConn && !busy && quesail::supportsDbMonitor(activeDriver_));
    stopBtn_->setEnabled(refreshInFlight_ || terminateInFlight_ || autoRunning);

    const QModelIndex idx = sessionTable_->currentIndex();
    const auto *session = idx.isValid() ? sessionModel_->sessionAt(idx.row()) : nullptr;
    const bool hasSession = session != nullptr;
    const bool hasSessionSql = session && !session->sqlText.trimmed().isEmpty();
    const bool canKill = hasSession && !busy && quesail::supportsSessionTermination(activeDriver_);
    cancelQueryBtn_->setEnabled(canKill);
    killSessionBtn_->setEnabled(canKill);
    if (sessionAnalyzePlanBtn_)
        sessionAnalyzePlanBtn_->setEnabled(hasSessionSql && hasConn);

    const QModelIndex slowIdx = slowQueryTable_->currentIndex();
    const auto *slowEntry = slowIdx.isValid() ? slowQueryModel_->entryAt(slowIdx.row()) : nullptr;
    const bool hasSlowSql = slowEntry && !slowEntry->sqlDigest.trimmed().isEmpty();
    if (slowAnalyzePlanBtn_)
        slowAnalyzePlanBtn_->setEnabled(hasSlowSql && hasConn);
}

void DbMonitorPane::openSelectedSqlInPlanOptimizer(bool fromSlowQueries) {
    QString sql;
    QString sourceLabel;
    if (fromSlowQueries) {
        const QModelIndex idx = slowQueryTable_->currentIndex();
        const auto *entry = idx.isValid() ? slowQueryModel_->entryAt(idx.row()) : nullptr;
        if (!entry || entry->sqlDigest.trimmed().isEmpty())
            return;
        sql = entry->sqlDigest.trimmed();
        sourceLabel = quesail::trText(QStringLiteral("慢查询排行 (执行 %1 次)")).arg(entry->execCount);
    } else {
        const QModelIndex idx = sessionTable_->currentIndex();
        const auto *session = idx.isValid() ? sessionModel_->sessionAt(idx.row()) : nullptr;
        if (!session || session->sqlText.trimmed().isEmpty())
            return;
        sql = session->sqlText.trimmed();
        sourceLabel = quesail::trText(QStringLiteral("活动会话 #%1")).arg(session->sessionId);
    }

    const QString id = selectedProfileId();
    auto profile = resolveProfile(id);
    if (!profile)
        profile = findProfile(id);
    if (!profile)
        return;

    emit openPlanOptimizeRequested(*profile, sql, sourceLabel);

    QWidget *win = window();
    LineagePlanPane *target = win ? win->findChild<LineagePlanPane *>() : nullptr;
    if (!target && win) {
        if (auto *openAct = win->findChild<QAction *>(QStringLiteral("menuLineagePlan"))) {
            openAct->trigger();
            target = win->findChild<LineagePlanPane *>();
        }
    }
    QTabWidget *hostTabs = nullptr;
    for (QWidget *cur = parentWidget(); cur; cur = cur->parentWidget()) {
        if (auto *tw = qobject_cast<QTabWidget *>(cur)) {
            hostTabs = tw;
            break;
        }
    }
    if (!target && hostTabs) {
        target = new LineagePlanPane;
        hostTabs->addTab(target, quesail::trText(QStringLiteral("血缘与计划对比")));
    }
    if (target) {
        target->openPlanOptimizationLoop(*profile, sql, sourceLabel);
        if (hostTabs && hostTabs->indexOf(target) >= 0)
            hostTabs->setCurrentWidget(target);
    }
}
