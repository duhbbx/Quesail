#include "redis_workspace_tools.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "components.hpp"
#include "editor_completion.hpp"
#include "export_paths.hpp"
#include "quesail/redis_commands.hpp"
#include "message_dialog.hpp"
#include "query_session_controller.hpp"
#include "result_model.hpp"
#include "result_grid.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QHeaderView>
#include <QKeyEvent>
#include <QListWidget>
#include <QMenu>
#include <QPainter>
#include <QPaintEvent>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QTabBar>
#include <QTableView>
#include <QTextCursor>
#include <algorithm>
#include <utility>

namespace {
using quesail::ui::Button;
using Icon = quesail::ui::QuickActionIcon;

bool sensitiveRedisCommand(const QString &command) {
    const auto parsed = quesail::parseRedisCommand(command);
    const auto verb = parsed.arguments.value(0).toUpper();
    const auto subcommand = parsed.arguments.value(1).toUpper();
    return verb == "AUTH" || verb == "HELLO" || (verb == "ACL" && subcommand == "SETUSER") ||
           (verb == "CONFIG" && subcommand == "SET") || verb == "MIGRATE";
}

QLabel *plainLabel(const QString &text = {}) {
    auto *label = new QLabel(text);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

QTableView *resultsTable(ResultModel *&model, const QString &name) {
    auto *table = new QTableView;
    table->setObjectName(name);
    model = new ResultModel(table);
    table->setModel(model);
    table->setAlternatingRowColors(true);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setStretchLastSection(true);
    return table;
}

quesail::ui::TextInput *textInput(const QString &name, const QString &placeholder, int maximum = 1024) {
    auto *input = new quesail::ui::TextInput;
    input->setObjectName(name);
    input->setPlaceholderText(placeholder);
    input->setAccessibleName(placeholder);
    input->setMaxLength(maximum);
    return input;
}

}
class RedisConsoleInput final : public quesail::ui::TextInput {
public:
    RedisConsoleInput(const quesail::ConnectionProfile &profile, const QString &database, QWidget *host)
        : TextInput(host), completion_([this] { return std::pair{text(), cursorPosition()}; }, this),
          suggestions_(new QListWidget(host)) {
        setObjectName("redisInlineInput");
        setAccessibleName("Redis 命令");
        setPlaceholderText("输入 Redis 命令，回车执行");
        setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        setMaxLength(32768);
        suggestions_->setObjectName("redisInlineSuggestions");
        suggestions_->setAccessibleName("Redis 命令补全");
        suggestions_->setFont(font());
        suggestions_->setFocusPolicy(Qt::NoFocus);
        suggestions_->setFrameShape(QFrame::NoFrame);
        quesail::ui::bindThemeRefresh(suggestions_, [this] {
            const auto &c = quesail::activeThemeSpec().colors;
            suggestions_->setStyleSheet(QStringLiteral(
                "QListWidget#redisInlineSuggestions { background: %1; border: 1px solid %2; border-radius: 3px; padding: 4px; outline: 0; }"
                "QListWidget#redisInlineSuggestions::item { padding: 4px 8px; border-radius: 2px; color: %3; }"
                "QListWidget#redisInlineSuggestions::item:hover { background: %4; }"
                "QListWidget#redisInlineSuggestions::item:selected { background: %5; color: %6; }")
                .arg(c.bgSurface, c.border, c.textPrimary, c.bgHover, c.bgSelected, c.textSelected));
        });
        suggestions_->hide();
        completion_.setContext(profile.driver, database, {}, false);
        connect(&completion_, &SqlCompletionController::cleared, suggestions_, &QWidget::hide);
        connect(&completion_, &SqlCompletionController::ready, this, [this](const EditorCompletionResult &result) {
            if (!hasFocus() || isReadOnly()) return;
            if (showHint) showHint(result.status);
            candidates_ = result.items;
            suggestions_->clear();
            for (const auto &item : candidates_) suggestions_->addItem(item.label);
            if (candidates_.isEmpty()) {
                suggestions_->hide();
                return;
            }
            suggestions_->setCurrentRow(0);
            const auto anchor = mapTo(parentWidget(), QPoint{});
            const auto height = qMin(anchor.y(), qMin(6, int(candidates_.size())) *
                suggestions_->sizeHintForRow(0) + 2 * suggestions_->frameWidth());
            if (height <= 0) return;
            suggestions_->setGeometry(anchor.x(), anchor.y() - height, width(), height);
            suggestions_->show();
            suggestions_->raise();
        });
        connect(suggestions_, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
            acceptSuggestion(suggestions_->row(item));
        });
        connect(this, &QLineEdit::cursorPositionChanged, this, [this] { completion_.invalidate(); });
        connect(this, &QLineEdit::textEdited, this, [this] {
            if (showHint) showHint({});
            QTimer::singleShot(0, this, [this] {
                if (hasFocus() && !isReadOnly()) completion_.request();
            });
        });
        connect(this, &QLineEdit::textChanged, this, [this](const QString &value) {
            if (value.isEmpty()) {
                completion_.invalidate();
                if (showHint) showHint({});
            }
        });
    }

    std::function<void()> execute;
    std::function<void(const QString &)> showHint;
    void remember(const QString &command) {
        if (!sensitiveRedisCommand(command) && (history_.isEmpty() || history_.last() != command)) {
            history_ << command;
            if (history_.size() > 100) history_.removeFirst();
        }
        historyPosition_ = history_.size();
        historyDraft_.clear();
    }
    void setRedisKeys(QVector<QByteArray> keys) { completion_.setRedisKeys(std::move(keys)); }

protected:
    void focusOutEvent(QFocusEvent *event) override {
        completion_.invalidate();
        QLineEdit::focusOutEvent(event);
    }
    void keyPressEvent(QKeyEvent *event) override {
        const auto key = event->key();
        const auto modifiers = event->modifiers();
        const bool enter = key == Qt::Key_Return || key == Qt::Key_Enter;
        if (!isReadOnly()) {
            const auto maskedModifiers = modifiers &
                (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier | Qt::ShiftModifier);
            const bool manualCompletion =
                (key == Qt::Key_Space && (maskedModifiers & (Qt::ControlModifier | Qt::MetaModifier)) &&
                 !(maskedModifiers & ~(Qt::ControlModifier | Qt::MetaModifier))) ||
#ifdef Q_OS_MACOS
                (key == Qt::Key_Space && maskedModifiers == Qt::AltModifier) ||
#endif
                ((key == Qt::Key_Slash || key == Qt::Key_division) && maskedModifiers == Qt::AltModifier) ||
                (key == Qt::Key_Escape && maskedModifiers == Qt::AltModifier);
            if (manualCompletion) {
                completion_.request(SqlCompletionController::Activation::Manual);
                return;
            }
            if (suggestions_->isVisible() && modifiers == Qt::NoModifier) {
                if (key == Qt::Key_Escape) {
                    completion_.invalidate();
                    return;
                }
                if (enter || key == Qt::Key_Tab) {
                    acceptSuggestion(suggestions_->currentRow());
                    return;
                }
                if (key == Qt::Key_Up || key == Qt::Key_Down) {
                    const int delta = key == Qt::Key_Down ? 1 : -1;
                    suggestions_->setCurrentRow(qBound(0, suggestions_->currentRow() + delta,
                                                      suggestions_->count() - 1));
                    return;
                }
            }
            if ((key == Qt::Key_Up || key == Qt::Key_Down) && modifiers == Qt::NoModifier && !history_.isEmpty()) {
                if (historyPosition_ == history_.size()) historyDraft_ = text();
                const int delta = key == Qt::Key_Up ? -1 : 1;
                historyPosition_ = qBound(0, historyPosition_ + delta, int(history_.size()));
                setText(historyPosition_ == history_.size() ? historyDraft_ : history_.at(historyPosition_));
                return;
            }
            if (enter && execute) {
                execute();
                return;
            }
        }
        QLineEdit::keyPressEvent(event);
    }

private:
    void acceptSuggestion(int index) {
        if (index < 0 || index >= candidates_.size()) return;
        const auto candidate = candidates_.at(index);
        auto contents = text();
        if (candidate.begin < 0 || candidate.end < candidate.begin || candidate.end > contents.size()) return;
        contents.replace(candidate.begin, candidate.end - candidate.begin, candidate.insertText);
        setText(contents);
        setCursorPosition(candidate.begin + candidate.cursor);
        completion_.invalidate();
    }

    SqlCompletionController completion_;
    QListWidget *suggestions_;
    QVector<EditorCompletionItem> candidates_;
    QStringList history_;
    QString historyDraft_;
    int historyPosition_ = 0;
};

RedisClusterSlotsBar::RedisClusterSlotsBar(QWidget *parent) : QWidget(parent) {
    setObjectName("redisClusterSlotsBar");
    setAccessibleName("集群槽位分布条");
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

void RedisClusterSlotsBar::setSummary(const quesail::RedisClusterSlotSummary &summary) {
    summary_ = summary;
    if (summary_.ranges.isEmpty()) {
        setToolTip(QStringLiteral("暂无集群槽位数据"));
    } else {
        setToolTip(quesail::trText(QStringLiteral("已覆盖 %1 / %2 槽位 · %3 主分片 · %4 副本"))
                       .arg(summary_.coveredSlots)
                       .arg(summary_.totalSlots)
                       .arg(summary_.masterCount)
                       .arg(summary_.replicaCount));
    }
    update();
}

QSize RedisClusterSlotsBar::sizeHint() const {
    return QSize(420, 34);
}

QSize RedisClusterSlotsBar::minimumSizeHint() const {
    return QSize(160, 28);
}

void RedisClusterSlotsBar::paintEvent(QPaintEvent *event) {
    Q_UNUSED(event);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, true);

    const auto &c = quesail::activeThemeSpec().colors;
    auto resolveColor = [](const QString &token, const QColor &fallback) {
        QColor color(token);
        return color.isValid() ? color : fallback;
    };

    const QColor bgColor = resolveColor(c.bgSubtle, palette().color(QPalette::Window));
    const QColor borderColor = resolveColor(c.border, palette().color(QPalette::Mid));
    const QColor textMuted = resolveColor(c.textMuted, palette().color(QPalette::PlaceholderText));
    const QColor accentFallback = resolveColor(c.accent, palette().color(QPalette::Highlight));

    const QRectF outer = rect().adjusted(1, 1, -1, -1);
    painter.setPen(QPen(borderColor, 1.0));
    painter.setBrush(bgColor);
    painter.drawRoundedRect(outer, 3.0, 3.0);

    const QRectF inner = outer.adjusted(3.0, 3.0, -3.0, -3.0);
    if (inner.width() <= 4.0 || inner.height() <= 4.0)
        return;

    if (summary_.ranges.isEmpty()) {
        painter.setPen(textMuted);
        painter.drawText(inner, Qt::AlignCenter, quesail::trText(QStringLiteral("暂无集群槽位数据")));
        return;
    }

    const QStringList paletteTokens = {
        c.accent, c.success, c.warning, c.danger,
        c.badgeProdFg, c.badgeStagingFg, c.badgeTestFg, c.badgeDevFg
    };
    QVector<QColor> shardColors;
    shardColors.reserve(paletteTokens.size());
    for (const QString &tok : paletteTokens) {
        const QColor col(tok);
        if (col.isValid())
            shardColors.append(col);
    }
    if (shardColors.isEmpty())
        shardColors.append(accentFallback);

    QHash<QString, QColor> masterColorMap;
    int nextShardIdx = 0;

    painter.save();
    QPainterPath clipPath;
    clipPath.addRoundedRect(inner, 4.0, 4.0);
    painter.setClipPath(clipPath);
    painter.setPen(Qt::NoPen);

    const double totalSlots = double(qMax(1, summary_.totalSlots));
    for (const auto &range : std::as_const(summary_.ranges)) {
        if (range.endSlot < range.startSlot || range.startSlot < 0)
            continue;
        const QString masterKey = range.masterEndpoint().isEmpty()
            ? QString::number(nextShardIdx)
            : range.masterEndpoint();
        if (!masterColorMap.contains(masterKey)) {
            QColor base = shardColors.at(nextShardIdx % shardColors.size());
            if (nextShardIdx >= shardColors.size())
                base = (nextShardIdx / shardColors.size()) % 2 ? base.lighter(118) : base.darker(118);
            masterColorMap.insert(masterKey, base);
            ++nextShardIdx;
        }
        const double x0 = inner.left() + (double(range.startSlot) / totalSlots) * inner.width();
        const double x1 = inner.left() + (double(range.endSlot + 1) / totalSlots) * inner.width();
        const double w = qMax(1.0, x1 - x0);
        painter.setBrush(masterColorMap.value(masterKey));
        painter.drawRect(QRectF(x0, inner.top(), w, inner.height()));
    }
    painter.restore();
}

void RedisClusterSlotsBar::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (!event)
        return;
    const auto type = event->type();
    if (type == QEvent::PaletteChange || type == QEvent::ApplicationPaletteChange ||
        type == QEvent::StyleChange || type == QEvent::ThemeChange) {
        update();
    }
}

