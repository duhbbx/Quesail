// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "components.hpp"
#include "quesail/types.hpp"

#include <QAbstractItemView>
#include <QFrame>
#include <QHeaderView>
#include <QLabel>
#include <QStyle>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>
#include <QVector>

#include <functional>

namespace quesail::ui {

struct DorisPageHost {
    ConnectionProfile profile;
    bool starRocksMode = false;
    std::function<void(const QString &comment, const QString &sql, const QString &statusMsg)> previewSql;
    std::function<void(const QString &taskLabel, const QString &sql, const QString &okBadge)> runSqlAction;
    std::function<void(const QString &taskLabel,
                       const QString &sqlComment,
                       const QString &sql,
                       int maxRows,
                       std::function<void(const QueryResult &)>)> runFetchSql;
    std::function<void(const QString &text)> appendConsole;
    std::function<void(const QString &text, const QString &tone)> setStatus;
    std::function<void(const QString &text, const QString &kind)> setHeaderBadge;
};

namespace dorisUi {

inline QFrame *makeCard(QWidget *parent, QVector<QFrame *> &cardsOut) {
    auto *card = new QFrame(parent);
    styleCardPanel(card);
    cardsOut.append(card);
    return card;
}

inline QVBoxLayout *makeCardLayout(QFrame *card) {
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(8);
    return layout;
}

inline QLabel *makeSectionTitle(const QString &text, QWidget *parent) {
    auto *label = new QLabel(text, parent);
    applyRelativeFont(label, 1, true);
    return label;
}

inline QTableWidget *makeReadOnlyTable(const QStringList &headers,
                                       const QVector<int> &widths,
                                       const QString &objectName,
                                       QWidget *parent) {
    auto *table = new QTableWidget(0, int(headers.size()), parent);
    table->setObjectName(objectName);
    table->setHorizontalHeaderLabels(headers);
    table->setAlternatingRowColors(true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setShowGrid(false);
    table->verticalHeader()->setVisible(false);
    table->verticalHeader()->setDefaultSectionSize(30);
    table->horizontalHeader()->setStretchLastSection(true);
    for (int i = 0; i < int(widths.size()) && i < int(headers.size()); ++i) {
        if (widths.at(i) > 0)
            table->setColumnWidth(i, widths.at(i));
    }
    return table;
}

inline void setTableRow(QTableWidget *table,
                        int row,
                        const QStringList &values,
                        const QVector<Qt::Alignment> &aligns = {}) {
    if (!table)
        return;
    for (int c = 0; c < int(values.size()) && c < table->columnCount(); ++c) {
        auto *item = new QTableWidgetItem(values.at(c));
        if (c < int(aligns.size()))
            item->setTextAlignment(aligns.at(c));
        else
            item->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        table->setItem(row, c, item);
    }
}

inline void refreshCardsTheme(const QVector<QFrame *> &cards) {
    for (int i = 0; i < int(cards.size()); ++i) {
        QFrame *card = cards.at(i);
        if (!card)
            continue;
        styleCardPanel(card);
        if (auto *st = card->style()) {
            st->unpolish(card);
            st->polish(card);
        }
        card->update();
    }
}

} // namespace dorisUi

} // namespace quesail::ui
