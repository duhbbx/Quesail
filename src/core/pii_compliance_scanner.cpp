// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/pii_compliance_scanner.hpp"

#include "quesail/catalog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "quesail/pii_masking.hpp"

#include <QDate>
#include <QDateTime>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaType>
#include <QRegularExpression>

#include <algorithm>
#include <utility>

namespace quesail {
namespace {

constexpr int kMinSampleRows = 1;
constexpr int kMaxSampleRows = 5000;
constexpr int kMinTables = 1;
constexpr int kMaxTables = 1000;
constexpr int kMinCellBytes = 64;
constexpr int kMaxCellBytes = 65536;
constexpr int kMaxMaskedSamplesPerFinding = 3;
constexpr qint64 kScanQueryMaxBytes = 16 * 1024 * 1024;

struct TableRef {
    QString schema;
    QString table;
};

struct FindingKey {
    QString schema;
    QString table;
    QString column;
    int kind = 0;

    bool operator==(const FindingKey &other) const {
        return kind == other.kind && schema == other.schema &&
               table == other.table && column == other.column;
    }
};

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
size_t qHash(const FindingKey &k, size_t seed = 0) noexcept {
    seed = ::qHash(k.schema, seed);
    seed = ::qHash(k.table, seed);
    seed = ::qHash(k.column, seed);
    seed = ::qHash(k.kind, seed);
    return seed;
}
#else
uint qHash(const FindingKey &k, uint seed = 0) noexcept {
    seed = ::qHash(k.schema, seed);
    seed = ::qHash(k.table, seed);
    seed = ::qHash(k.column, seed);
    seed = ::qHash(k.kind, seed);
    return seed;
}
#endif

const QRegularExpression &mobilePhoneRegex() {
    static const QRegularExpression re(QStringLiteral("(?<!\\d)1[3-9]\\d{9}(?!\\d)"));
    return re;
}

const QRegularExpression &idCardCandidateRegex() {
    static const QRegularExpression re(
        QStringLiteral("(?<![0-9])[1-9]\\d{5}(?:19|20)\\d{2}(?:0[1-9]|1[0-2])(?:0[1-9]|[12]\\d|3[01])\\d{3}[\\dXx](?![0-9A-Za-z])"));
    return re;
}

const QRegularExpression &bankCardCandidateRegex() {
    static const QRegularExpression re(
        QStringLiteral("(?<![0-9])(?:[345]\\d{12,18}|62\\d{11,17}|(?:[345]\\d{3}|62\\d{2})[ -]\\d{4}[ -]\\d{4}[ -]\\d{1,4}(?:[ -]\\d{1,3})?)(?![0-9])"));
    return re;
}

const QRegularExpression &emailRegex() {
    static const QRegularExpression re(
        QStringLiteral("[A-Za-z0-9._%+\\-]+@([A-Za-z0-9.\\-]+\\.[A-Za-z]{2,}|localhost)"));
    return re;
}

const QRegularExpression &jwtRegex() {
    static const QRegularExpression re(
        QStringLiteral("eyJ[A-Za-z0-9_-]{8,}\\.eyJ[A-Za-z0-9_-]{8,}\\.[A-Za-z0-9_-]{8,}"));
    return re;
}

const QRegularExpression &privateKeyRegex() {
    static const QRegularExpression re(
        QStringLiteral("-----BEGIN (?:RSA |EC |DSA |OPENSSH |ENCRYPTED )?PRIVATE KEY-----"));
    return re;
}

const QRegularExpression &cloudApiKeyRegex() {
    static const QRegularExpression re(
        QStringLiteral("(?:AKIA[0-9A-Z]{16}|LTAI[0-9A-Za-z]{16,24}|gh[pousr]_[0-9A-Za-z]{20,}|"
                       "sk-(?:live_|proj-)?[0-9A-Za-z_-]{20,}|xox[baprs]-[0-9A-Za-z-]{10,})"));
    return re;
}

const QRegularExpression &secretColumnNameRegex() {
    static const QRegularExpression re(
        QStringLiteral("(?:password|passwd|secret|api_?key|access_?token|private_?key|pwd)"),
        QRegularExpression::CaseInsensitiveOption);
    return re;
}

const QRegularExpression &sha256HexRegex() {
    static const QRegularExpression re(QStringLiteral("^[0-9a-fA-F]{64}$"));
    return re;
}

bool isPlaceholderEmailDomain(const QString &domainLower) {
    static const QStringList kPlaceholders = QStringList{
        QStringLiteral("example.com"),
        QStringLiteral("example.org"),
        QStringLiteral("masked.local"),
        QStringLiteral("test.local"),
        QStringLiteral("localhost")
    };
    for (const QString &d : kPlaceholders) {
        if (domainLower == d || domainLower.endsWith(QLatin1Char('.') + d))
            return true;
    }
    return false;
}

bool isPasswordHashValue(const QString &trimmed) {
    if (trimmed.startsWith(QStringLiteral("$2a$")) ||
        trimmed.startsWith(QStringLiteral("$2b$")) ||
        trimmed.startsWith(QStringLiteral("$2y$")) ||
        trimmed.startsWith(QStringLiteral("$argon2"), Qt::CaseInsensitive) ||
        trimmed.startsWith(QStringLiteral("pbkdf2:"), Qt::CaseInsensitive) ||
        trimmed.startsWith(QStringLiteral("scrypt:"), Qt::CaseInsensitive) ||
        trimmed.startsWith(QStringLiteral("$6$")) ||
        trimmed.startsWith(QStringLiteral("$5$"))) {
        return true;
    }
    return sha256HexRegex().match(trimmed).hasMatch();
}

bool isAlreadyMaskedPlaceholder(const QString &trimmed) {
    if (trimmed.isEmpty())
        return true;
    if (trimmed == QStringLiteral("[已脱敏]") ||
        trimmed.startsWith(QStringLiteral("[REDACTED")) ||
        trimmed == QStringLiteral("[MASKED]")) {
        return true;
    }
    bool allStars = true;
    for (int i = 0; i < trimmed.size(); ++i) {
        if (trimmed.at(i) != QLatin1Char('*')) {
            allStars = false;
            break;
        }
    }
    return allStars;
}

QString truncateUtf8Safe(const QString &text, int maxBytes) {
    if (maxBytes <= 0 || text.isEmpty())
        return {};
    const QByteArray utf8 = text.toUtf8();
    if (utf8.size() <= maxBytes)
        return text;
    int cut = maxBytes;
    while (cut > 0 && (static_cast<unsigned char>(utf8.at(cut)) & 0xC0) == 0x80)
        --cut;
    return QString::fromUtf8(utf8.constData(), cut);
}

QString escapeSqlLiteral(const QString &value) {
    QString out = value;
    out.replace(QLatin1Char('\''), QStringLiteral("''"));
    return out;
}

QString variantToScanText(const QVariant &value, bool *skip) {
    if (skip)
        *skip = false;
    if (!value.isValid() || value.isNull()) {
        if (skip)
            *skip = true;
        return {};
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const int typeId = value.typeId();
#else
    const int typeId = value.userType();
#endif
    if (typeId == QMetaType::Bool) {
        if (skip)
            *skip = true;
        return {};
    }
    if (typeId == QMetaType::QByteArray)
        return QString::fromUtf8(value.toByteArray());
    return value.toString();
}

void addUniqueKind(QVector<ComplianceFindingKind> &out, ComplianceFindingKind kind) {
    if (!out.contains(kind))
        out.push_back(kind);
}

QVector<TableRef> listCandidateTables(Database &db,
                                      const ConnectionProfile &profile,
                                      const QString &schemaFilter,
                                      int maxTables,
                                      const Cancellation &cancel,
                                      QStringList &warnings) {
    QVector<TableRef> tables;
    const DatabaseKind kind = profile.driver;
    const QueryLimits metaLimits = QueryLimits::forMetadata(maxTables);
    const QString trimmedSchema = schemaFilter.trimmed();

    auto appendFromQuery = [&](const QString &sql, bool twoCols) -> bool {
        const QueryResult res = db.execute(sql, metaLimits, cancel);
        if (!res.error.isEmpty()) {
            warnings.push_back(
                quesail::trText(QStringLiteral("表清单查询回退至通用驱动接口：%1"))
                    .arg(res.error.left(180)));
            return false;
        }
        for (const auto &row : res.rows) {
            if (int(tables.size()) >= maxTables)
                break;
            if (twoCols && int(row.size()) >= 2) {
                const QString sch = row.at(0).toString().trimmed();
                const QString tbl = row.at(1).toString().trimmed();
                if (!tbl.isEmpty())
                    tables.push_back(TableRef{sch, tbl});
            } else if (!row.isEmpty()) {
                const QString tbl = row.at(0).toString().trimmed();
                if (!tbl.isEmpty())
                    tables.push_back(TableRef{trimmedSchema, tbl});
            }
        }
        return true;
    };

    bool listed = false;
    if (kind == DatabaseKind::SQLite) {
        listed = appendFromQuery(
            QStringLiteral("SELECT name FROM sqlite_master "
                           "WHERE type = 'table' AND name NOT LIKE 'sqlite_%' "
                           "ORDER BY name"),
            false);
    } else if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::DuckDb) {
        QString sql = QStringLiteral(
            "SELECT table_schema, table_name FROM information_schema.tables "
            "WHERE table_type = 'BASE TABLE' "
            "AND table_schema NOT IN ('pg_catalog', 'information_schema')");
        if (!trimmedSchema.isEmpty()) {
            sql += QStringLiteral(" AND table_schema = '%1'")
                       .arg(escapeSqlLiteral(trimmedSchema));
        }
        sql += QStringLiteral(" ORDER BY table_schema, table_name");
        listed = appendFromQuery(sql, true);
    } else if (isMySqlFamily(kind) || isAnalyticalMySql(kind)) {
        const QString targetSchema = trimmedSchema.isEmpty() ? profile.database.trimmed() : trimmedSchema;
        QString sql;
        if (!targetSchema.isEmpty()) {
            sql = QStringLiteral(
                      "SELECT table_schema, table_name FROM information_schema.tables "
                      "WHERE table_type = 'BASE TABLE' AND table_schema = '%1' "
                      "ORDER BY table_schema, table_name")
                      .arg(escapeSqlLiteral(targetSchema));
        } else {
            sql = QStringLiteral(
                "SELECT table_schema, table_name FROM information_schema.tables "
                "WHERE table_type = 'BASE TABLE' AND table_schema = DATABASE() "
                "ORDER BY table_schema, table_name");
        }
        listed = appendFromQuery(sql, true);
    } else if (kind == DatabaseKind::SQLServer) {
        QString sql = QStringLiteral(
            "SELECT s.name, t.name FROM sys.tables t "
            "JOIN sys.schemas s ON s.schema_id = t.schema_id "
            "WHERE t.is_ms_shipped = 0");
        if (!trimmedSchema.isEmpty()) {
            sql += QStringLiteral(" AND s.name = '%1'")
                       .arg(escapeSqlLiteral(trimmedSchema));
        }
        sql += QStringLiteral(" ORDER BY s.name, t.name");
        listed = appendFromQuery(sql, true);
    } else if (usesOracleSql(kind) || kind == DatabaseKind::Dameng) {
        if (!trimmedSchema.isEmpty()) {
            const QString sql = QStringLiteral(
                                    "SELECT owner, table_name FROM all_tables "
                                    "WHERE owner = '%1' ORDER BY table_name")
                                    .arg(escapeSqlLiteral(trimmedSchema.toUpper()));
            listed = appendFromQuery(sql, true);
        } else {
            listed = appendFromQuery(
                QStringLiteral("SELECT table_name FROM user_tables ORDER BY table_name"),
                false);
        }
    }

    if (!listed) {
        const QStringList fallbackTables = db.tables();
        for (const QString &name : fallbackTables) {
            if (int(tables.size()) >= maxTables)
                break;
            const QString cleaned = name.trimmed();
            if (cleaned.isEmpty())
                continue;
            const int dot = cleaned.indexOf(QLatin1Char('.'));
            if (dot > 0 && dot < cleaned.size() - 1) {
                tables.push_back(TableRef{cleaned.left(dot), cleaned.mid(dot + 1)});
            } else {
                tables.push_back(TableRef{trimmedSchema, cleaned});
            }
        }
    }

    return tables;
}

QString formatQualifiedTable(DatabaseKind kind, const QString &schema, const QString &table) {
    const QString quotedTable = quoteIdentifier(table, kind);
    if (schema.trimmed().isEmpty())
        return quotedTable;
    return quoteIdentifier(schema.trimmed(), kind) + QLatin1Char('.') + quotedTable;
}

QString buildSampleSelectSql(DatabaseKind kind,
                             const QString &schema,
                             const QString &table,
                             int limitRows) {
    const int n = qBound(kMinSampleRows, limitRows, kMaxSampleRows);
    const QString qualified = formatQualifiedTable(kind, schema, table);
    if (kind == DatabaseKind::SQLServer)
        return QStringLiteral("SELECT TOP (%1) * FROM %2").arg(n).arg(qualified);
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng)
        return QStringLiteral("SELECT * FROM %1 WHERE ROWNUM <= %2").arg(qualified).arg(n);
    return QStringLiteral("SELECT * FROM %1 LIMIT %2").arg(qualified).arg(n);
}

QString dialectMaskingExpression(DatabaseKind kind,
                                 const QString &col,
                                 ComplianceFindingKind findingKind) {
    const bool isSqlServer = (kind == DatabaseKind::SQLServer);
    const bool isOracle = usesOracleSql(kind) || kind == DatabaseKind::Dameng;
    const bool isMySql = isMySqlFamily(kind) || isAnalyticalMySql(kind);

    switch (findingKind) {
    case ComplianceFindingKind::ChinaMobilePhone:
        if (isSqlServer) {
            return QStringLiteral(
                       "CASE WHEN LEN(CAST(%1 AS NVARCHAR(64))) >= 7 "
                       "THEN LEFT(CAST(%1 AS NVARCHAR(64)), 3) + '****' + RIGHT(CAST(%1 AS NVARCHAR(64)), 4) "
                       "ELSE '[REDACTED]' END")
                .arg(col);
        }
        if (isMySql) {
            return QStringLiteral(
                       "CASE WHEN CHAR_LENGTH(%1) >= 7 "
                       "THEN CONCAT(LEFT(%1, 3), '****', RIGHT(%1, 4)) "
                       "ELSE '[REDACTED]' END")
                .arg(col);
        }
        if (isOracle) {
            return QStringLiteral(
                       "CASE WHEN LENGTH(%1) >= 7 "
                       "THEN SUBSTR(%1, 1, 3) || '****' || SUBSTR(%1, -4) "
                       "ELSE '[REDACTED]' END")
                .arg(col);
        }
        // PostgreSQL / SQLite
        return QStringLiteral(
                   "CASE WHEN LENGTH(%1) >= 7 "
                   "THEN SUBSTR(%1, 1, 3) || '****' || SUBSTR(%1, LENGTH(%1) - 3, 4) "
                   "ELSE '[REDACTED]' END")
            .arg(col);

    case ComplianceFindingKind::ChinaIdCard:
        if (isSqlServer) {
            return QStringLiteral(
                       "CASE WHEN LEN(CAST(%1 AS NVARCHAR(64))) >= 10 "
                       "THEN LEFT(CAST(%1 AS NVARCHAR(64)), 4) + '**********' + RIGHT(CAST(%1 AS NVARCHAR(64)), 4) "
                       "ELSE '[REDACTED]' END")
                .arg(col);
        }
        if (isMySql) {
            return QStringLiteral(
                       "CASE WHEN CHAR_LENGTH(%1) >= 10 "
                       "THEN CONCAT(LEFT(%1, 4), '**********', RIGHT(%1, 4)) "
                       "ELSE '[REDACTED]' END")
                .arg(col);
        }
        if (isOracle) {
            return QStringLiteral(
                       "CASE WHEN LENGTH(%1) >= 10 "
                       "THEN SUBSTR(%1, 1, 4) || '**********' || SUBSTR(%1, -4) "
                       "ELSE '[REDACTED]' END")
                .arg(col);
        }
        return QStringLiteral(
                   "CASE WHEN LENGTH(%1) >= 10 "
                   "THEN SUBSTR(%1, 1, 4) || '**********' || SUBSTR(%1, LENGTH(%1) - 3, 4) "
                   "ELSE '[REDACTED]' END")
            .arg(col);

    case ComplianceFindingKind::BankCard:
        if (isSqlServer) {
            return QStringLiteral(
                       "CASE WHEN LEN(CAST(%1 AS NVARCHAR(64))) >= 10 "
                       "THEN LEFT(CAST(%1 AS NVARCHAR(64)), 4) + ' **** **** ' + RIGHT(CAST(%1 AS NVARCHAR(64)), 4) "
                       "ELSE '[REDACTED]' END")
                .arg(col);
        }
        if (isMySql) {
            return QStringLiteral(
                       "CASE WHEN CHAR_LENGTH(%1) >= 10 "
                       "THEN CONCAT(LEFT(%1, 4), ' **** **** ', RIGHT(%1, 4)) "
                       "ELSE '[REDACTED]' END")
                .arg(col);
        }
        if (isOracle) {
            return QStringLiteral(
                       "CASE WHEN LENGTH(%1) >= 10 "
                       "THEN SUBSTR(%1, 1, 4) || ' **** **** ' || SUBSTR(%1, -4) "
                       "ELSE '[REDACTED]' END")
                .arg(col);
        }
        return QStringLiteral(
                   "CASE WHEN LENGTH(%1) >= 10 "
                   "THEN SUBSTR(%1, 1, 4) || ' **** **** ' || SUBSTR(%1, LENGTH(%1) - 3, 4) "
                   "ELSE '[REDACTED]' END")
            .arg(col);

    case ComplianceFindingKind::Email:
        if (isSqlServer) {
            return QStringLiteral("'masked_' + LEFT(CONVERT(VARCHAR(64), HASHBYTES('SHA2_256', CAST(%1 AS NVARCHAR(256))), 2), 8) + '@masked.local'")
                .arg(col);
        }
        if (isMySql) {
            return QStringLiteral("CONCAT('masked_', SUBSTRING(SHA2(%1, 256), 1, 8), '@masked.local')")
                .arg(col);
        }
        if (isOracle) {
            return QStringLiteral("'masked_' || SUBSTR(RAWTOHEX(STANDARD_HASH(%1, 'SHA256')), 1, 8) || '@masked.local'")
                .arg(col);
        }
        if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::DuckDb) {
            return QStringLiteral("'masked_' || SUBSTR(MD5(%1::text), 1, 8) || '@masked.local'")
                .arg(col);
        }
        // SQLite
        return QStringLiteral("'masked_' || LOWER(HEX(SUBSTR(CAST(%1 AS BLOB), 1, 4))) || '@masked.local'")
            .arg(col);

    case ComplianceFindingKind::JwtToken:
    case ComplianceFindingKind::PrivateKey:
    case ComplianceFindingKind::CloudApiKey:
    case ComplianceFindingKind::PlaintextCredential:
        return QStringLiteral("'[REDACTED]'");

    case ComplianceFindingKind::CustomRegex:
        break;
    }
    return QStringLiteral("'[MASKED]'");
}

