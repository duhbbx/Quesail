// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "select.hpp"
#include "quesail/database_types.hpp"
#include <QStyledItemDelegate>
#include <functional>

class QModelIndex;

namespace quesail::ui {

class ReferenceSelect final : public Select {
public:
    enum Mode { Single, Fields, IndexTerms, Expression };

    ReferenceSelect(Mode mode, quesail::DatabaseKind driver, QWidget *parent);

    void addChoices(QStringList choices, bool offerDefault = false);
    void showPopup() override;
    void hidePopup() override;
    void setValue(const QString &value);
    const QString &value() const { return value_; }
    bool ignoredLastActivation() const { return ignoredLastActivation_; }

private:
    QString extractFilterQuery(const QString &rawText) const;
    void applyChoice(const QString &choice, bool stripTrailingPartial);

    Mode mode_;
    quesail::DatabaseKind driver_;
    QString value_;
    QString lastToggledValue_;
    bool popupShown_ = false;
    bool allowActivatedFromPopup_ = false;
    bool handlingInlineActivation_ = false;
    bool ignoredLastActivation_ = false;
};

class TableObjectDelegate final : public QStyledItemDelegate {
public:
    using Populate = std::function<void(ReferenceSelect *, const QModelIndex &)>;

    TableObjectDelegate(Populate populate, QObject *parent);

    QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &option,
                          const QModelIndex &index) const override;
    void setEditorData(QWidget *editor, const QModelIndex &index) const override;
    void setModelData(QWidget *editor, QAbstractItemModel *model,
                      const QModelIndex &index) const override;

private:
    Populate populate_;
};

} // namespace quesail::ui
