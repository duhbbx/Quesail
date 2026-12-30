// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "lakehouse_ai_workbench_pane.hpp"

#include "background_job.hpp"
#include "chrome_buttons.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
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

namespace quesail::ui {
namespace {

QFont makeMonospaceFont(const QFont &base) {
    QFont mono = adjustedFont(base, 0.0, 10.0);
    mono.setStyleHint(QFont::Monospace);
    mono.setFixedPitch(true);
    return mono;
}

QString formatByteSize(qint64 bytes) {
    if (bytes < 0) {
        return QStringLiteral("-");
    }
    if (bytes < 1024) {
        return QStringLiteral("%1 B").arg(bytes);
    }
    const double kb = double(bytes) / 1024.0;
    if (kb < 1024.0) {
        return QStringLiteral("%1 KB").arg(kb, 0, 'f', kb < 10.0 ? 1 : 0);
    }
    const double mb = kb / 1024.0;
    if (mb < 1024.0) {
        return QStringLiteral("%1 MB").arg(mb, 0, 'f', mb < 10.0 ? 1 : 0);
    }
    const double gb = mb / 1024.0;
    return QStringLiteral("%1 GB").arg(gb, 0, 'f', 2);
}

QString formatShortHash(const QString &hash) {
    if (hash.size() > 12) {
        return hash.left(12);
    }
    return hash;
}

QString formatReferenceLabel(const quesail::NessieReference &ref) {
    const QString prefix = ref.type.compare(QStringLiteral("TAG"), Qt::CaseInsensitive) == 0
        ? QStringLiteral("[TAG] ")
        : QStringLiteral("[BRANCH] ");
    return prefix + ref.name;
}

void configureReadOnlyTable(QTableWidget *table) {
    table->setProperty("i18nSkip", true);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setAlternatingRowColors(true);
    table->setSortingEnabled(false);
    table->verticalHeader()->setVisible(false);
}

} // namespace

LakehouseAiWorkbenchPane::LakehouseAiWorkbenchPane(const quesail::ConnectionProfile &profile,
                                                   QWidget *parent)
    : QWidget(parent)
    , profile_(profile) {
    if (profile_.driver == quesail::DatabaseKind::LanceDb) {
        lanceRootPath_ = profile_.database.trimmed();
    }
    setupUi();
    applyThemeStyles();
    bindThemeRefresh(this, [this]() { applyThemeStyles(); });
}

LakehouseAiWorkbenchPane::~LakehouseAiWorkbenchPane() = default;

void LakehouseAiWorkbenchPane::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange) {
        applyThemeStyles();
    }
}

void LakehouseAiWorkbenchPane::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    if (profile_.driver == quesail::DatabaseKind::LanceDb) {
        buildLanceDbUi();
    } else {
        buildNessieUi();
    }
}

