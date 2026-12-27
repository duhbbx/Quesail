// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "config_watch_panel.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"

#include <QAbstractItemView>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QSpinBox>
#include <QSplitter>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTimer>
#include <QVBoxLayout>

ConfigWatchPanel::ConfigWatchPanel(quesail::DatabaseKind kind, QWidget *parent)
    : QWidget(parent), kind_(kind) {
    setObjectName(QStringLiteral("configWatchPanel"));
    setupUi();
    quesail::ui::bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
    updateButtonState();
}

ConfigWatchPanel::~ConfigWatchPanel() {
    if (pollTimer_)
        pollTimer_->stop();
}

void ConfigWatchPanel::setupUi() {
    using Icon = quesail::ui::QuickActionIcon;

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 6, 0, 0);
    root->setSpacing(6);

    auto *toolbar = new QHBoxLayout;
    quesail::ui::compactToolbarRow(toolbar, 0, 0, 0);

    titleLabel_ = new QLabel(quesail::trText(QStringLiteral("实时监听与变更流")), this);
    quesail::ui::applyRelativeFont(titleLabel_, 0, true);
    toolbar->addWidget(titleLabel_);
    toolbar->addSpacing(8);

    prefixInput_ = new quesail::ui::TextInput(this);
    prefixInput_->setObjectName(QStringLiteral("watchPrefixInput"));
    prefixInput_->setPlaceholderText(quesail::trText(QStringLiteral("监听前缀或键名")));
    prefixInput_->setMaximumWidth(240);
    toolbar->addWidget(prefixInput_);

    auto *intervalLabel = new QLabel(quesail::trText(QStringLiteral("间隔")), this);
    intervalLabel->setProperty("muted", true);
    toolbar->addWidget(intervalLabel);

    intervalSpin_ = new quesail::ui::NumberInput(this);
    intervalSpin_->setObjectName(QStringLiteral("watchIntervalSpin"));
    intervalSpin_->setRange(1, 300);
    intervalSpin_->setValue(5);
    intervalSpin_->setSuffix(QStringLiteral("s"));
    intervalSpin_->setMaximumWidth(72);
    toolbar->addWidget(intervalSpin_);

    toggleBtn_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("开始监听")),
        QStringLiteral("watchToggleBtn"), Icon::Run, this);
    clearBtn_ = new quesail::ui::Button(
        quesail::trText(QStringLiteral("清空")),
        QStringLiteral("watchClearBtn"), Icon::Erase, this);
    toolbar->addWidget(toggleBtn_);
    toolbar->addWidget(clearBtn_);

    toolbar->addStretch();

    countLabel_ = new QLabel(this);
    countLabel_->setObjectName(QStringLiteral("watchCountLabel"));
    countLabel_->setProperty("muted", true);
    countLabel_->setText(quesail::trText(QStringLiteral("共 %1 / %2 条")).arg(0).arg(kMaxWatchEvents));
    toolbar->addWidget(countLabel_);

    root->addLayout(toolbar);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);

    eventTable_ = new QTableWidget(splitter);
    eventTable_->setObjectName(QStringLiteral("watchEventTable"));
    eventTable_->setColumnCount(5);
    eventTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("时间")),
        quesail::trText(QStringLiteral("键 / 路径")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("版本")),
        quesail::trText(QStringLiteral("摘要")),
    });
    eventTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    eventTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    eventTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    eventTable_->setAlternatingRowColors(true);
    eventTable_->verticalHeader()->setVisible(false);
    eventTable_->verticalHeader()->setDefaultSectionSize(24);
    eventTable_->horizontalHeader()->setStretchLastSection(true);
    eventTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    eventTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
    eventTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    eventTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    eventTable_->setColumnWidth(1, 200);
    splitter->addWidget(eventTable_);

    auto *diffHost = new QWidget(splitter);
    auto *diffLayout = new QVBoxLayout(diffHost);
    diffLayout->setContentsMargins(6, 0, 0, 0);
    diffLayout->setSpacing(4);

    diffHeaderLabel_ = new QLabel(quesail::trText(QStringLiteral("选择左侧事件查看变更差异")), diffHost);
    diffHeaderLabel_->setObjectName(QStringLiteral("watchDiffHeaderLabel"));
    diffHeaderLabel_->setProperty("muted", true);
    diffHeaderLabel_->setProperty("i18nSkip", true);
    diffLayout->addWidget(diffHeaderLabel_);

    diffView_ = new QPlainTextEdit(diffHost);
    diffView_->setObjectName(QStringLiteral("watchDiffView"));
    diffView_->setReadOnly(true);
    diffView_->setLineWrapMode(QPlainTextEdit::NoWrap);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    diffView_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
#else
    QFontDatabase fdb;
    diffView_->setFont(fdb.systemFont(QFontDatabase::FixedFont));
