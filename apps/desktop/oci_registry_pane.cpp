// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "oci_registry_pane.hpp"

#include "background_job.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QClipboard>
#include <QColor>
#include <QEvent>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>
#include <algorithm>
#include <cstdint>

namespace quesail::ui {
namespace {

constexpr int kMaxDisplayedTags = 5000;
constexpr int kMaxCatalogRepos = 500;
constexpr int kDigestRole = Qt::UserRole;

QFont ociMonospaceFont(QWidget *widget) {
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

void configureOciTable(QTableWidget *table) {
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setAlternatingRowColors(true);
    table->horizontalHeader()->setStretchLastSection(true);
    table->verticalHeader()->setVisible(false);
}

QString formatOciSize(qint64 bytes) {
    if (bytes <= 0) {
        return QStringLiteral("-");
    }
    const double b = double(bytes);
    if (bytes < 1024) {
        return QStringLiteral("%1 B").arg(bytes);
    }
    if (bytes < 1024 * 1024) {
        return QStringLiteral("%1 KB").arg(QString::number(b / 1024.0, 'f', 1));
    }
    if (bytes < 1024LL * 1024LL * 1024LL) {
        return QStringLiteral("%1 MB").arg(QString::number(b / (1024.0 * 1024.0), 'f', 2));
    }
    return QStringLiteral("%1 GB").arg(QString::number(b / (1024.0 * 1024.0 * 1024.0), 'f', 2));
}

QString shortDigest(const QString &digest) {
    if (digest.isEmpty()) {
        return QStringLiteral("-");
    }
    const int colon = digest.indexOf(QLatin1Char(':'));
    if (colon >= 0 && int(digest.size()) > colon + 13) {
        return digest.left(colon + 13);
    }
    return digest;
}

QString formatSummaryCount(const quesail::OciManifestSummary &summary) {
    if (summary.isIndex) {
        return quesail::trText(QStringLiteral("%1 平台")).arg(int(summary.platforms.size()));
    }
    return quesail::trText(QStringLiteral("%1 层")).arg(int(summary.layers.size()));
}

QString cacheKey(const QString &repo, const QString &tag) {
    return repo + QLatin1Char('\n') + tag;
}

template <typename Fn>
void runOciWorker(Fn &&work) {
    QThread *thread = createGuardedThread("oci-registry", std::forward<Fn>(work));
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void applyEditorThemePalette(QPlainTextEdit *edit) {
    if (!edit) {
        return;
    }
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    QPalette pal = edit->palette();
    const QColor bg(spec.editor.background);
    const QColor fg(spec.editor.foreground);
    const QColor selBg(spec.editor.selectionBg);
    const QColor selFg(spec.editor.selectionFg);
    if (bg.isValid()) {
        pal.setColor(QPalette::Base, bg);
    }
    if (fg.isValid()) {
        pal.setColor(QPalette::Text, fg);
    }
    if (selBg.isValid()) {
        pal.setColor(QPalette::Highlight, selBg);
    }
    if (selFg.isValid()) {
        pal.setColor(QPalette::HighlightedText, selFg);
    }
    edit->setPalette(pal);
    edit->setFont(ociMonospaceFont(edit));
}

void applyTableThemePalette(QTableWidget *table) {
    if (!table) {
        return;
    }
    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    QPalette pal = table->palette();
    const QColor bg(spec.colors.bgSurface);
    const QColor altBg(spec.colors.bgSubtle);
    const QColor fg(spec.colors.textPrimary);
    const QColor selBg(spec.colors.bgSelected);
    const QColor selFg(spec.colors.textSelected);
    if (bg.isValid()) {
        pal.setColor(QPalette::Base, bg);
    }
    if (altBg.isValid()) {
        pal.setColor(QPalette::AlternateBase, altBg);
    }
    if (fg.isValid()) {
        pal.setColor(QPalette::Text, fg);
    }
    if (selBg.isValid()) {
        pal.setColor(QPalette::Highlight, selBg);
    }
    if (selFg.isValid()) {
        pal.setColor(QPalette::HighlightedText, selFg);
    }
    table->setPalette(pal);
}

} // namespace

OciRegistryPane::~OciRegistryPane() = default;

OciRegistryPane::OciRegistryPane(const quesail::ConnectionProfile &profile, QWidget *parent)
    : QWidget(parent),
      profile_(profile) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(6);

    mainSplitter_ = new QSplitter(Qt::Horizontal, this);

    // Left sidebar: searchable repositories + refresh button.
    auto *leftPanel = new QWidget(mainSplitter_);
    auto *leftLayout = new QVBoxLayout(leftPanel);
    leftLayout->setContentsMargins(0, 0, 4, 0);
    leftLayout->setSpacing(6);

    auto *repoBar = new QHBoxLayout;
    repoBar->setSpacing(6);
    repoFilterInput_ = new TextInput(leftPanel);
    repoFilterInput_->setObjectName(QStringLiteral("ociRepoFilterInput"));
    repoFilterInput_->setClearButtonEnabled(true);
    repoFilterInput_->setPlaceholderText(quesail::trText(QStringLiteral("搜索仓库")));
    refreshReposBtn_ = new PushButton(quesail::trText(QStringLiteral("刷新仓库")), leftPanel);
    repoBar->addWidget(repoFilterInput_, 1);
    repoBar->addWidget(refreshReposBtn_);
    leftLayout->addLayout(repoBar);

    reposTable_ = new QTableWidget(0, 1, leftPanel);
    reposTable_->setObjectName(QStringLiteral("ociReposTable"));
    reposTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("仓库"))
    });
    configureOciTable(reposTable_);
    leftLayout->addWidget(reposTable_, 1);

    repoCountLabel_ = new QLabel(quesail::trText(QStringLiteral("共 0 个仓库")), leftPanel);
    repoCountLabel_->setFont(adjustedFont(repoCountLabel_->font(), -1.0));
    leftLayout->addWidget(repoCountLabel_);

    mainSplitter_->addWidget(leftPanel);

    // Right area: vertical splitter with tags table (top) and details tabs (bottom).
    rightSplitter_ = new QSplitter(Qt::Vertical, mainSplitter_);

    auto *rightTop = new QWidget(rightSplitter_);
    auto *rightTopLayout = new QVBoxLayout(rightTop);
    rightTopLayout->setContentsMargins(4, 0, 0, 4);
    rightTopLayout->setSpacing(6);

    auto *tagActionBar = new QHBoxLayout;
    tagActionBar->setSpacing(6);
    currentRepoLabel_ = new QLabel(quesail::trText(QStringLiteral("未选择仓库")), rightTop);
    currentRepoLabel_->setProperty("i18nSkip", true);
    QFont repoTitleFont = currentRepoLabel_->font();
    repoTitleFont.setBold(true);
    currentRepoLabel_->setFont(repoTitleFont);
    viewManifestBtn_ = new PushButton(quesail::trText(QStringLiteral("查看 Manifest")), rightTop);
    copyPullBtn_ = new PushButton(quesail::trText(QStringLiteral("复制 docker pull")), rightTop);
    deleteTagBtn_ = new PushButton(quesail::trText(QStringLiteral("删除 Tag")), rightTop);
    tagActionBar->addWidget(currentRepoLabel_, 1);
    tagActionBar->addWidget(viewManifestBtn_);
    tagActionBar->addWidget(copyPullBtn_);
    tagActionBar->addWidget(deleteTagBtn_);
    rightTopLayout->addLayout(tagActionBar);

    tagsTable_ = new QTableWidget(0, 4, rightTop);
    tagsTable_->setObjectName(QStringLiteral("ociTagsTable"));
    tagsTable_->setHorizontalHeaderLabels(QStringList{
        QStringLiteral("Tag"),
        QStringLiteral("Digest"),
        quesail::trText(QStringLiteral("大小")),
        quesail::trText(QStringLiteral("层数 / 平台"))
    });
    configureOciTable(tagsTable_);
    tagsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    tagsTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    tagsTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    tagsTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    rightTopLayout->addWidget(tagsTable_, 1);

    rightSplitter_->addWidget(rightTop);

    detailTabs_ = new QTabWidget(rightSplitter_);

    layersTable_ = new QTableWidget(0, 4, detailTabs_);
    layersTable_->setObjectName(QStringLiteral("ociLayersTable"));
    layersTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("序号")),
        QStringLiteral("Digest"),
        quesail::trText(QStringLiteral("媒体类型")),
        quesail::trText(QStringLiteral("大小"))
    });
    configureOciTable(layersTable_);
    detailTabs_->addTab(layersTable_, quesail::trText(QStringLiteral("镜像层与平台")));

    manifestJsonEdit_ = new QPlainTextEdit(detailTabs_);
    manifestJsonEdit_->setObjectName(QStringLiteral("ociManifestJsonEdit"));
    manifestJsonEdit_->setReadOnly(true);
    manifestJsonEdit_->setProperty("i18nSkip", true);
    detailTabs_->addTab(manifestJsonEdit_, QStringLiteral("Manifest JSON"));

    rightSplitter_->addWidget(detailTabs_);
    rightSplitter_->setStretchFactor(0, 3);
    rightSplitter_->setStretchFactor(1, 2);

    mainSplitter_->addWidget(rightSplitter_);
    mainSplitter_->setStretchFactor(0, 2);
    mainSplitter_->setStretchFactor(1, 5);

    root->addWidget(mainSplitter_, 1);

    statusLabel_ = new SingleLineStatusLabel(quesail::trText(QStringLiteral("就绪")), this);
    statusLabel_->setProperty("i18nSkip", true);
    root->addWidget(statusLabel_);

    connect(refreshReposBtn_, &PushButton::clicked, this, &OciRegistryPane::refreshRepositories);
    connect(repoFilterInput_, &TextInput::textChanged, this, [this] { applyRepoFilter(); });
    connect(reposTable_, &QTableWidget::currentCellChanged,
            this, [this](int currentRow, int, int, int) {
                if (currentRow < 0) {
                    return;
                }
                const QString repo = selectedRepository();
                if (!repo.isEmpty() && repo != currentRepo_) {
                    loadTagsForRepository(repo);
                }
            });
    connect(viewManifestBtn_, &PushButton::clicked, this, &OciRegistryPane::loadSelectedManifest);
    connect(copyPullBtn_, &PushButton::clicked, this, &OciRegistryPane::copySelectedDockerPull);
    connect(deleteTagBtn_, &PushButton::clicked, this, &OciRegistryPane::deleteSelectedTag);
    connect(tagsTable_, &QTableWidget::cellDoubleClicked, this, [this](int, int) {
        loadSelectedManifest();
    });

    bindThemeRefresh(this, [this] { applyThemeVisuals(); });
    applyThemeVisuals();
    refreshRepositories();
}

