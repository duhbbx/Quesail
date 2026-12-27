// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "read_only_guard_dialog.hpp"

#include "chrome_buttons.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QAbstractItemModel>
#include <QApplication>
#include <QClipboard>
#include <QEvent>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QMouseEvent>
#include <QPointer>
#include <QScrollArea>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr int kMaxDisplayedStatementCards = 20;

QString environmentBadgeColors(ConnectionEnvironment env, const ThemeColorTokens &c,
                               QString *bgOut, QString *fgOut) {
    switch (env) {
    case ConnectionEnvironment::Production:
        *bgOut = c.badgeProdBg;
        *fgOut = c.badgeProdFg;
        return trText(connectionEnvironmentLabel(env));
    case ConnectionEnvironment::Staging:
        *bgOut = c.badgeStagingBg;
        *fgOut = c.badgeStagingFg;
        return trText(connectionEnvironmentLabel(env));
    case ConnectionEnvironment::Testing:
        *bgOut = c.badgeTestBg;
        *fgOut = c.badgeTestFg;
        return trText(connectionEnvironmentLabel(env));
    case ConnectionEnvironment::Development:
        *bgOut = c.badgeDevBg;
        *fgOut = c.badgeDevFg;
        return trText(connectionEnvironmentLabel(env));
    case ConnectionEnvironment::Unspecified:
        break;
    }
    return {};
}

QString formatScope(const QString &db, const QString &schema) {
    QStringList parts;
    if (!db.trimmed().isEmpty())
        parts << db.trimmed();
    if (!schema.trimmed().isEmpty() && schema.trimmed() != db.trimmed())
        parts << schema.trimmed();
    return parts.join(QStringLiteral(" / "));
}

class ReadOnlyGridGuardFilter final : public QObject {
public:
    ReadOnlyGridGuardFilter(QTableView *grid,
                            ReadOnlyCellContextResolver resolver,
                            ReadOnlyGuardPresenter presenter)
        : QObject(grid),
          grid_(grid),
          resolver_(std::move(resolver)),
          presenter_(std::move(presenter)) {}

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (!grid_ || !resolver_)
            return QObject::eventFilter(watched, event);

        if (watched == grid_->viewport() && event->type() == QEvent::MouseButtonDblClick) {
            const auto *me = static_cast<QMouseEvent *>(event);
            if (me->button() != Qt::LeftButton ||
                me->modifiers().testFlag(Qt::ControlModifier) ||
                me->modifiers().testFlag(Qt::MetaModifier)) {
                return false;
            }
            const QModelIndex idx = grid_->indexAt(me->pos());
            if (!idx.isValid() || isCellEditable(idx))
                return false;
            return trigger(idx, trText(QStringLiteral("双击编辑单元格")));
        }

        if (watched == grid_ && event->type() == QEvent::KeyPress) {
            const auto *ke = static_cast<QKeyEvent *>(event);
            const QModelIndex idx = grid_->currentIndex();
            if (!idx.isValid() || isCellEditable(idx))
                return false;
            if (ke->key() == Qt::Key_F2 || ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter)
                return trigger(idx, trText(QStringLiteral("键盘编辑单元格")));
            if (ke->key() == Qt::Key_Delete || ke->key() == Qt::Key_Backspace)
                return trigger(idx, trText(QStringLiteral("删除或清空单元格")));
            if (ke->matches(QKeySequence::Paste))
                return trigger(idx, trText(QStringLiteral("粘贴数据到单元格")));
        }

        return QObject::eventFilter(watched, event);
    }

private:
    bool isCellEditable(const QModelIndex &idx) const {
        if (!grid_)
            return false;
        if (grid_->editTriggers() == QAbstractItemView::NoEditTriggers)
            return false;
        return (idx.flags() & Qt::ItemIsEditable) != 0;
    }

    bool trigger(const QModelIndex &idx, const QString &actionLabel) {
        const auto ctx = resolver_(idx, actionLabel);
        if (!ctx.has_value())
            return false;
        if (presenter_)
            presenter_(grid_, *ctx);
        else
            ReadOnlyGuardDialog::showCellEditBlocked(grid_, *ctx);
        return true;
    }

    QPointer<QTableView> grid_;
    ReadOnlyCellContextResolver resolver_;
    ReadOnlyGuardPresenter presenter_;
};