RedisWorkspaceTools::RedisWorkspaceTools(QWidget *details, const quesail::ConnectionProfile &profile,
                                         quesail::QueryService &service, Resolve resolve,
                                         std::function<void(QVector<QByteArray>)> openExternal, QWidget *parent)
    : QTabWidget(parent), service_(&service), resolve_(std::move(resolve)), profileId_(profile.id),
      database_(profile.database.isEmpty() ? QStringLiteral("0") : profile.database),
      readOnly_(profile.readOnly), standalone_(!details),
      isCluster_(profile.redis.mode == quesail::RedisMode::Cluster) {
    setObjectName("redisWorkspaceTools");
    setDocumentMode(true);
    pageIndices_.fill(-1);
    for (auto &id : sessions_) id = QuerySessionController::createLocalResultSessionId();
    if (details)
        pageIndices_[int(RedisWorkspaceToolsPage::Details)] = addTab(details, quesail::ui::quickActionIcon(Icon::Key, false), "键详情");
    createConsole(profile, std::move(openExternal));
    pageIndices_[int(RedisWorkspaceToolsPage::Console)] = count() - 1;
    if (standalone_) tabBar()->hide();
    else {
        createPubSub();
        pageIndices_[int(RedisWorkspaceToolsPage::PubSub)] = count() - 1;
        createSlowLog();
        pageIndices_[int(RedisWorkspaceToolsPage::SlowLog)] = count() - 1;
        createBigKeys();
        pageIndices_[int(RedisWorkspaceToolsPage::BigKeys)] = count() - 1;
        createBatchTtl();
        pageIndices_[int(RedisWorkspaceToolsPage::BatchTtl)] = count() - 1;
        createStreams();
        pageIndices_[int(RedisWorkspaceToolsPage::Streams)] = count() - 1;
        createClusterMonitor();
        pageIndices_[int(RedisWorkspaceToolsPage::ClusterMonitor)] = count() - 1;
    }
    connect(&service, &quesail::QueryService::completed, this, &RedisWorkspaceTools::completed);
    connect(&service, &quesail::QueryService::previewReady, this, &RedisWorkspaceTools::previewUpdated);
    applyThemeRefresh();
}

RedisWorkspaceTools::~RedisWorkspaceTools() { disconnectSessions(); }

void RedisWorkspaceTools::disconnectSessions() {
    monitorPollTimer_.stop();
    monitorActive_ = false;
    bigKeyPhase_ = BigKeyPhase::Idle;
    ttlPhase_ = BatchTtlPhase::Idle;
    streamPhase_ = StreamPhase::Idle;
    clusterPhase_ = ClusterPhase::Idle;
    if (!standalone_) disconnectPubSub();
    for (const auto lane : {Console, SlowLog, BigKeys, BatchTtl, Streams, ClusterMonitor}) {
        if (service_) service_->disconnectSession(profileId_, database_, sessions_[lane]);
        sessions_[lane] = QuerySessionController::createLocalResultSessionId();
        busy_[lane] = false;
    }
    updateBigKeyControls();
    updateBatchTtlControls();
    updateStreamControls();
    updateClusterMonitorControls();
}

void RedisWorkspaceTools::openConsole() {
    openPage(RedisWorkspaceToolsPage::Console);
}

int RedisWorkspaceTools::pageTabIndex(RedisWorkspaceToolsPage page) const {
    const int idx = int(page);
    if (idx < 0 || idx >= int(pageIndices_.size())) return -1;
    return pageIndices_[size_t(idx)];
}

void RedisWorkspaceTools::openPage(RedisWorkspaceToolsPage page) {
    const int idx = pageTabIndex(page);
    if (idx < 0 || idx >= count()) return;
    setCurrentIndex(idx);
    if (page == RedisWorkspaceToolsPage::Console && input_)
        input_->setFocus();
}

RedisWorkspaceToolsPage RedisWorkspaceTools::currentPage() const {
    const int idx = currentIndex();
    for (int i = 0; i < int(pageIndices_.size()); ++i) {
        if (pageIndices_[size_t(i)] == idx)
            return RedisWorkspaceToolsPage(i);
    }
    return standalone_ ? RedisWorkspaceToolsPage::Console : RedisWorkspaceToolsPage::Details;
}

void RedisWorkspaceTools::openPageByKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("details")) openPage(RedisWorkspaceToolsPage::Details);
    else if (k == QLatin1String("console")) openPage(RedisWorkspaceToolsPage::Console);
    else if (k == QLatin1String("pubsub")) openPage(RedisWorkspaceToolsPage::PubSub);
    else if (k == QLatin1String("slowlog")) openPage(RedisWorkspaceToolsPage::SlowLog);
    else if (k == QLatin1String("bigkeys")) openPage(RedisWorkspaceToolsPage::BigKeys);
    else if (k == QLatin1String("batchttl")) openPage(RedisWorkspaceToolsPage::BatchTtl);
    else if (k == QLatin1String("streams")) openPage(RedisWorkspaceToolsPage::Streams);
    else if (k == QLatin1String("clustermonitor")) openPage(RedisWorkspaceToolsPage::ClusterMonitor);
}

QString RedisWorkspaceTools::currentPageKey() const {
    switch (currentPage()) {
    case RedisWorkspaceToolsPage::Details: return QStringLiteral("details");
    case RedisWorkspaceToolsPage::Console: return QStringLiteral("console");
    case RedisWorkspaceToolsPage::PubSub: return QStringLiteral("pubsub");
    case RedisWorkspaceToolsPage::SlowLog: return QStringLiteral("slowlog");
    case RedisWorkspaceToolsPage::BigKeys: return QStringLiteral("bigkeys");
    case RedisWorkspaceToolsPage::BatchTtl: return QStringLiteral("batchttl");
    case RedisWorkspaceToolsPage::Streams: return QStringLiteral("streams");
    case RedisWorkspaceToolsPage::ClusterMonitor: return QStringLiteral("clustermonitor");
    }
    return QStringLiteral("details");
}

void RedisWorkspaceTools::changeEvent(QEvent *event) {
    QTabWidget::changeEvent(event);
    if (!event) return;
    const auto type = event->type();
    if (type == QEvent::PaletteChange || type == QEvent::ApplicationPaletteChange ||
        type == QEvent::StyleChange || type == QEvent::ThemeChange) {
        applyThemeRefresh();
    }
}

void RedisWorkspaceTools::applyThemeRefresh() {
    const auto &c = quesail::activeThemeSpec().colors;
    const QString tileStyle = QStringLiteral(
        "QFrame#redisBigKeyKpiTile { background: %1; border: 1px solid %2; border-radius: 3px; }")
        .arg(c.bgSubtle, c.borderSubtle);
    for (QFrame *tile : std::as_const(bigKeyKpiTiles_)) {
        if (tile) tile->setStyleSheet(tileStyle);
    }
    if (slotsBar_) slotsBar_->update();
}

void RedisWorkspaceTools::runConsole() {
    sendConsole();
}

void RedisWorkspaceTools::setCommandDraft(const QString &draft) {
    if (!draft.contains('\n')) input_->setText(draft);
}

QString RedisWorkspaceTools::commandDraft() const {
    const auto command = input_->text();
    return sensitiveRedisCommand(command) ? QString{} : command;
}

void RedisWorkspaceTools::setKeys(QVector<QByteArray> keys) {
    if (keys_ == keys) return;
    keys_ = std::move(keys);
    input_->setRedisKeys(keys_);
    if (streamKey_) {
        const QString current = streamKey_->currentText();
        const QSignalBlocker blocker(streamKey_);
        streamKey_->clear();
        for (const auto &k : std::as_const(keys_))
            streamKey_->addItem(quesail::formatRedisDisplayKey(k), k);
        streamKey_->setCurrentText(current);
    }
}

bool RedisWorkspaceTools::submit(Lane lane, const QString &command, std::optional<Request> request) {
    if (!service_ || busy_[lane]) return false;
    const auto target = resolve_();
    if (!target) return false;
    return submitResolved(lane, *target, command, std::move(request));
}

bool RedisWorkspaceTools::submitResolved(Lane lane, quesail::ConnectionProfile profile, const QString &command,
                                         std::optional<Request> request, bool confirmedFlush) {
    if (!service_ || busy_[lane]) return false;
    profile.database = database_;
    profile.readOnly |= readOnly_;
    profile.advanced.initialSql.clear();
    quesail::QueryExecutionOptions options;
    options.sessionId = sessions_[lane];
    options.confirmedRedisFlush = confirmedFlush;
    options.redisOperation = std::move(request);
    quesail::QueryLimits limits;
    limits.maxRows = lane == Console ? consoleLimit_->value()
        : (lane == SlowLog || lane == BigKeys || lane == Streams || lane == ClusterMonitor) ? 1000
        : lane == BatchTtl ? 5000 : 128;
    limits.maxBytes = 2 * 1024 * 1024;
    limits.maxCellBytes = 8192;
    if (!service_->run(profile, command, limits, options)) return false;
    busy_[lane] = true;
    return true;
}

bool RedisWorkspaceTools::submitScan(Lane lane, const quesail::RedisScanRequest &scan, int maxRows) {
    if (!service_ || busy_[lane]) return false;
    const auto target = resolve_();
    if (!target) return false;
    auto profile = *target;
    profile.database = database_;
    profile.readOnly |= readOnly_;
    profile.advanced.initialSql.clear();
    quesail::QueryExecutionOptions options;
    options.sessionId = sessions_[lane];
    options.redisScan = scan;
    quesail::QueryLimits limits;
    limits.maxRows = qBound(1, maxRows, 100);
    limits.maxBytes = 2 * 1024 * 1024;
    limits.maxCellBytes = 8192;
    if (!service_->run(profile, {}, limits, options)) return false;
    busy_[lane] = true;
    return true;
}

