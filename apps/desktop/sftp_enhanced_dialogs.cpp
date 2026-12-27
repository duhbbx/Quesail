// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sftp_enhanced_dialogs.hpp"

#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QLocale>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QTextBrowser>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

QFont fixedUiFont(int deltaPx = 0) {
    QFontDatabase db;
    QFont f = db.systemFont(QFontDatabase::FixedFont);
    if (deltaPx != 0)
        f = adjustedFont(f, deltaPx, 9.0);
    return f;
}

QString formatByteSize(qint64 bytes) {
    if (bytes < 0)
        return QStringLiteral("-");
    return QLocale().formattedDataSize(bytes);
}

QString previewKindLabel(SftpPreviewKind kind) {
    switch (kind) {
    case SftpPreviewKind::Image:
        return trText(QStringLiteral("图片"));
    case SftpPreviewKind::Markdown:
        return trText(QStringLiteral("Markdown"));
    case SftpPreviewKind::Json:
        return trText(QStringLiteral("JSON"));
    case SftpPreviewKind::Binary:
        return trText(QStringLiteral("二进制十六进制"));
    case SftpPreviewKind::Text:
        break;
    }
    return trText(QStringLiteral("文本"));
}

QColor actionColor(SftpSyncAction action, const ThemeColorTokens &c) {
    switch (action) {
    case SftpSyncAction::Upload:
        return QColor(c.accent);
    case SftpSyncAction::Download:
        return QColor(c.success);
    case SftpSyncAction::DeleteRemote:
    case SftpSyncAction::DeleteLocal:
        return QColor(c.danger);
    case SftpSyncAction::Skip:
        break;
    }
    return QColor(c.textMuted);
}

} // namespace

// --- SftpSyncDialog ---

