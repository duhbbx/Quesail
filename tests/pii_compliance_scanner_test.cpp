// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/pii_compliance_scanner.hpp"

#include "quesail/database.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

using namespace quesail;

namespace {

// Helper to compute a valid ISO 7064 MOD 11-2 check digit for a 17-digit ID prefix.
QString makeValidChinaId18(const QString &prefix17) {
    static const int kWeights[17] = {7, 9, 10, 5, 8, 4, 2, 1, 6, 3, 7, 9, 10, 5, 8, 4, 2};
    static const char kCheckMap[12] = "10X98765432";
    int sum = 0;
    for (int i = 0; i < 17; ++i)
        sum += (prefix17.at(i).unicode() - '0') * kWeights[i];
    return prefix17 + QLatin1Char(kCheckMap[sum % 11]);
}

// Helper to compute a valid Luhn check digit for a card prefix.
QString makeValidLuhnCard(const QString &prefix) {
    int sum = 0;
    bool doubleDigit = true;
    for (int i = prefix.size() - 1; i >= 0; --i) {
        int d = prefix.at(i).unicode() - '0';
        if (doubleDigit) {
            d *= 2;
            if (d > 9)
                d -= 9;
        }
        sum += d;
        doubleDigit = !doubleDigit;
    }
    const int check = (10 - (sum % 10)) % 10;
    return prefix + QLatin1Char(static_cast<char>('0' + check));
}

// FakeDatabase is NOT needed because we test against real temporary SQLite DB,
// which is created via connectDatabase().

} // namespace

class PiiComplianceScannerTest final : public QObject {
    Q_OBJECT

private slots:
    void chinaIdCardValidation() {
        const QString validId = makeValidChinaId18(QStringLiteral("11010119900101123"));
        QVERIFY(isValidChinaIdCardChecksum(validId));

        // Flip checksum digit -> invalid
        QString badCheck = validId;
        badCheck[17] = (validId.at(17) == QLatin1Char('0')) ? QLatin1Char('1') : QLatin1Char('0');
        QVERIFY(!isValidChinaIdCardChecksum(badCheck));

        // Valid lowercase 'x' checksum (check digit is 'X')
        const QString idWithX = makeValidChinaId18(QStringLiteral("11010119900101004"));
        QCOMPARE(idWithX.at(17), QLatin1Char('X'));
        QVERIFY(isValidChinaIdCardChecksum(idWithX));
        QVERIFY(isValidChinaIdCardChecksum(idWithX.toLower()));

        // Leap-year safe date checks
        QVERIFY(isValidChinaIdCardChecksum(makeValidChinaId18(QStringLiteral("11010120240229123"))));
        QVERIFY(!isValidChinaIdCardChecksum(makeValidChinaId18(QStringLiteral("11010120230229123"))));

        // Invalid month, year, length, province 0
        QVERIFY(!isValidChinaIdCardChecksum(makeValidChinaId18(QStringLiteral("11010119901301123"))));
        QVERIFY(!isValidChinaIdCardChecksum(makeValidChinaId18(QStringLiteral("11010118990101123"))));
        QVERIFY(!isValidChinaIdCardChecksum(makeValidChinaId18(QStringLiteral("01010119900101123"))));
        QVERIFY(!isValidChinaIdCardChecksum(QStringLiteral("11010119900101123")));
    }

