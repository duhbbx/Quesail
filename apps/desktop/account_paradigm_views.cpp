// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "account_paradigm_views.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "search_highlights.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QEvent>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStyle>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QToolButton>
#include <QVBoxLayout>

namespace quesail {

QVector<ServerAccountChange> buildRedisAclChanges(const ServerPrincipal &principal,
                                                  const QStringList &commandRules,
                                                  const QString &keyPattern,
                                                  const QString &channelPattern) {
    QVector<ServerAccountChange> out;
    for (const QString &rule : commandRules) {
        const QString trimmed = rule.trimmed();
        if (trimmed.isEmpty())
            continue;
        ServerAccountChange c;
        c.action = AccountAction::Grant;
        c.principal = principal;
        c.scope = AccountScope::RedisCommand;
        c.object = trimmed;
        out.push_back(std::move(c));
    }
    const QString key = keyPattern.trimmed();
    if (!key.isEmpty()) {
        ServerAccountChange c;
        c.action = AccountAction::Grant;
        c.principal = principal;
        c.scope = AccountScope::RedisKeys;
        c.object = key;
        out.push_back(std::move(c));
    }
    const QString ch = channelPattern.trimmed();
    if (!ch.isEmpty()) {
        ServerAccountChange c;
        c.action = AccountAction::Grant;
        c.principal = principal;
        c.scope = AccountScope::RedisChannels;
        c.object = ch;
        out.push_back(std::move(c));
    }
    return out;
}

QLabel *accountPlainLabel(const QString &text, const char *name, QWidget *parent) {
    auto *value = new QLabel(text, parent);
    value->setTextFormat(Qt::PlainText);
    value->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    if (name)
        value->setObjectName(QString::fromLatin1(name));
    return value;
}

QPlainTextEdit *accountMonoDisplay(const char *name, QWidget *parent) {
    auto *edit = new QPlainTextEdit(parent);
    edit->setObjectName(QString::fromLatin1(name));
    edit->setReadOnly(true);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    edit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
#else
    QFontDatabase fdb;
    edit->setFont(fdb.systemFont(QFontDatabase::FixedFont));
#endif
    edit->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    return edit;
}

QComboBox *accountPickerField(const char *id, QWidget *parent, const QString &placeholder) {
    auto *select = new quesail::ui::Select(parent);
    select->setObjectName(QString::fromLatin1(id));
    select->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    select->setMinimumContentsLength(13);
    if (!placeholder.isEmpty()) {
        select->setEditable(true);
        select->setInsertPolicy(QComboBox::NoInsert);
        select->lineEdit()->setPlaceholderText(quesail::trText(placeholder));
    }
    return select;
}

namespace {
void applyAccountBannerIcon(QLabel *lbl) {
    if (!lbl)
        return;
    auto *iconLbl = qobject_cast<QLabel *>(lbl->property("_iconLbl").value<QObject *>());
    if (!iconLbl)
        return;
    const auto tone = static_cast<quesail::AccountBannerTone>(lbl->property("_bannerTone").toInt());
    if (tone == quesail::AccountBannerTone::Normal || lbl->text().trimmed().isEmpty()) {
        iconLbl->hide();
        return;
    }
    const auto &c = quesail::activeThemeSpec().colors;
    const auto icon = tone == quesail::AccountBannerTone::Error
                          ? quesail::ui::QuickActionIcon::Disable
                          : quesail::ui::QuickActionIcon::Info;
    const QColor fg(tone == quesail::AccountBannerTone::Error ? c.badgeProdFg : c.badgeTestFg);
    iconLbl->setPixmap(quesail::ui::quickActionIcon(icon, false, fg).pixmap(QSize(14, 14)));
    iconLbl->show();
}
QString formatAccountBannerDisplayText(const QString &raw) {
    QString normalized = raw;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList rawLines = normalized.split(QLatin1Char('\n'));
    QStringList kept;
    bool truncated = false;
    int totalChars = 0;
    constexpr int kMaxLines = 4;
    constexpr int kMaxChars = 480;
    for (int i = 0; i < int(rawLines.size()); ++i) {
        const QString line = rawLines.at(i).trimmed();
        if (line.isEmpty())
            continue;
        if (int(kept.size()) >= kMaxLines) {
            truncated = true;
            break;
        }
        const int sepCost = kept.isEmpty() ? 0 : 1;
        if (totalChars + sepCost + int(line.size()) > kMaxChars) {
            const int remain = kMaxChars - totalChars - sepCost;
            if (remain > 0)
                kept.append(line.left(remain));
            truncated = true;
            break;
        }
        kept.append(line);
        totalChars += sepCost + int(line.size());
    }
    if (truncated && !kept.isEmpty())
        kept[int(kept.size()) - 1] += QStringLiteral("…");
    return kept.join(QLatin1Char('\n'));
}
} // namespace

QWidget *createAccountBannerRow(QLabel *&outLabel, const char *labelName, const char *copyName, QWidget *parent) {
    auto *row = new QFrame(parent);
    row->setObjectName(QStringLiteral("accountBannerRow"));
    row->setMinimumHeight(28);
    row->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
    row->setProperty("accountBannerTone", QStringLiteral("normal"));
    auto *rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(10, 5, 6, 5);
    rowLayout->setSpacing(8);
    auto *iconLbl = new QLabel(row);
    iconLbl->setFixedSize(14, 14);
    iconLbl->setScaledContents(false);
    iconLbl->hide();
    rowLayout->addWidget(iconLbl, 0, Qt::AlignVCenter);
    outLabel = accountPlainLabel({}, "muted", row);
    outLabel->setObjectName(QString::fromLatin1(labelName));
    outLabel->setProperty("i18nSkip", true);
    outLabel->setWordWrap(true);
    outLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    outLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    outLabel->setProperty("_iconLbl", QVariant::fromValue<QObject *>(iconLbl));
    outLabel->setProperty("_bannerRow", QVariant::fromValue<QObject *>(row));
    outLabel->setProperty("_bannerTone", int(AccountBannerTone::Normal));
    rowLayout->addWidget(outLabel, 1);
    auto *copy = new quesail::ui::Button(quesail::trText(QStringLiteral("复制")), copyName,
                                         quesail::ui::QuickActionIcon::Copy, row);
    copy->hide();
    outLabel->setProperty("_copyBtn", QVariant::fromValue<QObject *>(copy));
    QObject::connect(copy, &QToolButton::clicked, row, [outLabel] {
        if (auto *clipboard = QApplication::clipboard()) {
            const QString fullText = outLabel->property("_fullText").toString();
            clipboard->setText(fullText.isEmpty() ? outLabel->text() : fullText);
        }
    });
    rowLayout->addWidget(copy, 0, Qt::AlignVCenter);
    quesail::ui::bindThemeRefresh(row, [outLabel] { applyAccountBannerIcon(outLabel); });
    return row;
}

AccountBannerTone inferAccountNoticeTone(const QString &notice) {
    const QString trimmed = notice.trimmed();
    if (trimmed.isEmpty())
        return AccountBannerTone::Normal;
    for (const char *marker : {"失败", "无法", "错误", "拒绝", "denied", "error", "failed"}) {
        if (trimmed.contains(QString::fromUtf8(marker), Qt::CaseInsensitive))
            return AccountBannerTone::Error;
    }
    return AccountBannerTone::Warning;
}

void setAccountBannerText(QLabel *lbl, const QString &text, AccountBannerTone tone) {
    if (!lbl)
        return;
    const QString trimmed = text.trimmed();
    const auto effective = trimmed.isEmpty() ? AccountBannerTone::Normal : tone;
    const QString toneKey = effective == AccountBannerTone::Error     ? QStringLiteral("error")
                          : effective == AccountBannerTone::Warning   ? QStringLiteral("warning")
                                                                      : QStringLiteral("normal");
    lbl->setProperty("_fullText", trimmed);
    lbl->setText(formatAccountBannerDisplayText(trimmed));
    lbl->setToolTip(trimmed);
    lbl->setProperty("_bannerTone", int(effective));
    auto *row = qobject_cast<QWidget *>(lbl->property("_bannerRow").value<QObject *>());
    if (row) {
        if (row->property("accountBannerTone").toString() != toneKey) {
            row->setProperty("accountBannerTone", toneKey);
            if (auto *s = row->style()) {
                s->unpolish(row);
                s->polish(row);
            }
            if (auto *s = lbl->style()) {
                s->unpolish(lbl);
                s->polish(lbl);
            }
            row->update();
        }
    }
    applyAccountBannerIcon(lbl);
    if (auto *copy = qobject_cast<QWidget *>(lbl->property("_copyBtn").value<QObject *>()))
        copy->setVisible(!trimmed.isEmpty());
    lbl->updateGeometry();
    if (row) {
        if (auto *layout = row->layout())
            layout->activate();
        row->updateGeometry();
        if (row->parentWidget() && row->parentWidget()->layout())
            row->parentWidget()->layout()->activate();
    }
}

} // namespace quesail