void LakehouseAiWorkbenchPane::buildNessieUi() {
    auto *root = qobject_cast<QVBoxLayout *>(layout());

    auto *topBar = new QHBoxLayout();
    topBar->setSpacing(8);

    engineBadge_ = new QLabel(QStringLiteral("Project Nessie"), this);
    engineBadge_->setProperty("i18nSkip", true);
    engineBadge_->setAutoFillBackground(true);
    engineBadge_->setContentsMargins(8, 3, 8, 3);
    engineBadge_->setFont(adjustedFont(font(), -0.5, 10.0));
    topBar->addWidget(engineBadge_);

    auto *refLabel = new QLabel(quesail::trText(QStringLiteral("分支/标签：")), this);
    topBar->addWidget(refLabel);

    refSelect_ = new Select(this);
    refSelect_->setProperty("i18nSkip", true);
    refSelect_->setMinimumWidth(180);
    topBar->addWidget(refSelect_);

    nessieRefreshBtn_ = new Button(quesail::trText(QStringLiteral("刷新")),
                                   QStringLiteral("nessieRefreshBtn"),
                                   QuickActionIcon::Refresh,
                                   this);
    topBar->addWidget(nessieRefreshBtn_);

    newBranchBtn_ = new Button(quesail::trText(QStringLiteral("新建分支")),
                               QStringLiteral("nessieNewBranchBtn"),
                               QuickActionIcon::Add,
                               this);
    newBranchBtn_->setProperty("primary", true);
    topBar->addWidget(newBranchBtn_);

    statusLabel_ = new SingleLineStatusLabel(this);
    statusLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    topBar->addWidget(statusLabel_, 1);

    root->addLayout(topBar);

    nessieTabs_ = new QTabWidget(this);

    entriesTable_ = new QTableWidget(0, 3, nessieTabs_);
    configureReadOnlyTable(entriesTable_);
    entriesTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("元数据位置")),
    });
    entriesTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    entriesTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    entriesTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    entriesTable_->setColumnWidth(0, 260);
    nessieTabs_->addTab(entriesTable_, quesail::trText(QStringLiteral("表与命名空间")));

    historyTable_ = new QTableWidget(0, 5, nessieTabs_);
    configureReadOnlyTable(historyTable_);
    historyTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("哈希")),
        quesail::trText(QStringLiteral("作者")),
        quesail::trText(QStringLiteral("提交者")),
        quesail::trText(QStringLiteral("提交信息")),
        quesail::trText(QStringLiteral("时间")),
    });
    historyTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    historyTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    historyTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    historyTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    historyTable_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    nessieTabs_->addTab(historyTable_, quesail::trText(QStringLiteral("提交历史")));

    root->addWidget(nessieTabs_, 1);

    setStatusMessage(quesail::trText(QStringLiteral("就绪，点击刷新加载分支与目录")));

    connect(nessieRefreshBtn_, &QToolButton::clicked, this, [this]() {
        refreshNessieReferences();
    });
    connect(newBranchBtn_, &QToolButton::clicked, this, [this]() {
        openCreateReferenceDialog();
    });
    connect(refSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int index) {
                if (updatingRefCombo_ || index < 0 || index >= int(nessieRefs_.size())) {
                    return;
                }
                loadNessieRefDetails(nessieRefs_.at(index).name);
            });
}