    void luhnBankCardValidation() {
        const QString visa = makeValidLuhnCard(QStringLiteral("411111111111111"));
        const QString master = makeValidLuhnCard(QStringLiteral("555555555555444"));
        const QString unionPay = makeValidLuhnCard(QStringLiteral("622202123456123456"));
        const QString amex = makeValidLuhnCard(QStringLiteral("37828224631000"));

        QVERIFY(isValidLuhnBankCard(visa));
        QVERIFY(isValidLuhnBankCard(master));
        QVERIFY(isValidLuhnBankCard(unionPay));
        QVERIFY(isValidLuhnBankCard(amex));

        // Grouped separators accepted
        const QString grouped = QStringLiteral("%1 %2 %3 %4")
                                    .arg(visa.mid(0, 4), visa.mid(4, 4), visa.mid(8, 4), visa.mid(12, 4));
        QVERIFY(isValidLuhnBankCard(grouped));

        // Invalid checksum
        QString badVisa = visa;
        badVisa[badVisa.size() - 1] =
            (visa.back() == QLatin1Char('0')) ? QLatin1Char('1') : QLatin1Char('0');
        QVERIFY(!isValidLuhnBankCard(badVisa));

        // Non-major BIN prefix (starts with 2 or 60)
        QVERIFY(!isValidLuhnBankCard(makeValidLuhnCard(QStringLiteral("222222222222222"))));
        QVERIFY(!isValidLuhnBankCard(makeValidLuhnCard(QStringLiteral("601100099013942"))));

        // Too short, too long, all-same-digit, non-digit
        QVERIFY(!isValidLuhnBankCard(makeValidLuhnCard(QStringLiteral("41111111111"))));
        QVERIFY(!isValidLuhnBankCard(makeValidLuhnCard(QStringLiteral("6222021234561234567"))));
        QVERIFY(!isValidLuhnBankCard(QStringLiteral("4444444444444444")));
        QVERIFY(!isValidLuhnBankCard(QStringLiteral("4111-1111-1111-111A")));
    }

    void mobilePhoneBoundaryChecks() {
        const ComplianceScanOptions opts;
        const QVector<ComplianceFindingKind> hit =
            detectCellComplianceFindings(QStringLiteral("note"), QStringLiteral("call 13812345678 now"), opts);
        QVERIFY(hit.contains(ComplianceFindingKind::ChinaMobilePhone));

        // Reject 13-digit epoch timestamps and longer order IDs
        QVERIFY(!detectCellComplianceFindings(
                     QStringLiteral("ts"), QStringLiteral("1700000000000"), opts)
                     .contains(ComplianceFindingKind::ChinaMobilePhone));
        QVERIFY(!detectCellComplianceFindings(
                     QStringLiteral("order_no"), QStringLiteral("ORD1381234567890"), opts)
                     .contains(ComplianceFindingKind::ChinaMobilePhone));
        QVERIFY(!detectCellComplianceFindings(
                     QStringLiteral("code"), QStringLiteral("12812345678"), opts)
                     .contains(ComplianceFindingKind::ChinaMobilePhone));
    }

    void secretAndEmailDetectors() {
        ComplianceScanOptions opts;

        const QString fakeJwt = QStringLiteral("eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjM0NTY3ODkwIn0.abcDEF1234567890");
        const QString fakePem = QStringLiteral("-----BEGIN RSA PRIVATE KEY-----\nMIIEowIBAAKCAQEAtest");
        const QString fakeAws = QStringLiteral("AKIAIOSFODNN7EXAMPLE");
        const QString fakeAli = QStringLiteral("LTAI5tTestAliyunKey123456");
        const QString fakeGh = QStringLiteral("ghp_1234567890abcdefghij1234567890");
        const QString fakeSk = QStringLiteral("sk-live_1234567890abcdefghij12345");
        const QString fakeSlack = QStringLiteral("xoxb-1234567890-abcdef");

        QVERIFY(detectCellComplianceFindings(QStringLiteral("tok"), fakeJwt, opts)
                    .contains(ComplianceFindingKind::JwtToken));
        QVERIFY(detectCellComplianceFindings(QStringLiteral("key_pem"), fakePem, opts)
                    .contains(ComplianceFindingKind::PrivateKey));
        QVERIFY(detectCellComplianceFindings(QStringLiteral("cfg"), fakeAws, opts)
                    .contains(ComplianceFindingKind::CloudApiKey));
        QVERIFY(detectCellComplianceFindings(QStringLiteral("cfg"), fakeAli, opts)
                    .contains(ComplianceFindingKind::CloudApiKey));
        QVERIFY(detectCellComplianceFindings(QStringLiteral("cfg"), fakeGh, opts)
                    .contains(ComplianceFindingKind::CloudApiKey));
        QVERIFY(detectCellComplianceFindings(QStringLiteral("cfg"), fakeSk, opts)
                    .contains(ComplianceFindingKind::CloudApiKey));
        QVERIFY(detectCellComplianceFindings(QStringLiteral("cfg"), fakeSlack, opts)
                    .contains(ComplianceFindingKind::CloudApiKey));

        // Placeholder emails skipped vs real emails caught
        QVERIFY(!detectCellComplianceFindings(QStringLiteral("email"), QStringLiteral("alice@example.com"), opts)
                     .contains(ComplianceFindingKind::Email));
        QVERIFY(!detectCellComplianceFindings(QStringLiteral("email"), QStringLiteral("masked@masked.local"), opts)
                     .contains(ComplianceFindingKind::Email));
        QVERIFY(!detectCellComplianceFindings(QStringLiteral("email"), QStringLiteral("qa@test.local"), opts)
                     .contains(ComplianceFindingKind::Email));
        QVERIFY(detectCellComplianceFindings(QStringLiteral("email"), QStringLiteral("alice@realcorp.cn"), opts)
                    .contains(ComplianceFindingKind::Email));

        // Password hashes skipped vs plaintext credential caught
        const QString bcrypt = QStringLiteral("$2b$12$eImiTXuWVxfM37uY4JANjQ==");
        const QString argon2 = QStringLiteral("$argon2id$v=19$m=65536,t=3,p=4$salt$hash");
        const QString sha256 = QString(64, QLatin1Char('a'));
        QVERIFY(!detectCellComplianceFindings(QStringLiteral("password"), bcrypt, opts)
                     .contains(ComplianceFindingKind::PlaintextCredential));
        QVERIFY(!detectCellComplianceFindings(QStringLiteral("password"), argon2, opts)
                     .contains(ComplianceFindingKind::PlaintextCredential));
        QVERIFY(!detectCellComplianceFindings(QStringLiteral("password"), sha256, opts)
                     .contains(ComplianceFindingKind::PlaintextCredential));
        QVERIFY(detectCellComplianceFindings(QStringLiteral("password"), QStringLiteral("ProdPass!2026"), opts)
                    .contains(ComplianceFindingKind::PlaintextCredential));

        // Custom regex
        opts.customRegex = QStringLiteral("INTERNAL-TAX-[0-9]{6}");
        QVERIFY(detectCellComplianceFindings(QStringLiteral("memo"), QStringLiteral("INTERNAL-TAX-991122"), opts)
                    .contains(ComplianceFindingKind::CustomRegex));
    }

