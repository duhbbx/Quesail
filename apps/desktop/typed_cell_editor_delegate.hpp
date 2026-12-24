// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/fk_navigation.hpp"
#include "quesail/typed_cell_editor.hpp"
#include "search_highlights.hpp"

#include <QModelIndex>
#include <QPair>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QString>
#include <QVariant>
#include <QVector>
#include <functional>
#include <optional>

class QAbstractItemView;
class QWidget;

namespace quesail::ui {

/**
 * Type-aware inline cell editor delegate for DataGrid / TableData views.
 * Drop-in replacement for the plain-text CellDelegate in data_pane.cpp,
 * preserving viewport-click commit, Esc revert, model-reset guards, and
 * destroyEditor safety while providing specialized controls per SQL type.
 */
class TypedCellEditorDelegate : public SearchHighlightDelegate {
public:
    using ColumnSpecProvider = std::function<CellEditorSpec(int column)>;
    using ForeignKeyProvider = std::function<std::optional<FkJumpTarget>(int column, const QVariant &value)>;
    using ForeignKeyLookupCallback = std::function<void(
        const FkJumpTarget &target,
        const QString &filter,
        std::function<void(QVector<QPair<QString, QString>>)>)>;

    explicit TypedCellEditorDelegate(QAbstractItemView *view = nullptr, QObject *parent = nullptr);

    void setColumnSpecProvider(ColumnSpecProvider provider);
    void setForeignKeyProvider(ForeignKeyProvider provider);
    void setForeignKeyLookupCallback(ForeignKeyLookupCallback callback);
    void setDialect(DatabaseKind dialect);
    DatabaseKind dialect() const { return dialect_; }

    CellEditorSpec specForIndex(const QModelIndex &index) const;
    static QString currentEditorKindNameForColumn(const CellEditorSpec &spec);

    QWidget *createEditor(QWidget *parent,
                          const QStyleOptionViewItem &option,
                          const QModelIndex &index) const override;
    void setEditorData(QWidget *editor, const QModelIndex &index) const override;
    void setModelData(QWidget *editor,
                      QAbstractItemModel *model,
                      const QModelIndex &index) const override;
    void updateEditorGeometry(QWidget *editor,
                              const QStyleOptionViewItem &option,
                              const QModelIndex &index) const override;
    void destroyEditor(QWidget *editor, const QModelIndex &index) const override;
    bool eventFilter(QObject *object, QEvent *event) override;

    void commitActiveEditor() const;
    QWidget *activeEditor() const { return activeEditor_.data(); }

private:
    void ensureModelResetConnections(const QAbstractItemModel *model) const;
    void installEditorEventFilters(QWidget *editor) const;
    void openExpandedTextDialog(QWidget *container,
                                QWidget *lineEditWidget,
                                const CellEditorSpec &spec) const;
    void openForeignKeyLookupDialog(QWidget *container,
                                    QWidget *lineEditWidget,
                                    const QModelIndex &index,
                                    const FkJumpTarget &target) const;

    DatabaseKind dialect_ = DatabaseKind::SQLite;
    ColumnSpecProvider columnSpecProvider_;
    ForeignKeyProvider foreignKeyProvider_;
    ForeignKeyLookupCallback fkLookupCallback_;

    QPointer<QWidget> watchedViewport_;
    mutable QPointer<const QAbstractItemModel> connectedModel_;
    mutable QPointer<QWidget> activeEditor_;
    mutable QPersistentModelIndex activeIndex_;
    mutable CellEditorSpec activeSpec_;
    mutable bool activeCommitted_ = false;
    mutable bool activeReverted_ = false;
    mutable bool modelResetting_ = false;
    mutable bool modalDialogOpen_ = false;
};

} // namespace quesail::ui