QString headerColumnName(const QAbstractItemModel *model, int column) {
    if (!model || column < 0 || column >= model->columnCount())
        return {};
    const QString raw = model->headerData(column, Qt::Horizontal, Qt::DisplayRole).toString();
    return raw.section(QLatin1Char('\n'), 0, 0).trimmed();
}

} // namespace

ReadOnlyGuardDialog::ReadOnlyGuardDialog(Mode mode, QWidget *parent)
    : Dialog(parent), mode_(mode) {
    setObjectName(mode == Mode::CellEdit
                      ? QStringLiteral("readOnlyCellEditDialog")
                      : QStringLiteral("readOnlySqlBlockedDialog"));
    setModal(true);
    setMinimumWidth(500);
    resize(540, mode == Mode::SqlBlocked ? 480 : 320);
}

ReadOnlyGuardDialog *ReadOnlyGuardDialog::createCellEditBlocked(QWidget *parent,
                                                                const ReadOnlyCellEditContext &ctx) {
    auto *dlg = new ReadOnlyGuardDialog(Mode::CellEdit, parent);
    dlg->buildUi(ctx, {}, {}, {}, {});
    return dlg;
}

ReadOnlyGuardDialog *ReadOnlyGuardDialog::createSqlBlocked(
    QWidget *parent,
    const ConnectionProfile &profile,
    const QString &schema,
    const QVector<ReadOnlyBlockedStatement> &statements,
    const QString &rawSql) {
    auto *dlg = new ReadOnlyGuardDialog(Mode::SqlBlocked, parent);
    dlg->buildUi({}, profile, schema, statements, rawSql);
    return dlg;
}

void ReadOnlyGuardDialog::showCellEditBlocked(QWidget *parent, const ReadOnlyCellEditContext &ctx) {
    ReadOnlyGuardDialog dlg(Mode::CellEdit, parent);
    dlg.buildUi(ctx, {}, {}, {}, {});
    dlg.exec();
}

void ReadOnlyGuardDialog::showSqlBlocked(QWidget *parent,
                                         const ConnectionProfile &profile,
                                         const QString &schema,
                                         const QVector<ReadOnlyBlockedStatement> &statements,
                                         const QString &rawSql) {
    ReadOnlyGuardDialog dlg(Mode::SqlBlocked, parent);
    dlg.buildUi({}, profile, schema, statements, rawSql);
    dlg.exec();
}

