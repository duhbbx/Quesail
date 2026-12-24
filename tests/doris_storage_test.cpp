// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_storage_page.hpp"
#include "quesail/doris_storage_ops.hpp"

#include <QClipboard>
#include <QGuiApplication>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QVariant>
#include <QtTest/QtTest>

#include <functional>
#include <stdexcept>

using namespace quesail;
using namespace quesail::ui;

class DorisStorageTest final : public QObject {
    Q_OBJECT

private:
    static bool throwsRuntimeError(const std::function<void()> &fn) {
        try {
            fn();
        } catch (const std::runtime_error &) {
            return true;
        }
        return false;
    }

private slots:
    void s3ResourceSqlAndSecretRedaction() {
        QCOMPARE(buildDorisShowResourcesSql(), QStringLiteral("SHOW RESOURCES;"));
        QCOMPARE(buildDorisDropResourceSql(QStringLiteral("remote_s3")),
                 QStringLiteral("DROP RESOURCE \"remote_s3\";"));

        DorisS3ResourceSpec spec;
        spec.name = QStringLiteral("remote_s3");
        spec.endpoint = QStringLiteral("https://s3.us-east-1.amazonaws.com");
        spec.region = QStringLiteral("us-east-1");
        spec.bucket = QStringLiteral("doris-cold");
        spec.rootPath = QStringLiteral("/archive");
        spec.accessKey = QStringLiteral("AKIA_SAMPLE");
        spec.secretKey = QStringLiteral("TOP_SECRET_S3_KEY_987654");
        spec.usePathStyle = true;
        spec.maxConnections = 99999; // clamped to 10000
        spec.requestTimeoutMs = 5;   // clamped to 100

        const QString redacted = buildDorisCreateS3ResourceSql(spec, true);
        QVERIFY(redacted.contains(QStringLiteral("CREATE EXTERNAL RESOURCE \"remote_s3\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"type\" = \"s3\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"s3.endpoint\" = \"https://s3.us-east-1.amazonaws.com\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"s3.region\" = \"us-east-1\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"s3.bucket\" = \"doris-cold\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"s3.root.path\" = \"/archive\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"s3.access_key\" = \"AKIA_SAMPLE\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"s3.secret_key\" = \"***\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"use_path_style\" = \"true\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"s3.connection.maximum\" = \"10000\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"s3.connection.request.timeout\" = \"100\"")));
        QVERIFY(!redacted.contains(spec.secretKey));

        const QString raw = buildDorisCreateS3ResourceSql(spec, false);
        QVERIFY(raw.contains(QStringLiteral("\"s3.secret_key\" = \"TOP_SECRET_S3_KEY_987654\"")));
    }