SftpSyncDialog::SftpSyncDialog(const QString &localDir,
                               const QString &remoteDir,
                               const QVector<SftpSyncFileEntry> &localEntries,
                               const QVector<SftpSyncFileEntry> &remoteEntries,
                               ExecuteCallback onExecute,
                               QWidget *parent)
    : Dialog(parent),
      localDir_(localDir),
      remoteDir_(remoteDir),
      localEntries_(localEntries),
      remoteEntries_(remoteEntries),
      onExecute_(std::move(onExecute)) {
    setObjectName(QStringLiteral("sftpSyncDialog"));
    setWindowTitle(trText(QStringLiteral("SFTP 目录同步对比")));
    resize(820, 520);

    auto *root = new QVBoxLayout(this);
    root->setSpacing(6);

    auto *endpointsLabel = new QLabel(this);
    endpointsLabel->setObjectName(QStringLiteral("sftpSyncEndpoints"));
    endpointsLabel->setProperty("i18nSkip", true);
    endpointsLabel->setTextFormat(Qt::PlainText);
    endpointsLabel->setWordWrap(true);
    endpointsLabel->setText(QStringLiteral("%1  ↔  %2").arg(localDir_, remoteDir_));
    root->addWidget(endpointsLabel);

    auto *controls = new QHBoxLayout;
    controls->setSpacing(6);

    controls->addWidget(new QLabel(trText(QStringLiteral("方向")), this));
    directionSelect_ = new Select(this);
    directionSelect_->setObjectName(QStringLiteral("sftpSyncDirectionSelect"));
    directionSelect_->addItem(trText(QStringLiteral("本地到远端")), int(SftpSyncDirection::LocalToRemote));
    directionSelect_->addItem(trText(QStringLiteral("远端到本地")), int(SftpSyncDirection::RemoteToLocal));
    directionSelect_->addItem(trText(QStringLiteral("双向同步")), int(SftpSyncDirection::Bidirectional));
    controls->addWidget(directionSelect_);

    controls->addWidget(new QLabel(trText(QStringLiteral("模式")), this));
    modeSelect_ = new Select(this);
    modeSelect_->setObjectName(QStringLiteral("sftpSyncModeSelect"));
    modeSelect_->addItem(trText(QStringLiteral("增量同步")), 0);
    modeSelect_->addItem(trText(QStringLiteral("镜像同步")), 1);
    modeSelect_->addItem(trText(QStringLiteral("仅新增")), 2);
    controls->addWidget(modeSelect_);

    controls->addWidget(new QLabel(trText(QStringLiteral("排除")), this));
    excludeInput_ = new TextInput(this);
    excludeInput_->setObjectName(QStringLiteral("sftpSyncExcludeInput"));
    excludeInput_->setPlaceholderText(QStringLiteral("*.log, .git, node_modules"));
    controls->addWidget(excludeInput_, 1);

    auto *recompareBtn = new Button(trText(QStringLiteral("重新比对")),
                                    QStringLiteral("sftpSyncRecompare"),
                                    QuickActionIcon::Refresh, this);
    controls->addWidget(recompareBtn);
    root->addLayout(controls);

    diffTree_ = new QTreeWidget(this);
    diffTree_->setObjectName(QStringLiteral("sftpSyncDiffTree"));
    diffTree_->setHeaderLabels(QStringList{
        trText(QStringLiteral("相对路径")),
        trText(QStringLiteral("操作")),
        trText(QStringLiteral("本地大小")),
        trText(QStringLiteral("远端大小")),
        trText(QStringLiteral("原因"))
    });
    diffTree_->setRootIsDecorated(false);
    diffTree_->setUniformRowHeights(true);
    diffTree_->setAlternatingRowColors(true);
    diffTree_->header()->setStretchLastSection(true);
    diffTree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    diffTree_->header()->resizeSection(1, 90);
    diffTree_->header()->resizeSection(2, 95);
    diffTree_->header()->resizeSection(3, 95);
    root->addWidget(diffTree_, 1);

    auto *footer = new QHBoxLayout;
    auto *selectAllBtn = new Button(trText(QStringLiteral("全选")),
                                    QStringLiteral("sftpSyncSelectAll"),
                                    QuickActionIcon::SelectAll, this);
    auto *selectNoneBtn = new Button(trText(QStringLiteral("取消全选")),
                                     QStringLiteral("sftpSyncSelectNone"),
                                     QuickActionIcon::Disable, this);
    footer->addWidget(selectAllBtn);
    footer->addWidget(selectNoneBtn);

    summaryLabel_ = new QLabel(this);
    summaryLabel_->setObjectName(QStringLiteral("sftpSyncSummary"));
    summaryLabel_->setTextFormat(Qt::PlainText);
    footer->addWidget(summaryLabel_, 1);

    executeBtn_ = new Button(trText(QStringLiteral("执行同步")),
                             QStringLiteral("sftpSyncExecute"),
                             QuickActionIcon::Run, this);
    auto *closeBtn = new Button(trText(QStringLiteral("关闭")),
                                QStringLiteral("sftpSyncClose"),
                                QuickActionIcon::Close, this);
    footer->addWidget(executeBtn_);
    footer->addWidget(closeBtn);
    root->addLayout(footer);

    connect(directionSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { recomputeDiff(); });
    connect(modeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] { recomputeDiff(); });
    connect(recompareBtn, &QToolButton::clicked, this, [this] { recomputeDiff(); });
    connect(excludeInput_, &QLineEdit::returnPressed, this, [this] { recomputeDiff(); });
    connect(selectAllBtn, &QToolButton::clicked, this, [this] {
        const QSignalBlocker block(diffTree_);
        for (int i = 0; i < diffTree_->topLevelItemCount(); ++i) {
            auto *it = diffTree_->topLevelItem(i);
            if (it->data(0, Qt::UserRole + 1).toInt() != int(SftpSyncAction::Skip))
                it->setCheckState(0, Qt::Checked);
        }
        updateSummary();
    });
    connect(selectNoneBtn, &QToolButton::clicked, this, [this] {
        const QSignalBlocker block(diffTree_);
        for (int i = 0; i < diffTree_->topLevelItemCount(); ++i)
            diffTree_->topLevelItem(i)->setCheckState(0, Qt::Unchecked);
        updateSummary();
    });
    connect(diffTree_, &QTreeWidget::itemChanged, this, [this] { updateSummary(); });
    connect(executeBtn_, &QToolButton::clicked, this, [this] {
        if (onExecute_)
            onExecute_(selectedItems(), currentDirection());
        accept();
    });
    connect(closeBtn, &QToolButton::clicked, this, &QDialog::reject);

    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
    recomputeDiff();
}

void SftpSyncDialog::setEntries(const QVector<SftpSyncFileEntry> &localEntries,
                                const QVector<SftpSyncFileEntry> &remoteEntries) {
    localEntries_ = localEntries;
    remoteEntries_ = remoteEntries;
    recomputeDiff();
}

SftpSyncDirection SftpSyncDialog::currentDirection() const {
    return static_cast<SftpSyncDirection>(directionSelect_->currentData().toInt());
}

bool SftpSyncDialog::isMirrorMode() const {
    return modeSelect_->currentData().toInt() == 1;
}

bool SftpSyncDialog::isAddOnlyMode() const {
    return modeSelect_->currentData().toInt() == 2;
}

