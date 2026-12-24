// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "fk_inline_preview_popup.hpp"

#include "quesail/i18n.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMetaObject>
#include <QPointer>
#include <QScreen>
#include <QStackedWidget>
#include <QTableWidget>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr int kPageLoading = 0;
constexpr int kPageData = 1;
constexpr int kPageEmpty = 2;
constexpr int kPageError = 3;
constexpr int kMaxPreviewFields = 12;
constexpr int kMaxPreviewValueChars = 160;

QString formatTargetTitle(const FkJumpTarget &target) {
    if (!target.targetSchema.trimmed().isEmpty())
        return target.targetSchema.trimmed() + QLatin1Char('.') + target.targetTable.trimmed();
    return target.targetTable.trimmed();
}

QString formatRelationSubtitle(const FkJumpTarget &target) {
    const QString left = target.sourceTable.trimmed().isEmpty()
        ? target.sourceColumn.trimmed()
        : (target.sourceColumn.trimmed().isEmpty()
               ? target.sourceTable.trimmed()
               : target.sourceTable.trimmed() + QLatin1Char('.') + target.sourceColumn.trimmed());
    const QString right = target.targetColumn.trimmed();
    if (!left.isEmpty() && !right.isEmpty())
        return left + QStringLiteral(" -> ") + right;
    return !left.isEmpty() ? left : right;
}

} // namespace

