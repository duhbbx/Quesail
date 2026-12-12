#include "quesail/k8s_ldap_tools.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

using namespace quesail;

namespace {
QString kubeconfigFixture() {
    return QStringLiteral(
        "# kubeconfig fixture\n"
        "apiVersion: v1\n"
        "kind: Config\n"
        "current-context: \"staging-ctx\" # active context\n"
        "clusters:\n"
        "- cluster:\n"
        "    server: https://10.0.0.1:6443\n"
        "  name: prod-cluster\n"
        "contexts:\n"
        "- context:\n"
        "    cluster: prod-cluster\n"
        "    namespace: payments\n"
        "    user: prod-admin\n"
        "  name: prod-ctx\n"
        "- name: 'staging-ctx'\n"
        "  context:\n"
        "    cluster: staging-cluster\n"
        "    user: staging-reader\n"
        "    namespace: qa\n"
        "users:\n"
        "- name: prod-admin\n"
        "  user:\n"
        "    client-certificate-data: AAAA\n");
}
} // namespace

class K8sLdapTest final : public QObject {
    Q_OBJECT

private slots:
    void parseKubeconfigMultiContextAndCurrent() {
        const QString yaml = kubeconfigFixture();
        QString current;
        const auto contexts = parseKubeconfigYaml(yaml, &current);
        QCOMPARE(current, QStringLiteral("staging-ctx"));
        QCOMPARE(contexts.size(), 2);

        QCOMPARE(contexts.at(0).name, QStringLiteral("prod-ctx"));
        QCOMPARE(contexts.at(0).cluster, QStringLiteral("prod-cluster"));
        QCOMPARE(contexts.at(0).user, QStringLiteral("prod-admin"));
        QCOMPARE(contexts.at(0).defaultNamespace, QStringLiteral("payments"));
        QVERIFY(!contexts.at(0).isCurrent);

        QCOMPARE(contexts.at(1).name, QStringLiteral("staging-ctx"));
        QCOMPARE(contexts.at(1).cluster, QStringLiteral("staging-cluster"));
        QCOMPARE(contexts.at(1).user, QStringLiteral("staging-reader"));
        QCOMPARE(contexts.at(1).defaultNamespace, QStringLiteral("qa"));
        QVERIFY(contexts.at(1).isCurrent);
    }

    void parseKubectlJsonPodAndMasksSecrets() {
        const QByteArray jsonBytes =
            "{"
            "\"apiVersion\": \"v1\","
            "\"kind\": \"List\","
            "\"items\": ["
            "  {"
            "    \"apiVersion\": \"v1\","
            "    \"kind\": \"Pod\","
            "    \"metadata\": {\"name\": \"api-server-0\", \"namespace\": \"prod\", \"creationTimestamp\": \"2026-05-01T10:00:00Z\"},"
            "    \"spec\": {\"nodeName\": \"worker-01\"},"
            "    \"status\": {"
            "      \"phase\": \"Running\", \"podIP\": \"10.244.1.18\","
            "      \"containerStatuses\": [{\"name\": \"api\", \"ready\": true}, {\"name\": \"sidecar\", \"ready\": true}]"
            "    }"
            "  },"
            "  {"
            "    \"apiVersion\": \"v1\","
            "    \"kind\": \"Secret\","
            "    \"type\": \"Opaque\","
            "    \"metadata\": {"
            "      \"name\": \"db-credentials\", \"namespace\": \"prod\", \"creationTimestamp\": \"2026-05-01T09:30:00Z\","
            "      \"annotations\": {\"kubectl.kubernetes.io/last-applied-configuration\": \"{\\\"data\\\":{\\\"password\\\":\\\"c3VwZXJzZWNyZXQ=\\\"}}\"}"
            "    },"
            "    \"data\": {\"username\": \"YWRtaW4=\", \"password\": \"c3VwZXJzZWNyZXQ=\"},"
            "    \"stringData\": {\"apiKey\": \"top-secret-key\"}"
            "  }"
            "]"
            "}";

        const auto items = parseKubectlResourceListJson(jsonBytes);
        QCOMPARE(items.size(), 2);

        const auto &pod = items.at(0);
        QCOMPARE(pod.kind, QStringLiteral("Pod"));
        QCOMPARE(pod.name, QStringLiteral("api-server-0"));
        QCOMPARE(pod.ns, QStringLiteral("prod"));
        QCOMPARE(pod.status, QStringLiteral("Running"));
        QVERIFY(pod.detail.contains(QStringLiteral("Ready 2/2")));
        QVERIFY(pod.detail.contains(QStringLiteral("worker-01")));

        const auto &secret = items.at(1);
        QCOMPARE(secret.kind, QStringLiteral("Secret"));
        QCOMPARE(secret.name, QStringLiteral("db-credentials"));
        QCOMPARE(secret.ns, QStringLiteral("prod"));
        QVERIFY(secret.detail.contains(QStringLiteral("password")));
        QVERIFY(!secret.detail.contains(QStringLiteral("c3VwZXJzZWNyZXQ=")));
        QVERIFY(!secret.detail.contains(QStringLiteral("top-secret-key")));

        QVERIFY(!secret.yamlOrJsonSummary.contains(QStringLiteral("YWRtaW4=")));
        QVERIFY(!secret.yamlOrJsonSummary.contains(QStringLiteral("c3VwZXJzZWNyZXQ=")));
        QVERIFY(!secret.yamlOrJsonSummary.contains(QStringLiteral("top-secret-key")));

        const QJsonObject summaryObj = QJsonDocument::fromJson(secret.yamlOrJsonSummary.toUtf8()).object();
        QCOMPARE(summaryObj.value(QStringLiteral("data")).toObject().value(QStringLiteral("username")).toString(),
                 QStringLiteral("[已掩码]"));
        QCOMPARE(summaryObj.value(QStringLiteral("data")).toObject().value(QStringLiteral("password")).toString(),
                 QStringLiteral("[已掩码]"));
        QCOMPARE(summaryObj.value(QStringLiteral("stringData")).toObject().value(QStringLiteral("apiKey")).toString(),
                 QStringLiteral("[已掩码]"));
        QCOMPARE(summaryObj.value(QStringLiteral("metadata"))
                     .toObject()
                     .value(QStringLiteral("annotations"))
                     .toObject()
                     .value(QStringLiteral("kubectl.kubernetes.io/last-applied-configuration"))
                     .toString(),
                 QStringLiteral("[已掩码]"));
    }

