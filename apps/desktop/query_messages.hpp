// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/types.hpp"
#include <QPointer>
#include <QWidget>
#include <functional>

namespace quesail { struct StatementExecutionProgress; }

class QAbstractListModel;
class QListView;
class QTextDocument;
class QToolButton;
class SqlEditor;
namespace quesail::ui { class InlineFindBar; }

struct QueryMessageSource {
    QPointer<QTextDocument> document;
    int revision = -1;
    int start = 0;
    int length = 0;
};

class QueryMessages final : public QWidget {
    Q_OBJECT
public:
    enum class Status {
        Info,
        Success,
        Failed,
        Cancelled
    };

    enum class FilterMode {
        All = 0,
        Success = 1,
        Failed = 2
    };

    explicit QueryMessages(SqlEditor &editor, QWidget *parent = nullptr);
    ~QueryMessages() override;

    void setDatabaseKind(quesail::DatabaseKind kind) { kind_ = kind; }
    void clear();
    void appendPlainText(const QString &text);
    void appendSql(const QString &heading, const QString &displaySql,
                   const QueryMessageSource & = {}, int begin = 0, int end = 0);
    void appendOutcome(const QString &summary, bool failed, bool summaryOnly = false,
                       const QStringList &serverMessages = {}, bool serverMessagesTruncated = false);
    void beginStatementBatch(const QueryMessageSource &source = {});
    void recordStatementProgress(const quesail::StatementExecutionProgress &progress);
    bool attachStatementTraces(const QVector<quesail::QueryStatementTrace> &traces,
                               const QueryMessageSource &source,
                               const QVector<quesail::QueryResult> &results,
                               const quesail::QueryResult &finalResult,
                               int failedStatement);

    void setFilterMode(FilterMode mode);
    FilterMode filterMode() const { return filterMode_; }
    void showFind();
    bool findNext(bool backward = false);
    void copySelectedMessages() const;
    int visibleMessageCount() const;
    int totalMessageCount() const;
    int serverOutputCount() const;
    QString toPlainText() const;

    std::function<void(const QString &)> statusChanged;
    std::function<bool()> hasAiError;
    std::function<void()> fixWithAi;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    class Model;
    class Delegate;
    friend class Delegate;

    struct Entry {
        Status status = Status::Info;
        QString timestamp;
        QString heading;
        QString sql;
        QString error;
        QStringList serverMessages;
        bool serverMessagesTruncated = false;
        int statementIndex = 0; // 1-based when from execution progress/trace
        int totalStatements = 0;
        qint64 elapsedMs = -1;
        qint64 rowOrAffectedCount = -1;
        QString stageSummary;
        QString traceId;
        QueryMessageSource source;
        int begin = 0;
        int end = 0;
        int lineNumber = 0; // 1-based cached line number
        quint64 batchId = 0;
        bool traceAttached = false;
        bool isSummary = false;

        bool hasLink() const;
        QString displayMeta() const;
        QString previewSql() const;
        QString outputText() const;
        QString displayOutputText() const;
        QString plainText() const;
    };

    struct MatchRef {
        int visibleRow = 0;
        int field = 0; // 0=heading, 1=meta, 2=sql, 3=error
        int start = 0;
        int length = 0;
    };

    void appendEntry(Entry entry);
    void applyEntryLink(Entry &entry, const QueryMessageSource &source, int begin, int end) const;
    void rebuildFilter();
    void updateFilterButtons();
    void refreshIcons();
    void refreshSearchMatches(bool jumpToNearest);
    void repositionFindBar();
    bool locateVisibleRow(int visibleRow, bool focusEditor = true);
    void showContextMenu(const QPoint &pos);
    void copyVisibleMessages();
    void scrollToBottomIfFollowing();

    SqlEditor &editor_;
    quesail::DatabaseKind kind_ = quesail::DatabaseKind::Unknown;
    FilterMode filterMode_ = FilterMode::All;

    QToolButton *filterAllBtn_ = nullptr;
    QToolButton *filterSuccessBtn_ = nullptr;
    QToolButton *filterFailedBtn_ = nullptr;
    QToolButton *findBtn_ = nullptr;
    QToolButton *copyBtn_ = nullptr;
    QToolButton *clearBtn_ = nullptr;
    QListView *listView_ = nullptr;
    quesail::ui::InlineFindBar *findBar_ = nullptr;

    QVector<Entry> entries_;
    QVector<int> visibleRows_;
    QVector<MatchRef> searchMatches_;
    int activeMatchIndex_ = -1;
    bool searchCapped_ = false;
    quint64 currentBatchId_ = 0;
    QueryMessageSource currentBatchSource_;
    Model *model_ = nullptr;
    Delegate *delegate_ = nullptr;
};

QueryMessages *focusedQueryMessages();
