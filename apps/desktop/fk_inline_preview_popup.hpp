// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "popup_surface.hpp"
#include "quesail/fk_navigation.hpp"
#include "quesail/grid_batch_edit.hpp"
#include "quesail/types.hpp"

#include <QPoint>
#include <QString>
#include <functional>

class QLabel;
class QStackedWidget;
class QTableWidget;

namespace quesail::ui {

class FkInlinePreviewPopup final : public PopupSurface {
public:
    using FetchDoneCallback = std::function<void(const QueryResult &, const QString &error)>;
    using FetchCallback = std::function<void(const QString &sql, FetchDoneCallback done)>;
    using OpenInNewTabCallback = std::function<void(const FkJumpTarget &target)>;

    FkInlinePreviewPopup(const FkJumpTarget &target,
                         const ConnectionProfile &profile,
                         FetchCallback fetchCallback = {},
                         OpenInNewTabCallback onOpenInNewTab = {},
                         QWidget *parent = nullptr);

    void applyResult(const QueryResult &result, const QString &error = {});
    void startFetch();
    void popupAt(const QPoint &globalPos);

    QString previewSql() const { return previewSql_; }
    const FkJumpTarget &target() const { return target_; }

private:
    void applyPopupTheme();
    void updateKeyCopyText(const QueryResult &result);
    void copyKeyValue();

    FkJumpTarget target_;
    ConnectionProfile profile_;
    FetchCallback fetchCallback_;
    OpenInNewTabCallback onOpenInNewTab_;
    QString previewSql_;
    QString keyCopyValue_;

    QLabel *iconLabel_ = nullptr;
    QLabel *titleLabel_ = nullptr;
    QLabel *constraintBadge_ = nullptr;
    QLabel *subtitleLabel_ = nullptr;
    QLabel *metaLabel_ = nullptr;
    QStackedWidget *contentStack_ = nullptr;
    QLabel *loadingLabel_ = nullptr;
    QTableWidget *fieldsTable_ = nullptr;
    QLabel *emptyLabel_ = nullptr;
    QLabel *errorLabel_ = nullptr;

    PushButton *copyKeyButton_ = nullptr;
    PushButton *openTabButton_ = nullptr;
    PushButton *closeButton_ = nullptr;
};

} // namespace quesail::ui
