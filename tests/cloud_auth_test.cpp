#include "quesail/cloud_auth.hpp"

#include <QByteArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtTest>

class CloudAuthTest : public QObject {
    Q_OBJECT

private slots:
    void enumKeysAndLabelsRoundTrip() {
        for (const quesail::CloudAuthProvider provider : {quesail::CloudAuthProvider::None,
                                                          quesail::CloudAuthProvider::AwsIamRds,
                                                          quesail::CloudAuthProvider::AwsSso,
                                                          quesail::CloudAuthProvider::AzureEntraId,
                                                          quesail::CloudAuthProvider::GcpAdcOAuth2,
                                                          quesail::CloudAuthProvider::KerberosGssapi}) {
            const QString key = quesail::cloudAuthProviderKey(provider);
            QVERIFY(!key.isEmpty());
            QCOMPARE(quesail::cloudAuthProviderFromKey(key), provider);
            QVERIFY(!quesail::cloudAuthProviderLabel(provider).isEmpty());
        }

        for (const quesail::SecretManagerKind kind : {quesail::SecretManagerKind::None,
                                                      quesail::SecretManagerKind::HashiCorpVault,
                                                      quesail::SecretManagerKind::OnePasswordCli,
                                                      quesail::SecretManagerKind::BitwardenCli}) {
            const QString key = quesail::secretManagerKindKey(kind);
            QVERIFY(!key.isEmpty());
            QCOMPARE(quesail::secretManagerKindFromKey(key), kind);
            QVERIFY(!quesail::secretManagerKindLabel(kind).isEmpty());
        }
    }

    void parseSecretReferenceUris() {
        {
            const quesail::SecretReference op = quesail::parseSecretReferenceUri(
                QStringLiteral("  op://Production/rds-primary/password  "));
            QCOMPARE(op.kind, quesail::SecretManagerKind::OnePasswordCli);
            QCOMPARE(op.referenceUri, QStringLiteral("op://Production/rds-primary/password"));
            QCOMPARE(op.fieldName, QStringLiteral("password"));
        }
        {
            const quesail::SecretReference opSection = quesail::parseSecretReferenceUri(
                QStringLiteral("OP://Finance/Warehouse/Credentials/api_token"));
            QCOMPARE(opSection.kind, quesail::SecretManagerKind::OnePasswordCli);
            QCOMPARE(opSection.fieldName, QStringLiteral("api_token"));
        }
        {
            const quesail::SecretReference vault = quesail::parseSecretReferenceUri(
                QStringLiteral("vault://kv/data/prod/postgres#password"));
            QCOMPARE(vault.kind, quesail::SecretManagerKind::HashiCorpVault);
            QCOMPARE(vault.referenceUri, QStringLiteral("vault://kv/data/prod/postgres#password"));
            QCOMPARE(vault.fieldName, QStringLiteral("password"));
        }
        {
            const quesail::SecretReference bw = quesail::parseSecretReferenceUri(
                QStringLiteral("bw://8c1d4b9a-1234-5678-abcd#db_password"));
            QCOMPARE(bw.kind, quesail::SecretManagerKind::BitwardenCli);
            QCOMPARE(bw.referenceUri, QStringLiteral("bw://8c1d4b9a-1234-5678-abcd#db_password"));
            QCOMPARE(bw.fieldName, QStringLiteral("db_password"));
        }
        {
            const quesail::SecretReference invalid = quesail::parseSecretReferenceUri(
                QStringLiteral("https://vault.example.com/secret"));
            QCOMPARE(invalid.kind, quesail::SecretManagerKind::None);
        }
        {
            const quesail::SecretReference empty = quesail::parseSecretReferenceUri(QString());
            QCOMPARE(empty.kind, quesail::SecretManagerKind::None);
            QVERIFY(empty.referenceUri.isEmpty());
        }
    }