void ReadOnlyGuardDialog::buildUi(const ReadOnlyCellEditContext &cellCtx,
                                  const ConnectionProfile &sqlProfile,
                                  const QString &sqlSchema,
                                  const QVector<ReadOnlyBlockedStatement> &statements,
                                  const QString &rawSql) {
    const bool isCell = (mode_ == Mode::CellEdit);
    const QString connName = isCell ? cellCtx.connectionName : sqlProfile.name;
    const DatabaseKind driver = isCell ? cellCtx.driver : sqlProfile.driver;
    environment_ = isCell ? cellCtx.environment : sqlProfile.environment;
    production_ = (environment_ == ConnectionEnvironment::Production);

    setWindowTitle(isCell ? trText(QStringLiteral("只读连接无法编辑数据"))
                          : trText(QStringLiteral("只读连接已拦截写入语句")));

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(12);

    // 1. Hero Banner
    heroBanner_ = new QFrame(this);
    heroBanner_->setObjectName(QStringLiteral("readOnlyHeroBanner"));
    auto *heroLayout = new QHBoxLayout(heroBanner_);
    heroLayout->setContentsMargins(14, 12, 14, 12);
    heroLayout->setSpacing(12);

    heroIconBox_ = new QFrame(heroBanner_);
    heroIconBox_->setFixedSize(40, 40);
    auto *iconBoxLay = new QVBoxLayout(heroIconBox_);
    iconBoxLay->setContentsMargins(0, 0, 0, 0);
    iconBoxLay->setAlignment(Qt::AlignCenter);
    heroIconLabel_ = new QLabel(heroIconBox_);
    heroIconLabel_->setAlignment(Qt::AlignCenter);
    iconBoxLay->addWidget(heroIconLabel_);
    heroLayout->addWidget(heroIconBox_, 0, Qt::AlignVCenter);

    auto *heroTextLay = new QVBoxLayout;
    heroTextLay->setContentsMargins(0, 0, 0, 0);
    heroTextLay->setSpacing(3);
    heroTitle_ = new QLabel(isCell ? trText(QStringLiteral("当前连接为只读模式，无法修改单元格"))
                                   : trText(QStringLiteral("当前连接为只读模式，已拦截写入操作")),
                            heroBanner_);
    heroTitle_->setObjectName(QStringLiteral("readOnlyHeroTitle"));
    heroTitle_->setWordWrap(true);
    heroSubtitle_ = new QLabel(
        isCell ? trText(QStringLiteral("为防止误改数据，只读连接已禁用单元格编辑、删除与粘贴写入。"))
               : trText(QStringLiteral("检测到 DDL、DML 或管理写语句，本次运行未向数据库发送任何语句。")),
        heroBanner_);
    heroSubtitle_->setObjectName(QStringLiteral("readOnlyHeroSubtitle"));
    heroSubtitle_->setWordWrap(true);
    heroTextLay->addWidget(heroTitle_);
    heroTextLay->addWidget(heroSubtitle_);
    heroLayout->addLayout(heroTextLay, 1);

    auto *pillCol = new QVBoxLayout;
    pillCol->setContentsMargins(0, 0, 0, 0);
    pillCol->setSpacing(4);
    pillCol->setAlignment(Qt::AlignRight | Qt::AlignTop);
    heroPill_ = new QLabel(trText(QStringLiteral("只读保护")), heroBanner_);
    heroPill_->setObjectName(QStringLiteral("readOnlyHeroPill"));
    heroPill_->setAlignment(Qt::AlignCenter);
    pillCol->addWidget(heroPill_, 0, Qt::AlignRight);
    if (environment_ != ConnectionEnvironment::Unspecified) {
        envPill_ = new QLabel(trText(connectionEnvironmentLabel(environment_)), heroBanner_);
        envPill_->setObjectName(QStringLiteral("readOnlyEnvPill"));
        envPill_->setAlignment(Qt::AlignCenter);
        pillCol->addWidget(envPill_, 0, Qt::AlignRight);
    }
    heroLayout->addLayout(pillCol, 0);
    root->addWidget(heroBanner_);

    // 2. Context Metadata Card
    metaCard_ = new QFrame(this);
    metaCard_->setObjectName(QStringLiteral("readOnlyMetaCard"));
    auto *metaGrid = new QGridLayout(metaCard_);
    metaGrid->setContentsMargins(14, 10, 14, 10);
    metaGrid->setHorizontalSpacing(14);
    metaGrid->setVerticalSpacing(7);
    metaGrid->setColumnStretch(1, 1);

    int row = 0;
    auto addMetaRow = [&](const QString &keyText, QWidget *valWidget) {
        auto *keyLbl = new QLabel(keyText, metaCard_);
        keyLbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        metaKeys_.push_back(keyLbl);
        metaGrid->addWidget(keyLbl, row, 0);
        metaGrid->addWidget(valWidget, row, 1);
        ++row;
    };

    auto *connRow = new QWidget(metaCard_);
    auto *connRowLay = new QHBoxLayout(connRow);
    connRowLay->setContentsMargins(0, 0, 0, 0);
    connRowLay->setSpacing(6);
    if (driver != DatabaseKind::Unknown) {
        auto *drvIcon = new QLabel(connRow);
        drvIcon->setPixmap(databaseIcon(driver).pixmap(QSize(16, 16)));
        connRowLay->addWidget(drvIcon);
    }
    auto *connNameLbl = new QLabel(connName.isEmpty() ? trText(QStringLiteral("未命名连接")) : connName, connRow);
    connNameLbl->setProperty("i18nSkip", true);
    connNameLbl->setTextFormat(Qt::PlainText);
    metaValues_.push_back(connNameLbl);
    connRowLay->addWidget(connNameLbl);
    readOnlyTag_ = new QLabel(trText(QStringLiteral("只读")), connRow);
    readOnlyTag_->setObjectName(QStringLiteral("readOnlyMetaTag"));
    connRowLay->addWidget(readOnlyTag_);
    connRowLay->addStretch();
    addMetaRow(trText(QStringLiteral("目标连接")), connRow);

    const QString scopeText = isCell ? formatScope(cellCtx.database, cellCtx.schema)
                                     : formatScope(sqlProfile.database, sqlSchema);
    if (!scopeText.isEmpty()) {
        auto *scopeLbl = new QLabel(scopeText, metaCard_);
        scopeLbl->setProperty("i18nSkip", true);
        scopeLbl->setTextFormat(Qt::PlainText);
        scopeLbl->setWordWrap(true);
        metaValues_.push_back(scopeLbl);
        addMetaRow(trText(QStringLiteral("库 / Schema")), scopeLbl);
    }

    if (isCell) {
        QStringList posParts;
        posParts << (cellCtx.tableName.trimmed().isEmpty()
                         ? trText(QStringLiteral("查询结果"))
                         : cellCtx.tableName.trimmed());
        if (cellCtx.rowNumber > 0)
            posParts << trText(QStringLiteral("第 %1 行")).arg(cellCtx.rowNumber);
        if (!cellCtx.columnName.trimmed().isEmpty())
            posParts << cellCtx.columnName.trimmed();
        auto *posLbl = new QLabel(posParts.join(QStringLiteral(" · ")), metaCard_);
        posLbl->setProperty("i18nSkip", true);
        posLbl->setTextFormat(Qt::PlainText);
        posLbl->setWordWrap(true);
        metaValues_.push_back(posLbl);
        addMetaRow(trText(QStringLiteral("目标位置")), posLbl);

        if (!cellCtx.attemptedAction.trimmed().isEmpty()) {
            auto *actLbl = new QLabel(cellCtx.attemptedAction.trimmed(), metaCard_);
            actLbl->setTextFormat(Qt::PlainText);
            metaValues_.push_back(actLbl);
            addMetaRow(trText(QStringLiteral("尝试操作")), actLbl);
        }
    } else {
        int ddlCount = 0;
        int dmlCount = 0;
        int adminCount = 0;
        for (const auto &stmt : statements) {
            if (stmt.category == ReadOnlyBlockCategory::Ddl)
                ++ddlCount;
            else if (stmt.category == ReadOnlyBlockCategory::Dml)
                ++dmlCount;
            else
                ++adminCount;
        }
        QStringList parts;
        if (ddlCount > 0)
            parts << trText(QStringLiteral("DDL %1 条")).arg(ddlCount);
        if (dmlCount > 0)
            parts << trText(QStringLiteral("DML %1 条")).arg(dmlCount);
        if (adminCount > 0)
            parts << trText(QStringLiteral("管理写操作 %1 条")).arg(adminCount);
        const QString summary = parts.isEmpty()
            ? trText(QStringLiteral("共拦截 %1 条语句")).arg(statements.size())
            : trText(QStringLiteral("共拦截 %1 条语句（%2）")).arg(statements.size()).arg(parts.join(QStringLiteral(" · ")));
        auto *sumLbl = new QLabel(summary, metaCard_);
        sumLbl->setTextFormat(Qt::PlainText);
        sumLbl->setWordWrap(true);
        metaValues_.push_back(sumLbl);
        addMetaRow(trText(QStringLiteral("拦截汇总")), sumLbl);
    }

    root->addWidget(metaCard_);

    // 3. Blocked Statements List (SQL mode)
    if (!isCell && !statements.isEmpty()) {
        statementsFrame_ = new QFrame(this);
        statementsFrame_->setObjectName(QStringLiteral("readOnlyStatementsFrame"));
        auto *frameLay = new QVBoxLayout(statementsFrame_);
        frameLay->setContentsMargins(0, 0, 0, 0);
        frameLay->setSpacing(0);

        auto *scroll = new QScrollArea(statementsFrame_);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setMaximumHeight(210);
        scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

        auto *listHost = new QWidget(scroll);
        listHost->setObjectName(QStringLiteral("readOnlyStatementsList"));
        auto *listLay = new QVBoxLayout(listHost);
        listLay->setContentsMargins(0, 0, 4, 0);
        listLay->setSpacing(6);

        const QFont monoFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        const int shown = qMin(int(statements.size()), kMaxDisplayedStatementCards);
        statementCardCount_ = shown;
        for (int i = 0; i < shown; ++i) {
            const auto &st = statements.at(i);
            auto *card = new QFrame(listHost);
            card->setObjectName(QStringLiteral("readOnlyStatementCard"));
            card->setProperty("blockCategory", int(st.category));
            auto *cardLay = new QVBoxLayout(card);
            cardLay->setContentsMargins(10, 8, 10, 8);
            cardLay->setSpacing(4);

            auto *headRow = new QHBoxLayout;
            headRow->setContentsMargins(0, 0, 0, 0);
            headRow->setSpacing(8);
            auto *catBadge = new QLabel(readOnlyBlockCategoryLabel(st.category), card);
            catBadge->setProperty("blockCategory", int(st.category));
            headRow->addWidget(catBadge);

            const QString opDesc = st.target.isEmpty()
                                       ? st.verb
                                       : (st.verb + QLatin1Char(' ') + st.target);
            const QString headText = trText(QStringLiteral("第 %1 条 · 第 %2 行 · %3"))
                                         .arg(st.statementIndex)
                                         .arg(st.line)
                                         .arg(opDesc);
            auto *headLbl = new QLabel(headText, card);
            headLbl->setTextFormat(Qt::PlainText);
            headLbl->setWordWrap(true);
            headRow->addWidget(headLbl, 1);
            cardLay->addLayout(headRow);

            auto *snipLbl = new QLabel(st.snippet, card);
            snipLbl->setProperty("i18nSkip", true);
            snipLbl->setTextFormat(Qt::PlainText);
            snipLbl->setFont(monoFont);
            snipLbl->setWordWrap(true);
            snipLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
            cardLay->addWidget(snipLbl);

            statementCards_.push_back(card);
            statementCategoryBadges_.push_back(catBadge);
            statementHeaders_.push_back(headLbl);
            statementSnippets_.push_back(snipLbl);
            listLay->addWidget(card);
        }

        if (statements.size() > shown) {
            overflowLabel_ = new QLabel(
                trText(QStringLiteral("另有 %1 条被拦截语句未展开显示")).arg(int(statements.size()) - shown),
                listHost);
            overflowLabel_->setAlignment(Qt::AlignCenter);
            listLay->addWidget(overflowLabel_);
        }
        listLay->addStretch();
        scroll->setWidget(listHost);
        frameLay->addWidget(scroll);
        root->addWidget(statementsFrame_, 1);
    }

    // 4. Guidance Callout
    guidanceCard_ = new QFrame(this);
    guidanceCard_->setObjectName(QStringLiteral("readOnlyGuidanceCard"));
    auto *guideLay = new QHBoxLayout(guidanceCard_);
    guideLay->setContentsMargins(12, 9, 12, 9);
    guideLay->setSpacing(9);
    guidanceIconLabel_ = new QLabel(guidanceCard_);
    guideLay->addWidget(guidanceIconLabel_, 0, Qt::AlignTop);
    guidanceText_ = new QLabel(
        trText(QStringLiteral("如需执行修改或写入操作，请在左侧连接列表中右键该连接，打开「编辑连接 → 高级」取消勾选「只读连接」，或切换到可写连接后重试。")),
        guidanceCard_);
    guidanceText_->setWordWrap(true);
    guideLay->addWidget(guidanceText_, 1);
    root->addWidget(guidanceCard_);

    // 5. Footer
    auto *footer = new QHBoxLayout;
    footer->setContentsMargins(0, 2, 0, 0);
    footer->setSpacing(8);
    if (!isCell && !rawSql.trimmed().isEmpty()) {
        copyBtn_ = new PushButton(trText(QStringLiteral("复制被拦截 SQL")), this);
        copyBtn_->setObjectName(QStringLiteral("copyBlockedSqlBtn"));
        copyBtn_->setIcon(quickActionIcon(QuickActionIcon::Copy, false));
        footer->addWidget(copyBtn_);
        copyFeedback_ = new QLabel(this);
        copyFeedback_->setObjectName(QStringLiteral("copyBlockedSqlFeedback"));
        copyFeedback_->hide();
        footer->addWidget(copyFeedback_);
        connect(copyBtn_, &QPushButton::clicked, this, [this, rawSql] {
            if (QClipboard *cb = QApplication::clipboard())
                cb->setText(rawSql);
            if (copyFeedback_) {
                copyFeedback_->setText(trText(QStringLiteral("已复制到剪贴板")));
                copyFeedback_->show();
                QTimer::singleShot(2500, copyFeedback_, [lbl = QPointer<QLabel>(copyFeedback_)] {
                    if (lbl)
                        lbl->hide();
                });
            }
        });
    }
    footer->addStretch();
    okBtn_ = new PushButton(trText(QStringLiteral("我知道了")), this);
    okBtn_->setObjectName(QStringLiteral("readOnlyGuardOkBtn"));
    okBtn_->setProperty("primary", true);
    okBtn_->setAutoDefault(true);
    okBtn_->setDefault(true);
    connect(okBtn_, &QPushButton::clicked, this, &QDialog::accept);
    footer->addWidget(okBtn_);
    root->addLayout(footer);

    bindThemeRefresh(this, [this] { applyTheme(); });
    applyTheme();
    okBtn_->setFocus();
}