namespace {

bool isReadOnlyPrivilegeName(const QString &priv) {
    const QString u = priv.trimmed().toUpper();
    return u == QLatin1String("SELECT") ||
           u == QLatin1String("USAGE") ||
           u == QLatin1String("CONNECT") ||
           u == QLatin1String("SHOW VIEW") ||
           u == QLatin1String("READ") ||
           u == QLatin1String("REFERENCES") ||
           u == QLatin1String("EXECUTE");
}

void applyFixedFont(QPlainTextEdit *edit) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    edit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
#else
    QFontDatabase fdb;
    edit->setFont(fdb.systemFont(QFontDatabase::FixedFont));
#endif
}

} // namespace

// ---------------------------------------------------------------------------
// AccountBatchMatrixWidget
// ---------------------------------------------------------------------------

AccountBatchMatrixWidget::AccountBatchMatrixWidget(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("accountBatchMatrix"));
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);

    auto *header = new QHBoxLayout;
    quesail::ui::compactToolbarRow(header, 0, 0, 6);
    summaryLabel_ = new QLabel(quesail::trText(QStringLiteral("已选 0 项权限")), this);
    summaryLabel_->setObjectName(QStringLiteral("accountMatrixSummary"));
    summaryLabel_->setProperty("i18nSkip", true);
    header->addWidget(summaryLabel_);
    header->addStretch(1);

    selectAllBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("全选")),
                                            "accountMatrixSelectAll",
                                            quesail::ui::QuickActionIcon::SelectAll, this);
    readOnlyBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("仅只读")),
                                           "accountMatrixReadOnlyPreset",
                                           quesail::ui::QuickActionIcon::Views, this);
    clearBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("清空")),
                                        "accountMatrixClearAll",
                                        quesail::ui::QuickActionIcon::Erase, this);
    header->addWidget(selectAllBtn_);
    header->addWidget(readOnlyBtn_);
    header->addWidget(clearBtn_);
    root->addLayout(header);

    auto *scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("accountMatrixScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::StyledPanel);
    scroll->setFixedHeight(112);

    gridHost_ = new QWidget(scroll);
    grid_ = new QGridLayout(gridHost_);
    grid_->setContentsMargins(8, 6, 8, 6);
    grid_->setHorizontalSpacing(14);
    grid_->setVerticalSpacing(4);
    scroll->setWidget(gridHost_);
    root->addWidget(scroll);

    connect(selectAllBtn_, &QToolButton::clicked, this, [this] {
        for (int i = 0; i < int(currentPrivileges_.size()); ++i) {
            const QSignalBlocker block(checkboxes_[i]);
            checkboxes_[i]->setChecked(true);
        }
        updateSelectionSummary();
        emit selectionChanged();
    });
    connect(clearBtn_, &QToolButton::clicked, this, [this] {
        for (int i = 0; i < int(currentPrivileges_.size()); ++i) {
            const QSignalBlocker block(checkboxes_[i]);
            checkboxes_[i]->setChecked(false);
        }
        updateSelectionSummary();
        emit selectionChanged();
    });
    connect(readOnlyBtn_, &QToolButton::clicked, this, &AccountBatchMatrixWidget::selectReadOnlyPreset);
}

