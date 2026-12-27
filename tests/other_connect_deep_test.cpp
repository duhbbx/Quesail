// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "comm_advanced_widgets.hpp"
#include "k8s_ops_dialogs.hpp"
#include "ldap_edit_dialog.hpp"
#include "quesail/comm_tools.hpp"
#include "quesail/k8s_ldap_tools.hpp"
#include "quesail/ui_theme.hpp"

#include <QPixmap>
#include <QTest>
#include <QtGlobal>

class OtherConnectDeepTest final : public QObject {
    Q_OBJECT

private slots:
    void hexRoundTripAndTolerances() {
        const QByteArray raw = QByteArray::fromHex("0103000a00ff");
        const QString spaced = quesail::bytesToHexSpaced(raw);
        QCOMPARE(spaced, QStringLiteral("01 03 00 0A 00 FF"));

        QString err;
        const auto p1 = quesail::hexStringToBytes(spaced, &err);
        QVERIFY(p1.has_value());
        QCOMPARE(*p1, raw);

        const auto p2 = quesail::hexStringToBytes(QStringLiteral("0x01 0x03-00:0a, 0X00ff"), &err);
        QVERIFY(p2.has_value());
        QCOMPARE(*p2, raw);

        const auto empty = quesail::hexStringToBytes(QStringLiteral("   \t\n  "), &err);
        QVERIFY(empty.has_value());
        QVERIFY(empty->isEmpty());

        const auto odd = quesail::hexStringToBytes(QStringLiteral("0x0A 0xF"), &err);
        QVERIFY(!odd.has_value());
        QVERIFY(!err.isEmpty());

        const auto bad = quesail::hexStringToBytes(QStringLiteral("ZZ 01"), &err);
        QVERIFY(!bad.has_value());
        QVERIFY(!err.isEmpty());
    }

    void checksumKnownVectors() {
        const QByteArray ascii129("123456789");
        QCOMPARE(quesail::crc16Modbus(ascii129), quint16(0x4B37u));
        QCOMPARE(quesail::crc32Ieee(ascii129), quint32(0xCBF43926u));

        const QByteArray modbusFrame = QByteArray::fromHex("010300000002");
        QCOMPARE(quesail::crc16Modbus(modbusFrame), quint16(0x0BC4u));
        const QByteArray withCrc16 = quesail::appendChecksum(modbusFrame, quesail::CommChecksumType::Crc16Modbus);
        QCOMPARE(withCrc16, QByteArray::fromHex("010300000002C40B"));

        const QByteArray withCrc32 = quesail::appendChecksum(ascii129, quesail::CommChecksumType::Crc32Ieee);
        QCOMPARE(withCrc32.size(), ascii129.size() + 4);
        QCOMPARE(quint8(withCrc32.at(ascii129.size() + 0)), quint8(0x26u));
        QCOMPARE(quint8(withCrc32.at(ascii129.size() + 1)), quint8(0x39u));
        QCOMPARE(quint8(withCrc32.at(ascii129.size() + 2)), quint8(0xF4u));
        QCOMPARE(quint8(withCrc32.at(ascii129.size() + 3)), quint8(0xCBu));

        QCOMPARE(quesail::checksumLrc(modbusFrame), quint8(0xFAu));
        const QByteArray withLrc = quesail::appendChecksum(modbusFrame, quesail::CommChecksumType::Lrc);
        QCOMPARE(withLrc.right(1), QByteArray(1, char(0xFA)));

        QCOMPARE(quesail::checksumXor8(modbusFrame), quint8(0x00u));
        const QByteArray xorFrame = QByteArray::fromHex("010204");
        QCOMPARE(quesail::checksumXor8(xorFrame), quint8(0x07u));
        QCOMPARE(quesail::appendChecksum(xorFrame, quesail::CommChecksumType::Xor8).right(1), QByteArray(1, char(0x07)));
        QCOMPARE(quesail::appendChecksum(xorFrame, quesail::CommChecksumType::None), xorFrame);
    }

    void telemetryExtraction() {
        const auto kv = quesail::extractNumericChannels(QStringLiteral("temp=25.4, hum=60.1; voltage:-3.3e0"));
        QCOMPARE(kv.size(), 3);
        QCOMPARE(kv.at(0).name, QStringLiteral("temp"));
        QVERIFY(qAbs(kv.at(0).value - 25.4) < 1e-6);
        QCOMPARE(kv.at(1).name, QStringLiteral("hum"));
        QVERIFY(qAbs(kv.at(1).value - 60.1) < 1e-6);
        QCOMPARE(kv.at(2).name, QStringLiteral("voltage"));
        QVERIFY(qAbs(kv.at(2).value - (-3.3)) < 1e-6);

        const auto csv = quesail::extractNumericChannels(QStringLiteral("12.5, 24.0, -3.2"));
        QCOMPARE(csv.size(), 3);
        QCOMPARE(csv.at(0).name, QStringLiteral("CH1"));
        QCOMPARE(csv.at(1).name, QStringLiteral("CH2"));
        QCOMPARE(csv.at(2).name, QStringLiteral("CH3"));
        QVERIFY(qAbs(csv.at(2).value - (-3.2)) < 1e-6);

        QVERIFY(quesail::extractNumericChannels(QStringLiteral("STATUS OK READY")).isEmpty());
        QVERIFY(quesail::extractNumericChannels(QStringLiteral("   ")).isEmpty());
    }

