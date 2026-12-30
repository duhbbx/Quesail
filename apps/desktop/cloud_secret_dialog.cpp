#include "cloud_secret_dialog.hpp"
#include "background_job.hpp"
#include "quesail/i18n.hpp"
#include "quesail/vault_secret_client.hpp"
#include "components.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPointer>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QThread>
#include <QToolButton>
#include <QVBoxLayout>

#include <cstdio>
#include <memory>

using namespace quesail;
using namespace quesail::ui;

namespace {

void applyStatusBadge(QLabel *badge, const QString &text, const QString &kind) {
    if (!badge)
        return;
    const auto p = themePalette(currentThemeMode());
    QString bg = p.bgSubtle;
    QString fg = p.textSecondary;
    QString border = p.border;
    if (kind == QLatin1String("danger")) {
        bg = p.badgeProdBg;
        fg = p.badgeProdFg;
        border = fg;
    } else if (kind == QLatin1String("warning")) {
        bg = p.badgeTestBg;
        fg = p.badgeTestFg;
        border = fg;
    } else if (kind == QLatin1String("success")) {
        bg = p.badgeDevBg;
        fg = p.badgeDevFg;
        border = fg;
    }
    badge->setText(text);
    badge->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                                        "border-radius:2px; padding:1px 8px; font-size:11px; font-weight:600; }")
                             .arg(bg, fg, border));
}

QString formatArgListPreview(const QString &executable, const QStringList &args) {
    if (executable.isEmpty() || args.isEmpty())
        return QStringLiteral("(参数不完整或尚未启用)");
    QStringList quoted;
    quoted.reserve(args.size());
    for (const QString &arg : args) {
        QString escaped = arg;
        escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
        escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
        quoted << QStringLiteral("\"%1\"").arg(escaped);
    }
    return QStringLiteral("%1  [%2]").arg(executable, quoted.join(QStringLiteral(", ")));
}

QLabel *makeFieldLabel(const QString &text, QWidget *parent) {
    auto *label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    label->setStyleSheet(QStringLiteral("background:transparent; border:0;"));
    return label;
}

} // namespace