#endif
    diffLayout->addWidget(diffView_, 1);
    splitter->addWidget(diffHost);

    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    root->addWidget(splitter, 1);

    pollTimer_ = new QTimer(this);
    pollTimer_->setInterval(intervalSpin_->value() * 1000);

    connect(pollTimer_, &QTimer::timeout, this, [this] {
        const QString p = watchPrefix();
        emit pollRequested(p);
        if (pollCallback_)
            pollCallback_(p);
    });
    connect(intervalSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [this](int secs) {
        if (pollTimer_)
            pollTimer_->setInterval(qMax(1, secs) * 1000);
    });
    connect(toggleBtn_, &QToolButton::clicked, this, &ConfigWatchPanel::toggleRunning);
    connect(clearBtn_, &QToolButton::clicked, this, &ConfigWatchPanel::clearEvents);
    connect(eventTable_, &QTableWidget::currentCellChanged, this,
            [this](int currentRow, int, int, int) {
                selectedRow_ = currentRow;
                renderEventDiff(currentRow);
                if (currentRow >= 0 && currentRow < int(events_.size()))
                    emit eventSelected(events_.at(currentRow));
            });
}

void ConfigWatchPanel::setDatabaseKind(quesail::DatabaseKind kind) {
    kind_ = kind;
}

void ConfigWatchPanel::setPollCallback(std::function<void(const QString &prefix)> cb) {
    pollCallback_ = std::move(cb);
}

void ConfigWatchPanel::setWatchPrefix(const QString &prefix) {
    if (prefixInput_)
        prefixInput_->setText(prefix);
}

QString ConfigWatchPanel::watchPrefix() const {
    return prefixInput_ ? prefixInput_->text().trimmed() : QString{};
}

void ConfigWatchPanel::setPollIntervalMs(int intervalMs) {
    const int secs = qBound(1, qMax(1000, intervalMs) / 1000, 300);
    if (intervalSpin_)
        intervalSpin_->setValue(secs);
    if (pollTimer_)
        pollTimer_->setInterval(qMax(100, intervalMs));
}

int ConfigWatchPanel::pollIntervalMs() const {
    return pollTimer_ ? pollTimer_->interval() : 5000;
}

void ConfigWatchPanel::setRunning(bool running) {
    if (running_ == running)
        return;
    running_ = running;
    if (pollTimer_) {
        if (running_) {
            pollTimer_->start();
            const QString p = watchPrefix();
            emit pollRequested(p);
            if (pollCallback_)
                pollCallback_(p);
        } else {
            pollTimer_->stop();
        }
    }
    updateButtonState();
}

void ConfigWatchPanel::toggleRunning() {
    setRunning(!running_);
}

void ConfigWatchPanel::updateButtonState() {
    if (!toggleBtn_)
        return;
    using Icon = quesail::ui::QuickActionIcon;
    if (running_) {
        toggleBtn_->setText(quesail::trText(QStringLiteral("暂停")));
        quesail::ui::setButtonIcon(toggleBtn_, Icon::Pause);
    } else {
        toggleBtn_->setText(quesail::trText(QStringLiteral("开始监听")));
        quesail::ui::setButtonIcon(toggleBtn_, Icon::Run);
    }
}

void ConfigWatchPanel::appendEvent(const quesail::ConfigWatchEvent &event) {
    appendEvents(QVector<quesail::ConfigWatchEvent>{event});
}

void ConfigWatchPanel::appendEvents(const QVector<quesail::ConfigWatchEvent> &events) {
    if (events.isEmpty() || !eventTable_)
        return;

    const auto &c = quesail::activeThemeSpec().colors;
    for (int i = 0; i < int(events.size()); ++i) {
        const auto &ev = events.at(i);
        events_.push_back(ev);
        if (int(events_.size()) > kMaxWatchEvents) {
            events_.removeFirst();
            eventTable_->removeRow(0);
            if (selectedRow_ > 0)
                --selectedRow_;
            else if (selectedRow_ == 0)
                selectedRow_ = -1;
        }
        const int row = eventTable_->rowCount();
        eventTable_->insertRow(row);

        auto *timeItem = new QTableWidgetItem(ev.timestamp);
        auto *keyItem = new QTableWidgetItem(ev.key);
        auto *typeItem = new QTableWidgetItem(quesail::configWatchEventKindLabel(ev.eventKind));
        auto *revItem = new QTableWidgetItem(ev.revision > 0 ? QString::number(ev.revision) : QString{});
        auto *sumItem = new QTableWidgetItem(ev.summary);

        if (ev.eventKind == quesail::ConfigWatchEventKind::Delete ||
            ev.eventKind == quesail::ConfigWatchEventKind::Expire) {
            typeItem->setForeground(QColor(c.danger));
        } else if (ev.eventKind == quesail::ConfigWatchEventKind::NodeCreated ||
                   ev.eventKind == quesail::ConfigWatchEventKind::Put) {
            typeItem->setForeground(QColor(c.success));
        } else {
            typeItem->setForeground(QColor(c.warning));
        }
        revItem->setForeground(QColor(c.textMuted));

        eventTable_->setItem(row, 0, timeItem);
        eventTable_->setItem(row, 1, keyItem);
        eventTable_->setItem(row, 2, typeItem);
        eventTable_->setItem(row, 3, revItem);
        eventTable_->setItem(row, 4, sumItem);
    }

    if (countLabel_) {
        countLabel_->setText(
            quesail::trText(QStringLiteral("共 %1 / %2 条"))
                .arg(int(events_.size()))
                .arg(kMaxWatchEvents));
    }
    if (eventTable_->rowCount() > 0 && selectedRow_ < 0)
        eventTable_->selectRow(eventTable_->rowCount() - 1);
}

