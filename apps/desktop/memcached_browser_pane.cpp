// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "memcached_browser_pane.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "quick_action_icons.hpp"

#include <QAbstractItemView>
#include <QDateTime>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QMetaObject>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>
#include <limits>

namespace quesail::ui {
namespace {

constexpr int kDefaultScanLimit = 500;
constexpr int kMaxPreviewValueBytes = 1024 * 1024;
constexpr int kMaxTtlSeconds = 30 * 24 * 3600;

QColor tokenColor(const QString &primary, const QString &fallback) {
    QColor color(primary);
    if (!color.isValid())
        color = QColor(fallback);
    return color;
}

QString formatByteCount(qint64 bytes) {
    if (bytes < 0)
        return QStringLiteral("-");
    if (bytes < 1024)
        return quesail::trText(QStringLiteral("%1 B")).arg(bytes);
    if (bytes < 1024 * 1024)
        return quesail::trText(QStringLiteral("%1 KiB")).arg(QString::number(double(bytes) / 1024.0, 'f', 1));
    if (bytes < 1024LL * 1024 * 1024)
        return quesail::trText(QStringLiteral("%1 MiB"))
            .arg(QString::number(double(bytes) / (1024.0 * 1024.0), 'f', 2));
    return quesail::trText(QStringLiteral("%1 GiB"))
        .arg(QString::number(double(bytes) / (1024.0 * 1024.0 * 1024.0), 'f', 2));
}

QString formatExpireEpoch(qint64 epoch) {
    if (epoch <= 0)
        return quesail::trText(QStringLiteral("永不过期"));
    const QDateTime dt = QDateTime::fromSecsSinceEpoch(epoch);
    if (!dt.isValid())
        return QString::number(epoch);
    return dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
}

bool bytesLookBinary(const QByteArray &raw) {
    const int n = int(raw.size());
    for (int i = 0; i < n; ++i) {
        const unsigned char ch = static_cast<unsigned char>(raw.at(i));
        if (ch == 0x00 || (ch < 0x20 && ch != '\t' && ch != '\r' && ch != '\n'))
            return true;
    }
    return false;
}

QTableWidgetItem *makeCell(const QString &text, Qt::Alignment align = Qt::AlignLeft | Qt::AlignVCenter) {
    auto *item = new QTableWidgetItem(text);
    item->setTextAlignment(int(align));
    return item;
}

void applyTablePalette(QTableWidget *table, const quesail::ThemeColorTokens &c) {
    if (!table)
        return;
    QPalette pal = table->palette();
    pal.setColor(QPalette::Base, tokenColor(c.bgSurface, c.bgCanvas));
    pal.setColor(QPalette::AlternateBase, tokenColor(c.bgSubtle, c.bgCanvas));
    pal.setColor(QPalette::Text, tokenColor(c.textPrimary, c.textSecondary));
    pal.setColor(QPalette::Highlight, tokenColor(c.bgSelected, c.accent));
    pal.setColor(QPalette::HighlightedText, tokenColor(c.textPrimary, c.textSelected));
    table->setPalette(pal);
}

} // namespace

MemcachedBrowserPane::MemcachedBrowserPane(const quesail::ConnectionProfile &profile,
                                           QWidget *parent)
    : QWidget(parent), profile_(profile) {
    setObjectName(QStringLiteral("memcachedBrowserPane"));

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(10, 10, 10, 8);
    rootLayout->setSpacing(8);

    // Top summary strip
    auto *summaryStrip = new QWidget(this);
    auto *summaryLayout = new QHBoxLayout(summaryStrip);
    summaryLayout->setContentsMargins(0, 0, 0, 0);
    summaryLayout->setSpacing(8);

    const SummaryCard versionCard = buildSummaryCard(
        quesail::trText(QStringLiteral("版本")),
        QStringLiteral("memcachedSummaryVersionCard"),
        summaryStrip);
    versionValue_ = versionCard.valueLabel;
    summaryCards_.append(versionCard);
    summaryLayout->addWidget(versionCard.frame, 1);

    const SummaryCard hitRateCard = buildSummaryCard(
        quesail::trText(QStringLiteral("命中率")),
        QStringLiteral("memcachedSummaryHitRateCard"),
        summaryStrip);
    hitRateValue_ = hitRateCard.valueLabel;
    summaryCards_.append(hitRateCard);
    summaryLayout->addWidget(hitRateCard.frame, 1);

    const SummaryCard memoryCard = buildSummaryCard(
        quesail::trText(QStringLiteral("内存")),
        QStringLiteral("memcachedSummaryMemoryCard"),
        summaryStrip);
    memoryValue_ = memoryCard.valueLabel;
    summaryCards_.append(memoryCard);
    summaryLayout->addWidget(memoryCard.frame, 2);

    const SummaryCard itemsCard = buildSummaryCard(
        quesail::trText(QStringLiteral("当前键数")),
        QStringLiteral("memcachedSummaryItemsCard"),
        summaryStrip);
    itemsValue_ = itemsCard.valueLabel;
    summaryCards_.append(itemsCard);
    summaryLayout->addWidget(itemsCard.frame, 1);

    const SummaryCard evictionsCard = buildSummaryCard(
        quesail::trText(QStringLiteral("驱逐次数")),
        QStringLiteral("memcachedSummaryEvictionsCard"),
        summaryStrip);
    evictionsValue_ = evictionsCard.valueLabel;
    summaryCards_.append(evictionsCard);
    summaryLayout->addWidget(evictionsCard.frame, 1);

    auto *actionsBox = new QWidget(summaryStrip);
    auto *actionsLayout = new QVBoxLayout(actionsBox);
    actionsLayout->setContentsMargins(0, 0, 0, 0);
    actionsLayout->setSpacing(4);

    refreshBtn_ = new Button(quesail::trText(QStringLiteral("刷新")),
                             QStringLiteral("memcachedRefreshButton"),
                             QuickActionIcon::Refresh,
                             actionsBox);
    flushBtn_ = new Button(quesail::trText(QStringLiteral("清空缓存")),
                           QStringLiteral("memcachedFlushButton"),
                           QuickActionIcon::Erase,
                           actionsBox);
    actionsLayout->addWidget(refreshBtn_);
    actionsLayout->addWidget(flushBtn_);
    summaryLayout->addWidget(actionsBox, 0);

    rootLayout->addWidget(summaryStrip);

    // Main tab widget
    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("memcachedBrowserTabs"));