    void storagePolicyAndVaultSqlAndRedaction() {
        QCOMPARE(buildDorisShowStoragePoliciesSql(), QStringLiteral("SHOW STORAGE POLICY;"));

        DorisStoragePolicySpec pSpec;
        pSpec.name = QStringLiteral("cold_policy");
        pSpec.storageResource = QStringLiteral("remote_s3");
        pSpec.cooldownTtlSec = 86400;
        pSpec.cooldownDatetime = QStringLiteral("2026-12-31 23:59:59");
        const QString createPolicy = buildDorisCreateStoragePolicySql(pSpec);
        QVERIFY(createPolicy.contains(QStringLiteral("CREATE STORAGE POLICY `cold_policy`")));
        QVERIFY(createPolicy.contains(QStringLiteral("\"storage_resource\" = \"remote_s3\"")));
        QVERIFY(createPolicy.contains(QStringLiteral("\"cooldown_ttl\" = \"86400\"")));
        QVERIFY(createPolicy.contains(QStringLiteral("\"cooldown_datetime\" = \"2026-12-31 23:59:59\"")));

        QCOMPARE(buildDorisAlterTableStoragePolicySql(
                     QStringLiteral("ods"), QStringLiteral("events"), QStringLiteral("cold_policy")),
                 QStringLiteral("ALTER TABLE `ods`.`events` SET (\"storage_policy\" = \"cold_policy\");"));
        QCOMPARE(buildDorisDropStoragePolicySql(QStringLiteral("cold_policy")),
                 QStringLiteral("DROP STORAGE POLICY `cold_policy`;"));

        QCOMPARE(buildDorisShowStorageVaultsSql(), QStringLiteral("SHOW STORAGE VAULTS;"));
        QCOMPARE(buildDorisSetDefaultStorageVaultSql(QStringLiteral("s3_vault")),
                 QStringLiteral("SET `s3_vault` AS DEFAULT STORAGE VAULT;"));
        QCOMPARE(buildDorisShowComputeGroupsSql(), QStringLiteral("SHOW COMPUTE GROUPS;"));

        DorisStorageVaultSpec s3Vault;
        s3Vault.name = QStringLiteral("s3_vault");
        s3Vault.type = QStringLiteral("s3");
        s3Vault.endpoint = QStringLiteral("https://s3.ap-southeast-1.amazonaws.com");
        s3Vault.region = QStringLiteral("ap-southeast-1");
        s3Vault.bucket = QStringLiteral("vault-bucket");
        s3Vault.prefix = QStringLiteral("doris_cloud");
        s3Vault.accessKey = QStringLiteral("AKIA_VAULT");
        s3Vault.secretKey = QStringLiteral("VAULT_SECRET_SHOULD_NOT_LEAK");
        s3Vault.usePathStyle = true;

        const QString vaultRedacted = buildDorisCreateStorageVaultSql(s3Vault, true);
        QVERIFY(vaultRedacted.contains(QStringLiteral("CREATE STORAGE VAULT IF NOT EXISTS `s3_vault`")));
        QVERIFY(vaultRedacted.contains(QStringLiteral("\"type\" = \"S3\"")));
        QVERIFY(vaultRedacted.contains(QStringLiteral("\"s3.secret_key\" = \"***\"")));
        QVERIFY(vaultRedacted.contains(QStringLiteral("\"use_path_style\" = \"true\"")));
        QVERIFY(!vaultRedacted.contains(s3Vault.secretKey));

        const QString vaultRaw = buildDorisCreateStorageVaultSql(s3Vault, false);
        QVERIFY(vaultRaw.contains(s3Vault.secretKey));

        DorisStorageVaultSpec hdfsVault;
        hdfsVault.name = QStringLiteral("hdfs_vault");
        hdfsVault.type = QStringLiteral("HDFS");
        hdfsVault.fsName = QStringLiteral("hdfs://nn1:8020");
        hdfsVault.prefix = QStringLiteral("/doris/vault");
        hdfsVault.hadoopUser = QStringLiteral("doris");
        const QString hdfsSql = buildDorisCreateStorageVaultSql(hdfsVault, true);
        QVERIFY(hdfsSql.contains(QStringLiteral("\"type\" = \"HDFS\"")));
        QVERIFY(hdfsSql.contains(QStringLiteral("\"fs.defaultFS\" = \"hdfs://nn1:8020\"")));
        QVERIFY(hdfsSql.contains(QStringLiteral("\"path_prefix\" = \"/doris/vault\"")));
        QVERIFY(hdfsSql.contains(QStringLiteral("\"hadoop.username\" = \"doris\"")));
    }

    void validationRejectsInvalidInputs() {
        DorisS3ResourceSpec badS3;
        QVERIFY(throwsRuntimeError([&] { (void)buildDorisCreateS3ResourceSql(badS3); }));
        badS3.name = QStringLiteral("r1");
        QVERIFY(throwsRuntimeError([&] { (void)buildDorisCreateS3ResourceSql(badS3); }));
        badS3.endpoint = QStringLiteral("https://s3.example.com");
        QVERIFY(throwsRuntimeError([&] { (void)buildDorisCreateS3ResourceSql(badS3); }));
        badS3.region = QStringLiteral("us-east-1");
        QVERIFY(throwsRuntimeError([&] { (void)buildDorisCreateS3ResourceSql(badS3); }));
        badS3.bucket = QStringLiteral("bad\nbucket");
        QVERIFY(throwsRuntimeError([&] { (void)buildDorisCreateS3ResourceSql(badS3); }));

        QVERIFY(throwsRuntimeError([] { (void)buildDorisDropResourceSql(QStringLiteral("   ")); }));
        QVERIFY(throwsRuntimeError([] { (void)buildDorisDropStoragePolicySql(QString{}); }));
        QVERIFY(throwsRuntimeError([] { (void)buildDorisSetDefaultStorageVaultSql(QString{}); }));

        DorisStoragePolicySpec badPolicy;
        badPolicy.name = QStringLiteral("p1");
        badPolicy.storageResource = QStringLiteral("r1");
        QVERIFY(throwsRuntimeError([&] { (void)buildDorisCreateStoragePolicySql(badPolicy); }));
        badPolicy.cooldownTtlSec = -1;
        QVERIFY(throwsRuntimeError([&] { (void)buildDorisCreateStoragePolicySql(badPolicy); }));

        DorisStorageVaultSpec badVault;
        badVault.name = QStringLiteral("v1");
        badVault.type = QStringLiteral("GCS");
        QVERIFY(throwsRuntimeError([&] { (void)buildDorisCreateStorageVaultSql(badVault); }));

        badVault.type = QStringLiteral("HDFS");
        QVERIFY(throwsRuntimeError([&] { (void)buildDorisCreateStorageVaultSql(badVault); }));
    }