void OciRegistryPane::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)) {
        applyThemeVisuals();
    }
}

void OciRegistryPane::applyThemeVisuals() {
    applyEditorThemePalette(manifestJsonEdit_);
    applyTableThemePalette(reposTable_);
    applyTableThemePalette(tagsTable_);
    applyTableThemePalette(layersTable_);

    const quesail::ThemeSpec spec = quesail::activeThemeSpec();
    if (repoCountLabel_) {
        QPalette pal = repoCountLabel_->palette();
        const QColor muted(spec.colors.textMuted);
        if (muted.isValid()) {
            pal.setColor(QPalette::WindowText, muted);
        }
        repoCountLabel_->setPalette(pal);
    }
    if (currentRepoLabel_) {
        QPalette pal = currentRepoLabel_->palette();
        const QColor primary(spec.colors.textPrimary);
        if (primary.isValid()) {
            pal.setColor(QPalette::WindowText, primary);
        }
        currentRepoLabel_->setPalette(pal);
    }
}

void OciRegistryPane::setStatusMessage(const QString &message) {
    if (statusLabel_) {
        statusLabel_->setText(message);
    }
}

QString OciRegistryPane::selectedRepository() const {
    if (!reposTable_) {
        return {};
    }
    const int row = reposTable_->currentRow();
    if (row < 0) {
        return {};
    }
    const QTableWidgetItem *item = reposTable_->item(row, 0);
    return item ? item->text().trimmed() : QString{};
}