void RedisWorkspaceTools::createConsole(const quesail::ConnectionProfile &profile,
                                        std::function<void(QVector<QByteArray>)> openExternal) {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(4, 6, 4, 2);
    auto *actions = new QHBoxLayout;
    quesail::ui::compactToolbarRow(actions, 0, 0, 0);
    if (readOnly_) actions->addWidget(plainLabel("只读"));
    consoleReplay_=new Button("重新运行", "redisConsoleReplay", Icon::Refresh);
    consoleReplay_->setEnabled(false);
    consoleReplay_->setToolTip("重新运行最近一次可重复的读取命令");
    actions->addWidget(consoleReplay_);
    connect(consoleReplay_,&Button::clicked,this,[this] { executeCommands(replayCommand_); });
    consoleLimit_=new quesail::ui::NumberInput;
    consoleLimit_->setObjectName("redisConsoleRowLimit");
    consoleLimit_->setAccessibleName("每条命令的返回行数上限");
    consoleLimit_->setRange(1,5000);
    consoleLimit_->setValue(128);
    actions->addWidget(plainLabel("行数上限"));
    actions->addWidget(consoleLimit_);
    actions->addStretch();
    if (openExternal) {
        auto *external = new Button("独立标签", "redisExternalConsole", Icon::NewQuery);
        connect(external, &Button::clicked, this, [this, openExternal = std::move(openExternal)] { openExternal(keys_); });
        actions->addWidget(external);
    }
    if (standalone_) {
        auto *batch = new Button("多条命令", "redisConsoleBatch", Icon::Run);
        connect(batch, &Button::clicked, this, [this] {
            if (busy_[Console]) return;
            quesail::ui::Dialog dialog(this);
            dialog.setWindowTitle("运行 Redis 命令");
            dialog.resize(580, 330);
            auto *layout = new QVBoxLayout(&dialog);
            auto *script = new quesail::ui::MultiLineInput;
            script->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
            script->setPlaceholderText("每行一条 Redis 命令");
            layout->addWidget(script, 1);
            auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
            buttons->button(QDialogButtonBox::Ok)->setText("运行");
            layout->addWidget(buttons);
            connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
            connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
            if (dialog.exec() == QDialog::Accepted) executeCommands(script->toPlainText().trimmed());
        });
        actions->addWidget(batch);
    }
    auto *clear = new Button("清屏", "redisClearConsole", Icon::Erase);
    actions->addWidget(clear);
    layout->addLayout(actions);
    console_ = new quesail::ui::MultiLineInput;
    console_->setObjectName("redisInlineConsole");
    console_->setAccessibleName("Redis 命令输出");
    console_->setReadOnly(true);
    console_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    console_->setMaximumBlockCount(1000);
    console_->setStyleSheet("#redisInlineConsole { background: #152534; color: #deedf6; border: 1px solid #40576a; padding: 6px; }");
    outputTabs_=new QTabWidget;
    outputTabs_->setObjectName("redisConsoleOutputTabs");
    outputTabs_->addTab(console_,"输出");
    auto* resultPage=new QWidget;
    auto* resultLayout=new QVBoxLayout(resultPage);
    resultLayout->setContentsMargins(4,4,4,4);
    auto* resultToolbar=new QHBoxLayout;
    consoleResults_=new quesail::ui::Select;
    consoleResults_->setObjectName("redisConsoleResultPicker");
    consoleResults_->setAccessibleName("Redis 结果集");
    resultToolbar->addWidget(consoleResults_);
    consoleResultStatus_=new quesail::ui::SingleLineStatusLabel;
    resultToolbar->addWidget(consoleResultStatus_,1);
    resultLayout->addLayout(resultToolbar);
    auto* resultGrid=new quesail::ui::ObjectGrid;
    resultGrid->setObjectName("redisConsoleResultGrid");
    consoleResultModel_=new ResultModel(resultGrid);
    resultGrid->setModel(consoleResultModel_);
    quesail::ui::configureResultGrid(resultGrid);
    resultGrid->setColumnWidth(1,360);
    resultLayout->addWidget(resultGrid,1);
    auto* columns=new Button("字段筛选","redisResultColumns",Icon::Filter);
    connect(columns,&Button::clicked,this,[resultGrid] { quesail::ui::editResultColumns(*resultGrid); });
    resultToolbar->addWidget(columns);
    auto* jump=new Button("跳转列","redisResultJumpColumn",Icon::Search);
    connect(jump,&Button::clicked,this,[resultGrid] { quesail::ui::jumpToResultColumn(*resultGrid); });
    resultToolbar->addWidget(jump);
    auto* exportResult=new Button("导出","redisResultExport",Icon::Export);
    connect(exportResult,&Button::clicked,this,[this, context=quesail::ui::exportContext(profile,database_), driver=profile.driver] {
        const auto index=consoleResults_->currentIndex();
        if (index<0 || index>=resultPages_.size()) return;
        try {
            const auto path=quesail::ui::exportCachedResult(this,resultPages_[index],context,"Redis 命令结果",driver,{});
            if (!path.isEmpty()) consoleResultStatus_->setText("已提交导出任务");
        } catch (const std::exception& error) {
            consoleResultStatus_->setText(QString::fromUtf8(error.what()));
        }
    });
    resultToolbar->addWidget(exportResult);
    consoleResultStatus_->setText("当前尚无可展示的表格结果。运行 Redis 命令后可在此查看结果。");
    outputTabs_->addTab(resultPage,"表格");
    layout->addWidget(outputTabs_,1);
    connect(consoleResults_, qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int index) {
        if (index<0 || index>=resultPages_.size()) {
            consoleResultModel_->setResult({});
            consoleResultStatus_->setText("当前尚无可展示的表格结果。运行 Redis 命令后可在此查看结果。");
            return;
        }
        const auto& result=resultPages_[index];
        consoleResultModel_->setResult(result);
        consoleResultStatus_->setText(quesail::trText(QString("%1 行%2")).arg(result.rows.size()).arg(
            result.truncated || result.cellTruncated ? quesail::trText(QStringLiteral(" · 已达到输出上限")) : QString()));
    });
    connect(clear,&Button::clicked,this,[this] {
        console_->clear();
        resultPages_.clear();
        consoleResults_->clear();
        consoleResults_->setVisible(false);
        consoleResultModel_->setResult({});
        consoleResultStatus_->setText("当前尚无可展示的表格结果。运行 Redis 命令后可在此查看结果。");
    });

    auto *entry = new QHBoxLayout;
    auto *prompt = plainLabel(QString("db%1>").arg(database_));
    prompt->setObjectName("redisInlinePrompt");
    prompt->setFont(console_->font());
    entry->addWidget(prompt);
    auto *editor = new RedisConsoleInput(profile, database_, page);
    input_ = editor;
    editor->execute = [this] { sendConsole(); };
    entry->addWidget(editor, 1);
    consoleRun_ = new Button("运行", "redisInlineRun", Icon::Run);
    consoleStop_ = new Button("停止", "redisInlineStop", Icon::Stop);
    consoleStop_->setEnabled(false);
    connect(consoleRun_, &Button::clicked, this, &RedisWorkspaceTools::sendConsole);
    connect(consoleStop_, &Button::clicked, this, [this] {
        if (service_) service_->cancelQuery(profileId_, database_, sessions_[Console]);
    });
    entry->addWidget(consoleRun_);
    entry->addWidget(consoleStop_);
    layout->addLayout(entry);
    auto *hint = plainLabel();
    hint->setObjectName("redisInlineHint");
    hint->setFont(console_->font());
    hint->setMinimumHeight(hint->fontMetrics().height());
    layout->addWidget(hint);
    editor->showHint = [hint](const QString &detail) {
        hint->setText(detail.startsWith("Redis ") ? QString{} : detail);
    };
    addTab(page, quesail::ui::quickActionIcon(Icon::Terminal, false), "命令行");
}

void RedisWorkspaceTools::sendConsole() {
    executeCommands(input_->text().trimmed());
}

void RedisWorkspaceTools::executeCommands(const QString &command) {
    if (busy_[Console]) return;
    if (command.isEmpty()) return;
    if (command.toUtf8().size() > 65536) {
        appendConsole("命令超过 64 KiB", QColor("#ffc0a9"));
        return;
    }
    using Command = quesail::RedisConsoleCommand;
    const auto lines = command.split('\n');
    bool flushDatabase = false;
    bool flushInstance = false;
    bool canReplay=true;
    for (const auto &line : lines) {
        const auto parsed = quesail::parseRedisCommand(line);
        if (!parsed.error.isEmpty()) {
            appendConsole(parsed.error, QColor("#ffc0a9"));
            return;
        }
        if (!parsed.arguments.isEmpty())
            canReplay &= quesail::isRedisReadCommand(parsed.arguments) &&
                quesail::classifyRedisConsoleCommand(parsed)==Command::Ordinary;
        switch (quesail::classifyRedisConsoleCommand(parsed)) {
        case Command::FlushDatabase: flushDatabase = true; break;
        case Command::FlushInstance: flushInstance = true; break;
        case Command::SwitchDatabase:
        case Command::Ordinary: break;
        }
    }
    const auto target = resolve_();
    if (!target) return;
    const bool needsConfirmation = flushDatabase || flushInstance;
    if (needsConfirmation) {
        if (readOnly_ || target->readOnly) {
            appendConsole("Redis 只读连接不能执行清库。", QColor("#ffc0a9"));
            return;
        }
        QStringList commands;
        if (flushDatabase) commands << "FLUSHDB";
        if (flushInstance) commands << "FLUSHALL";
        const auto node = target->redis.mode == quesail::RedisMode::Cluster
            ? QStringLiteral("集群命令连接所在节点的")
            : target->redis.mode == quesail::RedisMode::Sentinel ? QStringLiteral("当前主节点的") : QString{};
        const auto scope = flushInstance ? quesail::trText(QString("清空%1所有逻辑库的键。")).arg(node)
                                         : quesail::trText(QString("清空%1db%2 中的所有键。")).arg(node, database_);
        const auto message = quesail::trText(QString("%1（%2:%3）\n%4 将%5\n此操作无法撤销。"))
            .arg(target->name, target->host).arg(target->port).arg(commands.join("、"), scope);
        if (quesail::ui::MessageDialog::warning(this, "确认 Redis 清库", message,
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) {
            appendConsole("已取消清库，命令未发送。");
            return;
        }
    }
    if (!submitResolved(Console, *target, command, {}, needsConfirmation)) {
        appendConsole("连接暂不可用，请稍后重试", QColor("#ffc0a9"));
        return;
    }
    replayCommand_=canReplay ? command : QString{};
    consoleReplay_->setEnabled(false);
    QStringList transcript;
    for (const auto &line : lines) {
        if (line.trimmed().isEmpty()) continue;
        const auto parsed = quesail::parseRedisCommand(line);
        const auto verb = parsed.arguments.value(0).toUpper();
        const auto shown = sensitiveRedisCommand(line) ? QString::fromLatin1(verb) + " ••••" : line;
        if (lines.size() == 1) input_->remember(line);
        transcript << QString("db%1> %2").arg(database_, shown);
    }
    appendConsole(transcript.join('\n'), QColor("#91dfcc"));
    input_->clear();
    input_->setReadOnly(true);
    consoleRun_->setEnabled(false);
    consoleStop_->setEnabled(true);
}

void RedisWorkspaceTools::appendConsole(const QString &text, const QColor &color) {
    auto cursor = console_->textCursor();
    cursor.movePosition(QTextCursor::End);
    QTextCharFormat style;
    style.setForeground(color.isValid() ? color : QColor("#deedf6"));
    cursor.insertText(text + '\n', style);
    constexpr int consoleBudget = 512 * 1024;
    const auto excess = console_->document()->characterCount() - consoleBudget;
    if (excess > 0) {
        QTextCursor trim(console_->document());
        trim.setPosition(excess, QTextCursor::KeepAnchor);
        trim.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        trim.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
        trim.removeSelectedText();
    }
    console_->verticalScrollBar()->setValue(console_->verticalScrollBar()->maximum());
}

void RedisWorkspaceTools::createPubSub() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(4, 6, 4, 2);
    auto *header = new QHBoxLayout;
    pubStatus_ = new quesail::ui::SingleLineStatusLabel(quesail::trText(QStringLiteral("未连接")));
    pubStatus_->setObjectName("redisPubStatus");
    header->addWidget(pubStatus_, 1);
    pubConnect_ = new Button("连接", "redisPubConnect", Icon::Plug);
    header->addWidget(pubConnect_);
    layout->addLayout(header);
    connect(pubConnect_, &Button::clicked, this, [this] {
        if (pubConnected_) disconnectPubSub();
        else requestPubSub(Operation::PubSubOpen);
    });

    auto *channels = new QHBoxLayout;
    channel_ = textInput("redisPubChannel", "频道名称");
    subscribe_ = new Button("订阅频道", "redisSubscribe", Icon::Add);
    channels->addWidget(channel_, 1);
    channels->addWidget(subscribe_);
    layout->addLayout(channels);
    connect(subscribe_, &Button::clicked, this, [this] {
        if (!channel_->text().isEmpty()) requestPubSub(Operation::PubSubSubscribe, channel_->text().toUtf8());
    });
    auto *patterns = new QHBoxLayout;
    pattern_ = textInput("redisPubPattern", "频道模式，如 events:*");
    subscribePattern_ = new Button("订阅模式", "redisSubscribePattern", Icon::Add);
    patterns->addWidget(pattern_, 1);
    patterns->addWidget(subscribePattern_);
    layout->addLayout(patterns);
    connect(subscribePattern_, &Button::clicked, this, [this] {
        if (!pattern_->text().isEmpty()) requestPubSub(Operation::PubSubSubscribe, pattern_->text().toUtf8(), {}, true);
    });

    auto *messagesHeader = new QHBoxLayout;
    messagesHeader->addWidget(plainLabel("收到的消息"), 1);
    auto *clear = new Button("清空", "redisClearMessages", Icon::Erase);
    messagesHeader->addWidget(clear);
    layout->addLayout(messagesHeader);
    layout->addWidget(resultsTable(messages_, "redisMessageResults"), 1);
    messageBuffer_.columns = QStringList{"接收时间", "频道", "模式", "消息"};
    messages_->setResult(messageBuffer_);
    connect(clear, &Button::clicked, this, [this] {
        messageBuffer_.rows.clear();
        messages_->setResult(messageBuffer_);
    });

    auto *send = new QHBoxLayout;
    publishChannel_ = textInput("redisPublishChannel", "发布频道");
    message_ = textInput("redisPublishMessage", "消息内容", 32768);
    publish_ = new Button("发布", "redisPublish", Icon::Run);
    send->addWidget(publishChannel_, 1);
    send->addWidget(message_, 2);
    send->addWidget(publish_);
    layout->addLayout(send);
    connect(publish_, &Button::clicked, this, [this] {
        if (!publishChannel_->text().isEmpty())
            requestPubSub(Operation::PubSubPublish, publishChannel_->text().toUtf8(), message_->text().toUtf8());
    });
    addTab(page, quesail::ui::quickActionIcon(Icon::Network, false), "发布／订阅");
    pubTimer_.setInterval(300);
    connect(&pubTimer_, &QTimer::timeout, this, [this] {
        if (pubConnected_ && !busy_[PubSub]) requestPubSub(Operation::PubSubRead);
    });
    updatePubSubControls();
}

void RedisWorkspaceTools::requestPubSub(Operation op, QByteArray channel, QByteArray payload, bool pattern) {
    Request request;
    request.operation = op;
    request.field = std::move(channel);
    request.value = std::move(payload);
    request.number = pattern ? 1 : 0;
    if (busy_[PubSub]) {
        if (currentPubOp_ == Operation::PubSubRead && op != Operation::PubSubRead)
            queuedPubSub_ = std::move(request);
        return;
    }
    if (!submit(PubSub, {}, request)) {
        if (op != Operation::PubSubRead) pubStatus_->setText("连接暂不可用，请稍后重试");
        return;
    }
    currentPubOp_ = op;
    updatePubSubControls();
}

