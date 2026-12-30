// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dgraph_workbench_pane.hpp"

#include "background_job.hpp"
#include "chrome_buttons.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QColor>
#include <QEvent>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>

#include <algorithm>

namespace quesail::ui {
namespace {

constexpr int kStateRole = Qt::UserRole + 1;

enum DgraphTabIndex {
    kTabResults = 0,
    kTabSchema = 1,
    kTabCluster = 2,
    kTabJson = 3
};

void autoFitBoundedColumns(QTableWidget *table) {
    if (!table || table->columnCount() <= 0) {
        return;
    }
    const QFontMetrics fm(table->font());
    const int sampleRows = std::min(table->rowCount(), 80);
    for (int col = 0; col < table->columnCount(); ++col) {
        int width = 80;
        if (const QTableWidgetItem *hdr = table->horizontalHeaderItem(col)) {
            width = std::max(width, fm.horizontalAdvance(hdr->text()) + 28);
        }
        for (int row = 0; row < sampleRows; ++row) {
            if (const QTableWidgetItem *item = table->item(row, col)) {
                width = std::max(width, fm.horizontalAdvance(item->text()) + 24);
            }
        }
        table->setColumnWidth(col, std::clamp(width, 72, 320));
    }
}

QFont monospaceEditorFont(QWidget *widget) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
#else
    QFontDatabase fdb;
    QFont mono = fdb.systemFont(QFontDatabase::FixedFont);
#endif
    mono.setStyleHint(QFont::Monospace);
    const qreal baseSize = widget ? qreal(widget->font().pointSizeF()) : qreal(mono.pointSizeF());
    if (baseSize > 0.0) {
        mono.setPointSizeF(baseSize);
    }
    return adjustedFont(mono, 0.0);
}

void applyEditorPalette(QPlainTextEdit *edit, const quesail::ThemeSpec &spec) {
    if (!edit) {
        return;
    }
    QPalette pal = edit->palette();
    const QColor bg(spec.editor.background);
    const QColor fg(spec.editor.foreground);
    const QColor selBg(spec.editor.selectionBg);
    const QColor selFg(spec.editor.selectionFg);
    if (bg.isValid()) pal.setColor(QPalette::Base, bg);
    if (fg.isValid()) pal.setColor(QPalette::Text, fg);
    if (selBg.isValid()) pal.setColor(QPalette::Highlight, selBg);
    if (selFg.isValid()) pal.setColor(QPalette::HighlightedText, selFg);
    edit->setPalette(pal);
    edit->setFont(monospaceEditorFont(edit));
}

void configureReadOnlyTable(QTableWidget *table) {
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
    table->setWordWrap(false);
    table->setProperty("i18nSkip", true);
}

QTableWidgetItem *makeTextItem(const QString &text) {
    auto *item = new QTableWidgetItem(text);
    item->setToolTip(text);
    return item;
}

QColor clusterRoleColor(const QString &role, const quesail::ThemeColorTokens &c) {
    const QString lower = role.trimmed().toLower();
    if (lower == QLatin1String("zero")) {
        const QColor accent(c.accent);
        return accent.isValid() ? accent : QColor(c.textPrimary);
    }
    if (lower == QLatin1String("alpha")) {
        const QColor ok(c.success);
        return ok.isValid() ? ok : QColor(c.textPrimary);
    }
    const QColor sec(c.textSecondary);
    return sec.isValid() ? sec : QColor(c.textPrimary);
}

QColor boolFlagColor(bool enabled, const quesail::ThemeColorTokens &c) {
    if (enabled) {
        const QColor ok(c.success);
        return ok.isValid() ? ok : QColor(c.textPrimary);
    }
    const QColor muted(c.textMuted);
    return muted.isValid() ? muted : QColor(c.textSecondary);
}

QString formatTabLabel(const QString &base, int count, int total = -1) {
    if (total >= 0 && count != total) {
        return QStringLiteral("%1 (%2/%3)")
            .arg(base, QString::number(count), QString::number(total));
    }
    if (count > 0) {
        return QStringLiteral("%1 (%2)").arg(base, QString::number(count));
    }
    return base;
}

QString defaultDqlQuery() {
    return QStringLiteral(
        "{\n"
        "  q(func: has(dgraph.type), first: 50) {\n"
        "    uid\n"
        "    dgraph.type\n"
        "    expand(_all_)\n"
        "  }\n"
        "}");
}

} // namespace