    void buildKubectlAndLogsArgs() {
        const QStringList getArgs = buildKubectlArgs(QStringLiteral("prod-ctx"),
                                                   QStringLiteral("payments"),
                                                   QStringLiteral("deployments"),
                                                   QStringLiteral("checkout-api"));
        QCOMPARE(getArgs, (QStringList{
                              QStringLiteral("--context"),
                              QStringLiteral("prod-ctx"),
                              QStringLiteral("--namespace"),
                              QStringLiteral("payments"),
                              QStringLiteral("get"),
                              QStringLiteral("deployments"),
                              QStringLiteral("checkout-api"),
                              QStringLiteral("-o"),
                              QStringLiteral("json"),
                          }));

        const QStringList logArgs = buildKubectlLogsArgs(QStringLiteral("prod-ctx"),
                                                         QStringLiteral("payments"),
                                                         QStringLiteral("api-server-0"),
                                                         150);
        QCOMPARE(logArgs, (QStringList{
                              QStringLiteral("--context"),
                              QStringLiteral("prod-ctx"),
                              QStringLiteral("--namespace"),
                              QStringLiteral("payments"),
                              QStringLiteral("logs"),
                              QStringLiteral("--tail"),
                              QStringLiteral("150"),
                              QStringLiteral("api-server-0"),
                          }));

        QVERIFY(buildKubectlLogsArgs(QStringLiteral("prod-ctx"), QStringLiteral("default"), QString()).isEmpty());
        const QStringList clampedLogs = buildKubectlLogsArgs(QString(), QString(), QStringLiteral("pod-1"), 999999);
        QVERIFY(clampedLogs.contains(QStringLiteral("5000")));
    }

    void parseLdapUrlValidation() {
        QString scheme;
        QString host;
        int port = 0;
        QString err;

        QVERIFY(parseLdapUrl(QStringLiteral("ldap://dir.example.com"), scheme, host, port, err));
        QCOMPARE(scheme, QStringLiteral("ldap"));
        QCOMPARE(host, QStringLiteral("dir.example.com"));
        QCOMPARE(port, 389);

        QVERIFY(parseLdapUrl(QStringLiteral("ldaps://ldap.internal:1636"), scheme, host, port, err));
        QCOMPARE(scheme, QStringLiteral("ldaps"));
        QCOMPARE(host, QStringLiteral("ldap.internal"));
        QCOMPARE(port, 1636);

        QVERIFY(!parseLdapUrl(QStringLiteral("http://ldap.example.com"), scheme, host, port, err));
        QVERIFY(!err.isEmpty());

        QVERIFY(!parseLdapUrl(QStringLiteral("ldap://admin:secret@ldap.example.com"), scheme, host, port, err));
        QVERIFY(!err.isEmpty());

        QVERIFY(!parseLdapUrl(QStringLiteral("ldaps://"), scheme, host, port, err));
        QVERIFY(!parseLdapUrl(QStringLiteral("ldap://host:99999"), scheme, host, port, err));
    }