    auto *keysPage = new QWidget(tabs_);
    buildKeysTab(keysPage);
    tabs_->addTab(keysPage, quesail::trText(QStringLiteral("键浏览")));

    auto *slabsPage = new QWidget(tabs_);
    buildSlabsTab(slabsPage);
    tabs_->addTab(slabsPage, quesail::trText(QStringLiteral("Slab 统计")));

    auto *metricsPage = new QWidget(tabs_);
    buildMetricsTab(metricsPage);
    tabs_->addTab(metricsPage, quesail::trText(QStringLiteral("运行指标")));

    rootLayout->addWidget(tabs_, 1);

    statusLabel_ = new SingleLineStatusLabel(
        quesail::trText(QStringLiteral("就绪，点击刷新加载 Memcached 状态")),
        this);
    statusLabel_->setObjectName(QStringLiteral("memcachedStatusLabel"));
    rootLayout->addWidget(statusLabel_);

    connect(refreshBtn_, &QToolButton::clicked, this, [this] { refreshAll(); });
    connect(flushBtn_, &QToolButton::clicked, this, [this] { confirmFlushAll(); });

    QPointer<MemcachedBrowserPane> self(this);
    bindThemeRefresh(this, [self] {
        if (self)
            self->refreshTheme();
    });
}

MemcachedBrowserPane::~MemcachedBrowserPane() {
    ++summaryGen_;
    ++slabsGen_;
    ++scanGen_;
    ++valueGen_;
    ++opGen_;
}

MemcachedBrowserPane::SummaryCard MemcachedBrowserPane::buildSummaryCard(
    const QString &title,
    const QString &objectName,
    QWidget *parent) {
    SummaryCard card;
    card.frame = new QFrame(parent);
    card.frame->setObjectName(objectName);
    styleCardPanel(card.frame);

    auto *layout = new QVBoxLayout(card.frame);
    layout->setContentsMargins(10, 6, 10, 6);
    layout->setSpacing(2);

    card.titleLabel = new QLabel(title, card.frame);
    card.titleLabel->setFont(adjustedFont(card.titleLabel->font(), -1.0));

    card.valueLabel = new QLabel(QStringLiteral("-"), card.frame);
    card.valueLabel->setProperty("i18nSkip", true);
    QFont valFont = adjustedFont(card.valueLabel->font(), 1.5);
    valFont.setBold(true);
    card.valueLabel->setFont(valFont);

    layout->addWidget(card.titleLabel);
    layout->addWidget(card.valueLabel);
    return card;
}