void RedisWorkspaceTools::disconnectPubSub() {
    pubTimer_.stop();
    queuedPubSub_.reset();
    if (service_) service_->disconnectSession(profileId_, database_, sessions_[PubSub]);
    sessions_[PubSub] = QuerySessionController::createLocalResultSessionId();
    busy_[PubSub] = false;
    pubConnected_ = false;
    pubStatus_->setText("未连接");
    updatePubSubControls();
}

void RedisWorkspaceTools::updatePubSubControls() {
    const bool opening = busy_[PubSub] && currentPubOp_ == Operation::PubSubOpen;
    const bool actionable = pubConnected_ && (!busy_[PubSub] || currentPubOp_ == Operation::PubSubRead);
    pubConnect_->setText(pubConnected_ ? "断开" : opening ? "连接中" : "连接");
    pubConnect_->setEnabled(!opening);
    subscribe_->setEnabled(actionable);
    subscribePattern_->setEnabled(actionable);
    publish_->setEnabled(actionable && !readOnly_);
    publishChannel_->setEnabled(!readOnly_);
    message_->setEnabled(!readOnly_);
}

void RedisWorkspaceTools::createSlowLog() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(4, 6, 4, 2);
    auto *actions = new QHBoxLayout;
    quesail::ui::compactToolbarRow(actions, 0, 0, 0);
    actions->addWidget(plainLabel("条数"));
    slowCount_ = new quesail::ui::NumberInput;
    slowCount_->setAccessibleName("慢日志条数");
    slowCount_->setRange(1, 500);
    slowCount_->setValue(100);
    actions->addWidget(slowCount_);
    actions->addStretch();
    slowRun_ = new Button("读取慢日志", "redisLoadSlowLog", Icon::Refresh);
    actions->addWidget(slowRun_);
    layout->addLayout(actions);
    slowStatus_ = plainLabel("按需读取实例的慢日志");
    slowStatus_->setObjectName("redisSlowLogStatus");
    layout->addWidget(slowStatus_);
    layout->addWidget(resultsTable(slowLog_, "redisSlowLogResults"), 1);
    connect(slowRun_, &Button::clicked, this, [this] {
        Request request;
        request.operation = Operation::SlowLog;
        request.number = slowCount_->value();
        if (submit(SlowLog, {}, request)) {
            slowRun_->setEnabled(false);
            slowStatus_->setText("正在读取慢日志…");
        } else {
            slowStatus_->setText("连接暂不可用，请稍后重试");
        }
    });
    addTab(page, quesail::ui::quickActionIcon(Icon::Document, false), "慢日志");
}

void RedisWorkspaceTools::previewUpdated(const QString &sessionId, const quesail::QueryResult &batch) {
    if (sessionId != sessions_[ClusterMonitor] || clusterPhase_ != ClusterPhase::MonitoringStream)
        return;
    const int cap = monitorCap_ ? monitorCap_->currentData().toInt() : quesail::kRedisMonitorMaxEntries;
    for (const auto &row : batch.rows) {
        if (monitorCollectedSinceStart_ >= cap)
            break;
        quesail::RedisMonitorEntry entry;
        entry.timestamp = row.value(0).toString();
        entry.client = row.value(1).toString();
        entry.command = row.value(2).toString();
        entry.rawLine = QStringLiteral("%1 %2 %3").arg(entry.timestamp, entry.client, entry.command);
        monitorBuffer_.push(std::move(entry));
        ++monitorCollectedSinceStart_;
    }
    refreshMonitorTable();
    if (monitorCollectedSinceStart_ >= cap && service_) {
        service_->cancelQuery(profileId_, database_, sessions_[ClusterMonitor]);
        monitorActive_ = false;
        monitorStatus_->setText(quesail::trText(QStringLiteral("命令流已达到上限 %1 条，已自动停止")).arg(cap));
        updateClusterMonitorControls();
    }
}

void RedisWorkspaceTools::createBigKeys() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(4, 6, 4, 2);

    auto *actions = new QHBoxLayout;
    quesail::ui::compactToolbarRow(actions, 0, 0, 0);
    bigKeyPrefix_ = textInput("redisBigKeyPrefix", "键前缀或模式，如 user:*");
    actions->addWidget(bigKeyPrefix_, 1);
    actions->addWidget(plainLabel("采样上限"));
    bigKeySampleCap_ = new quesail::ui::Select;
    bigKeySampleCap_->setObjectName("redisBigKeySampleCap");
    bigKeySampleCap_->setAccessibleName("采样上限");
    for (int cap : {200, 500, 1000, 2000})
        bigKeySampleCap_->addItem(QString::number(cap), cap);
    bigKeySampleCap_->setCurrentIndex(1);
    actions->addWidget(bigKeySampleCap_);
    bigKeyStart_ = new Button("开始采样", "redisBigKeyStart", Icon::Search);
    bigKeyStop_ = new Button("停止", "redisBigKeyStop", Icon::Stop);
    actions->addWidget(bigKeyStart_);
    actions->addWidget(bigKeyStop_);
    layout->addLayout(actions);

    auto *kpiRow = new QHBoxLayout;
    kpiRow->setSpacing(6);
    const auto makeTile = [this, kpiRow](const QString &title, QLabel *&valueOut) {
        auto *tile = new QFrame;
        tile->setObjectName("redisBigKeyKpiTile");
        tile->setFrameShape(QFrame::StyledPanel);
        auto *box = new QVBoxLayout(tile);
        box->setContentsMargins(8, 5, 8, 5);
        box->setSpacing(2);
        box->addWidget(plainLabel(title));
        valueOut = plainLabel(QStringLiteral("—"));
        auto f = valueOut->font();
        f.setBold(true);
        valueOut->setFont(f);
        valueOut->setProperty("i18nSkip", true);
        box->addWidget(valueOut);
        bigKeyKpiTiles_.append(tile);
        kpiRow->addWidget(tile, 1);
    };
    makeTile("已采样键数", bigKeyKpiCount_);
    makeTile("采样总内存", bigKeyKpiMemory_);
    makeTile("String 内存", bigKeyKpiString_);
    makeTile("Hash 内存", bigKeyKpiHash_);
    makeTile("其他类型内存", bigKeyKpiOther_);
    layout->addLayout(kpiRow);

    bigKeyStatus_ = plainLabel("按需采样扫描键并统计 Top 500 大 Key 内存占用");
    bigKeyStatus_->setObjectName("redisBigKeyStatus");
    layout->addWidget(bigKeyStatus_);

    bigKeyTable_ = resultsTable(bigKeyModel_, "redisBigKeyResults");
    bigKeyProxy_ = new QSortFilterProxyModel(bigKeyTable_);
    bigKeyProxy_->setSourceModel(bigKeyModel_);
    bigKeyProxy_->setSortRole(Qt::UserRole);
    bigKeyTable_->setModel(bigKeyProxy_);
    bigKeyTable_->setSortingEnabled(true);
    bigKeyTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    bigKeyTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    bigKeyTable_->setContextMenuPolicy(Qt::CustomContextMenu);
    layout->addWidget(bigKeyTable_, 1);

    connect(bigKeyStart_, &Button::clicked, this, &RedisWorkspaceTools::startBigKeyScan);
    connect(bigKeyStop_, &Button::clicked, this, &RedisWorkspaceTools::stopBigKeyScan);
    connect(bigKeyPrefix_, &QLineEdit::returnPressed, this, &RedisWorkspaceTools::startBigKeyScan);
    connect(bigKeyTable_, &QTableView::doubleClicked, this, [this](const QModelIndex &proxyIdx) {
        if (!proxyIdx.isValid() || !bigKeyProxy_)
            return;
        const int srcRow = bigKeyProxy_->mapToSource(proxyIdx).row();
        if (srcRow >= 0 && srcRow < bigKeyDisplayed_.size())
            emit openKeyRequested(bigKeyDisplayed_.at(srcRow).rawKey);
    });
    connect(bigKeyTable_, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
        if (!bigKeyTable_ || !bigKeyProxy_)
            return;
        const QModelIndex proxyIdx = bigKeyTable_->indexAt(pos);
        if (!proxyIdx.isValid())
            return;
        const int srcRow = bigKeyProxy_->mapToSource(proxyIdx).row();
        if (srcRow < 0 || srcRow >= bigKeyDisplayed_.size())
            return;
        const QByteArray rawKey = bigKeyDisplayed_.at(srcRow).rawKey;
        QMenu menu(bigKeyTable_);
        menu.addAction("跳转到键", this, [this, rawKey] { emit openKeyRequested(rawKey); });
        menu.addAction("复制键名", this, [rawKey] {
            QApplication::clipboard()->setText(QString::fromUtf8(rawKey));
        });
        menu.exec(bigKeyTable_->viewport()->mapToGlobal(pos));
    });

    addTab(page, quesail::ui::quickActionIcon(Icon::Search, false), "内存与大 Key");
    updateBigKeyControls();
}

void RedisWorkspaceTools::startBigKeyScan() {
    if (busy_[BigKeys])
        return;
    bigKeySampled_.clear();
    bigKeyDisplayed_.clear();
    bigKeyModel_->setResult({});
    bigKeyScanCursor_ = QByteArrayLiteral("0");
    bigKeyScanPattern_ = quesail::normalizeRedisPrefixPattern(bigKeyPrefix_->text());
    bigKeyTargetCap_ = bigKeySampleCap_->currentData().toInt();
    bigKeyScanPages_ = 0;
    bigKeyMeasureOffset_ = 0;
    bigKeyStopRequested_ = false;
    bigKeyTriedAnalyzeFallback_ = false;
    bigKeyPhase_ = BigKeyPhase::Scanning;

    quesail::RedisScanRequest scan;
    scan.cursor = bigKeyScanCursor_;
    scan.pattern = bigKeyScanPattern_.toUtf8();
    scan.includeMetadata = true;
    if (!submitScan(BigKeys, scan, 100)) {
        bigKeyPhase_ = BigKeyPhase::Idle;
        bigKeyStatus_->setText("连接暂不可用，请稍后重试");
    } else {
        bigKeyStatus_->setText("正在扫描匹配键");
    }
    updateBigKeyControls();
}

void RedisWorkspaceTools::stopBigKeyScan() {
    bigKeyStopRequested_ = true;
    if (service_)
        service_->cancelQuery(profileId_, database_, sessions_[BigKeys]);
    if (bigKeyStatus_)
        bigKeyStatus_->setText("正在停止采样");
}

void RedisWorkspaceTools::requestNextBigKeyBatch() {
    constexpr int batchSize = 64;
    const int end = qMin(int(bigKeySampled_.size()), bigKeyMeasureOffset_ + batchSize);
    QStringList lines;
    lines.reserve(end - bigKeyMeasureOffset_);
    for (int i = bigKeyMeasureOffset_; i < end; ++i) {
        const auto &entry = bigKeySampled_.at(i);
        const QString qk = quesail::quoteRedisArgument(entry.rawKey);
        if (bigKeyPhase_ == BigKeyPhase::Measuring) {
            lines.append(QStringLiteral("MEMORY USAGE %1 SAMPLES 5").arg(qk));
        } else {
            const QString t = entry.type.toLower();
            QString cmd = QStringLiteral("EXISTS");
            if (t == QLatin1String("string")) cmd = QStringLiteral("STRLEN");
            else if (t == QLatin1String("hash")) cmd = QStringLiteral("HLEN");
            else if (t == QLatin1String("list")) cmd = QStringLiteral("LLEN");
            else if (t == QLatin1String("set")) cmd = QStringLiteral("SCARD");
            else if (t == QLatin1String("zset")) cmd = QStringLiteral("ZCARD");
            else if (t == QLatin1String("stream")) cmd = QStringLiteral("XLEN");
            lines.append(QStringLiteral("%1 %2").arg(cmd, qk));
        }
    }
    if (lines.isEmpty() || !submit(BigKeys, lines.join(QLatin1Char('\n')))) {
        finishBigKeyReport(false);
    }
}

void RedisWorkspaceTools::finishBigKeyReport(bool stopped) {
    bigKeyPhase_ = BigKeyPhase::Idle;
    const auto report = quesail::aggregateRedisBigKeys(bigKeySampled_, quesail::kRedisBigKeyMaxEntries);
    bigKeyDisplayed_ = report.topKeys;
    updateBigKeyKpis(report);

    quesail::QueryResult tableRes;
    tableRes.columns = QStringList{"键", "类型", "内存（字节）", "格式化大小", "TTL（秒）"};
    for (const auto &entry : std::as_const(bigKeyDisplayed_)) {
        tableRes.rows.append({
            entry.displayKey,
            entry.type.toUpper(),
            qlonglong(entry.memoryBytes),
            quesail::formatRedisMemoryBytes(entry.memoryBytes),
            qlonglong(entry.ttlSeconds)
        });
    }
    bigKeyModel_->setResult(std::move(tableRes));
    bigKeyStatus_->setText(quesail::trText(QStringLiteral("%1 · 共采样 %2 个键，展示前 %3 项%4"))
                               .arg(stopped ? QStringLiteral("已停止") : QStringLiteral("采样完成"))
                               .arg(report.totalSampledKeys)
                               .arg(report.topKeys.size())
                               .arg(report.truncated ? quesail::trText(QStringLiteral("（已按 500 项上限截断）")) : QString()));
    updateBigKeyControls();
}

