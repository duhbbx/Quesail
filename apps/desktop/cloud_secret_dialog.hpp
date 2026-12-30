#pragma once

#include "quesail/cloud_auth.hpp"

#include <QDialog>

class QFrame;
class QLabel;
class QPlainTextEdit;

namespace quesail::ui {
class Button;
class CheckBox;
class FormButtons;
class NumberInput;
class Select;
class TextInput;
} // namespace quesail::ui

class CloudSecretDialog final : public QDialog {
    Q_OBJECT

public:
    CloudSecretDialog(const quesail::CloudAuthSpec &authSpec,
                      const quesail::SecretReference &secretRef,
                      QWidget *parent = nullptr);
    ~CloudSecretDialog() override;

    quesail::CloudAuthSpec cloudAuthSpec() const;
    quesail::SecretReference secretReference() const;

private:
    void populateFromInputs(const quesail::CloudAuthSpec &authSpec,
                            const quesail::SecretReference &secretRef);
    void onSecretUriChanged(const QString &uri);
    void detectSecretUri();
    void updateFieldStates();
    void updateCliPreview();
    void runCloudAuthProbe();
    void runSecretProbe();

    bool syncing_ = false;
    bool probing_ = false;
    quesail::Cancellation probeCancel_;

    QLabel *securityBadge_ = nullptr;
    QLabel *previewStatusBadge_ = nullptr;
    QLabel *probeResultLabel_ = nullptr;

    quesail::ui::Select *providerSelect_ = nullptr;
    quesail::ui::TextInput *profileEdit_ = nullptr;
    quesail::ui::TextInput *regionEdit_ = nullptr;
    quesail::ui::TextInput *endpointHostEdit_ = nullptr;
    quesail::ui::NumberInput *endpointPortSpin_ = nullptr;
    quesail::ui::TextInput *dbUserEdit_ = nullptr;
    quesail::ui::TextInput *tenantIdEdit_ = nullptr;
    quesail::ui::TextInput *resourceScopeEdit_ = nullptr;
    quesail::ui::TextInput *krb5ConfigEdit_ = nullptr;
    quesail::ui::TextInput *kerberosPrincipalEdit_ = nullptr;
    quesail::ui::TextInput *kerberosKeytabEdit_ = nullptr;
    quesail::ui::TextInput *kerberosServiceEdit_ = nullptr;
    quesail::ui::CheckBox *kerberosTicketCacheCheck_ = nullptr;

    quesail::ui::Select *secretKindSelect_ = nullptr;
    quesail::ui::TextInput *secretUriEdit_ = nullptr;
    quesail::ui::Button *detectUriButton_ = nullptr;
    quesail::ui::TextInput *vaultAddressEdit_ = nullptr;
    quesail::ui::TextInput *fieldNameEdit_ = nullptr;
    quesail::ui::Select *vaultTransportSelect_ = nullptr;
    quesail::ui::Select *vaultAuthMethodSelect_ = nullptr;
    quesail::ui::TextInput *vaultNamespaceEdit_ = nullptr;
    quesail::ui::TextInput *vaultAuthMountEdit_ = nullptr;
    quesail::ui::TextInput *vaultAuthIdEdit_ = nullptr;
    quesail::ui::TextInput *vaultAuthSecretEdit_ = nullptr;
    quesail::ui::TextInput *usernameFieldEdit_ = nullptr;
    quesail::ui::TextInput *vaultCaFileEdit_ = nullptr;
    quesail::ui::CheckBox *saveVaultAuthSecretCheck_ = nullptr;
    quesail::ui::CheckBox *vaultInsecureSkipVerifyCheck_ = nullptr;

    QPlainTextEdit *cliPreviewEdit_ = nullptr;
    quesail::ui::Button *testCloudButton_ = nullptr;
    quesail::ui::Button *testSecretButton_ = nullptr;
    quesail::ui::FormButtons *formButtons_ = nullptr;
};
