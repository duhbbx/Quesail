#include "quesail/pii_masking.hpp"

#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

class PiiMaskingTest final : public QObject {
    Q_OBJECT

private slots:
    void defaultConfigRulesAndExamples() {
        const PiiMaskingConfig cfg = defaultPiiMaskingConfig();
        QVERIFY(cfg.enabled);
        QCOMPARE(cfg.rules.size(), 5);

        QCOMPARE(maskStringValue(QStringLiteral("13812345678"), PiiRuleKind::MobilePhone, 3, 4),
                 QStringLiteral("138****5678"));
        QCOMPARE(maskStringValue(QStringLiteral("13800138000"), PiiRuleKind::MobilePhone, 3, 4),
                 QStringLiteral("138****8000"));
        QCOMPARE(maskStringValue(QStringLiteral("110101199001011234"), PiiRuleKind::IdCard, 4, 4),
                 QStringLiteral("1101**********1234"));
        QCOMPARE(maskStringValue(QStringLiteral("alice@example.com"), PiiRuleKind::Email, 1, 0),
                 QStringLiteral("a***@example.com"));
        QCOMPARE(maskStringValue(QStringLiteral("6222021234561234"), PiiRuleKind::BankCard, 4, 4),
                 QStringLiteral("6222 **** **** 1234"));
        QCOMPARE(maskStringValue(QStringLiteral("6222 0212 3456 1234"), PiiRuleKind::BankCard, 4, 4),
                 QStringLiteral("6222 **** **** 1234"));
        QCOMPARE(maskStringValue(QStringLiteral("sk-secret1234567890"), PiiRuleKind::SecretToken),
                 QStringLiteral("[已脱敏]"));
    }