QStringList SftpSyncDialog::excludeGlobs() const {
    const QStringList raw = excludeInput_->text().split(QLatin1Char(','), Qt::SkipEmptyParts);
    QStringList result;
    for (const QString &part : raw) {
        const QString trimmed = part.trimmed();
        if (!trimmed.isEmpty())
            result.append(trimmed);
    }
    return result;
}

void SftpSyncDialog::recomputeDiff() {
    items_ = computeSftpSyncDiff(localEntries_, remoteEntries_, currentDirection(),
                                 isMirrorMode(), excludeGlobs(), 2, isAddOnlyMode());
    populateTable();
    updateSummary();
}

void SftpSyncDialog::populateTable() {
    const QSignalBlocker block(diffTree_);
    diffTree_->clear();
    const auto &c = quesail::activeThemeSpec().colors;
    for (int i = 0; i < int(items_.size()); ++i) {
        const auto &item = items_.at(i);
        auto *row = new QTreeWidgetItem(diffTree_);
        row->setText(0, item.relativePath);
        row->setData(0, Qt::UserRole, i);
        row->setData(0, Qt::UserRole + 1, int(item.action));
        row->setText(1, sftpSyncActionLabel(item.action));
        row->setForeground(1, QBrush(actionColor(item.action, c)));
        row->setText(2, item.localSize >= 0 ? formatByteSize(item.localSize) : QStringLiteral("-"));
        row->setText(3, item.remoteSize >= 0 ? formatByteSize(item.remoteSize) : QStringLiteral("-"));
        row->setText(4, item.reason);
        row->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
        row->setTextAlignment(3, Qt::AlignRight | Qt::AlignVCenter);
        row->setFlags(row->flags() | Qt::ItemIsUserCheckable);
        row->setCheckState(0, item.action == SftpSyncAction::Skip ? Qt::Unchecked : Qt::Checked);
    }
}

QVector<SftpSyncItem> SftpSyncDialog::selectedItems() const {
    QVector<SftpSyncItem> out;
    for (int i = 0; i < diffTree_->topLevelItemCount(); ++i) {
        const auto *row = diffTree_->topLevelItem(i);
        if (row->checkState(0) != Qt::Checked)
            continue;
        const int idx = row->data(0, Qt::UserRole).toInt();
        if (idx >= 0 && idx < int(items_.size()))
            out.append(items_.at(idx));
    }
    return out;
}

void SftpSyncDialog::updateSummary() {
    const int selectedCount = int(selectedItems().size());
    int uploads = 0;
    int downloads = 0;
    int deletes = 0;
    for (const auto &it : items_) {
        if (it.action == SftpSyncAction::Upload)
            ++uploads;
        else if (it.action == SftpSyncAction::Download)
            ++downloads;
        else if (it.action == SftpSyncAction::DeleteRemote || it.action == SftpSyncAction::DeleteLocal)
            ++deletes;
    }
    summaryLabel_->setText(
        trText(QStringLiteral("共 %1 项（上传 %2 · 下载 %3 · 删除 %4）· 已选 %5 项"))
            .arg(int(items_.size()))
            .arg(uploads)
            .arg(downloads)
            .arg(deletes)
            .arg(selectedCount));
    if (executeBtn_)
        executeBtn_->setEnabled(selectedCount > 0 && bool(onExecute_));
}

void SftpSyncDialog::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    const auto &c = quesail::activeThemeSpec().colors;
    for (int i = 0; i < diffTree_->topLevelItemCount(); ++i) {
        auto *row = diffTree_->topLevelItem(i);
        const auto action = static_cast<SftpSyncAction>(row->data(0, Qt::UserRole + 1).toInt());
        row->setForeground(1, QBrush(actionColor(action, c)));
    }
}

// --- SftpPreviewDialog ---

