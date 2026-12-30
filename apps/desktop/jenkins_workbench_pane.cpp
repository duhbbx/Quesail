// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "jenkins_workbench_pane.hpp"

#include "background_job.hpp"
#include "chrome_buttons.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QDateTime>
#include <QEvent>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSplitter>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QThread>
#include <QVBoxLayout>

#include <algorithm>

namespace quesail::ui {
namespace {

constexpr int kStateRole = Qt::UserRole;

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

void configureTable(QTableWidget *table) {
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(true);
    table->setWordWrap(false);
}

QFont monospaceConsoleFont(QWidget *widget) {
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

QColor stateForegroundColor(const QString &stateKey, const quesail::ThemeColorTokens &c) {
    const QString lower = stateKey.trimmed().toLower();
    if (lower == QLatin1String("success")) {
        const QColor ok(c.success);
        return ok.isValid() ? ok : QColor(c.textPrimary);
    }
    if (lower == QLatin1String("failure")) {
        const QColor err(c.danger);
        return err.isValid() ? err : QColor(c.textPrimary);
    }
    if (lower == QLatin1String("unstable") || lower == QLatin1String("aborted")) {
        const QColor warn(c.warning);
        return warn.isValid() ? warn : QColor(c.textPrimary);
    }
    if (lower == QLatin1String("running") || lower == QLatin1String("building")) {
        const QColor accent(c.accent);
        return accent.isValid() ? accent : QColor(c.textPrimary);
    }
    const QColor muted(c.textSecondary);
    return muted.isValid() ? muted : QColor(c.textPrimary);
}

void applyStateTint(QTableWidget *table, int stateCol, const quesail::ThemeColorTokens &c) {
    if (!table) {
        return;
    }
    const int rows = table->rowCount();
    for (int r = 0; r < rows; ++r) {
        QTableWidgetItem *item = table->item(r, stateCol);
        if (!item) {
            continue;
        }
        const QColor fg = stateForegroundColor(item->data(kStateRole).toString(), c);
        if (fg.isValid()) {
            item->setForeground(fg);
        }
    }
}

QString formatDurationMs(qint64 durationMs) {
    if (durationMs <= 0) {
        return QStringLiteral("-");
    }
    if (durationMs < 1000) {
        return QStringLiteral("%1 ms").arg(durationMs);
    }
    const qint64 totalSec = durationMs / 1000;
    const qint64 mins = totalSec / 60;
    const qint64 secs = totalSec % 60;
    if (mins <= 0) {
        return QStringLiteral("%1 s").arg(totalSec);
    }
    const qint64 hours = mins / 60;
    if (hours <= 0) {
        return QStringLiteral("%1m %2s").arg(mins).arg(secs);
    }
    return QStringLiteral("%1h %2m").arg(hours).arg(mins % 60);
}

QString formatTimestampMs(qint64 timestampMs) {
    if (timestampMs <= 0) {
        return QStringLiteral("-");
    }
    return QDateTime::fromMSecsSinceEpoch(timestampMs).toLocalTime()
        .toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
}

QString buildResultStateKey(const quesail::JenkinsBuild &b) {
    if (b.building) {
        return QStringLiteral("running");
    }
    const QString upper = b.result.trimmed().toUpper();
    if (upper == QLatin1String("SUCCESS")) return QStringLiteral("success");
    if (upper == QLatin1String("FAILURE")) return QStringLiteral("failure");
    if (upper == QLatin1String("UNSTABLE")) return QStringLiteral("unstable");
    if (upper == QLatin1String("ABORTED")) return QStringLiteral("aborted");
    return QStringLiteral("unknown");
}

QString buildResultLabel(const quesail::JenkinsBuild &b) {
    if (b.building) {
        return quesail::trText(QStringLiteral("构建中"));
    }
    const QString upper = b.result.trimmed().toUpper();
    if (upper.isEmpty()) return quesail::trText(QStringLiteral("未知"));
    return upper;
}

QString shortClassLabel(const quesail::JenkinsJob &job) {
    if (job.isFolder) {
        return quesail::trText(QStringLiteral("文件夹"));
    }
    const int dot = job.className.lastIndexOf(QLatin1Char('.'));
    if (dot >= 0 && dot + 1 < int(job.className.size())) {
        return job.className.mid(dot + 1);
    }
    return job.className.isEmpty() ? QStringLiteral("Job") : job.className;
}

bool containsNeedle(const QString &needle, const QStringList &fields) {
    if (needle.isEmpty()) {
        return true;
    }
    for (int i = 0; i < int(fields.size()); ++i) {
        if (fields.at(i).contains(needle, Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

QTableWidgetItem *makeTextItem(const QString &text) {
    auto *item = new QTableWidgetItem(text);
    item->setToolTip(text);
    return item;
}

QTableWidgetItem *makeStateItem(const QString &label,
                                const QString &stateKey,
                                const quesail::ThemeColorTokens &c) {
    auto *item = makeTextItem(label);
    item->setData(kStateRole, stateKey);
    const QColor fg = stateForegroundColor(stateKey, c);
    if (fg.isValid()) {
        item->setForeground(fg);
    }
    return item;
}

} // namespace

JenkinsWorkbenchPane::JenkinsWorkbenchPane(const quesail::ConnectionProfile &profile,
                                           QWidget *parent)
    : QWidget(parent), profile_(profile) {
    setupUi();
    bindThemeRefresh(this, [this]() { applyThemeVisuals(); });
    applyThemeVisuals();
    updateConsoleHeader();
    updateActionButtons();
}

JenkinsWorkbenchPane::~JenkinsWorkbenchPane() = default;

void JenkinsWorkbenchPane::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    auto *topBar = new QHBoxLayout;
    topBar->setSpacing(6);

    engineBadge_ = makeBadgeLabel(QStringLiteral("Jenkins"), QStringLiteral("default"), this);
    engineBadge_->setObjectName(QStringLiteral("jenkinsEngineBadge"));
    engineBadge_->setProperty("i18nSkip", true);
    topBar->addWidget(engineBadge_);

    filterInput_ = new TextInput(this);
    filterInput_->setObjectName(QStringLiteral("jenkinsFilterInput"));
    filterInput_->setClearButtonEnabled(true);
    filterInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索任务名称、路径或状态")));
    topBar->addWidget(filterInput_, 1);

    refreshBtn_ = new PushButton(quesail::trText(QStringLiteral("刷新")), this);
    refreshBtn_->setObjectName(QStringLiteral("jenkinsRefreshBtn"));
    topBar->addWidget(refreshBtn_);

    triggerBtn_ = new PushButton(quesail::trText(QStringLiteral("触发构建")), this);
    triggerBtn_->setObjectName(QStringLiteral("jenkinsTriggerBtn"));
    topBar->addWidget(triggerBtn_);

    statusLabel_ = new SingleLineStatusLabel(quesail::trText(QStringLiteral("就绪")), this);
    statusLabel_->setObjectName(QStringLiteral("jenkinsStatusLabel"));
    statusLabel_->setProperty("i18nSkip", true);
    topBar->addWidget(statusLabel_, 1);

    root->addLayout(topBar);

    auto *verticalSplit = new QSplitter(Qt::Vertical, this);
    verticalSplit->setChildrenCollapsible(false);

    auto *tablesSplit = new QSplitter(Qt::Horizontal, verticalSplit);
    tablesSplit->setChildrenCollapsible(false);

    jobsTable_ = new QTableWidget(0, 4, tablesSplit);
    jobsTable_->setObjectName(QStringLiteral("jenkinsJobsTable"));
    jobsTable_->setProperty("i18nSkip", true);
    jobsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("任务")),
        quesail::trText(QStringLiteral("完整路径")),
        quesail::trText(QStringLiteral("状态")),
        quesail::trText(QStringLiteral("类型"))
    });
    configureTable(jobsTable_);
    tablesSplit->addWidget(jobsTable_);

    buildsTable_ = new QTableWidget(0, 4, tablesSplit);
    buildsTable_->setObjectName(QStringLiteral("jenkinsBuildsTable"));
    buildsTable_->setProperty("i18nSkip", true);
    buildsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("编号")),
        quesail::trText(QStringLiteral("结果")),
        quesail::trText(QStringLiteral("耗时")),
        quesail::trText(QStringLiteral("开始时间"))
    });
    configureTable(buildsTable_);
    tablesSplit->addWidget(buildsTable_);

    tablesSplit->setStretchFactor(0, 3);
    tablesSplit->setStretchFactor(1, 2);

    verticalSplit->addWidget(tablesSplit);

    auto *consoleContainer = new QWidget(verticalSplit);
    auto *consoleLayout = new QVBoxLayout(consoleContainer);
    consoleLayout->setContentsMargins(0, 4, 0, 0);
    consoleLayout->setSpacing(4);

    auto *consoleBar = new QHBoxLayout;
    consoleBar->setContentsMargins(0, 0, 0, 0);
    consoleBar->setSpacing(6);

    consoleHeader_ = new QLabel(quesail::trText(QStringLiteral("控制台日志")), consoleContainer);
    consoleHeader_->setObjectName(QStringLiteral("jenkinsConsoleHeader"));
    consoleBar->addWidget(consoleHeader_, 1);

    copyLogBtn_ = new PushButton(quesail::trText(QStringLiteral("复制日志")), consoleContainer);
    copyLogBtn_->setObjectName(QStringLiteral("jenkinsCopyLogBtn"));
    consoleBar->addWidget(copyLogBtn_);

    consoleLayout->addLayout(consoleBar);

    consoleEdit_ = new QPlainTextEdit(consoleContainer);
    consoleEdit_->setObjectName(QStringLiteral("jenkinsConsoleEdit"));
    consoleEdit_->setReadOnly(true);
    consoleEdit_->setLineWrapMode(QPlainTextEdit::NoWrap);
    consoleEdit_->setProperty("i18nSkip", true);
    consoleEdit_->setPlaceholderText(quesail::trText(QStringLiteral("选中任意构建记录查看控制台日志")));
    consoleLayout->addWidget(consoleEdit_, 1);

    verticalSplit->addWidget(consoleContainer);
    verticalSplit->setStretchFactor(0, 3);
    verticalSplit->setStretchFactor(1, 2);

    root->addWidget(verticalSplit, 1);

    connect(filterInput_, &QLineEdit::textChanged, this, [this](const QString &) {
        const quesail::JenkinsJob *current = selectedJob();
        applyFilter(current ? current->fullName : QString{});
    });
    connect(refreshBtn_, &QPushButton::clicked, this, &JenkinsWorkbenchPane::refreshAll);
    connect(triggerBtn_, &QPushButton::clicked, this, &JenkinsWorkbenchPane::onTriggerBuildClicked);
    connect(copyLogBtn_, &QPushButton::clicked, this, &JenkinsWorkbenchPane::onCopyLogClicked);
    connect(jobsTable_, &QTableWidget::itemSelectionChanged, this, [this]() {
        updateActionButtons();
        loadBuildsForSelectedJob();
    });
    connect(buildsTable_, &QTableWidget::itemSelectionChanged, this, [this]() {
        loadConsoleForSelectedBuild();
    });
}