    void maskCellValueEdgeCasesAndKinds() {
        const PiiMaskingConfig cfg = defaultPiiMaskingConfig();

        // NULL and empty values stay untouched.
        bool masked = true;
        QVariant nullOut = maskCellValue(QStringLiteral("phone"), QVariant(), cfg, &masked);
        QVERIFY(nullOut.isNull());
        QVERIFY(!masked);

        QVariant emptyOut = maskCellValue(QStringLiteral("phone"), QStringLiteral(""), cfg, &masked);
        QCOMPARE(emptyOut.toString(), QString());
        QVERIFY(!masked);

        QVariant blankOut = maskCellValue(QStringLiteral("phone"), QStringLiteral("   "), cfg, &masked);
        QCOMPARE(blankOut.toString(), QStringLiteral("   "));
        QVERIFY(!masked);

        // Very short strings never return unmasked.
        for (const QString &shortVal : {QStringLiteral("1"), QStringLiteral("12"), QStringLiteral("123"),
                                        QStringLiteral("1234"), QStringLiteral("12345")}) {
            const QVariant out = maskCellValue(QStringLiteral("phone"), shortVal, cfg, &masked);
            QVERIFY(masked);
            QVERIFY(out.toString() != shortVal);
            QVERIFY(out.toString().contains(QLatin1Char('*')));
        }
        QCOMPARE(maskCellValue(QStringLiteral("email"), QStringLiteral("a@b.com"), cfg, &masked).toString(),
                 QStringLiteral("***@b.com"));
        QVERIFY(masked);

        // Built-in rule matching (case-insensitive & numeric cells).
        QCOMPARE(maskCellValue(QStringLiteral("USER_MOBILE"), QVariant(qlonglong(13800138000LL)), cfg, &masked).toString(),
                 QStringLiteral("138****8000"));
        QVERIFY(masked);

        QCOMPARE(maskCellValue(QStringLiteral("id_card"), QStringLiteral("110101199001011234"), cfg, &masked).toString(),
                 QStringLiteral("1101**********1234"));
        QVERIFY(masked);

        QCOMPARE(maskCellValue(QStringLiteral("contact_email"), QStringLiteral("alice@example.com"), cfg, &masked).toString(),
                 QStringLiteral("a***@example.com"));
        QVERIFY(masked);

        QCOMPARE(maskCellValue(QStringLiteral("bank_card"), QStringLiteral("6222021234561234"), cfg, &masked).toString(),
                 QStringLiteral("6222 **** **** 1234"));
        QVERIFY(masked);

        QCOMPARE(maskCellValue(QStringLiteral("api_key"), QStringLiteral("my-live-key"), cfg, &masked).toString(),
                 QStringLiteral("[已脱敏]"));
        QVERIFY(masked);

        // Non-PII columns and false-positive guards (user_id, hotel_name, boolean).
        QCOMPARE(maskCellValue(QStringLiteral("user_id"), QVariant(10001), cfg, &masked).toInt(), 10001);
        QVERIFY(!masked);
        QCOMPARE(maskCellValue(QStringLiteral("hotel_name"), QStringLiteral("Grand Hotel"), cfg, &masked).toString(),
                 QStringLiteral("Grand Hotel"));
        QVERIFY(!masked);
        QCOMPARE(maskCellValue(QStringLiteral("has_password"), QVariant(true), cfg, &masked).toBool(), true);
        QVERIFY(!masked);

        // CustomRegex: column + value regex, column-only, and value-only.
        PiiMaskingConfig customCfg;
        customCfg.enabled = true;
        customCfg.rules = {
            {
                QStringLiteral("custom-emp"),
                QStringLiteral("员工编号"),
                PiiRuleKind::CustomRegex,
                QStringLiteral("remark"),
                QStringLiteral("EMP-\\d{6}"),
                4,
                1,
                QLatin1Char('#'),
                true,
            },
            {
                QStringLiteral("custom-col-only"),
                QStringLiteral("内部编码"),
                PiiRuleKind::CustomRegex,
                QStringLiteral("internal_code"),
                QString(),
                2,
                2,
                QLatin1Char('*'),
                true,
            },
            {
                QStringLiteral("custom-val-only"),
                QStringLiteral("VIP编号"),
                PiiRuleKind::CustomRegex,
                QString(),
                QStringLiteral("VIP-\\d{6}"),
                4,
                2,
                QLatin1Char('*'),
                true,
            },
        };

        QCOMPARE(maskCellValue(QStringLiteral("remark"), QStringLiteral("工号 EMP-123456 入职"), customCfg, &masked).toString(),
                 QStringLiteral("工号 EMP-#####6 入职"));
        QVERIFY(masked);

        QCOMPARE(maskCellValue(QStringLiteral("remark"), QStringLiteral("普通备注"), customCfg, &masked).toString(),
                 QStringLiteral("普通备注"));
        QVERIFY(!masked);

        QCOMPARE(maskCellValue(QStringLiteral("internal_code"), QStringLiteral("AB1234CD"), customCfg, &masked).toString(),
                 QStringLiteral("AB****CD"));
        QVERIFY(masked);

        QCOMPARE(maskCellValue(QStringLiteral("any_col"), QStringLiteral("会员 VIP-987654"), customCfg, &masked).toString(),
                 QStringLiteral("会员 VIP-****54"));
        QVERIFY(masked);

        // Master switch off disables masking.
        PiiMaskingConfig disabledCfg = cfg;
        disabledCfg.enabled = false;
        QCOMPARE(maskCellValue(QStringLiteral("phone"), QStringLiteral("13800138000"), disabledCfg, &masked).toString(),
                 QStringLiteral("13800138000"));
        QVERIFY(!masked);
    }