void RedisWorkspaceTools::updateBigKeyKpis(const quesail::RedisBigKeyReport &report) {
    if (!bigKeyKpiCount_)
        return;
    bigKeyKpiCount_->setText(QString::number(report.totalSampledKeys));
    bigKeyKpiMemory_->setText(quesail::formatRedisMemoryBytes(report.totalMemoryBytes));
    qint64 strBytes = 0, hashBytes = 0, otherBytes = 0;
    int strCount = 0, hashCount = 0, otherCount = 0;
    for (const auto &t : report.typeSummaries) {
        if (t.type == QLatin1String("string")) {
            strBytes += t.totalBytes;
            strCount += t.keyCount;
        } else if (t.type == QLatin1String("hash")) {
            hashBytes += t.totalBytes;
            hashCount += t.keyCount;
        } else {
            otherBytes += t.totalBytes;
            otherCount += t.keyCount;
        }
    }
    bigKeyKpiString_->setText(QStringLiteral("%1 (%2)").arg(quesail::formatRedisMemoryBytes(strBytes)).arg(strCount));
    bigKeyKpiHash_->setText(QStringLiteral("%1 (%2)").arg(quesail::formatRedisMemoryBytes(hashBytes)).arg(hashCount));
    bigKeyKpiOther_->setText(QStringLiteral("%1 (%2)").arg(quesail::formatRedisMemoryBytes(otherBytes)).arg(otherCount));
}

void RedisWorkspaceTools::updateBigKeyControls() {
    if (!bigKeyStart_ || !bigKeyStop_)
        return;
    const bool busy = busy_[BigKeys] || bigKeyPhase_ != BigKeyPhase::Idle;
    bigKeyStart_->setEnabled(!busy);
    bigKeyStop_->setEnabled(busy);
    bigKeyPrefix_->setEnabled(!busy);
    bigKeySampleCap_->setEnabled(!busy);
}

void RedisWorkspaceTools::createBatchTtl() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(4, 6, 4, 2);

    auto *actions = new QHBoxLayout;
    quesail::ui::compactToolbarRow(actions, 0, 0, 0);
    ttlPrefix_ = textInput("redisBatchTtlPrefix", "键前缀或模式，如 session:*");
    actions->addWidget(ttlPrefix_, 1);
    ttlAction_ = new quesail::ui::Select;
    ttlAction_->setObjectName("redisBatchTtlAction");
    ttlAction_->setAccessibleName("批量治理动作");
    ttlAction_->addItem("统一设置 TTL", int(quesail::RedisBatchTtlAction::SetTtl));
    ttlAction_->addItem("移除过期时间 PERSIST", int(quesail::RedisBatchTtlAction::Persist));
    ttlAction_->addItem("批量删除", int(quesail::RedisBatchTtlAction::Delete));
    actions->addWidget(ttlAction_);
    actions->addWidget(plainLabel("TTL（秒）"));
    ttlSeconds_ = new quesail::ui::NumberInput;
    ttlSeconds_->setObjectName("redisBatchTtlSeconds");
    ttlSeconds_->setAccessibleName("TTL 秒数");
    ttlSeconds_->setRange(1, 365 * 24 * 3600);
    ttlSeconds_->setValue(3600);
    actions->addWidget(ttlSeconds_);
    ttlPreview_ = new Button("扫描预览", "redisBatchTtlPreview", Icon::Search);
    ttlApply_ = new Button("执行变更", "redisBatchTtlApply", Icon::Run);
    ttlStop_ = new Button("停止", "redisBatchTtlStop", Icon::Stop);
    actions->addWidget(ttlPreview_);
    actions->addWidget(ttlApply_);
    actions->addWidget(ttlStop_);
    layout->addLayout(actions);

    ttlStatus_ = plainLabel(readOnly_
        ? "只读连接已禁用批量修改 TTL 与删除操作"
        : "先扫描预览匹配的键，确认后再执行（单次上限 5000 键）");
    ttlStatus_->setObjectName("redisBatchTtlStatus");
    layout->addWidget(ttlStatus_);

    ttlTable_ = resultsTable(ttlModel_, "redisBatchTtlTable");
    layout->addWidget(ttlTable_, 1);

    connect(ttlPreview_, &Button::clicked, this, &RedisWorkspaceTools::startBatchTtlPreview);
    connect(ttlApply_, &Button::clicked, this, &RedisWorkspaceTools::executeBatchTtlPlan);
    connect(ttlStop_, &Button::clicked, this, [this] {
        ttlStopRequested_ = true;
        if (service_)
            service_->cancelQuery(profileId_, database_, sessions_[BatchTtl]);
    });
    connect(ttlAction_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        rebuildBatchTtlPlan();
    });
    connect(ttlSeconds_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) {
        rebuildBatchTtlPlan();
    });

    addTab(page, quesail::ui::quickActionIcon(Icon::Edit, false), "批量 TTL 治理");
    updateBatchTtlControls();
}

void RedisWorkspaceTools::startBatchTtlPreview() {
    if (busy_[BatchTtl])
        return;
    ttlMatchedKeys_.clear();
    ttlMatchedMeta_.clear();
    ttlRowStatuses_.clear();
    ttlPlan_ = {};
    ttlModel_->setResult({});
    ttlScanCursor_ = QByteArrayLiteral("0");
    ttlScanPattern_ = quesail::normalizeRedisPrefixPattern(ttlPrefix_->text());
    ttlScanPages_ = 0;
    ttlStopRequested_ = false;
    ttlPhase_ = BatchTtlPhase::Scanning;

    quesail::RedisScanRequest scan;
    scan.cursor = ttlScanCursor_;
    scan.pattern = ttlScanPattern_.toUtf8();
    scan.includeMetadata = true;
    if (!submitScan(BatchTtl, scan, 100)) {
        ttlPhase_ = BatchTtlPhase::Idle;
        ttlStatus_->setText("连接暂不可用，请稍后重试");
    } else {
        ttlStatus_->setText("正在扫描匹配键");
    }
    updateBatchTtlControls();
}

void RedisWorkspaceTools::rebuildBatchTtlPlan() {
    if (!ttlAction_ || !ttlSeconds_ || !ttlModel_)
        return;
    const auto action = quesail::RedisBatchTtlAction(ttlAction_->currentData().toInt());
    if (ttlMatchedKeys_.isEmpty()) {
        ttlPlan_ = {};
        ttlModel_->setResult({});
        updateBatchTtlControls();
        return;
    }
    ttlPlan_ = quesail::buildRedisBatchTtlCommands(ttlMatchedKeys_, action, ttlSeconds_->value(),
                                                   quesail::kRedisBatchTtlMaxKeys);
    if (ttlRowStatuses_.size() != ttlPlan_.plannedKeys.size())
        ttlRowStatuses_ = QVector<QString>(ttlPlan_.plannedKeys.size(), QStringLiteral("待执行"));

    quesail::QueryResult previewRes;
    previewRes.columns = QStringList{"键", "类型", "当前 TTL（秒）", "计划命令", "执行状态"};
    for (int i = 0; i < ttlPlan_.plannedKeys.size(); ++i) {
        const QByteArray &k = ttlPlan_.plannedKeys.at(i);
        const auto meta = ttlMatchedMeta_.value(k);
        previewRes.rows.append({
            quesail::formatRedisDisplayKey(k),
            meta.first.toUpper(),
            qlonglong(meta.second),
            ttlPlan_.commands.value(i),
            ttlRowStatuses_.value(i, QStringLiteral("待执行"))
        });
    }
    ttlModel_->setResult(std::move(previewRes));
    ttlStatus_->setText(ttlPlan_.valid ? ttlPlan_.summary : ttlPlan_.error);
    updateBatchTtlControls();
}

void RedisWorkspaceTools::executeBatchTtlPlan() {
    if (readOnly_ || busy_[BatchTtl] || !ttlPlan_.valid || ttlPlan_.plannedCount <= 0)
        return;
    const auto target = resolve_();
    if (!target || target->readOnly) {
        ttlStatus_->setText("只读连接已禁用批量修改 TTL 与删除操作");
        return;
    }
    const QString dangerNote = ttlPlan_.action == quesail::RedisBatchTtlAction::Delete
        ? QStringLiteral("\n删除操作不可撤销，请再次确认。")
        : QString();
    const QString confirmMsg = quesail::trText(QStringLiteral("%1 · db%2\n%3%4"))
                                   .arg(target->name, database_, ttlPlan_.summary, dangerNote);
    if (quesail::ui::MessageDialog::warning(this, "确认批量 TTL 操作", confirmMsg,
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) {
        return;
    }
    ttlPendingChunks_ = quesail::chunkRedisCommandLines(ttlPlan_.commands, 128);
    ttlChunkIndex_ = 0;
    ttlAppliedCount_ = 0;
    ttlFailedCount_ = 0;
    ttlRowStatuses_ = QVector<QString>(ttlPlan_.plannedKeys.size(), QStringLiteral("排队中"));
    ttlStopRequested_ = false;
    ttlPhase_ = BatchTtlPhase::Applying;
    submitNextBatchTtlChunk();
    updateBatchTtlControls();
}

void RedisWorkspaceTools::submitNextBatchTtlChunk() {
    if (ttlChunkIndex_ < 0 || ttlChunkIndex_ >= ttlPendingChunks_.size()) {
        ttlPhase_ = BatchTtlPhase::Idle;
        updateBatchTtlControls();
        return;
    }
    if (!submit(BatchTtl, ttlPendingChunks_.at(ttlChunkIndex_))) {
        ttlPhase_ = BatchTtlPhase::Idle;
        ttlStatus_->setText("连接暂不可用，批量执行已中止");
        updateBatchTtlControls();
    }
}

void RedisWorkspaceTools::updateBatchTtlControls() {
    if (!ttlPreview_ || !ttlApply_ || !ttlStop_ || !ttlAction_ || !ttlSeconds_)
        return;
    const bool busy = busy_[BatchTtl] || ttlPhase_ != BatchTtlPhase::Idle;
    const auto action = quesail::RedisBatchTtlAction(ttlAction_->currentData().toInt());
    ttlPrefix_->setEnabled(!busy);
    ttlPreview_->setEnabled(!busy);
    ttlAction_->setEnabled(!readOnly_ && !busy);
    ttlSeconds_->setEnabled(!readOnly_ && !busy && action == quesail::RedisBatchTtlAction::SetTtl);
    ttlApply_->setEnabled(!readOnly_ && !busy && ttlPlan_.valid && ttlPlan_.plannedCount > 0);
    ttlStop_->setEnabled(busy);
}

void RedisWorkspaceTools::createStreams() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(4, 6, 4, 2);

    auto *actions = new QHBoxLayout;
    quesail::ui::compactToolbarRow(actions, 0, 0, 0);
    actions->addWidget(plainLabel("Stream 键"));
    streamKey_ = new quesail::ui::Select;
    streamKey_->setObjectName("redisStreamKey");
    streamKey_->setAccessibleName("Stream 键名");
    streamKey_->setEditable(true);
    for (const auto &k : std::as_const(keys_))
        streamKey_->addItem(quesail::formatRedisDisplayKey(k), k);
    actions->addWidget(streamKey_, 1);
    streamRefresh_ = new Button("加载消费组", "redisStreamRefresh", Icon::Refresh);
    streamCreateGroup_ = new Button("创建消费组", "redisStreamCreateGroup", Icon::Add);
    streamAck_ = new Button("确认消息 XACK", "redisStreamAck", Icon::Check);
    actions->addWidget(streamRefresh_);
    actions->addWidget(streamCreateGroup_);
    actions->addWidget(streamAck_);
    layout->addLayout(actions);

    streamStatus_ = plainLabel("输入或选择 Stream 键后加载消费组、消费者与待确认消息");
    streamStatus_->setObjectName("redisStreamStatus");
    layout->addWidget(streamStatus_);

    auto *vSplit = new QSplitter(Qt::Vertical);
    vSplit->setChildrenCollapsible(false);
    streamGroupsTable_ = resultsTable(streamGroupsModel_, "redisStreamGroupsTable");
    streamGroupsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    streamGroupsTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    vSplit->addWidget(streamGroupsTable_);

    auto *hSplit = new QSplitter(Qt::Horizontal);
    hSplit->setChildrenCollapsible(false);
    streamConsumersTable_ = resultsTable(streamConsumersModel_, "redisStreamConsumersTable");
    streamConsumersTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    streamPendingTable_ = resultsTable(streamPendingModel_, "redisStreamPendingTable");
    streamPendingTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    streamPendingTable_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    hSplit->addWidget(streamConsumersTable_);
    hSplit->addWidget(streamPendingTable_);
    vSplit->addWidget(hSplit);
    vSplit->setStretchFactor(0, 1);
    vSplit->setStretchFactor(1, 1);
    layout->addWidget(vSplit, 1);

    connect(streamRefresh_, &Button::clicked, this, &RedisWorkspaceTools::loadStreamGroups);
    connect(streamCreateGroup_, &Button::clicked, this, &RedisWorkspaceTools::openCreateStreamGroupDialog);
    connect(streamAck_, &Button::clicked, this, &RedisWorkspaceTools::ackSelectedStreamPending);
    connect(streamGroupsTable_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        if (streamPhase_ == StreamPhase::Idle && !busy_[Streams])
            loadSelectedStreamGroupDetails();
    });
    connect(streamPendingTable_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
        updateStreamControls();
    });

    addTab(page, quesail::ui::quickActionIcon(Icon::Users, false), "Stream 消费组");
    updateStreamControls();
}