void AccountBatchMatrixWidget::setPrivileges(const QStringList &privileges) {
    const QStringList previouslyChecked = selectedPrivileges();
    currentPrivileges_ = privileges;
    const int needed = int(privileges.size());
    constexpr int kColumns = 4;

    while (int(checkboxes_.size()) < needed) {
        const int idx = int(checkboxes_.size());
        auto *cb = new quesail::ui::CheckBox(QString{}, gridHost_);
        cb->setObjectName(QStringLiteral("accountMatrixPriv_%1").arg(idx));
        grid_->addWidget(cb, idx / kColumns, idx % kColumns);
        connect(cb, &QCheckBox::toggled, this, [this] {
            updateSelectionSummary();
            emit selectionChanged();
        });
        checkboxes_.push_back(cb);
    }

    for (int i = 0; i < int(checkboxes_.size()); ++i) {
        QCheckBox *cb = checkboxes_.at(i);
        const QSignalBlocker block(cb);
        if (i < needed) {
            cb->setText(privileges.at(i));
            cb->setToolTip(privileges.at(i));
            cb->setChecked(previouslyChecked.contains(privileges.at(i), Qt::CaseInsensitive));
            cb->setVisible(true);
        } else {
            cb->setChecked(false);
            cb->setVisible(false);
        }
    }
    if (needed > 0 && selectedPrivileges().isEmpty()) {
        const QSignalBlocker block(checkboxes_.at(0));
        checkboxes_.at(0)->setChecked(true);
    }
    updateSelectionSummary();
}

QStringList AccountBatchMatrixWidget::selectedPrivileges() const {
    QStringList out;
    for (int i = 0; i < int(currentPrivileges_.size()) && i < int(checkboxes_.size()); ++i) {
        if (checkboxes_.at(i)->isChecked())
            out << currentPrivileges_.at(i);
    }
    return out;
}

void AccountBatchMatrixWidget::setSelectedPrivileges(const QStringList &privileges) {
    for (int i = 0; i < int(currentPrivileges_.size()) && i < int(checkboxes_.size()); ++i) {
        const QSignalBlocker block(checkboxes_.at(i));
        checkboxes_.at(i)->setChecked(privileges.contains(currentPrivileges_.at(i), Qt::CaseInsensitive));
    }
    updateSelectionSummary();
    emit selectionChanged();
}

void AccountBatchMatrixWidget::selectReadOnlyPreset() {
    for (int i = 0; i < int(currentPrivileges_.size()) && i < int(checkboxes_.size()); ++i) {
        const QSignalBlocker block(checkboxes_.at(i));
        checkboxes_.at(i)->setChecked(isReadOnlyPrivilegeName(currentPrivileges_.at(i)));
    }
    updateSelectionSummary();
    emit selectionChanged();
}

void AccountBatchMatrixWidget::updateSelectionSummary() {
    if (!summaryLabel_)
        return;
    const int count = int(selectedPrivileges().size());
    summaryLabel_->setText(quesail::trText(QStringLiteral("已选 %1 项权限")).arg(count));
}

