// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "vespa_workbench_pane.hpp"

#include "background_job.hpp"
#include "chrome_buttons.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QToolButton>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr int kRoleStateToken = Qt::UserRole + 1;
constexpr int kAutoFitSampleRows = 80;
constexpr int kMinColumnWidth = 72;
constexpr int kMaxColumnWidth = 320;

QFont makeMonospaceFont(const QFont &base) {
    QFont mono = adjustedFont(base, 0.0, 10.0);
    mono.setStyleHint(QFont::Monospace);
    mono.setFixedPitch(true);
    return mono;
}

QString colorHexForHealthState(const QString &state, const quesail::ThemeColorTokens &c) {
    const QString key = state.trimmed().toLower();
    if (key == QLatin1String("up") || key == QLatin1String("ok") ||
        key == QLatin1String("healthy")) {
        return c.success;
    }
    if (key == QLatin1String("initializing") || key == QLatin1String("warning")) {
        return c.warning;
    }
    if (key == QLatin1String("down") || key == QLatin1String("error") ||
        key == QLatin1String("failed")) {
        return c.danger;
    }
    return c.textSecondary;
}

void autoFitBoundedColumns(QTableWidget *table) {
    if (!table || table->columnCount() <= 0)
        return;
    const QFontMetrics fm(table->font());
    const QFontMetrics hfm(table->horizontalHeader()->font());
    const int sampleRows = qMin(table->rowCount(), kAutoFitSampleRows);
    const int cols = table->columnCount();
    for (int col = 0; col < cols; ++col) {
        int width = kMinColumnWidth;
        if (QTableWidgetItem *headerItem = table->horizontalHeaderItem(col)) {
            width = qMax(width, hfm.horizontalAdvance(headerItem->text()) + 28);
        }
        for (int r = 0; r < sampleRows; ++r) {
            if (QTableWidgetItem *item = table->item(r, col)) {
                width = qMax(width, fm.horizontalAdvance(item->text()) + 24);
            }
        }
        table->setColumnWidth(col, qBound(kMinColumnWidth, width, kMaxColumnWidth));
    }
}

void configureReadOnlyTable(QTableWidget *table,
                            const QString &objectName,
                            const QStringList &headers) {
    table->setObjectName(objectName);
    table->setProperty("i18nSkip", true);
    table->setColumnCount(int(headers.size()));
    table->setHorizontalHeaderLabels(headers);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setAlternatingRowColors(true);
    table->setSortingEnabled(false);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
}

QTableWidgetItem *makeTextItem(const QString &text, const QString &stateToken = {}) {
    auto *item = new QTableWidgetItem(text);
    if (!stateToken.isEmpty()) {
        item->setData(kRoleStateToken, stateToken);
    }
    return item;
}

} // namespace

VespaWorkbenchPane::VespaWorkbenchPane(const quesail::ConnectionProfile &profile,
                                       QWidget *parent)
    : QWidget(parent), profile_(profile) {
    setupUi();
    applyThemeStyles();
    bindThemeRefresh(this, [this]() {
        applyThemeStyles();
        recolorHealthTable();
    });
    updateActionStates();
}

VespaWorkbenchPane::~VespaWorkbenchPane() = default;

void VespaWorkbenchPane::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) {
        applyThemeStyles();
        recolorHealthTable();
    }
}