void LakehouseAiWorkbenchPane::buildLanceDbUi() {
    auto *root = qobject_cast<QVBoxLayout *>(layout());

    auto *topBar = new QHBoxLayout();
    topBar->setSpacing(8);

    engineBadge_ = new QLabel(QStringLiteral("LanceDB"), this);
    engineBadge_->setProperty("i18nSkip", true);
    engineBadge_->setAutoFillBackground(true);
    engineBadge_->setContentsMargins(8, 3, 8, 3);
    engineBadge_->setFont(adjustedFont(font(), -0.5, 10.0));
    topBar->addWidget(engineBadge_);

    lanceRootLabel_ = new QLabel(this);
    lanceRootLabel_->setProperty("i18nSkip", true);
    lanceRootLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    lanceRootLabel_->setMinimumWidth(140);
    lanceRootLabel_->setText(lanceRootPath_.isEmpty()
                                 ? quesail::trText(QStringLiteral("未选择目录"))
                                 : QDir::cleanPath(lanceRootPath_));
    topBar->addWidget(lanceRootLabel_);

    lanceRefreshBtn_ = new Button(quesail::trText(QStringLiteral("刷新目录")),
                                  QStringLiteral("lanceRefreshBtn"),
                                  QuickActionIcon::Refresh,
                                  this);
    topBar->addWidget(lanceRefreshBtn_);

    lanceSwitchDirBtn_ = new Button(quesail::trText(QStringLiteral("切换目录")),
                                    QStringLiteral("lanceSwitchDirBtn"),
                                    QuickActionIcon::Folder,
                                    this);
    topBar->addWidget(lanceSwitchDirBtn_);

    statusLabel_ = new SingleLineStatusLabel(this);
    statusLabel_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    topBar->addWidget(statusLabel_, 1);

    root->addLayout(topBar);

    lanceSplitter_ = new QSplitter(Qt::Horizontal, this);
    lanceSplitter_->setChildrenCollapsible(false);

    lanceTable_ = new QTableWidget(0, 6, lanceSplitter_);
    configureReadOnlyTable(lanceTable_);
    lanceTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("版本数")),
        quesail::trText(QStringLiteral("分片数")),
        quesail::trText(QStringLiteral("索引数")),
        quesail::trText(QStringLiteral("大小")),
        quesail::trText(QStringLiteral("修改时间")),
    });
    lanceTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int col = 1; col <= 5; ++col) {
        lanceTable_->horizontalHeader()->setSectionResizeMode(col, QHeaderView::ResizeToContents);
    }
    lanceTable_->setMinimumWidth(380);
    lanceSplitter_->addWidget(lanceTable_);

    auto *rightPane = new QWidget(lanceSplitter_);
    auto *rightLayout = new QVBoxLayout(rightPane);
    rightLayout->setContentsMargins(6, 0, 0, 0);
    rightLayout->setSpacing(6);

    auto *detailHeader = new QHBoxLayout();
    detailHeader->setSpacing(6);

    lanceDetailTitle_ = new QLabel(quesail::trText(QStringLiteral("表详情与代码片段")), rightPane);
    QFont titleFont = adjustedFont(font(), 0.5, 10.5);
    titleFont.setBold(true);
    lanceDetailTitle_->setFont(titleFont);
    detailHeader->addWidget(lanceDetailTitle_, 1);

    copyDuckDbBtn_ = new Button(quesail::trText(QStringLiteral("复制 DuckDB SQL")),
                                QStringLiteral("lanceCopyDuckDbBtn"),
                                QuickActionIcon::Copy,
                                rightPane);
    detailHeader->addWidget(copyDuckDbBtn_);

    copyPythonBtn_ = new Button(quesail::trText(QStringLiteral("复制 Python 代码")),
                                QStringLiteral("lanceCopyPythonBtn"),
                                QuickActionIcon::Copy,
                                rightPane);
    detailHeader->addWidget(copyPythonBtn_);

    rightLayout->addLayout(detailHeader);

    snippetViewer_ = new QPlainTextEdit(rightPane);
    snippetViewer_->setProperty("i18nSkip", true);
    snippetViewer_->setReadOnly(true);
    snippetViewer_->setFont(makeMonospaceFont(font()));
    snippetViewer_->setPlaceholderText(quesail::trText(QStringLiteral("从左侧选择一张 Lance 表以查看元数据与代码片段")));
    rightLayout->addWidget(snippetViewer_, 1);

    lanceSplitter_->addWidget(rightPane);
    lanceSplitter_->setStretchFactor(0, 3);
    lanceSplitter_->setStretchFactor(1, 2);
    lanceSplitter_->setSizes(QList<int>{560, 400});

    root->addWidget(lanceSplitter_, 1);

    if (lanceRootPath_.isEmpty()) {
        setStatusMessage(quesail::trText(QStringLiteral("请点击切换目录选择 LanceDB 数据目录")));
    } else {
        setStatusMessage(quesail::trText(QStringLiteral("就绪，点击刷新目录扫描 *.lance 表")));
    }
    updateLanceActionStates();

    connect(lanceRefreshBtn_, &QToolButton::clicked, this, [this]() {
        refreshLanceDirectory();
    });
    connect(lanceSwitchDirBtn_, &QToolButton::clicked, this, [this]() {
        chooseLanceDirectory();
    });
    connect(lanceTable_, &QTableWidget::itemSelectionChanged, this, [this]() {
        updateLanceSnippetView();
        updateLanceActionStates();
    });
    connect(copyDuckDbBtn_, &QToolButton::clicked, this, [this]() {
        copySnippetToClipboard(false);
    });
    connect(copyPythonBtn_, &QToolButton::clicked, this, [this]() {
        copySnippetToClipboard(true);
    });
}

