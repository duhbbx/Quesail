#pragma once

#include "quesail/grid_analytics.hpp"

#include <QJsonDocument>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <QWidget>

class QLabel;
class QPlainTextEdit;
class QSortFilterProxyModel;
class QStandardItemModel;
class QTabWidget;
class QTableView;
class QTreeWidget;
class QTreeWidgetItem;

namespace quesail::ui {

class Button;
class TextInput;

/**
 * Side/bottom drawer presenting a transposed row-card view and rich cell content
 * inspector without creating per-cell widgets.
 */
class CellInspectorDrawer : public QWidget {
    Q_OBJECT

public:
    explicit CellInspectorDrawer(QWidget *parent = nullptr);

    void inspectRow(const QStringList &columns,
                    const QVector<QVariant> &rowValues,
                    int focusedColumn = 0,
                    const QString &columnTypeHint = {},
                    const QStringList &columnComments = {});
    void clear();
    QSize sizeHint() const override;
    bool hasJsonTree() const;
    int jsonTreeTopLevelCount() const;

signals:
    void closeRequested();

private:
    void showColumnInspection(int columnIndex);
    void applyKindBadgeStyle(CellContentKind kind, const QString &labelText);
    int selectedSourceColumn() const;
    void copySelectedFieldName();
    void copySelectedFieldValue();
    void copyRowAsJson();
    void copyFormattedInspection();
    void updateJsonTree(const QVariant &value);
    QString jsonNodeCopyText(const QTreeWidgetItem *item) const;
    void copySelectedJsonNodeValue();

    QStringList columns_;
    QVector<QVariant> rowValues_;
    int focusedColumn_ = 0;
    QString columnTypeHint_;
    QStringList columnComments_;
    QString currentFormattedText_;
    QJsonDocument currentJsonDoc_;
    bool hasJsonTree_ = false;
    int jsonTabIndex_ = -1;

    QLabel *rowSummaryBadge_ = nullptr;
    Button *closeButton_ = nullptr;
    QTabWidget *tabs_ = nullptr;

    TextInput *filterInput_ = nullptr;
    QTableView *transposeTable_ = nullptr;
    QStandardItemModel *transposeModel_ = nullptr;
    QSortFilterProxyModel *filterModel_ = nullptr;
    Button *copyFieldButton_ = nullptr;
    Button *copyValueButton_ = nullptr;
    Button *copyRowJsonButton_ = nullptr;

    QLabel *kindBadge_ = nullptr;
    QLabel *fieldTitleLabel_ = nullptr;
    QLabel *metaLabel_ = nullptr;
    QLabel *imagePreviewLabel_ = nullptr;
    QPlainTextEdit *previewEdit_ = nullptr;
    Button *copyFormattedButton_ = nullptr;

    QTreeWidget *jsonTree_ = nullptr;
    QLabel *jsonMetaLabel_ = nullptr;
    Button *expandJsonButton_ = nullptr;
    Button *collapseJsonButton_ = nullptr;
    Button *copyJsonNodeButton_ = nullptr;
};

} // namespace quesail::ui
