// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QColor>
#include <QList>
#include <QPair>
#include <QString>
#include <QStyledItemDelegate>
#include <QTextEdit>
#include <QVariant>
#include <QVector>

class QAbstractItemView;
class QApplication;
class QLineEdit;
class QPainter;
class QStyle;
class QStyleOptionViewItem;
class QTextDocument;

namespace quesail::ui {

inline constexpr int searchHighlightRole = Qt::UserRole + 1;
inline constexpr int searchHighlightQueryRole = Qt::UserRole + 291;
inline constexpr int searchHighlightCaseRole = Qt::UserRole + 292;
inline constexpr int searchHighlightFocusedRole = Qt::UserRole + 293;
inline constexpr int searchMatchMutedRole = Qt::UserRole + 294;

struct SearchHighlightPalette {
    QColor matchBg;
    QColor matchFg;
    QColor activeBg;
    QColor activeFg;
};

SearchHighlightPalette searchHighlightPalette();

QVector<QPair<int, int>> findSearchHighlightRanges(
    const QString &text,
    const QString &query,
    Qt::CaseSensitivity cs = Qt::CaseInsensitive,
    bool wildcardOrMultiToken = false);

QVector<QPair<int, int>> findSubsequenceHighlightRanges(
    const QString &text,
    const QString &query);

bool paintSearchHighlights(QPainter *painter, const QStyle &style,
                           const QStyleOptionViewItem &option,
                           const QVariantList &highlights);

bool paintQuerySearchHighlights(QPainter *painter, const QStyle &style,
                                const QStyleOptionViewItem &option,
                                const QString &query,
                                Qt::CaseSensitivity cs = Qt::CaseInsensitive,
                                bool wildcardOrMultiToken = false,
                                bool active = false);

bool paintViewSearchHighlights(QPainter *painter, const QStyle &style,
                               const QStyleOptionViewItem &option,
                               const QModelIndex &index);

void drawHighlightedLabelText(QPainter *painter, const QRect &rect,
                              const QFont &font, const QColor &textColor,
                              const QString &text, Qt::Alignment alignment,
                              const QString &query, bool subsequence = false,
                              Qt::CaseSensitivity cs = Qt::CaseInsensitive,
                              Qt::TextElideMode elide = Qt::ElideRight);

class SearchHighlightDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;
};

void setViewSearchHighlight(QAbstractItemView *view, const QString &query,
                            Qt::CaseSensitivity cs = Qt::CaseInsensitive,
                            bool wildcardOrMultiToken = false);

void bindViewSearchHighlight(QAbstractItemView *view, QLineEdit *input,
                             bool wildcardOrMultiToken = false);

int appendPlainTextSearchSelections(QTextDocument *doc, const QString &query,
                                    int activeStartPos,
                                    QList<QTextEdit::ExtraSelection> &out,
                                    Qt::CaseSensitivity cs = Qt::CaseInsensitive,
                                    int maxMatches = 10000);

void installGlobalSearchHighlight(QApplication *app);

} // namespace quesail::ui