QString OciRegistryPane::selectedTag() const {
    if (!tagsTable_) {
        return {};
    }
    const int row = tagsTable_->currentRow();
    if (row < 0) {
        return {};
    }
    const QTableWidgetItem *item = tagsTable_->item(row, 0);
    return item ? item->text().trimmed() : QString{};
}

void OciRegistryPane::clearDetailViews() {
    if (layersTable_) {
        layersTable_->setRowCount(0);
    }
    if (manifestJsonEdit_) {
        manifestJsonEdit_->clear();
    }
}

void OciRegistryPane::applyRepoFilter() {
    const QString needle = repoFilterInput_ ? repoFilterInput_->text().trimmed().toLower() : QString{};
    QStringList filtered;
    for (int i = 0; i < int(allRepositories_.size()); ++i) {
        const QString &repo = allRepositories_.at(i);
        if (needle.isEmpty() || repo.toLower().contains(needle)) {
            filtered.append(repo);
        }
    }

    const QString prevSelected = currentRepo_;
    reposTable_->blockSignals(true);
    reposTable_->setRowCount(int(filtered.size()));
    int restoreRow = -1;
    for (int r = 0; r < int(filtered.size()); ++r) {
        const QString &repo = filtered.at(r);
        auto *item = new QTableWidgetItem(repo);
        item->setToolTip(repo);
        reposTable_->setItem(r, 0, item);
        if (!prevSelected.isEmpty() && repo == prevSelected) {
            restoreRow = r;
        }
    }
    if (restoreRow >= 0) {
        reposTable_->setCurrentCell(restoreRow, 0);
    }
    reposTable_->blockSignals(false);

    if (repoCountLabel_) {
        if (needle.isEmpty()) {
            repoCountLabel_->setText(
                quesail::trText(QStringLiteral("共 %1 个仓库")).arg(int(allRepositories_.size())));
        } else {
            repoCountLabel_->setText(
                quesail::trText(QStringLiteral("显示 %1 / %2 个仓库"))
                    .arg(int(filtered.size()))
                    .arg(int(allRepositories_.size())));
        }
    }
}