void LakehouseAiWorkbenchPane::applyThemeStyles() {
    if (refreshingTheme_) {
        return;
    }
    refreshingTheme_ = true;

    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;

    if (engineBadge_) {
        QPalette pal = engineBadge_->palette();
        pal.setColor(QPalette::Window, QColor(c.accentSoft));
        pal.setColor(QPalette::WindowText, QColor(c.accent));
        engineBadge_->setPalette(pal);
    }
    if (lanceRootLabel_) {
        QPalette pal = lanceRootLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(c.textSecondary));
        lanceRootLabel_->setPalette(pal);
    }
    if (lanceDetailTitle_) {
        QPalette pal = lanceDetailTitle_->palette();
        pal.setColor(QPalette::WindowText, QColor(c.textPrimary));
        lanceDetailTitle_->setPalette(pal);
    }
    if (snippetViewer_) {
        QPalette pal = snippetViewer_->palette();
        pal.setColor(QPalette::Base, QColor(ed.background));
        pal.setColor(QPalette::Text, QColor(ed.foreground));
        snippetViewer_->setPalette(pal);
    }

    refreshingTheme_ = false;
}

void LakehouseAiWorkbenchPane::setStatusMessage(const QString &text, const QString &tone) {
    if (!statusLabel_) {
        return;
    }
    statusLabel_->setText(text);
    setStatusLabelTone(statusLabel_, tone);
}

void LakehouseAiWorkbenchPane::refreshAll() {
    if (profile_.driver == quesail::DatabaseKind::LanceDb) {
        refreshLanceDirectory();
    } else {
        refreshNessieReferences();
    }
}

// ---------------------------------------------------------------------------
// Project Nessie operations
// ---------------------------------------------------------------------------

void LakehouseAiWorkbenchPane::setNessieBusy(bool busy, const QString &message) {
    nessieBusy_ = busy;
    if (nessieRefreshBtn_) {
        nessieRefreshBtn_->setEnabled(!busy);
    }
    if (newBranchBtn_) {
        newBranchBtn_->setEnabled(!busy);
    }
    if (refSelect_) {
        refSelect_->setEnabled(!busy && !nessieRefs_.isEmpty());
    }
    setStatusMessage(message, busy ? QString() : QStringLiteral("muted"));
}

quesail::NessieReference LakehouseAiWorkbenchPane::currentSelectedRef() const {
    if (!refSelect_) {
        return {};
    }
    const int idx = refSelect_->currentIndex();
    if (idx < 0 || idx >= int(nessieRefs_.size())) {
        return {};
    }
    return nessieRefs_.at(idx);
}