void MemcachedBrowserPane::buildKeysTab(QWidget *tabPage) {
    auto *layout = new QVBoxLayout(tabPage);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(6);

    auto *toolbar = new QWidget(tabPage);
    auto *tbLayout = new QHBoxLayout(toolbar);
    tbLayout->setContentsMargins(0, 0, 0, 0);
    tbLayout->setSpacing(6);

    prefixInput_ = new TextInput(toolbar);
    prefixInput_->setObjectName(QStringLiteral("memcachedPrefixInput"));
    prefixInput_->setPlaceholderText(quesail::trText(QStringLiteral("键前缀过滤")));
    prefixInput_->setClearButtonEnabled(true);

    scanBtn_ = new Button(quesail::trText(QStringLiteral("扫描键")),
                          QStringLiteral("memcachedScanKeysButton"),
                          QuickActionIcon::Search,
                          toolbar);

    keyCountLabel_ = new QLabel(quesail::trText(QStringLiteral("0 个键")), toolbar);
    keyCountLabel_->setObjectName(QStringLiteral("memcachedKeyCountLabel"));

    tbLayout->addWidget(prefixInput_, 1);
    tbLayout->addWidget(scanBtn_);
    tbLayout->addWidget(keyCountLabel_);
    layout->addWidget(toolbar);

    keysSplitter_ = new QSplitter(Qt::Horizontal, tabPage);
    keysSplitter_->setObjectName(QStringLiteral("memcachedKeysSplitter"));

    keysTable_ = new QTableWidget(keysSplitter_);
    keysTable_->setObjectName(QStringLiteral("memcachedKeysTable"));
    keysTable_->setColumnCount(4);
    keysTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("键")),
        quesail::trText(QStringLiteral("大小")),
        quesail::trText(QStringLiteral("过期时间")),
        quesail::trText(QStringLiteral("Slab"))
    });
    keysTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    keysTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    keysTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    keysTable_->setAlternatingRowColors(true);
    keysTable_->verticalHeader()->setVisible(false);
    keysTable_->verticalHeader()->setDefaultSectionSize(24);
    keysTable_->horizontalHeader()->setStretchLastSection(false);
    keysTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    keysTable_->setColumnWidth(1, 90);
    keysTable_->setColumnWidth(2, 145);
    keysTable_->setColumnWidth(3, 55);
    keysTable_->setProperty("i18nSkip", true);

    auto *inspector = new QWidget(keysSplitter_);
    inspector->setObjectName(QStringLiteral("memcachedInspectorPanel"));
    auto *inspLayout = new QVBoxLayout(inspector);
    inspLayout->setContentsMargins(6, 0, 0, 0);
    inspLayout->setSpacing(6);

    auto *metaForm = new QFormLayout();
    metaForm->setContentsMargins(0, 0, 0, 0);
    metaForm->setHorizontalSpacing(8);
    metaForm->setVerticalSpacing(6);

    keyEdit_ = new TextInput(inspector);
    keyEdit_->setObjectName(QStringLiteral("memcachedKeyEdit"));
    keyEdit_->setPlaceholderText(quesail::trText(QStringLiteral("输入键名")));
    keyEdit_->setProperty("i18nSkip", true);

    ttlSpin_ = new NumberInput(inspector);
    ttlSpin_->setObjectName(QStringLiteral("memcachedTtlSpin"));
    ttlSpin_->setRange(0, kMaxTtlSeconds);
    ttlSpin_->setSuffix(QStringLiteral(" s"));
    ttlSpin_->setToolTip(quesail::trText(QStringLiteral("0 表示永不过期")));

    flagsSpin_ = new NumberInput(inspector);
    flagsSpin_->setObjectName(QStringLiteral("memcachedFlagsSpin"));
    flagsSpin_->setRange(0, std::numeric_limits<int>::max());

    metaForm->addRow(quesail::trText(QStringLiteral("键名")), keyEdit_);
    metaForm->addRow(quesail::trText(QStringLiteral("TTL")), ttlSpin_);
    metaForm->addRow(quesail::trText(QStringLiteral("Flags")), flagsSpin_);
    inspLayout->addLayout(metaForm);

    auto *formatBar = new QWidget(inspector);
    auto *fmtLayout = new QHBoxLayout(formatBar);
    fmtLayout->setContentsMargins(0, 0, 0, 0);
    fmtLayout->setSpacing(4);

    auto *fmtLabel = new QLabel(quesail::trText(QStringLiteral("显示格式")), formatBar);
    rawFormatBtn_ = new Button(quesail::trText(QStringLiteral("原始")),
                               QStringLiteral("memcachedRawFormatButton"),
                               formatBar);
    rawFormatBtn_->setCheckable(true);
    jsonFormatBtn_ = new Button(quesail::trText(QStringLiteral("JSON 格式化")),
                                QStringLiteral("memcachedJsonFormatButton"),
                                formatBar);
    jsonFormatBtn_->setCheckable(true);
    updateFormatButtons(true);

    fmtLayout->addWidget(fmtLabel);
    fmtLayout->addWidget(rawFormatBtn_);
    fmtLayout->addWidget(jsonFormatBtn_);
    fmtLayout->addStretch(1);
    inspLayout->addWidget(formatBar);

    valueEdit_ = new QPlainTextEdit(inspector);
    valueEdit_->setObjectName(QStringLiteral("memcachedValueEdit"));
    valueEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    valueEdit_->setProperty("i18nSkip", true);
    inspLayout->addWidget(valueEdit_, 1);

    auto *opBar = new QWidget(inspector);
    auto *opLayout = new QHBoxLayout(opBar);
    opLayout->setContentsMargins(0, 0, 0, 0);
    opLayout->setSpacing(6);

    saveKeyBtn_ = new Button(quesail::trText(QStringLiteral("保存键值")),
                             QStringLiteral("memcachedSaveKeyButton"),
                             QuickActionIcon::Save,
                             opBar);
    touchKeyBtn_ = new Button(quesail::trText(QStringLiteral("更新 TTL")),
                              QStringLiteral("memcachedTouchKeyButton"),
                              QuickActionIcon::Refresh,
                              opBar);
    deleteKeyBtn_ = new Button(quesail::trText(QStringLiteral("删除键")),
                               QStringLiteral("memcachedDeleteKeyButton"),
                               QuickActionIcon::Remove,
                               opBar);

    opLayout->addWidget(saveKeyBtn_);
    opLayout->addWidget(touchKeyBtn_);
    opLayout->addWidget(deleteKeyBtn_);
    opLayout->addStretch(1);
    inspLayout->addWidget(opBar);

    keysSplitter_->addWidget(keysTable_);
    keysSplitter_->addWidget(inspector);
    keysSplitter_->setStretchFactor(0, 3);
    keysSplitter_->setStretchFactor(1, 3);
    keysSplitter_->setSizes({420, 440});
    layout->addWidget(keysSplitter_, 1);

    connect(scanBtn_, &QToolButton::clicked, this, [this] { scanKeysAsync(); });
    connect(prefixInput_, &QLineEdit::returnPressed, this, [this] { scanKeysAsync(); });
    connect(keysTable_, &QTableWidget::currentCellChanged, this,
            [this](int currentRow, int, int, int) {
                if (currentRow < 0 || currentRow >= int(currentKeys_.size()))
                    return;
                loadKeyValueAsync(currentKeys_.at(currentRow).key);
            });
    connect(rawFormatBtn_, &QToolButton::clicked, this, [this] {
        prettyFormat_ = false;
        updateFormatButtons(false);
        renderInspectorValue();
    });
    connect(jsonFormatBtn_, &QToolButton::clicked, this, [this] {
        prettyFormat_ = true;
        updateFormatButtons(true);
        renderInspectorValue();
    });
    connect(saveKeyBtn_, &QToolButton::clicked, this, [this] { saveCurrentKey(); });
    connect(touchKeyBtn_, &QToolButton::clicked, this, [this] { touchCurrentKey(); });
    connect(deleteKeyBtn_, &QToolButton::clicked, this, [this] { deleteCurrentKey(); });
}