// ---------------------------------------------------------------------------
// RedisAclBuilderWidget
// ---------------------------------------------------------------------------

RedisAclBuilderWidget::RedisAclBuilderWidget(QWidget *parent) : QWidget(parent) {
    setObjectName(QStringLiteral("redisAclBuilder"));
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(6);

    auto *chipRow = new QHBoxLayout;
    chipRow->setSpacing(6);
    chipRow->addWidget(new QLabel(quesail::trText(QStringLiteral("命令类别")), this));
    static const QStringList kPresets = {
        QStringLiteral("+@read"),
        QStringLiteral("+@write"),
        QStringLiteral("+@admin"),
        QStringLiteral("+@all"),
        QStringLiteral("-@dangerous"),
        QStringLiteral("-@all"),
    };
    for (const QString &preset : kPresets) {
        auto *chip = new QToolButton(this);
        chip->setObjectName(QStringLiteral("redisAclChip_%1").arg(preset));
        chip->setText(preset);
        chip->setCheckable(true);
        chip->setAutoRaise(false);
        chipRow->addWidget(chip);
        ruleChips_.push_back(chip);
        connect(chip, &QToolButton::toggled, this, &RedisAclBuilderWidget::updatePreview);
    }
    chipRow->addStretch(1);
    root->addLayout(chipRow);

    auto *inputs = new QGridLayout;
    inputs->setHorizontalSpacing(8);
    inputs->setVerticalSpacing(6);
    commandInput_ = new quesail::ui::TextInput(this);
    commandInput_->setObjectName(QStringLiteral("redisAclCommandInput"));
    commandInput_->setPlaceholderText(quesail::trText(QStringLiteral("自定义命令或类别，如 +get -flushall")));
    keyPatternInput_ = new quesail::ui::TextInput(this);
    keyPatternInput_->setObjectName(QStringLiteral("redisAclKeyPatternInput"));
    keyPatternInput_->setPlaceholderText(quesail::trText(QStringLiteral("键前缀模式，例如 app:* 或 *")));
    channelPatternInput_ = new quesail::ui::TextInput(this);
    channelPatternInput_->setObjectName(QStringLiteral("redisAclChannelPatternInput"));
    channelPatternInput_->setPlaceholderText(quesail::trText(QStringLiteral("频道模式，例如 events:*")));

    inputs->addWidget(new QLabel(quesail::trText(QStringLiteral("自定义命令")), this), 0, 0);
    inputs->addWidget(commandInput_, 0, 1);
    inputs->addWidget(new QLabel(quesail::trText(QStringLiteral("键模式")), this), 1, 0);
    inputs->addWidget(keyPatternInput_, 1, 1);
    inputs->addWidget(new QLabel(quesail::trText(QStringLiteral("频道模式")), this), 2, 0);
    inputs->addWidget(channelPatternInput_, 2, 1);
    root->addLayout(inputs);

    preview_ = new QPlainTextEdit(this);
    preview_->setObjectName(QStringLiteral("redisAclLivePreview"));
    preview_->setReadOnly(true);
    preview_->setFixedHeight(44);
    applyFixedFont(preview_);
    root->addWidget(preview_);

    auto *actions = new QHBoxLayout;
    actions->setSpacing(6);
    applyCmdBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("应用命令规则")),
                                           "redisAclApplyCommand",
                                           quesail::ui::QuickActionIcon::Protection, this);
    applyCmdBtn_->setProperty("primary", true);
    quesail::ui::setButtonIcon(applyCmdBtn_, quesail::ui::QuickActionIcon::Protection, Qt::white);
    applyKeyBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("添加键模式")),
                                           "redisAclApplyKey",
                                           quesail::ui::QuickActionIcon::Key, this);
    applyChannelBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("添加频道模式")),
                                               "redisAclApplyChannel",
                                               quesail::ui::QuickActionIcon::Message, this);
    resetPatternsBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("重置全部模式")),
                                                "redisAclResetPatterns",
                                                quesail::ui::QuickActionIcon::Undo, this);
    actions->addWidget(applyCmdBtn_);
    actions->addWidget(applyKeyBtn_);
    actions->addWidget(applyChannelBtn_);
    actions->addStretch(1);
    actions->addWidget(resetPatternsBtn_);
    root->addLayout(actions);

    connect(commandInput_, &QLineEdit::textChanged, this, &RedisAclBuilderWidget::updatePreview);
    connect(keyPatternInput_, &QLineEdit::textChanged, this, &RedisAclBuilderWidget::updatePreview);
    connect(channelPatternInput_, &QLineEdit::textChanged, this, &RedisAclBuilderWidget::updatePreview);

    connect(applyCmdBtn_, &QToolButton::clicked, this, [this] {
        const auto changes = quesail::buildRedisAclChanges(principal_, activeCommandRules(), {}, {});
        if (!changes.isEmpty())
            emit applyChangesRequested(changes);
    });
    connect(applyKeyBtn_, &QToolButton::clicked, this, [this] {
        const auto changes = quesail::buildRedisAclChanges(principal_, {}, keyPattern(), {});
        if (!changes.isEmpty())
            emit applyChangesRequested(changes);
    });
    connect(applyChannelBtn_, &QToolButton::clicked, this, [this] {
        const auto changes = quesail::buildRedisAclChanges(principal_, {}, {}, channelPattern());
        if (!changes.isEmpty())
            emit applyChangesRequested(changes);
    });
    connect(resetPatternsBtn_, &QToolButton::clicked, this, [this] {
        quesail::ServerAccountChange c;
        c.action = quesail::AccountAction::Revoke;
        c.principal = principal_;
        c.scope = quesail::AccountScope::RedisKeys;
        emit applyChangesRequested(QVector<quesail::ServerAccountChange>{c});
    });

    refreshThemeStyles();
    updatePreview();
}