void JenkinsWorkbenchPane::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)) {
        applyThemeVisuals();
    }
}

void JenkinsWorkbenchPane::applyThemeVisuals() {
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    if (consoleEdit_) {
        QPalette pal = consoleEdit_->palette();
        const QColor bg(spec.editor.background);
        const QColor fg(spec.editor.foreground);
        const QColor selBg(spec.editor.selectionBg);
        const QColor selFg(spec.editor.selectionFg);
        if (bg.isValid()) pal.setColor(QPalette::Base, bg);
        if (fg.isValid()) pal.setColor(QPalette::Text, fg);
        if (selBg.isValid()) pal.setColor(QPalette::Highlight, selBg);
        if (selFg.isValid()) pal.setColor(QPalette::HighlightedText, selFg);
        consoleEdit_->setPalette(pal);
        consoleEdit_->setFont(monospaceConsoleFont(consoleEdit_));
    }
    if (engineBadge_) {
        engineBadge_->setFont(adjustedFont(font(), -1.0));
    }
    if (consoleHeader_) {
        consoleHeader_->setFont(adjustedFont(font(), -1.0));
        QPalette headerPal = consoleHeader_->palette();
        const QColor sec(spec.colors.textSecondary);
        if (sec.isValid()) headerPal.setColor(QPalette::WindowText, sec);
        consoleHeader_->setPalette(headerPal);
    }
    recolorTableStates();
}