void RedisWorkspaceTools::loadStreamGroups() {
    if (!streamKey_ || busy_[Streams])
        return;
    const QString keyText = streamKey_->currentText().trimmed();
    if (keyText.isEmpty()) {
        streamStatus_->setText("请先输入或选择 Stream 键名");
        return;
    }
    activeStreamKey_ = keyText.toUtf8();
    activeStreamGroup_.clear();
    streamPhase_ = StreamPhase::LoadingGroups;
    const QString cmd = QStringLiteral("XINFO GROUPS %1").arg(quesail::quoteRedisArgument(activeStreamKey_));
    if (!submit(Streams, cmd)) {
        streamPhase_ = StreamPhase::Idle;
        streamStatus_->setText("连接暂不可用，请稍后重试");
    } else {
        streamStatus_->setText("正在加载消费组");
    }
    updateStreamControls();
}

void RedisWorkspaceTools::loadSelectedStreamGroupDetails() {
    if (!streamGroupsTable_ || !streamGroupsTable_->selectionModel() || busy_[Streams])
        return;
    const auto selected = streamGroupsTable_->selectionModel()->selectedRows();
    if (selected.isEmpty())
        return;
    const int row = selected.first().row();
    if (row < 0 || row >= streamGroups_.size())
        return;
    activeStreamGroup_ = streamGroups_.at(row).name;
    if (activeStreamKey_.isEmpty() || activeStreamGroup_.isEmpty())
        return;
    streamPhase_ = StreamPhase::LoadingGroupDetails;
    const QString qk = quesail::quoteRedisArgument(activeStreamKey_);
    const QString qg = quesail::quoteRedisArgument(activeStreamGroup_.toUtf8());
    const QString script = QStringLiteral("XINFO CONSUMERS %1 %2\nXPENDING %1 %2 - + 100").arg(qk, qg);
    if (!submit(Streams, script)) {
        streamPhase_ = StreamPhase::Idle;
        streamStatus_->setText("连接暂不可用，请稍后重试");
    }
    updateStreamControls();
}

void RedisWorkspaceTools::openCreateStreamGroupDialog() {
    if (readOnly_ || busy_[Streams] || !streamKey_)
        return;
    const QString keyText = streamKey_->currentText().trimmed();
    if (keyText.isEmpty()) {
        streamStatus_->setText("请先输入或选择 Stream 键名");
        return;
    }
    quesail::ui::Dialog dialog(this);
    dialog.setWindowTitle("创建 Stream 消费组");
    dialog.resize(420, 220);
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    auto *groupInput = textInput("redisStreamNewGroup", "例如 workers");
    auto *startIdInput = textInput("redisStreamStartId", "$ 或 0");
    startIdInput->setText(QStringLiteral("$"));
    auto *mkstreamCheck = new quesail::ui::CheckBox("若 Stream 不存在则自动创建 (MKSTREAM)");
    mkstreamCheck->setChecked(true);
    form->addRow("消费组名称", groupInput);
    form->addRow("起始消息 ID", startIdInput);
    layout->addLayout(form);
    layout->addWidget(mkstreamCheck);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText("创建");
    buttons->button(QDialogButtonBox::Cancel)->setText("取消");
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return;

    const QString cmd = quesail::buildRedisXGroupCreateCommand(
        keyText.toUtf8(), groupInput->text(), startIdInput->text(), mkstreamCheck->isChecked());
    if (cmd.isEmpty()) {
        streamStatus_->setText("消费组名称不能为空");
        return;
    }
    activeStreamKey_ = keyText.toUtf8();
    streamPhase_ = StreamPhase::CreatingGroup;
    if (!submit(Streams, cmd)) {
        streamPhase_ = StreamPhase::Idle;
        streamStatus_->setText("连接暂不可用，请稍后重试");
    }
    updateStreamControls();
}

void RedisWorkspaceTools::ackSelectedStreamPending() {
    if (readOnly_ || busy_[Streams] || !streamPendingTable_ || !streamPendingTable_->selectionModel())
        return;
    const auto rows = streamPendingTable_->selectionModel()->selectedRows();
    if (rows.isEmpty())
        return;
    QStringList ids;
    ids.reserve(rows.size());
    for (const auto &idx : rows) {
        if (idx.row() >= 0 && idx.row() < streamPendingEntries_.size())
            ids.append(streamPendingEntries_.at(idx.row()).messageId);
    }
    const QString cmd = quesail::buildRedisXAckCommand(activeStreamKey_, activeStreamGroup_, ids);
    if (cmd.isEmpty())
        return;
    streamPhase_ = StreamPhase::AckingPending;
    if (!submit(Streams, cmd)) {
        streamPhase_ = StreamPhase::Idle;
        streamStatus_->setText("连接暂不可用，请稍后重试");
    }
    updateStreamControls();
}

void RedisWorkspaceTools::updateStreamControls() {
    if (!streamRefresh_ || !streamCreateGroup_ || !streamAck_)
        return;
    const bool busy = busy_[Streams] || streamPhase_ != StreamPhase::Idle;
    const bool hasPendingSelection = streamPendingTable_ && streamPendingTable_->selectionModel() &&
        !streamPendingTable_->selectionModel()->selectedRows().isEmpty();
    streamKey_->setEnabled(!busy);
    streamRefresh_->setEnabled(!busy);
    streamCreateGroup_->setEnabled(!readOnly_ && !busy);
    streamAck_->setEnabled(!readOnly_ && !busy && !activeStreamGroup_.isEmpty() && hasPendingSelection);
}

void RedisWorkspaceTools::createClusterMonitor() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(4, 6, 4, 2);

    auto *vSplit = new QSplitter(Qt::Vertical);
    vSplit->setChildrenCollapsible(false);

    auto *clusterPane = new QWidget;
    auto *clusterLayout = new QVBoxLayout(clusterPane);
    clusterLayout->setContentsMargins(0, 0, 0, 0);
    auto *clusterToolbar = new QHBoxLayout;
    quesail::ui::compactToolbarRow(clusterToolbar, 0, 0, 0);
    clusterRefresh_ = new Button("刷新槽位拓扑", "redisClusterRefreshSlots", Icon::Refresh);
    clusterToolbar->addWidget(clusterRefresh_);
    clusterSummary_ = new quesail::ui::SingleLineStatusLabel(quesail::trText(QStringLiteral("点击刷新读取 16384 集群槽位与节点分布")));
    clusterSummary_->setObjectName("redisClusterSummary");
    clusterToolbar->addWidget(clusterSummary_, 1);
    clusterLayout->addLayout(clusterToolbar);
    slotsBar_ = new RedisClusterSlotsBar;
    clusterLayout->addWidget(slotsBar_);
    clusterNodesTable_ = resultsTable(clusterNodesModel_, "redisClusterNodesTable");
    clusterLayout->addWidget(clusterNodesTable_, 1);
    vSplit->addWidget(clusterPane);

    auto *monitorPane = new QWidget;
    auto *monitorLayout = new QVBoxLayout(monitorPane);
    monitorLayout->setContentsMargins(0, 0, 0, 0);
    auto *monitorToolbar = new QHBoxLayout;
    quesail::ui::compactToolbarRow(monitorToolbar, 0, 0, 0);
    monitorMode_ = new quesail::ui::Select;
    monitorMode_->setObjectName("redisMonitorMode");
    monitorMode_->setAccessibleName("命令采集模式");
    monitorMode_->addItem("CLIENT LIST 快照", 0);
    monitorMode_->addItem("MONITOR 命令流", 1);
    monitorToolbar->addWidget(monitorMode_);
    monitorFilter_ = textInput("redisMonitorFilter", "关键词过滤，如 GET 或 127.0.0.1");
    monitorToolbar->addWidget(monitorFilter_, 1);
    monitorToolbar->addWidget(plainLabel("上限"));
    monitorCap_ = new quesail::ui::Select;
    monitorCap_->setObjectName("redisMonitorCap");
    monitorCap_->setAccessibleName("最大保留条数");
    for (int cap : {100, 300, 500, 1000})
        monitorCap_->addItem(QString::number(cap), cap);
    monitorCap_->setCurrentIndex(2);
    monitorToolbar->addWidget(monitorCap_);
    monitorStart_ = new Button("开始采集", "redisMonitorStart", Icon::Run);
    monitorStop_ = new Button("停止", "redisMonitorStop", Icon::Stop);
    monitorClear_ = new Button("清空", "redisMonitorClear", Icon::Erase);
    monitorToolbar->addWidget(monitorStart_);
    monitorToolbar->addWidget(monitorStop_);
    monitorToolbar->addWidget(monitorClear_);
    monitorLayout->addLayout(monitorToolbar);

    monitorStatus_ = plainLabel("受控命令流检查器（环形缓冲上限 1000 条，达上限自动停止）");
    monitorStatus_->setObjectName("redisMonitorStatus");
    monitorLayout->addWidget(monitorStatus_);
    monitorTable_ = resultsTable(monitorModel_, "redisMonitorTable");
    monitorLayout->addWidget(monitorTable_, 1);
    vSplit->addWidget(monitorPane);

    vSplit->setStretchFactor(0, 1);
    vSplit->setStretchFactor(1, 1);
    layout->addWidget(vSplit, 1);

    monitorPollTimer_.setInterval(1000);
    connect(&monitorPollTimer_, &QTimer::timeout, this, [this] {
        if (!monitorActive_ || busy_[ClusterMonitor])
            return;
        clusterPhase_ = ClusterPhase::PollingClients;
        if (!submit(ClusterMonitor, QStringLiteral("CLIENT LIST"))) {
            stopCommandInspector();
        }
    });

    connect(clusterRefresh_, &Button::clicked, this, &RedisWorkspaceTools::refreshClusterTopology);
    connect(monitorStart_, &Button::clicked, this, &RedisWorkspaceTools::startCommandInspector);
    connect(monitorStop_, &Button::clicked, this, &RedisWorkspaceTools::stopCommandInspector);
    connect(monitorClear_, &Button::clicked, this, [this] {
        monitorBuffer_.clear();
        monitorCollectedSinceStart_ = 0;
        refreshMonitorTable();
        monitorStatus_->setText("已清空命令流缓冲区");
    });
    connect(monitorFilter_, &QLineEdit::textChanged, this, [this] { refreshMonitorTable(); });
    connect(monitorMode_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        updateClusterMonitorControls();
    });

    addTab(page, quesail::ui::quickActionIcon(Icon::Network, false), "集群槽位与命令流");
    updateClusterMonitorControls();
}

void RedisWorkspaceTools::refreshClusterTopology() {
    if (busy_[ClusterMonitor] || monitorActive_)
        return;
    Request req;
    req.operation = Operation::Topology;
    clusterPhase_ = ClusterPhase::LoadingTopology;
    if (!submit(ClusterMonitor, {}, req)) {
        clusterPhase_ = ClusterPhase::Idle;
        clusterSummary_->setText("连接暂不可用，请稍后重试");
    } else {
        clusterSummary_->setText("正在读取集群槽位与拓扑");
    }
    updateClusterMonitorControls();
}

void RedisWorkspaceTools::startCommandInspector() {
    if (busy_[ClusterMonitor] || monitorActive_ || !monitorMode_ || !monitorCap_)
        return;
    const int mode = monitorMode_->currentData().toInt();
    const int cap = monitorCap_->currentData().toInt();
    if (mode == 1 && readOnly_) {
        monitorStatus_->setText("只读连接仅支持 CLIENT LIST 快照");
        return;
    }
    monitorCollectedSinceStart_ = 0;
    monitorActive_ = true;
    if (mode == 1) {
        Request req;
        req.operation = Operation::Monitor;
        req.number = 5;
        clusterPhase_ = ClusterPhase::MonitoringStream;
        if (!submit(ClusterMonitor, {}, req)) {
            monitorActive_ = false;
            clusterPhase_ = ClusterPhase::Idle;
            monitorStatus_->setText("连接暂不可用，请稍后重试");
        } else {
            monitorStatus_->setText(quesail::trText(QStringLiteral("正在采集命令流（上限 %1 条）")).arg(cap));
        }
    } else {
        clusterPhase_ = ClusterPhase::PollingClients;
        if (!submit(ClusterMonitor, QStringLiteral("CLIENT LIST"))) {
            monitorActive_ = false;
            clusterPhase_ = ClusterPhase::Idle;
            monitorStatus_->setText("连接暂不可用，请稍后重试");
        } else {
            monitorPollTimer_.start();
            monitorStatus_->setText(quesail::trText(QStringLiteral("正在定时采集 CLIENT LIST（上限 %1 条）")).arg(cap));
        }
    }
    updateClusterMonitorControls();
}