void VespaWorkbenchPane::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    // Top bar
    auto *topBar = new QHBoxLayout();
    topBar->setSpacing(8);

    engineBadge_ = new QLabel(QStringLiteral("Vespa"), this);
    engineBadge_->setProperty("i18nSkip", true);
    engineBadge_->setFont(adjustedFont(font(), -0.5, 9.5));
    engineBadge_->setContentsMargins(8, 3, 8, 3);
    engineBadge_->setAutoFillBackground(true);
    topBar->addWidget(engineBadge_);

    const QString serverUrl = quesail::buildVespaBaseUrl(profile_);
    serverLabel_ = new QLabel(serverUrl.isEmpty() ? QStringLiteral("-") : serverUrl, this);
    serverLabel_->setProperty("i18nSkip", true);
    serverLabel_->setFont(adjustedFont(font(), -0.5, 9.5));
    serverLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    serverLabel_->setMaximumWidth(320);
    topBar->addWidget(serverLabel_);

    statusLabel_ = new SingleLineStatusLabel(this);
    statusLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    topBar->addWidget(statusLabel_, 1);

    root->addLayout(topBar);

    // Query editor + parameter bar
    yqlEdit_ = new QPlainTextEdit(this);
    yqlEdit_->setObjectName(QStringLiteral("vespaYqlEdit"));
    yqlEdit_->setProperty("i18nSkip", true);
    yqlEdit_->setFont(makeMonospaceFont(font()));
    yqlEdit_->setFixedHeight(78);
    yqlEdit_->setPlaceholderText(
        quesail::trText(QStringLiteral("输入 YQL 查询语句，例如：select * from sources * where true")));
    yqlEdit_->setPlainText(QStringLiteral("select * from sources * where true"));
    root->addWidget(yqlEdit_);

    auto *queryControls = new QHBoxLayout();
    queryControls->setSpacing(8);

    auto *hitsLabel = new QLabel(quesail::trText(QStringLiteral("返回条数")), this);
    queryControls->addWidget(hitsLabel);

    hitsSpin_ = new NumberInput(this);
    hitsSpin_->setObjectName(QStringLiteral("vespaHitsSpin"));
    hitsSpin_->setRange(1, quesail::kVespaMaxHits);
    hitsSpin_->setValue(quesail::kVespaDefaultHits);
    hitsSpin_->setMinimumWidth(78);
    queryControls->addWidget(hitsSpin_);

    auto *rankingLabel = new QLabel(quesail::trText(QStringLiteral("排序 Profile")), this);
    queryControls->addWidget(rankingLabel);

    rankingInput_ = new TextInput(this);
    rankingInput_->setObjectName(QStringLiteral("vespaRankingInput"));
    rankingInput_->setProperty("i18nSkip", true);
    rankingInput_->setPlaceholderText(quesail::trText(QStringLiteral("留空使用默认 ranking")));
    rankingInput_->setClearButtonEnabled(true);
    queryControls->addWidget(rankingInput_, 1);

    executeBtn_ = new Button(quesail::trText(QStringLiteral("执行查询")),
                             QStringLiteral("vespaExecuteBtn"),
                             QuickActionIcon::Run,
                             this);
    queryControls->addWidget(executeBtn_);

    root->addLayout(queryControls);

    // Main tab area
    tabs_ = new QTabWidget(this);
    tabs_->setObjectName(QStringLiteral("vespaTabs"));

    // Tab 1: 命中结果
    auto *hitsPage = new QWidget(tabs_);
    auto *hitsLayout = new QVBoxLayout(hitsPage);
    hitsLayout->setContentsMargins(0, 6, 0, 0);
    hitsLayout->setSpacing(6);

    summaryLabel_ = new QLabel(quesail::trText(QStringLiteral("尚未执行查询")), hitsPage);
    summaryLabel_->setFont(adjustedFont(font(), -0.5, 9.5));
    hitsLayout->addWidget(summaryLabel_);

    hitsTable_ = new QTableWidget(hitsPage);
    configureReadOnlyTable(
        hitsTable_,
        QStringLiteral("vespaHitsTable"),
        QStringList{
            quesail::trText(QStringLiteral("ID")),
            quesail::trText(QStringLiteral("相关度")),
            quesail::trText(QStringLiteral("来源")),
            quesail::trText(QStringLiteral("字段摘要"))
        });
    hitsLayout->addWidget(hitsTable_, 1);
    tabs_->addTab(hitsPage, quesail::trText(QStringLiteral("命中结果")));

    // Tab 2: 原始 JSON
    jsonEdit_ = new QPlainTextEdit(tabs_);
    jsonEdit_->setObjectName(QStringLiteral("vespaJsonEdit"));
    jsonEdit_->setProperty("i18nSkip", true);
    jsonEdit_->setReadOnly(true);
    jsonEdit_->setFont(makeMonospaceFont(font()));
    jsonEdit_->setPlaceholderText(quesail::trText(QStringLiteral("执行查询后在此显示原始 JSON 响应")));
    tabs_->addTab(jsonEdit_, quesail::trText(QStringLiteral("原始 JSON")));

    // Tab 3: 文档查询
    auto *docPage = new QWidget(tabs_);
    auto *docLayout = new QVBoxLayout(docPage);
    docLayout->setContentsMargins(0, 6, 0, 0);
    docLayout->setSpacing(6);

    auto *docForm = new QHBoxLayout();
    docForm->setSpacing(8);

    auto *nsLabel = new QLabel(QStringLiteral("Namespace"), docPage);
    nsLabel->setProperty("i18nSkip", true);
    docForm->addWidget(nsLabel);

    namespaceInput_ = new TextInput(docPage);
    namespaceInput_->setObjectName(QStringLiteral("vespaNamespaceInput"));
    namespaceInput_->setProperty("i18nSkip", true);
    namespaceInput_->setPlaceholderText(QStringLiteral("namespace"));
    namespaceInput_->setMinimumWidth(110);
    docForm->addWidget(namespaceInput_);

    auto *typeLabel = new QLabel(QStringLiteral("DocType"), docPage);
    typeLabel->setProperty("i18nSkip", true);
    docForm->addWidget(typeLabel);

    docTypeInput_ = new TextInput(docPage);
    docTypeInput_->setObjectName(QStringLiteral("vespaDocTypeInput"));
    docTypeInput_->setProperty("i18nSkip", true);
    docTypeInput_->setPlaceholderText(QStringLiteral("docType"));
    docTypeInput_->setMinimumWidth(110);
    docForm->addWidget(docTypeInput_);

    auto *idLabel = new QLabel(QStringLiteral("DocId"), docPage);
    idLabel->setProperty("i18nSkip", true);
    docForm->addWidget(idLabel);

    docIdInput_ = new TextInput(docPage);
    docIdInput_->setObjectName(QStringLiteral("vespaDocIdInput"));
    docIdInput_->setProperty("i18nSkip", true);
    docIdInput_->setPlaceholderText(QStringLiteral("docId"));
    docIdInput_->setClearButtonEnabled(true);
    docForm->addWidget(docIdInput_, 1);

    docLookupBtn_ = new Button(quesail::trText(QStringLiteral("查询文档")),
                               QStringLiteral("vespaDocLookupBtn"),
                               QuickActionIcon::Search,
                               docPage);
    docForm->addWidget(docLookupBtn_);

    docLayout->addLayout(docForm);

    docJsonEdit_ = new QPlainTextEdit(docPage);
    docJsonEdit_->setObjectName(QStringLiteral("vespaDocJsonEdit"));
    docJsonEdit_->setProperty("i18nSkip", true);
    docJsonEdit_->setReadOnly(true);
    docJsonEdit_->setFont(makeMonospaceFont(font()));
    docJsonEdit_->setPlaceholderText(
        quesail::trText(QStringLiteral("输入 Namespace、DocType、DocId 后点击查询文档")));
    docLayout->addWidget(docJsonEdit_, 1);
    tabs_->addTab(docPage, quesail::trText(QStringLiteral("文档查询")));

    // Tab 4: 集群状态
    auto *healthPage = new QWidget(tabs_);
    auto *healthLayout = new QVBoxLayout(healthPage);
    healthLayout->setContentsMargins(0, 6, 0, 0);
    healthLayout->setSpacing(6);

    auto *healthTop = new QHBoxLayout();
    healthTop->setSpacing(8);

    healthRefreshBtn_ = new Button(quesail::trText(QStringLiteral("刷新状态")),
                                   QStringLiteral("vespaHealthRefreshBtn"),
                                   QuickActionIcon::Refresh,
                                   healthPage);
    healthTop->addWidget(healthRefreshBtn_);

    healthSummaryLabel_ = new QLabel(quesail::trText(QStringLiteral("尚未加载集群状态")), healthPage);
    healthSummaryLabel_->setFont(adjustedFont(font(), -0.5, 9.5));
    healthSummaryLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    healthTop->addWidget(healthSummaryLabel_, 1);

    healthLayout->addLayout(healthTop);

    healthTable_ = new QTableWidget(healthPage);
    configureReadOnlyTable(
        healthTable_,
        QStringLiteral("vespaHealthTable"),
        QStringList{
            quesail::trText(QStringLiteral("类别")),
            quesail::trText(QStringLiteral("ID")),
            quesail::trText(QStringLiteral("类名")),
            quesail::trText(QStringLiteral("Bundle")),
            quesail::trText(QStringLiteral("详情"))
        });
    healthLayout->addWidget(healthTable_, 1);
    tabs_->addTab(healthPage, quesail::trText(QStringLiteral("集群状态")));

    root->addWidget(tabs_, 1);

    // Signals
    connect(executeBtn_, &QToolButton::clicked, this, [this]() { executeSearch(); });
    connect(rankingInput_, &QLineEdit::returnPressed, this, [this]() { executeSearch(); });
    connect(docLookupBtn_, &QToolButton::clicked, this, [this]() { lookupDocument(); });
    connect(docIdInput_, &QLineEdit::returnPressed, this, [this]() { lookupDocument(); });
    connect(healthRefreshBtn_, &QToolButton::clicked, this, [this]() { refreshClusterStatus(); });
}