CloudSecretDialog::CloudSecretDialog(const CloudAuthSpec &authSpec,
                                     const SecretReference &secretRef,
                                     QWidget *parent)
    : QDialog(parent) {
    setObjectName(QStringLiteral("cloudSecretDialog"));
    setWindowTitle(QStringLiteral("云原生认证与外部密钥管理"));
    setWindowFlag(Qt::WindowContextHelpButtonHint, false);
    resize(780, 760);
    setMinimumSize(680, 620);
    applyTheme(this);

    const auto p = themePalette(currentThemeMode());

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(12);

    // Header card with security badge
    auto *headerCard = new QFrame(this);
    headerCard->setObjectName(QStringLiteral("cloudSecretHeaderCard"));
    styleCardPanel(headerCard, currentThemeMode());
    auto *headerLayout = new QVBoxLayout(headerCard);
    headerLayout->setContentsMargins(14, 10, 14, 10);
    headerLayout->setSpacing(6);

    auto *headerRow = new QHBoxLayout;
    headerRow->setSpacing(10);
    auto *titleLabel = new QLabel(QStringLiteral("云原生身份认证与外部密钥引用"), headerCard);
    titleLabel->setObjectName(QStringLiteral("sectionTitle"));
    titleLabel->setStyleSheet(QStringLiteral("font-size:14px; font-weight:600; background:transparent; border:0;"));
    securityBadge_ = makeBadgeLabel(QStringLiteral("仅运行时内存获取 · 绝不落盘保存"),
                                    QStringLiteral("success"),
                                    headerCard);
    securityBadge_->setObjectName(QStringLiteral("cloudSecretSecurityBadge"));
    headerRow->addWidget(titleLabel);
    headerRow->addWidget(securityBadge_);
    headerRow->addStretch();

    auto *subtitle = new QLabel(
        QStringLiteral("连接配置仅保存非敏感的云认证参数与密钥引用 URI（如 op://、vault://、bw://）。"
                       "临时令牌与密码仅在连接时于内存解析并在销毁时擦除。"),
        headerCard);
    subtitle->setWordWrap(true);
    subtitle->setStyleSheet(QStringLiteral("color:%1; background:transparent; border:0;").arg(p.textSecondary));

    headerLayout->addLayout(headerRow);
    headerLayout->addWidget(subtitle);
    root->addWidget(headerCard);

    // Cloud IAM / Kerberos card
    auto *cloudCard = new QFrame(this);
    cloudCard->setObjectName(QStringLiteral("cloudAuthCard"));
    styleCardPanel(cloudCard, currentThemeMode());
    auto *cloudLayout = new QVBoxLayout(cloudCard);
    cloudLayout->setContentsMargins(14, 10, 14, 12);
    cloudLayout->setSpacing(8);

    auto *cloudTitle = new QLabel(QStringLiteral("云原生 IAM / 企业身份认证"), cloudCard);
    cloudTitle->setStyleSheet(QStringLiteral("font-weight:600; background:transparent; border:0;"));
    cloudLayout->addWidget(cloudTitle);

    auto *cloudGrid = new QGridLayout;
    cloudGrid->setHorizontalSpacing(10);
    cloudGrid->setVerticalSpacing(8);

    providerSelect_ = new Select(cloudCard);
    providerSelect_->setObjectName(QStringLiteral("cloudAuthProviderSelect"));
    for (const CloudAuthProvider provider : {CloudAuthProvider::None,
                                             CloudAuthProvider::AwsIamRds,
                                             CloudAuthProvider::AwsSso,
                                             CloudAuthProvider::AzureEntraId,
                                             CloudAuthProvider::GcpAdcOAuth2,
                                             CloudAuthProvider::KerberosGssapi}) {
        providerSelect_->addItem(cloudAuthProviderLabel(provider), static_cast<int>(provider));
    }

    profileEdit_ = new TextInput(cloudCard);
    profileEdit_->setObjectName(QStringLiteral("cloudAuthProfileEdit"));
    profileEdit_->setPlaceholderText(QStringLiteral("AWS Profile / GCP SA / Kerberos Principal"));

    regionEdit_ = new TextInput(cloudCard);
    regionEdit_->setObjectName(QStringLiteral("cloudAuthRegionEdit"));
    regionEdit_->setPlaceholderText(QStringLiteral("例如 us-east-1"));

    endpointHostEdit_ = new TextInput(cloudCard);
    endpointHostEdit_->setObjectName(QStringLiteral("cloudAuthHostEdit"));
    endpointHostEdit_->setPlaceholderText(QStringLiteral("数据库实例域名"));

    endpointPortSpin_ = new NumberInput(cloudCard);
    endpointPortSpin_->setObjectName(QStringLiteral("cloudAuthPortSpin"));
    endpointPortSpin_->setRange(0, 65535);
    endpointPortSpin_->setSpecialValueText(QStringLiteral("默认"));

    dbUserEdit_ = new TextInput(cloudCard);
    dbUserEdit_->setObjectName(QStringLiteral("cloudAuthDbUserEdit"));
    dbUserEdit_->setPlaceholderText(QStringLiteral("数据库账号"));

    tenantIdEdit_ = new TextInput(cloudCard);
    tenantIdEdit_->setObjectName(QStringLiteral("cloudAuthTenantEdit"));
    tenantIdEdit_->setPlaceholderText(QStringLiteral("Azure Tenant ID (可选)"));

    resourceScopeEdit_ = new TextInput(cloudCard);
    resourceScopeEdit_->setObjectName(QStringLiteral("cloudAuthScopeEdit"));
    resourceScopeEdit_->setPlaceholderText(QStringLiteral("例如 https://ossrdbms-aad.database.windows.net"));

    krb5ConfigEdit_ = new TextInput(cloudCard);
    krb5ConfigEdit_->setObjectName(QStringLiteral("kerberosKrb5ConfigEdit"));
    krb5ConfigEdit_->setPlaceholderText(QStringLiteral("可选 krb5.conf 路径（留空用系统默认）"));

    kerberosPrincipalEdit_ = new TextInput(cloudCard);
    kerberosPrincipalEdit_->setObjectName(QStringLiteral("kerberosPrincipalEdit"));
    kerberosPrincipalEdit_->setPlaceholderText(QStringLiteral("例如 user@EXAMPLE.COM"));

    kerberosKeytabEdit_ = new TextInput(cloudCard);
    kerberosKeytabEdit_->setObjectName(QStringLiteral("kerberosKeytabEdit"));
    kerberosKeytabEdit_->setPlaceholderText(QStringLiteral("可选 Keytab 文件路径"));

    kerberosServiceEdit_ = new TextInput(cloudCard);
    kerberosServiceEdit_->setObjectName(QStringLiteral("kerberosServiceEdit"));
    kerberosServiceEdit_->setPlaceholderText(QStringLiteral("例如 postgres / hive / HTTP"));

    kerberosTicketCacheCheck_ = new CheckBox(QStringLiteral("允许使用系统现有 Kerberos 票据缓存 (klist)"), cloudCard);
    kerberosTicketCacheCheck_->setObjectName(QStringLiteral("kerberosUseTicketCacheCheck"));
    kerberosTicketCacheCheck_->setChecked(true);

    cloudGrid->addWidget(makeFieldLabel(QStringLiteral("认证提供方"), cloudCard), 0, 0);
    cloudGrid->addWidget(providerSelect_, 0, 1);
    cloudGrid->addWidget(makeFieldLabel(QStringLiteral("Profile / 主体"), cloudCard), 0, 2);
    cloudGrid->addWidget(profileEdit_, 0, 3);

    cloudGrid->addWidget(makeFieldLabel(QStringLiteral("云区域 Region"), cloudCard), 1, 0);
    cloudGrid->addWidget(regionEdit_, 1, 1);
    cloudGrid->addWidget(makeFieldLabel(QStringLiteral("数据库用户"), cloudCard), 1, 2);
    cloudGrid->addWidget(dbUserEdit_, 1, 3);

    cloudGrid->addWidget(makeFieldLabel(QStringLiteral("目标主机"), cloudCard), 2, 0);
    cloudGrid->addWidget(endpointHostEdit_, 2, 1);
    cloudGrid->addWidget(makeFieldLabel(QStringLiteral("目标端口"), cloudCard), 2, 2);
    cloudGrid->addWidget(endpointPortSpin_, 2, 3);

    cloudGrid->addWidget(makeFieldLabel(QStringLiteral("Tenant ID"), cloudCard), 3, 0);
    cloudGrid->addWidget(tenantIdEdit_, 3, 1);
    cloudGrid->addWidget(makeFieldLabel(QStringLiteral("Resource Scope"), cloudCard), 3, 2);
    cloudGrid->addWidget(resourceScopeEdit_, 3, 3);

    cloudGrid->addWidget(makeFieldLabel(QStringLiteral("Kerberos 主体"), cloudCard), 4, 0);
    cloudGrid->addWidget(kerberosPrincipalEdit_, 4, 1);
    cloudGrid->addWidget(makeFieldLabel(QStringLiteral("服务名 (krbsrvname)"), cloudCard), 4, 2);
    cloudGrid->addWidget(kerberosServiceEdit_, 4, 3);

    cloudGrid->addWidget(makeFieldLabel(QStringLiteral("krb5.conf 路径"), cloudCard), 5, 0);
    cloudGrid->addWidget(krb5ConfigEdit_, 5, 1);
    cloudGrid->addWidget(makeFieldLabel(QStringLiteral("Keytab 路径"), cloudCard), 5, 2);
    cloudGrid->addWidget(kerberosKeytabEdit_, 5, 3);

    cloudGrid->addWidget(kerberosTicketCacheCheck_, 6, 1, 1, 3);

    cloudGrid->setColumnStretch(1, 1);
    cloudGrid->setColumnStretch(3, 1);
    cloudLayout->addLayout(cloudGrid);
    root->addWidget(cloudCard);

    // External secret manager card
    auto *secretCard = new QFrame(this);
    secretCard->setObjectName(QStringLiteral("externalSecretCard"));
    styleCardPanel(secretCard, currentThemeMode());
    auto *secretLayout = new QVBoxLayout(secretCard);
    secretLayout->setContentsMargins(14, 10, 14, 12);
    secretLayout->setSpacing(8);

    auto *secretTitle = new QLabel(QStringLiteral("企业外部密钥管理器"), secretCard);
    secretTitle->setStyleSheet(QStringLiteral("font-weight:600; background:transparent; border:0;"));
    secretLayout->addWidget(secretTitle);

    auto *secretGrid = new QGridLayout;
    secretGrid->setHorizontalSpacing(10);
    secretGrid->setVerticalSpacing(8);

    secretKindSelect_ = new Select(secretCard);
    secretKindSelect_->setObjectName(QStringLiteral("secretManagerKindSelect"));
    for (const SecretManagerKind kind : {SecretManagerKind::None,
                                         SecretManagerKind::HashiCorpVault,
                                         SecretManagerKind::OnePasswordCli,
                                         SecretManagerKind::BitwardenCli}) {
        secretKindSelect_->addItem(secretManagerKindLabel(kind), static_cast<int>(kind));
    }

    secretUriEdit_ = new TextInput(secretCard);
    secretUriEdit_->setObjectName(QStringLiteral("secretReferenceUriEdit"));
    secretUriEdit_->setPlaceholderText(QStringLiteral("op://vault/item/password 或 vault://kv/data/path#password 或 bw://item-id#password"));

    detectUriButton_ = new Button(QStringLiteral("解析 URI"), QStringLiteral("detectSecretUriButton"), secretCard);

    vaultAddressEdit_ = new TextInput(secretCard);
    vaultAddressEdit_->setObjectName(QStringLiteral("vaultAddressEdit"));
    vaultAddressEdit_->setPlaceholderText(QStringLiteral("Vault VAULT_ADDR (如 https://vault.internal:8200) 或 1Password 账户"));

    fieldNameEdit_ = new TextInput(secretCard);
    fieldNameEdit_->setObjectName(QStringLiteral("secretFieldNameEdit"));
    fieldNameEdit_->setPlaceholderText(QStringLiteral("字段名 (如 password)"));

    auto *uriRow = new QHBoxLayout;
    uriRow->setSpacing(6);
    uriRow->addWidget(secretUriEdit_, 1);
    uriRow->addWidget(detectUriButton_);

    secretGrid->addWidget(makeFieldLabel(QStringLiteral("密钥管理类型"), secretCard), 0, 0);
    secretGrid->addWidget(secretKindSelect_, 0, 1);
    secretGrid->addWidget(makeFieldLabel(QStringLiteral("字段名"), secretCard), 0, 2);
    secretGrid->addWidget(fieldNameEdit_, 0, 3);

    secretGrid->addWidget(makeFieldLabel(QStringLiteral("密钥引用 URI"), secretCard), 1, 0);
    secretGrid->addLayout(uriRow, 1, 1, 1, 3);

    secretGrid->addWidget(makeFieldLabel(QStringLiteral("服务地址 / 账户"), secretCard), 2, 0);
    secretGrid->addWidget(vaultAddressEdit_, 2, 1, 1, 3);

    vaultTransportSelect_ = new Select(secretCard);
    vaultTransportSelect_->setObjectName(QStringLiteral("vaultTransportSelect"));
    for (const VaultTransportMode mode : {VaultTransportMode::HttpApi, VaultTransportMode::Cli})
        vaultTransportSelect_->addItem(vaultTransportModeLabel(mode), static_cast<int>(mode));

    vaultAuthMethodSelect_ = new Select(secretCard);
    vaultAuthMethodSelect_->setObjectName(QStringLiteral("vaultAuthMethodSelect"));
    for (const VaultAuthMethod method : {VaultAuthMethod::Token, VaultAuthMethod::AppRole, VaultAuthMethod::Userpass})
        vaultAuthMethodSelect_->addItem(vaultAuthMethodLabel(method), static_cast<int>(method));

    vaultNamespaceEdit_ = new TextInput(secretCard);
    vaultNamespaceEdit_->setObjectName(QStringLiteral("vaultNamespaceEdit"));
    vaultNamespaceEdit_->setPlaceholderText(QStringLiteral("Enterprise Namespace（可选）"));

    vaultAuthMountEdit_ = new TextInput(secretCard);
    vaultAuthMountEdit_->setObjectName(QStringLiteral("vaultAuthMountEdit"));
    vaultAuthMountEdit_->setPlaceholderText(QStringLiteral("默认 approle / userpass"));

    vaultAuthIdEdit_ = new TextInput(secretCard);
    vaultAuthIdEdit_->setObjectName(QStringLiteral("vaultAuthIdEdit"));
    vaultAuthIdEdit_->setPlaceholderText(QStringLiteral("Role ID 或 Userpass 用户名"));

    vaultAuthSecretEdit_ = new TextInput(secretCard);
    vaultAuthSecretEdit_->setObjectName(QStringLiteral("vaultAuthSecretEdit"));
    vaultAuthSecretEdit_->setEchoMode(QLineEdit::Password);
    vaultAuthSecretEdit_->setPlaceholderText(QStringLiteral("Token / Secret ID / 密码（留空可读取 VAULT_TOKEN）"));

    usernameFieldEdit_ = new TextInput(secretCard);
    usernameFieldEdit_->setObjectName(QStringLiteral("vaultUsernameFieldEdit"));
    usernameFieldEdit_->setPlaceholderText(QStringLiteral("可选，如 username"));

    vaultCaFileEdit_ = new TextInput(secretCard);
    vaultCaFileEdit_->setObjectName(QStringLiteral("vaultCaFileEdit"));
    vaultCaFileEdit_->setPlaceholderText(QStringLiteral("自定义 CA 证书路径（可选）"));

    saveVaultAuthSecretCheck_ = new CheckBox(QStringLiteral("记住 Vault 认证凭据（本机加密）"), secretCard);
    saveVaultAuthSecretCheck_->setObjectName(QStringLiteral("saveVaultAuthSecretCheck"));

    vaultInsecureSkipVerifyCheck_ = new CheckBox(QStringLiteral("跳过 TLS 证书校验（仅测试环境）"), secretCard);
    vaultInsecureSkipVerifyCheck_->setObjectName(QStringLiteral("vaultInsecureSkipVerifyCheck"));

    secretGrid->addWidget(makeFieldLabel(QStringLiteral("Vault 访问模式"), secretCard), 3, 0);
    secretGrid->addWidget(vaultTransportSelect_, 3, 1);
    secretGrid->addWidget(makeFieldLabel(QStringLiteral("Vault 认证方式"), secretCard), 3, 2);
    secretGrid->addWidget(vaultAuthMethodSelect_, 3, 3);

    secretGrid->addWidget(makeFieldLabel(QStringLiteral("Namespace"), secretCard), 4, 0);
    secretGrid->addWidget(vaultNamespaceEdit_, 4, 1);
    secretGrid->addWidget(makeFieldLabel(QStringLiteral("认证挂载路径"), secretCard), 4, 2);
    secretGrid->addWidget(vaultAuthMountEdit_, 4, 3);

    secretGrid->addWidget(makeFieldLabel(QStringLiteral("Role ID / 用户"), secretCard), 5, 0);
    secretGrid->addWidget(vaultAuthIdEdit_, 5, 1);
    secretGrid->addWidget(makeFieldLabel(QStringLiteral("认证凭据"), secretCard), 5, 2);
    secretGrid->addWidget(vaultAuthSecretEdit_, 5, 3);

    secretGrid->addWidget(makeFieldLabel(QStringLiteral("用户名字段"), secretCard), 6, 0);
    secretGrid->addWidget(usernameFieldEdit_, 6, 1);
    secretGrid->addWidget(makeFieldLabel(QStringLiteral("Vault CA 证书"), secretCard), 6, 2);
    secretGrid->addWidget(vaultCaFileEdit_, 6, 3);

    secretGrid->addWidget(saveVaultAuthSecretCheck_, 7, 1);
    secretGrid->addWidget(vaultInsecureSkipVerifyCheck_, 7, 3);

    secretGrid->setColumnStretch(1, 1);
    secretGrid->setColumnStretch(3, 1);
    secretLayout->addLayout(secretGrid);
    root->addWidget(secretCard);

    // Non-blocking CLI argument preview & runtime verification card
    auto *previewCard = new QFrame(this);
    previewCard->setObjectName(QStringLiteral("cliPreviewCard"));
    styleCardPanel(previewCard, currentThemeMode());
    auto *previewLayout = new QVBoxLayout(previewCard);
    previewLayout->setContentsMargins(14, 10, 14, 10);
    previewLayout->setSpacing(6);

    auto *previewHeader = new QHBoxLayout;
    previewHeader->setSpacing(8);
    auto *previewTitle = new QLabel(QStringLiteral("安全 CLI 参数预览 (直接传递参数列表，禁用 Shell 拼接)"), previewCard);
    previewTitle->setStyleSheet(QStringLiteral("font-weight:600; background:transparent; border:0;"));
    previewStatusBadge_ = makeBadgeLabel(QStringLiteral("未启用"), QStringLiteral("default"), previewCard);
    previewStatusBadge_->setObjectName(QStringLiteral("cliPreviewStatusBadge"));

    testCloudButton_ = new Button(QStringLiteral("测试云认证"), QStringLiteral("testCloudAuthButton"), previewCard);
    testSecretButton_ = new Button(QStringLiteral("测试密钥解析"), QStringLiteral("testSecretResolveButton"), previewCard);

    previewHeader->addWidget(previewTitle);
    previewHeader->addWidget(previewStatusBadge_);
    previewHeader->addStretch();
    previewHeader->addWidget(testCloudButton_);
    previewHeader->addWidget(testSecretButton_);
    previewLayout->addLayout(previewHeader);

    cliPreviewEdit_ = new QPlainTextEdit(previewCard);
    cliPreviewEdit_->setObjectName(QStringLiteral("cliArgsPreviewEdit"));
    cliPreviewEdit_->setReadOnly(true);
    cliPreviewEdit_->setMaximumHeight(92);
    cliPreviewEdit_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    previewLayout->addWidget(cliPreviewEdit_);

    probeResultLabel_ = new QLabel(QString(), previewCard);
    probeResultLabel_->setObjectName(QStringLiteral("cloudProbeResultLabel"));
    probeResultLabel_->setTextFormat(Qt::PlainText);
    probeResultLabel_->setWordWrap(true);
    probeResultLabel_->setStyleSheet(QStringLiteral("color:%1; background:transparent; border:0;").arg(p.textSecondary));
    previewLayout->addWidget(probeResultLabel_);

    root->addWidget(previewCard, 1);

    // Footer buttons
    formButtons_ = new FormButtons(this);
    root->addWidget(formButtons_);

    connect(formButtons_, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(formButtons_, &QDialogButtonBox::rejected, this, &QDialog::reject);

    populateFromInputs(authSpec, secretRef);

    auto refresh = [this] {
        if (syncing_)
            return;
        updateFieldStates();
        updateCliPreview();
    };

    connect(providerSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, refresh);
    connect(profileEdit_, &QLineEdit::textChanged, this, refresh);
    connect(regionEdit_, &QLineEdit::textChanged, this, refresh);
    connect(endpointHostEdit_, &QLineEdit::textChanged, this, refresh);
    connect(endpointPortSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, refresh);
    connect(dbUserEdit_, &QLineEdit::textChanged, this, refresh);
    connect(tenantIdEdit_, &QLineEdit::textChanged, this, refresh);
    connect(resourceScopeEdit_, &QLineEdit::textChanged, this, refresh);
    connect(krb5ConfigEdit_, &QLineEdit::textChanged, this, refresh);
    connect(kerberosPrincipalEdit_, &QLineEdit::textChanged, this, refresh);
    connect(kerberosKeytabEdit_, &QLineEdit::textChanged, this, refresh);
    connect(kerberosServiceEdit_, &QLineEdit::textChanged, this, refresh);
    connect(kerberosTicketCacheCheck_, &QCheckBox::toggled, this, refresh);

    connect(secretKindSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, refresh);
    connect(secretUriEdit_, &QLineEdit::textChanged, this, &CloudSecretDialog::onSecretUriChanged);
    connect(vaultAddressEdit_, &QLineEdit::textChanged, this, refresh);
    connect(fieldNameEdit_, &QLineEdit::textChanged, this, refresh);
    connect(vaultTransportSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, refresh);
    connect(vaultAuthMethodSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, refresh);
    connect(vaultNamespaceEdit_, &QLineEdit::textChanged, this, refresh);
    connect(vaultAuthMountEdit_, &QLineEdit::textChanged, this, refresh);
    connect(vaultAuthIdEdit_, &QLineEdit::textChanged, this, refresh);
    connect(vaultAuthSecretEdit_, &QLineEdit::textChanged, this, refresh);
    connect(usernameFieldEdit_, &QLineEdit::textChanged, this, refresh);
    connect(vaultCaFileEdit_, &QLineEdit::textChanged, this, refresh);
    connect(saveVaultAuthSecretCheck_, &QCheckBox::toggled, this, refresh);
    connect(vaultInsecureSkipVerifyCheck_, &QCheckBox::toggled, this, refresh);
    connect(detectUriButton_, &QToolButton::clicked, this, &CloudSecretDialog::detectSecretUri);

    connect(testCloudButton_, &QToolButton::clicked, this, &CloudSecretDialog::runCloudAuthProbe);
    connect(testSecretButton_, &QToolButton::clicked, this, &CloudSecretDialog::runSecretProbe);
}

CloudSecretDialog::~CloudSecretDialog() {
    if (probeCancel_)
        probeCancel_->store(true);
}

void CloudSecretDialog::populateFromInputs(const CloudAuthSpec &authSpec, const SecretReference &secretRef) {
    syncing_ = true;
    const QSignalBlocker b1(providerSelect_);
    const QSignalBlocker b2(secretKindSelect_);

    const int providerIdx = providerSelect_->findData(static_cast<int>(authSpec.provider));
    providerSelect_->setCurrentIndex(providerIdx >= 0 ? providerIdx : 0);
    profileEdit_->setText(authSpec.profileName);
    regionEdit_->setText(authSpec.region);
    endpointHostEdit_->setText(authSpec.endpointHost);
    endpointPortSpin_->setValue(qBound(0, authSpec.endpointPort, 65535));
    dbUserEdit_->setText(authSpec.dbUser);
    tenantIdEdit_->setText(authSpec.tenantId);
    resourceScopeEdit_->setText(authSpec.resourceScope);
    krb5ConfigEdit_->setText(authSpec.krb5ConfigPath);
    kerberosPrincipalEdit_->setText(authSpec.kerberosPrincipal);
    kerberosKeytabEdit_->setText(authSpec.kerberosKeytabPath);
    kerberosServiceEdit_->setText(authSpec.kerberosServiceName);
    kerberosTicketCacheCheck_->setChecked(authSpec.kerberosUseTicketCache);

    const int kindIdx = secretKindSelect_->findData(static_cast<int>(secretRef.kind));
    secretKindSelect_->setCurrentIndex(kindIdx >= 0 ? kindIdx : 0);
    secretUriEdit_->setText(secretRef.referenceUri);
    vaultAddressEdit_->setText(secretRef.vaultAddress);
    fieldNameEdit_->setText(secretRef.fieldName);
    const int transportIdx = vaultTransportSelect_->findData(static_cast<int>(secretRef.vaultTransport));
    vaultTransportSelect_->setCurrentIndex(transportIdx >= 0 ? transportIdx : 0);
    const int authIdx = vaultAuthMethodSelect_->findData(static_cast<int>(secretRef.vaultAuthMethod));
    vaultAuthMethodSelect_->setCurrentIndex(authIdx >= 0 ? authIdx : 0);
    vaultNamespaceEdit_->setText(secretRef.vaultNamespace);
    vaultAuthMountEdit_->setText(secretRef.vaultAuthMount);
    vaultAuthIdEdit_->setText(secretRef.vaultAuthId);
    vaultAuthSecretEdit_->setText(secretRef.vaultAuthSecret);
    usernameFieldEdit_->setText(secretRef.usernameField);
    vaultCaFileEdit_->setText(secretRef.vaultCaFile);
    saveVaultAuthSecretCheck_->setChecked(secretRef.saveVaultAuthSecret);
    vaultInsecureSkipVerifyCheck_->setChecked(secretRef.vaultInsecureSkipVerify);

    syncing_ = false;
    updateFieldStates();
    updateCliPreview();
}

CloudAuthSpec CloudSecretDialog::cloudAuthSpec() const {
    CloudAuthSpec spec;
    spec.provider = static_cast<CloudAuthProvider>(providerSelect_->currentData().toInt());
    spec.profileName = profileEdit_->text().trimmed();
    spec.region = regionEdit_->text().trimmed();
    spec.endpointHost = endpointHostEdit_->text().trimmed();
    spec.endpointPort = endpointPortSpin_->value();
    spec.dbUser = dbUserEdit_->text().trimmed();
    spec.tenantId = tenantIdEdit_->text().trimmed();
    spec.resourceScope = resourceScopeEdit_->text().trimmed();
    spec.krb5ConfigPath = krb5ConfigEdit_->text().trimmed();
    spec.kerberosPrincipal = kerberosPrincipalEdit_->text().trimmed();
    spec.kerberosKeytabPath = kerberosKeytabEdit_->text().trimmed();
    spec.kerberosServiceName = kerberosServiceEdit_->text().trimmed();
    spec.kerberosUseTicketCache = kerberosTicketCacheCheck_->isChecked();
    return spec;
}

SecretReference CloudSecretDialog::secretReference() const {
    SecretReference ref;
    ref.kind = static_cast<SecretManagerKind>(secretKindSelect_->currentData().toInt());
    ref.referenceUri = secretUriEdit_->text().trimmed();
    ref.vaultAddress = vaultAddressEdit_->text().trimmed();
    ref.fieldName = fieldNameEdit_->text().trimmed();
    ref.vaultTransport = static_cast<VaultTransportMode>(vaultTransportSelect_->currentData().toInt());
    ref.vaultAuthMethod = static_cast<VaultAuthMethod>(vaultAuthMethodSelect_->currentData().toInt());
    ref.vaultNamespace = vaultNamespaceEdit_->text().trimmed();
    ref.vaultAuthMount = vaultAuthMountEdit_->text().trimmed();
    ref.vaultAuthId = vaultAuthIdEdit_->text().trimmed();
    ref.vaultAuthSecret = vaultAuthSecretEdit_->text();
    ref.usernameField = usernameFieldEdit_->text().trimmed();
    ref.vaultCaFile = vaultCaFileEdit_->text().trimmed();
    ref.saveVaultAuthSecret = saveVaultAuthSecretCheck_->isChecked();
    ref.vaultInsecureSkipVerify = vaultInsecureSkipVerifyCheck_->isChecked();
    return ref;
}

void CloudSecretDialog::onSecretUriChanged(const QString &uri) {
    if (syncing_)
        return;
    const SecretReference parsed = parseSecretReferenceUri(uri);
    if (parsed.kind != SecretManagerKind::None) {
        syncing_ = true;
        const auto currentKind = static_cast<SecretManagerKind>(secretKindSelect_->currentData().toInt());
        if (currentKind == SecretManagerKind::None || currentKind != parsed.kind) {
            const int idx = secretKindSelect_->findData(static_cast<int>(parsed.kind));
            if (idx >= 0)
                secretKindSelect_->setCurrentIndex(idx);
        }
        if (!parsed.fieldName.isEmpty() && fieldNameEdit_->text().trimmed().isEmpty())
            fieldNameEdit_->setText(parsed.fieldName);
        syncing_ = false;
    }
    updateFieldStates();
    updateCliPreview();
}

void CloudSecretDialog::detectSecretUri() {
    const SecretReference parsed = parseSecretReferenceUri(secretUriEdit_->text());
    if (parsed.kind == SecretManagerKind::None) {
        probeResultLabel_->setText(
            QStringLiteral("未能识别 URI 前缀，请使用 op://、vault:// 或 bw:// 开头。"));
        return;
    }
    syncing_ = true;
    const int idx = secretKindSelect_->findData(static_cast<int>(parsed.kind));
    if (idx >= 0)
        secretKindSelect_->setCurrentIndex(idx);
    if (!parsed.fieldName.isEmpty())
        fieldNameEdit_->setText(parsed.fieldName);
    syncing_ = false;
    updateFieldStates();
    updateCliPreview();
    probeResultLabel_->setText(
        quesail::trText(QStringLiteral("已识别外部密钥源: %1")).arg(secretManagerKindLabel(parsed.kind)));
}

void CloudSecretDialog::updateFieldStates() {
    const CloudAuthProvider provider = static_cast<CloudAuthProvider>(providerSelect_->currentData().toInt());
    const bool cloudEnabled = provider != CloudAuthProvider::None;

    profileEdit_->setEnabled(cloudEnabled);
    regionEdit_->setEnabled(provider == CloudAuthProvider::AwsIamRds || provider == CloudAuthProvider::AwsSso);
    endpointHostEdit_->setEnabled(cloudEnabled);
    endpointPortSpin_->setEnabled(provider == CloudAuthProvider::AwsIamRds || provider == CloudAuthProvider::AwsSso);
    dbUserEdit_->setEnabled(cloudEnabled);
    tenantIdEdit_->setEnabled(provider == CloudAuthProvider::AzureEntraId);
    resourceScopeEdit_->setEnabled(provider == CloudAuthProvider::AzureEntraId ||
                                   provider == CloudAuthProvider::GcpAdcOAuth2);
    const bool kerberos = provider == CloudAuthProvider::KerberosGssapi;
    krb5ConfigEdit_->setEnabled(kerberos);
    kerberosPrincipalEdit_->setEnabled(kerberos);
    kerberosKeytabEdit_->setEnabled(kerberos);
    kerberosServiceEdit_->setEnabled(kerberos);
    kerberosTicketCacheCheck_->setEnabled(kerberos);

    const SecretManagerKind secretKind = static_cast<SecretManagerKind>(secretKindSelect_->currentData().toInt());
    const bool secretEnabled = secretKind != SecretManagerKind::None || !secretUriEdit_->text().trimmed().isEmpty();
    const bool isVault = secretKind == SecretManagerKind::HashiCorpVault;
    const bool isVaultHttp = isVault &&
        static_cast<VaultTransportMode>(vaultTransportSelect_->currentData().toInt()) == VaultTransportMode::HttpApi;
    const auto vaultAuth = static_cast<VaultAuthMethod>(vaultAuthMethodSelect_->currentData().toInt());
    vaultAddressEdit_->setEnabled(isVault || secretKind == SecretManagerKind::OnePasswordCli);
    fieldNameEdit_->setEnabled(secretEnabled);
    vaultTransportSelect_->setEnabled(isVault);
    vaultAuthMethodSelect_->setEnabled(isVaultHttp);
    vaultNamespaceEdit_->setEnabled(isVault);
    vaultAuthMountEdit_->setEnabled(isVaultHttp && vaultAuth != VaultAuthMethod::Token);
    vaultAuthIdEdit_->setEnabled(isVaultHttp && vaultAuth != VaultAuthMethod::Token);
    vaultAuthSecretEdit_->setEnabled(isVault);
    usernameFieldEdit_->setEnabled(isVaultHttp);
    vaultCaFileEdit_->setEnabled(isVaultHttp);
    saveVaultAuthSecretCheck_->setEnabled(isVault);
    vaultInsecureSkipVerifyCheck_->setEnabled(isVaultHttp);

    testCloudButton_->setEnabled(!probing_ && cloudEnabled);
    testSecretButton_->setEnabled(!probing_ && secretEnabled);
}

void CloudSecretDialog::updateCliPreview() {
    const CloudAuthSpec spec = cloudAuthSpec();
    const SecretReference ref = secretReference();

    QStringList lines;
    bool hasAnyConfigured = false;
    bool incomplete = false;

    if (spec.provider != CloudAuthProvider::None) {
        hasAnyConfigured = true;
        switch (spec.provider) {
        case CloudAuthProvider::AwsIamRds: {
            const QStringList args = buildAwsRdsTokenArgs(spec);
            lines << quesail::trText(QStringLiteral("[云认证] %1")).arg(formatArgListPreview(QStringLiteral("aws"), args));
            if (spec.endpointHost.isEmpty() || spec.region.isEmpty() || spec.dbUser.isEmpty())
                incomplete = true;
            break;
        }
        case CloudAuthProvider::AwsSso: {
            if (!spec.endpointHost.isEmpty() && !spec.region.isEmpty() && !spec.dbUser.isEmpty()) {
                lines << quesail::trText(QStringLiteral("[云认证] %1"))
                             .arg(formatArgListPreview(QStringLiteral("aws"), buildAwsRdsTokenArgs(spec)));
            } else {
                const QStringList args{QStringLiteral("configure"), QStringLiteral("export-credentials"),
                                       QStringLiteral("--profile"),
                                       spec.profileName.isEmpty() ? QStringLiteral("<profile>") : spec.profileName,
                                       QStringLiteral("--format"), QStringLiteral("process")};
                lines << quesail::trText(QStringLiteral("[云认证] %1")).arg(formatArgListPreview(QStringLiteral("aws"), args));
                if (spec.profileName.isEmpty())
                    incomplete = true;
            }
            break;
        }
        case CloudAuthProvider::AzureEntraId: {
            const QStringList args = buildAzureTokenArgs(spec);
            lines << quesail::trText(QStringLiteral("[云认证] %1")).arg(formatArgListPreview(QStringLiteral("az"), args));
            if (spec.resourceScope.isEmpty() && spec.endpointHost.isEmpty())
                incomplete = true;
            break;
        }
        case CloudAuthProvider::GcpAdcOAuth2: {
            const QStringList args = buildGcpAdcTokenArgs(spec);
            lines << quesail::trText(QStringLiteral("[云认证] %1")).arg(formatArgListPreview(QStringLiteral("gcloud"), args));
            break;
        }
        case CloudAuthProvider::KerberosGssapi: {
            if (!spec.kerberosKeytabPath.isEmpty() && !spec.kerberosPrincipal.isEmpty()) {
                lines << quesail::trText(QStringLiteral("[云认证] %1"))
                             .arg(formatArgListPreview(QStringLiteral("kinit"), buildKerberosInitArgs(spec)));
            } else {
                lines << quesail::trText(QStringLiteral("[云认证] %1"))
                             .arg(formatArgListPreview(QStringLiteral("klist"), buildKerberosListArgs(spec)));
            }
            if (!spec.kerberosUseTicketCache &&
                (spec.kerberosKeytabPath.isEmpty() || spec.kerberosPrincipal.isEmpty()))
                incomplete = true;
            break;
        }
        case CloudAuthProvider::None:
            break;
        }
    }

    if (ref.kind != SecretManagerKind::None) {
        hasAnyConfigured = true;
        switch (ref.kind) {
        case SecretManagerKind::HashiCorpVault: {
            if (ref.vaultTransport == VaultTransportMode::HttpApi) {
                lines << quesail::trText(QStringLiteral("[Vault HTTP API] %1")).arg(formatVaultHttpPreview(ref));
                if (ref.referenceUri.trimmed().isEmpty())
                    incomplete = true;
            } else {
                const QStringList args = buildVaultArgs(ref);
                lines << quesail::trText(QStringLiteral("[外部密钥] %1")).arg(formatArgListPreview(QStringLiteral("vault"), args));
                if (args.isEmpty())
                    incomplete = true;
            }
            break;
        }
        case SecretManagerKind::OnePasswordCli: {
            const QStringList args = buildOnePasswordArgs(ref);
            lines << quesail::trText(QStringLiteral("[外部密钥] %1")).arg(formatArgListPreview(QStringLiteral("op"), args));
            if (args.isEmpty())
                incomplete = true;
            break;
        }
        case SecretManagerKind::BitwardenCli: {
            const QStringList args = buildBitwardenArgs(ref);
            lines << quesail::trText(QStringLiteral("[外部密钥] %1")).arg(formatArgListPreview(QStringLiteral("bw"), args));
            if (args.isEmpty())
                incomplete = true;
            break;
        }
        case SecretManagerKind::None:
            break;
        }
    }

    if (!hasAnyConfigured) {
        cliPreviewEdit_->setPlainText(QStringLiteral("当前未启用云认证或外部密钥管理器，连接将使用常规凭据方式。"));
        applyStatusBadge(previewStatusBadge_, QStringLiteral("未启用"), QStringLiteral("default"));
    } else if (incomplete) {
        cliPreviewEdit_->setPlainText(lines.join(QLatin1Char('\n')));
        applyStatusBadge(previewStatusBadge_, QStringLiteral("参数待补全"), QStringLiteral("warning"));
    } else {
        cliPreviewEdit_->setPlainText(lines.join(QLatin1Char('\n')));
        applyStatusBadge(previewStatusBadge_, QStringLiteral("参数就绪"), QStringLiteral("success"));
    }
}

void CloudSecretDialog::runCloudAuthProbe() {
    if (probing_)
        return;
    const CloudAuthSpec spec = cloudAuthSpec();
    if (probeCancel_)
        probeCancel_->store(true);
    probeCancel_ = cancellation();
    const Cancellation cancel = probeCancel_;

    probing_ = true;
    updateFieldStates();
    probeResultLabel_->setText(QStringLiteral("正在后台验证云原生认证命令行"));

    struct ProbeOutcome {
        bool hasToken = false;
        int tokenLen = 0;
        qint64 expiresAt = 0;
        QString summary;
        QString error;
    };
    auto outcome = std::make_shared<ProbeOutcome>();
    QPointer<CloudSecretDialog> guard(this);

    QThread *worker = quesail::ui::createGuardedThread(
        "cloud-auth-probe",
        [spec, cancel, outcome] {
            CloudAuthToken tok = resolveCloudAuthToken(spec, cancel, 10000);
            outcome->hasToken = !tok.secretToken.isEmpty() && tok.error.isEmpty();
            outcome->tokenLen = tok.secretToken.size();
            outcome->expiresAt = tok.expiresAtEpochSec;
            outcome->summary = tok.providerSummary;
            outcome->error = tok.error;
            tok.scrub();
        },
        [outcome](const QString &err) {
            outcome->hasToken = false;
            outcome->error = err;
        });

    connect(worker, &QThread::finished, this, [guard, outcome] {
        if (!guard)
            return;
        guard->probing_ = false;
        guard->updateFieldStates();
        if (outcome->hasToken) {
            char msg[160] = {};
            std::snprintf(msg, sizeof(msg), "验证通过: 令牌长度 %d 字符 (已立即从测试上下文擦除)", outcome->tokenLen);
            guard->probeResultLabel_->setText(
                QStringLiteral("%1 · %2").arg(outcome->summary, QString::fromUtf8(msg)));
        } else {
            guard->probeResultLabel_->setText(
                quesail::trText(QStringLiteral("验证未通过: %1")).arg(outcome->error));
        }
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void CloudSecretDialog::runSecretProbe() {
    if (probing_)
        return;
    const SecretReference ref = secretReference();
    if (probeCancel_)
        probeCancel_->store(true);
    probeCancel_ = cancellation();
    const Cancellation cancel = probeCancel_;

    probing_ = true;
    updateFieldStates();
    probeResultLabel_->setText(QStringLiteral("正在后台验证外部密钥引用"));

    struct SecretOutcome {
        bool ok = false;
        int valueLen = 0;
        QString username;
        qint64 leaseDurationSec = 0;
        bool renewable = false;
        bool isDynamic = false;
        QString source;
        QString error;
    };
    auto outcome = std::make_shared<SecretOutcome>();
    QPointer<CloudSecretDialog> guard(this);

    QThread *worker = quesail::ui::createGuardedThread(
        "cloud-secret-probe",
        [ref, cancel, outcome] {
            SecretResolutionResult res =
                (ref.kind == SecretManagerKind::HashiCorpVault && ref.vaultTransport == VaultTransportMode::HttpApi)
                    ? resolveVaultSecretHttp(ref, cancel, 10000, false)
                    : resolveExternalSecret(ref, cancel, 10000);
            outcome->ok = res.ok;
            outcome->valueLen = res.value.size();
            outcome->username = res.username;
            outcome->leaseDurationSec = res.leaseDurationSec;
            outcome->renewable = res.renewable;
            outcome->isDynamic = res.isDynamicCredential;
            outcome->source = res.sourceLabel;
            outcome->error = res.error;
            res.scrub();
        },
        [outcome](const QString &err) {
            outcome->ok = false;
            outcome->error = err;
        });

    connect(worker, &QThread::finished, this, [guard, outcome] {
        if (!guard)
            return;
        guard->probing_ = false;
        guard->updateFieldStates();
        if (outcome->ok) {
            QString summary = quesail::trText(QStringLiteral("密钥解析成功: 长度 %1 字符 (已立即从测试上下文擦除)"))
                                  .arg(outcome->valueLen);
            if (!outcome->username.isEmpty()) {
                summary += QStringLiteral(" · ") +
                           quesail::trText(QStringLiteral("用户名 %1")).arg(outcome->username);
            }
            if (outcome->isDynamic && outcome->leaseDurationSec > 0) {
                summary += QStringLiteral(" · ") +
                           quesail::trText(QStringLiteral("租约 %1 秒")).arg(outcome->leaseDurationSec);
                if (outcome->renewable)
                    summary += QStringLiteral(" · ") + quesail::trText(QStringLiteral("可续租"));
            }
            guard->probeResultLabel_->setText(
                QStringLiteral("%1 · %2").arg(outcome->source, summary));
        } else {
            guard->probeResultLabel_->setText(
                quesail::trText(QStringLiteral("密钥解析失败: %1")).arg(outcome->error));
        }
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}