void RedisWorkspaceTools::stopCommandInspector() {
    monitorPollTimer_.stop();
    monitorActive_ = false;
    if (busy_[ClusterMonitor] && service_)
        service_->cancelQuery(profileId_, database_, sessions_[ClusterMonitor]);
    if (monitorStatus_)
        monitorStatus_->setText("已停止采集");
    updateClusterMonitorControls();
}

void RedisWorkspaceTools::refreshMonitorTable() {
    if (!monitorModel_ || !monitorFilter_)
        return;
    const auto filtered = monitorBuffer_.entries(monitorFilter_->text());
    quesail::QueryResult res;
    res.columns = QStringList{"时间戳", "库", "来源客户端", "命令", "详情"};
    for (const auto &e : filtered)
        res.rows.append({e.timestamp, e.db, e.client, e.command, e.argsPreview});
    monitorModel_->setResult(std::move(res));
}

void RedisWorkspaceTools::updateClusterMonitorControls() {
    if (!clusterRefresh_ || !monitorStart_ || !monitorStop_ || !monitorMode_)
        return;
    const bool busy = busy_[ClusterMonitor];
    const bool isMonitorMode = monitorMode_->currentData().toInt() == 1;
    clusterRefresh_->setEnabled(!busy && !monitorActive_);
    monitorMode_->setEnabled(!monitorActive_ && !busy);
    monitorCap_->setEnabled(!monitorActive_ && !busy);
    monitorStart_->setEnabled(!monitorActive_ && !busy && !(readOnly_ && isMonitorMode));
    monitorStop_->setEnabled(monitorActive_ || (busy && clusterPhase_ != ClusterPhase::LoadingTopology));
    if (readOnly_ && isMonitorMode && !monitorActive_ && monitorStatus_)
        monitorStatus_->setText("只读连接仅支持 CLIENT LIST 快照，不开放 MONITOR");
}

