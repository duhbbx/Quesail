#pragma once

#include "components.hpp"
#include "quesail/types.hpp"

#include <QAbstractTableModel>
#include <QSet>
#include <QStringList>
#include <QVector>

class QLabel;

namespace quesail::ui {

class Button;
class CheckBox;
class ObjectGrid;
class PushButton;
class Select;

struct ResultDiffSource {
    QString title;
    quesail::QueryResult result;
};

enum class ResultDiffRowKind {
    Unchanged,
    Added,
    Removed,
    Modified
};

struct ResultDiffRow {
    ResultDiffRowKind kind = ResultDiffRowKind::Unchanged;
    QString matchKey;
    int leftRow = -1;
    int rightRow = -1;
    QVector<QVariant> leftValues;
    QVector<QVariant> rightValues;
    QSet<int> changedColumns;
};

struct ResultDiffReport {
    QString leftTitle;
    QString rightTitle;
    QString keyColumnName; // Empty when aligned by row index.
    QStringList columns;
    QVector<ResultDiffRow> rows;
    int unchangedCount = 0;
    int addedCount = 0;
    int removedCount = 0;
    int modifiedCount = 0;
    int changedCellCount = 0;
    bool truncated = false;
};

class ResultDiffDialog final : public Dialog {
    Q_OBJECT

public:
    explicit ResultDiffDialog(const QVector<ResultDiffSource> &sources,
                              int initialLeftIndex = 0,
                              int initialRightIndex = 1,
                              QWidget *parent = nullptr);
    ~ResultDiffDialog() override = default;

    static ResultDiffReport computeResultDiff(const ResultDiffSource &left,
                                            const ResultDiffSource &right,
                                            const QString &keyColumnName = {});
    static QString exportResultDiffMarkdown(const ResultDiffReport &report, int maxRows = 5000);
    static QString exportResultDiffCsv(const ResultDiffReport &report, int maxRows = 50000);

    const ResultDiffReport &currentReport() const { return report_; }
    void setKeyColumnForTest(const QString &columnName);
    void setOnlyDifferencesForTest(bool onlyDiffs);

private:
    class DiffTableModel;

    void rebuildKeyOptions();
    void recomputeDiff();
    void updateSummaryBadges();
    void exportReport(bool markdown);
    void refreshThemeStyles();

    QVector<ResultDiffSource> sources_;
    ResultDiffReport report_;

    Select *leftSelect_ = nullptr;
    Select *rightSelect_ = nullptr;
    Button *swapBtn_ = nullptr;
    Select *keySelect_ = nullptr;
    CheckBox *onlyDiffsCheck_ = nullptr;

    QLabel *addedBadge_ = nullptr;
    QLabel *removedBadge_ = nullptr;
    QLabel *modifiedBadge_ = nullptr;
    QLabel *unchangedBadge_ = nullptr;
    QLabel *summaryLabel_ = nullptr;

    ObjectGrid *table_ = nullptr;
    DiffTableModel *model_ = nullptr;

    Button *exportMdBtn_ = nullptr;
    Button *exportCsvBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