void RedisAclBuilderWidget::setPrincipal(const quesail::ServerPrincipal &principal, bool canWrite) {
    principal_ = principal;
    canWrite_ = canWrite && !principal.name.isEmpty() && !principal.fixed;
    applyCmdBtn_->setEnabled(canWrite_);
    applyKeyBtn_->setEnabled(canWrite_);
    applyChannelBtn_->setEnabled(canWrite_);
    resetPatternsBtn_->setEnabled(canWrite_);
    updatePreview();
}

QStringList RedisAclBuilderWidget::activeCommandRules() const {
    QStringList out;
    for (QToolButton *chip : ruleChips_) {
        if (chip->isChecked())
            out << chip->text();
    }
    const QString custom = commandInput_ ? commandInput_->text().trimmed() : QString{};
    if (!custom.isEmpty())
        out << custom.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    return out;
}

QString RedisAclBuilderWidget::keyPattern() const {
    return keyPatternInput_ ? keyPatternInput_->text().trimmed() : QString{};
}

QString RedisAclBuilderWidget::channelPattern() const {
    return channelPatternInput_ ? channelPatternInput_->text().trimmed() : QString{};
}

QString RedisAclBuilderWidget::livePreviewText() const {
    return preview_ ? preview_->toPlainText() : QString{};
}

void RedisAclBuilderWidget::updatePreview() {
    if (!preview_)
        return;
    const QString name = principal_.name.isEmpty() ? QStringLiteral("<user>") : principal_.name;
    QStringList tokens{QStringLiteral("ACL SETUSER"), name};
    for (const QString &rule : activeCommandRules())
        tokens << rule;
    if (!keyPattern().isEmpty())
        tokens << (QLatin1Char('~') + keyPattern());
    if (!channelPattern().isEmpty())
        tokens << (QLatin1Char('&') + channelPattern());
    preview_->setPlainText(tokens.join(QLatin1Char(' ')));
}

void RedisAclBuilderWidget::refreshThemeStyles() {
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;
    const QString chipCss = QStringLiteral(
        "QToolButton { background:%1; color:%2; border:1px solid %3; border-radius:10px; padding:2px 8px; }"
        "QToolButton:checked { background:%4; color:%5; border-color:%6; }")
        .arg(c.bgSubtle, c.textPrimary, c.border, c.accentSoft, c.accentText, c.accentBorder);
    for (QToolButton *chip : ruleChips_)
        chip->setStyleSheet(chipCss);
    if (preview_) {
        QPalette pal = preview_->palette();
        pal.setColor(QPalette::Base, QColor(ed.background));
        pal.setColor(QPalette::Text, QColor(ed.foreground));
        preview_->setPalette(pal);
    }
}

void RedisAclBuilderWidget::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange ||
        event->type() == QEvent::ApplicationPaletteChange) {
        refreshThemeStyles();
    }
}

// ---------------------------------------------------------------------------
// KvAclBuilderWidget
// ---------------------------------------------------------------------------