    void cliArgumentBuildersAndNoShellInjection() {
        // AWS IAM RDS
        quesail::CloudAuthSpec awsSpec;
        awsSpec.provider = quesail::CloudAuthProvider::AwsIamRds;
        awsSpec.endpointHost = QStringLiteral("mydb.123456789012.us-east-1.rds.amazonaws.com");
        awsSpec.endpointPort = 5432;
        awsSpec.region = QStringLiteral("us-east-1");
        awsSpec.dbUser = QStringLiteral("iam_reader");
        awsSpec.profileName = QStringLiteral("prod-ro");

        const QStringList awsArgs = quesail::buildAwsRdsTokenArgs(awsSpec);
        QCOMPARE(awsArgs, QStringList({
                              QStringLiteral("rds"),
                              QStringLiteral("generate-db-auth-token"),
                              QStringLiteral("--hostname"),
                              QStringLiteral("mydb.123456789012.us-east-1.rds.amazonaws.com"),
                              QStringLiteral("--port"),
                              QStringLiteral("5432"),
                              QStringLiteral("--region"),
                              QStringLiteral("us-east-1"),
                              QStringLiteral("--username"),
                              QStringLiteral("iam_reader"),
                              QStringLiteral("--profile"),
                              QStringLiteral("prod-ro"),
                          }));

        // Azure Entra ID
        quesail::CloudAuthSpec azureSpec;
        azureSpec.provider = quesail::CloudAuthProvider::AzureEntraId;
        azureSpec.resourceScope = QStringLiteral("https://ossrdbms-aad.database.windows.net");
        azureSpec.tenantId = QStringLiteral("72f988bf-86f1-41af-91ab-2d7cd011db47");

        const QStringList azureArgs = quesail::buildAzureTokenArgs(azureSpec);
        QCOMPARE(azureArgs, QStringList({
                                QStringLiteral("account"),
                                QStringLiteral("get-access-token"),
                                QStringLiteral("--output"),
                                QStringLiteral("json"),
                                QStringLiteral("--resource"),
                                QStringLiteral("https://ossrdbms-aad.database.windows.net"),
                                QStringLiteral("--tenant"),
                                QStringLiteral("72f988bf-86f1-41af-91ab-2d7cd011db47"),
                            }));

        // GCP ADC
        quesail::CloudAuthSpec gcpSpec;
        gcpSpec.provider = quesail::CloudAuthProvider::GcpAdcOAuth2;
        gcpSpec.resourceScope = QStringLiteral("https://www.googleapis.com/auth/sqlservice.admin");
        gcpSpec.profileName = QStringLiteral("db-reader@proj.iam.gserviceaccount.com");

        const QStringList gcpArgs = quesail::buildGcpAdcTokenArgs(gcpSpec);
        QCOMPARE(gcpArgs, QStringList({
                              QStringLiteral("auth"),
                              QStringLiteral("application-default"),
                              QStringLiteral("print-access-token"),
                              QStringLiteral("--scopes"),
                              QStringLiteral("https://www.googleapis.com/auth/sqlservice.admin"),
                              QStringLiteral("--impersonate-service-account"),
                              QStringLiteral("db-reader@proj.iam.gserviceaccount.com"),
                          }));

        // 1Password
        quesail::SecretReference opRef = quesail::parseSecretReferenceUri(
            QStringLiteral("op://Prod Vault/Postgres DB/password"));
        opRef.vaultAddress = QStringLiteral("corp.1password.com");
        QCOMPARE(quesail::buildOnePasswordArgs(opRef), QStringList({
                                                           QStringLiteral("read"),
                                                           QStringLiteral("--no-newline"),
                                                           QStringLiteral("--account"),
                                                           QStringLiteral("corp.1password.com"),
                                                           QStringLiteral("op://Prod Vault/Postgres DB/password"),
                                                       }));

        // Bitwarden
        const quesail::SecretReference bwPassRef = quesail::parseSecretReferenceUri(
            QStringLiteral("bw://item-uuid-001#password"));
        QCOMPARE(quesail::buildBitwardenArgs(bwPassRef), QStringList({
                                                             QStringLiteral("get"),
                                                             QStringLiteral("password"),
                                                             QStringLiteral("item-uuid-001"),
                                                         }));
        const quesail::SecretReference bwCustomRef = quesail::parseSecretReferenceUri(
            QStringLiteral("bw://item-uuid-001#connection_token"));
        QCOMPARE(quesail::buildBitwardenArgs(bwCustomRef), QStringList({
                                                               QStringLiteral("get"),
                                                               QStringLiteral("item"),
                                                               QStringLiteral("item-uuid-001"),
                                                           }));

        // Shell injection resistance: metacharacters must stay isolated as a single literal arg
        // and never invoke a shell wrapper or split into extra command tokens.
        quesail::CloudAuthSpec injectedSpec = awsSpec;
        injectedSpec.region = QStringLiteral("us-east-1; rm -rf / && $(whoami) | `id`");
        const QStringList injectedAwsArgs = quesail::buildAwsRdsTokenArgs(injectedSpec);
        QVERIFY(!injectedAwsArgs.contains(QStringLiteral("sh")));
        QVERIFY(!injectedAwsArgs.contains(QStringLiteral("bash")));
        QVERIFY(!injectedAwsArgs.contains(QStringLiteral("-c")));
        QVERIFY(!injectedAwsArgs.contains(QStringLiteral("rm")));
        QVERIFY(!injectedAwsArgs.contains(QStringLiteral("-rf")));
        QVERIFY(injectedAwsArgs.contains(injectedSpec.region));

        // Control characters (\n, \r, \0) must be rejected cleanly
        quesail::CloudAuthSpec newlineSpec = awsSpec;
        newlineSpec.endpointHost = QStringLiteral("db.example.com\n--malicious-flag");
        QVERIFY(quesail::buildAwsRdsTokenArgs(newlineSpec).isEmpty());

        quesail::SecretReference newlineRef = opRef;
        newlineRef.referenceUri = QStringLiteral("op://vault/item/pass\r\n--evil");
        QVERIFY(quesail::buildOnePasswordArgs(newlineRef).isEmpty());

        // Leading-dash option injection in Bitwarden item ID must be rejected
        const quesail::SecretReference dashBw = quesail::parseSecretReferenceUri(
            QStringLiteral("bw://--raw-eval#password"));
        QVERIFY(quesail::buildBitwardenArgs(dashBw).isEmpty());
    }