SftpPreviewDialog::SftpPreviewDialog(const QString &remotePath,
                                     const QByteArray &data,
                                     SaveCallback onSave,
                                     QWidget *parent)
    : Dialog(parent),
      remotePath_(remotePath),
      onSave_(std::move(onSave)) {
    setObjectName(QStringLiteral("sftpPreviewDialog"));
    const QString baseName = QFileInfo(remotePath_).fileName();
    setWindowTitle(trText(QStringLiteral("文件预览 · %1")).arg(baseName.isEmpty() ? remotePath_ : baseName));
    resize(780, 560);

    auto *root = new QVBoxLayout(this);
    root->setSpacing(6);

    auto *header = new QHBoxLayout;
    auto *pathLabel = new QLabel(remotePath_, this);
    pathLabel->setObjectName(QStringLiteral("sftpPreviewPath"));
    pathLabel->setProperty("i18nSkip", true);
    pathLabel->setTextFormat(Qt::PlainText);
    pathLabel->setWordWrap(true);
    header->addWidget(pathLabel, 1);

    kindBadge_ = new QLabel(this);
    kindBadge_->setObjectName(QStringLiteral("sftpPreviewKindBadge"));
    kindBadge_->setTextFormat(Qt::PlainText);
    header->addWidget(kindBadge_);

    metaLabel_ = new QLabel(formatByteSize(data.size()), this);
    metaLabel_->setObjectName(QStringLiteral("sftpPreviewMeta"));
    metaLabel_->setTextFormat(Qt::PlainText);
    header->addWidget(metaLabel_);
    root->addLayout(header);

    stack_ = new QStackedWidget(this);
    stack_->setObjectName(QStringLiteral("sftpPreviewStack"));

    imageScroll_ = new QScrollArea(stack_);
    imageScroll_->setAlignment(Qt::AlignCenter);
    imageLabel_ = new QLabel(imageScroll_);
    imageLabel_->setProperty("i18nSkip", true);
    imageLabel_->setAlignment(Qt::AlignCenter);
    imageScroll_->setWidget(imageLabel_);
    imageScroll_->setWidgetResizable(true);
    stack_->addWidget(imageScroll_);

    markdownView_ = new QTextBrowser(stack_);
    markdownView_->setObjectName(QStringLiteral("sftpPreviewMarkdown"));
    markdownView_->setProperty("i18nSkip", true);
    markdownView_->setOpenExternalLinks(false);
    stack_->addWidget(markdownView_);

    textEditor_ = new MultiLineInput(stack_);
    textEditor_->setObjectName(QStringLiteral("sftpPreviewEditor"));
    textEditor_->setProperty("i18nSkip", true);
    textEditor_->setFont(fixedUiFont(0));
    stack_->addWidget(textEditor_);

    root->addWidget(stack_, 1);

    auto *footer = new QHBoxLayout;
    toggleMdBtn_ = new Button(trText(QStringLiteral("切换源码")),
                              QStringLiteral("sftpPreviewToggleMd"),
                              QuickActionIcon::Edit, this);
    formatJsonBtn_ = new Button(trText(QStringLiteral("格式化 JSON")),
                                QStringLiteral("sftpPreviewFormatJson"),
                                QuickActionIcon::Format, this);
    footer->addWidget(toggleMdBtn_);
    footer->addWidget(formatJsonBtn_);
    footer->addStretch();

    saveBtn_ = new Button(trText(QStringLiteral("保存编辑")),
                          QStringLiteral("sftpPreviewSave"),
                          QuickActionIcon::Save, this);
    auto *closeBtn = new Button(trText(QStringLiteral("关闭")),
                                QStringLiteral("sftpPreviewClose"),
                                QuickActionIcon::Close, this);
    footer->addWidget(saveBtn_);
    footer->addWidget(closeBtn);
    root->addLayout(footer);

    connect(toggleMdBtn_, &QToolButton::clicked, this, [this] { toggleMarkdownMode(); });
    connect(formatJsonBtn_, &QToolButton::clicked, this, [this] { formatJsonText(); });
    connect(saveBtn_, &QToolButton::clicked, this, [this] {
        if (onSave_)
            onSave_(textEditor_->toPlainText().toUtf8());
        accept();
    });
    connect(closeBtn, &QToolButton::clicked, this, &QDialog::reject);

    buildContent(data);
    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
}