void RedisWorkspaceTools::completed(const quesail::QueryOutcome &outcome) {
    const auto found = std::find(sessions_.cbegin(), sessions_.cend(), outcome.sessionId);
    if (found == sessions_.cend()) return;
    const auto lane = Lane(found - sessions_.cbegin());
    busy_[lane] = false;
    const auto &result = outcome.result;
    if (lane == Console) {
        input_->setReadOnly(false);
        consoleRun_->setEnabled(true);
        consoleStop_->setEnabled(false);
        consoleReplay_->setEnabled(!replayCommand_.isEmpty());
        resultPages_.clear();
        consoleResults_->clear();
        bool limited=false;
        for (const auto &part : outcome.results) {
            if (!part.error.isEmpty()) continue;
            limited|=part.truncated || part.cellTruncated;
            if (!part.columns.isEmpty()) {
                resultPages_<<part;
            } else if (!part.rows.isEmpty()) {
                quesail::QueryResult tablePart;
                tablePart.columns = QStringList{"序号", "结果"};
                tablePart.truncated = part.truncated;
                tablePart.cellTruncated = part.cellTruncated;
                for (qsizetype i = 0; i < part.rows.size(); ++i)
                    tablePart.rows.append({int(i + 1), part.rows[i].size() > 1 ? part.rows[i].value(1) : part.rows[i].value(0)});
                resultPages_<<std::move(tablePart);
            }
            for (const auto &row : part.rows) {
                const auto value = row.value(1);
                appendConsole(value.isNull() ? QStringLiteral("(nil)") : value.toString(),
                    row.value(2).toString()=="error" ? QColor("#ff9b91") : QColor{});
            }
        }
        for (qsizetype index=0;index<resultPages_.size();++index)
            consoleResults_->addItem(quesail::trText(QString("结果 %1")).arg(index+1));
        consoleResults_->setVisible(resultPages_.size()>1);
        if (!resultPages_.isEmpty()) {
            consoleResults_->setCurrentIndex(0);
            const auto& first=resultPages_.first();
            consoleResultModel_->setResult(first);
            consoleResultStatus_->setText(quesail::trText(QString("%1 行%2")).arg(first.rows.size()).arg(
                first.truncated || first.cellTruncated ? quesail::trText(QStringLiteral(" · 已达到输出上限")) : QString()));
        } else {
            consoleResultModel_->setResult({});
            consoleResultStatus_->setText("该命令已执行，无表格数据。");
        }
        if (result.cancelled || !result.error.isEmpty())
            appendConsole(result.cancelled ? QStringLiteral("已停止") : result.error, QColor("#ff9b91"));
        else if (limited || result.truncated || result.cellTruncated)
            appendConsole("已达到输出上限");
        if (currentIndex() == (standalone_ ? 0 : 1)) input_->setFocus();
        return;
    }
    if (lane == SlowLog) {
        slowRun_->setEnabled(true);
        slowLog_->setResult(result);
        slowStatus_->setText(result.error.isEmpty() ? quesail::trText(QString("共 %1 条")).arg(result.rows.size()) : result.error);
        return;
    }
    const auto op = currentPubOp_;
    if (lane == BigKeys) {
        if (result.cancelled || bigKeyStopRequested_) {
            finishBigKeyReport(true);
            return;
        }
        if (bigKeyPhase_ == BigKeyPhase::Scanning) {
            if (!result.error.isEmpty()) {
                bigKeyPhase_ = BigKeyPhase::Idle;
                bigKeyStatus_->setText(result.error);
                updateBigKeyControls();
                return;
            }
            for (const auto &row : result.rows) {
                if (bigKeySampled_.size() >= bigKeyTargetCap_)
                    break;
                const QByteArray rawKey = row.first().toByteArray();
                if (rawKey.isEmpty())
                    continue;
                quesail::RedisBigKeyEntry entry;
                entry.rawKey = rawKey;
                entry.displayKey = quesail::formatRedisDisplayKey(rawKey);
                entry.type = quesail::normalizeRedisKeyType(row.value(1).toString());
                if (entry.type.isEmpty())
                    entry.type = QStringLiteral("unknown");
                entry.ttlSeconds = quesail::normalizeRedisTtlSeconds(row.value(2), true);
                bigKeySampled_.append(std::move(entry));
            }
            bigKeyScanCursor_ = result.redisNextCursor;
            ++bigKeyScanPages_;
            bigKeyStatus_->setText(quesail::trText(QStringLiteral("已扫描 %1 / %2 个键")).arg(bigKeySampled_.size()).arg(bigKeyTargetCap_));
            if (bigKeyScanCursor_ != "0" && bigKeySampled_.size() < bigKeyTargetCap_ && bigKeyScanPages_ < 64) {
                quesail::RedisScanRequest scan;
                scan.cursor = bigKeyScanCursor_;
                scan.pattern = bigKeyScanPattern_.toUtf8();
                scan.includeMetadata = true;
                if (!submitScan(BigKeys, scan, 100)) {
                    finishBigKeyReport(false);
                }
                return;
            }
            if (bigKeySampled_.isEmpty()) {
                finishBigKeyReport(false);
                return;
            }
            bigKeyPhase_ = BigKeyPhase::Measuring;
            bigKeyMeasureOffset_ = 0;
            requestNextBigKeyBatch();
            return;
        }
        if (bigKeyPhase_ == BigKeyPhase::AnalyzeFallback) {
            if (!result.error.isEmpty()) {
                bigKeyPhase_ = BigKeyPhase::SizeFallback;
                bigKeyMeasureOffset_ = 0;
                requestNextBigKeyBatch();
                return;
            }
            const auto analyzed = quesail::parseRedisAnalyzeResult(result);
            QHash<QByteArray, qint64> memMap;
            QHash<QByteArray, QString> typeMap;
            for (const auto &a : analyzed) {
                memMap.insert(a.rawKey, a.memoryBytes);
                typeMap.insert(a.rawKey, a.type);
            }
            for (auto &entry : bigKeySampled_) {
                if (memMap.contains(entry.rawKey))
                    entry.memoryBytes = memMap.value(entry.rawKey);
                if (entry.type == QLatin1String("unknown") && typeMap.contains(entry.rawKey))
                    entry.type = typeMap.value(entry.rawKey);
            }
            finishBigKeyReport(false);
            return;
        }
        if (bigKeyPhase_ == BigKeyPhase::Measuring || bigKeyPhase_ == BigKeyPhase::SizeFallback) {
            const bool isMeasuring = (bigKeyPhase_ == BigKeyPhase::Measuring);
            if (isMeasuring && !result.error.isEmpty()) {
                const QString errUpper = result.error.toUpper();
                if ((errUpper.contains(QLatin1String("MOVED")) || errUpper.contains(QLatin1String("ASK"))) &&
                    !bigKeyTriedAnalyzeFallback_) {
                    bigKeyTriedAnalyzeFallback_ = true;
                    bigKeyPhase_ = BigKeyPhase::AnalyzeFallback;
                    Request req;
                    req.operation = Operation::Analyze;
                    req.pattern = bigKeyScanPattern_.toUtf8();
                    req.number = qMin(500, bigKeyTargetCap_);
                    if (!submit(BigKeys, {}, req)) {
                        bigKeyPhase_ = BigKeyPhase::SizeFallback;
                        bigKeyMeasureOffset_ = 0;
                        requestNextBigKeyBatch();
                    }
                    return;
                }
                bigKeyPhase_ = BigKeyPhase::SizeFallback;
                bigKeyMeasureOffset_ = 0;
                requestNextBigKeyBatch();
                return;
            }
            constexpr int batchSize = 64;
            const int end = qMin(int(bigKeySampled_.size()), bigKeyMeasureOffset_ + batchSize);
            for (int i = bigKeyMeasureOffset_; i < end; ++i) {
                const int resIdx = i - bigKeyMeasureOffset_;
                if (resIdx >= outcome.results.size())
                    break;
                const auto &itemRes = outcome.results.at(resIdx);
                const QVariant val = itemRes.rows.isEmpty() ? QVariant{} : itemRes.rows.first().value(1);
                if (isMeasuring) {
                    const qint64 bytes = quesail::parseRedisMemoryUsageValue(val);
                    if (bytes >= 0)
                        bigKeySampled_[i].memoryBytes = bytes;
                } else {
                    bool ok = false;
                    const qint64 len = val.toLongLong(&ok);
                    if (ok && len >= 0) {
                        bigKeySampled_[i].elementCount = len;
                        bigKeySampled_[i].memoryBytes = quesail::estimateRedisFallbackBytes(bigKeySampled_[i].type, len);
                    }
                }
            }
            bigKeyMeasureOffset_ = end;
            bigKeyStatus_->setText(quesail::trText(QStringLiteral("已测量 %1 / %2 个键")).arg(bigKeyMeasureOffset_).arg(bigKeySampled_.size()));
            if (bigKeyMeasureOffset_ < bigKeySampled_.size()) {
                requestNextBigKeyBatch();
            } else {
                finishBigKeyReport(false);
            }
            return;
        }
        bigKeyPhase_ = BigKeyPhase::Idle;
        updateBigKeyControls();
        return;
    }
    if (lane == BatchTtl) {
        if (result.cancelled || ttlStopRequested_) {
            ttlPhase_ = BatchTtlPhase::Idle;
            ttlStatus_->setText(QStringLiteral("操作已停止"));
            updateBatchTtlControls();
            return;
        }
        if (ttlPhase_ == BatchTtlPhase::Scanning) {
            if (!result.error.isEmpty()) {
                ttlPhase_ = BatchTtlPhase::Idle;
                ttlStatus_->setText(result.error);
                updateBatchTtlControls();
                return;
            }
            for (const auto &row : result.rows) {
                if (ttlMatchedKeys_.size() > quesail::kRedisBatchTtlMaxKeys)
                    break;
                const QByteArray rawKey = row.first().toByteArray();
                if (rawKey.isEmpty() || ttlMatchedMeta_.contains(rawKey))
                    continue;
                const QString type = quesail::normalizeRedisKeyType(row.value(1).toString());
                const qint64 ttlSec = quesail::normalizeRedisTtlSeconds(row.value(2), true);
                ttlMatchedKeys_.append(rawKey);
                ttlMatchedMeta_.insert(rawKey, {type.isEmpty() ? QStringLiteral("unknown") : type, ttlSec});
            }
            ttlScanCursor_ = result.redisNextCursor;
            ++ttlScanPages_;
            ttlStatus_->setText(quesail::trText(QStringLiteral("已扫描匹配 %1 个键")).arg(ttlMatchedKeys_.size()));
            if (ttlScanCursor_ != "0" && ttlMatchedKeys_.size() <= quesail::kRedisBatchTtlMaxKeys && ttlScanPages_ < 128) {
                quesail::RedisScanRequest scan;
                scan.cursor = ttlScanCursor_;
                scan.pattern = ttlScanPattern_.toUtf8();
                scan.includeMetadata = true;
                if (!submitScan(BatchTtl, scan, 100)) {
                    ttlPhase_ = BatchTtlPhase::Idle;
                    rebuildBatchTtlPlan();
                }
                return;
            }
            ttlPhase_ = BatchTtlPhase::Idle;
            rebuildBatchTtlPlan();
            return;
        }
        if (ttlPhase_ == BatchTtlPhase::Applying) {
            constexpr int chunkSize = 128;
            const int baseIdx = ttlChunkIndex_ * chunkSize;
            const int endIdx = qMin(ttlPlan_.plannedKeys.size(), baseIdx + chunkSize);
            for (int i = baseIdx; i < endIdx; ++i) {
                const int rIdx = i - baseIdx;
                if (rIdx < outcome.results.size() && outcome.results.at(rIdx).error.isEmpty()) {
                    ttlRowStatuses_[i] = QStringLiteral("已执行");
                    ++ttlAppliedCount_;
                } else {
                    const QString err = rIdx < outcome.results.size() ? outcome.results.at(rIdx).error : result.error;
                    ttlRowStatuses_[i] = err.isEmpty() ? QStringLiteral("失败") : err;
                    ++ttlFailedCount_;
                }
            }
            ++ttlChunkIndex_;
            if (!result.error.isEmpty() && outcome.results.isEmpty()) {
                ttlPhase_ = BatchTtlPhase::Idle;
                ttlStatus_->setText(result.error);
                rebuildBatchTtlPlan();
                return;
            }
            if (ttlChunkIndex_ < ttlPendingChunks_.size()) {
                ttlStatus_->setText(quesail::trText(QStringLiteral("正在执行：%1 / %2"))
                                        .arg(qMin(ttlPlan_.plannedCount, ttlChunkIndex_ * chunkSize))
                                        .arg(ttlPlan_.plannedCount));
                submitNextBatchTtlChunk();
                return;
            }
            ttlPhase_ = BatchTtlPhase::Idle;
            rebuildBatchTtlPlan();
            ttlStatus_->setText(quesail::trText(QStringLiteral("批量操作完成 · 成功 %1 个，失败 %2 个"))
                                    .arg(ttlAppliedCount_).arg(ttlFailedCount_));
            return;
        }
        ttlPhase_ = BatchTtlPhase::Idle;
        updateBatchTtlControls();
        return;
    }
    if (lane == Streams) {
        const auto phase = std::exchange(streamPhase_, StreamPhase::Idle);
        if (phase == StreamPhase::LoadingGroups) {
            if (!result.error.isEmpty()) {
                streamGroups_.clear();
                streamGroupsModel_->setResult({});
                streamConsumersModel_->setResult({});
                streamPendingModel_->setResult({});
                streamStatus_->setText(result.error);
            } else {
                streamGroups_ = quesail::parseRedisStreamGroupsResult(result);
                quesail::QueryResult tableRes;
                tableRes.columns = QStringList{"消费组", "消费者数", "待确认数", "最后投递 ID", "滞后"};
                for (const auto &g : std::as_const(streamGroups_)) {
                    tableRes.rows.append({g.name, qlonglong(g.consumers), qlonglong(g.pending),
                                          g.lastDeliveredId,
                                          g.lag.has_value() ? QVariant(qlonglong(*g.lag)) : QVariant(QStringLiteral("—"))});
                }
                streamGroupsModel_->setResult(std::move(tableRes));
                streamConsumersModel_->setResult({});
                streamPendingModel_->setResult({});
                streamPendingEntries_.clear();
                streamStatus_->setText(quesail::trText(QStringLiteral("已加载 %1 个消费组")).arg(streamGroups_.size()));
                if (!streamGroups_.isEmpty() && streamGroupsTable_) {
                    streamGroupsTable_->selectRow(0);
                    loadSelectedStreamGroupDetails();
                }
            }
            updateStreamControls();
            return;
        }
        if (phase == StreamPhase::LoadingGroupDetails) {
            if (!result.error.isEmpty() && outcome.results.isEmpty()) {
                streamStatus_->setText(result.error);
                updateStreamControls();
                return;
            }
            const auto consumers = outcome.results.size() >= 1
                ? quesail::parseRedisStreamConsumersResult(outcome.results.at(0))
                : QVector<quesail::RedisStreamConsumerInfo>{};
            const auto pending = outcome.results.size() >= 2
                ? quesail::parseRedisStreamPendingResult(outcome.results.at(1))
                : QVector<quesail::RedisStreamPendingEntry>{};

            quesail::QueryResult consumersRes;
            consumersRes.columns = QStringList{"消费者", "待确认数", "空闲时间（ms）"};
            for (const auto &c : consumers)
                consumersRes.rows.append({c.name, qlonglong(c.pending), qlonglong(c.idleMs)});
            streamConsumersModel_->setResult(std::move(consumersRes));

            streamPendingEntries_ = pending;
            quesail::QueryResult pendingRes;
            pendingRes.columns = QStringList{"消息 ID", "消费者", "空闲时间（ms）", "投递次数"};
            for (const auto &p : std::as_const(streamPendingEntries_))
                pendingRes.rows.append({p.messageId, p.consumer, qlonglong(p.idleMs), qlonglong(p.deliveryCount)});
            streamPendingModel_->setResult(std::move(pendingRes));

            streamStatus_->setText(quesail::trText(QStringLiteral("消费组 %1 · %2 个消费者 · %3 条待确认"))
                                       .arg(activeStreamGroup_).arg(consumers.size()).arg(pending.size()));
            updateStreamControls();
            return;
        }
        if (phase == StreamPhase::CreatingGroup) {
            if (!result.error.isEmpty()) {
                streamStatus_->setText(result.error);
                updateStreamControls();
            } else {
                streamStatus_->setText(QStringLiteral("消费组已创建"));
                loadStreamGroups();
            }
            return;
        }
        if (phase == StreamPhase::AckingPending) {
            if (!result.error.isEmpty()) {
                streamStatus_->setText(result.error);
                updateStreamControls();
            } else {
                const qint64 acked = result.rows.isEmpty() ? 0 : result.rows.first().value(1).toLongLong();
                streamStatus_->setText(quesail::trText(QStringLiteral("已确认 %1 条消息")).arg(acked));
                loadSelectedStreamGroupDetails();
            }
            return;
        }
        updateStreamControls();
        return;
    }
    if (lane == ClusterMonitor) {
        const auto phase = std::exchange(clusterPhase_, ClusterPhase::Idle);
        if (phase == ClusterPhase::LoadingTopology) {
            if (!result.error.isEmpty()) {
                clusterSummary_->setText(result.error);
                updateClusterMonitorControls();
                return;
            }
            const auto summary = quesail::parseRedisClusterSlotsResult(result);
            slotsBar_->setSummary(summary);
            quesail::QueryResult nodeRes;
            nodeRes.columns = QStringList{"节点", "槽位范围", "槽位数", "角色", "状态", "副本 / 来源"};
            if (!summary.ranges.isEmpty()) {
                for (const auto &range : summary.ranges) {
                    nodeRes.rows.append({
                        range.masterEndpoint(),
                        QStringLiteral("%1–%2").arg(range.startSlot).arg(range.endSlot),
                        qlonglong(range.slotCount()),
                        QStringLiteral("主分片"),
                        range.status,
                        range.replicas.join(QStringLiteral(", "))
                    });
                }
            } else {
                for (const auto &row : result.rows) {
                    nodeRes.rows.append({row.value(0), row.value(1), QVariant(0), row.value(2), row.value(3), row.value(4)});
                }
            }
            clusterNodesModel_->setResult(std::move(nodeRes));
            if (summary.ranges.isEmpty()) {
                clusterSummary_->setText(QStringLiteral("当前实例为单机或哨兵模式（无 16384 集群槽位分区）"));
            } else {
                clusterSummary_->setText(quesail::trText(QStringLiteral("已覆盖 %1 / %2 槽位 · %3 主分片 · %4 副本%5"))
                                             .arg(summary.coveredSlots)
                                             .arg(summary.totalSlots)
                                             .arg(summary.masterCount)
                                             .arg(summary.replicaCount)
                                             .arg(summary.completeCoverage
                                                      ? QString()
                                                      : quesail::trText(QStringLiteral(" · 缺失 %1 槽位")).arg(summary.missingSlots)));
            }
            updateClusterMonitorControls();
            return;
        }
        if (phase == ClusterPhase::PollingClients) {
            if (!result.error.isEmpty()) {
                stopCommandInspector();
                monitorStatus_->setText(result.error);
                return;
            }
            const QString rawText = result.rows.isEmpty() ? QString() : result.rows.first().value(1).toString();
            const QString now = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
            const auto entries = quesail::parseRedisClientListToEntries(rawText, now);
            const int cap = monitorCap_->currentData().toInt();
            for (const auto &e : entries) {
                if (monitorActive_ && monitorCollectedSinceStart_ >= cap)
                    break;
                monitorBuffer_.push(e);
                ++monitorCollectedSinceStart_;
            }
            refreshMonitorTable();
            if (monitorActive_ && monitorCollectedSinceStart_ >= cap) {
                stopCommandInspector();
                monitorStatus_->setText(quesail::trText(QStringLiteral("已达到采集上限 %1 条，已自动停止")).arg(cap));
            } else {
                monitorStatus_->setText(quesail::trText(QStringLiteral("已采集 %1 条（缓冲区 %2 / %3）"))
                                            .arg(monitorCollectedSinceStart_)
                                            .arg(monitorBuffer_.size())
                                            .arg(monitorBuffer_.maxEntries()));
            }
            updateClusterMonitorControls();
            return;
        }
        if (phase == ClusterPhase::MonitoringStream) {
            if (!result.error.isEmpty()) {
                monitorActive_ = false;
                monitorStatus_->setText(result.error);
            } else {
                previewUpdated(sessions_[ClusterMonitor], result);
                monitorActive_ = false;
                monitorStatus_->setText(quesail::trText(QStringLiteral("命令流采样完成 · 缓冲区 %1 条")).arg(monitorBuffer_.size()));
            }
            updateClusterMonitorControls();
            return;
        }
        updateClusterMonitorControls();
        return;
    }
    if (!result.rows.isEmpty()) {
        messageBuffer_.rows += result.rows;
        const auto extra = messageBuffer_.rows.size() - 200;
        if (extra > 0) messageBuffer_.rows.remove(0, extra);
        messages_->setResult(messageBuffer_);
    }
    if (outcome.sessionClosed || result.cancelled || (op == Operation::PubSubRead && !result.error.isEmpty()) ||
        (op == Operation::PubSubSubscribe && result.error.contains("已断开"))) {
        disconnectPubSub();
    } else if (result.error.isEmpty()) {
        if (op == Operation::PubSubOpen) {
            pubConnected_ = true;
            pubStatus_->setText("已连接");
        } else if (op == Operation::PubSubSubscribe) {
            pubStatus_->setText("已订阅");
            if (!pubTimer_.isActive()) pubTimer_.start();
        } else if (op == Operation::PubSubPublish) {
            pubStatus_->setText(quesail::trText(QString("已发布 · %1 个接收者")).arg(result.affectedRows));
        }
    }
    if (!result.error.isEmpty()) pubStatus_->setText(result.error);
    updatePubSubControls();
    if (const auto queued = std::exchange(queuedPubSub_, std::nullopt))
        requestPubSub(queued->operation, queued->field, queued->value, queued->number == 1);
}


RedisConsolePane::RedisConsolePane(const quesail::ConnectionProfile &profile, quesail::QueryService &service,
                                   RedisWorkspaceTools::Resolve resolve, QWidget *parent)
    : WorkspacePane(parent) {
    setObjectName("redisConsolePane");
    kind = quesail::WorkspaceTabKind::RedisConsole;
    profileId = profile.id;
    database = profile.database.isEmpty() ? QStringLiteral("0") : profile.database;
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 8, 12, 8);
    tools_ = new RedisWorkspaceTools(nullptr, profile, service, std::move(resolve), {}, this);
    layout->addWidget(tools_);
}

QJsonObject RedisConsolePane::sessionState() const {
    return {{"kind", "redisConsole"}, {"profileId", profileId}, {"database", database},
            {"commandDraft", tools_->commandDraft()}};
}

void RedisConsolePane::focusCommand() { tools_->openConsole(); }
void RedisConsolePane::runCommand() { tools_->runConsole(); }
void RedisConsolePane::setDraft(const QString &draft) { tools_->setCommandDraft(draft); }
void RedisConsolePane::setKeys(QVector<QByteArray> keys) { tools_->setKeys(std::move(keys)); }
void RedisConsolePane::disconnect() { tools_->disconnectSessions(); }