    void dialectInPlaceMaskingSql() {
        const QString pgSql = buildInPlaceMaskingSql(
            DatabaseKind::PostgreSQL, QStringLiteral("public"), QStringLiteral("users"),
            QStringLiteral("phone"), ComplianceFindingKind::ChinaMobilePhone);
        QVERIFY(pgSql.contains(QStringLiteral("BEGIN;")));
        QVERIFY(pgSql.contains(QStringLiteral("COMMIT;")));
        QVERIFY(pgSql.contains(QStringLiteral("\"public\".\"users\"")));
        QVERIFY(pgSql.contains(QStringLiteral("WHERE \"phone\" IS NOT NULL;")));

        const QString mySql = buildInPlaceMaskingSql(
            DatabaseKind::MySQL, QStringLiteral("app_db"), QStringLiteral("users"),
            QStringLiteral("phone"), ComplianceFindingKind::ChinaMobilePhone);
        QVERIFY(mySql.contains(QStringLiteral("START TRANSACTION;")));
        QVERIFY(mySql.contains(QStringLiteral("`app_db`.`users`")));
        QVERIFY(mySql.contains(QStringLiteral("CONCAT(")));

        const QString sqliteSql = buildInPlaceMaskingSql(
            DatabaseKind::SQLite, QString(), QStringLiteral("users"),
            QStringLiteral("id_card"), ComplianceFindingKind::ChinaIdCard);
        QVERIFY(sqliteSql.contains(QStringLiteral("BEGIN TRANSACTION;")));
        QVERIFY(sqliteSql.contains(QStringLiteral("\"users\"")));
        QVERIFY(sqliteSql.contains(QStringLiteral("WHERE \"id_card\" IS NOT NULL;")));

        const QString mssql = buildInPlaceMaskingSql(
            DatabaseKind::SQLServer, QStringLiteral("dbo"), QStringLiteral("users"),
            QStringLiteral("bank_card"), ComplianceFindingKind::BankCard);
        QVERIFY(mssql.contains(QStringLiteral("BEGIN TRANSACTION;")));
        QVERIFY(mssql.contains(QStringLiteral("COMMIT TRANSACTION;")));
        QVERIFY(mssql.contains(QStringLiteral("[dbo].[users]")));

        const QString oracleSql = buildInPlaceMaskingSql(
            DatabaseKind::Oracle, QStringLiteral("APP"), QStringLiteral("users"),
            QStringLiteral("api_key"), ComplianceFindingKind::CloudApiKey);
        QVERIFY(oracleSql.contains(QStringLiteral("\"APP\".\"users\"")));
        QVERIFY(oracleSql.contains(QStringLiteral("'[REDACTED]'")));
        QVERIFY(oracleSql.contains(QStringLiteral("COMMIT;")));
    }