void MemcachedBrowserPane::buildSlabsTab(QWidget *tabPage) {
    auto *layout = new QVBoxLayout(tabPage);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(6);

    slabsTable_ = new QTableWidget(tabPage);
    slabsTable_->setObjectName(QStringLiteral("memcachedSlabsTable"));
    slabsTable_->setColumnCount(8);
    slabsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("Slab ID")),
        quesail::trText(QStringLiteral("块大小")),
        quesail::trText(QStringLiteral("已用 / 总块")),
        quesail::trText(QStringLiteral("页数")),
        quesail::trText(QStringLiteral("请求内存")),
        quesail::trText(QStringLiteral("命中")),
        quesail::trText(QStringLiteral("写入")),
        quesail::trText(QStringLiteral("驱逐"))
    });
    slabsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    slabsTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    slabsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    slabsTable_->setAlternatingRowColors(true);
    slabsTable_->verticalHeader()->setVisible(false);
    slabsTable_->verticalHeader()->setDefaultSectionSize(24);
    slabsTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    slabsTable_->horizontalHeader()->setStretchLastSection(true);
    slabsTable_->setProperty("i18nSkip", true);
    layout->addWidget(slabsTable_, 1);
}

void MemcachedBrowserPane::buildMetricsTab(QWidget *tabPage) {
    auto *layout = new QVBoxLayout(tabPage);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(6);

    metricFilterInput_ = new TextInput(tabPage);
    metricFilterInput_->setObjectName(QStringLiteral("memcachedMetricFilterInput"));
    metricFilterInput_->setPlaceholderText(quesail::trText(QStringLiteral("过滤指标名")));
    metricFilterInput_->setClearButtonEnabled(true);
    layout->addWidget(metricFilterInput_);

    metricsTable_ = new QTableWidget(tabPage);
    metricsTable_->setObjectName(QStringLiteral("memcachedMetricsTable"));
    metricsTable_->setColumnCount(2);
    metricsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("指标名")),
        quesail::trText(QStringLiteral("当前值"))
    });
    metricsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    metricsTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    metricsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    metricsTable_->setAlternatingRowColors(true);
    metricsTable_->verticalHeader()->setVisible(false);
    metricsTable_->verticalHeader()->setDefaultSectionSize(24);
    metricsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    metricsTable_->horizontalHeader()->setStretchLastSection(true);
    metricsTable_->setColumnWidth(0, 260);
    metricsTable_->setProperty("i18nSkip", true);
    layout->addWidget(metricsTable_, 1);

    connect(metricFilterInput_, &QLineEdit::textChanged, this, [this] { filterMetricsTable(); });
}