KvAclBuilderWidget::KvAclBuilderWidget(quesail::AccountEngine engine, QWidget *parent)
    : QWidget(parent), engine_(engine), isNacos_(engine == quesail::AccountEngine::Nacos) {
    setObjectName(QStringLiteral("kvAclBuilder"));
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(6);

    auto *modeRow = new QHBoxLayout;
    modeRow->setSpacing(6);
    if (!isNacos_) {
        auto *modeGroup = new QButtonGroup(this);
        prefixModeBtn_ = new QToolButton(this);
        prefixModeBtn_->setObjectName(QStringLiteral("kvAclModePrefix"));
        prefixModeBtn_->setText(quesail::trText(QStringLiteral("键前缀")));
        prefixModeBtn_->setCheckable(true);
        prefixModeBtn_->setChecked(true);
        exactModeBtn_ = new QToolButton(this);
        exactModeBtn_->setObjectName(QStringLiteral("kvAclModeExact"));
        exactModeBtn_->setText(quesail::trText(QStringLiteral("精确键")));
        exactModeBtn_->setCheckable(true);
        modeGroup->addButton(prefixModeBtn_);
        modeGroup->addButton(exactModeBtn_);
        modeRow->addWidget(prefixModeBtn_);
        modeRow->addWidget(exactModeBtn_);
        connect(modeGroup, &QButtonGroup::buttonClicked, this, &KvAclBuilderWidget::updatePreview);
    }

    auto *permGroup = new QButtonGroup(this);
    const QStringList perms = isNacos_
        ? QStringList{QStringLiteral("r"), QStringLiteral("w"), QStringLiteral("rw")}
        : QStringList{QStringLiteral("READ"), QStringLiteral("WRITE"), QStringLiteral("READWRITE")};
    for (int i = 0; i < int(perms.size()); ++i) {
        auto *chip = new QToolButton(this);
        chip->setObjectName(QStringLiteral("kvAclPerm_%1").arg(perms.at(i)));
        chip->setText(perms.at(i));
        chip->setCheckable(true);
        chip->setChecked(i == 0);
        permGroup->addButton(chip);
        permChips_.push_back(chip);
        modeRow->addWidget(chip);
    }
    modeRow->addStretch(1);
    root->addLayout(modeRow);

    auto *pathRow = new QHBoxLayout;
    pathRow->setSpacing(6);
    pathInput_ = new quesail::ui::TextInput(this);
    pathInput_->setObjectName(isNacos_ ? QStringLiteral("kvAclResourceInput") : QStringLiteral("kvAclPathInput"));
    pathInput_->setPlaceholderText(isNacos_
        ? quesail::trText(QStringLiteral("例如 public:DEFAULT_GROUP:config/app.yaml"))
        : quesail::trText(QStringLiteral("输入前缀或键路径，例如 /app/")));
    pathRow->addWidget(pathInput_, 1);

    grantBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("授权")),
                                        "kvAclGrantBtn",
                                        quesail::ui::QuickActionIcon::Protection, this);
    grantBtn_->setProperty("primary", true);
    quesail::ui::setButtonIcon(grantBtn_, quesail::ui::QuickActionIcon::Protection, Qt::white);
    revokeBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("撤权")),
                                         "kvAclRevokeBtn",
                                         quesail::ui::QuickActionIcon::Remove, this);
    pathRow->addWidget(revokeBtn_);
    pathRow->addWidget(grantBtn_);
    root->addLayout(pathRow);

    previewLabel_ = new QLabel(this);
    previewLabel_->setObjectName(QStringLiteral("kvAclLivePreview"));
    previewLabel_->setProperty("i18nSkip", true);
    root->addWidget(previewLabel_);

    connect(permGroup, &QButtonGroup::buttonClicked, this, &KvAclBuilderWidget::updatePreview);
    connect(pathInput_, &QLineEdit::textChanged, this, &KvAclBuilderWidget::updatePreview);
    connect(grantBtn_, &QToolButton::clicked, this, [this] {
        emit applyChangeRequested(buildChange(quesail::AccountAction::Grant));
    });
    connect(revokeBtn_, &QToolButton::clicked, this, [this] {
        emit applyChangeRequested(buildChange(quesail::AccountAction::Revoke));
    });

    refreshThemeStyles();
    updatePreview();
}

void KvAclBuilderWidget::setPrincipal(const quesail::ServerPrincipal &principal, bool canWrite) {
    principal_ = principal;
    canWrite_ = canWrite && !principal.name.isEmpty() && !principal.fixed;
    grantBtn_->setEnabled(canWrite_);
    revokeBtn_->setEnabled(canWrite_);
    updatePreview();
}

quesail::ServerAccountChange KvAclBuilderWidget::buildChange(quesail::AccountAction action) const {
    quesail::ServerAccountChange c;
    c.action = action;
    c.principal = principal_;
    if (isNacos_)
        c.scope = quesail::AccountScope::NacosResource;
    else
        c.scope = (exactModeBtn_ && exactModeBtn_->isChecked())
            ? quesail::AccountScope::EtcdKey
            : quesail::AccountScope::EtcdPrefix;
    c.object = pathInput_ ? pathInput_->text() : QString{};
    for (QToolButton *chip : permChips_) {
        if (chip->isChecked()) {
            c.privilege = chip->text();
            break;
        }
    }
    return c;
}

QString KvAclBuilderWidget::livePreviewText() const {
    return previewLabel_ ? previewLabel_->text() : QString{};
}

void KvAclBuilderWidget::updatePreview() {
    if (!previewLabel_)
        return;
    const auto c = buildChange(quesail::AccountAction::Grant);
    const QString target = c.object.isEmpty() ? QStringLiteral("<path>") : c.object;
    previewLabel_->setText(QStringLiteral("%1  %2  %3").arg(c.privilege, target, principal_.name));
}