    void endToEndSqliteScanAndZeroRawLeakage() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString dbPath = dir.path() + QStringLiteral("/compliance_test.sqlite");
        {
            QFile seed(dbPath);
            QVERIFY(seed.open(QIODevice::WriteOnly));
        }

        ConnectionProfile profile;
        profile.id = QStringLiteral("tmp-sqlite-pii");
        profile.name = QStringLiteral("LocalTestDb");
        profile.driver = DatabaseKind::SQLite;
        profile.database = dbPath;

        std::unique_ptr<Database> db = connectDatabase(profile);
        QVERIFY(db != nullptr);
        const Cancellation cancel = cancellation();
        const QueryLimits limits;

        const QString rawPhone = QStringLiteral("13912345678");
        const QString rawId = makeValidChinaId18(QStringLiteral("31010119920518234"));
        const QString rawCard = makeValidLuhnCard(QStringLiteral("622202123456123456"));
        const QString rawEmail = QStringLiteral("zhangsan@privatecorp.cn");
        const QString rawPwd = QStringLiteral("UltraSecretPlainPwd99!");
        const QString rawJwt = QStringLiteral("eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJ1c2VyOTk5In0.sigABCDEF987654");
        const QString rawPem = QStringLiteral("-----BEGIN PRIVATE KEY-----MIIEvQIBADANBgkqhki");
        const QString rawAws = QStringLiteral("AKIA1234567890ABCDEF");

        QVERIFY(db->execute(
                      QStringLiteral("CREATE TABLE products (id INTEGER PRIMARY KEY, title TEXT, price REAL)"),
                      limits, cancel)
                    .error.isEmpty());
        QVERIFY(db->execute(
                      QStringLiteral("INSERT INTO products VALUES (1, 'Keyboard', 199.5), (2, 'Mouse', 89.0)"),
                      limits, cancel)
                    .error.isEmpty());

        QVERIFY(db->execute(
                      QStringLiteral("CREATE TABLE legacy_users ("
                                     "id INTEGER PRIMARY KEY, phone TEXT, id_card TEXT, "
                                     "bank_card TEXT, email TEXT, password TEXT)"),
                      limits, cancel)
                    .error.isEmpty());
        QVERIFY(db->execute(
                      QStringLiteral("INSERT INTO legacy_users VALUES "
                                     "(1, '%1', '%2', '%3', '%4', '%5'),"
                                     "(2, '13800001111', '', '', 'safe@example.com', '$2b$12$eImiTXuWVxfM37uY4JANjQ==')")
                          .arg(rawPhone, rawId, rawCard, rawEmail, rawPwd),
                      limits, cancel)
                    .error.isEmpty());

        QVERIFY(db->execute(
                      QStringLiteral("CREATE TABLE runtime_secrets (id INTEGER PRIMARY KEY, cfg_val TEXT)"),
                      limits, cancel)
                    .error.isEmpty());
        QVERIFY(db->execute(
                      QStringLiteral("INSERT INTO runtime_secrets VALUES "
                                     "(1, '%1'), (2, '%2'), (3, '%3')")
                          .arg(rawJwt, rawPem, rawAws),
                      limits, cancel)
                    .error.isEmpty());

        ComplianceScanOptions opts;
        opts.sampleRowsPerTable = 50;
        opts.maxTables = 20;
        opts.scanPii = true;
        opts.scanSecrets = true;
        opts.ignorePlaceholderEmails = true;
        opts.ignorePasswordHashes = true;

        int progressCalls = 0;
        const ComplianceScanReport report = runPiiComplianceScan(
            *db, profile, QString(), opts, cancel,
            [&progressCalls](int, int, const QString &) { ++progressCalls; });

