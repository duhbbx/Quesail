#pragma once

#include "quesail/grid_analytics.hpp"

#include <QJsonDocument>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <QWidget>
#include <optional>

class QLabel;
class QPlainTextEdit;
class QSortFilterProxyModel;
class QStandardItemModel;
class QTabWidget;
class QTableView;
class QTextBrowser;
class QTreeWidget;
class QTreeWidgetItem;

namespace quesail::ui {

class Button;
class CellInspectorSmartTabs;
class HexViewerWidget;
class SchemaPayloadPreviewWidget;
class Select;
class StructuredCodeEdit;
class TextInput;
enum class StructuredCodeFormat;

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
                    const QStringList &columnComments = {},
                    const QStringList &columnTypes = {});
    void clear();
    QSize sizeHint() const override;
    bool hasJsonTree() const;
    int jsonTreeTopLevelCount() const;
    static std::optional<QString> extractHtmlPreview(const QVariant &value);
    struct LargeTextPreviewPlan {
        QString displayText;
        bool disableWordWrap = false;
        bool truncated = false;
        int originalChars = 0;
    };
    static LargeTextPreviewPlan prepareBoundedTextPreview(const QString &rawText,
                                                          bool preferWordWrap = true,
                                                          int maxPreviewChars = 256 * 1024,
                                                          int maxWrapLineChars = 4096);
    bool hasHtmlPreview() const;
    bool hasHexPreview() const;
    bool hasSmartDecode() const;
    bool hasGeoPreview() const;
    bool exportCurrentValueToFile(const QString &path = {});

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
    void updateJsonTree(const QVariant &value, const QString &duckDbNestedLabel = {});
    void applyStructuredFormatSelection(StructuredCodeFormat format, bool reformatText);
    QString jsonNodeCopyText(const QTreeWidgetItem *item) const;
    void copySelectedJsonNodeValue();

    QStringList columns_;
    QVector<QVariant> rowValues_;
    int focusedColumn_ = 0;
    QString columnTypeHint_;
    QStringList columnComments_;
    QStringList columnTypes_;
    QString currentFormattedText_;
    QVariant currentRawValue_;
    QString currentColumnName_;
    QJsonDocument currentJsonDoc_;
    bool hasJsonTree_ = false;
    int jsonTabIndex_ = -1;
    bool hasHtmlPreview_ = false;
    int htmlTabIndex_ = -1;
    bool hasHexPreview_ = false;
    int hexTabIndex_ = -1;
    int schemaTabIndex_ = -1;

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
    Select *previewFormatSelect_ = nullptr;
    QLabel *imagePreviewLabel_ = nullptr;
    QWidget *previewJsonToolbar_ = nullptr;
    Button *formatJsonButton_ = nullptr;
    Button *minifyJsonButton_ = nullptr;
    Button *foldJsonButton_ = nullptr;
    Button *unfoldJsonButton_ = nullptr;
    quesail::ui::StructuredCodeEdit *previewEdit_ = nullptr;
    Button *copyFormattedButton_ = nullptr;
    Button *exportFileButton_ = nullptr;
    QTextBrowser *htmlPreview_ = nullptr;
    quesail::ui::HexViewerWidget *hexViewer_ = nullptr;
    quesail::ui::SchemaPayloadPreviewWidget *schemaPreview_ = nullptr;
    CellInspectorSmartTabs *smartTabs_ = nullptr;

    QTreeWidget *jsonTree_ = nullptr;
    QLabel *jsonMetaLabel_ = nullptr;
    Button *expandJsonButton_ = nullptr;
    Button *collapseJsonButton_ = nullptr;
    Button *copyJsonNodeButton_ = nullptr;
};

} // namespace quesail::ui