void LakehouseAiWorkbenchPane::refreshNessieReferences() {
    if (profile_.driver != quesail::DatabaseKind::Nessie) {
        return;
    }
    const quint64 gen = ++nessieRefGen_;
    const QString preferName = currentSelectedRef().name;
    const quesail::ConnectionProfile profileCopy = profile_;
    setNessieBusy(true, quesail::trText(QStringLiteral("正在加载 Nessie 分支与标签")));

    QPointer<LakehouseAiWorkbenchPane> guard(this);
    QThread *worker = createGuardedThread("lakehouse-ai", [guard, gen, profileCopy, preferName]() {
        QString err;
        const auto refs = quesail::listNessieReferences(profileCopy, &err);
        if (!guard) {
            return;
        }
        QMetaObject::invokeMethod(
            guard.data(),
            [guard, gen, refs, err, preferName]() {
                if (!guard || gen != guard->nessieRefGen_) {
                    return;
                }
                if (!err.isEmpty()) {
                    guard->setNessieBusy(false, err);
                    guard->setStatusMessage(err, QStringLiteral("error"));
                    return;
                }
                guard->populateNessieReferences(refs, preferName);
                const auto active = guard->currentSelectedRef();
                if (!active.name.isEmpty()) {
                    guard->loadNessieRefDetails(active.name);
                } else {
                    guard->populateNessieEntries({});
                    guard->populateNessieCommits({});
                    guard->setNessieBusy(false, quesail::trText(QStringLiteral("未发现分支或标签")));
                }
            },
            Qt::QueuedConnection);
    });
    QObject::connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void LakehouseAiWorkbenchPane::loadNessieRefDetails(const QString &refName) {
    if (profile_.driver != quesail::DatabaseKind::Nessie || refName.trimmed().isEmpty()) {
        return;
    }
    const quint64 gen = ++nessieDetailGen_;
    const quesail::ConnectionProfile profileCopy = profile_;
    const QString cleanRef = refName.trimmed();
    setNessieBusy(true, quesail::trText(QStringLiteral("正在加载 %1 的目录与提交历史")).arg(cleanRef));

    QPointer<LakehouseAiWorkbenchPane> guard(this);
    QThread *worker = createGuardedThread("lakehouse-ai", [guard, gen, profileCopy, cleanRef]() {
        QString entriesErr;
        const auto entries = quesail::listNessieEntries(profileCopy, cleanRef, &entriesErr);
        QString historyErr;
        const auto commits = quesail::listNessieCommits(profileCopy, cleanRef, 50, &historyErr);
        if (!guard) {
            return;
        }
        QMetaObject::invokeMethod(
            guard.data(),
            [guard, gen, cleanRef, entries, entriesErr, commits, historyErr]() {
                if (!guard || gen != guard->nessieDetailGen_) {
                    return;
                }
                guard->populateNessieEntries(entries);
                guard->populateNessieCommits(commits);

                if (!entriesErr.isEmpty() || !historyErr.isEmpty()) {
                    const QString msg = !entriesErr.isEmpty() ? entriesErr : historyErr;
                    guard->setNessieBusy(false, msg);
                    guard->setStatusMessage(msg, QStringLiteral("error"));
                    return;
                }
                guard->setNessieBusy(false,
                                     quesail::trText(QStringLiteral("%1：%2 个对象，%3 条提交"))
                                         .arg(cleanRef)
                                         .arg(int(entries.size()))
                                         .arg(int(commits.size())));
                guard->setStatusMessage(
                    quesail::trText(QStringLiteral("%1：%2 个对象，%3 条提交"))
                        .arg(cleanRef)
                        .arg(int(entries.size()))
                        .arg(int(commits.size())),
                    QStringLiteral("success"));
            },
            Qt::QueuedConnection);
    });
    QObject::connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void LakehouseAiWorkbenchPane::populateNessieReferences(
    const QVector<quesail::NessieReference> &refs,
    const QString &preferRefName) {
    nessieRefs_ = refs;
    if (!refSelect_) {
        return;
    }
    updatingRefCombo_ = true;
    refSelect_->clear();
    int selectIdx = -1;
    for (int i = 0; i < int(refs.size()); ++i) {
        const auto &ref = refs.at(i);
        refSelect_->addItem(formatReferenceLabel(ref), ref.name);
        if (!preferRefName.isEmpty() && ref.name == preferRefName) {
            selectIdx = i;
        }
    }
    if (selectIdx < 0 && !refs.isEmpty()) {
        selectIdx = 0;
    }
    if (selectIdx >= 0) {
        refSelect_->setCurrentIndex(selectIdx);
    }
    refSelect_->setEnabled(!nessieBusy_ && !refs.isEmpty());
    updatingRefCombo_ = false;
}

void LakehouseAiWorkbenchPane::populateNessieEntries(
    const QVector<quesail::NessieEntry> &entries) {
    if (!entriesTable_) {
        return;
    }
    entriesTable_->setRowCount(int(entries.size()));
    for (int row = 0; row < int(entries.size()); ++row) {
        const auto &entry = entries.at(row);
        const QString displayName = entry.name.isEmpty()
            ? entry.elements.join(QLatin1Char('.'))
            : entry.name;
        entriesTable_->setItem(row, 0, new QTableWidgetItem(displayName));
        entriesTable_->setItem(row, 1, new QTableWidgetItem(entry.type));
        auto *locItem = new QTableWidgetItem(entry.metadataLocation);
        locItem->setToolTip(entry.metadataLocation);
        entriesTable_->setItem(row, 2, locItem);
    }
}

void LakehouseAiWorkbenchPane::populateNessieCommits(
    const QVector<quesail::NessieCommit> &commits) {
    if (!historyTable_) {
        return;
    }
    historyTable_->setRowCount(int(commits.size()));
    for (int row = 0; row < int(commits.size()); ++row) {
        const auto &commit = commits.at(row);
        auto *hashItem = new QTableWidgetItem(formatShortHash(commit.hash));
        hashItem->setToolTip(commit.hash);
        historyTable_->setItem(row, 0, hashItem);
        historyTable_->setItem(row, 1, new QTableWidgetItem(commit.author));
        historyTable_->setItem(row, 2, new QTableWidgetItem(commit.committer));
        auto *msgItem = new QTableWidgetItem(commit.message);
        msgItem->setToolTip(commit.message);
        historyTable_->setItem(row, 3, msgItem);
        historyTable_->setItem(row, 4, new QTableWidgetItem(commit.commitTime));
    }
}

void LakehouseAiWorkbenchPane::openCreateReferenceDialog() {
    const auto source = currentSelectedRef();

    Dialog dlg(this);
    dlg.setWindowTitle(quesail::trText(QStringLiteral("新建 Nessie 分支")));

    auto *layout = new QVBoxLayout(&dlg);
    layout->setSpacing(10);

    auto *form = new QFormLayout();
    form->setSpacing(8);

    auto *typeSelect = new Select(&dlg);
    typeSelect->addItem(quesail::trText(QStringLiteral("分支")), false);
    typeSelect->addItem(quesail::trText(QStringLiteral("标签")), true);
    form->addRow(quesail::trText(QStringLiteral("类型：")), typeSelect);

    auto *nameInput = new TextInput(&dlg);
    nameInput->setPlaceholderText(quesail::trText(QStringLiteral("例如 dev 或 release-1")));
    form->addRow(quesail::trText(QStringLiteral("名称：")), nameInput);

    auto *sourceInput = new TextInput(&dlg);
    sourceInput->setProperty("i18nSkip", true);
    sourceInput->setText(source.name.isEmpty() ? QStringLiteral("main") : source.name);
    form->addRow(quesail::trText(QStringLiteral("源分支：")), sourceInput);

    auto *hashLabel = new QLabel(source.hash.isEmpty()
                                     ? quesail::trText(QStringLiteral("（使用源分支最新提交）"))
                                     : formatShortHash(source.hash),
                                 &dlg);
    if (!source.hash.isEmpty()) {
        hashLabel->setProperty("i18nSkip", true);
        hashLabel->setToolTip(source.hash);
    }
    form->addRow(quesail::trText(QStringLiteral("基线提交：")), hashLabel);

    layout->addLayout(form);

    auto *errLabel = new SingleLineStatusLabel(&dlg);
    layout->addWidget(errLabel);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    auto *okBtn = buttons->button(QDialogButtonBox::Ok);
    if (okBtn) {
        okBtn->setText(quesail::trText(QStringLiteral("创建")));
        okBtn->setProperty("primary", true);
    }
    auto *cancelBtn = buttons->button(QDialogButtonBox::Cancel);
    if (cancelBtn) {
        cancelBtn->setText(quesail::trText(QStringLiteral("取消")));
    }
    layout->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        if (nameInput->text().trimmed().isEmpty()) {
            errLabel->setText(quesail::trText(QStringLiteral("请输入引用名称")));
            setStatusLabelTone(errLabel, QStringLiteral("error"));
            return;
        }
        if (sourceInput->text().trimmed().isEmpty()) {
            errLabel->setText(quesail::trText(QStringLiteral("请输入源分支名称")));
            setStatusLabelTone(errLabel, QStringLiteral("error"));
            return;
        }
        dlg.accept();
    });

    if (dlg.exec() != QDialog::Accepted) {
        return;
    }

    const QString refName = nameInput->text().trimmed();
    const QString sourceRef = sourceInput->text().trimmed();
    const QString sourceHash = (sourceRef == source.name) ? source.hash : QString();
    const bool isTag = typeSelect->currentData().toBool();
    const quint64 gen = ++nessieCreateGen_;
    const quesail::ConnectionProfile profileCopy = profile_;

    setNessieBusy(true, quesail::trText(QStringLiteral("正在创建 %1")).arg(refName));

    QPointer<LakehouseAiWorkbenchPane> guard(this);
    QThread *worker = createGuardedThread("lakehouse-ai", [guard, gen, profileCopy, refName, sourceRef, sourceHash, isTag]() {
        const auto res = quesail::createNessieReference(
            profileCopy, refName, sourceRef, sourceHash, isTag);
        if (!guard) {
            return;
        }
        QMetaObject::invokeMethod(
            guard.data(),
            [guard, gen, refName, res]() {
                if (!guard || gen != guard->nessieCreateGen_) {
                    return;
                }
                if (!res.ok) {
                    guard->setNessieBusy(false, res.error);
                    guard->setStatusMessage(res.error, QStringLiteral("error"));
                    return;
                }
                guard->setStatusMessage(res.message, QStringLiteral("success"));
                guard->refreshNessieReferences();
            },
            Qt::QueuedConnection);
    });
    QObject::connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

// ---------------------------------------------------------------------------
// LanceDB operations
// ---------------------------------------------------------------------------

void LakehouseAiWorkbenchPane::chooseLanceDirectory() {
    const QString initial = lanceRootPath_.isEmpty() ? QDir::homePath() : lanceRootPath_;
    const QString chosen = QFileDialog::getExistingDirectory(
        this,
        quesail::trText(QStringLiteral("选择 LanceDB 数据目录")),
        initial,
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (chosen.isEmpty()) {
        return;
    }
    lanceRootPath_ = QDir::cleanPath(chosen);
    if (lanceRootLabel_) {
        lanceRootLabel_->setText(lanceRootPath_);
        lanceRootLabel_->setToolTip(lanceRootPath_);
    }
    refreshLanceDirectory();
}

void LakehouseAiWorkbenchPane::refreshLanceDirectory() {
    if (profile_.driver != quesail::DatabaseKind::LanceDb) {
        return;
    }
    if (lanceRootPath_.trimmed().isEmpty()) {
        setStatusMessage(quesail::trText(QStringLiteral("请先点击切换目录选择 LanceDB 数据目录")));
        return;
    }

    const quint64 gen = ++lanceScanGen_;
    const QString targetPath = lanceRootPath_;
    lanceScanning_ = true;
    if (lanceRefreshBtn_) {
        lanceRefreshBtn_->setEnabled(false);
    }
    setStatusMessage(quesail::trText(QStringLiteral("正在扫描 LanceDB 目录")));

    QPointer<LakehouseAiWorkbenchPane> guard(this);
    QThread *worker = createGuardedThread("lakehouse-ai", [guard, gen, targetPath]() {
        const auto scan = quesail::scanLanceDbDirectory(targetPath);
        if (!guard) {
            return;
        }
        QMetaObject::invokeMethod(
            guard.data(),
            [guard, gen, scan]() {
                if (!guard || gen != guard->lanceScanGen_) {
                    return;
                }
                guard->lanceScanning_ = false;
                if (guard->lanceRefreshBtn_) {
                    guard->lanceRefreshBtn_->setEnabled(true);
                }
                if (!scan.error.isEmpty()) {
                    guard->lanceTables_.clear();
                    if (guard->lanceTable_) {
                        guard->lanceTable_->setRowCount(0);
                    }
                    guard->updateLanceSnippetView();
                    guard->updateLanceActionStates();
                    guard->setStatusMessage(scan.error, QStringLiteral("error"));
                    return;
                }
                guard->populateLanceTables(scan);
                guard->setStatusMessage(
                    quesail::trText(QStringLiteral("已发现 %1 张 Lance 表"))
                        .arg(int(scan.tables.size())),
                    QStringLiteral("success"));
            },
            Qt::QueuedConnection);
    });
    QObject::connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void LakehouseAiWorkbenchPane::populateLanceTables(const quesail::LanceScanResult &result) {
    lanceTables_ = result.tables;
    if (lanceRootLabel_) {
        lanceRootLabel_->setText(result.rootPath);
        lanceRootLabel_->setToolTip(result.rootPath);
    }
    if (!lanceTable_) {
        return;
    }
    lanceTable_->setRowCount(int(lanceTables_.size()));
    for (int row = 0; row < int(lanceTables_.size()); ++row) {
        const auto &tbl = lanceTables_.at(row);
        auto *nameItem = new QTableWidgetItem(tbl.name);
        nameItem->setToolTip(tbl.path);
        lanceTable_->setItem(row, 0, nameItem);
        lanceTable_->setItem(row, 1, new QTableWidgetItem(QString::number(tbl.versionCount)));
        lanceTable_->setItem(row, 2, new QTableWidgetItem(QString::number(tbl.fragmentCount)));
        lanceTable_->setItem(row, 3, new QTableWidgetItem(QString::number(tbl.indexCount)));
        lanceTable_->setItem(row, 4, new QTableWidgetItem(formatByteSize(tbl.totalBytes)));
        const QString timeStr = tbl.modifiedAt.isValid()
            ? tbl.modifiedAt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))
            : QStringLiteral("-");
        lanceTable_->setItem(row, 5, new QTableWidgetItem(timeStr));
    }
    if (!lanceTables_.isEmpty()) {
        lanceTable_->selectRow(0);
    }
    updateLanceSnippetView();
    updateLanceActionStates();
}

int LakehouseAiWorkbenchPane::currentLanceTableIndex() const {
    if (!lanceTable_) {
        return -1;
    }
    const int row = lanceTable_->currentRow();
    if (row < 0 || row >= int(lanceTables_.size())) {
        return -1;
    }
    return row;
}

void LakehouseAiWorkbenchPane::updateLanceSnippetView() {
    if (!snippetViewer_) {
        return;
    }
    const int idx = currentLanceTableIndex();
    if (idx < 0) {
        snippetViewer_->clear();
        return;
    }
    const auto &tbl = lanceTables_.at(idx);
    const QString summary = quesail::trText(QStringLiteral(
                                "-- 表名: %1\n"
                                "-- 路径: %2\n"
                                "-- 最新 Manifest: %3\n"
                                "-- 版本: %4 | 分片: %5 | 索引: %6 | 大小: %7\n\n"))
                                .arg(tbl.name,
                                     tbl.path,
                                     tbl.latestManifest.isEmpty() ? QStringLiteral("-") : tbl.latestManifest)
                                .arg(tbl.versionCount)
                                .arg(tbl.fragmentCount)
                                .arg(tbl.indexCount)
                                .arg(formatByteSize(tbl.totalBytes));
    const QString text = summary +
                         quesail::buildLanceDbDuckDbSnippet(tbl) +
                         QStringLiteral("\n\n") +
                         quesail::buildLanceDbPythonSnippet(tbl);
    snippetViewer_->setPlainText(text);
}

void LakehouseAiWorkbenchPane::copySnippetToClipboard(bool pythonSnippet) {
    const int idx = currentLanceTableIndex();
    if (idx < 0) {
        return;
    }
    const auto &tbl = lanceTables_.at(idx);
    const QString code = pythonSnippet
        ? quesail::buildLanceDbPythonSnippet(tbl)
        : quesail::buildLanceDbDuckDbSnippet(tbl);
    if (QClipboard *cb = QApplication::clipboard()) {
        cb->setText(code);
    }
    setStatusMessage(pythonSnippet
                         ? quesail::trText(QStringLiteral("已复制 Python 代码片段"))
                         : quesail::trText(QStringLiteral("已复制 DuckDB SQL 片段")),
                     QStringLiteral("success"));
}

void LakehouseAiWorkbenchPane::updateLanceActionStates() {
    const bool hasSelection = currentLanceTableIndex() >= 0;
    if (copyDuckDbBtn_) {
        copyDuckDbBtn_->setEnabled(hasSelection);
    }
    if (copyPythonBtn_) {
        copyPythonBtn_->setEnabled(hasSelection);
    }
}

} // namespace quesail::ui
