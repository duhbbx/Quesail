#pragma once

#include <QComboBox>
#include <QElapsedTimer>
#include <QPointer>
#include <QString>
#include <functional>

class QAbstractItemView;
class QFrame;
class QIcon;
class QLabel;
class QLineEdit;
class QListView;
class QModelIndex;
class QSortFilterProxyModel;
class QStandardItemModel;
class QTreeView;

namespace quesail::ui {

struct SubsequenceMatch {
    bool matched = false;
    int tier = 0;         // 4=exact, 3=prefix, 2=substring, 1=subsequence
    bool literal = true;  // true if matched without stripping '_' separators
    int boundaryHits = 0; // hits at index 0, after separator, or camelCase boundary
    int span = 0;         // matched character span length (smaller is tighter)
    int firstPos = 0;     // earliest matched index (smaller is better)
};

SubsequenceMatch matchSubsequenceQuery(const QString &haystack, const QString &query,
                                       bool ignoreUnderscore = false);
bool isBetterSubsequenceMatch(const SubsequenceMatch &a, const SubsequenceMatch &b);

class Select : public QComboBox {
public:
    enum class SearchMode { Auto, Always, Never };
    explicit Select(QWidget *parent = nullptr);
    void enableTextFilter();
    void enableInlineFilter(bool openOnFocus = true);
    void setInlineFilterQueryExtractor(std::function<QString(const QString &)> extractor);
    void setInlineFilterItemActivated(std::function<bool(int sourceRow)> handler);
    void refreshInlineFilterPopup(bool openIfFocused = false);
    bool isInlineFilterPopupVisible() const;
    void hideInlineFilterPopup();
    void setSearchMode(SearchMode mode);
    SearchMode searchMode() const { return searchMode_; }
    void setPopupOnFocus(bool enabled);
    bool popupOnFocus() const { return popupOnFocus_; }
    virtual void setSearchPlaceholder(const QString &text);
    void showPopup() override;
    void hidePopup() override;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;
    bool isPopupCurrentlyOpen() const;

private:
    bool usesSearchablePopup() const;
    bool hasPopupCandidates() const;
    int idealPopupWidth(const QFont &baseFont, int availableWidth, int minWidth, int extraChromeWidth) const;
    void maybeOpenPopupOnFocus(bool requireFocus = true);
    void ensureSearchPopup();
    void layoutSearchPopup(bool fitWidth = true);
    void selectSearchRow(const QModelIndex &index);
    void ensureInlineFilterPopup();
    void layoutInlineFilterPopup();
    void updateInlineFilter(const QString &rawText, bool forceShow);
    void selectInlineFilterRow(const QModelIndex &index);

    SearchMode searchMode_ = SearchMode::Auto;
    bool popupOnFocus_ = false;
    bool inlineFilterEnabled_ = false;
    bool inlineFilterOpenOnFocus_ = false;
    bool inlineFilterNavigated_ = false;
    QString searchPlaceholder_;
    QPointer<QLineEdit> focusPopupEditor_;
    QPointer<QLineEdit> inlineFilterEditor_;
    std::function<QString(const QString &)> inlineFilterQueryExtractor_;
    std::function<bool(int)> inlineFilterItemActivated_;
    QElapsedTimer popupClosedTimer_;
    QFrame *searchPopup_ = nullptr;
    QLineEdit *searchInput_ = nullptr;
    QListView *searchList_ = nullptr;
    QLabel *searchEmpty_ = nullptr;
    QSortFilterProxyModel *searchFilter_ = nullptr;
    bool searchPlacedAbove_ = false;
    int searchOpenedListHeight_ = 0;
    QFrame *inlineFilterPopup_ = nullptr;
    QListView *inlineFilterList_ = nullptr;
    QLabel *inlineFilterEmpty_ = nullptr;
    QSortFilterProxyModel *inlineFilter_ = nullptr;
};

class ContextSelect : public Select {
public:
    enum class View { List, Tree, FieldList };
    explicit ContextSelect(QWidget *parent = nullptr, View view = View::List);

    std::function<void()> opening;
    void setSearchPlaceholder(const QString &text) override;
    void setNamesCopyable(bool copyable);
    void addTreeItem(const QIcon &, const QString &label, const QString &path, const QString &id,
                     const QString &parentId, const QString &detail = {}, bool showIcon = true);
    void setGroupedPopupFooter(QWidget *footer);
    void setPopupBoundsWidget(QWidget *boundsWidget);
    void setPopupMaxRows(int maxRows);
    void setPreferPopupAbove(bool preferAbove);
    QSize sizeHint() const override;
    void refreshDisplay();
    void showPopup() override;
    void hidePopup() override;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void updatePopupModel();
    void refreshLabel();
    void layoutPopup(bool fitWidth = true);
    void selectRow(const QModelIndex &index);

    QFrame *popup_;
    QLineEdit *search_;
    QAbstractItemView *options_;
    QTreeView *tree_;
    QStandardItemModel *treeModel_;
    QLabel *empty_;
    class OptionFilter;
    OptionFilter *filter_;
    QWidget *footer_ = nullptr;
    QPointer<QWidget> popupBounds_;
    int maxPopupRows_ = 10;
    bool preferPopupAbove_ = false;
    bool placedAbove_ = false;
    int openedListHeight_ = 0;
};

} // namespace quesail::ui