    void maskQueryResultPreservesColumnsAndMetadata() {
        const PiiMaskingConfig cfg = defaultPiiMaskingConfig();

        QueryResult input;
        input.columns = {
            QStringLiteral("id"),
            QStringLiteral("user_name"),
            QStringLiteral("phone"),
            QStringLiteral("email"),
            QStringLiteral("id_card"),
            QStringLiteral("bank_card"),
            QStringLiteral("secret_token"),
            QStringLiteral("age"),
        };
        input.columnTypes = {
            QStringLiteral("BIGINT"),
            QStringLiteral("VARCHAR"),
            QStringLiteral("VARCHAR"),
            QStringLiteral("VARCHAR"),
            QStringLiteral("VARCHAR"),
            QStringLiteral("VARCHAR"),
            QStringLiteral("VARCHAR"),
            QStringLiteral("INT"),
        };
        input.truncated = true;
        input.error = QStringLiteral("row limit reached");
        input.affectedRows = 42;
        input.elapsedMs = 19;
        input.cachedBytes = 2048;
        input.rows = {
            {QVariant(1), QStringLiteral("张三"), QStringLiteral("13812345678"), QStringLiteral("alice@example.com"),
             QStringLiteral("110101199001011234"), QStringLiteral("6222021234561234"), QStringLiteral("sk-1234567890abcdef"),
             QVariant(28)},
            {QVariant(2), QStringLiteral("李四"), QVariant(), QStringLiteral(""),
             QStringLiteral("11010119900101999X"), QVariant(), QStringLiteral("tok"), QVariant(31)},
        };

        QueryResult sub;
        sub.columns = {QStringLiteral("mobile"), QStringLiteral("note")};
        sub.rows = {{QStringLiteral("13900139000"), QStringLiteral("ok")}};
        input.moreResults.push_back(sub);

        const QueryResult out = maskQueryResult(input, cfg);

        QCOMPARE(out.columns, input.columns);
        QCOMPARE(out.columnTypes, input.columnTypes);
        QCOMPARE(out.truncated, true);
        QCOMPARE(out.error, QStringLiteral("row limit reached"));
        QCOMPARE(out.affectedRows, qint64(42));
        QCOMPARE(out.elapsedMs, qint64(19));
        QCOMPARE(out.cachedBytes, qint64(2048));
        QCOMPARE(out.rows.size(), 2);

        // Non-PII columns preserved with original types.
        QCOMPARE(out.rows[0][0].toInt(), 1);
        QCOMPARE(out.rows[0][1].toString(), QStringLiteral("张三"));
        QCOMPARE(out.rows[0][7].toInt(), 28);

        // PII columns masked.
        QCOMPARE(out.rows[0][2].toString(), QStringLiteral("138****5678"));
        QCOMPARE(out.rows[0][3].toString(), QStringLiteral("a***@example.com"));
        QCOMPARE(out.rows[0][4].toString(), QStringLiteral("1101**********1234"));
        QCOMPARE(out.rows[0][5].toString(), QStringLiteral("6222 **** **** 1234"));
        QCOMPARE(out.rows[0][6].toString(), QStringLiteral("[已脱敏]"));

        // Row 2 NULL & empty preserved, non-empty masked.
        QVERIFY(out.rows[1][2].isNull());
        QCOMPARE(out.rows[1][3].toString(), QString());
        QCOMPARE(out.rows[1][4].toString(), QStringLiteral("1101**********999X"));
        QVERIFY(out.rows[1][5].isNull());
        QCOMPARE(out.rows[1][6].toString(), QStringLiteral("[已脱敏]"));

        // Nested moreResults masked as well.
        QCOMPARE(out.moreResults.size(), 1);
        QCOMPARE(out.moreResults[0].rows[0][0].toString(), QStringLiteral("139****9000"));
        QCOMPARE(out.moreResults[0].rows[0][1].toString(), QStringLiteral("ok"));
    }