    void parsersHandleExpectedAndAliasColumns() {
        QueryResult resResult;
        resResult.columns = QStringList{
            QStringLiteral("Name"),
            QStringLiteral("ResourceType"),
            QStringLiteral("Item"),
            QStringLiteral("Value"),
        };
        resResult.rows.append(QVector<QVariant>{
            QStringLiteral("remote_s3"),
            QStringLiteral("s3"),
            QStringLiteral("s3.bucket"),
            QStringLiteral("doris-cold"),
        });
        const QVector<DorisResourceInfo> resources = parseDorisResources(resResult);
        QCOMPARE(int(resources.size()), 1);
        QCOMPARE(resources.at(0).name, QStringLiteral("remote_s3"));
        QCOMPARE(resources.at(0).type, QStringLiteral("s3"));
        QCOMPARE(resources.at(0).item, QStringLiteral("s3.bucket"));
        QCOMPARE(resources.at(0).value, QStringLiteral("doris-cold"));

        QueryResult polResult;
        polResult.columns = QStringList{
            QStringLiteral("PolicyName"),
            QStringLiteral("Id"),
            QStringLiteral("Version"),
            QStringLiteral("Type"),
            QStringLiteral("StorageResource"),
            QStringLiteral("CooldownDatetime"),
            QStringLiteral("CooldownTtl"),
            QStringLiteral("Properties"),
        };
        polResult.rows.append(QVector<QVariant>{
            QStringLiteral("cold_policy"),
            QStringLiteral("1001"),
            QStringLiteral("2"),
            QStringLiteral("STORAGE"),
            QStringLiteral("remote_s3"),
            QStringLiteral("2026-12-31 00:00:00"),
            QStringLiteral("86400"),
            QStringLiteral("{}"),
        });
        const QVector<DorisStoragePolicyInfo> policies = parseDorisStoragePolicies(polResult);
        QCOMPARE(int(policies.size()), 1);
        QCOMPARE(policies.at(0).policyName, QStringLiteral("cold_policy"));
        QCOMPARE(policies.at(0).storageResource, QStringLiteral("remote_s3"));
        QCOMPARE(policies.at(0).cooldownTtl, QStringLiteral("86400"));

        QueryResult vaultResult;
        vaultResult.columns = QStringList{
            QStringLiteral("VaultName"),
            QStringLiteral("VaultId"),
            QStringLiteral("Properties"),
            QStringLiteral("IsDefault"),
        };
        vaultResult.rows.append(QVector<QVariant>{
            QStringLiteral("s3_vault"),
            QStringLiteral("1"),
            QStringLiteral("type: S3"),
            QStringLiteral("true"),
        });
        const QVector<DorisStorageVaultInfo> vaults = parseDorisStorageVaults(vaultResult);
        QCOMPARE(int(vaults.size()), 1);
        QCOMPARE(vaults.at(0).name, QStringLiteral("s3_vault"));
        QVERIFY(vaults.at(0).isDefault);

        QueryResult cgResult;
        cgResult.columns = QStringList{
            QStringLiteral("ComputeGroupName"),
            QStringLiteral("Type"),
            QStringLiteral("Nodes"),
            QStringLiteral("Status"),
            QStringLiteral("Properties"),
        };
        cgResult.rows.append(QVector<QVariant>{
            QStringLiteral("default_cg"),
            QStringLiteral("SHARED"),
            QStringLiteral("be-1,be-2"),
            QStringLiteral("ONLINE"),
            QStringLiteral("tag=default"),
        });
        const QVector<DorisComputeGroupInfo> cgs = parseDorisComputeGroups(cgResult);
        QCOMPARE(int(cgs.size()), 1);
        QCOMPARE(cgs.at(0).name, QStringLiteral("default_cg"));
        QCOMPARE(cgs.at(0).backends, QStringLiteral("be-1,be-2"));
        QCOMPARE(cgs.at(0).state, QStringLiteral("ONLINE"));
    }