    void jsonSerializationContainsZeroSecretTokens() {
        quesail::CloudAuthSpec spec;
        spec.provider = quesail::CloudAuthProvider::AzureEntraId;
        spec.profileName = QStringLiteral("azure-prod");
        spec.region = QStringLiteral("eastus");
        spec.endpointHost = QStringLiteral("pg-prod.postgres.database.azure.com");
        spec.endpointPort = 5432;
        spec.dbUser = QStringLiteral("aad_admin");
        spec.tenantId = QStringLiteral("tenant-123");
        spec.resourceScope = QStringLiteral("https://ossrdbms-aad.database.windows.net");

        const QJsonObject specJson = quesail::cloudAuthSpecToJson(spec);
        QCOMPARE(quesail::cloudAuthSpecFromJson(specJson), spec);

        const QByteArray specBytes = QJsonDocument(specJson).toJson(QJsonDocument::Compact);
        QVERIFY(!specJson.contains(QStringLiteral("password")));
        QVERIFY(!specJson.contains(QStringLiteral("secretToken")));
        QVERIFY(!specJson.contains(QStringLiteral("token")));
        QVERIFY(!specJson.contains(QStringLiteral("secret")));
        QVERIFY(!specBytes.contains("secretToken"));

        quesail::SecretReference ref;
        ref.kind = quesail::SecretManagerKind::HashiCorpVault;
        ref.referenceUri = QStringLiteral("vault://kv/data/db/prod#password");
        ref.vaultAddress = QStringLiteral("https://vault.corp.internal:8200");
        ref.fieldName = QStringLiteral("password");

        const QJsonObject refJson = quesail::secretReferenceToJson(ref);
        QCOMPARE(quesail::secretReferenceFromJson(refJson), ref);
        QVERIFY(!refJson.contains(QStringLiteral("value")));
        QVERIFY(!refJson.contains(QStringLiteral("secretValue")));
        QVERIFY(!refJson.contains(QStringLiteral("secretToken")));

        // Verify ephemeral in-memory token scrubbing
        quesail::CloudAuthToken token;
        token.secretToken = QString::fromUtf8("ephemeral-secret-token-value");
        QVERIFY(!token.secretToken.isEmpty());
        token.scrub();
        QVERIFY(token.secretToken.isEmpty());

        quesail::SecretResolutionResult secretResult;
        secretResult.ok = true;
        secretResult.value = QString::fromUtf8("ephemeral-resolved-password");
        secretResult.scrub();
        QVERIFY(secretResult.value.isEmpty());
    }