FkInlinePreviewPopup::FkInlinePreviewPopup(const FkJumpTarget &target,
                                           const ConnectionProfile &profile,
                                           FetchCallback fetchCallback,
                                           OpenInNewTabCallback onOpenInNewTab,
                                           QWidget *parent)
    : PopupSurface(parent, Qt::Popup),
      target_(target),
      profile_(profile),
      fetchCallback_(std::move(fetchCallback)),
      onOpenInNewTab_(std::move(onOpenInNewTab)),
      previewSql_(buildFkInlinePreviewSql(target, profile.driver)),
      keyCopyValue_(target.filterSql.trimmed()) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setObjectName(QStringLiteral("fkInlinePreviewPopup"));
    resize(460, 340);
    setMinimumSize(380, 220);
    setMaximumSize(620, 480);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(8);

    // Header Row
    auto *headerRow = new QHBoxLayout();
    headerRow->setSpacing(8);
    iconLabel_ = new QLabel(this);
    iconLabel_->setFixedSize(18, 18);
    iconLabel_->setPixmap(databaseIcon(profile_.driver).pixmap(18, 18));

    titleLabel_ = new QLabel(formatTargetTitle(target_), this);
    titleLabel_->setObjectName(QStringLiteral("fkPreviewTitleLabel"));
    titleLabel_->setProperty("i18nSkip", true);
    applyRelativeFont(titleLabel_, +1, true);

    const QString badgeText = target_.constraintName.trimmed().isEmpty()
        ? quesail::trText(QStringLiteral("外键"))
        : target_.constraintName.trimmed();
    constraintBadge_ = makeBadgeLabel(badgeText, QStringLiteral("default"), this);
    constraintBadge_->setObjectName(QStringLiteral("fkPreviewConstraintBadge"));
    if (!target_.constraintName.trimmed().isEmpty())
        constraintBadge_->setProperty("i18nSkip", true);

    headerRow->addWidget(iconLabel_, 0, Qt::AlignVCenter);
    headerRow->addWidget(titleLabel_, 1, Qt::AlignVCenter);
    headerRow->addWidget(constraintBadge_, 0, Qt::AlignVCenter);
    root->addLayout(headerRow);

    // Subtitle & meta row
    subtitleLabel_ = new QLabel(formatRelationSubtitle(target_), this);
    subtitleLabel_->setObjectName(QStringLiteral("muted"));
    subtitleLabel_->setProperty("i18nSkip", true);
    root->addWidget(subtitleLabel_);

    // Content Stack
    contentStack_ = new QStackedWidget(this);
    contentStack_->setObjectName(QStringLiteral("fkPreviewContentStack"));

    // Page 0: Loading
    auto *loadingPage = new QWidget(contentStack_);
    auto *loadingLayout = new QVBoxLayout(loadingPage);
    loadingLayout->setContentsMargins(8, 24, 8, 24);
    loadingLabel_ = new QLabel(quesail::trText(QStringLiteral("正在加载关联记录")), loadingPage);
    loadingLabel_->setObjectName(QStringLiteral("muted"));
    loadingLabel_->setAlignment(Qt::AlignCenter);
    loadingLayout->addStretch(1);
    loadingLayout->addWidget(loadingLabel_);
    loadingLayout->addStretch(1);
    contentStack_->addWidget(loadingPage);

    // Page 1: Data Table
    auto *dataPage = new QWidget(contentStack_);
    auto *dataLayout = new QVBoxLayout(dataPage);
    dataLayout->setContentsMargins(0, 0, 0, 0);
    dataLayout->setSpacing(4);

    fieldsTable_ = new QTableWidget(dataPage);
    fieldsTable_->setObjectName(QStringLiteral("fkPreviewFieldsTable"));
    fieldsTable_->setColumnCount(2);
    fieldsTable_->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("字段")),
        quesail::trText(QStringLiteral("值"))
    });
    fieldsTable_->setAlternatingRowColors(true);
    fieldsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    fieldsTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    fieldsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    fieldsTable_->setShowGrid(false);
    fieldsTable_->verticalHeader()->setVisible(false);
    fieldsTable_->verticalHeader()->setDefaultSectionSize(26);
    fieldsTable_->horizontalHeader()->setStretchLastSection(true);
    fieldsTable_->setColumnWidth(0, 140);
    dataLayout->addWidget(fieldsTable_, 1);

    metaLabel_ = new QLabel(dataPage);
    metaLabel_->setObjectName(QStringLiteral("muted"));
    metaLabel_->setProperty("i18nSkip", true);
    dataLayout->addWidget(metaLabel_);
    contentStack_->addWidget(dataPage);

    // Page 2: Empty
    auto *emptyPage = new QWidget(contentStack_);
    auto *emptyLayout = new QVBoxLayout(emptyPage);
    emptyLayout->setContentsMargins(8, 24, 8, 24);
    emptyLabel_ = new QLabel(quesail::trText(QStringLiteral("未找到匹配的关联记录")), emptyPage);
    emptyLabel_->setObjectName(QStringLiteral("muted"));
    emptyLabel_->setAlignment(Qt::AlignCenter);
    emptyLayout->addStretch(1);
    emptyLayout->addWidget(emptyLabel_);
    emptyLayout->addStretch(1);
    contentStack_->addWidget(emptyPage);

    // Page 3: Error
    auto *errorPage = new QWidget(contentStack_);
    auto *errorLayout = new QVBoxLayout(errorPage);
    errorLayout->setContentsMargins(8, 16, 8, 16);
    errorLabel_ = new QLabel(errorPage);
    errorLabel_->setObjectName(QStringLiteral("fkPreviewErrorLabel"));
    errorLabel_->setProperty("sqlSeverity", QStringLiteral("error"));
    errorLabel_->setProperty("i18nSkip", true);
    errorLabel_->setWordWrap(true);
    errorLabel_->setAlignment(Qt::AlignCenter);
    errorLayout->addStretch(1);
    errorLayout->addWidget(errorLabel_);
    errorLayout->addStretch(1);
    contentStack_->addWidget(errorPage);

    contentStack_->setCurrentIndex(kPageLoading);
    root->addWidget(contentStack_, 1);

    // Footer Row
    auto *footerRow = new QHBoxLayout();
    footerRow->setSpacing(8);

    copyKeyButton_ = new PushButton(quesail::trText(QStringLiteral("复制主键值")), this);
    copyKeyButton_->setObjectName(QStringLiteral("fkPreviewCopyKeyButton"));
    copyKeyButton_->setEnabled(!keyCopyValue_.isEmpty());

    openTabButton_ = new PushButton(quesail::trText(QStringLiteral("在新页签打开")), this);
    openTabButton_->setObjectName(QStringLiteral("fkPreviewOpenTabButton"));
    openTabButton_->setProperty("primary", true);
    openTabButton_->setEnabled(static_cast<bool>(onOpenInNewTab_));

    closeButton_ = new PushButton(quesail::trText(QStringLiteral("关闭")), this);
    closeButton_->setObjectName(QStringLiteral("fkPreviewCloseButton"));

    footerRow->addWidget(copyKeyButton_);
    footerRow->addStretch(1);
    footerRow->addWidget(openTabButton_);
    footerRow->addWidget(closeButton_);
    root->addLayout(footerRow);

    connect(copyKeyButton_, &QPushButton::clicked, this, [this]() { copyKeyValue(); });
    connect(openTabButton_, &QPushButton::clicked, this, [this]() {
        auto callback = onOpenInNewTab_;
        const FkJumpTarget jump = target_;
        close();
        if (callback)
            callback(jump);
    });
    connect(closeButton_, &QPushButton::clicked, this, &QWidget::close);

    applyTheme(this);
    bindThemeRefresh(this, [this]() { applyPopupTheme(); });

    if (fetchCallback_)
        startFetch();
}

