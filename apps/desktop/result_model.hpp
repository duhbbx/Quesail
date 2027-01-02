#pragma once
#include "quesail/types.hpp"
#include <QAbstractTableModel>
#include <QColor>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <atomic>
#include <memory>
#include <optional>

class QTimer;

class ResultModel final : public QAbstractTableModel {
    Q_OBJECT
public:
    using QAbstractTableModel::QAbstractTableModel;
    enum class ColumnDisplayFormat { Default, UnixSeconds, UnixMilliseconds, UnixSecondsUtc, UnixMillisecondsUtc, Uuid, DateDmy, DateTimeDmy };
    enum class FilterOperator { Contains, Equals, NotEquals, StartsWith, Less, AtMost, Greater, AtLeast, IsNull, IsNotNull };
    struct Filter {
        int column = -1;
        FilterOperator op = FilterOperator::Contains;
        QString text;
    };
    struct SortColumn {
        int column = -1;
        Qt::SortOrder order = Qt::AscendingOrder;
    };
    struct SearchMatch {
        int row = -1;
        int column = -1;
    };
    struct VectorCellSummary {
        int dimensions = 0;
        QString preview;
    };
    static std::optional<VectorCellSummary> summarizeVectorCell(const QVariant &value,
                                                                const QString &columnType);
    int totalViewRowCount() const {
        const int raw = hasView() ? displayRows_.size() : result_.rows.size();
        return (visibleRowLimit_ >= 0 && visibleRowLimit_ < raw) ? visibleRowLimit_ : raw;
    }
    int pageSize() const { return pageSize_; }
    int pageIndex() const { return pageIndex_; }
    int pageCount() const {
        const int total = totalViewRowCount();
        return (pageSize_ <= 0 || total <= 0) ? 1 : (total + pageSize_ - 1) / pageSize_;
    }
    int pageStartRow() const {
        return pageSize_ <= 0 ? 0 : qMin(pageIndex_ * pageSize_, totalViewRowCount());
    }
    int rowCount(const QModelIndex& parent = {}) const override {
        if (parent.isValid()) return 0;
        const int total = totalViewRowCount();
        if (pageSize_ <= 0) return total;
        return qMax(0, qMin(pageSize_, total - pageStartRow()));
    }
    int columnCount(const QModelIndex& parent = {}) const override { return parent.isValid() ? 0 : result_.columns.size(); }
    QVariant data(const QModelIndex&, int role) const override;
    QVariant headerData(int, Qt::Orientation, int role) const override;
    void appendPreview(const quesail::QueryResult &);
    void finishPreview(const quesail::QueryResult &);
    void setResult(quesail::QueryResult result);
    void setResultProgressive(quesail::QueryResult result, int initialRows = 300, int chunkSize = 2000);
    bool isProgressiveLoading() const { return visibleRowLimit_ >= 0 && visibleRowLimit_ < result_.rows.size(); }
    void setAsyncViewEnabled(bool enabled) { asyncViewEnabled_ = enabled; }
    bool asyncViewEnabled() const { return asyncViewEnabled_; }
    bool isViewBusy() const { return viewBusy_; }
    void setResultPreservingView(quesail::QueryResult result);
    void setColumnComments(QStringList comments);
    const QStringList& columnComments() const { return columnComments_; }
    void setShowColumnComments(bool show);
    bool showColumnComments() const { return showColumnComments_; }
    void setColumnFormat(int column, ColumnDisplayFormat format);
    ColumnDisplayFormat columnFormat(int column) const;
    void setTypeColorCodingEnabled(bool enabled);
    bool typeColorCodingEnabled() const { return typeColorCoding_; }
    void setNumericRightAligned(bool rightAligned);
    bool numericRightAligned() const { return numericRightAligned_; }
    void setHighlightMatchingValues(bool enabled);
    bool highlightMatchingValuesEnabled() const { return highlightMatchingValues_; }
    void setHighlightedMatchValue(std::optional<QVariant> value, int firstVisibleRow = -1, int lastVisibleRow = -1);
    void setShowInvisibleChars(bool show);
    bool showInvisibleChars() const { return showInvisibleChars_; }
    static bool isTemporalColumnType(const QString& columnType);
    struct GridThemeColors {
        bool isDark = false;
        QColor bgSurface;
        QColor textMuted;
        QColor accent;
        QColor temporalFg;
        QColor boolFg;
        QColor blobFg;
        QColor numberFg;
        QColor searchFocusedBg;
        QColor searchMatchBg;
        QColor deletedRowBg;
        QColor insertedRowBg;
        QColor touchedCellBg;
        QColor sameValueMatchBg;
    };
    static const GridThemeColors& gridThemeColors();
    static QVariant cellTypeForeground(const QVariant& value, bool columnIsTemporal,
                                       ColumnDisplayFormat format = ColumnDisplayFormat::Default);
    static std::optional<QString> formatUnixTimestamp(const QVariant& value, ColumnDisplayFormat format);
    static std::optional<QString> formatUuidValue(const QVariant& value);
    static std::optional<QString> formatDateDmyValue(const QVariant& value, ColumnDisplayFormat format);
    static QString visualizeInvisibleChars(const QString& text);
    static QString formatHoverTooltip(const QString& fullText, int maxChars = 4096, int maxLines = 40);
    static bool sameHighlightValue(const QVariant& a, const QVariant& b);
    static QColor matchingCellBackground(bool dark);
    const quesail::QueryResult& result() const { return result_; }
    int sourceRow(int row) const {
        const int viewRow = pageStartRow() + row;
        return hasView() ? displayRows_.at(viewRow) : viewRow;
    }
    quesail::QueryResult displayedResult() const;
    quesail::QueryResult currentPageResult() const;
    void setPageSize(int size);
    void setPageIndex(int page);
    const QVector<SortColumn>& sortColumns() const { return sort_; }
    const std::optional<Filter> filter() const { return filters_.size() == 1 ? std::optional<Filter>(filters_.first()) : std::nullopt; }
    const QVector<Filter>& filters() const { return filters_; }
    bool matchAny() const { return matchAny_; }
    const QString& whereFilter() const { return whereFilter_; }
    void setSortColumn(int column, Qt::SortOrder order, bool append = false);
    void setSortColumns(QVector<SortColumn> order);
    void setFilter(std::optional<Filter>);
    void setFilters(QVector<Filter> filters, bool matchAny = false);
    void setWhereFilter(QString, QVector<int>);
    void setSearchHighlight(const QString& query, bool caseSensitive = false);
    const QString& searchHighlightQuery() const { return searchHighlightQuery_; }
    const QVector<SearchMatch>& searchMatches() const { return searchMatches_; }
    int currentSearchMatchIndex() const { return currentSearchMatchIndex_; }
    std::optional<SearchMatch> navigateSearchMatch(int delta);
    bool hasFilter() const { return !filters_.isEmpty() || !whereFilter_.isEmpty(); }
    bool hasView() const { return hasFilter() || !sort_.isEmpty(); }
signals:
    void progressiveLoadFinished();
    void viewBusyChanged(bool busy);
private:
    void cancelProgressiveLoad(bool revealAll);
    void advanceProgressiveChunk();
    void triggerViewRebuild();
    bool canRebuildAsync() const;
    void dispatchAsyncViewRebuild();
    void clampPageIndex();
    void rebuildView();
    void rebuildColumnCache();
    void rebuildSearchMatches();
    bool isDarkPalette() const;
    quesail::QueryResult result_;
    QVector<Filter> filters_;
    bool matchAny_ = false;
    QString whereFilter_;
    QVector<int> whereRows_;
    QVector<SortColumn> sort_;
    QVector<int> displayRows_;
    QHash<QString, ColumnDisplayFormat> columnFormats_;
    QVector<ColumnDisplayFormat> indexedColumnFormats_;
    QVector<bool> columnTypeIsTemporal_;
    QVector<bool> columnTypeIsNumeric_;
    mutable qint64 cachedPaletteKey_ = -1;
    mutable bool cachedDark_ = false;
    bool typeColorCoding_ = false;
    bool numericRightAligned_ = true;
    bool highlightMatchingValues_ = false;
    std::optional<QVariant> highlightedMatchValue_;
    QStringList columnComments_;
    bool showColumnComments_ = true;
    bool showInvisibleChars_ = false;
    QString searchHighlightQuery_;
    bool searchCaseSensitive_ = false;
    QVector<SearchMatch> searchMatches_;
    QSet<quint64> searchMatchKeys_;
    int currentSearchMatchIndex_ = -1;
    int pageSize_ = 0;
    int pageIndex_ = 0;
    int visibleRowLimit_ = -1;
    int progressiveChunkSize_ = 2000;
    QTimer* progressiveTimer_ = nullptr;
    bool asyncViewEnabled_ = false;
    bool viewBusy_ = false;
    std::shared_ptr<std::atomic<quint64>> viewGen_ = std::make_shared<std::atomic<quint64>>(0);
};