void OciRegistryPane::refreshRepositories() {
    const std::uint64_t gen = ++reposGen_;
    const quesail::ConnectionProfile profile = profile_;
    setStatusMessage(quesail::trText(QStringLiteral("正在读取仓库列表")));
    QPointer<OciRegistryPane> self(this);
    runOciWorker([self, profile, gen] {
        QString err;
        const QStringList repos = quesail::listOciRepositories(profile, kMaxCatalogRepos, &err);
        postToGui(self, [self, gen, repos, err] {
            if (!self || gen != self->reposGen_) {
                return;
            }
            if (!err.isEmpty()) {
                self->setStatusMessage(err);
                return;
            }
            self->allRepositories_ = repos;
            self->applyRepoFilter();
            self->setStatusMessage(
                quesail::trText(QStringLiteral("已加载 %1 个仓库")).arg(int(repos.size())));
            if (self->currentRepo_.isEmpty() && self->reposTable_->rowCount() > 0) {
                self->reposTable_->setCurrentCell(0, 0);
            }
        });
    });
}

void OciRegistryPane::loadTagsForRepository(const QString &repo) {
    currentRepo_ = repo;
    if (currentRepoLabel_) {
        currentRepoLabel_->setText(repo);
    }
    tagsTable_->setRowCount(0);
    clearDetailViews();

    const std::uint64_t gen = ++tagsGen_;
    const quesail::ConnectionProfile profile = profile_;
    setStatusMessage(quesail::trText(QStringLiteral("正在读取 %1 的 Tag 列表")).arg(repo));
    QPointer<OciRegistryPane> self(this);
    runOciWorker([self, profile, repo, gen] {
        QString err;
        const QStringList tags = quesail::listOciTags(profile, repo, &err);
        postToGui(self, [self, gen, repo, tags, err] {
            if (!self || gen != self->tagsGen_ || self->currentRepo_ != repo) {
                return;
            }
            if (!err.isEmpty()) {
                self->setStatusMessage(err);
                return;
            }
            const int count = std::min(int(tags.size()), kMaxDisplayedTags);
            self->tagsTable_->setRowCount(count);
            for (int r = 0; r < count; ++r) {
                const QString &tag = tags.at(r);
                auto *tagItem = new QTableWidgetItem(tag);
                auto *digestItem = new QTableWidgetItem(QStringLiteral("-"));
                auto *sizeItem = new QTableWidgetItem(QStringLiteral("-"));
                auto *countItem = new QTableWidgetItem(QStringLiteral("-"));

                const auto cachedIt = self->manifestCache_.constFind(cacheKey(repo, tag));
                if (cachedIt != self->manifestCache_.constEnd()) {
                    const auto &summary = cachedIt.value();
                    digestItem->setText(shortDigest(summary.digest));
                    digestItem->setData(kDigestRole, summary.digest);
                    digestItem->setToolTip(summary.digest);
                    sizeItem->setText(formatOciSize(summary.totalSizeBytes));
                    countItem->setText(formatSummaryCount(summary));
                }

                self->tagsTable_->setItem(r, 0, tagItem);
                self->tagsTable_->setItem(r, 1, digestItem);
                self->tagsTable_->setItem(r, 2, sizeItem);
                self->tagsTable_->setItem(r, 3, countItem);
            }
            if (int(tags.size()) > count) {
                self->setStatusMessage(
                    quesail::trText(QStringLiteral("已显示前 %1 / %2 个 Tag"))
                        .arg(count)
                        .arg(int(tags.size())));
            } else {
                self->setStatusMessage(
                    quesail::trText(QStringLiteral("已加载 %1 的 %2 个 Tag"))
                        .arg(repo)
                        .arg(count));
            }
        });
    });
}