DgraphWorkbenchPane::DgraphWorkbenchPane(const quesail::ConnectionProfile &profile,
                                         QWidget *parent)
    : QWidget(parent), profile_(profile) {
    setupUi();
    bindThemeRefresh(this, [this]() { applyThemeVisuals(); });
    applyThemeVisuals();
}

DgraphWorkbenchPane::~DgraphWorkbenchPane() = default;

void DgraphWorkbenchPane::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    auto *topBar = new QHBoxLayout;
    topBar->setSpacing(6);

    engineBadge_ = makeBadgeLabel(QStringLiteral("Dgraph"), QStringLiteral("default"), this);
    engineBadge_->setObjectName(QStringLiteral("dgraphEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    engineBadge_->setFont(adjustedFont(engineBadge_->font(), -1.0));
    topBar->addWidget(engineBadge_);

    executeBtn_ = new PushButton(quesail::trText(QStringLiteral("执行")), this);
    executeBtn_->setObjectName(QStringLiteral("dgraphExecuteBtn"));
    executeBtn_->setToolTip(quesail::trText(QStringLiteral("执行 DQL 查询 (Ctrl/Cmd+Enter)")));
    executeBtn_->setProperty("primary", true);
    topBar->addWidget(executeBtn_);

    refreshSchemaBtn_ = new PushButton(quesail::trText(QStringLiteral("刷新 Schema")), this);
    refreshSchemaBtn_->setObjectName(QStringLiteral("dgraphRefreshSchemaBtn"));
    topBar->addWidget(refreshSchemaBtn_);

    refreshClusterBtn_ = new PushButton(quesail::trText(QStringLiteral("刷新状态")), this);
    refreshClusterBtn_->setObjectName(QStringLiteral("dgraphRefreshClusterBtn"));
    topBar->addWidget(refreshClusterBtn_);

    statusLabel_ = new SingleLineStatusLabel(quesail::trText(QStringLiteral("就绪")), this);
    statusLabel_->setObjectName(QStringLiteral("dgraphStatusLabel"));
    statusLabel_->setProperty("i18nSkip", true);
    topBar->addWidget(statusLabel_, 1);

    root->addLayout(topBar);

    auto *mainSplit = new QSplitter(Qt::Vertical, this);
    mainSplit->setChildrenCollapsible(false);

    dqlEdit_ = new QPlainTextEdit(mainSplit);
    dqlEdit_->setObjectName(QStringLiteral("dgraphDqlEdit"));
    dqlEdit_->setProperty("i18nSkip", true);
    dqlEdit_->setTabChangesFocus(false);
    dqlEdit_->setPlaceholderText(quesail::trText(QStringLiteral("输入 DQL 查询语句，按 Ctrl/Cmd+Enter 执行")));
    dqlEdit_->setPlainText(defaultDqlQuery());
    dqlEdit_->installEventFilter(this);
    dqlEdit_->setMinimumHeight(110);
    mainSplit->addWidget(dqlEdit_);

    tabs_ = new QTabWidget(mainSplit);
    tabs_->setObjectName(QStringLiteral("dgraphTabs"));

    // Tab 0: 查询结果
    resultTable_ = new QTableWidget(0, 0, tabs_);
    resultTable_->setObjectName(QStringLiteral("dgraphResultTable"));
    configureReadOnlyTable(resultTable_);
    tabs_->addTab(resultTable_, quesail::trText(QStringLiteral("查询结果")));

    // Tab 1: Schema 谓词
    auto *schemaPage = new QWidget(tabs_);
    auto *schemaLayout = new QVBoxLayout(schemaPage);
    schemaLayout->setContentsMargins(0, 6, 0, 0);
    schemaLayout->setSpacing(6);

    auto *schemaFilterBar = new QHBoxLayout;
    schemaFilterBar->setSpacing(6);
    schemaFilterInput_ = new TextInput(schemaPage);
    schemaFilterInput_->setObjectName(QStringLiteral("dgraphSchemaFilterInput"));
    schemaFilterInput_->setClearButtonEnabled(true);
    schemaFilterInput_->setPlaceholderText(quesail::trText(QStringLiteral("筛选谓词、类型或分词器")));
    schemaFilterBar->addWidget(schemaFilterInput_, 1);
    schemaLayout->addLayout(schemaFilterBar);

    schemaTable_ = new QTableWidget(0, 7, schemaPage);
    schemaTable_->setObjectName(QStringLiteral("dgraphSchemaTable"));
    schemaTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("谓词")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("索引")),
        quesail::trText(QStringLiteral("分词器")),
        quesail::trText(QStringLiteral("列表")),
        quesail::trText(QStringLiteral("计数")),
        quesail::trText(QStringLiteral("Upsert"))
    });
    configureReadOnlyTable(schemaTable_);
    schemaLayout->addWidget(schemaTable_, 1);
    tabs_->addTab(schemaPage, quesail::trText(QStringLiteral("Schema 谓词")));

    // Tab 2: 集群状态
    clusterTable_ = new QTableWidget(0, 5, tabs_);
    clusterTable_->setObjectName(QStringLiteral("dgraphClusterTable"));
    clusterTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("角色")),
        quesail::trText(QStringLiteral("分片组")),
        quesail::trText(QStringLiteral("节点/谓词")),
        quesail::trText(QStringLiteral("地址")),
        quesail::trText(QStringLiteral("详情"))
    });
    configureReadOnlyTable(clusterTable_);
    tabs_->addTab(clusterTable_, quesail::trText(QStringLiteral("集群状态")));

    // Tab 3: 原始 JSON
    jsonEdit_ = new QPlainTextEdit(tabs_);
    jsonEdit_->setObjectName(QStringLiteral("dgraphJsonEdit"));
    jsonEdit_->setReadOnly(true);
    jsonEdit_->setProperty("i18nSkip", true);
    jsonEdit_->setPlaceholderText(quesail::trText(QStringLiteral("执行查询或刷新状态后显示原始 JSON 响应")));
    tabs_->addTab(jsonEdit_, quesail::trText(QStringLiteral("原始 JSON")));

    mainSplit->addWidget(tabs_);
    mainSplit->setStretchFactor(0, 2);
    mainSplit->setStretchFactor(1, 5);
    root->addWidget(mainSplit, 1);

    connect(executeBtn_, &QPushButton::clicked, this, &DgraphWorkbenchPane::executeCurrentQuery);
    connect(refreshSchemaBtn_, &QPushButton::clicked, this, &DgraphWorkbenchPane::refreshSchema);
    connect(refreshClusterBtn_, &QPushButton::clicked, this, &DgraphWorkbenchPane::refreshClusterState);
    connect(schemaFilterInput_, &QLineEdit::textChanged, this, [this](const QString &) {
        populateSchemaTable();
        updateTabLabels();
    });
}