void SftpPreviewDialog::buildContent(const QByteArray &data) {
    kind_ = detectSftpPreviewKind(QFileInfo(remotePath_).fileName(), data);
    kindBadge_->setText(previewKindLabel(kind_));

    const bool isEditableText = (kind_ == SftpPreviewKind::Text ||
                                 kind_ == SftpPreviewKind::Json ||
                                 kind_ == SftpPreviewKind::Markdown);
    toggleMdBtn_->setVisible(kind_ == SftpPreviewKind::Markdown);
    formatJsonBtn_->setVisible(kind_ == SftpPreviewKind::Json);
    saveBtn_->setVisible(isEditableText && bool(onSave_));

    if (kind_ == SftpPreviewKind::Image) {
        QPixmap px;
        if (px.loadFromData(data)) {
            const QSize maxSize(720, 460);
            imageLabel_->setPixmap(px.width() > maxSize.width() || px.height() > maxSize.height()
                                       ? px.scaled(maxSize, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                                       : px);
            metaLabel_->setText(trText(QStringLiteral("%1 · %2×%3"))
                                    .arg(formatByteSize(data.size()))
                                    .arg(px.width())
                                    .arg(px.height()));
            stack_->setCurrentWidget(imageScroll_);
            return;
        }
        kind_ = SftpPreviewKind::Binary;
        kindBadge_->setText(previewKindLabel(kind_));
    }

    if (kind_ == SftpPreviewKind::Binary) {
        bool truncated = false;
        const QString hex = formatSftpHexDump(data, 64 * 1024, &truncated);
        textEditor_->setReadOnly(true);
        textEditor_->setPlainText(hex.isEmpty() ? trText(QStringLiteral("（空文件）")) : hex);
        if (truncated)
            metaLabel_->setText(trText(QStringLiteral("%1（仅预览前 64 KiB）")).arg(formatByteSize(data.size())));
        stack_->setCurrentWidget(textEditor_);
        return;
    }

    rawText_ = QString::fromUtf8(data);
    textEditor_->setReadOnly(!bool(onSave_));
    if (kind_ == SftpPreviewKind::Markdown) {
        markdownView_->setMarkdown(rawText_);
        textEditor_->setPlainText(rawText_);
        markdownSourceMode_ = false;
        stack_->setCurrentWidget(markdownView_);
    } else if (kind_ == SftpPreviewKind::Json) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(data, &err);
        textEditor_->setPlainText(err.error == QJsonParseError::NoError
                                      ? QString::fromUtf8(doc.toJson(QJsonDocument::Indented))
                                      : rawText_);
        stack_->setCurrentWidget(textEditor_);
    } else {
        textEditor_->setPlainText(rawText_);
        stack_->setCurrentWidget(textEditor_);
    }
}

QString SftpPreviewDialog::displayedText() const {
    if (stack_->currentWidget() == markdownView_)
        return markdownView_->toPlainText();
    return textEditor_->toPlainText();
}

void SftpPreviewDialog::toggleMarkdownMode() {
    if (kind_ != SftpPreviewKind::Markdown)
        return;
    markdownSourceMode_ = !markdownSourceMode_;
    if (markdownSourceMode_) {
        stack_->setCurrentWidget(textEditor_);
        toggleMdBtn_->setText(trText(QStringLiteral("渲染预览")));
    } else {
        markdownView_->setMarkdown(textEditor_->toPlainText());
        stack_->setCurrentWidget(markdownView_);
        toggleMdBtn_->setText(trText(QStringLiteral("切换源码")));
    }
}

void SftpPreviewDialog::formatJsonText() {
    if (kind_ != SftpPreviewKind::Json)
        return;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(textEditor_->toPlainText().toUtf8(), &err);
    if (err.error == QJsonParseError::NoError)
        textEditor_->setPlainText(QString::fromUtf8(doc.toJson(QJsonDocument::Indented)));
}

void SftpPreviewDialog::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    const auto &c = quesail::activeThemeSpec().colors;
    kindBadge_->setStyleSheet(
        QStringLiteral("background:%1;color:%2;border-radius:4px;padding:2px 6px;")
            .arg(c.accentSoft, c.accent));
    metaLabel_->setStyleSheet(QStringLiteral("color:%1;").arg(c.textMuted));
}

// --- SftpChmodDialog ---

