// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/change_plan_audit.hpp"

#include <QVector>

class QEvent;
class QFrame;
class QLabel;
class QTreeWidget;

namespace quesail::ui {

/**
 * Read-only desktop viewer for the hash-chained immutable ChangePlan audit ledger.
 * Verifies SHA-256 chain integrity on every load and shows SQL + rollback preview.
 */
class ChangePlanAuditDialog final : public Dialog {
    Q_OBJECT

public:
    explicit ChangePlanAuditDialog(const QString &dataDirectory,
                                   const QString &profileFilter = {},
                                   QWidget *parent = nullptr);

    void reload();
    int rowCount() const;
    bool isChainValid() const { return chainValid_; }
    QString integritySummary() const;

protected:
    void changeEvent(QEvent *event) override;

private:
    void applyTheme();
    void updateSelectionPreview();
    static QString outcomeLabel(quesail::ChangePlanAuditOutcome outcome);

    QString dataDirectory_;
    QString profileFilter_;
    QVector<quesail::ChangePlanAuditEntry> entries_;
    bool chainValid_ = true;
    int brokenIndex_ = -1;

    QFrame *integrityStrip_ = nullptr;
    QLabel *integrityBadge_ = nullptr;
    QLabel *integrityLabel_ = nullptr;
    QTreeWidget *table_ = nullptr;
    MultiLineInput *sqlPreview_ = nullptr;
    MultiLineInput *rollbackPreview_ = nullptr;
    Button *refreshBtn_ = nullptr;
    Button *closeBtn_ = nullptr;
};

} // namespace quesail::ui