void JenkinsWorkbenchPane::recolorTableStates() {
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;
    applyStateTint(jobsTable_, 2, c);
    applyStateTint(buildsTable_, 1, c);
}

void JenkinsWorkbenchPane::setStatus(const QString &message, const QString &tone) {
    if (statusLabel_) {
        statusLabel_->setText(message);
        setStatusLabelTone(statusLabel_, tone.isEmpty() ? QStringLiteral("normal") : tone);
    }
}

const quesail::JenkinsJob *JenkinsWorkbenchPane::selectedJob() const {
    if (!jobsTable_) {
        return nullptr;
    }
    const int row = jobsTable_->currentRow();
    if (row < 0 || row >= int(visibleJobs_.size())) {
        return nullptr;
    }
    return &visibleJobs_.at(row);
}

const quesail::JenkinsBuild *JenkinsWorkbenchPane::selectedBuild() const {
    if (!buildsTable_) {
        return nullptr;
    }
    const int row = buildsTable_->currentRow();
    if (row < 0 || row >= int(builds_.size())) {
        return nullptr;
    }
    return &builds_.at(row);
}

void JenkinsWorkbenchPane::refreshAll() {
    const quint64 gen = ++infoGen_;
    const quesail::JenkinsJob *prevJob = selectedJob();
    const QString preferredJob = prevJob ? prevJob->fullName : QString{};
    const quesail::ConnectionProfile profile = profile_;
    setStatus(quesail::trText(QStringLiteral("正在加载 Jenkins 任务列表")), QStringLiteral("muted"));

    QPointer<JenkinsWorkbenchPane> self(this);
    QThread *thread = createGuardedThread(
        "jenkins",
        [self, profile, gen, preferredJob]() {
            QString err;
            const quesail::JenkinsServerInfo info = quesail::fetchJenkinsServerInfo(profile, &err);
            postToGui(self, [self, gen, info, err, preferredJob]() {
                if (!self || gen != self->infoGen_) {
                    return;
                }
                if (!err.isEmpty() && info.jobs.isEmpty()) {
                    self->serverInfo_ = quesail::JenkinsServerInfo{};
                    self->applyFilter({});
                    self->setStatus(err, QStringLiteral("error"));
                    return;
                }
                self->serverInfo_ = info;
                self->applyFilter(preferredJob);
                if (!err.isEmpty()) {
                    self->setStatus(err, QStringLiteral("warning"));
                } else if (info.truncated) {
                    self->setStatus(quesail::trText(QStringLiteral("已加载 %1 个任务（已达上限截断）"))
                                        .arg(int(info.jobs.size())),
                                    QStringLiteral("warning"));
                } else {
                    self->setStatus(quesail::trText(QStringLiteral("已加载 %1 个任务"))
                                        .arg(int(info.jobs.size())),
                                    QStringLiteral("success"));
                }
            });
        },
        [self, gen](const QString &errMsg) {
            postToGui(self, [self, gen, errMsg]() {
                if (!self || gen != self->infoGen_) {
                    return;
                }
                self->setStatus(errMsg, QStringLiteral("error"));
            });
        });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void JenkinsWorkbenchPane::applyFilter(const QString &preferredJobFullName) {
    visibleJobs_.clear();
    if (!jobsTable_) {
        return;
    }
    const QString needle = filterInput_ ? filterInput_->text().trimmed() : QString{};
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;

    int targetRow = -1;
    for (int i = 0; i < int(serverInfo_.jobs.size()); ++i) {
        const auto &job = serverInfo_.jobs.at(i);
        const QString statusLabel = quesail::jenkinsColorStatusLabel(job.color, job.isFolder);
        if (containsNeedle(needle, QStringList{job.name, job.fullName, job.color,
                                               statusLabel, job.className})) {
            if (!preferredJobFullName.isEmpty() && job.fullName == preferredJobFullName) {
                targetRow = int(visibleJobs_.size());
            }
            visibleJobs_.append(job);
        }
    }

    const bool prevBlocked = jobsTable_->blockSignals(true);
    jobsTable_->setRowCount(int(visibleJobs_.size()));
    for (int row = 0; row < int(visibleJobs_.size()); ++row) {
        const auto &job = visibleJobs_.at(row);
        const QString stateKey = job.isFolder ? QStringLiteral("folder")
                                              : quesail::jenkinsColorStateKey(job.color);
        const QString stateLabel = quesail::jenkinsColorStatusLabel(job.color, job.isFolder);
        jobsTable_->setItem(row, 0, makeTextItem(job.name));
        jobsTable_->setItem(row, 1, makeTextItem(job.fullName));
        jobsTable_->setItem(row, 2, makeStateItem(stateLabel, stateKey, c));
        jobsTable_->setItem(row, 3, makeTextItem(shortClassLabel(job)));
    }
    autoFitBoundedColumns(jobsTable_);
    if (targetRow >= 0 && targetRow < jobsTable_->rowCount()) {
        jobsTable_->selectRow(targetRow);
    } else if (jobsTable_->rowCount() > 0) {
        jobsTable_->selectRow(0);
    } else {
        jobsTable_->clearSelection();
    }
    jobsTable_->blockSignals(prevBlocked);

    updateActionButtons();
    loadBuildsForSelectedJob();
}

void JenkinsWorkbenchPane::populateBuildsTable() {
    if (!buildsTable_) {
        return;
    }
    const quesail::ThemeColorTokens c = quesail::activeThemeSpec().colors;
    const bool prevBlocked = buildsTable_->blockSignals(true);
    buildsTable_->setRowCount(int(builds_.size()));
    for (int row = 0; row < int(builds_.size()); ++row) {
        const auto &b = builds_.at(row);
        const QString stateKey = buildResultStateKey(b);
        buildsTable_->setItem(row, 0, makeTextItem(QStringLiteral("#%1").arg(b.number)));
        buildsTable_->setItem(row, 1, makeStateItem(buildResultLabel(b), stateKey, c));
        buildsTable_->setItem(row, 2, makeTextItem(formatDurationMs(b.durationMs)));
        buildsTable_->setItem(row, 3, makeTextItem(formatTimestampMs(b.timestampMs)));
    }
    autoFitBoundedColumns(buildsTable_);
    if (buildsTable_->rowCount() > 0) {
        buildsTable_->selectRow(0);
    } else {
        buildsTable_->clearSelection();
    }
    buildsTable_->blockSignals(prevBlocked);
    loadConsoleForSelectedBuild();
}

void JenkinsWorkbenchPane::loadBuildsForSelectedJob() {
    const quint64 gen = ++buildsGen_;
    const quesail::JenkinsJob *job = selectedJob();
    if (!job || job->isFolder) {
        builds_.clear();
        activeBuildsJob_.clear();
        activeConsoleBuild_ = 0;
        consoleTruncated_ = false;
        if (buildsTable_) {
            const bool prevBlocked = buildsTable_->blockSignals(true);
            buildsTable_->setRowCount(0);
            buildsTable_->blockSignals(prevBlocked);
        }
        if (consoleEdit_) {
            consoleEdit_->clear();
        }
        updateConsoleHeader();
        if (job && job->isFolder) {
            setStatus(quesail::trText(QStringLiteral("当前选中为文件夹节点：%1")).arg(job->fullName),
                      QStringLiteral("muted"));
        }
        return;
    }

    const QString jobFullName = job->fullName;
    activeBuildsJob_ = jobFullName;
    const quesail::ConnectionProfile profile = profile_;
    setStatus(quesail::trText(QStringLiteral("正在加载构建历史：%1")).arg(jobFullName),
              QStringLiteral("muted"));

    QPointer<JenkinsWorkbenchPane> self(this);
    QThread *thread = createGuardedThread(
        "jenkins",
        [self, profile, jobFullName, gen]() {
            QString err;
            const QVector<quesail::JenkinsBuild> builds =
                quesail::fetchJenkinsJobBuilds(profile, jobFullName, &err);
            postToGui(self, [self, gen, jobFullName, builds, err]() {
                if (!self || gen != self->buildsGen_) {
                    return;
                }
                if (!err.isEmpty() && builds.isEmpty()) {
                    self->builds_.clear();
                    self->populateBuildsTable();
                    self->setStatus(err, QStringLiteral("error"));
                    return;
                }
                self->builds_ = builds;
                self->activeBuildsJob_ = jobFullName;
                self->populateBuildsTable();
                if (!err.isEmpty()) {
                    self->setStatus(err, QStringLiteral("warning"));
                }
            });
        },
        [self, gen](const QString &errMsg) {
            postToGui(self, [self, gen, errMsg]() {
                if (!self || gen != self->buildsGen_) {
                    return;
                }
                self->setStatus(errMsg, QStringLiteral("error"));
            });
        });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void JenkinsWorkbenchPane::loadConsoleForSelectedBuild() {
    const quint64 gen = ++consoleGen_;
    const quesail::JenkinsBuild *build = selectedBuild();
    if (!build || activeBuildsJob_.isEmpty()) {
        activeConsoleBuild_ = 0;
        consoleTruncated_ = false;
        if (consoleEdit_) {
            consoleEdit_->clear();
        }
        updateConsoleHeader();
        return;
    }

    const QString jobFullName = activeBuildsJob_;
    const qint64 buildNumber = build->number;
    activeConsoleBuild_ = buildNumber;
    consoleTruncated_ = false;
    updateConsoleHeader();

    const quesail::ConnectionProfile profile = profile_;
    QPointer<JenkinsWorkbenchPane> self(this);
    QThread *thread = createGuardedThread(
        "jenkins",
        [self, profile, jobFullName, buildNumber, gen]() {
            const quesail::JenkinsConsoleLog log =
                quesail::fetchJenkinsConsoleText(profile, jobFullName, buildNumber);
            postToGui(self, [self, gen, jobFullName, buildNumber, log]() {
                if (!self || gen != self->consoleGen_) {
                    return;
                }
                if (!log.ok) {
                    self->consoleTruncated_ = false;
                    if (self->consoleEdit_) {
                        self->consoleEdit_->clear();
                    }
                    self->updateConsoleHeader();
                    self->setStatus(log.error, QStringLiteral("error"));
                    return;
                }
                self->consoleTruncated_ = log.truncated;
                if (self->consoleEdit_) {
                    self->consoleEdit_->setPlainText(log.text);
                }
                self->updateConsoleHeader();
                if (log.truncated) {
                    self->setStatus(quesail::trText(QStringLiteral("构建 #%1 日志超过 8 MB 上限，已截断显示"))
                                        .arg(buildNumber),
                                    QStringLiteral("warning"));
                } else {
                    self->setStatus(quesail::trText(QStringLiteral("已加载 %1 #%2 控制台日志"))
                                        .arg(jobFullName)
                                        .arg(buildNumber),
                                    QStringLiteral("success"));
                }
            });
        },
        [self, gen](const QString &errMsg) {
            postToGui(self, [self, gen, errMsg]() {
                if (!self || gen != self->consoleGen_) {
                    return;
                }
                self->setStatus(errMsg, QStringLiteral("error"));
            });
        });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void JenkinsWorkbenchPane::onTriggerBuildClicked() {
    if (profile_.readOnly || mutating_) {
        return;
    }
    const quesail::JenkinsJob *job = selectedJob();
    if (!job || job->isFolder) {
        return;
    }
    const QString jobFullName = job->fullName;
    const QMessageBox::StandardButton answer = QMessageBox::question(
        this,
        quesail::trText(QStringLiteral("确认触发构建")),
        quesail::trText(QStringLiteral("确定要触发任务 %1 的新构建吗？")).arg(jobFullName),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (answer != QMessageBox::Yes) {
        return;
    }

    mutating_ = true;
    updateActionButtons();
    setStatus(quesail::trText(QStringLiteral("正在触发构建：%1")).arg(jobFullName),
              QStringLiteral("muted"));

    const quesail::ConnectionProfile profile = profile_;
    QPointer<JenkinsWorkbenchPane> self(this);
    QThread *thread = createGuardedThread(
        "jenkins",
        [self, profile, jobFullName]() {
            const quesail::JenkinsOpResult res =
                quesail::triggerJenkinsBuild(profile, jobFullName);
            postToGui(self, [self, res]() {
                if (!self) {
                    return;
                }
                self->mutating_ = false;
                self->updateActionButtons();
                if (!res.ok) {
                    self->setStatus(res.error, QStringLiteral("error"));
                    return;
                }
                self->setStatus(res.message, QStringLiteral("success"));
                self->loadBuildsForSelectedJob();
            });
        },
        [self](const QString &errMsg) {
            postToGui(self, [self, errMsg]() {
                if (!self) {
                    return;
                }
                self->mutating_ = false;
                self->updateActionButtons();
                self->setStatus(errMsg, QStringLiteral("error"));
            });
        });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void JenkinsWorkbenchPane::onCopyLogClicked() {
    if (!consoleEdit_) {
        return;
    }
    const QString text = consoleEdit_->toPlainText();
    if (text.isEmpty()) {
        setStatus(quesail::trText(QStringLiteral("当前没有可复制的控制台日志")),
                  QStringLiteral("muted"));
        return;
    }
    if (QClipboard *clipboard = QGuiApplication::clipboard()) {
        clipboard->setText(text);
        setStatus(quesail::trText(QStringLiteral("已复制控制台日志")),
                  QStringLiteral("success"));
    }
}

void JenkinsWorkbenchPane::updateActionButtons() {
    if (!triggerBtn_) {
        return;
    }
    const quesail::JenkinsJob *job = selectedJob();
    const bool canTrigger = !profile_.readOnly && !mutating_ && job && !job->isFolder;
    triggerBtn_->setEnabled(canTrigger);
    if (profile_.readOnly) {
        triggerBtn_->setToolTip(quesail::trText(QStringLiteral("只读连接不允许触发构建")));
    } else if (!job) {
        triggerBtn_->setToolTip(quesail::trText(QStringLiteral("请先选择要触发的任务")));
    } else if (job->isFolder) {
        triggerBtn_->setToolTip(quesail::trText(QStringLiteral("文件夹节点不支持直接触发构建")));
    } else {
        triggerBtn_->setToolTip(quesail::trText(QStringLiteral("触发当前选中任务的新构建")));
    }
}

void JenkinsWorkbenchPane::updateConsoleHeader() {
    if (!consoleHeader_) {
        return;
    }
    const QString base = quesail::trText(QStringLiteral("控制台日志"));
    if (activeBuildsJob_.isEmpty() || activeConsoleBuild_ <= 0) {
        consoleHeader_->setText(base);
        return;
    }
    QString text = QStringLiteral("%1 · %2 #%3")
                       .arg(base, activeBuildsJob_)
                       .arg(activeConsoleBuild_);
    if (consoleTruncated_) {
        text += QLatin1String(" (") + quesail::trText(QStringLiteral("已截断")) + QLatin1Char(')');
    }
    consoleHeader_->setText(text);
}

} // namespace quesail::ui
