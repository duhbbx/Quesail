// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QFrame>
#include <QSortFilterProxyModel>
#include <QString>
#include <QVector>
#include <functional>

class QEvent;
class QLineEdit;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

namespace quesail::ui {

class Button;
class TextInput;

inline constexpr auto kOnlyShowMatchesProperty = "quesailOnlyShowMatches";

class ObjectFilterBox final : public QFrame {
    Q_OBJECT

public:
    explicit ObjectFilterBox(QWidget *parent = nullptr,
                             const QString &inputObjectName = {});

    TextInput *input() const { return input_; }
    QToolButton *toggleButton() const;
    QString text() const;
    void setText(const QString &text);
    void clear();
    void setPlaceholderText(const QString &text);
    void setFilterToolTip(const QString &text);
    bool onlyShowMatches() const { return onlyShowMatches_; }
    void setOnlyShowMatches(bool only);

signals:
    void textChanged(const QString &text);
    void onlyShowMatchesChanged(bool only);
    void filterChanged();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    void syncToggleVisuals();
    void syncFrameState(bool focused);

    TextInput *input_ = nullptr;
    Button *onlyMatchesButton_ = nullptr;
    bool onlyShowMatches_ = true;
};

bool onlyShowMatchesFor(const QLineEdit *input);

bool matchesObjectFilterExpression(const QString &candidate,
                                   const QString &expression);

class ObjectFilterProxyModel final : public QSortFilterProxyModel {
    Q_OBJECT

public:
    using QSortFilterProxyModel::QSortFilterProxyModel;

    void setPatternExpression(const QString &expression);
    const QString &patternExpression() const { return expression_; }

    void setOnlyShowMatches(bool only);
    bool onlyShowMatches() const { return onlyShowMatches_; }

    bool rowMatches(int sourceRow,
                    const QModelIndex &sourceParent = {}) const;
    int matchedRowCount() const;

    QVariant data(const QModelIndex &index,
                  int role = Qt::DisplayRole) const override;

protected:
    bool filterAcceptsRow(int sourceRow,
                          const QModelIndex &sourceParent) const override;
    bool lessThan(const QModelIndex &sourceLeft,
                  const QModelIndex &sourceRight) const override;

private:
    bool hasActiveExpression() const;

    QString expression_;
    bool onlyShowMatches_ = true;
};

struct MatchPartitionResult {
    QVector<int> ordered;
    int matchedCount = 0;
};

MatchPartitionResult partitionMatchedIndices(
    int count,
    bool filterActive,
    bool onlyShowMatches,
    const std::function<bool(int)> &isAllowed,
    const std::function<bool(int)> &isMatch);

void applyTreeWidgetObjectFilter(
    QTreeWidget *tree,
    const QString &term,
    bool onlyShowMatches,
    const std::function<bool(QTreeWidgetItem *)> &matcher,
    bool ancestorMatchShowsChildren = false);

} // namespace quesail::ui