    void packetTemplateJsonRoundTrip() {
        QVector<quesail::CommPacketTemplate> orig;
        quesail::CommPacketTemplate t1;
        t1.name = QStringLiteral("Modbus Poll");
        t1.payload = QStringLiteral("01 03 00 00 00 02");
        t1.hexMode = true;
        t1.lineEnding = quesail::LineEnding::None;
        t1.checksum = quesail::CommChecksumType::Crc16Modbus;
        orig.append(t1);

        quesail::CommPacketTemplate t2;
        t2.name = QStringLiteral("AT Ping");
        t2.payload = QStringLiteral("AT");
        t2.hexMode = false;
        t2.lineEnding = quesail::LineEnding::CrLf;
        t2.checksum = quesail::CommChecksumType::Xor8;
        orig.append(t2);

        const QByteArray json = quesail::serializeCommPacketTemplates(orig);
        QVector<quesail::CommPacketTemplate> parsed;
        QString err;
        QVERIFY2(quesail::parseCommPacketTemplates(json, parsed, &err), qPrintable(err));
        QCOMPARE(parsed.size(), 2);
        QCOMPARE(parsed.at(0).name, t1.name);
        QCOMPARE(parsed.at(0).payload, t1.payload);
        QCOMPARE(parsed.at(0).hexMode, true);
        QCOMPARE(parsed.at(0).checksum, quesail::CommChecksumType::Crc16Modbus);
        QCOMPARE(parsed.at(1).lineEnding, quesail::LineEnding::CrLf);
        QCOMPARE(parsed.at(1).checksum, quesail::CommChecksumType::Xor8);
    }

    void k8sCliBuildersAndSafety() {
        quesail::KubeLogsOptions opts;
        opts.context = QStringLiteral("prod");
        opts.ns = QStringLiteral("app");
        opts.podName = QStringLiteral("api-0");
        opts.container = QStringLiteral("main");
        opts.tailLines = 150;
        opts.follow = true;
        opts.timestamps = true;
        const QStringList logsArgs = quesail::buildKubectlLogsArgs(opts);
        QVERIFY(logsArgs.contains(QStringLiteral("-f")));
        QVERIFY(logsArgs.contains(QStringLiteral("--timestamps")));
        QVERIFY(logsArgs.contains(QStringLiteral("-c")));
        QVERIFY(logsArgs.contains(QStringLiteral("main")));
        QCOMPARE(logsArgs.last(), QStringLiteral("api-0"));

        const QStringList yamlArgs = quesail::buildKubectlGetYamlArgs(QStringLiteral("prod"), QStringLiteral("app"),
                                                                      QStringLiteral("deployment"), QStringLiteral("web"));
        QCOMPARE(yamlArgs, (QStringList{QStringLiteral("--context"), QStringLiteral("prod"),
                                        QStringLiteral("--namespace"), QStringLiteral("app"),
                                        QStringLiteral("get"), QStringLiteral("deployment"),
                                        QStringLiteral("web"), QStringLiteral("-o"), QStringLiteral("yaml")}));

        QCOMPARE(quesail::buildKubectlApplyArgs(QStringLiteral("c"), QStringLiteral("n")),
                 (QStringList{QStringLiteral("--context"), QStringLiteral("c"),
                              QStringLiteral("--namespace"), QStringLiteral("n"),
                              QStringLiteral("apply"), QStringLiteral("-f"), QStringLiteral("-")}));

        QVERIFY(quesail::buildKubectlScaleArgs(QStringLiteral("c"), QStringLiteral("n"),
                                               QStringLiteral("deployment"), QStringLiteral("web"), 3)
                    .contains(QStringLiteral("--replicas=3")));

        QVERIFY(quesail::buildKubectlRolloutRestartArgs(QStringLiteral("c"), QStringLiteral("n"),
                                                        QStringLiteral("deployment"), QStringLiteral("web"))
                    .contains(QStringLiteral("rollout")));

        QVERIFY(quesail::buildKubectlDeleteArgs(QStringLiteral("c"), QStringLiteral("n"),
                                                QStringLiteral("pod"), QStringLiteral("bad")).contains(QStringLiteral("delete")));

        QVERIFY(quesail::buildKubectlDeleteArgs(QStringLiteral("c"), QStringLiteral("n"),
                                                QStringLiteral("pod"), QStringLiteral("--all")).isEmpty());

        const QStringList evArgs = quesail::buildKubectlEventsArgs(QStringLiteral("c"), QStringLiteral("n"),
                                                                   QStringLiteral("involvedObject.name=web"));
        QVERIFY(evArgs.contains(QStringLiteral("events")));
        QVERIFY(evArgs.contains(QStringLiteral("--field-selector")));

        const QStringList execArgs = quesail::buildKubectlExecArgs(QStringLiteral("c"), QStringLiteral("n"),
                                                                 QStringLiteral("web-0"), QStringLiteral("app"),
                                                                 QStringLiteral("ls -la"));
        QVERIFY(execArgs.contains(QStringLiteral("exec")));
        QVERIFY(execArgs.contains(QStringLiteral("-c")));
        QVERIFY(execArgs.contains(QStringLiteral("sh")));
        QCOMPARE(execArgs.last(), QStringLiteral("ls -la"));
    }