QString transactionBeginStatement(DatabaseKind kind) {
    if (kind == DatabaseKind::SQLServer)
        return QStringLiteral("BEGIN TRANSACTION;");
    if (isMySqlFamily(kind) || isAnalyticalMySql(kind))
        return QStringLiteral("START TRANSACTION;");
    if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::DuckDb)
        return QStringLiteral("BEGIN;");
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng)
        return QStringLiteral("-- Oracle / Dameng implicit transaction");
    return QStringLiteral("BEGIN TRANSACTION;");
}

QString transactionCommitStatement(DatabaseKind kind) {
    if (kind == DatabaseKind::SQLServer)
        return QStringLiteral("COMMIT TRANSACTION;");
    return QStringLiteral("COMMIT;");
}

QString extractFirstMatchForRedaction(const QString &raw, ComplianceFindingKind kind) {
    switch (kind) {
    case ComplianceFindingKind::ChinaMobilePhone: {
        const QRegularExpressionMatch m = mobilePhoneRegex().match(raw);
        return m.hasMatch() ? m.captured(0) : QString();
    }
    case ComplianceFindingKind::ChinaIdCard: {
        QRegularExpressionMatchIterator it = idCardCandidateRegex().globalMatch(raw);
        while (it.hasNext()) {
            const QString candidate = it.next().captured(0);
            if (isValidChinaIdCardChecksum(candidate))
                return candidate;
        }
        return {};
    }
    case ComplianceFindingKind::BankCard: {
        QRegularExpressionMatchIterator it = bankCardCandidateRegex().globalMatch(raw);
        while (it.hasNext()) {
            const QString candidate = it.next().captured(0);
            if (isValidLuhnBankCard(candidate))
                return candidate;
        }
        return {};
    }
    case ComplianceFindingKind::Email: {
        const QRegularExpressionMatch m = emailRegex().match(raw);
        return m.hasMatch() ? m.captured(0) : QString();
    }
    case ComplianceFindingKind::JwtToken:
    case ComplianceFindingKind::PrivateKey:
    case ComplianceFindingKind::CloudApiKey:
    case ComplianceFindingKind::PlaintextCredential:
    case ComplianceFindingKind::CustomRegex:
        break;
    }
    return {};
}

