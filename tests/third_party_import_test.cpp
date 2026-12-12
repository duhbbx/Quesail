#include "quesail/third_party_import.hpp"

#include <QtTest>

using namespace quesail;

class ThirdPartyImportTest : public QObject {
    Q_OBJECT

private slots:
    void parsesNavicatNcxAndStripsSecrets() {
        const QByteArray ncx = R"xml(<?xml version="1.0" encoding="UTF-8"?>
<Connections Ver="1.2">
  <Group Name="Production">
    <Connection ConnType="MYSQL" ConnectionName="Orders MySQL" Host="10.0.1.10" Port="3307"
                Database="orders" UserName="app_ro" Password="secret-password" SavePassword="true"
                SSL="false" SSH="true" SSH_Host="bastion.corp" SSH_Port="2222"
                SSH_UserName="ops" SSH_Password="ssh-secret" SSH_PrivateKey="/keys/id_ed25519" />
    <Connection ConnType="SQLITE" Name="Local Cache" DatabaseFileName="/tmp/cache.sqlite3" />
    <Connection ConnType="ORACLE" ConnectionName="Billing Ora" Host="ora.corp" Port="1521"
                SID="BILLDB" OraConnType="SID" UserName="fin" />
    <Connection ConnType="DAMENG" ConnectionName="Core DM8" Host="dm.corp" Port="5236"
                Database="SYSDBA" UserName="SYSDBA" />
  </Group>
</Connections>
)xml";

        const auto plan = parseThirdPartyConnections(ncx, QStringLiteral("connections.ncx"), {});
        QCOMPARE(plan.detectedFormat, ThirdPartyClientKind::Navicat);
        QCOMPARE(plan.items.size(), 4);

        const auto &mysql = plan.items.at(0);
        QCOMPARE(mysql.groupName, QStringLiteral("Production"));
        QCOMPARE(mysql.profile.driver, DatabaseKind::MySQL);
        QCOMPARE(mysql.profile.name, QStringLiteral("Orders MySQL"));
        QCOMPARE(mysql.profile.host, QStringLiteral("10.0.1.10"));
        QCOMPARE(mysql.profile.port, 3307);
        QCOMPARE(mysql.profile.database, QStringLiteral("orders"));
        QCOMPARE(mysql.profile.user, QStringLiteral("app_ro"));
        QVERIFY(!mysql.profile.tls);
        QVERIFY(mysql.profile.ssh.enabled);
        QCOMPARE(mysql.profile.ssh.host, QStringLiteral("bastion.corp"));
        QCOMPARE(mysql.profile.ssh.port, 2222);
        QCOMPARE(mysql.profile.ssh.user, QStringLiteral("ops"));
        QCOMPARE(mysql.profile.ssh.keyFile, QStringLiteral("/keys/id_ed25519"));
        QCOMPARE(mysql.profile.ssh.authentication, SshAuthentication::PublicKey);
        QVERIFY(mysql.profile.password.isEmpty());
        QVERIFY(!mysql.profile.savePassword);
        QVERIFY(mysql.profile.ssh.password.isEmpty());
        QVERIFY(!mysql.profile.ssh.savePassword);
        QCOMPARE(mysql.profile.credentialSource, CredentialSource::Prompt);
        QVERIFY(!mysql.profile.id.isEmpty());
        QVERIFY(!mysql.warning.isEmpty());

        const auto &sqlite = plan.items.at(1);
        QCOMPARE(sqlite.profile.driver, DatabaseKind::SQLite);
        QCOMPARE(sqlite.profile.name, QStringLiteral("Local Cache"));
        QCOMPARE(sqlite.profile.database, QStringLiteral("/tmp/cache.sqlite3"));
        QCOMPARE(sqlite.profile.port, 0);

        const auto &oracle = plan.items.at(2);
        QCOMPARE(oracle.profile.driver, DatabaseKind::Oracle);
        QCOMPARE(oracle.profile.database, QStringLiteral("BILLDB"));
        QCOMPARE(oracle.profile.oracle.addressKind, OracleAddressKind::SID);