void VespaWorkbenchPane::applyThemeStyles() {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;

    if (engineBadge_) {
        QPalette pal = engineBadge_->palette();
        pal.setColor(QPalette::Window, QColor(c.accentSoft));
        pal.setColor(QPalette::WindowText, QColor(c.accent));
        engineBadge_->setPalette(pal);
    }
    if (serverLabel_) {
        QPalette pal = serverLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(c.textSecondary));
        serverLabel_->setPalette(pal);
    }
    if (summaryLabel_) {
        QPalette pal = summaryLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(c.textSecondary));
        summaryLabel_->setPalette(pal);
    }
    if (healthSummaryLabel_) {
        QPalette pal = healthSummaryLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(c.textSecondary));
        healthSummaryLabel_->setPalette(pal);
    }
    const QList<QPlainTextEdit *> editors = QList<QPlainTextEdit *>{yqlEdit_, jsonEdit_, docJsonEdit_};
    for (int i = 0; i < int(editors.size()); ++i) {
        QPlainTextEdit *editor = editors.at(i);
        if (!editor)
            continue;
        QPalette pal = editor->palette();
        pal.setColor(QPalette::Base, QColor(ed.background));
        pal.setColor(QPalette::Text, QColor(ed.foreground));
        editor->setPalette(pal);
    }
}