    void validateLdapFilterSyntax() {
        QString err;
        QVERIFY(validateLdapFilter(QStringLiteral("(objectClass=person)"), &err));
        QVERIFY(err.isEmpty());
        QVERIFY(validateLdapFilter(QStringLiteral("(&(objectClass=inetOrgPerson)(|(uid=alice)(cn=Alice\\28Admin\\29)))"), &err));
        QVERIFY(validateLdapFilter(QStringLiteral("(!(userAccountControl:1.2.840.113556.1.4.803:=2))"), &err));

        QVERIFY(!validateLdapFilter(QString(), &err));
        QVERIFY(!validateLdapFilter(QStringLiteral("objectClass=person"), &err));
        QVERIFY(!validateLdapFilter(QStringLiteral("((objectClass=person)"), &err));
        QVERIFY(!validateLdapFilter(QStringLiteral("(objectClass=person))"), &err));
        QVERIFY(!validateLdapFilter(QStringLiteral("(objectClass=person)(uid=alice)"), &err));
        QVERIFY(!validateLdapFilter(QStringLiteral("()"), &err));
        QVERIFY(!validateLdapFilter(QStringLiteral("(objectClass)"), &err));
    }

    void buildLdapSearchArgsWithoutPassword() {
        LdapConnectionSpec spec;
        spec.url = QStringLiteral("ldap://ldap.example.com:389");
        spec.baseDn = QStringLiteral("dc=example,dc=com");
        spec.bindDn = QStringLiteral("cn=readonly,dc=example,dc=com");
        spec.startTls = true;

        const QStringList args = buildLdapSearchArgs(spec, QStringLiteral("(uid=alice)"), 120);
        QVERIFY(args.contains(QStringLiteral("-o")));
        QVERIFY(args.contains(QStringLiteral("ldif-wrap=no")));
        QVERIFY(args.contains(QStringLiteral("-ZZ")));
        QVERIFY(args.contains(QStringLiteral("-H")));
        QVERIFY(args.contains(QStringLiteral("ldap://ldap.example.com:389")));
        QVERIFY(args.contains(QStringLiteral("-b")));
        QVERIFY(args.contains(QStringLiteral("dc=example,dc=com")));
        QVERIFY(args.contains(QStringLiteral("-D")));
        QVERIFY(args.contains(QStringLiteral("cn=readonly,dc=example,dc=com")));
        QVERIFY(args.contains(QStringLiteral("-z")));
        QVERIFY(args.contains(QStringLiteral("120")));
        QCOMPARE(args.last(), QStringLiteral("(uid=alice)"));

        // Passwords must never be passed as CLI flags.
        QVERIFY(!args.contains(QStringLiteral("-w")));
        QVERIFY(!args.contains(QStringLiteral("-W")));
    }

    void parseLdifEntriesWithFoldingBase64AndSecretMasking() {
        const QString ldif = QString::fromUtf8(
            "# extended LDIF\n"
            "version: 1\n\n"
            "dn: uid=alice,ou=users,dc=example,dc=com\n"
            "objectClass: top\n"
            "objectClass: inetOrgPerson\n"
            "cn:: 5byg5LiJ\n"
            "description: Senior Database\n"
            "  Administrator in Prod\n"
            "userPassword:: e1NTSEF9c2VjcmV0SGFzaA==\n"
            "unicodePwd: RawWindowsSecret\n\n"
            "dn: uid=bob,ou=users,dc=example,dc=com\n"
            "cn: Bob\n"
            "userPassword: plain-password\n\n"
            "# search result\n"
            "search: 2\n"
            "result: 0 Success\n");

        const auto maskedEntries = parseLdifEntries(ldif, true);
        QCOMPARE(maskedEntries.size(), 2);

        const auto &alice = maskedEntries.at(0);
        QCOMPARE(alice.dn, QStringLiteral("uid=alice,ou=users,dc=example,dc=com"));

        auto findAttr = [](const LdapEntry &entry, const QString &name) -> QStringList {
            for (const auto &pair : entry.attributes) {
                if (pair.first.compare(name, Qt::CaseInsensitive) == 0)
                    return pair.second;
            }
            return {};
        };

        QCOMPARE(findAttr(alice, QStringLiteral("objectClass")),
                 (QStringList{QStringLiteral("top"), QStringLiteral("inetOrgPerson")}));
        QCOMPARE(findAttr(alice, QStringLiteral("cn")),
                 (QStringList{QString::fromUtf8("张三")}));
        QCOMPARE(findAttr(alice, QStringLiteral("description")),
                 (QStringList{QStringLiteral("Senior Database Administrator in Prod")}));
        QCOMPARE(findAttr(alice, QStringLiteral("userPassword")),
                 (QStringList{QStringLiteral("[已掩码]")}));
        QCOMPARE(findAttr(alice, QStringLiteral("unicodePwd")),
                 (QStringList{QStringLiteral("[已掩码]")}));

        const auto &bob = maskedEntries.at(1);
        QCOMPARE(findAttr(bob, QStringLiteral("userPassword")),
                 (QStringList{QStringLiteral("[已掩码]")}));

        const auto unmaskedEntries = parseLdifEntries(ldif, false);
        QCOMPARE(unmaskedEntries.size(), 2);
        QCOMPARE(findAttr(unmaskedEntries.at(1), QStringLiteral("userPassword")),
                 (QStringList{QStringLiteral("plain-password")}));
    }
};

QTEST_GUILESS_MAIN(K8sLdapTest)
#include "k8s_ldap_test.moc"