void ConfigWatchPanel::clearEvents() {
    events_.clear();
    selectedRow_ = -1;
    if (eventTable_)
        eventTable_->setRowCount(0);
    if (diffHeaderLabel_)
        diffHeaderLabel_->setText(quesail::trText(QStringLiteral("选择左侧事件查看变更差异")));
    if (diffView_)
        diffView_->clear();
    if (countLabel_) {
        countLabel_->setText(
            quesail::trText(QStringLiteral("共 %1 / %2 条")).arg(0).arg(kMaxWatchEvents));
    }
}

void ConfigWatchPanel::selectEventRow(int row) {
    if (!eventTable_ || row < 0 || row >= eventTable_->rowCount())
        return;
    eventTable_->selectRow(row);
    selectedRow_ = row;
    renderEventDiff(row);
}

void ConfigWatchPanel::renderEventDiff(int row) {
    if (!diffView_ || !diffHeaderLabel_)
        return;
    if (row < 0 || row >= int(events_.size())) {
        diffHeaderLabel_->setText(quesail::trText(QStringLiteral("选择左侧事件查看变更差异")));
        diffView_->clear();
        return;
    }

    const auto &ev = events_.at(row);
    diffHeaderLabel_->setText(QStringLiteral("%1  [%2]  rev=%3")
                                  .arg(ev.key,
                                       quesail::configWatchEventKindLabel(ev.eventKind),
                                       QString::number(ev.revision)));

    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto lines = quesail::computeConfigLineDiff(ev.oldValue, ev.newValue);

    QColor addedBg(c.success);
    addedBg.setAlpha(spec.isDark ? 55 : 35);
    QColor removedBg(c.danger);
    removedBg.setAlpha(spec.isDark ? 55 : 35);

    QTextCharFormat equalFmt;
    equalFmt.setForeground(QColor(c.textMuted));

    QTextCharFormat addedFmt;
    addedFmt.setForeground(QColor(c.success));
    addedFmt.setBackground(addedBg);

    QTextCharFormat removedFmt;
    removedFmt.setForeground(QColor(c.danger));
    removedFmt.setBackground(removedBg);

    QTextCharFormat headerFmt;
    headerFmt.setForeground(QColor(c.textSecondary));

    diffView_->clear();
    QTextCursor cursor(diffView_->document());
    cursor.insertText(QStringLiteral("--- %1 (prev)\n+++ %1 (rev %2)")
                          .arg(ev.key, QString::number(ev.revision)),
                      headerFmt);
    for (int i = 0; i < int(lines.size()); ++i) {
        cursor.insertBlock();
        const auto &line = lines.at(i);
        if (line.kind == quesail::ConfigDiffLine::Kind::Added) {
            cursor.insertText(QStringLiteral("+ ") + line.text, addedFmt);
        } else if (line.kind == quesail::ConfigDiffLine::Kind::Removed) {
            cursor.insertText(QStringLiteral("- ") + line.text, removedFmt);
        } else {
            cursor.insertText(QStringLiteral("  ") + line.text, equalFmt);
        }
    }
}

void ConfigWatchPanel::rebuildRowColors() {
    if (!eventTable_)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    const int rows = qMin(eventTable_->rowCount(), int(events_.size()));
    for (int r = 0; r < rows; ++r) {
        const auto &ev = events_.at(r);
        if (auto *typeItem = eventTable_->item(r, 2)) {
            if (ev.eventKind == quesail::ConfigWatchEventKind::Delete ||
                ev.eventKind == quesail::ConfigWatchEventKind::Expire) {
                typeItem->setForeground(QColor(c.danger));
            } else if (ev.eventKind == quesail::ConfigWatchEventKind::NodeCreated ||
                       ev.eventKind == quesail::ConfigWatchEventKind::Put) {
                typeItem->setForeground(QColor(c.success));
            } else {
                typeItem->setForeground(QColor(c.warning));
            }
        }
        if (auto *revItem = eventTable_->item(r, 3))
            revItem->setForeground(QColor(c.textMuted));
    }
}

void ConfigWatchPanel::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });

    rebuildRowColors();
    if (selectedRow_ >= 0 && selectedRow_ < int(events_.size()))
        renderEventDiff(selectedRow_);
}