void VespaWorkbenchPane::recolorHealthTable() {
    if (!healthTable_)
        return;
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const int rows = healthTable_->rowCount();
    const int cols = healthTable_->columnCount();
    for (int r = 0; r < rows; ++r) {
        for (int col = 0; col < cols; ++col) {
            QTableWidgetItem *item = healthTable_->item(r, col);
            if (!item)
                continue;
            const QString token = item->data(kRoleStateToken).toString();
            if (!token.isEmpty()) {
                item->setForeground(QColor(colorHexForHealthState(token, c)));
            }
        }
    }
}

void VespaWorkbenchPane::setStatus(const QString &message, const QString &tone) {
    if (!statusLabel_)
        return;
    statusLabel_->setText(message);
    if (!tone.isEmpty()) {
        setStatusLabelTone(statusLabel_, tone);
    }
}

void VespaWorkbenchPane::updateActionStates() {
    if (executeBtn_)
        executeBtn_->setEnabled(!searchBusy_);
    if (docLookupBtn_)
        docLookupBtn_->setEnabled(!docBusy_);
    if (healthRefreshBtn_)
        healthRefreshBtn_->setEnabled(!healthBusy_);
}

void VespaWorkbenchPane::refreshAll() {
    refreshClusterStatus();
}

void VespaWorkbenchPane::executeSearch() {
    if (searchBusy_)
        return;
    const QString yql = yqlEdit_ ? yqlEdit_->toPlainText().trimmed() : QString();
    if (yql.isEmpty()) {
        setStatus(quesail::trText(QStringLiteral("请输入 YQL 查询语句")), QStringLiteral("warning"));
        return;
    }
    const int hits = hitsSpin_ ? hitsSpin_->value() : quesail::kVespaDefaultHits;
    const QString ranking = rankingInput_ ? rankingInput_->text().trimmed() : QString();

    searchBusy_ = true;
    const quint64 gen = ++searchGen_;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在执行 Vespa 查询")), QStringLiteral("muted"));

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<VespaWorkbenchPane> self(this);
    QThread *worker = createGuardedThread(
        "vespa-search",
        [self, profileCopy, yql, hits, ranking, gen]() {
            const quesail::VespaSearchResult result =
                quesail::executeVespaSearch(profileCopy, yql, hits, ranking);
            postToGui(self, [self, result, gen]() {
                if (!self || gen != self->searchGen_)
                    return;
                self->searchBusy_ = false;
                if (self->jsonEdit_) {
                    self->jsonEdit_->setPlainText(QString::fromUtf8(result.rawJson));
                }
                if (!result.error.isEmpty() && result.hits.isEmpty()) {
                    self->populateHitsTable(result);
                    self->setStatus(
                        quesail::trText(QStringLiteral("查询失败：%1")).arg(result.error),
                        QStringLiteral("error"));
                    self->updateActionStates();
                    return;
                }
                self->populateHitsTable(result);
                const QString msg = result.error.isEmpty()
                                        ? quesail::trText(QStringLiteral("查询完成：命中 %1 条（总数 %2）"))
                                              .arg(int(result.hits.size()))
                                              .arg(result.totalCount)
                                        : quesail::trText(QStringLiteral("查询部分完成（%1）：命中 %2 条"))
                                              .arg(result.error)
                                              .arg(int(result.hits.size()));
                self->setStatus(msg, result.error.isEmpty() ? QStringLiteral("success")
                                                            : QStringLiteral("warning"));
                self->updateActionStates();
            });
        },
        [self, gen](const QString &err) {
            postToGui(self, [self, err, gen]() {
                if (!self || gen != self->searchGen_)
                    return;
                self->searchBusy_ = false;
                self->setStatus(
                    quesail::trText(QStringLiteral("查询异常：%1")).arg(err),
                    QStringLiteral("error"));
                self->updateActionStates();
            });
        });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void VespaWorkbenchPane::populateHitsTable(const quesail::VespaSearchResult &result) {
    if (!hitsTable_)
        return;

    hitsTable_->setUpdatesEnabled(false);
    hitsTable_->setRowCount(int(result.hits.size()));
    for (int i = 0; i < int(result.hits.size()); ++i) {
        const auto &hit = result.hits.at(i);
        hitsTable_->setItem(i, 0, makeTextItem(hit.id));
        hitsTable_->setItem(i, 1, makeTextItem(QString::number(hit.relevance, 'f', 4)));
        hitsTable_->setItem(i, 2, makeTextItem(hit.source));
        hitsTable_->setItem(i, 3, makeTextItem(hit.fieldsSummary));
    }
    autoFitBoundedColumns(hitsTable_);
    hitsTable_->setUpdatesEnabled(true);

    if (summaryLabel_) {
        QStringList parts;
        parts.append(quesail::trText(QStringLiteral("命中 %1 / 总数 %2"))
                         .arg(int(result.hits.size()))
                         .arg(result.totalCount));
        if (result.coverageDocuments > 0 || result.coveragePercent > 0.0) {
            parts.append(quesail::trText(QStringLiteral("覆盖率 %1%"))
                             .arg(QString::number(result.coveragePercent, 'f', 1)));
        }
        if (!result.timingSummary.isEmpty()) {
            parts.append(result.timingSummary);
        }
        if (result.truncated) {
            parts.append(quesail::trText(QStringLiteral("已达显示上限")));
        }
        summaryLabel_->setText(parts.join(QStringLiteral(" · ")));
    }
}

void VespaWorkbenchPane::lookupDocument() {
    if (docBusy_)
        return;
    const QString ns = namespaceInput_ ? namespaceInput_->text().trimmed() : QString();
    const QString docType = docTypeInput_ ? docTypeInput_->text().trimmed() : QString();
    const QString docId = docIdInput_ ? docIdInput_->text().trimmed() : QString();
    if (ns.isEmpty() || docType.isEmpty() || docId.isEmpty()) {
        setStatus(quesail::trText(QStringLiteral("请填写 Namespace、DocType 和 DocId")),
                  QStringLiteral("warning"));
        return;
    }

    docBusy_ = true;
    const quint64 gen = ++docGen_;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在查询 Vespa 文档")), QStringLiteral("muted"));

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<VespaWorkbenchPane> self(this);
    QThread *worker = createGuardedThread(
        "vespa-doc",
        [self, profileCopy, ns, docType, docId, gen]() {
            const quesail::VespaDocumentResult result =
                quesail::fetchVespaDocument(profileCopy, ns, docType, docId);
            postToGui(self, [self, result, gen]() {
                if (!self || gen != self->docGen_)
                    return;
                self->docBusy_ = false;
                if (self->docJsonEdit_) {
                    self->docJsonEdit_->setPlainText(QString::fromUtf8(result.rawJson));
                }
                if (!result.ok) {
                    self->setStatus(
                        quesail::trText(QStringLiteral("文档查询失败：%1")).arg(result.error),
                        QStringLiteral("error"));
                } else if (!result.found) {
                    self->setStatus(result.error.isEmpty()
                                        ? quesail::trText(QStringLiteral("未找到文档"))
                                        : result.error,
                                    QStringLiteral("warning"));
                } else {
                    self->setStatus(
                        quesail::trText(QStringLiteral("已获取文档：%1"))
                            .arg(result.id.isEmpty() ? result.pathId : result.id),
                        QStringLiteral("success"));
                }
                self->updateActionStates();
            });
        },
        [self, gen](const QString &err) {
            postToGui(self, [self, err, gen]() {
                if (!self || gen != self->docGen_)
                    return;
                self->docBusy_ = false;
                self->setStatus(
                    quesail::trText(QStringLiteral("文档查询异常：%1")).arg(err),
                    QStringLiteral("error"));
                self->updateActionStates();
            });
        });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void VespaWorkbenchPane::refreshClusterStatus() {
    if (healthBusy_)
        return;
    healthBusy_ = true;
    const quint64 gen = ++healthGen_;
    updateActionStates();
    setStatus(quesail::trText(QStringLiteral("正在刷新 Vespa 集群状态")), QStringLiteral("muted"));

    const quesail::ConnectionProfile profileCopy = profile_;
    QPointer<VespaWorkbenchPane> self(this);
    QThread *worker = createGuardedThread(
        "vespa-health",
        [self, profileCopy, gen]() {
            const quesail::VespaHealthInfo health = quesail::fetchVespaHealth(profileCopy);
            const quesail::VespaApplicationStatus appStatus =
                quesail::fetchVespaApplicationStatus(profileCopy);
            postToGui(self, [self, health, appStatus, gen]() {
                if (!self || gen != self->healthGen_)
                    return;
                self->healthBusy_ = false;
                self->populateHealthTable(health, appStatus);
                if (!health.error.isEmpty()) {
                    self->setStatus(
                        quesail::trText(QStringLiteral("集群状态加载失败：%1")).arg(health.error),
                        QStringLiteral("error"));
                } else if (!appStatus.error.isEmpty()) {
                    self->setStatus(
                        quesail::trText(QStringLiteral("节点状态 %1（应用状态异常：%2）"))
                            .arg(health.status)
                            .arg(appStatus.error),
                        QStringLiteral("warning"));
                } else {
                    self->setStatus(
                        quesail::trText(QStringLiteral("集群状态：%1")).arg(health.status),
                        health.ok ? QStringLiteral("success") : QStringLiteral("warning"));
                }
                self->updateActionStates();
            });
        },
        [self, gen](const QString &err) {
            postToGui(self, [self, err, gen]() {
                if (!self || gen != self->healthGen_)
                    return;
                self->healthBusy_ = false;
                self->setStatus(
                    quesail::trText(QStringLiteral("集群状态异常：%1")).arg(err),
                    QStringLiteral("error"));
                self->updateActionStates();
            });
        });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void VespaWorkbenchPane::populateHealthTable(const quesail::VespaHealthInfo &health,
                                             const quesail::VespaApplicationStatus &appStatus) {
    if (healthSummaryLabel_) {
        QStringList parts;
        const QString hText = health.status.isEmpty() ? QStringLiteral("unknown") : health.status;
        parts.append(quesail::trText(QStringLiteral("健康：%1")).arg(hText));
        if (!health.message.isEmpty())
            parts.append(health.message);
        if (!appStatus.clusterSummary.isEmpty())
            parts.append(appStatus.clusterSummary);
        if (appStatus.truncated)
            parts.append(quesail::trText(QStringLiteral("已达显示上限")));
        healthSummaryLabel_->setText(parts.join(QStringLiteral(" · ")));
    }

    if (!healthTable_)
        return;

    const int totalRows = 1 + int(appStatus.entries.size());
    healthTable_->setUpdatesEnabled(false);
    healthTable_->setRowCount(totalRows);

    // Row 0: node health summary
    healthTable_->setItem(0, 0, makeTextItem(QStringLiteral("health")));
    healthTable_->setItem(0, 1, makeTextItem(QStringLiteral("/state/v1/health")));
    healthTable_->setItem(0, 2, makeTextItem(health.status.isEmpty() ? QStringLiteral("unknown") : health.status,
                                             health.status));
    healthTable_->setItem(0, 3, makeTextItem(health.statusCode > 0 ? QString::number(health.statusCode) : QString()));
    healthTable_->setItem(0, 4, makeTextItem(health.error.isEmpty() ? health.message : health.error));

    for (int i = 0; i < int(appStatus.entries.size()); ++i) {
        const auto &e = appStatus.entries.at(i);
        const int r = i + 1;
        healthTable_->setItem(r, 0, makeTextItem(e.category));
        healthTable_->setItem(r, 1, makeTextItem(e.id));
        healthTable_->setItem(r, 2, makeTextItem(e.className));
        healthTable_->setItem(r, 3, makeTextItem(e.bundle));
        healthTable_->setItem(r, 4, makeTextItem(e.details));
    }
    autoFitBoundedColumns(healthTable_);
    recolorHealthTable();
    healthTable_->setUpdatesEnabled(true);
}

} // namespace quesail::ui