    void validationErrorsOnMissingHostOrProfileAndCancellation() {
        // 1. None provider
        {
            quesail::CloudAuthSpec spec;
            const quesail::CloudAuthToken tok = quesail::resolveCloudAuthToken(spec);
            QVERIFY(!tok.error.isEmpty());
            QVERIFY(tok.secretToken.isEmpty());
        }

        // 2. AWS IAM RDS missing endpointHost
        {
            quesail::CloudAuthSpec spec;
            spec.provider = quesail::CloudAuthProvider::AwsIamRds;
            spec.region = QStringLiteral("us-west-2");
            spec.dbUser = QStringLiteral("iam_user");
            const quesail::CloudAuthToken tok = quesail::resolveCloudAuthToken(spec);
            QVERIFY(tok.error.contains(QStringLiteral("endpointHost")));
            QVERIFY(tok.secretToken.isEmpty());
        }

        // 3. AWS IAM RDS missing region
        {
            quesail::CloudAuthSpec spec;
            spec.provider = quesail::CloudAuthProvider::AwsIamRds;
            spec.endpointHost = QStringLiteral("rds.example.com");
            spec.dbUser = QStringLiteral("iam_user");
            const quesail::CloudAuthToken tok = quesail::resolveCloudAuthToken(spec);
            QVERIFY(tok.error.contains(QStringLiteral("region")));
            QVERIFY(tok.secretToken.isEmpty());
        }

        // 4. AWS SSO missing profileName
        {
            quesail::CloudAuthSpec spec;
            spec.provider = quesail::CloudAuthProvider::AwsSso;
            const quesail::CloudAuthToken tok = quesail::resolveCloudAuthToken(spec);
            QVERIFY(tok.error.contains(QStringLiteral("Profile")));
            QVERIFY(tok.secretToken.isEmpty());
        }

        // 5. Azure Entra ID missing resourceScope and endpointHost
        {
            quesail::CloudAuthSpec spec;
            spec.provider = quesail::CloudAuthProvider::AzureEntraId;
            const quesail::CloudAuthToken tok = quesail::resolveCloudAuthToken(spec);
            QVERIFY(!tok.error.isEmpty());
            QVERIFY(tok.secretToken.isEmpty());
        }

        // 6. Kerberos missing both profileName and endpointHost
        {
            quesail::CloudAuthSpec spec;
            spec.provider = quesail::CloudAuthProvider::KerberosGssapi;
            const quesail::CloudAuthToken tok = quesail::resolveCloudAuthToken(spec);
            QVERIFY(!tok.error.isEmpty());
            QVERIFY(tok.secretToken.isEmpty());
        }

        // 7. Pre-cancelled token
        {
            quesail::CloudAuthSpec spec;
            spec.provider = quesail::CloudAuthProvider::AwsIamRds;
            spec.endpointHost = QStringLiteral("rds.example.com");
            spec.region = QStringLiteral("us-east-1");
            spec.dbUser = QStringLiteral("iam_user");
            auto cancel = quesail::cancellation();
            cancel->store(true);
            const quesail::CloudAuthToken tok = quesail::resolveCloudAuthToken(spec, cancel);
            QVERIFY(tok.error.contains(QStringLiteral("取消")));
            QVERIFY(tok.secretToken.isEmpty());
        }

        // 8. External secret resolution with invalid/empty reference
        {
            quesail::SecretReference ref;
            const quesail::SecretResolutionResult res = quesail::resolveExternalSecret(ref);
            QVERIFY(!res.ok);
            QVERIFY(!res.error.isEmpty());
            QVERIFY(res.value.isEmpty());
        }

        // 9. External secret resolution with pre-cancelled cancellation
        {
            const quesail::SecretReference ref = quesail::parseSecretReferenceUri(
                QStringLiteral("op://Prod/DB/password"));
            auto cancel = quesail::cancellation();
            cancel->store(true);
            const quesail::SecretResolutionResult res = quesail::resolveExternalSecret(ref, cancel);
            QVERIFY(!res.ok);
            QVERIFY(res.error.contains(QStringLiteral("取消")));
            QVERIFY(res.value.isEmpty());
        }
    }
};

QTEST_GUILESS_MAIN(CloudAuthTest)
#include "cloud_auth_test.moc"