void KvAclBuilderWidget::refreshThemeStyles() {
    const auto &c = quesail::activeThemeSpec().colors;
    const QString chipCss = QStringLiteral(
        "QToolButton { background:%1; color:%2; border:1px solid %3; border-radius:10px; padding:2px 8px; }"
        "QToolButton:checked { background:%4; color:%5; border-color:%6; }")
        .arg(c.bgSubtle, c.textPrimary, c.border, c.accentSoft, c.accentText, c.accentBorder);
    if (prefixModeBtn_) prefixModeBtn_->setStyleSheet(chipCss);
    if (exactModeBtn_) exactModeBtn_->setStyleSheet(chipCss);
    for (QToolButton *chip : permChips_)
        chip->setStyleSheet(chipCss);
    if (previewLabel_) {
        QPalette pal = previewLabel_->palette();
        pal.setColor(QPalette::WindowText, QColor(c.textSecondary));
        previewLabel_->setPalette(pal);
    }
}

void KvAclBuilderWidget::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange ||
        event->type() == QEvent::ApplicationPaletteChange) {
        refreshThemeStyles();
    }
}

// ---------------------------------------------------------------------------
// ExternalIamInfoCard
// ---------------------------------------------------------------------------

ExternalIamInfoCard::ExternalIamInfoCard(const quesail::AccountSurfaceSpec &spec,
                                         const QString &engineName,
                                         QWidget *parent)
    : QWidget(parent) {
    setObjectName(QStringLiteral("externalIamInfoCard"));
    auto *outer = new QVBoxLayout(this);
    outer->addStretch(1);

    card_ = new QWidget(this);
    card_->setObjectName(QStringLiteral("externalIamCardBody"));
    card_->setMaximumWidth(540);
    auto *inner = new QVBoxLayout(card_);
    inner->setContentsMargins(24, 22, 24, 22);
    inner->setSpacing(10);

    badge_ = new QLabel(quesail::trText(spec.familyBadgeKey) + QStringLiteral(" · ") + engineName, card_);
    badge_->setProperty("i18nSkip", true);
    badge_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    inner->addWidget(badge_);

    title_ = new QLabel(quesail::trText(QStringLiteral("本地或云端托管权限")), card_);
    quesail::ui::applyRelativeFont(title_, 2, true);
    inner->addWidget(title_);

    desc_ = new QLabel(spec.descriptionText, card_);
    desc_->setWordWrap(true);
    inner->addWidget(desc_);

    hint_ = new QLabel(quesail::trText(QStringLiteral("此类数据源不使用数据库内建账号与角色表，请通过操作系统文件权限或云平台 IAM / RBAC 策略进行管理。")), card_);
    hint_->setWordWrap(true);
    inner->addWidget(hint_);

    outer->addWidget(card_, 0, Qt::AlignHCenter);
    outer->addStretch(2);
    refreshThemeStyles();
}

void ExternalIamInfoCard::refreshThemeStyles() {
    const auto &c = quesail::activeThemeSpec().colors;
    if (card_) {
        card_->setStyleSheet(QStringLiteral(
            "QWidget#externalIamCardBody { background:%1; border:1px solid %2; border-radius:10px; }")
            .arg(c.bgSurface, c.border));
    }
    if (badge_) {
        badge_->setStyleSheet(QStringLiteral(
            "QLabel { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:2px 8px; }")
            .arg(c.accentSoft, c.accentText, c.accentBorder));
    }
    if (hint_) {
        QPalette pal = hint_->palette();
        pal.setColor(QPalette::WindowText, QColor(c.textSecondary));
        hint_->setPalette(pal);
    }
}

void ExternalIamInfoCard::changeEvent(QEvent *event) {
    QWidget::changeEvent(event);
    if (event->type() == QEvent::PaletteChange ||
        event->type() == QEvent::ApplicationPaletteChange) {
        refreshThemeStyles();
    }
}

// ---------------------------------------------------------------------------
// CompactStackedWidget
// ---------------------------------------------------------------------------

CompactStackedWidget::CompactStackedWidget(QWidget *parent) : QStackedWidget(parent) {
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    connect(this, &QStackedWidget::currentChanged, this, [this](int) {
        updateGeometry();
    });
}

namespace {

QSize effectiveChildHint(const QWidget *w, bool minimum) {
    QSize s = minimum ? w->minimumSizeHint() : w->sizeHint();
    if (s.width() < 0)
        s.setWidth(w->minimumWidth() > 0 ? w->minimumWidth() : 0);
    if (s.height() < 0)
        s.setHeight(w->minimumHeight() > 0 ? w->minimumHeight() : 0);
    if (w->minimumWidth() > 0 && s.width() < w->minimumWidth())
        s.setWidth(w->minimumWidth());
    if (w->maximumWidth() < QWIDGETSIZE_MAX && s.width() > w->maximumWidth())
        s.setWidth(w->maximumWidth());
    if (w->minimumHeight() > 0 && s.height() < w->minimumHeight())
        s.setHeight(w->minimumHeight());
    if (w->maximumHeight() < QWIDGETSIZE_MAX && s.height() > w->maximumHeight())
        s.setHeight(w->maximumHeight());
    return s;
}

} // namespace

QSize CompactStackedWidget::sizeHint() const {
    if (QWidget *cur = currentWidget())
        return effectiveChildHint(cur, false);
    return QStackedWidget::sizeHint();
}

QSize CompactStackedWidget::minimumSizeHint() const {
    if (QWidget *cur = currentWidget())
        return effectiveChildHint(cur, true);
    return QStackedWidget::minimumSizeHint();
}