QString markdownEscapeCell(QString s) {
    s.replace(QLatin1Char('|'), QStringLiteral("\\|"));
    s.replace(QLatin1Char('\n'), QStringLiteral(" "));
    s.replace(QLatin1Char('\r'), QString());
    return s;
}

int riskSortWeight(ComplianceRiskLevel risk) {
    switch (risk) {
    case ComplianceRiskLevel::Critical: return 4;
    case ComplianceRiskLevel::High: return 3;
    case ComplianceRiskLevel::Medium: return 2;
    case ComplianceRiskLevel::Low: return 1;
    }
    return 0;
}

} // namespace

QString complianceFindingKindKey(ComplianceFindingKind kind) {
    switch (kind) {
    case ComplianceFindingKind::ChinaMobilePhone: return QStringLiteral("china_mobile_phone");
    case ComplianceFindingKind::ChinaIdCard: return QStringLiteral("china_id_card");
    case ComplianceFindingKind::BankCard: return QStringLiteral("bank_card");
    case ComplianceFindingKind::Email: return QStringLiteral("email");
    case ComplianceFindingKind::JwtToken: return QStringLiteral("jwt_token");
    case ComplianceFindingKind::PrivateKey: return QStringLiteral("private_key");
    case ComplianceFindingKind::CloudApiKey: return QStringLiteral("cloud_api_key");
    case ComplianceFindingKind::PlaintextCredential: return QStringLiteral("plaintext_credential");
    case ComplianceFindingKind::CustomRegex: break;
    }
    return QStringLiteral("custom_regex");
}

