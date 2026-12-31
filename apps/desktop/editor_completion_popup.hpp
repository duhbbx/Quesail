#pragma once

#include <QFont>
#include <QString>
#include <QTreeView>

enum CompletionItemRole {
    CompletionInsertRole = Qt::UserRole,
    CompletionBeginRole = Qt::UserRole + 1,
    CompletionEndRole = Qt::UserRole + 2,
    CompletionCursorRole = Qt::UserRole + 3,
    CompletionSelectionRole = Qt::UserRole + 4,
    CompletionKindRole = Qt::UserRole + 5,
    CompletionKindLabelRole = Qt::UserRole + 6,
    CompletionDetailRole = Qt::UserRole + 7,
    CompletionCommentRole = Qt::UserRole + 8,
    CompletionMatchPrefixRole = Qt::UserRole + 9,
    CompletionExpandSnippetRole = Qt::UserRole + 10
};

QString completionKindDisplayName(const QString &kind);

class SqlCompletionPopup final : public QTreeView {
    Q_OBJECT
public:
    explicit SqlCompletionPopup(QWidget *parent = nullptr);

    void setSqlFont(const QFont &font);
    const QFont &sqlFont() const { return sqlFont_; }

    void setStatusText(const QString &status);
    void setLoadingText(const QString &text);
    void setMetadataHint(const QString &hint, bool attention = false);
    const QString &metadataHint() const { return metadataHint_; }
    const QString &statusText() const { return status_; }

    void setShowFooter(bool show);
    bool showFooter() const { return showFooter_; }

    int preferredWidth(int maxWidth) const;
    int preferredHeight(int maxHeight, bool *useFooter = nullptr) const;

protected:
    bool event(QEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    void paintCard();
    void applyPopupStyle();

    QFont sqlFont_;
    QString status_, loadingText_, metadataHint_;
    bool metadataAttention_ = false;
    bool showFooter_ = true;
    static constexpr int footerHeight_ = 26;
};