void OciRegistryPane::loadSelectedManifest() {
    const QString repo = currentRepo_;
    const QString tag = selectedTag();
    if (repo.isEmpty() || tag.isEmpty()) {
        setStatusMessage(quesail::trText(QStringLiteral("请先选择一个 Tag")));
        return;
    }

    const std::uint64_t gen = ++manifestGen_;
    const quesail::ConnectionProfile profile = profile_;
    setStatusMessage(
        quesail::trText(QStringLiteral("正在读取 Manifest：%1:%2")).arg(repo, tag));
    QPointer<OciRegistryPane> self(this);
    runOciWorker([self, profile, repo, tag, gen] {
        QString err;
        const quesail::OciManifestSummary summary =
            quesail::fetchOciManifest(profile, repo, tag, &err);
        postToGui(self, [self, gen, repo, tag, summary, err] {
            if (!self || gen != self->manifestGen_) {
                return;
            }
            if (!err.isEmpty()) {
                self->setStatusMessage(err);
                return;
            }
            self->manifestCache_.insert(cacheKey(repo, tag), summary);
            self->updateTagRowSummary(repo, tag, summary);
            self->renderManifestSummary(repo, tag, summary);
            self->setStatusMessage(
                quesail::trText(QStringLiteral("已加载 Manifest：%1:%2")).arg(repo, tag));
        });
    });
}