QString complianceFindingKindLabel(ComplianceFindingKind kind) {
    switch (kind) {
    case ComplianceFindingKind::ChinaMobilePhone: return quesail::trText(QStringLiteral("手机号"));
    case ComplianceFindingKind::ChinaIdCard: return quesail::trText(QStringLiteral("身份证号"));
    case ComplianceFindingKind::BankCard: return quesail::trText(QStringLiteral("银行卡号"));
    case ComplianceFindingKind::Email: return quesail::trText(QStringLiteral("电子邮箱"));
    case ComplianceFindingKind::JwtToken: return quesail::trText(QStringLiteral("JWT 令牌"));
    case ComplianceFindingKind::PrivateKey: return quesail::trText(QStringLiteral("私钥凭据"));
    case ComplianceFindingKind::CloudApiKey: return quesail::trText(QStringLiteral("云密钥/API Key"));
    case ComplianceFindingKind::PlaintextCredential: return quesail::trText(QStringLiteral("明文口令"));
    case ComplianceFindingKind::CustomRegex: break;
    }
    return quesail::trText(QStringLiteral("自定义规则"));
}

QString complianceRiskLevelKey(ComplianceRiskLevel risk) {
    switch (risk) {
    case ComplianceRiskLevel::Low: return QStringLiteral("low");
    case ComplianceRiskLevel::Medium: return QStringLiteral("medium");
    case ComplianceRiskLevel::High: return QStringLiteral("high");
    case ComplianceRiskLevel::Critical: return QStringLiteral("critical");
    }
    return QStringLiteral("medium");
}

QString complianceRiskLevelLabel(ComplianceRiskLevel risk) {
    switch (risk) {
    case ComplianceRiskLevel::Low: return quesail::trText(QStringLiteral("低危"));
    case ComplianceRiskLevel::Medium: return quesail::trText(QStringLiteral("中危"));
    case ComplianceRiskLevel::High: return quesail::trText(QStringLiteral("高危"));
    case ComplianceRiskLevel::Critical: return quesail::trText(QStringLiteral("严重"));
    }
    return quesail::trText(QStringLiteral("中危"));
}

ComplianceRiskLevel complianceFindingRiskLevel(ComplianceFindingKind kind) {
    switch (kind) {
    case ComplianceFindingKind::PrivateKey:
    case ComplianceFindingKind::CloudApiKey:
    case ComplianceFindingKind::JwtToken:
    case ComplianceFindingKind::PlaintextCredential:
        return ComplianceRiskLevel::Critical;
    case ComplianceFindingKind::ChinaIdCard:
    case ComplianceFindingKind::BankCard:
        return ComplianceRiskLevel::High;
    case ComplianceFindingKind::ChinaMobilePhone:
    case ComplianceFindingKind::CustomRegex:
        return ComplianceRiskLevel::Medium;
    case ComplianceFindingKind::Email:
        return ComplianceRiskLevel::Low;
    }
    return ComplianceRiskLevel::Medium;
}

bool isValidChinaIdCardChecksum(const QString &id18) {
    const QString s = id18.trimmed();
    if (s.size() != 18)
        return false;

    if (s.at(0) < QLatin1Char('1') || s.at(0) > QLatin1Char('9'))
        return false;

    for (int i = 0; i < 17; ++i) {
        const QChar c = s.at(i);
        if (c < QLatin1Char('0') || c > QLatin1Char('9'))
            return false;
    }

    const QChar last = s.at(17);
    const bool lastValid = (last >= QLatin1Char('0') && last <= QLatin1Char('9')) ||
                           last == QLatin1Char('X') || last == QLatin1Char('x');
    if (!lastValid)
        return false;

    bool okY = false;
    bool okM = false;
    bool okD = false;
    const int year = s.mid(6, 4).toInt(&okY);
    const int month = s.mid(10, 2).toInt(&okM);
    const int day = s.mid(12, 2).toInt(&okD);
    if (!okY || !okM || !okD || year < 1900 || year > 2099 || month < 1 || month > 12 || day < 1 || day > 31)
        return false;
    if (!QDate::isValid(year, month, day))
        return false;

    static const int kWeights[17] = {7, 9, 10, 5, 8, 4, 2, 1, 6, 3, 7, 9, 10, 5, 8, 4, 2};
    static const char kCheckMap[12] = "10X98765432";
    int sum = 0;
    for (int i = 0; i < 17; ++i)
        sum += (s.at(i).unicode() - '0') * kWeights[i];

    const char expected = kCheckMap[sum % 11];
    return last.toUpper().toLatin1() == expected;
}