    void pageMasksSecretsAndInvokesCallbacks() {
        QString lastPreviewSql;
        QString lastActionSql;
        QString lastConsole;
        QString lastStatus;
        QString lastStatusTone;

        DorisPageHost host;
        host.profile.database = QStringLiteral("ods");
        host.previewSql = [&](const QString &, const QString &sql, const QString &status) {
            lastPreviewSql = sql;
            lastStatus = status;
            lastStatusTone = QStringLiteral("ok");
        };
        host.runSqlAction = [&](const QString &, const QString &sql, const QString &badge) {
            lastActionSql = sql;
            lastStatus = badge;
            lastStatusTone = QStringLiteral("ok");
        };
        host.appendConsole = [&](const QString &text) { lastConsole += text; };
        host.setStatus = [&](const QString &text, const QString &tone) {
            lastStatus = text;
            lastStatusTone = tone;
        };
        host.runFetchSql = [](const QString &,
                              const QString &,
                              const QString &sql,
                              int,
                              std::function<void(const QueryResult &)> done) {
            QueryResult r;
            if (sql.contains(QStringLiteral("RESOURCES"))) {
                r.columns = QStringList{QStringLiteral("Name"), QStringLiteral("ResourceType"),
                                        QStringLiteral("Item"), QStringLiteral("Value")};
                r.rows.append(QVector<QVariant>{QStringLiteral("s3_res"), QStringLiteral("s3"),
                                                QStringLiteral("s3.bucket"), QStringLiteral("b1")});
            } else if (sql.contains(QStringLiteral("STORAGE POLICY"))) {
                r.columns = QStringList{QStringLiteral("PolicyName"), QStringLiteral("StorageResource")};
                r.rows.append(QVector<QVariant>{QStringLiteral("pol_1"), QStringLiteral("s3_res")});
            } else if (sql.contains(QStringLiteral("STORAGE VAULTS"))) {
                r.columns = QStringList{QStringLiteral("VaultName"), QStringLiteral("VaultId"),
                                        QStringLiteral("IsDefault"), QStringLiteral("Properties")};
                r.rows.append(QVector<QVariant>{QStringLiteral("v_1"), QStringLiteral("2"),
                                                QStringLiteral("1"), QStringLiteral("type: S3")});
            } else if (sql.contains(QStringLiteral("COMPUTE GROUPS"))) {
                r.columns = QStringList{QStringLiteral("Name"), QStringLiteral("Type"),
                                        QStringLiteral("Backends"), QStringLiteral("State")};
                r.rows.append(QVector<QVariant>{QStringLiteral("cg_1"), QStringLiteral("DEFAULT"),
                                                QStringLiteral("be-01"), QStringLiteral("OK")});
            }
            done(r);
        };

        DorisStoragePage page(host);

        auto *s3Secret = page.findChild<QLineEdit *>(QStringLiteral("dorisS3SecretKey"));
        auto *vaultSecret = page.findChild<QLineEdit *>(QStringLiteral("dorisVaultSecretKey"));
        QVERIFY(s3Secret != nullptr);
        QVERIFY(vaultSecret != nullptr);
        QCOMPARE(s3Secret->echoMode(), QLineEdit::Password);
        QCOMPARE(vaultSecret->echoMode(), QLineEdit::Password);

        DorisS3ResourceSpec s3Spec;
        s3Spec.name = QStringLiteral("res_secret");
        s3Spec.endpoint = QStringLiteral("https://s3.example.com");
        s3Spec.region = QStringLiteral("us-west-2");
        s3Spec.bucket = QStringLiteral("cold-bkt");
        s3Spec.accessKey = QStringLiteral("AK_TEST");
        s3Spec.secretKey = QStringLiteral("PLAIN_S3_SECRET_ABC");
        page.setS3ResourceValues(s3Spec);
        page.previewCreateS3ResourceSql();
        QVERIFY(lastPreviewSql.contains(QStringLiteral("\"s3.secret_key\" = \"***\"")));
        QVERIFY(!lastPreviewSql.contains(s3Spec.secretKey));
        QVERIFY(!lastConsole.contains(s3Spec.secretKey));

        if (auto *copyBtn = page.findChild<QPushButton *>(QStringLiteral("dorisS3CopyRedactedBtn"))) {
            copyBtn->click();
            if (QClipboard *cb = QGuiApplication::clipboard()) {
                QVERIFY(cb->text().contains(QStringLiteral("\"s3.secret_key\" = \"***\"")));
                QVERIFY(!cb->text().contains(s3Spec.secretKey));
            }
        }

        DorisStorageVaultSpec vSpec;
        vSpec.name = QStringLiteral("vault_secret");
        vSpec.type = QStringLiteral("S3");
        vSpec.endpoint = QStringLiteral("https://s3.example.com");
        vSpec.region = QStringLiteral("us-west-2");
        vSpec.bucket = QStringLiteral("vault-bkt");
        vSpec.secretKey = QStringLiteral("PLAIN_VAULT_SECRET_XYZ");
        page.setVaultValues(vSpec);
        page.previewCreateVaultSql();
        QVERIFY(lastPreviewSql.contains(QStringLiteral("\"s3.secret_key\" = \"***\"")));
        QVERIFY(!lastPreviewSql.contains(vSpec.secretKey));
        QVERIFY(!lastConsole.contains(vSpec.secretKey));

        page.findChild<QPushButton *>(QStringLiteral("dorisResourceRefreshBtn"))->click();
        QCOMPARE(page.findChild<QTableWidget *>(QStringLiteral("dorisResourcesTable"))->rowCount(), 1);
        page.findChild<QPushButton *>(QStringLiteral("dorisPolicyRefreshBtn"))->click();
        QCOMPARE(page.findChild<QTableWidget *>(QStringLiteral("dorisStoragePoliciesTable"))->rowCount(), 1);
        page.findChild<QPushButton *>(QStringLiteral("dorisVaultRefreshBtn"))->click();
        QCOMPARE(page.findChild<QTableWidget *>(QStringLiteral("dorisVaultsTable"))->rowCount(), 1);
        page.findChild<QPushButton *>(QStringLiteral("dorisComputeGroupsRefreshBtn"))->click();
        QCOMPARE(page.findChild<QTableWidget *>(QStringLiteral("dorisComputeGroupsTable"))->rowCount(), 1);

        page.findChild<QLineEdit *>(QStringLiteral("dorisResourceDropName"))->setText(QStringLiteral("res_old"));
        page.findChild<QPushButton *>(QStringLiteral("dorisResourceDropExecBtn"))->click();
        QCOMPARE(lastActionSql, QStringLiteral("DROP RESOURCE \"res_old\";"));

        page.findChild<QLineEdit *>(QStringLiteral("dorisVaultDefaultName"))->setText(QStringLiteral("vault_secret"));
        page.findChild<QPushButton *>(QStringLiteral("dorisVaultDefaultExecBtn"))->click();
        QCOMPARE(lastActionSql, QStringLiteral("SET `vault_secret` AS DEFAULT STORAGE VAULT;"));

        page.setBusy(true);
        QVERIFY(!page.findChild<QPushButton *>(QStringLiteral("dorisResourceRefreshBtn"))->isEnabled());
        page.setBusy(false);
        QVERIFY(page.findChild<QPushButton *>(QStringLiteral("dorisResourceRefreshBtn"))->isEnabled());
        page.refreshThemeStyles();
    }
};

QTEST_MAIN(DorisStorageTest)
#include "doris_storage_test.moc"