void FkInlinePreviewPopup::startFetch() {
    if (!contentStack_)
        return;

    if (previewSql_.isEmpty()) {
        errorLabel_->setText(quesail::trText(QStringLiteral("无法生成关联预览查询语句")));
        contentStack_->setCurrentIndex(kPageError);
        return;
    }

    contentStack_->setCurrentIndex(kPageLoading);
    if (!fetchCallback_)
        return;

    QPointer<FkInlinePreviewPopup> self(this);
    fetchCallback_(previewSql_, [self](const QueryResult &result, const QString &error) {
        if (!self)
            return;
        QMetaObject::invokeMethod(
            self.data(),
            [self, result, error]() {
                if (!self)
                    return;
                self->applyResult(result, error);
            },
            Qt::QueuedConnection);
    });
}

void FkInlinePreviewPopup::applyResult(const QueryResult &result, const QString &error) {
    if (!contentStack_)
        return;

    const QString effectiveError = !error.trimmed().isEmpty() ? error.trimmed() : result.error.trimmed();
    if (!effectiveError.isEmpty()) {
        errorLabel_->setText(effectiveError);
        contentStack_->setCurrentIndex(kPageError);
        return;
    }

    const QVector<FkPreviewField> fields =
        formatFkPreviewSummary(result, kMaxPreviewFields, kMaxPreviewValueChars);
    if (fields.isEmpty()) {
        contentStack_->setCurrentIndex(kPageEmpty);
        return;
    }

    updateKeyCopyText(result);
    copyKeyButton_->setEnabled(!keyCopyValue_.isEmpty());

    fieldsTable_->setRowCount(int(fields.size()));
    for (int i = 0; i < int(fields.size()); ++i) {
        const FkPreviewField &field = fields.at(i);
        auto *nameItem = new QTableWidgetItem(field.name);
        auto *valueItem = new QTableWidgetItem(field.displayValue);
        fieldsTable_->setItem(i, 0, nameItem);
        fieldsTable_->setItem(i, 1, valueItem);
    }

    const int totalColumns = int(result.columns.size());
    if (totalColumns > int(fields.size())) {
        metaLabel_->setText(quesail::trText(QStringLiteral("展示前 %1 / 共 %2 个字段"))
                                .arg(int(fields.size()))
                                .arg(totalColumns));
        metaLabel_->setVisible(true);
    } else {
        metaLabel_->setText(quesail::trText(QStringLiteral("共 %1 个字段")).arg(totalColumns));
        metaLabel_->setVisible(true);
    }

    contentStack_->setCurrentIndex(kPageData);
}

void FkInlinePreviewPopup::updateKeyCopyText(const QueryResult &result) {
    if (result.columns.isEmpty() || result.rows.isEmpty())
        return;
    const QString targetCol = target_.targetColumn.trimmed();
    if (targetCol.isEmpty())
        return;

    const auto &firstRow = result.rows.at(0);
    for (int i = 0; i < int(result.columns.size()); ++i) {
        if (result.columns.at(i).compare(targetCol, Qt::CaseInsensitive) == 0) {
            if (i < int(firstRow.size()) && firstRow.at(i).isValid() && !firstRow.at(i).isNull())
                keyCopyValue_ = firstRow.at(i).toString();
            return;
        }
    }
}

void FkInlinePreviewPopup::copyKeyValue() {
    if (keyCopyValue_.isEmpty())
        return;
    if (QClipboard *clipboard = QGuiApplication::clipboard())
        clipboard->setText(keyCopyValue_);
}

void FkInlinePreviewPopup::popupAt(const QPoint &globalPos) {
    adjustSize();
    QPoint pos = globalPos;
    if (QScreen *screen = QGuiApplication::screenAt(globalPos)) {
        const QRect avail = screen->availableGeometry();
        if (pos.x() + width() > avail.right())
            pos.setX(qMax(avail.left(), avail.right() - width()));
        if (pos.y() + height() > avail.bottom())
            pos.setY(qMax(avail.top(), globalPos.y() - height() - 4));
    }
    move(pos);
    show();
    raise();
}

void FkInlinePreviewPopup::applyPopupTheme() {
    if (iconLabel_)
        iconLabel_->setPixmap(databaseIcon(profile_.driver).pixmap(18, 18));
    if (constraintBadge_ && constraintBadge_->style()) {
        constraintBadge_->style()->unpolish(constraintBadge_);
        constraintBadge_->style()->polish(constraintBadge_);
    }
    if (fieldsTable_)
        fieldsTable_->viewport()->update();
    update();
}

} // namespace quesail::ui