        const auto &dm = plan.items.at(3);
        QCOMPARE(dm.profile.driver, DatabaseKind::Dameng);
        QCOMPARE(dm.profile.port, 5236);
    }

    void parsesDBeaverJson() {
        const QByteArray json = R"json({
  "folders": {
    "Analytics": {}
  },
  "connections": {
    "postgres-jdbc-1": {
      "provider": "postgresql",
      "driver": "postgres-jdbc",
      "name": "Warehouse PG",
      "folder": "Analytics",
      "save-password": true,
      "configuration": {
        "host": "pg.internal",
        "port": "5432",
        "database": "warehouse",
        "url": "jdbc:postgresql://pg.internal:5432/warehouse",
        "user": "bi_user",
        "password": "plaintext-pg-password",
        "type": "prod",
        "handlers": {
          "ssh_tunnel": {
            "enabled": true,
            "properties": {
              "host": "jump.internal",
              "port": 2202,
              "user": "tunnel",
              "authType": "PUBLIC_KEY",
              "keyPath": "/home/user/.ssh/id_rsa",
              "password": "ssh-pw"
            }
          }
        }
      }
    },
    "mssql-1": {
      "provider": "sqlserver",
      "driver": "mssql_jdbc",
      "name": "ERP MSSQL",
      "configuration": {
        "host": "sql.corp",
        "port": 1433,
        "database": "erp",
        "user": "sa",
        "type": "test"
      }
    }
  }
})json";

        const auto plan = parseThirdPartyConnections(json, QStringLiteral("data-sources.json"), {});
        QCOMPARE(plan.detectedFormat, ThirdPartyClientKind::DBeaver);
        QCOMPARE(plan.items.size(), 2);

        const auto findByName = [&](const QString &name) -> const ThirdPartyImportItem * {
            for (const auto &item : plan.items) {
                if (item.profile.name == name)
                    return &item;
            }
            return nullptr;
        };

        const auto *pg = findByName(QStringLiteral("Warehouse PG"));
        QVERIFY(pg != nullptr);
        QCOMPARE(pg->groupName, QStringLiteral("Analytics"));
        QCOMPARE(pg->profile.driver, DatabaseKind::PostgreSQL);
        QCOMPARE(pg->profile.host, QStringLiteral("pg.internal"));
        QCOMPARE(pg->profile.port, 5432);
        QCOMPARE(pg->profile.database, QStringLiteral("warehouse"));
        QCOMPARE(pg->profile.user, QStringLiteral("bi_user"));
        QCOMPARE(pg->profile.environment, ConnectionEnvironment::Production);
        QVERIFY(pg->profile.ssh.enabled);
        QCOMPARE(pg->profile.ssh.host, QStringLiteral("jump.internal"));
        QCOMPARE(pg->profile.ssh.port, 2202);
        QCOMPARE(pg->profile.ssh.authentication, SshAuthentication::PublicKey);
        QVERIFY(pg->profile.password.isEmpty());
        QVERIFY(!pg->profile.savePassword);
        QVERIFY(pg->profile.ssh.password.isEmpty());
        QVERIFY(!pg->warning.isEmpty());

        const auto *mssql = findByName(QStringLiteral("ERP MSSQL"));
        QVERIFY(mssql != nullptr);
        QCOMPARE(mssql->profile.driver, DatabaseKind::SQLServer);
        QCOMPARE(mssql->profile.port, 1433);
        QCOMPARE(mssql->profile.environment, ConnectionEnvironment::Testing);
    }

    void parsesDataGripXmlAndJdbcUrls() {
        const QByteArray xml = R"xml(<?xml version="1.0" encoding="UTF-8"?>
<project version="4">
  <component name="DataSourceManagerImpl" format="xml" multifile-model="true">
    <data-source source="LOCAL" name="PG Analytics" uuid="111">
      <driver-ref>postgresql</driver-ref>
      <jdbc-driver>org.postgresql.Driver</jdbc-driver>
      <jdbc-url>jdbc:postgresql://pg.dg:5433/metrics?sslmode=disable</jdbc-url>
      <user-name>dg_user</user-name>
      <secret-storage>master_key</secret-storage>
      <group>Data/PG</group>
      <ssh-properties enabled="true">
        <host>ssh.dg</host>
        <port>22</port>
        <user>dg_ssh</user>
        <auth-type>OPEN_SSH</auth-type>
      </ssh-properties>
    </data-source>
    <data-source source="LOCAL" name="SQLite App" uuid="222">
      <driver-ref>sqlite.xerial</driver-ref>
      <jdbc-url>jdbc:sqlite:/var/data/app.db</jdbc-url>
    </data-source>
    <data-source source="LOCAL" name="SQL Server ERP" uuid="333">
      <driver-ref>sqlserver.ms</driver-ref>
      <jdbc-url>jdbc:sqlserver://mssql.dg:1433;databaseName=Finance;encrypt=false;password=leaked</jdbc-url>
      <user-name>fin_ro</user-name>
    </data-source>
    <data-source source="LOCAL" name="Oracle Thin" uuid="444">
      <driver-ref>oracle</driver-ref>
      <jdbc-url>jdbc:oracle:thin:@//ora.dg:1521/ORCLPDB1</jdbc-url>
      <user-name>ora_user</user-name>
    </data-source>
    <data-source source="LOCAL" name="ClickHouse Logs" uuid="555">
      <driver-ref>clickhouse</driver-ref>
      <jdbc-url>jdbc:clickhouse://ch.dg:8123/logs</jdbc-url>
    </data-source>
    <data-source source="LOCAL" name="Dameng Core" uuid="666">
      <jdbc-url>jdbc:dm://dm.dg:5236/CORE_SCHEMA</jdbc-url>
      <user-name>SYSDBA</user-name>
    </data-source>
  </component>
</project>
)xml";

        const auto plan = parseThirdPartyConnections(xml, QStringLiteral("dataSources.xml"), {});
        QCOMPARE(plan.detectedFormat, ThirdPartyClientKind::DataGrip);
        QCOMPARE(plan.items.size(), 6);

        const auto &pg = plan.items.at(0);
        QCOMPARE(pg.profile.driver, DatabaseKind::PostgreSQL);
        QCOMPARE(pg.profile.host, QStringLiteral("pg.dg"));
        QCOMPARE(pg.profile.port, 5433);
        QCOMPARE(pg.profile.database, QStringLiteral("metrics"));
        QCOMPARE(pg.profile.user, QStringLiteral("dg_user"));
        QCOMPARE(pg.groupName, QStringLiteral("Data/PG"));
        QVERIFY(!pg.profile.tls);
        QVERIFY(pg.profile.ssh.enabled);
        QCOMPARE(pg.profile.ssh.authentication, SshAuthentication::Agent);
        QVERIFY(pg.profile.password.isEmpty());
        QVERIFY(!pg.profile.savePassword);
        QVERIFY(!pg.warning.isEmpty());

        const auto &sqlite = plan.items.at(1);
        QCOMPARE(sqlite.profile.driver, DatabaseKind::SQLite);
        QCOMPARE(sqlite.profile.database, QStringLiteral("/var/data/app.db"));
        QCOMPARE(sqlite.profile.port, 0);

        const auto &mssql = plan.items.at(2);
        QCOMPARE(mssql.profile.driver, DatabaseKind::SQLServer);
        QCOMPARE(mssql.profile.host, QStringLiteral("mssql.dg"));
        QCOMPARE(mssql.profile.port, 1433);
        QCOMPARE(mssql.profile.database, QStringLiteral("Finance"));
        QVERIFY(!mssql.profile.tls);
        QVERIFY(mssql.profile.password.isEmpty());
        QVERIFY(!mssql.profile.savePassword);
        QVERIFY(!mssql.warning.isEmpty());

        const auto &ora = plan.items.at(3);
        QCOMPARE(ora.profile.driver, DatabaseKind::Oracle);
        QCOMPARE(ora.profile.host, QStringLiteral("ora.dg"));
        QCOMPARE(ora.profile.port, 1521);
        QCOMPARE(ora.profile.database, QStringLiteral("ORCLPDB1"));

        const auto &ch = plan.items.at(4);
        QCOMPARE(ch.profile.driver, DatabaseKind::ClickHouse);
        QCOMPARE(ch.profile.host, QStringLiteral("ch.dg"));
        QCOMPARE(ch.profile.port, 8123);
        QCOMPARE(ch.profile.database, QStringLiteral("logs"));

        const auto &dm = plan.items.at(5);
        QCOMPARE(dm.profile.driver, DatabaseKind::Dameng);
        QCOMPARE(dm.profile.host, QStringLiteral("dm.dg"));
        QCOMPARE(dm.profile.port, 5236);
        QCOMPARE(dm.profile.database, QStringLiteral("CORE_SCHEMA"));
    }

    void parsesTablePlusPlistWithEnviromentTypo() {
        const QByteArray plist = R"xml(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<array>
  <dict>
    <key>ConnectionName</key>
    <string>Prod Replica</string>
    <key>Driver</key>
    <string>PostgreSQL</string>
    <key>DatabaseHost</key>
    <string>10.20.30.40</string>
    <key>DatabasePort</key>
    <string>5432</string>
    <key>DatabaseName</key>
    <string>core_prod</string>
    <key>DatabaseUser</key>
    <string>readonly</string>
    <key>DatabasePassword</key>
    <string>tp-secret</string>
    <key>Enviroment</key>
    <string>production</string>
    <key>GroupName</key>
    <string>Core</string>
    <key>isUseSSH</key>
    <true/>
    <key>ServerAddress</key>
    <string>bastion.tp</string>
    <key>ServerPort</key>
    <integer>2200</integer>
    <key>ServerUser</key>
    <string>ec2-user</string>
  </dict>
  <dict>
    <key>ConnectionName</key>
    <string>Staging MySQL</string>
    <key>Driver</key>
    <string>MySQL</string>
    <key>DatabaseHost</key>
    <string>10.20.30.50</string>
    <key>DatabasePort</key>
    <integer>3306</integer>
    <key>DatabaseName</key>
    <string>stage_db</string>
    <key>DatabaseUser</key>
    <string>dev</string>
    <key>Environment</key>
    <string>staging</string>
  </dict>
</array>
</plist>
)xml";

        const auto plan = parseThirdPartyConnections(plist, QStringLiteral("Connections.plist"), {});
        QCOMPARE(plan.detectedFormat, ThirdPartyClientKind::TablePlus);
        QCOMPARE(plan.items.size(), 2);

        const auto &prod = plan.items.at(0);
        QCOMPARE(prod.profile.name, QStringLiteral("Prod Replica"));
        QCOMPARE(prod.profile.driver, DatabaseKind::PostgreSQL);
        QCOMPARE(prod.profile.host, QStringLiteral("10.20.30.40"));
        QCOMPARE(prod.profile.port, 5432);
        QCOMPARE(prod.profile.database, QStringLiteral("core_prod"));
        QCOMPARE(prod.profile.user, QStringLiteral("readonly"));
        QCOMPARE(prod.profile.environment, ConnectionEnvironment::Production);
        QCOMPARE(prod.groupName, QStringLiteral("Core"));
        QVERIFY(prod.profile.ssh.enabled);
        QCOMPARE(prod.profile.ssh.host, QStringLiteral("bastion.tp"));
        QCOMPARE(prod.profile.ssh.port, 2200);
        QCOMPARE(prod.profile.ssh.user, QStringLiteral("ec2-user"));
        QVERIFY(prod.profile.password.isEmpty());
        QVERIFY(!prod.profile.savePassword);
        QCOMPARE(prod.profile.credentialSource, CredentialSource::Prompt);
        QVERIFY(!prod.warning.isEmpty());

        const auto &stage = plan.items.at(1);
        QCOMPARE(stage.profile.driver, DatabaseKind::MySQL);
        QCOMPARE(stage.profile.environment, ConnectionEnvironment::Staging);
        QVERIFY(!stage.profile.ssh.enabled);
    }

    void conflictPoliciesSkipRenameAndOverwrite() {
        WorkspaceProfiles existing;
        existing.groups.push_back({QStringLiteral("g-existing"), QStringLiteral("Backend")});
        ConnectionProfile cur;
        cur.id = QStringLiteral("existing-id-1");
        cur.name = QStringLiteral("Main DB");
        cur.driver = DatabaseKind::MySQL;
        cur.host = QStringLiteral("old.host");
        cur.port = 3306;
        cur.database = QStringLiteral("old_db");
        cur.user = QStringLiteral("old_user");
        cur.groupId = QStringLiteral("g-existing");
        existing.connections.push_back(cur);

        const QByteArray ncx = R"xml(<Connections>
  <Connection ConnType="MYSQL" ConnectionName="Main DB" Host="new.host" Port="3308"
              Database="new_db" UserName="new_user" Password="pw" GroupName="Backend" />
  <Connection ConnType="PGSQL" ConnectionName="Fresh PG" Host="pg.host" Port="5432"
              Database="fresh" UserName="pg" GroupName="NewGroup" />
  <Connection ConnType="REDIS" ConnectionName="Unselected Redis" Host="redis.host" Port="6379" />
</Connections>)xml";

        auto plan = parseThirdPartyConnections(ncx, QStringLiteral("test.ncx"), existing);
        QCOMPARE(plan.items.size(), 3);
        QCOMPARE(plan.items.at(0).duplicateOfId, QStringLiteral("existing-id-1"));
        QVERIFY(plan.items.at(1).duplicateOfId.isEmpty());
        plan.items[2].selected = false;

        // 1. Skip
        {
            const auto afterSkip = applyThirdPartyImport(existing, plan, ImportConflictPolicy::Skip);
            QCOMPARE(afterSkip.connections.size(), 2);
            QCOMPARE(afterSkip.connections.at(0).host, QStringLiteral("old.host"));
            QCOMPARE(afterSkip.connections.at(1).name, QStringLiteral("Fresh PG"));
            QCOMPARE(afterSkip.groups.size(), 2);
            QVERIFY(!afterSkip.connections.at(1).groupId.isEmpty());
            QVERIFY(afterSkip.connections.at(1).groupId != QStringLiteral("g-existing"));
        }

        // 2. Rename
        {
            const auto afterRename = applyThirdPartyImport(existing, plan, ImportConflictPolicy::Rename);
            QCOMPARE(afterRename.connections.size(), 3);
            QCOMPARE(afterRename.connections.at(0).host, QStringLiteral("old.host"));
            QCOMPARE(afterRename.connections.at(1).name, QStringLiteral("Main DB (导入)"));
            QCOMPARE(afterRename.connections.at(1).host, QStringLiteral("new.host"));
            QCOMPARE(afterRename.connections.at(1).groupId, QStringLiteral("g-existing"));
            QVERIFY(afterRename.connections.at(1).id != QStringLiteral("existing-id-1"));
            QVERIFY(afterRename.connections.at(1).password.isEmpty());
            QVERIFY(!afterRename.connections.at(1).savePassword);
            QCOMPARE(afterRename.connections.at(2).name, QStringLiteral("Fresh PG"));
            QCOMPARE(afterRename.groups.size(), 2);
        }

        // 3. Overwrite
        {
            const auto afterOverwrite = applyThirdPartyImport(existing, plan, ImportConflictPolicy::Overwrite);
            QCOMPARE(afterOverwrite.connections.size(), 2);
            QCOMPARE(afterOverwrite.connections.at(0).id, QStringLiteral("existing-id-1"));
            QCOMPARE(afterOverwrite.connections.at(0).host, QStringLiteral("new.host"));
            QCOMPARE(afterOverwrite.connections.at(0).port, 3308);
            QCOMPARE(afterOverwrite.connections.at(0).database, QStringLiteral("new_db"));
            QCOMPARE(afterOverwrite.connections.at(0).user, QStringLiteral("new_user"));
            QCOMPARE(afterOverwrite.connections.at(0).groupId, QStringLiteral("g-existing"));
            QVERIFY(afterOverwrite.connections.at(0).password.isEmpty());
            QVERIFY(!afterOverwrite.connections.at(0).savePassword);
            QCOMPARE(afterOverwrite.connections.at(1).name, QStringLiteral("Fresh PG"));
        }
    }

    void detectsEndpointDuplicateEvenWithDifferentName() {
        WorkspaceProfiles existing;
        ConnectionProfile cur;
        cur.id = QStringLiteral("endpoint-id-1");
        cur.name = QStringLiteral("Existing Alias");
        cur.driver = DatabaseKind::PostgreSQL;
        cur.host = QStringLiteral("db.shared.local");
        cur.port = 5432;
        cur.database = QStringLiteral("app");
        existing.connections.push_back(cur);

        const QByteArray json = R"json({
  "connections": {
    "c1": {
      "provider": "postgresql",
      "name": "Different Alias",
      "configuration": {
        "host": "DB.SHARED.LOCAL",
        "port": 5432,
        "database": "app",
        "user": "postgres"
      }
    }
  }
})json";

        const auto plan = parseThirdPartyConnections(json, QStringLiteral("data-sources.json"), existing);
        QCOMPARE(plan.items.size(), 1);
        QCOMPARE(plan.items.at(0).duplicateOfId, QStringLiteral("endpoint-id-1"));
    }
};

QTEST_GUILESS_MAIN(ThirdPartyImportTest)
#include "third_party_import_test.moc"