SftpChmodDialog::SftpChmodDialog(const QStringList &remotePaths,
                                 int initialMode,
                                 const QString &initialOwner,
                                 const QString &initialGroup,
                                 QWidget *parent)
    : Dialog(parent),
      remotePaths_(remotePaths) {
    setObjectName(QStringLiteral("sftpChmodDialog"));
    setWindowTitle(trText(QStringLiteral("远程权限与属主设置")));
    resize(520, 380);

    auto *root = new QVBoxLayout(this);
    root->setSpacing(8);

    auto *pathLabel = new QLabel(remotePaths_.join(QLatin1Char('\n')), this);
    pathLabel->setObjectName(QStringLiteral("sftpChmodPaths"));
    pathLabel->setProperty("i18nSkip", true);
    pathLabel->setTextFormat(Qt::PlainText);
    pathLabel->setWordWrap(true);
    root->addWidget(pathLabel);

    auto *grid = new QGridLayout;
    const QStringList roles = QStringList{
        trText(QStringLiteral("属主")),
        trText(QStringLiteral("属组")),
        trText(QStringLiteral("其他用户"))
    };
    const QStringList perms = QStringList{
        trText(QStringLiteral("读取 (r)")),
        trText(QStringLiteral("写入 (w)")),
        trText(QStringLiteral("执行 (x)"))
    };

    const SftpChmodSpec init = buildOctalModeFromInt(initialMode);
    const bool initMatrix[3][3] = {
        {init.ownerRead, init.ownerWrite, init.ownerExec},
        {init.groupRead, init.groupWrite, init.groupExec},
        {init.otherRead, init.otherWrite, init.otherExec}
    };

    for (int col = 0; col < 3; ++col)
        grid->addWidget(new QLabel(perms.at(col), this), 0, col + 1);
    for (int row = 0; row < 3; ++row) {
        grid->addWidget(new QLabel(roles.at(row), this), row + 1, 0);
        for (int col = 0; col < 3; ++col) {
            auto *box = new CheckBox(this);
            box->setObjectName(QStringLiteral("sftpChmod_%1_%2").arg(row).arg(col));
            box->setAccessibleName(QStringLiteral("%1 %2").arg(roles.at(row), perms.at(col)));
            box->setChecked(initMatrix[row][col]);
            boxes_[row][col] = box;
            grid->addWidget(box, row + 1, col + 1);
            connect(box, &QCheckBox::toggled, this, [this] { refreshPreview(); });
        }
    }
    root->addLayout(grid);

    auto *metaRow = new QHBoxLayout;
    octalLabel_ = new QLabel(this);
    octalLabel_->setObjectName(QStringLiteral("sftpChmodOctalPreview"));
    octalLabel_->setTextFormat(Qt::PlainText);
    octalLabel_->setFont(fixedUiFont(1));
    metaRow->addWidget(octalLabel_);
    metaRow->addStretch();
    recursiveBox_ = new CheckBox(trText(QStringLiteral("递归应用 (-R)")), this);
    recursiveBox_->setObjectName(QStringLiteral("sftpChmodRecursive"));
    metaRow->addWidget(recursiveBox_);
    root->addLayout(metaRow);

    auto *chownForm = new QFormLayout;
    ownerInput_ = new TextInput(this);
    ownerInput_->setObjectName(QStringLiteral("sftpChownOwner"));
    ownerInput_->setPlaceholderText(trText(QStringLiteral("留空则不修改属主")));
    ownerInput_->setText(initialOwner);
    groupInput_ = new TextInput(this);
    groupInput_->setObjectName(QStringLiteral("sftpChownGroup"));
    groupInput_->setPlaceholderText(trText(QStringLiteral("留空则不修改属组")));
    groupInput_->setText(initialGroup);
    chownForm->addRow(trText(QStringLiteral("属主 (owner)")), ownerInput_);
    chownForm->addRow(trText(QStringLiteral("属组 (group)")), groupInput_);
    root->addLayout(chownForm);

    root->addWidget(new QLabel(trText(QStringLiteral("生成的 Shell 命令预览")), this));
    commandPreview_ = new MultiLineInput(this);
    commandPreview_->setObjectName(QStringLiteral("sftpChmodCommandPreview"));
    commandPreview_->setProperty("i18nSkip", true);
    commandPreview_->setReadOnly(true);
    commandPreview_->setFont(fixedUiFont(0));
    commandPreview_->setMaximumHeight(96);
    root->addWidget(commandPreview_);

    auto *footer = new QHBoxLayout;
    footer->addStretch();
    auto *applyBtn = new Button(trText(QStringLiteral("应用权限")),
                                QStringLiteral("sftpChmodApply"),
                                QuickActionIcon::Check, this);
    auto *cancelBtn = new Button(trText(QStringLiteral("取消")),
                                 QStringLiteral("sftpChmodCancel"),
                                 QuickActionIcon::Close, this);
    footer->addWidget(applyBtn);
    footer->addWidget(cancelBtn);
    root->addLayout(footer);

    connect(recursiveBox_, &QCheckBox::toggled, this, [this] { refreshPreview(); });
    connect(ownerInput_, &QLineEdit::textChanged, this, [this] { refreshPreview(); });
    connect(groupInput_, &QLineEdit::textChanged, this, [this] { refreshPreview(); });
    connect(applyBtn, &QToolButton::clicked, this, &QDialog::accept);
    connect(cancelBtn, &QToolButton::clicked, this, &QDialog::reject);

    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
    refreshPreview();
}

SftpChmodSpec SftpChmodDialog::spec() const {
    SftpChmodSpec s;
    s.ownerRead = boxes_[0][0]->isChecked();
    s.ownerWrite = boxes_[0][1]->isChecked();
    s.ownerExec = boxes_[0][2]->isChecked();
    s.groupRead = boxes_[1][0]->isChecked();
    s.groupWrite = boxes_[1][1]->isChecked();
    s.groupExec = boxes_[1][2]->isChecked();
    s.otherRead = boxes_[2][0]->isChecked();
    s.otherWrite = boxes_[2][1]->isChecked();
    s.otherExec = boxes_[2][2]->isChecked();
    s.recursive = recursiveBox_->isChecked();
    s.owner = ownerInput_->text().trimmed();
    s.group = groupInput_->text().trimmed();
    return s;
}

