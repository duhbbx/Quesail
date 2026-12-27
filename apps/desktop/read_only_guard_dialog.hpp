// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/read_only_guard.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QVector>
#include <functional>
#include <optional>

class QFrame;
class QLabel;
class QModelIndex;
class QTableView;

namespace quesail::ui {

struct ReadOnlyCellEditContext {
    QString connectionName;
    DatabaseKind driver = DatabaseKind::Unknown;
    ConnectionEnvironment environment = ConnectionEnvironment::Unspecified;
    QString database;
    QString schema;
    QString tableName;
    QString columnName;
    int rowNumber = 0; // 1-based; 0 when unknown.
    QString attemptedAction;
};

class ReadOnlyGuardDialog final : public Dialog {
public:
    static ReadOnlyGuardDialog *createCellEditBlocked(QWidget *parent,
                                                      const ReadOnlyCellEditContext &ctx);
    static ReadOnlyGuardDialog *createSqlBlocked(QWidget *parent,
                                                 const ConnectionProfile &profile,
                                                 const QString &schema,
                                                 const QVector<ReadOnlyBlockedStatement> &statements,
                                                 const QString &rawSql = {});

    static void showCellEditBlocked(QWidget *parent, const ReadOnlyCellEditContext &ctx);
    static void showSqlBlocked(QWidget *parent,
                               const ConnectionProfile &profile,
                               const QString &schema,
                               const QVector<ReadOnlyBlockedStatement> &statements,
                               const QString &rawSql = {});

    bool isProduction() const { return production_; }
    int statementCardCount() const { return statementCardCount_; }

private:
    enum class Mode { CellEdit, SqlBlocked };

    explicit ReadOnlyGuardDialog(Mode mode, QWidget *parent);
    void buildUi(const ReadOnlyCellEditContext &cellCtx,
                 const ConnectionProfile &sqlProfile,
                 const QString &sqlSchema,
                 const QVector<ReadOnlyBlockedStatement> &statements,
                 const QString &rawSql);
    void applyTheme();

    Mode mode_;
    bool production_ = false;
    ConnectionEnvironment environment_ = ConnectionEnvironment::Unspecified;
    int statementCardCount_ = 0;

    QFrame *heroBanner_ = nullptr;
    QFrame *heroIconBox_ = nullptr;
    QLabel *heroIconLabel_ = nullptr;
    QLabel *heroTitle_ = nullptr;
    QLabel *heroSubtitle_ = nullptr;
    QLabel *heroPill_ = nullptr;
    QLabel *envPill_ = nullptr;

    QFrame *metaCard_ = nullptr;
    QLabel *readOnlyTag_ = nullptr;
    QVector<QLabel *> metaKeys_;
    QVector<QLabel *> metaValues_;

    QFrame *statementsFrame_ = nullptr;
    QVector<QFrame *> statementCards_;
    QVector<QLabel *> statementCategoryBadges_;
    QVector<QLabel *> statementHeaders_;
    QVector<QLabel *> statementSnippets_;
    QLabel *overflowLabel_ = nullptr;

    QFrame *guidanceCard_ = nullptr;
    QLabel *guidanceIconLabel_ = nullptr;
    QLabel *guidanceText_ = nullptr;

    QLabel *copyFeedback_ = nullptr;
    PushButton *copyBtn_ = nullptr;
    PushButton *okBtn_ = nullptr;
};

using ReadOnlyCellContextResolver =
    std::function<std::optional<ReadOnlyCellEditContext>(const QModelIndex &index,
                                                         const QString &actionLabel)>;

using ReadOnlyGuardPresenter =
    std::function<void(QWidget *parent, const ReadOnlyCellEditContext &ctx)>;

void installReadOnlyGridGuard(QTableView *grid,
                              ReadOnlyCellContextResolver resolver,
                              ReadOnlyGuardPresenter presenter = {});

void bindReadOnlyGridGuardForQueryPane(QTableView *grid, const QWidget *pane);

} // namespace quesail::ui