void MemcachedBrowserPane::refreshAll() {
    setStatus(quesail::trText(QStringLiteral("正在刷新 Memcached 状态")), false);
    fetchSummaryAsync();
    fetchSlabsAsync();
    scanKeysAsync();
}

void MemcachedBrowserPane::fetchSummaryAsync() {
    const quint64 gen = ++summaryGen_;
    const quesail::ConnectionProfile profile = profile_;
    QPointer<MemcachedBrowserPane> self(this);
    QThread *thread = QThread::create([self, gen, profile] {
        try {
            QString err;
            const quesail::MemcachedServerSummary summary = quesail::fetchMemcachedSummary(profile, &err);
            if (!self)
                return;
            QMetaObject::invokeMethod(self.data(), [self, gen, summary, err] {
                if (!self || self->summaryGen_ != gen)
                    return;
                if (!err.isEmpty()) {
                    self->setStatus(err, true);
                    return;
                }
                self->applySummary(summary);
            }, Qt::QueuedConnection);
        } catch (const std::exception &e) {
            const QString msg = QString::fromUtf8(e.what());
            if (self)
                QMetaObject::invokeMethod(self.data(), [self, gen, msg] { if (self && self->summaryGen_ == gen) self->setStatus(msg, true); }, Qt::QueuedConnection);
        } catch (...) {}
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void MemcachedBrowserPane::fetchSlabsAsync() {
    const quint64 gen = ++slabsGen_;
    const quesail::ConnectionProfile profile = profile_;
    QPointer<MemcachedBrowserPane> self(this);
    QThread *thread = QThread::create([self, gen, profile] {
        try {
            QString err;
            const QVector<quesail::MemcachedSlabInfo> slabs = quesail::fetchMemcachedSlabs(profile, &err);
            if (!self)
                return;
            QMetaObject::invokeMethod(self.data(), [self, gen, slabs, err] {
                if (!self || self->slabsGen_ != gen)
                    return;
                if (!err.isEmpty()) {
                    self->setStatus(err, true);
                    return;
                }
                self->applySlabs(slabs);
            }, Qt::QueuedConnection);
        } catch (const std::exception &e) {
            const QString msg = QString::fromUtf8(e.what());
            if (self)
                QMetaObject::invokeMethod(self.data(), [self, gen, msg] { if (self && self->slabsGen_ == gen) self->setStatus(msg, true); }, Qt::QueuedConnection);
        } catch (...) {}
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void MemcachedBrowserPane::scanKeysAsync() {
    const quint64 gen = ++scanGen_;
    const quesail::ConnectionProfile profile = profile_;
    const QString prefix = prefixInput_->text().trimmed();
    QPointer<MemcachedBrowserPane> self(this);
    QThread *thread = QThread::create([self, gen, profile, prefix] {
        try {
            const quesail::MemcachedScanResult result =
                quesail::scanMemcachedKeys(profile, prefix, kDefaultScanLimit);
            if (!self)
                return;
            QMetaObject::invokeMethod(self.data(), [self, gen, result] {
                if (!self || self->scanGen_ != gen)
                    return;
                self->applyScanResult(result);
            }, Qt::QueuedConnection);
        } catch (const std::exception &e) {
            const QString msg = QString::fromUtf8(e.what());
            if (self)
                QMetaObject::invokeMethod(self.data(), [self, gen, msg] { if (self && self->scanGen_ == gen) self->setStatus(msg, true); }, Qt::QueuedConnection);
        } catch (...) {}
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void MemcachedBrowserPane::loadKeyValueAsync(const QString &key) {
    if (key.isEmpty())
        return;
    const quint64 gen = ++valueGen_;
    const quesail::ConnectionProfile profile = profile_;
    QPointer<MemcachedBrowserPane> self(this);
    QThread *thread = QThread::create([self, gen, profile, key] {
        try {
            const quesail::MemcachedValueItem item =
                quesail::getMemcachedValue(profile, key, kMaxPreviewValueBytes);
            if (!self)
                return;
            QMetaObject::invokeMethod(self.data(), [self, gen, item] {
                if (!self || self->valueGen_ != gen)
                    return;
                self->applyValueItem(item);
            }, Qt::QueuedConnection);
        } catch (const std::exception &e) {
            const QString msg = QString::fromUtf8(e.what());
            if (self)
                QMetaObject::invokeMethod(self.data(), [self, gen, msg] { if (self && self->valueGen_ == gen) self->setStatus(msg, true); }, Qt::QueuedConnection);
        } catch (...) {}
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void MemcachedBrowserPane::saveCurrentKey() {
    const QString key = keyEdit_->text().trimmed();
    if (key.isEmpty()) {
        setStatus(quesail::trText(QStringLiteral("请输入要保存的键名")), true);
        return;
    }
    const QByteArray payload = valueEdit_->toPlainText().toUtf8();
    const int exptime = ttlSpin_->value();
    const int flags = flagsSpin_->value();
    const quint64 gen = ++opGen_;
    const quesail::ConnectionProfile profile = profile_;
    QPointer<MemcachedBrowserPane> self(this);
    QThread *thread = QThread::create([self, gen, profile, key, payload, exptime, flags] {
        try {
            const quesail::MemcachedOpResult res =
                quesail::setMemcachedValue(profile, key, payload, exptime, flags);
            if (!self)
                return;
            QMetaObject::invokeMethod(self.data(), [self, gen, key, payload, res] {
                if (!self || self->opGen_ != gen)
                    return;
                if (!res.ok) {
                    self->setStatus(res.error, true);
                    return;
                }
                self->currentRawValue_ = payload;
                self->currentValueIsBinary_ = bytesLookBinary(payload);
                self->setStatus(quesail::trText(QStringLiteral("已保存键：%1")).arg(key), false);
                self->fetchSummaryAsync();
                self->scanKeysAsync();
            }, Qt::QueuedConnection);
        } catch (const std::exception &e) {
            const QString msg = QString::fromUtf8(e.what());
            if (self)
                QMetaObject::invokeMethod(self.data(), [self, gen, msg] { if (self && self->opGen_ == gen) self->setStatus(msg, true); }, Qt::QueuedConnection);
        } catch (...) {}
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void MemcachedBrowserPane::touchCurrentKey() {
    const QString key = keyEdit_->text().trimmed();
    if (key.isEmpty()) {
        setStatus(quesail::trText(QStringLiteral("请输入要更新 TTL 的键名")), true);
        return;
    }
    const int exptime = ttlSpin_->value();
    const quint64 gen = ++opGen_;
    const quesail::ConnectionProfile profile = profile_;
    QPointer<MemcachedBrowserPane> self(this);
    QThread *thread = QThread::create([self, gen, profile, key, exptime] {
        try {
            const quesail::MemcachedOpResult res =
                quesail::touchMemcachedKey(profile, key, exptime);
            if (!self)
                return;
            QMetaObject::invokeMethod(self.data(), [self, gen, key, res] {
                if (!self || self->opGen_ != gen)
                    return;
                if (!res.ok) {
                    self->setStatus(res.error, true);
                    return;
                }
                self->setStatus(quesail::trText(QStringLiteral("已更新键 TTL：%1")).arg(key), false);
            }, Qt::QueuedConnection);
        } catch (const std::exception &e) {
            const QString msg = QString::fromUtf8(e.what());
            if (self)
                QMetaObject::invokeMethod(self.data(), [self, gen, msg] { if (self && self->opGen_ == gen) self->setStatus(msg, true); }, Qt::QueuedConnection);
        } catch (...) {}
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void MemcachedBrowserPane::deleteCurrentKey() {
    const QString key = keyEdit_->text().trimmed();
    if (key.isEmpty()) {
        setStatus(quesail::trText(QStringLiteral("请先选择或输入要删除的键名")), true);
        return;
    }
    const QMessageBox::StandardButton choice = QMessageBox::warning(
        this,
        quesail::trText(QStringLiteral("确认删除键")),
        quesail::trText(QStringLiteral("确定要删除键“%1”吗？此操作不可撤销。")).arg(key),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (choice != QMessageBox::Yes)
        return;

    const quint64 gen = ++opGen_;
    const quesail::ConnectionProfile profile = profile_;
    QPointer<MemcachedBrowserPane> self(this);
    QThread *thread = QThread::create([self, gen, profile, key] {
        try {
            const quesail::MemcachedOpResult res = quesail::deleteMemcachedKey(profile, key);
            if (!self)
                return;
            QMetaObject::invokeMethod(self.data(), [self, gen, key, res] {
                if (!self || self->opGen_ != gen)
                    return;
                if (!res.ok) {
                    self->setStatus(res.error, true);
                    return;
                }
                self->currentRawValue_.clear();
                self->valueEdit_->clear();
                self->setStatus(quesail::trText(QStringLiteral("已删除键：%1")).arg(key), false);
                self->fetchSummaryAsync();
                self->scanKeysAsync();
            }, Qt::QueuedConnection);
        } catch (const std::exception &e) {
            const QString msg = QString::fromUtf8(e.what());
            if (self)
                QMetaObject::invokeMethod(self.data(), [self, gen, msg] { if (self && self->opGen_ == gen) self->setStatus(msg, true); }, Qt::QueuedConnection);
        } catch (...) {}
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void MemcachedBrowserPane::confirmFlushAll() {
    const QMessageBox::StandardButton choice = QMessageBox::warning(
        this,
        quesail::trText(QStringLiteral("确认清空缓存")),
        quesail::trText(QStringLiteral("此操作将执行 flush_all 并使当前 Memcached 实例中的所有键失效，确定继续吗？")),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (choice != QMessageBox::Yes)
        return;

    const quint64 gen = ++opGen_;
    const quesail::ConnectionProfile profile = profile_;
    QPointer<MemcachedBrowserPane> self(this);
    QThread *thread = QThread::create([self, gen, profile] {
        try {
            const quesail::MemcachedOpResult res = quesail::flushMemcachedAll(profile);
            if (!self)
                return;
            QMetaObject::invokeMethod(self.data(), [self, gen, res] {
                if (!self || self->opGen_ != gen)
                    return;
                if (!res.ok) {
                    self->setStatus(res.error, true);
                    return;
                }
                self->currentRawValue_.clear();
                self->valueEdit_->clear();
                self->setStatus(quesail::trText(QStringLiteral("已清空全部缓存")), false);
                self->refreshAll();
            }, Qt::QueuedConnection);
        } catch (const std::exception &e) {
            const QString msg = QString::fromUtf8(e.what());
            if (self)
                QMetaObject::invokeMethod(self.data(), [self, gen, msg] { if (self && self->opGen_ == gen) self->setStatus(msg, true); }, Qt::QueuedConnection);
        } catch (...) {}
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void MemcachedBrowserPane::applySummary(const quesail::MemcachedServerSummary &summary) {
    versionValue_->setText(summary.version.isEmpty() ? QStringLiteral("-") : summary.version);
    hitRateValue_->setText(QStringLiteral("%1%").arg(QString::number(summary.hitRatePercent, 'f', 1)));
    memoryValue_->setText(QStringLiteral("%1 / %2")
                              .arg(formatByteCount(summary.bytesUsed),
                                   formatByteCount(summary.limitMaxBytes)));
    itemsValue_->setText(QString::number(summary.currItems));
    evictionsValue_->setText(QString::number(summary.evictions));
    rawStats_ = summary.rawStats;
    filterMetricsTable();
}

void MemcachedBrowserPane::applySlabs(const QVector<quesail::MemcachedSlabInfo> &slabs) {
    slabsTable_->setRowCount(int(slabs.size()));
    for (int row = 0; row < int(slabs.size()); ++row) {
        const quesail::MemcachedSlabInfo &s = slabs.at(row);
        slabsTable_->setItem(row, 0, makeCell(QString::number(s.slabId), Qt::AlignRight | Qt::AlignVCenter));
        slabsTable_->setItem(row, 1, makeCell(formatByteCount(s.chunkSize), Qt::AlignRight | Qt::AlignVCenter));
        slabsTable_->setItem(row, 2, makeCell(QStringLiteral("%1 / %2").arg(s.usedChunks).arg(s.totalChunks),
                                              Qt::AlignRight | Qt::AlignVCenter));
        slabsTable_->setItem(row, 3, makeCell(QString::number(s.totalPages), Qt::AlignRight | Qt::AlignVCenter));
        slabsTable_->setItem(row, 4, makeCell(formatByteCount(s.memRequested), Qt::AlignRight | Qt::AlignVCenter));
        slabsTable_->setItem(row, 5, makeCell(QString::number(s.getHits), Qt::AlignRight | Qt::AlignVCenter));
        slabsTable_->setItem(row, 6, makeCell(QString::number(s.cmdSet), Qt::AlignRight | Qt::AlignVCenter));
        slabsTable_->setItem(row, 7, makeCell(QString::number(s.evictions), Qt::AlignRight | Qt::AlignVCenter));
    }
}

void MemcachedBrowserPane::applyScanResult(const quesail::MemcachedScanResult &result) {
    if (!result.ok) {
        setStatus(result.error.isEmpty()
                      ? quesail::trText(QStringLiteral("扫描键失败"))
                      : result.error,
                  true);
        return;
    }
    currentKeys_ = result.keys;
    keysTable_->setRowCount(int(currentKeys_.size()));
    for (int row = 0; row < int(currentKeys_.size()); ++row) {
        const quesail::MemcachedKeyEntry &e = currentKeys_.at(row);
        keysTable_->setItem(row, 0, makeCell(e.key));
        keysTable_->setItem(row, 1, makeCell(formatByteCount(e.sizeBytes), Qt::AlignRight | Qt::AlignVCenter));
        keysTable_->setItem(row, 2, makeCell(formatExpireEpoch(e.expiresEpoch)));
        keysTable_->setItem(row, 3, makeCell(QString::number(e.slabId), Qt::AlignRight | Qt::AlignVCenter));
    }
    keyCountLabel_->setText(
        result.truncated
            ? quesail::trText(QStringLiteral("%1 个键（已截断）")).arg(int(currentKeys_.size()))
            : quesail::trText(QStringLiteral("%1 个键")).arg(int(currentKeys_.size())));
    setStatus(quesail::trText(QStringLiteral("键扫描完成，方式：%1，共 %2 个"))
                  .arg(result.methodUsed)
                  .arg(int(currentKeys_.size())),
              false);
}

void MemcachedBrowserPane::applyValueItem(const quesail::MemcachedValueItem &item) {
    if (!item.error.isEmpty()) {
        setStatus(item.error, true);
        return;
    }
    if (!item.found) {
        currentRawValue_.clear();
        currentValueIsBinary_ = false;
        keyEdit_->setText(item.key);
        valueEdit_->clear();
        setStatus(quesail::trText(QStringLiteral("键不存在或已过期：%1")).arg(item.key), false);
        return;
    }
    keyEdit_->setText(item.key);
    flagsSpin_->setValue(qMax(0, item.flags));
    currentRawValue_ = item.value;
    currentValueIsBinary_ = bytesLookBinary(item.value);
    renderInspectorValue();
    if (item.truncated) {
        setStatus(quesail::trText(QStringLiteral("值已超过预览上限并被截断：%1")).arg(item.key), false);
    } else {
        setStatus(quesail::trText(QStringLiteral("已读取键：%1（CAS %2）"))
                      .arg(item.key)
                      .arg(item.casToken),
                  false);
    }
}

void MemcachedBrowserPane::filterMetricsTable() {
    const QString filter = metricFilterInput_->text().trimmed();
    metricsTable_->setRowCount(0);
    int row = 0;
    for (auto it = rawStats_.constBegin(); it != rawStats_.constEnd(); ++it) {
        if (!filter.isEmpty() && !it.key().contains(filter, Qt::CaseInsensitive))
            continue;
        metricsTable_->insertRow(row);
        metricsTable_->setItem(row, 0, makeCell(it.key()));
        metricsTable_->setItem(row, 1, makeCell(it.value()));
        ++row;
    }
}

void MemcachedBrowserPane::renderInspectorValue() {
    if (currentRawValue_.isEmpty()) {
        valueEdit_->clear();
        return;
    }
    if (currentValueIsBinary_) {
        valueEdit_->setPlainText(quesail::formatMemcachedValuePretty(currentRawValue_));
        return;
    }
    if (prettyFormat_) {
        bool isJson = false;
        const QString formatted = quesail::formatMemcachedValuePretty(currentRawValue_, &isJson);
        valueEdit_->setPlainText(formatted);
    } else {
        valueEdit_->setPlainText(QString::fromUtf8(currentRawValue_));
    }
}

void MemcachedBrowserPane::updateFormatButtons(bool prettyJson) {
    if (rawFormatBtn_)
        rawFormatBtn_->setChecked(!prettyJson);
    if (jsonFormatBtn_)
        jsonFormatBtn_->setChecked(prettyJson);
}

void MemcachedBrowserPane::setStatus(const QString &message, bool isError) {
    if (!statusLabel_)
        return;
    statusLabel_->setText(message);
    setStatusLabelTone(statusLabel_, isError ? QStringLiteral("error") : QStringLiteral("muted"));
}

void MemcachedBrowserPane::refreshTheme() {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;

    const QColor mutedFg = tokenColor(c.textMuted, c.textSecondary);
    const QColor primaryFg = tokenColor(c.textPrimary, c.textSecondary);

    for (int i = 0; i < int(summaryCards_.size()); ++i) {
        const SummaryCard &card = summaryCards_.at(i);
        if (card.titleLabel) {
            QPalette tPal = card.titleLabel->palette();
            tPal.setColor(QPalette::WindowText, mutedFg);
            card.titleLabel->setPalette(tPal);
        }
        if (card.valueLabel) {
            QPalette vPal = card.valueLabel->palette();
            vPal.setColor(QPalette::WindowText, primaryFg);
            card.valueLabel->setPalette(vPal);
        }
    }

    if (keyCountLabel_) {
        QPalette kPal = keyCountLabel_->palette();
        kPal.setColor(QPalette::WindowText, mutedFg);
        keyCountLabel_->setPalette(kPal);
    }

    applyTablePalette(keysTable_, c);
    applyTablePalette(slabsTable_, c);
    applyTablePalette(metricsTable_, c);

    if (valueEdit_) {
        QPalette vPal = valueEdit_->palette();
        vPal.setColor(QPalette::Base, tokenColor(ed.background, c.bgSurface));
        vPal.setColor(QPalette::Text, tokenColor(ed.foreground, c.textPrimary));
        vPal.setColor(QPalette::Highlight, tokenColor(ed.selectionBg, c.accent));
        vPal.setColor(QPalette::HighlightedText, tokenColor(ed.selectionFg, c.textSelected));
        valueEdit_->setPalette(vPal);
    }
}

} // namespace quesail::ui