    void maskSqlOrTextForAiRedactsAndBoundsUtf8() {
        const PiiMaskingConfig cfg = defaultPiiMaskingConfig();

        const QString sql = QStringLiteral(
            "SELECT id, name FROM users "
            "WHERE mobile = '13800138000' "
            "AND email = 'alice@example.com' "
            "AND id_card = '110101199001011234' "
            "AND card = '6222021234561234' "
            "AND token = 'sk-proj-1234567890abcdef' "
            "AND gh = 'ghp_1234567890abcdefghij'; "
            "ALTER USER alice IDENTIFIED BY 'SuperSecret123';");

        const QString masked = maskSqlOrTextForAi(sql, cfg);
        QVERIFY(masked.contains(QStringLiteral("SELECT id, name FROM users")));
        QVERIFY(masked.contains(QStringLiteral("138****8000")));
        QVERIFY(masked.contains(QStringLiteral("a***@example.com")));
        QVERIFY(masked.contains(QStringLiteral("1101**********1234")));
        QVERIFY(masked.contains(QStringLiteral("6222 **** **** 1234")));
        QVERIFY(!masked.contains(QStringLiteral("13800138000")));
        QVERIFY(!masked.contains(QStringLiteral("alice@example.com")));
        QVERIFY(!masked.contains(QStringLiteral("110101199001011234")));
        QVERIFY(!masked.contains(QStringLiteral("6222021234561234")));
        QVERIFY(!masked.contains(QStringLiteral("sk-proj-1234567890abcdef")));
        QVERIFY(!masked.contains(QStringLiteral("ghp_1234567890abcdefghij")));
        QVERIFY(!masked.contains(QStringLiteral("SuperSecret123")));
        QVERIFY(masked.contains(QStringLiteral("[已脱敏]")));

        // Clean UTF-8 truncation bounds.
        QCOMPARE(maskSqlOrTextForAi(sql, cfg, 0), QString());

        const QString multiByte = QStringLiteral("脱敏测试前缀手机13800138000脱敏测试后缀");
        const QString bounded = maskSqlOrTextForAi(multiByte, cfg, 25);
        QVERIFY(bounded.toUtf8().size() <= 25);
        QVERIFY(!bounded.contains(QChar(QChar::ReplacementCharacter)));

        // Disabled config bounds output without masking literals.
        PiiMaskingConfig disabled = cfg;
        disabled.enabled = false;
        const QString unmasked = maskSqlOrTextForAi(QStringLiteral("WHERE mobile='13800138000'"), disabled, 64);
        QVERIFY(unmasked.contains(QStringLiteral("13800138000")));
    }

    void jsonRoundTripAndFilePersistence() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        PiiMaskingConfig cfg = defaultPiiMaskingConfig();
        cfg.enabled = false;
        cfg.rules[0].enabled = false;
        cfg.rules.push_back({
            QStringLiteral("custom-1"),
            QStringLiteral("内部密钥"),
            PiiRuleKind::CustomRegex,
            QStringLiteral("internal_key"),
            QStringLiteral("KEY-[A-Z0-9]{8}"),
            4,
            2,
            QLatin1Char('#'),
            true,
        });

        const QJsonObject json = piiMaskingConfigToJson(cfg);
        const PiiMaskingConfig fromJson = piiMaskingConfigFromJson(json);
        QCOMPARE(fromJson, cfg);

        const QString nestedPath = dir.path() + QStringLiteral("/nested/pii_masking.json");
        QString err;
        QVERIFY(savePiiMaskingConfig(nestedPath, cfg, &err));
        QVERIFY(err.isEmpty());

        PiiMaskingConfig loaded;
        QVERIFY(loadPiiMaskingConfig(nestedPath, loaded, &err));
        QCOMPARE(loaded, cfg);

        // Missing file returns false with error message.
        QString missingErr;
        QVERIFY(!loadPiiMaskingConfig(dir.path() + QStringLiteral("/missing.json"), loaded, &missingErr));
        QVERIFY(!missingErr.isEmpty());

        // Corrupt JSON returns false with error message.
        const QString corruptPath = dir.path() + QStringLiteral("/corrupt.json");
        QFile corrupt(corruptPath);
        QVERIFY(corrupt.open(QIODevice::WriteOnly));
        corrupt.write("{invalid json");
        corrupt.close();

        QString corruptErr;
        QVERIFY(!loadPiiMaskingConfig(corruptPath, loaded, &corruptErr));
        QVERIFY(!corruptErr.isEmpty());
    }
};

QTEST_GUILESS_MAIN(PiiMaskingTest)
#include "pii_masking_test.moc"
