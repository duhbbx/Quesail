// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "chrome_buttons.hpp"
#include "quesail/k8s_ldap_tools.hpp"

#include <QPointer>
#include <QString>

class QLabel;
class QProcess;
class QTabWidget;
class QTableWidget;

namespace quesail::ui {
class Button;
class MultiLineInput;
class TextInput;
} // namespace quesail::ui

struct LdapOpTarget {
    quesail::LdapConnectionSpec spec;
    QString bindPassword; // strictly in-memory only; never persisted or passed on CLI
};

class LdapEntryEditDialog final : public quesail::ui::Dialog {
    Q_OBJECT
public:
    enum class Mode {
        Create,
        Edit
    };

    explicit LdapEntryEditDialog(const LdapOpTarget &target,
                                 Mode mode = Mode::Create,
                                 const quesail::LdapEntry &initialEntry = {},
                                 QWidget *parent = nullptr);
    ~LdapEntryEditDialog() override;

    QString generatedLdifPreview() const;

signals:
    void directoryChanged();

private:
    QWidget *buildAttributesTab(QWidget *parent);
    QWidget *buildPasswordTab(QWidget *parent);
    QWidget *buildLdifTab(QWidget *parent);

    quesail::LdapEntry currentEntryFromTable() const;
    void loadEntryIntoTable(const quesail::LdapEntry &entry);
    void refreshLdifPreview();
    void applyChanges();
    void resetPassword();
    void deleteEntry();
    void importLdifFromFile();
    void exportLdifToFile();
    void parseLdifIntoTable();
    void runLdapCommand(const QString &program, const QStringList &baseArgs,
                        const QByteArray &stdinBytes, const QString &label,
                        bool emitChangedOnSuccess);
    void setBusy(bool busy);

    LdapOpTarget target_;
    Mode mode_ = Mode::Create;
    quesail::LdapEntry originalEntry_;

    QTabWidget *tabs_ = nullptr;
    quesail::ui::TextInput *dnInput_ = nullptr;
    QTableWidget *attrTable_ = nullptr;
    quesail::ui::Button *addRowBtn_ = nullptr;
    quesail::ui::Button *removeRowBtn_ = nullptr;
    quesail::ui::TextInput *newPasswordInput_ = nullptr;
    quesail::ui::TextInput *confirmPasswordInput_ = nullptr;
    quesail::ui::Button *resetPasswordBtn_ = nullptr;
    quesail::ui::MultiLineInput *ldifEditor_ = nullptr;
    quesail::ui::Button *refreshLdifBtn_ = nullptr;
    quesail::ui::Button *importLdifBtn_ = nullptr;
    quesail::ui::Button *exportLdifBtn_ = nullptr;
    quesail::ui::Button *parseLdifBtn_ = nullptr;
    quesail::ui::Button *applyBtn_ = nullptr;
    quesail::ui::Button *deleteBtn_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    QPointer<QProcess> process_;
    bool busy_ = false;
};