void ReadOnlyGuardDialog::applyTheme() {
    const auto &spec = activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;

    const QString toneBg = production_ ? c.badgeProdBg : c.badgeStagingBg;
    const QString toneFg = production_ ? c.badgeProdFg : c.badgeStagingFg;

    setStyleSheet(QStringLiteral("QDialog { background:%1; }").arg(c.bgSurface));

    if (heroBanner_) {
        heroBanner_->setStyleSheet(
            QStringLiteral("QFrame#readOnlyHeroBanner { background:%1; border:1px solid %2; border-radius:8px; }")
                .arg(toneBg, toneFg));
    }
    if (heroIconBox_) {
        heroIconBox_->setStyleSheet(
            QStringLiteral("QFrame { background:%1; border:1px solid %2; border-radius:10px; }")
                .arg(c.bgSurface, toneFg));
    }
    if (heroIconLabel_) {
        heroIconLabel_->setPixmap(
            quickActionIcon(QuickActionIcon::Protection, false, QColor(toneFg)).pixmap(QSize(22, 22)));
    }
    if (heroTitle_) {
        heroTitle_->setStyleSheet(
            QStringLiteral("QLabel { color:%1; font-size:15px; font-weight:600; background:transparent; }")
                .arg(c.textPrimary));
    }
    if (heroSubtitle_) {
        heroSubtitle_->setStyleSheet(
            QStringLiteral("QLabel { color:%1; font-size:12px; background:transparent; }")
                .arg(c.textSecondary));
    }
    if (heroPill_) {
        heroPill_->setStyleSheet(
            QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %2; "
                           "border-radius:9px; padding:1px 8px; font-size:11px; font-weight:600; }")
                .arg(c.bgSurface, toneFg));
    }
    if (envPill_) {
        QString eBg = c.bgSubtle;
        QString eFg = c.textSecondary;
        environmentBadgeColors(environment_, c, &eBg, &eFg);
        envPill_->setStyleSheet(
            QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %2; "
                           "border-radius:9px; padding:1px 8px; font-size:11px; font-weight:600; }")
                .arg(eBg, eFg));
    }

    if (metaCard_) {
        metaCard_->setStyleSheet(
            QStringLiteral("QFrame#readOnlyMetaCard { background:%1; border:1px solid %2; border-radius:8px; }")
                .arg(c.bgSubtle, c.border));
    }
    for (auto *lbl : metaKeys_) {
        lbl->setStyleSheet(
            QStringLiteral("QLabel { color:%1; font-size:12px; background:transparent; }").arg(c.textSecondary));
    }
    for (auto *lbl : metaValues_) {
        lbl->setStyleSheet(
            QStringLiteral("QLabel { color:%1; font-size:12px; font-weight:500; background:transparent; }")
                .arg(c.textPrimary));
    }
    if (readOnlyTag_) {
        readOnlyTag_->setStyleSheet(
            QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %2; "
                           "border-radius:8px; padding:0px 6px; font-size:10px; font-weight:600; }")
                .arg(toneBg, toneFg));
    }

    if (statementsFrame_) {
        statementsFrame_->setStyleSheet(QStringLiteral("QFrame { background:transparent; border:none; }"));
        if (auto *listHost = statementsFrame_->findChild<QWidget *>(QStringLiteral("readOnlyStatementsList")))
            listHost->setStyleSheet(QStringLiteral("QWidget#readOnlyStatementsList { background:transparent; }"));
    }
    for (int i = 0; i < statementCards_.size(); ++i) {
        const auto cat = static_cast<ReadOnlyBlockCategory>(
            statementCards_.at(i)->property("blockCategory").toInt());
        QString catBg = c.badgeStagingBg;
        QString catFg = c.badgeStagingFg;
        if (cat == ReadOnlyBlockCategory::Ddl) {
            catBg = c.badgeProdBg;
            catFg = c.badgeProdFg;
        } else if (cat == ReadOnlyBlockCategory::DclOrAdmin) {
            catBg = c.badgeTestBg;
            catFg = c.badgeTestFg;
        }
        statementCards_.at(i)->setStyleSheet(
            QStringLiteral("QFrame#readOnlyStatementCard { background:%1; border:1px solid %2; border-radius:7px; }")
                .arg(c.bgSubtle, c.border));
        statementCategoryBadges_.at(i)->setStyleSheet(
            QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %2; "
                           "border-radius:6px; padding:1px 6px; font-size:10px; font-weight:600; }")
                .arg(catBg, catFg));
        statementHeaders_.at(i)->setStyleSheet(
            QStringLiteral("QLabel { color:%1; font-size:12px; font-weight:600; background:transparent; }")
                .arg(c.textPrimary));
        statementSnippets_.at(i)->setStyleSheet(
            QStringLiteral("QLabel { color:%1; background:%2; border:1px solid %3; "
                           "border-radius:4px; padding:4px 6px; font-size:11px; }")
                .arg(ed.foreground, ed.background, c.borderSubtle));
    }
    if (overflowLabel_) {
        overflowLabel_->setStyleSheet(
            QStringLiteral("QLabel { color:%1; font-size:11px; background:transparent; }").arg(c.textMuted));
    }

    if (guidanceCard_) {
        guidanceCard_->setStyleSheet(
            QStringLiteral("QFrame#readOnlyGuidanceCard { background:%1; border:1px solid %2; border-radius:8px; }")
                .arg(c.bgSubtle, c.borderSubtle));
    }
    if (guidanceIconLabel_) {
        guidanceIconLabel_->setPixmap(
            quickActionIcon(QuickActionIcon::Info, false, QColor(c.accent)).pixmap(QSize(16, 16)));
    }
    if (guidanceText_) {
        guidanceText_->setStyleSheet(
            QStringLiteral("QLabel { color:%1; font-size:12px; background:transparent; }").arg(c.textSecondary));
    }
    if (copyFeedback_) {
        copyFeedback_->setStyleSheet(
            QStringLiteral("QLabel { color:%1; font-size:11px; background:transparent; }").arg(c.success));
    }
}

