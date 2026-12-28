// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/expired_password.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <atomic>
#include <functional>
#include <memory>

class QEvent;
class QFrame;
class QLabel;

namespace quesail::ui {

class ExpiredPasswordDialog final : public Dialog {
    Q_OBJECT

  public:
    using Executor = std::function<PasswordChangeResult(
        const ConnectionProfile &,
        const QString &,
        const QString &,
        const Cancellation &)>;

    ExpiredPasswordDialog(const ConnectionProfile &profile,
                          const QString &initialOldPassword,
                          const QString &serverError,
                          QWidget *parent = nullptr,
                          Executor executor = {});
    ~ExpiredPasswordDialog() override;

    QString updatedPassword() const { return updatedPassword_; }

  protected:
    void changeEvent(QEvent *event) override;

  private slots:
    void onSubmitClicked();

  private:
    void buildUi(const QString &initialOldPassword, const QString &serverError);
    void applyThemeColors();
    void setWorking(bool working);
    void setStatus(const QString &text, const QString &colorKey);

    ConnectionProfile profile_;
    Executor executor_;
    QString updatedPassword_;
    QString statusColorKey_;
    bool working_ = false;
    std::shared_ptr<std::atomic_bool> cancelToken_;

    QFrame *infoBanner_ = nullptr;
    QLabel *infoLabel_ = nullptr;
    QLabel *envBadge_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    TextInput *currentPasswordInput_ = nullptr;
    TextInput *newPasswordInput_ = nullptr;
    TextInput *confirmPasswordInput_ = nullptr;
    PushButton *cancelButton_ = nullptr;
    PushButton *submitButton_ = nullptr;
};

enum class ExpiredPasswordFlow {
    NotApplicable,
    RetestWithNewPassword,
    ShowReason,
    Cancelled
};

ExpiredPasswordFlow runExpiredPasswordFlow(const ConnectionProfile &profile,
                                           const QString &serverError,
                                           QWidget *parent,
                                           QString *newPasswordOut,
                                           QString *reasonOut);

} // namespace quesail::ui
