// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "account_surface_spec.hpp"
#include "quesail/server_accounts.hpp"

#include <QPlainTextEdit>
#include <QPointer>
#include <QStackedWidget>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QGridLayout;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QToolButton;

namespace quesail {

QVector<ServerAccountChange> buildRedisAclChanges(const ServerPrincipal &principal,
                                                  const QStringList &commandRules,
                                                  const QString &keyPattern,
                                                  const QString &channelPattern);

enum class AccountBannerTone { Normal, Warning, Error };

QLabel *accountPlainLabel(const QString &text, const char *name = nullptr, QWidget *parent = nullptr);
QPlainTextEdit *accountMonoDisplay(const char *name, QWidget *parent);
QComboBox *accountPickerField(const char *id, QWidget *parent, const QString &placeholder = {});
QWidget *createAccountBannerRow(QLabel *&outLabel, const char *labelName, const char *copyName, QWidget *parent);
AccountBannerTone inferAccountNoticeTone(const QString &notice);
void setAccountBannerText(QLabel *lbl, const QString &text,
                          AccountBannerTone tone = AccountBannerTone::Normal);

} // namespace quesail

class AccountBatchMatrixWidget final : public QWidget {
    Q_OBJECT
public:
    explicit AccountBatchMatrixWidget(QWidget *parent = nullptr);

    void setPrivileges(const QStringList &privileges);
    QStringList selectedPrivileges() const;
    void setSelectedPrivileges(const QStringList &privileges);
    void selectReadOnlyPreset();
    int pooledCheckboxCount() const { return int(checkboxes_.size()); }

signals:
    void selectionChanged();

private:
    void updateSelectionSummary();

    QStringList currentPrivileges_;
    QVector<QCheckBox *> checkboxes_;
    QGridLayout *grid_ = nullptr;
    QWidget *gridHost_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
    QToolButton *selectAllBtn_ = nullptr;
    QToolButton *clearBtn_ = nullptr;
    QToolButton *readOnlyBtn_ = nullptr;
};

class RedisAclBuilderWidget final : public QWidget {
    Q_OBJECT
public:
    explicit RedisAclBuilderWidget(QWidget *parent = nullptr);

    void setPrincipal(const quesail::ServerPrincipal &principal, bool canWrite);
    QStringList activeCommandRules() const;
    QString keyPattern() const;
    QString channelPattern() const;
    QString livePreviewText() const;
    void refreshThemeStyles();

signals:
    void applyChangesRequested(const QVector<quesail::ServerAccountChange> &changes);

protected:
    void changeEvent(QEvent *event) override;

private:
    void updatePreview();

    quesail::ServerPrincipal principal_;
    bool canWrite_ = false;
    QVector<QToolButton *> ruleChips_;
    QLineEdit *commandInput_ = nullptr;
    QLineEdit *keyPatternInput_ = nullptr;
    QLineEdit *channelPatternInput_ = nullptr;
    QPlainTextEdit *preview_ = nullptr;
    QToolButton *applyCmdBtn_ = nullptr;
    QToolButton *applyKeyBtn_ = nullptr;
    QToolButton *applyChannelBtn_ = nullptr;
    QToolButton *resetPatternsBtn_ = nullptr;
};

class KvAclBuilderWidget final : public QWidget {
    Q_OBJECT
public:
    explicit KvAclBuilderWidget(quesail::AccountEngine engine, QWidget *parent = nullptr);

    void setPrincipal(const quesail::ServerPrincipal &principal, bool canWrite);
    QString livePreviewText() const;
    void refreshThemeStyles();

signals:
    void applyChangeRequested(const quesail::ServerAccountChange &change);

protected:
    void changeEvent(QEvent *event) override;

private:
    quesail::ServerAccountChange buildChange(quesail::AccountAction action) const;
    void updatePreview();

    quesail::AccountEngine engine_;
    quesail::ServerPrincipal principal_;
    bool canWrite_ = false;
    bool isNacos_ = false;
    QToolButton *prefixModeBtn_ = nullptr;
    QToolButton *exactModeBtn_ = nullptr;
    QVector<QToolButton *> permChips_;
    QLineEdit *pathInput_ = nullptr;
    QLabel *previewLabel_ = nullptr;
    QToolButton *grantBtn_ = nullptr;
    QToolButton *revokeBtn_ = nullptr;
};

class ExternalIamInfoCard final : public QWidget {
    Q_OBJECT
public:
    explicit ExternalIamInfoCard(const quesail::AccountSurfaceSpec &spec,
                                 const QString &engineName,
                                 QWidget *parent = nullptr);
    void refreshThemeStyles();

protected:
    void changeEvent(QEvent *event) override;

private:
    QWidget *card_ = nullptr;
    QLabel *badge_ = nullptr;
    QLabel *title_ = nullptr;
    QLabel *desc_ = nullptr;
    QLabel *hint_ = nullptr;
};

class CompactStackedWidget final : public QStackedWidget {
    Q_OBJECT
public:
    explicit CompactStackedWidget(QWidget *parent = nullptr);
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;
};

class AccountPermissionSearchBar final : public QWidget {
    Q_OBJECT
public:
    explicit AccountPermissionSearchBar(QPlainTextEdit *target,
                                        const QString &inputObjectName,
                                        QWidget *parent = nullptr);

    QLineEdit *input() const { return input_; }
    int matchCount() const { return int(matchPositions_.size()); }
    int activeMatchIndex() const { return activeIndex_; }
    void stepNext();
    void stepPrevious();

private:
    void refreshHighlights(bool scrollToActive);
    void stepMatch(int delta);

    QPointer<QPlainTextEdit> target_;
    QLineEdit *input_ = nullptr;
    QLabel *countLabel_ = nullptr;
    QToolButton *prevBtn_ = nullptr;
    QToolButton *nextBtn_ = nullptr;
    QVector<int> matchPositions_;
    int activeIndex_ = -1;
};