void DgraphWorkbenchPane::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)) {
        applyThemeVisuals();
    }
}

bool DgraphWorkbenchPane::eventFilter(QObject *watched, QEvent *event) {
    if (watched == dqlEdit_ && event && event->type() == QEvent::KeyPress) {
        auto *ke = static_cast<QKeyEvent *>(event);
        if ((ke->modifiers() & Qt::ControlModifier) &&
            (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter)) {
            executeCurrentQuery();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void DgraphWorkbenchPane::applyThemeVisuals() {
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    applyEditorPalette(dqlEdit_, spec);
    applyEditorPalette(jsonEdit_, spec);
    if (engineBadge_) {
        engineBadge_->setFont(adjustedFont(font(), -1.0));
    }
    recolorStatusItems();
}

void DgraphWorkbenchPane::recolorStatusItems() {
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;
    if (schemaTable_) {
        const int rows = schemaTable_->rowCount();
        for (int r = 0; r < rows; ++r) {
            for (const int col : {2, 4, 5, 6}) {
                QTableWidgetItem *item = schemaTable_->item(r, col);
                if (!item) continue;
                const bool on = item->data(kStateRole).toBool();
                const QColor fg = boolFlagColor(on, c);
                if (fg.isValid()) item->setForeground(fg);
            }
        }
    }
    if (clusterTable_) {
        const int rows = clusterTable_->rowCount();
        for (int r = 0; r < rows; ++r) {
            QTableWidgetItem *item = clusterTable_->item(r, 0);
            if (!item) continue;
            const QString role = item->data(kStateRole).toString();
            const QColor fg = clusterRoleColor(role.isEmpty() ? item->text() : role, c);
            if (fg.isValid()) item->setForeground(fg);
        }
    }
}

void DgraphWorkbenchPane::setStatus(const QString &message, const QString &tone) {
    if (!statusLabel_) {
        return;
    }
    statusLabel_->setText(message);
    setStatusLabelTone(statusLabel_, tone.isEmpty() ? QStringLiteral("normal") : tone);
}

void DgraphWorkbenchPane::updateTabLabels() {
    if (!tabs_) {
        return;
    }
    tabs_->setTabText(kTabResults,
                      formatTabLabel(quesail::trText(QStringLiteral("查询结果")), lastResultRowCount_));
    tabs_->setTabText(kTabSchema,
                      formatTabLabel(quesail::trText(QStringLiteral("Schema 谓词")),
                                     int(visiblePredicates_.size()), int(allPredicates_.size())));
    tabs_->setTabText(kTabCluster,
                      formatTabLabel(quesail::trText(QStringLiteral("集群状态")), lastClusterRowCount_));
    tabs_->setTabText(kTabJson, quesail::trText(QStringLiteral("原始 JSON")));
}

void DgraphWorkbenchPane::populateResultTable(const quesail::DgraphQueryResult &res) {
    if (!resultTable_) {
        return;
    }
    resultTable_->clear();
    resultTable_->setColumnCount(int(res.columns.size()));
    if (!res.columns.isEmpty()) {
        resultTable_->setHorizontalHeaderLabels(res.columns);
    }
    resultTable_->setRowCount(int(res.rows.size()));
    for (int r = 0; r < int(res.rows.size()); ++r) {
        const QStringList &row = res.rows.at(r);
        for (int c = 0; c < int(row.size()) && c < int(res.columns.size()); ++c) {
            resultTable_->setItem(r, c, makeTextItem(row.at(c)));
        }
    }
    lastResultRowCount_ = int(res.rows.size());
    autoFitBoundedColumns(resultTable_);
    updateTabLabels();
}

void DgraphWorkbenchPane::populateSchemaTable() {
    visiblePredicates_.clear();
    if (!schemaTable_) {
        return;
    }
    const QString needle = schemaFilterInput_ ? schemaFilterInput_->text().trimmed() : QString{};
    for (int i = 0; i < int(allPredicates_.size()); ++i) {
        const auto &p = allPredicates_.at(i);
        const QString tokenizers = p.tokenizer.join(QStringLiteral(", "));
        if (needle.isEmpty() ||
            p.predicate.contains(needle, Qt::CaseInsensitive) ||
            p.type.contains(needle, Qt::CaseInsensitive) ||
            tokenizers.contains(needle, Qt::CaseInsensitive)) {
            visiblePredicates_.append(p);
        }
    }

    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;
    const QString yesText = quesail::trText(QStringLiteral("是"));
    const QString noText = quesail::trText(QStringLiteral("否"));

    schemaTable_->setRowCount(int(visiblePredicates_.size()));
    for (int r = 0; r < int(visiblePredicates_.size()); ++r) {
        const auto &p = visiblePredicates_.at(r);
        schemaTable_->setItem(r, 0, makeTextItem(p.predicate));
        schemaTable_->setItem(r, 1, makeTextItem(p.type));

        auto makeFlagItem = [&](bool enabled) {
            auto *item = makeTextItem(enabled ? yesText : noText);
            item->setData(kStateRole, enabled);
            const QColor fg = boolFlagColor(enabled, c);
            if (fg.isValid()) item->setForeground(fg);
            return item;
        };

        schemaTable_->setItem(r, 2, makeFlagItem(p.index));
        schemaTable_->setItem(r, 3, makeTextItem(p.tokenizer.join(QStringLiteral(", "))));
        schemaTable_->setItem(r, 4, makeFlagItem(p.list));
        schemaTable_->setItem(r, 5, makeFlagItem(p.count));
        schemaTable_->setItem(r, 6, makeFlagItem(p.upsert));
    }
    autoFitBoundedColumns(schemaTable_);
}

void DgraphWorkbenchPane::populateClusterTable(const quesail::DgraphStateResult &state) {
    if (!clusterTable_) {
        return;
    }
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;
    clusterTable_->setRowCount(int(state.entries.size()));
    for (int r = 0; r < int(state.entries.size()); ++r) {
        const auto &entry = state.entries.at(r);
        auto *roleItem = makeTextItem(entry.role);
        roleItem->setData(kStateRole, entry.role);
        const QColor fg = clusterRoleColor(entry.role, c);
        if (fg.isValid()) roleItem->setForeground(fg);
        clusterTable_->setItem(r, 0, roleItem);
        clusterTable_->setItem(r, 1, makeTextItem(entry.groupId));
        clusterTable_->setItem(r, 2, makeTextItem(entry.id));
        clusterTable_->setItem(r, 3, makeTextItem(entry.address));
        clusterTable_->setItem(r, 4, makeTextItem(entry.detail));
    }
    lastClusterRowCount_ = int(state.entries.size());
    autoFitBoundedColumns(clusterTable_);
    updateTabLabels();
}

void DgraphWorkbenchPane::executeCurrentQuery() {
    if (!dqlEdit_) {
        return;
    }
    const QString dql = dqlEdit_->toPlainText().trimmed();
    if (dql.isEmpty()) {
        setStatus(quesail::trText(QStringLiteral("DQL 查询不能为空")), QStringLiteral("warning"));
        return;
    }
    const quint64 gen = ++queryGen_;
    const quesail::ConnectionProfile profile = profile_;
    setStatus(quesail::trText(QStringLiteral("正在执行 DQL 查询")), QStringLiteral("muted"));

    QPointer<DgraphWorkbenchPane> self(this);
    QThread *thread = createGuardedThread(
        "dgraph",
        [self, profile, dql, gen]() {
            const quesail::DgraphQueryResult res = quesail::executeDgraphQuery(profile, dql);
            postToGui(self, [self, gen, res]() {
                if (!self || gen != self->queryGen_) {
                    return;
                }
                if (self->jsonEdit_ && !res.rawJson.isEmpty()) {
                    self->jsonEdit_->setPlainText(res.rawJson);
                }
                if (!res.ok) {
                    self->populateResultTable(quesail::DgraphQueryResult{});
                    self->setStatus(res.error, QStringLiteral("error"));
                    return;
                }
                self->populateResultTable(res);
                if (self->tabs_) {
                    self->tabs_->setCurrentIndex(kTabResults);
                }
                if (res.truncated) {
                    self->setStatus(
                        quesail::trText(QStringLiteral("返回 %1 行（已截断）· %2 ms"))
                            .arg(int(res.rows.size()))
                            .arg(res.elapsedMs),
                        QStringLiteral("warning"));
                } else {
                    self->setStatus(
                        quesail::trText(QStringLiteral("返回 %1 行 · %2 列 · %3 ms"))
                            .arg(int(res.rows.size()))
                            .arg(int(res.columns.size()))
                            .arg(res.elapsedMs),
                        QStringLiteral("success"));
                }
            });
        },
        [self, gen](const QString &errMsg) {
            postToGui(self, [self, gen, errMsg]() {
                if (!self || gen != self->queryGen_) {
                    return;
                }
                self->setStatus(errMsg, QStringLiteral("error"));
            });
        });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DgraphWorkbenchPane::refreshSchema() {
    const quint64 gen = ++schemaGen_;
    const quesail::ConnectionProfile profile = profile_;
    setStatus(quesail::trText(QStringLiteral("正在加载 Dgraph Schema")), QStringLiteral("muted"));

    QPointer<DgraphWorkbenchPane> self(this);
    QThread *thread = createGuardedThread(
        "dgraph",
        [self, profile, gen]() {
            QString err;
            bool truncated = false;
            const QVector<quesail::DgraphSchemaPredicate> preds =
                quesail::fetchDgraphSchema(profile, &err, &truncated);
            postToGui(self, [self, gen, preds, err, truncated]() {
                if (!self || gen != self->schemaGen_) {
                    return;
                }
                if (!err.isEmpty()) {
                    self->setStatus(err, QStringLiteral("error"));
                    return;
                }
                self->allPredicates_ = preds;
                self->populateSchemaTable();
                self->updateTabLabels();
                if (truncated) {
                    self->setStatus(
                        quesail::trText(QStringLiteral("已加载 %1 个谓词（已截断）")).arg(int(preds.size())),
                        QStringLiteral("warning"));
                } else {
                    self->setStatus(
                        quesail::trText(QStringLiteral("已加载 %1 个谓词")).arg(int(preds.size())),
                        QStringLiteral("success"));
                }
            });
        },
        [self, gen](const QString &errMsg) {
            postToGui(self, [self, gen, errMsg]() {
                if (!self || gen != self->schemaGen_) {
                    return;
                }
                self->setStatus(errMsg, QStringLiteral("error"));
            });
        });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DgraphWorkbenchPane::refreshClusterState() {
    const quint64 gen = ++stateGen_;
    const quesail::ConnectionProfile profile = profile_;
    setStatus(quesail::trText(QStringLiteral("正在加载 Dgraph 集群状态")), QStringLiteral("muted"));

    QPointer<DgraphWorkbenchPane> self(this);
    QThread *thread = createGuardedThread(
        "dgraph",
        [self, profile, gen]() {
            const quesail::DgraphStateResult state = quesail::fetchDgraphState(profile);
            postToGui(self, [self, gen, state]() {
                if (!self || gen != self->stateGen_) {
                    return;
                }
                if (self->jsonEdit_ && !state.rawJson.isEmpty()) {
                    self->jsonEdit_->setPlainText(state.rawJson);
                }
                if (!state.ok) {
                    self->populateClusterTable(quesail::DgraphStateResult{});
                    self->setStatus(state.error, QStringLiteral("error"));
                    return;
                }
                self->populateClusterTable(state);
                if (state.truncated) {
                    self->setStatus(
                        quesail::trText(QStringLiteral("Zero %1 · Alpha %2 · 分片组 %3 · Tablet %4（已截断）"))
                            .arg(state.zeroCount)
                            .arg(state.alphaCount)
                            .arg(state.groupCount)
                            .arg(state.tabletCount),
                        QStringLiteral("warning"));
                } else {
                    self->setStatus(
                        quesail::trText(QStringLiteral("Zero %1 · Alpha %2 · 分片组 %3 · Tablet %4"))
                            .arg(state.zeroCount)
                            .arg(state.alphaCount)
                            .arg(state.groupCount)
                            .arg(state.tabletCount),
                        QStringLiteral("success"));
                }
            });
        },
        [self, gen](const QString &errMsg) {
            postToGui(self, [self, gen, errMsg]() {
                if (!self || gen != self->stateGen_) {
                    return;
                }
                self->setStatus(errMsg, QStringLiteral("error"));
            });
        });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void DgraphWorkbenchPane::refreshAll() {
    refreshSchema();
    refreshClusterState();
}

} // namespace quesail::ui