    void k8sEventsParser() {
        const QByteArray json = R"({
            "apiVersion": "v1",
            "kind": "List",
            "items": [
                {
                    "metadata": { "namespace": "prod", "creationTimestamp": "2026-01-01T00:00:00Z" },
                    "type": "Warning",
                    "reason": "BackOff",
                    "count": 5,
                    "lastTimestamp": "2026-01-01T00:05:00Z",
                    "involvedObject": { "kind": "Pod", "name": "api-0" },
                    "message": "Back-off restarting failed container"
                },
                {
                    "metadata": { "namespace": "prod" },
                    "type": "Normal",
                    "reason": "Scheduled",
                    "series": { "count": 2 },
                    "eventTime": "2026-01-01T00:01:00Z",
                    "regarding": { "kind": "Pod", "name": "web-0" },
                    "note": "Assigned to node-1"
                }
            ]
        })";
        const auto events = quesail::parseK8sEventsJson(json);
        QCOMPARE(events.size(), 2);
        QCOMPARE(events.at(0).type, QStringLiteral("Warning"));
        QCOMPARE(events.at(0).reason, QStringLiteral("BackOff"));
        QCOMPARE(events.at(0).involvedObject, QStringLiteral("Pod/api-0"));
        QCOMPARE(events.at(0).count, 5);
        QCOMPARE(events.at(1).involvedObject, QStringLiteral("Pod/web-0"));
        QCOMPARE(events.at(1).count, 2);
        QCOMPARE(events.at(1).message, QStringLiteral("Assigned to node-1"));
    }

    void ldapLdifRoundTripAndArgs() {
        quesail::LdapEntry e;
        e.dn = QStringLiteral("uid=alice,ou=users,dc=example,dc=com");
        e.attributes.append({QStringLiteral("objectClass"), QStringList{QStringLiteral("inetOrgPerson"), QStringLiteral("person")}});
        e.attributes.append({QStringLiteral("cn"), QStringList{QStringLiteral("张伟")}});
        e.attributes.append({QStringLiteral("mail"), QStringList{QStringLiteral("alice@example.com")}});

        const QString addLdif = quesail::buildLdifAdd(e);
        QVERIFY(addLdif.contains(QStringLiteral("changetype: add")));
        QVERIFY(addLdif.contains(QStringLiteral("cn:: "))); // UTF-8 base64 encoded

        const auto parsed = quesail::parseLdifEntries(addLdif, true);
        QCOMPARE(parsed.size(), 1);
        QCOMPARE(parsed.at(0).dn, e.dn);
        bool foundCn = false;
        for (int i = 0; i < parsed.at(0).attributes.size(); ++i) {
            if (parsed.at(0).attributes.at(i).first == QLatin1String("cn")) {
                QCOMPARE(parsed.at(0).attributes.at(i).second.first(), QStringLiteral("张伟"));
                foundCn = true;
            }
        }
        QVERIFY(foundCn);

        quesail::LdapModifyEntry mod;
        mod.dn = e.dn;
        quesail::LdapModifyAttribute rep;
        rep.op = quesail::LdapModifyOp::Replace;
        rep.name = QStringLiteral("mail");
        rep.values = QStringList{QStringLiteral("new@example.com")};
        mod.changes.append(rep);
        const QString modLdif = quesail::buildLdifModify(mod);
        QVERIFY(modLdif.contains(QStringLiteral("changetype: modify")));
        QVERIFY(modLdif.contains(QStringLiteral("replace: mail")));

        const QString delLdif = quesail::buildLdifDelete(e.dn);
        QVERIFY(delLdif.contains(QStringLiteral("changetype: delete")));

        const QString pwdLdif = quesail::buildLdapModifyPasswordLdif(e.dn, QStringLiteral("S3cretPass!"));
        QVERIFY(pwdLdif.contains(QStringLiteral("replace: userPassword")));

        quesail::LdapConnectionSpec spec;
        spec.url = QStringLiteral("ldaps://ldap.example.com:636");
        spec.bindDn = QStringLiteral("cn=admin,dc=example,dc=com");
        const QStringList modArgs = quesail::buildLdapModifyArgs(spec, false);
        QVERIFY(!modArgs.contains(QStringLiteral("-w")));
        QVERIFY(!modArgs.contains(QStringLiteral("S3cretPass!")));
        const QStringList delArgs = quesail::buildLdapDeleteArgs(spec, e.dn);
        QVERIFY(delArgs.contains(e.dn));
    }

    void widgetsAndDialogsSmokeTest() {
        // Plotter ring buffer + theme-safe render smoke test
        CommSerialPlotterWidget plotter;
        plotter.resize(480, 220);
        for (int i = 0; i < 550; ++i)
            plotter.appendLine(QStringLiteral("temp=%1, hum=%2").arg(20.0 + (i % 10)).arg(50.0 + (i % 20)));
        QCOMPARE(plotter.channelCount(), 2);
        QCOMPARE(plotter.sampleCount(QStringLiteral("temp")), CommSerialPlotterWidget::kMaxSamplesPerChannel);

        quesail::setCurrentThemeId(QStringLiteral("light"));
        QPixmap lightPm = plotter.grab();
        QVERIFY(!lightPm.isNull());
        quesail::setCurrentThemeId(QStringLiteral("dark"));
        QPixmap darkPm = plotter.grab();
        QVERIFY(!darkPm.isNull());

        plotter.setPaused(true);
        plotter.appendSample(QStringLiteral("temp"), 999.0);
        plotter.clear();
        QCOMPARE(plotter.channelCount(), 0);

        // Hex toolbar smoke test
        CommHexToolbarWidget hexBar;
        hexBar.setHexMode(true);
        QVERIFY(hexBar.isHexMode());
        hexBar.setChecksumType(quesail::CommChecksumType::Crc16Modbus);
        QCOMPARE(hexBar.checksumType(), quesail::CommChecksumType::Crc16Modbus);
        QVERIFY(!hexBar.isCyclicActive());

        // TCP client list smoke test
        CommTcpClientListWidget clients;
        clients.addClient(101, QStringLiteral("127.0.0.1:50001"));
        clients.recordBytes(101, 12, 34);
        QCOMPARE(clients.clientCount(), 1);
        clients.removeClient(101);
        QCOMPARE(clients.clientCount(), 0);

        // Dialog instantiation smoke tests (no external CLI executed)
        K8sOpTarget k8sTarget;
        k8sTarget.context = QStringLiteral("test-ctx");
        k8sTarget.ns = QStringLiteral("default");
        k8sTarget.kind = QStringLiteral("Deployment");
        k8sTarget.name = QStringLiteral("web");
        k8sTarget.containers = QStringList{QStringLiteral("nginx")};

        K8sYamlDialog yamlDlg(k8sTarget);
        QVERIFY(!yamlDlg.windowTitle().isEmpty());
        K8sLogsDialog logsDlg(k8sTarget);
        QVERIFY(!logsDlg.windowTitle().isEmpty());
        K8sEventsDialog eventsDlg(k8sTarget);
        QVERIFY(!eventsDlg.windowTitle().isEmpty());
        K8sPortForwardDialog pfDlg(k8sTarget);
        QVERIFY(!pfDlg.windowTitle().isEmpty());
        K8sExecDialog execDlg(k8sTarget);
        QVERIFY(!execDlg.windowTitle().isEmpty());

        LdapOpTarget ldapTarget;
        ldapTarget.spec.url = QStringLiteral("ldaps://localhost:636");
        ldapTarget.spec.baseDn = QStringLiteral("dc=example,dc=com");
        quesail::LdapEntry initial;
        initial.dn = QStringLiteral("uid=test,dc=example,dc=com");
        initial.attributes.append({QStringLiteral("cn"), QStringList{QStringLiteral("Test")}});
        LdapEntryEditDialog ldapDlg(ldapTarget, LdapEntryEditDialog::Mode::Create, initial);
        QVERIFY(ldapDlg.generatedLdifPreview().contains(QStringLiteral("changetype: add")));

        quesail::setCurrentThemeId(QStringLiteral("light"));
    }
};

QTEST_MAIN(OtherConnectDeepTest)
#include "other_connect_deep_test.moc"