void OciRegistryPane::updateTagRowSummary(const QString &repo,
                                          const QString &tag,
                                          const quesail::OciManifestSummary &summary) {
    if (repo != currentRepo_ || !tagsTable_) {
        return;
    }
    for (int r = 0; r < tagsTable_->rowCount(); ++r) {
        const QTableWidgetItem *tagItem = tagsTable_->item(r, 0);
        if (!tagItem || tagItem->text() != tag) {
            continue;
        }
        auto *digestItem = tagsTable_->item(r, 1);
        if (!digestItem) {
            digestItem = new QTableWidgetItem;
            tagsTable_->setItem(r, 1, digestItem);
        }
        digestItem->setText(shortDigest(summary.digest));
        digestItem->setData(kDigestRole, summary.digest);
        digestItem->setToolTip(summary.digest);

        auto *sizeItem = tagsTable_->item(r, 2);
        if (!sizeItem) {
            sizeItem = new QTableWidgetItem;
            tagsTable_->setItem(r, 2, sizeItem);
        }
        sizeItem->setText(formatOciSize(summary.totalSizeBytes));

        auto *countItem = tagsTable_->item(r, 3);
        if (!countItem) {
            countItem = new QTableWidgetItem;
            tagsTable_->setItem(r, 3, countItem);
        }
        countItem->setText(formatSummaryCount(summary));
        break;
    }
}

void OciRegistryPane::renderManifestSummary(const QString &repo,
                                            const QString &tag,
                                            const quesail::OciManifestSummary &summary) {
    Q_UNUSED(repo);
    Q_UNUSED(tag);
    if (summary.isIndex) {
        layersTable_->setHorizontalHeaderLabels(QStringList{
            QStringLiteral("OS / Arch"),
            quesail::trText(QStringLiteral("变体")),
            QStringLiteral("Digest"),
            quesail::trText(QStringLiteral("大小"))
        });
        layersTable_->setRowCount(int(summary.platforms.size()));
        for (int r = 0; r < int(summary.platforms.size()); ++r) {
            const auto &p = summary.platforms.at(r);
            const QString osArch = p.os + QLatin1Char('/') + p.architecture;
            auto *digestItem = new QTableWidgetItem(p.digest);
            digestItem->setToolTip(p.digest);
            layersTable_->setItem(r, 0, new QTableWidgetItem(osArch));
            layersTable_->setItem(r, 1, new QTableWidgetItem(p.variant.isEmpty() ? QStringLiteral("-") : p.variant));
            layersTable_->setItem(r, 2, digestItem);
            layersTable_->setItem(r, 3, new QTableWidgetItem(formatOciSize(p.sizeBytes)));
        }
    } else {
        layersTable_->setHorizontalHeaderLabels(QStringList{
            quesail::trText(QStringLiteral("序号")),
            QStringLiteral("Digest"),
            quesail::trText(QStringLiteral("媒体类型")),
            quesail::trText(QStringLiteral("大小"))
        });
        layersTable_->setRowCount(int(summary.layers.size()));
        for (int r = 0; r < int(summary.layers.size()); ++r) {
            const auto &l = summary.layers.at(r);
            auto *digestItem = new QTableWidgetItem(l.digest);
            digestItem->setToolTip(l.digest);
            auto *mediaItem = new QTableWidgetItem(l.mediaType);
            mediaItem->setToolTip(l.mediaType);
            layersTable_->setItem(r, 0, new QTableWidgetItem(QString::number(r + 1)));
            layersTable_->setItem(r, 1, digestItem);
            layersTable_->setItem(r, 2, mediaItem);
            layersTable_->setItem(r, 3, new QTableWidgetItem(formatOciSize(l.sizeBytes)));
        }
    }
    layersTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    layersTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    layersTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    layersTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);

    if (manifestJsonEdit_) {
        manifestJsonEdit_->setPlainText(summary.prettyJson);
    }
}