QString SftpChmodDialog::octalMode() const {
    return computeOctalMode(spec());
}

QStringList SftpChmodDialog::generatedCommands() const {
    return buildChmodChownCommands(remotePaths_, spec());
}

void SftpChmodDialog::setRecursive(bool recursive) {
    recursiveBox_->setChecked(recursive);
}

void SftpChmodDialog::setOwnerGroup(const QString &owner, const QString &group) {
    ownerInput_->setText(owner);
    groupInput_->setText(group);
}

void SftpChmodDialog::refreshPreview() {
    octalLabel_->setText(trText(QStringLiteral("八进制模式  %1")).arg(octalMode()));
    commandPreview_->setPlainText(generatedCommands().join(QLatin1Char('\n')));
}

void SftpChmodDialog::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    const auto &c = quesail::activeThemeSpec().colors;
    octalLabel_->setStyleSheet(QStringLiteral("color:%1;font-weight:bold;").arg(c.accent));
}

bool showSftpEditConflictDialog(QWidget *parent,
                                const QString &titlePath,
                                const QByteArray &baseContent,
                                const QByteArray &remoteContent,
                                const QByteArray &localContent) {
    Dialog dialog(parent);
    dialog.setWindowTitle(trText(QStringLiteral("远程文件版本冲突")));
    dialog.resize(850, 510);
    auto *layout = new QVBoxLayout(&dialog);
    auto *path = new QLabel(titlePath, &dialog);
    path->setObjectName(QStringLiteral("sftpEditConflictPath"));
    path->setTextFormat(Qt::PlainText);
    path->setWordWrap(true);
    layout->addWidget(path);
    auto *versions = new QSplitter(Qt::Horizontal, &dialog);
    auto isReadableText = [](const QByteArray &data) {
        return !data.contains('\0') && QString::fromUtf8(data).toUtf8() == data;
    };
    const QList<QPair<QString, QByteArray>> content{
        {trText(QStringLiteral("编辑前")), baseContent},
        {trText(QStringLiteral("远程当前")), remoteContent},
        {trText(QStringLiteral("本地编辑")), localContent}};
    for (const auto &version : content) {
        auto *column = new QWidget(versions);
        auto *body = new QVBoxLayout(column);
        body->addWidget(new QLabel(version.first, column));
        auto *preview = new MultiLineInput(column);
        preview->setReadOnly(true);
        preview->setPlainText(isReadableText(version.second)
                                  ? QString::fromUtf8(version.second)
                                  : trText(QStringLiteral("该版本不是 UTF-8 文本")));
        body->addWidget(preview, 1);
    }
    layout->addWidget(versions, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    auto *saveAs = buttons->addButton(trText(QStringLiteral("另存远程副本")), QDialogButtonBox::ActionRole);
    QObject::connect(saveAs, &QPushButton::clicked, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    return dialog.exec() == QDialog::Accepted;
}

// --- SftpBookmarksRateBar ---

SftpBookmarksRateBar::SftpBookmarksRateBar(QWidget *parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("sftpBookmarksRateBar"));
    auto *row = new QHBoxLayout(this);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(4);

    row->addWidget(new QLabel(trText(QStringLiteral("书签")), this));
    bookmarkSelect_ = new Select(this);
    bookmarkSelect_->setObjectName(QStringLiteral("sftpBookmarkSelect"));
    bookmarkSelect_->setMinimumWidth(140);
    row->addWidget(bookmarkSelect_, 1);

    jumpBtn_ = new Button(trText(QStringLiteral("跳转")),
                          QStringLiteral("sftpBookmarkJump"),
                          QuickActionIcon::Locate, this);
    addBtn_ = new Button(trText(QStringLiteral("收藏")),
                         QStringLiteral("sftpBookmarkAdd"),
                         QuickActionIcon::Add, this);
    removeBtn_ = new Button(trText(QStringLiteral("移除")),
                            QStringLiteral("sftpBookmarkRemove"),
                            QuickActionIcon::Remove, this);
    row->addWidget(jumpBtn_);
    row->addWidget(addBtn_);
    row->addWidget(removeBtn_);

    row->addWidget(new QLabel(trText(QStringLiteral("限速")), this));
    rateSelect_ = new Select(this);
    rateSelect_->setObjectName(QStringLiteral("sftpRateLimitSelect"));
    rateSelect_->addItem(trText(QStringLiteral("不限速")), QVariant::fromValue<qint64>(0));
    rateSelect_->addItem(QStringLiteral("512 KiB/s"), QVariant::fromValue<qint64>(512LL * 1024));
    rateSelect_->addItem(QStringLiteral("2 MiB/s"), QVariant::fromValue<qint64>(2LL * 1024 * 1024));
    rateSelect_->addItem(QStringLiteral("10 MiB/s"), QVariant::fromValue<qint64>(10LL * 1024 * 1024));
    rateSelect_->addItem(QStringLiteral("50 MiB/s"), QVariant::fromValue<qint64>(50LL * 1024 * 1024));
    row->addWidget(rateSelect_);

    connect(jumpBtn_, &QToolButton::clicked, this, [this] {
        const QString path = bookmarkSelect_->currentData().toString();
        if (!path.isEmpty())
            emit bookmarkJumpRequested(path);
    });
    connect(addBtn_, &QToolButton::clicked, this, [this] {
        const QString currentPath = pathProvider_ ? pathProvider_() : QString();
        if (currentPath.trimmed().isEmpty())
            return;
        bool ok = false;
        const QString label = QInputDialog::getText(
            this, trText(QStringLiteral("添加 SFTP 书签")),
            trText(QStringLiteral("书签名称")), QLineEdit::Normal, currentPath, &ok);
        if (!ok)
            return;
        addCurrentBookmark(currentPath, label);
    });
    connect(removeBtn_, &QToolButton::clicked, this, [this] {
        removeBookmarkAt(bookmarkSelect_->currentIndex());
    });
    connect(rateSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        emit rateLimitChanged(currentRateLimitBytesPerSec());
    });

    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
    refreshCombo();
}