// ---------------------------------------------------------------------------
// AccountPermissionSearchBar
// ---------------------------------------------------------------------------

AccountPermissionSearchBar::AccountPermissionSearchBar(QPlainTextEdit *target,
                                                       const QString &inputObjectName,
                                                       QWidget *parent)
    : QWidget(parent), target_(target) {
    auto *row = new QHBoxLayout(this);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(4);

    input_ = new quesail::ui::TextInput(this);
    input_->setObjectName(inputObjectName);
    input_->setPlaceholderText(quesail::trText(QStringLiteral("搜索权限")));
    input_->setClearButtonEnabled(true);
    input_->addAction(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Search, false),
                      QLineEdit::LeadingPosition);
    input_->setMinimumWidth(170);
    input_->setMaximumWidth(240);
    row->addWidget(input_);

    countLabel_ = new QLabel(this);
    countLabel_->setObjectName(QStringLiteral("muted"));
    countLabel_->setProperty("i18nSkip", true);
    countLabel_->setTextFormat(Qt::PlainText);
    countLabel_->hide();
    row->addWidget(countLabel_);

    prevBtn_ = new QToolButton(this);
    prevBtn_->setIcon(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Up, false));
    prevBtn_->setAutoRaise(true);
    prevBtn_->setFixedSize(22, 22);
    prevBtn_->setCursor(Qt::PointingHandCursor);
    prevBtn_->hide();
    row->addWidget(prevBtn_);

    nextBtn_ = new QToolButton(this);
    nextBtn_->setIcon(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Down, false));
    nextBtn_->setAutoRaise(true);
    nextBtn_->setFixedSize(22, 22);
    nextBtn_->setCursor(Qt::PointingHandCursor);
    nextBtn_->hide();
    row->addWidget(nextBtn_);

    connect(input_, &QLineEdit::textChanged, this, [this] {
        activeIndex_ = 0;
        refreshHighlights(true);
    });
    connect(input_, &QLineEdit::returnPressed, this, [this] {
        stepMatch((QApplication::keyboardModifiers() & Qt::ShiftModifier) ? -1 : 1);
    });
    connect(prevBtn_, &QToolButton::clicked, this, [this] { stepPrevious(); });
    connect(nextBtn_, &QToolButton::clicked, this, [this] { stepNext(); });
    if (target_) {
        connect(target_, &QPlainTextEdit::textChanged, this, [this] {
            refreshHighlights(false);
        });
    }
    quesail::ui::bindThemeRefresh(this, [this] { refreshHighlights(false); });
}

void AccountPermissionSearchBar::stepNext() {
    stepMatch(1);
}

void AccountPermissionSearchBar::stepPrevious() {
    stepMatch(-1);
}

void AccountPermissionSearchBar::stepMatch(int delta) {
    if (matchPositions_.isEmpty())
        return;
    const int n = int(matchPositions_.size());
    activeIndex_ = (activeIndex_ + delta % n + n) % n;
    refreshHighlights(true);
}

void AccountPermissionSearchBar::refreshHighlights(bool scrollToActive) {
    if (!target_ || !input_)
        return;
    const QString query = input_->text().trimmed();
    matchPositions_.clear();
    if (query.isEmpty()) {
        activeIndex_ = -1;
        target_->setExtraSelections({});
        countLabel_->hide();
        prevBtn_->hide();
        nextBtn_->hide();
        return;
    }

    QTextDocument *doc = target_->document();
    QTextCursor finder(doc);
    constexpr int kMaxMatches = 10000;
    while (int(matchPositions_.size()) < kMaxMatches) {
        finder = doc->find(query, finder);
        if (finder.isNull() || finder.selectionEnd() <= finder.selectionStart())
            break;
        matchPositions_.push_back(finder.selectionStart());
    }

    if (matchPositions_.isEmpty()) {
        activeIndex_ = -1;
        target_->setExtraSelections({});
        countLabel_->setText(quesail::trText(QStringLiteral("无匹配")));
        countLabel_->show();
        prevBtn_->hide();
        nextBtn_->hide();
        return;
    }

    if (activeIndex_ < 0 || activeIndex_ >= int(matchPositions_.size()))
        activeIndex_ = 0;
    const int activePos = matchPositions_.at(activeIndex_);

    QList<QTextEdit::ExtraSelection> selections;
    quesail::ui::appendPlainTextSearchSelections(doc, query, activePos, selections, Qt::CaseInsensitive, kMaxMatches);
    target_->setExtraSelections(selections);

    countLabel_->setText(QStringLiteral("%1/%2").arg(activeIndex_ + 1).arg(int(matchPositions_.size())));
    countLabel_->show();
    const bool multi = int(matchPositions_.size()) > 1;
    prevBtn_->setVisible(multi);
    nextBtn_->setVisible(multi);

    if (scrollToActive) {
        QTextCursor cursor = target_->textCursor();
        cursor.setPosition(activePos);
        target_->setTextCursor(cursor);
        target_->ensureCursorVisible();
    }
}