void OciRegistryPane::copySelectedDockerPull() {
    const QString repo = currentRepo_;
    const QString tag = selectedTag();
    if (repo.isEmpty() || tag.isEmpty()) {
        setStatusMessage(quesail::trText(QStringLiteral("请先选择一个 Tag")));
        return;
    }
    const QString cmd = quesail::buildDockerPullCommand(profile_, repo, tag);
    if (QClipboard *clipboard = QGuiApplication::clipboard()) {
        clipboard->setText(cmd);
    }
    setStatusMessage(quesail::trText(QStringLiteral("已复制：%1")).arg(cmd));
}

void OciRegistryPane::deleteSelectedTag() {
    const QString repo = currentRepo_;
    const QString tag = selectedTag();
    if (repo.isEmpty() || tag.isEmpty()) {
        setStatusMessage(quesail::trText(QStringLiteral("请先选择一个 Tag")));
        return;
    }

    const int row = tagsTable_->currentRow();
    QString digest;
    if (row >= 0) {
        if (const QTableWidgetItem *digestItem = tagsTable_->item(row, 1)) {
            digest = digestItem->data(kDigestRole).toString().trimmed();
        }
    }
    if (digest.isEmpty()) {
        const auto cachedIt = manifestCache_.constFind(cacheKey(repo, tag));
        if (cachedIt != manifestCache_.constEnd()) {
            digest = cachedIt.value().digest.trimmed();
        }
    }

    if (!digest.isEmpty()) {
        confirmAndDeleteDigest(repo, tag, digest);
        return;
    }

    const quesail::ConnectionProfile profile = profile_;
    setStatusMessage(
        quesail::trText(QStringLiteral("正在获取 %1:%2 的 Digest")).arg(repo, tag));
    QPointer<OciRegistryPane> self(this);
    runOciWorker([self, profile, repo, tag] {
        QString err;
        const quesail::OciManifestSummary summary =
            quesail::fetchOciManifest(profile, repo, tag, &err);
        postToGui(self, [self, repo, tag, summary, err] {
            if (!self) {
                return;
            }
            if (!err.isEmpty()) {
                self->setStatusMessage(err);
                return;
            }
            self->manifestCache_.insert(cacheKey(repo, tag), summary);
            self->updateTagRowSummary(repo, tag, summary);
            if (summary.digest.isEmpty()) {
                self->setStatusMessage(
                    quesail::trText(QStringLiteral("响应缺少 Docker-Content-Digest，无法安全删除")));
                return;
            }
            self->confirmAndDeleteDigest(repo, tag, summary.digest);
        });
    });
}

void OciRegistryPane::confirmAndDeleteDigest(const QString &repo,
                                             const QString &tag,
                                             const QString &digest) {
    const auto answer = QMessageBox::question(
        this,
        quesail::trText(QStringLiteral("删除 Tag")),
        quesail::trText(QStringLiteral("确定删除 %1:%2（%3）吗？此操作将按 Digest 删除 Registry Manifest。"))
            .arg(repo, tag, shortDigest(digest)),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (answer != QMessageBox::Yes) {
        return;
    }

    const quesail::ConnectionProfile profile = profile_;
    setStatusMessage(quesail::trText(QStringLiteral("正在删除 Manifest：%1")).arg(shortDigest(digest)));
    QPointer<OciRegistryPane> self(this);
    runOciWorker([self, profile, repo, tag, digest] {
        const quesail::OciOpResult res = quesail::deleteOciManifest(profile, repo, digest);
        postToGui(self, [self, repo, tag, res] {
            if (!self) {
                return;
            }
            if (!res.ok) {
                self->setStatusMessage(res.error);
                return;
            }
            self->manifestCache_.remove(cacheKey(repo, tag));
            self->setStatusMessage(res.message);
            if (self->currentRepo_ == repo) {
                self->loadTagsForRepository(repo);
            }
        });
    });
}

} // namespace quesail::ui