void SftpBookmarksRateBar::setStoreContext(const QString &storePath, const QString &profileId) {
    storePath_ = storePath;
    profileId_ = profileId;
    reloadBookmarks();
}

void SftpBookmarksRateBar::setCurrentRemotePathProvider(std::function<QString()> provider) {
    pathProvider_ = std::move(provider);
}

void SftpBookmarksRateBar::reloadBookmarks() {
    if (storePath_.isEmpty())
        bookmarks_.clear();
    else
        bookmarks_ = SftpBookmarkStore(storePath_).load(profileId_);
    refreshCombo();
}

qint64 SftpBookmarksRateBar::currentRateLimitBytesPerSec() const {
    return rateSelect_->currentData().toLongLong();
}

bool SftpBookmarksRateBar::addCurrentBookmark(const QString &remotePath, const QString &label) {
    const QString trimmed = remotePath.trimmed();
    if (trimmed.isEmpty())
        return false;
    SftpBookmarkEntry entry;
    entry.profileId = profileId_;
    entry.remotePath = trimmed;
    entry.label = label.trimmed().isEmpty() ? trimmed : label.trimmed();
    if (!storePath_.isEmpty()) {
        bookmarks_ = SftpBookmarkStore(storePath_).addBookmark(entry);
    } else {
        bookmarks_.append(entry);
    }
    refreshCombo();
    const int idx = bookmarkSelect_->findData(trimmed);
    if (idx >= 0)
        bookmarkSelect_->setCurrentIndex(idx);
    return true;
}

bool SftpBookmarksRateBar::removeBookmarkAt(int index) {
    if (index < 0 || index >= int(bookmarks_.size()))
        return false;
    const QString path = bookmarks_.at(index).remotePath;
    if (!storePath_.isEmpty()) {
        bookmarks_ = SftpBookmarkStore(storePath_).removeBookmark(profileId_, path);
    } else {
        bookmarks_.removeAt(index);
    }
    refreshCombo();
    return true;
}

void SftpBookmarksRateBar::refreshCombo() {
    const QSignalBlocker block(bookmarkSelect_);
    bookmarkSelect_->clear();
    for (const auto &bm : bookmarks_) {
        const QString display = bm.label.isEmpty() ? bm.remotePath
                                                   : QStringLiteral("%1 (%2)").arg(bm.label, bm.remotePath);
        bookmarkSelect_->addItem(display, bm.remotePath);
    }
    const bool hasItems = !bookmarks_.isEmpty();
    jumpBtn_->setEnabled(hasItems);
    removeBtn_->setEnabled(hasItems);
}

void SftpBookmarksRateBar::applyTheme() {
    if (applyingTheme_)
        return;
    applyingTheme_ = true;
    const auto guard = qScopeGuard([this] { applyingTheme_ = false; });
    const auto &c = quesail::activeThemeSpec().colors;
    setStyleSheet(QStringLiteral("QWidget#sftpBookmarksRateBar{color:%1;}").arg(c.textSecondary));
}

} // namespace quesail::ui