        QVERIFY(report.error.isEmpty());
        QVERIFY(!report.cancelled);
        QCOMPARE(report.tablesScanned, 3);
        QCOMPARE(progressCalls, 3);
        QVERIFY(report.criticalCount >= 4); // jwt, pem, aws, plaintext pwd
        QVERIFY(report.highCount >= 2);     // id_card, bank_card
        QVERIFY(report.mediumCount >= 1);   // phone
        QVERIFY(report.lowCount >= 1);      // real email

        // Findings must be sorted by risk descending
        for (int i = 1; i < report.findings.size(); ++i) {
            QVERIFY(static_cast<int>(report.findings.at(i - 1).risk) >=
                    static_cast<int>(report.findings.at(i).risk));
        }

        // Clean table produces zero findings
        for (const ComplianceFinding &f : report.findings)
            QVERIFY(f.table != QStringLiteral("products"));

        // Verify zero raw sensitive leakage across maskedSamples, Markdown, and JSON
        const QString md = renderComplianceReportMarkdown(report);
        const QString jsonText = renderComplianceReportJson(report);

        const QJsonDocument parsed = QJsonDocument::fromJson(jsonText.toUtf8());
        QVERIFY(parsed.isObject());
        QVERIFY(parsed.object().value(QStringLiteral("findings")).isArray());

        const QStringList rawSecrets = QStringList{
            rawPhone, rawId, rawCard, rawEmail, rawPwd, rawJwt, rawPem, rawAws
        };
        for (const QString &secret : rawSecrets) {
            QVERIFY2(!md.contains(secret), qPrintable(QStringLiteral("Markdown leaked raw value")));
            QVERIFY2(!jsonText.contains(secret), qPrintable(QStringLiteral("JSON leaked raw value")));
            for (const ComplianceFinding &f : report.findings) {
                for (const QString &sample : f.maskedSamples) {
                    QVERIFY2(!sample.contains(secret),
                             qPrintable(QStringLiteral("maskedSamples leaked raw value")));
                }
            }
        }

        // Verify cancellation stops immediately
        const Cancellation cancelledToken = cancellation();
        cancelledToken->store(true);
        const ComplianceScanReport cancelledReport =
            runPiiComplianceScan(*db, profile, QString(), opts, cancelledToken);
        QVERIFY(cancelledReport.cancelled);
        QCOMPARE(cancelledReport.tablesScanned, 0);
    }

    void persistedComplianceReportsStripSamplesAndDeduplicate() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString storePath = dir.filePath(QStringLiteral("store.sqlite"));

        ComplianceScanReport rep1;
        rep1.database = QStringLiteral("app_db");
        rep1.schema = QStringLiteral("public");
        rep1.generatedAtIso = QStringLiteral("2026-12-31T01:00:00Z");
        ComplianceFinding f1;
        f1.schema = QStringLiteral("public");
        f1.table = QStringLiteral("users");
        f1.column = QStringLiteral("email");
        f1.kind = ComplianceFindingKind::Email;
        f1.risk = ComplianceRiskLevel::High;
        f1.matchedRows = 10;
        f1.maskedSamples = QStringList{QStringLiteral("a***@example.com")};
        f1.remediationSql = QStringLiteral("UPDATE users SET email = 'redacted'");
        rep1.findings.append(f1);
        recordComplianceScanReport(storePath, QStringLiteral("pg-1"), rep1);

        // Second scan for same (profile, db, schema) replaces first report.
        ComplianceScanReport rep2 = rep1;
        rep2.generatedAtIso = QStringLiteral("2026-12-31T02:00:00Z");
        rep2.findings[0].matchedRows = 25;
        recordComplianceScanReport(storePath, QStringLiteral("pg-1"), rep2);

        const auto loaded = loadLatestComplianceReports(storePath);
        QCOMPARE(int(loaded.size()), 1);
        QCOMPARE(loaded.at(0).first, QStringLiteral("pg-1"));
        QCOMPARE(int(loaded.at(0).second.findings.size()), 1);
        const ComplianceFinding &lf = loaded.at(0).second.findings.at(0);
        QCOMPARE(lf.matchedRows, qint64(25));
        QCOMPARE(lf.kind, ComplianceFindingKind::Email);
        QCOMPARE(lf.risk, ComplianceRiskLevel::High);
        QVERIFY(lf.maskedSamples.isEmpty());
        QVERIFY(lf.remediationSql.isEmpty());
    }
};

QTEST_GUILESS_MAIN(PiiComplianceScannerTest)
#include "pii_compliance_scanner_test.moc"