void installReadOnlyGridGuard(QTableView *grid,
                              ReadOnlyCellContextResolver resolver,
                              ReadOnlyGuardPresenter presenter) {
    if (!grid || !grid->viewport() || !resolver)
        return;
    if (grid->property("_quesailReadOnlyGuardInstalled").toBool())
        return;
    grid->setProperty("_quesailReadOnlyGuardInstalled", true);
    auto *filter = new ReadOnlyGridGuardFilter(grid, std::move(resolver), std::move(presenter));
    grid->installEventFilter(filter);
    grid->viewport()->installEventFilter(filter);
}

void bindReadOnlyGridGuardForQueryPane(QTableView *grid, const QWidget *pane) {
    if (!grid || !pane)
        return;
    QPointer<const QWidget> guardedPane(pane);
    QPointer<QTableView> guardedGrid(grid);
    installReadOnlyGridGuard(
        grid,
        [guardedPane, guardedGrid](const QModelIndex &idx,
                                   const QString &actionLabel) -> std::optional<ReadOnlyCellEditContext> {
            if (!guardedPane || !guardedGrid)
                return std::nullopt;
            if (!guardedPane->property("quesailReadOnlyConn").toBool())
                return std::nullopt;
            ReadOnlyCellEditContext ctx;
            ctx.connectionName = guardedPane->property("quesailConnName").toString();
            ctx.driver = static_cast<DatabaseKind>(guardedPane->property("quesailConnDriver").toInt());
            ctx.environment = static_cast<ConnectionEnvironment>(guardedPane->property("quesailConnEnv").toInt());
            ctx.database = guardedPane->property("quesailConnDb").toString();
            ctx.schema = guardedPane->property("quesailConnSchema").toString();
            ctx.columnName = headerColumnName(guardedGrid->model(), idx.column());
            ctx.rowNumber = idx.row() + 1;
            ctx.attemptedAction = actionLabel;
            return ctx;
        });
}

} // namespace quesail::ui