bool isValidLuhnBankCard(const QString &digits) {
    const QString trimmed = digits.trimmed();
    QString clean;
    clean.reserve(trimmed.size());
    for (int i = 0; i < trimmed.size(); ++i) {
        const QChar c = trimmed.at(i);
        if (c == QLatin1Char(' ') || c == QLatin1Char('-'))
            continue;
        if (c < QLatin1Char('0') || c > QLatin1Char('9'))
            return false;
        clean.append(c);
    }

    const int len = clean.size();
    if (len < 13 || len > 19)
        return false;

    const QChar first = clean.at(0);
    const bool validBin = first == QLatin1Char('3') ||
                          first == QLatin1Char('4') ||
                          first == QLatin1Char('5') ||
                          clean.startsWith(QStringLiteral("62"));
    if (!validBin)
        return false;

    bool allSame = true;
    for (int i = 1; i < len; ++i) {
        if (clean.at(i) != first) {
            allSame = false;
            break;
        }
    }
    if (allSame)
        return false;

    int sum = 0;
    bool doubleDigit = false;
    for (int i = len - 1; i >= 0; --i) {
        int d = clean.at(i).unicode() - '0';
        if (doubleDigit) {
            d *= 2;
            if (d > 9)
                d -= 9;
        }
        sum += d;
        doubleDigit = !doubleDigit;
    }
    return (sum % 10) == 0;
}

QVector<ComplianceFindingKind> detectCellComplianceFindings(
    const QString &columnName,
    const QString &cellText,
    const ComplianceScanOptions &options) {
    QVector<ComplianceFindingKind> kinds;
    if (cellText.isEmpty())
        return kinds;

    const int maxBytes = qBound(kMinCellBytes, options.maxCellBytes, kMaxCellBytes);
    const QString bounded = truncateUtf8Safe(cellText, maxBytes);
    const QString trimmed = bounded.trimmed();
    if (trimmed.isEmpty())
        return kinds;

    bool matchedSpecificSecret = false;
    if (options.scanSecrets) {
        if (privateKeyRegex().match(bounded).hasMatch()) {
            addUniqueKind(kinds, ComplianceFindingKind::PrivateKey);
            matchedSpecificSecret = true;
        }
        if (jwtRegex().match(bounded).hasMatch()) {
            addUniqueKind(kinds, ComplianceFindingKind::JwtToken);
            matchedSpecificSecret = true;
        }
        if (cloudApiKeyRegex().match(bounded).hasMatch()) {
            addUniqueKind(kinds, ComplianceFindingKind::CloudApiKey);
            matchedSpecificSecret = true;
        }
        if (!matchedSpecificSecret &&
            secretColumnNameRegex().match(columnName).hasMatch() &&
            !isAlreadyMaskedPlaceholder(trimmed)) {
            if (!options.ignorePasswordHashes || !isPasswordHashValue(trimmed))
                addUniqueKind(kinds, ComplianceFindingKind::PlaintextCredential);
        }
    }

    if (options.scanPii) {
        if (mobilePhoneRegex().match(bounded).hasMatch())
            addUniqueKind(kinds, ComplianceFindingKind::ChinaMobilePhone);

        bool matchedIdCard = false;
        QRegularExpressionMatchIterator idIt = idCardCandidateRegex().globalMatch(bounded);
        while (idIt.hasNext()) {
            const QString candidate = idIt.next().captured(0);
            if (isValidChinaIdCardChecksum(candidate)) {
                addUniqueKind(kinds, ComplianceFindingKind::ChinaIdCard);
                matchedIdCard = true;
                break;
            }
        }

        QRegularExpressionMatchIterator cardIt = bankCardCandidateRegex().globalMatch(bounded);
        while (cardIt.hasNext()) {
            const QString candidate = cardIt.next().captured(0);
            // Avoid double-classifying a validated 18-digit China ID as a bank card.
            if (matchedIdCard && candidate.size() == 18 && isValidChinaIdCardChecksum(candidate))
                continue;
            if (isValidLuhnBankCard(candidate)) {
                addUniqueKind(kinds, ComplianceFindingKind::BankCard);
                break;
            }
        }

        QRegularExpressionMatchIterator emailIt = emailRegex().globalMatch(bounded);
        while (emailIt.hasNext()) {
            const QRegularExpressionMatch m = emailIt.next();
            const QString domain = m.captured(1).toLower();
            if (options.ignorePlaceholderEmails && isPlaceholderEmailDomain(domain))
                continue;
            addUniqueKind(kinds, ComplianceFindingKind::Email);
            break;
        }
    }

    const QString customPattern = options.customRegex.trimmed();
    if (!customPattern.isEmpty()) {
        const QRegularExpression customRe(customPattern);
        if (customRe.isValid() && customRe.match(bounded).hasMatch())
            addUniqueKind(kinds, ComplianceFindingKind::CustomRegex);
    }

    return kinds;
}

QString redactComplianceSample(const QString &raw, ComplianceFindingKind kind) {
    // High-sensitivity secrets and custom patterns never echo raw characters.
    switch (kind) {
    case ComplianceFindingKind::PrivateKey:
        return QStringLiteral("[REDACTED:PRIVATE_KEY]");
    case ComplianceFindingKind::JwtToken:
        return QStringLiteral("[REDACTED:JWT]");
    case ComplianceFindingKind::CloudApiKey:
        return QStringLiteral("[REDACTED:CLOUD_API_KEY]");
    case ComplianceFindingKind::PlaintextCredential:
        return QStringLiteral("[REDACTED:CREDENTIAL]");
    case ComplianceFindingKind::CustomRegex:
        return QStringLiteral("[REDACTED:CUSTOM]");
    case ComplianceFindingKind::ChinaMobilePhone: {
        const QString matched = extractFirstMatchForRedaction(raw, kind);
        if (matched.size() != 11)
            return QStringLiteral("[REDACTED:PHONE]");
        return matched.left(3) + QStringLiteral("****") + matched.right(4);
    }
    case ComplianceFindingKind::ChinaIdCard: {
        const QString matched = extractFirstMatchForRedaction(raw, kind);
        if (matched.size() != 18)
            return QStringLiteral("[REDACTED:ID_CARD]");
        return matched.left(4) + QStringLiteral("**********") + matched.right(4);
    }
    case ComplianceFindingKind::BankCard: {
        const QString matched = extractFirstMatchForRedaction(raw, kind);
        if (matched.isEmpty())
            return QStringLiteral("[REDACTED:BANK_CARD]");
        return maskStringValue(matched, PiiRuleKind::BankCard, 4, 4, QLatin1Char('*'));
    }
    case ComplianceFindingKind::Email: {
        const QString matched = extractFirstMatchForRedaction(raw, kind);
        if (matched.isEmpty())
            return QStringLiteral("[REDACTED:EMAIL]");
        return maskStringValue(matched, PiiRuleKind::Email, 1, 0, QLatin1Char('*'));
    }
    }
    return QStringLiteral("[REDACTED]");
}

QString buildInPlaceMaskingSql(DatabaseKind kind,
                               const QString &schema,
                               const QString &table,
                               const QString &column,
                               ComplianceFindingKind findingKind) {
    const QString targetTable = formatQualifiedTable(kind, schema, table);
    const QString col = quoteIdentifier(column, kind);
    const QString expr = dialectMaskingExpression(kind, col, findingKind);

    QStringList lines;
    lines << QStringLiteral("-- %1: %2.%3").arg(complianceFindingKindLabel(findingKind), table, column);
    lines << transactionBeginStatement(kind);
    lines << QStringLiteral("UPDATE %1 SET %2 = %3 WHERE %2 IS NOT NULL;").arg(targetTable, col, expr);
    lines << transactionCommitStatement(kind);
    return lines.join(QLatin1Char('\n'));
}

QString buildBatchInPlaceMaskingSql(DatabaseKind kind,
                                    const QVector<ComplianceFinding> &findings) {
    if (findings.isEmpty())
        return {};

    QStringList lines;
    lines << quesail::trText(QStringLiteral("-- 一键原地脱敏脚本（请在执行前完成备份并在测试库验证）"));
    lines << transactionBeginStatement(kind);
    for (const ComplianceFinding &f : findings) {
        const QString targetTable = formatQualifiedTable(kind, f.schema, f.table);
        const QString col = quoteIdentifier(f.column, kind);
        const QString expr = dialectMaskingExpression(kind, col, f.kind);
        lines << QStringLiteral("-- [%1] %2").arg(complianceRiskLevelLabel(f.risk),
                                                  complianceFindingKindLabel(f.kind));
        lines << QStringLiteral("UPDATE %1 SET %2 = %3 WHERE %2 IS NOT NULL;")
                     .arg(targetTable, col, expr);
    }
    lines << transactionCommitStatement(kind);
    return lines.join(QLatin1Char('\n'));
}

ComplianceScanReport runPiiComplianceScan(
    Database &db,
    const ConnectionProfile &profile,
    const QString &schemaFilter,
    const ComplianceScanOptions &options,
    const Cancellation &cancel,
    std::function<void(int, int, const QString &)> progress) {
    ComplianceScanReport report;
    report.connectionLabel = profile.name.trimmed().isEmpty()
                                 ? databaseKindName(profile.driver)
                                 : profile.name.trimmed();
    report.database = profile.database.trimmed();
    report.schema = schemaFilter.trimmed();
    report.generatedAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

    ComplianceScanOptions boundedOpts = options;
    boundedOpts.sampleRowsPerTable = qBound(kMinSampleRows, options.sampleRowsPerTable, kMaxSampleRows);
    boundedOpts.maxTables = qBound(kMinTables, options.maxTables, kMaxTables);
    boundedOpts.maxCellBytes = qBound(kMinCellBytes, options.maxCellBytes, kMaxCellBytes);

    if (!boundedOpts.customRegex.trimmed().isEmpty()) {
        const QRegularExpression testRe(boundedOpts.customRegex.trimmed());
        if (!testRe.isValid()) {
            report.warnings.push_back(
                quesail::trText(QStringLiteral("自定义正则表达式无效，已跳过：%1"))
                    .arg(testRe.errorString()));
            boundedOpts.customRegex.clear();
        }
    }

    if (cancel && cancel->load()) {
        report.cancelled = true;
        return report;
    }

    const QVector<TableRef> tables = listCandidateTables(
        db, profile, schemaFilter, boundedOpts.maxTables, cancel, report.warnings);

    QHash<FindingKey, ComplianceFinding> findingMap;
    const int totalTables = int(tables.size());
    QueryLimits sampleLimits;
    sampleLimits.maxRows = boundedOpts.sampleRowsPerTable;
    sampleLimits.maxCellBytes = boundedOpts.maxCellBytes;
    sampleLimits.maxBytes = kScanQueryMaxBytes;

    for (int t = 0; t < totalTables; ++t) {
        if (cancel && cancel->load()) {
            report.cancelled = true;
            break;
        }

        const TableRef &ref = tables.at(t);
        const QString displayName = ref.schema.isEmpty()
                                        ? ref.table
                                        : (ref.schema + QLatin1Char('.') + ref.table);
        if (progress)
            progress(t + 1, totalTables, displayName);

        const QString selectSql = buildSampleSelectSql(
            profile.driver, ref.schema, ref.table, boundedOpts.sampleRowsPerTable);
        const QueryResult res = db.execute(selectSql, sampleLimits, cancel);
        if (!res.error.isEmpty()) {
            if (cancel && cancel->load()) {
                report.cancelled = true;
                break;
            }
            report.warnings.push_back(
                quesail::trText(QStringLiteral("扫描表 %1 失败：%2"))
                    .arg(displayName, res.error.left(180)));
            continue;
        }

        const int colCount = int(res.columns.size());
        const qint64 sampledRows = qint64(res.rows.size());
        report.tablesScanned += 1;
        report.columnsScanned += colCount;
        report.rowsSampled += sampledRows;

        if (sampledRows == 0 || colCount == 0)
            continue;

        for (int r = 0; r < int(res.rows.size()); ++r) {
            if (cancel && cancel->load()) {
                report.cancelled = true;
                break;
            }
            const auto &row = res.rows.at(r);
            const int cellCount = qMin(int(row.size()), colCount);
            for (int c = 0; c < cellCount; ++c) {
                bool skip = false;
                const QString text = variantToScanText(row.at(c), &skip);
                if (skip || text.isEmpty())
                    continue;
                const QString &colName = res.columns.at(c);
                const QVector<ComplianceFindingKind> detected =
                    detectCellComplianceFindings(colName, text, boundedOpts);
                for (ComplianceFindingKind fk : detected) {
                    FindingKey key;
                    key.schema = ref.schema;
                    key.table = ref.table;
                    key.column = colName;
                    key.kind = static_cast<int>(fk);

                    auto it = findingMap.find(key);
                    if (it == findingMap.end()) {
                        ComplianceFinding f;
                        f.schema = ref.schema;
                        f.table = ref.table;
                        f.column = colName;
                        f.kind = fk;
                        f.risk = complianceFindingRiskLevel(fk);
                        f.sampledRows = sampledRows;
                        it = findingMap.insert(key, f);
                    }
                    it->matchedRows += 1;
                    if (int(it->maskedSamples.size()) < kMaxMaskedSamplesPerFinding) {
                        const QString redacted = redactComplianceSample(text, fk);
                        if (!it->maskedSamples.contains(redacted))
                            it->maskedSamples.push_back(redacted);
                    }
                }
            }
        }
        if (report.cancelled)
            break;
    }

    report.findings.reserve(int(findingMap.size()));
    for (auto it = findingMap.begin(); it != findingMap.end(); ++it) {
        ComplianceFinding f = it.value();
        f.hitRate = f.sampledRows > 0
                        ? double(f.matchedRows) / double(f.sampledRows)
                        : 0.0;
        f.remediationSql = buildInPlaceMaskingSql(
            profile.driver, f.schema, f.table, f.column, f.kind);
        switch (f.risk) {
        case ComplianceRiskLevel::Critical: report.criticalCount += 1; break;
        case ComplianceRiskLevel::High: report.highCount += 1; break;
        case ComplianceRiskLevel::Medium: report.mediumCount += 1; break;
        case ComplianceRiskLevel::Low: report.lowCount += 1; break;
        }
        report.findings.push_back(std::move(f));
    }

    std::sort(report.findings.begin(), report.findings.end(),
              [](const ComplianceFinding &a, const ComplianceFinding &b) {
                  const int wa = riskSortWeight(a.risk);
                  const int wb = riskSortWeight(b.risk);
                  if (wa != wb)
                      return wa > wb;
                  if (a.matchedRows != b.matchedRows)
                      return a.matchedRows > b.matchedRows;
                  if (a.table != b.table)
                      return a.table < b.table;
                  return a.column < b.column;
              });

    return report;
}

QString renderComplianceReportMarkdown(const ComplianceScanReport &report) {
    QStringList lines;
    lines << quesail::trText(QStringLiteral("# 隐私合规与敏感数据残留扫描报告"));
    lines << QString();
    lines << quesail::trText(QStringLiteral("- 连接：%1")).arg(report.connectionLabel);
    if (!report.database.isEmpty())
        lines << quesail::trText(QStringLiteral("- 数据库：%1")).arg(report.database);
    if (!report.schema.isEmpty())
        lines << quesail::trText(QStringLiteral("- 模式：%1")).arg(report.schema);
    lines << quesail::trText(QStringLiteral("- 生成时间（UTC）：%1")).arg(report.generatedAtIso);
    lines << quesail::trText(QStringLiteral("- 已扫描表数：%1，已扫描列数：%2，抽样行数：%3"))
                 .arg(report.tablesScanned)
                 .arg(report.columnsScanned)
                 .arg(report.rowsSampled);
    lines << quesail::trText(QStringLiteral("- 风险汇总：严重 %1 | 高危 %2 | 中危 %3 | 低危 %4"))
                 .arg(report.criticalCount)
                 .arg(report.highCount)
                 .arg(report.mediumCount)
                 .arg(report.lowCount);
    if (report.cancelled)
        lines << quesail::trText(QStringLiteral("- 状态：扫描已取消（仅包含已完成的表）"));
    if (!report.error.isEmpty())
        lines << quesail::trText(QStringLiteral("- 错误：%1")).arg(report.error);
    lines << QString();

    if (report.findings.isEmpty()) {
        lines << quesail::trText(QStringLiteral("未在抽样范围内检测到残留敏感数据或明文凭据。"));
    } else {
        lines << quesail::trText(QStringLiteral("## 命中详情（已脱敏）"));
        lines << QString();
        lines << quesail::trText(QStringLiteral("| 风险 | 类型 | 表名 | 字段 | 命中/抽样 | 命中率 | 脱敏样本 |"));
        lines << QStringLiteral("| --- | --- | --- | --- | --- | --- | --- |");
        for (const ComplianceFinding &f : report.findings) {
            const QString tableName = f.schema.isEmpty()
                                          ? f.table
                                          : (f.schema + QLatin1Char('.') + f.table);
            lines << QStringLiteral("| %1 | %2 | %3 | %4 | %5/%6 | %7% | %8 |")
                         .arg(markdownEscapeCell(complianceRiskLevelLabel(f.risk)),
                              markdownEscapeCell(complianceFindingKindLabel(f.kind)),
                              markdownEscapeCell(tableName),
                              markdownEscapeCell(f.column),
                              QString::number(f.matchedRows),
                              QString::number(f.sampledRows),
                              QString::number(f.hitRate * 100.0, 'f', 1),
                              markdownEscapeCell(f.maskedSamples.join(QStringLiteral(", "))));
        }
        lines << QString();
        lines << quesail::trText(QStringLiteral("## 建议原地脱敏 SQL"));
        lines << QString();
        for (const ComplianceFinding &f : report.findings) {
            if (f.remediationSql.trimmed().isEmpty())
                continue;
            lines << QStringLiteral("```sql");
            lines << f.remediationSql;
            lines << QStringLiteral("```");
            lines << QString();
        }
    }

    if (!report.warnings.isEmpty()) {
        lines << quesail::trText(QStringLiteral("## 警告"));
        for (const QString &w : report.warnings)
            lines << QStringLiteral("- ") + w;
    }

    return lines.join(QLatin1Char('\n'));
}

QString renderComplianceReportJson(const ComplianceScanReport &report) {
    QJsonArray findingsArr;
    for (const ComplianceFinding &f : report.findings) {
        QJsonArray samplesArr;
        for (const QString &s : f.maskedSamples)
            samplesArr.append(s);
        findingsArr.append(QJsonObject{
            {QStringLiteral("schema"), f.schema},
            {QStringLiteral("table"), f.table},
            {QStringLiteral("column"), f.column},
            {QStringLiteral("kind"), complianceFindingKindKey(f.kind)},
            {QStringLiteral("kindLabel"), complianceFindingKindLabel(f.kind)},
            {QStringLiteral("risk"), complianceRiskLevelKey(f.risk)},
            {QStringLiteral("riskLabel"), complianceRiskLevelLabel(f.risk)},
            {QStringLiteral("matchedRows"), f.matchedRows},
            {QStringLiteral("sampledRows"), f.sampledRows},
            {QStringLiteral("hitRate"), f.hitRate},
            {QStringLiteral("maskedSamples"), samplesArr},
            {QStringLiteral("remediationSql"), f.remediationSql},
        });
    }

    QJsonArray warningsArr;
    for (const QString &w : report.warnings)
        warningsArr.append(w);

    const QJsonObject root{
        {QStringLiteral("connectionLabel"), report.connectionLabel},
        {QStringLiteral("database"), report.database},
        {QStringLiteral("schema"), report.schema},
        {QStringLiteral("generatedAtIso"), report.generatedAtIso},
        {QStringLiteral("tablesScanned"), report.tablesScanned},
        {QStringLiteral("columnsScanned"), report.columnsScanned},
        {QStringLiteral("rowsSampled"), report.rowsSampled},
        {QStringLiteral("criticalCount"), report.criticalCount},
        {QStringLiteral("highCount"), report.highCount},
        {QStringLiteral("mediumCount"), report.mediumCount},
        {QStringLiteral("lowCount"), report.lowCount},
        {QStringLiteral("cancelled"), report.cancelled},
        {QStringLiteral("error"), report.error},
        {QStringLiteral("warnings"), warningsArr},
        {QStringLiteral("findings"), findingsArr},
    };
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

namespace {

constexpr auto kLatestComplianceDocKey = "pii-compliance-latest-reports";
constexpr int kMaxPersistedComplianceReports = 32;
constexpr int kMaxPersistedComplianceFindings = 512;

ComplianceFindingKind findingKindFromKey(const QString &key) {
    static const ComplianceFindingKind kAllKinds[] = {
        ComplianceFindingKind::ChinaMobilePhone,
        ComplianceFindingKind::ChinaIdCard,
        ComplianceFindingKind::BankCard,
        ComplianceFindingKind::Email,
        ComplianceFindingKind::JwtToken,
        ComplianceFindingKind::PrivateKey,
        ComplianceFindingKind::CloudApiKey,
        ComplianceFindingKind::PlaintextCredential,
        ComplianceFindingKind::CustomRegex,
    };
    const QString k = key.trimmed().toLower();
    for (int i = 0; i < int(sizeof(kAllKinds) / sizeof(kAllKinds[0])); ++i) {
        if (complianceFindingKindKey(kAllKinds[i]).compare(k, Qt::CaseInsensitive) == 0)
            return kAllKinds[i];
    }
    return ComplianceFindingKind::CustomRegex;
}

ComplianceRiskLevel riskLevelFromKey(const QString &key) {
    static const ComplianceRiskLevel kAllRisks[] = {
        ComplianceRiskLevel::Low,
        ComplianceRiskLevel::Medium,
        ComplianceRiskLevel::High,
        ComplianceRiskLevel::Critical,
    };
    const QString k = key.trimmed().toLower();
    for (int i = 0; i < int(sizeof(kAllRisks) / sizeof(kAllRisks[0])); ++i) {
        if (complianceRiskLevelKey(kAllRisks[i]).compare(k, Qt::CaseInsensitive) == 0)
            return kAllRisks[i];
    }
    return ComplianceRiskLevel::Medium;
}

QString complianceCacheKey(const QString &pid, const QString &db, const QString &schema) {
    return pid.trimmed() + QLatin1Char('\n') +
           db.trimmed().toLower() + QLatin1Char('\n') +
           schema.trimmed().toLower();
}

} // namespace

QVector<QPair<QString, ComplianceScanReport>> loadLatestComplianceReports(const QString &storePath) {
    QVector<QPair<QString, ComplianceScanReport>> out;
    if (storePath.isEmpty() || !QFileInfo::exists(storePath))
        return out;
    try {
        LocalStore store(storePath);
        const auto raw = store.document(QLatin1String(kLatestComplianceDocKey));
        if (!raw)
            return out;
        const QJsonObject root = QJsonDocument::fromJson(*raw).object();
        const QJsonArray arr = root.value(QStringLiteral("reports")).toArray();
        for (int i = 0; i < int(arr.size()) && i < kMaxPersistedComplianceReports; ++i) {
            const QJsonObject obj = arr.at(i).toObject();
            const QString pid = obj.value(QStringLiteral("profileId")).toString().trimmed();
            if (pid.isEmpty())
                continue;
            ComplianceScanReport rep;
            rep.database = obj.value(QStringLiteral("database")).toString();
            rep.schema = obj.value(QStringLiteral("schema")).toString();
            rep.generatedAtIso = obj.value(QStringLiteral("generatedAtIso")).toString();
            const QJsonArray findings = obj.value(QStringLiteral("findings")).toArray();
            for (int f = 0; f < int(findings.size()) && f < kMaxPersistedComplianceFindings; ++f) {
                const QJsonObject fo = findings.at(f).toObject();
                ComplianceFinding cf;
                cf.schema = fo.value(QStringLiteral("schema")).toString();
                cf.table = fo.value(QStringLiteral("table")).toString();
                cf.column = fo.value(QStringLiteral("column")).toString();
                cf.kind = findingKindFromKey(fo.value(QStringLiteral("kind")).toString());
                cf.risk = riskLevelFromKey(fo.value(QStringLiteral("risk")).toString());
                cf.matchedRows = static_cast<qint64>(fo.value(QStringLiteral("matchedRows")).toDouble(0.0));
                if (!cf.table.trimmed().isEmpty()) {
                    if (cf.risk == ComplianceRiskLevel::Critical) ++rep.criticalCount;
                    else if (cf.risk == ComplianceRiskLevel::High) ++rep.highCount;
                    else if (cf.risk == ComplianceRiskLevel::Medium) ++rep.mediumCount;
                    else ++rep.lowCount;
                    rep.findings.append(std::move(cf));
                }
            }
            out.append(qMakePair(pid, std::move(rep)));
        }
    } catch (const std::exception &) {
    }
    return out;
}

void recordComplianceScanReport(const QString &storePath,
                                const QString &profileId,
                                const ComplianceScanReport &report) {
    const QString pid = profileId.trimmed();
    if (storePath.isEmpty() || pid.isEmpty() || report.cancelled || !report.error.isEmpty())
        return;
    try {
        auto list = loadLatestComplianceReports(storePath);
        const QString key = complianceCacheKey(pid, report.database, report.schema);
        ComplianceScanReport sanitized;
        sanitized.database = report.database;
        sanitized.schema = report.schema;
        sanitized.generatedAtIso = report.generatedAtIso;
        const int fCap = std::min(int(report.findings.size()), kMaxPersistedComplianceFindings);
        for (int i = 0; i < fCap; ++i) {
            const ComplianceFinding &src = report.findings.at(i);
            if (src.table.trimmed().isEmpty())
                continue;
            ComplianceFinding dst;
            dst.schema = src.schema;
            dst.table = src.table;
            dst.column = src.column;
            dst.kind = src.kind;
            dst.risk = src.risk;
            dst.matchedRows = src.matchedRows;
            // Intentionally drop maskedSamples and remediationSql for privacy hygiene.
            sanitized.findings.append(std::move(dst));
        }

        int existingIdx = -1;
        for (int i = 0; i < int(list.size()); ++i) {
            if (complianceCacheKey(list.at(i).first, list.at(i).second.database, list.at(i).second.schema) == key) {
                existingIdx = i;
                break;
            }
        }
        if (existingIdx >= 0)
            list[existingIdx] = qMakePair(pid, std::move(sanitized));
        else
            list.append(qMakePair(pid, std::move(sanitized)));

        if (int(list.size()) > kMaxPersistedComplianceReports) {
            std::sort(list.begin(), list.end(),
                      [](const QPair<QString, ComplianceScanReport> &a,
                         const QPair<QString, ComplianceScanReport> &b) {
                          return a.second.generatedAtIso > b.second.generatedAtIso;
                      });
            list.resize(kMaxPersistedComplianceReports);
        }

        QJsonArray arr;
        for (int i = 0; i < int(list.size()); ++i) {
            const auto &item = list.at(i);
            QJsonArray fArr;
            for (int f = 0; f < int(item.second.findings.size()); ++f) {
                const ComplianceFinding &cf = item.second.findings.at(f);
                fArr.append(QJsonObject{
                    {QStringLiteral("schema"), cf.schema},
                    {QStringLiteral("table"), cf.table},
                    {QStringLiteral("column"), cf.column},
                    {QStringLiteral("kind"), complianceFindingKindKey(cf.kind)},
                    {QStringLiteral("risk"), complianceRiskLevelKey(cf.risk)},
                    {QStringLiteral("matchedRows"), double(cf.matchedRows)},
                });
            }
            arr.append(QJsonObject{
                {QStringLiteral("profileId"), item.first},
                {QStringLiteral("database"), item.second.database},
                {QStringLiteral("schema"), item.second.schema},
                {QStringLiteral("generatedAtIso"), item.second.generatedAtIso},
                {QStringLiteral("findings"), fArr},
            });
        }
        LocalStore store(storePath);
        store.putDocument(QLatin1String(kLatestComplianceDocKey),
                          QJsonDocument(QJsonObject{{QStringLiteral("reports"), arr}}).toJson(QJsonDocument::Compact));
    } catch (const std::exception &) {
    }
}

} // namespace quesail
