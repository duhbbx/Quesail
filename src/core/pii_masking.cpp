#include "quesail/pii_masking.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMetaType>
#include <QRegularExpression>
#include <QSaveFile>
#include <tuple>

namespace quesail {
namespace {

constexpr qint64 kMaxConfigFileBytes = 1024 * 1024;
constexpr int kMaxLoadedRules = 500;
constexpr int kMaxRegexCellChars = 65536;
constexpr int kMaxMaskDepth = 16;

const QString &defaultTokenValuePattern() {
    static const QString pattern = QStringLiteral(
        "(?:sk-[A-Za-z0-9_\\-]{12,}|gh[pousr]_[A-Za-z0-9_]{16,}|AKIA[0-9A-Z]{16}|"
        "AIza[0-9A-Za-z\\-_]{20,}|eyJ[A-Za-z0-9_\\-]{10,}\\.[A-Za-z0-9_\\-]{10,}\\.[A-Za-z0-9_\\-]{10,}|"
        "xox[baprs]-[A-Za-z0-9\\-]{10,})");
    return pattern;
}

const QString &defaultEmailValuePattern() {
    static const QString pattern = QStringLiteral("[A-Za-z0-9._%+\\-]+@[A-Za-z0-9.\\-]+\\.[A-Za-z]{2,}");
    return pattern;
}

const QString &defaultIdCardValuePattern() {
    static const QString pattern = QStringLiteral(
        "(?<![0-9])[1-9]\\d{5}(?:19|20)\\d{2}(?:0[1-9]|1[0-2])(?:0[1-9]|[12]\\d|3[01])\\d{3}[\\dXx](?![0-9A-Za-z])");
    return pattern;
}

const QString &defaultBankCardValuePattern() {
    static const QString pattern = QStringLiteral(
        "(?<![0-9])(?:(?:\\d{4}[ -]){3}\\d{4}|4\\d{12}(?:\\d{3})?|5[1-5]\\d{14}|62\\d{14,17}|3[47]\\d{13})(?![0-9])");
    return pattern;
}

const QString &defaultMobileValuePattern() {
    static const QString pattern = QStringLiteral("(?<![0-9])(?:\\+?86[- ]?)?1[3-9]\\d{9}(?![0-9])");
    return pattern;
}

QString maskPrefixSuffix(const QString &raw, int keepPrefix, int keepSuffix, QChar maskChar) {
    const QChar ch = maskChar.isNull() ? QLatin1Char('*') : maskChar;
    const int n = raw.size();
    if (n <= 0)
        return raw;
    if (n <= 4)
        return QString(n, ch);

    int p = qMax(0, keepPrefix);
    int s = qMax(0, keepSuffix);
    if (p + s >= n) {
        // Keep at least half of the characters masked so short values never leak intact.
        const int maxKeep = qMax(0, n - qMax(2, (n + 1) / 2));
        if (p > 0 && s > 0) {
            p = qMin(p, qMax(1, maxKeep / 2));
            s = qMin(s, qMax(0, maxKeep - p));
        } else if (p > 0) {
            p = qMin(p, maxKeep);
        } else {
            s = qMin(s, maxKeep);
        }
    }
    const int maskedLen = n - p - s;
    return raw.left(p) + QString(maskedLen, ch) + (s > 0 ? raw.right(s) : QString());
}

QString maskEmailValue(const QString &raw, int keepPrefix, int keepSuffix, QChar maskChar) {
    const QChar ch = maskChar.isNull() ? QLatin1Char('*') : maskChar;
    const int at = raw.indexOf(QLatin1Char('@'));
    if (at <= 0 || at >= raw.size() - 1)
        return maskPrefixSuffix(raw, keepPrefix, keepSuffix, ch);

    const QString local = raw.left(at);
    const QString domain = raw.mid(at);
    if (local.size() <= 1)
        return QString(3, ch) + domain;

    const int p = qBound(0, keepPrefix, local.size() - 1);
    const int s = qBound(0, keepSuffix, local.size() - p - 1);
    if (p == 0 && s == 0)
        return QString(3, ch) + domain;
    return local.left(p) + QString(3, ch) + (s > 0 ? local.right(s) : QString()) + domain;
}

QString maskBankCardValue(const QString &raw, int keepPrefix, int keepSuffix, QChar maskChar) {
    const QChar ch = maskChar.isNull() ? QLatin1Char('*') : maskChar;
    QString compact;
    compact.reserve(raw.size());
    bool onlyCardChars = true;
    for (const QChar c : raw) {
        if (c == QLatin1Char(' ') || c == QLatin1Char('-'))
            continue;
        if (!c.isDigit() && !c.isLetter()) {
            onlyCardChars = false;
            break;
        }
        compact.append(c);
    }

    if (!onlyCardChars || compact.size() < 8)
        return maskPrefixSuffix(raw, keepPrefix, keepSuffix, ch);

    int p = qMax(0, keepPrefix);
    int s = qMax(0, keepSuffix);
    if (p + s >= compact.size()) {
        const int maxKeep = qMax(0, compact.size() - qMax(4, compact.size() / 2));
        p = qMin(p, maxKeep / 2);
        s = qMin(s, maxKeep - p);
    }

    const int maskedCount = compact.size() - p - s;
    QString middle;
    middle.reserve(maskedCount + maskedCount / 4);
    for (int i = 0; i < maskedCount; ++i) {
        if (i > 0 && (i % 4) == 0)
            middle.append(QLatin1Char(' '));
        middle.append(ch);
    }

    QStringList parts;
    if (p > 0)
        parts << compact.left(p);
    if (!middle.isEmpty())
        parts << middle;
    if (s > 0)
        parts << compact.right(s);
    return parts.join(QLatin1Char(' '));
}

QString replaceRegexMatches(const QString &input,
                            const QRegularExpression &regex,
                            PiiRuleKind kind,
                            int keepPrefix,
                            int keepSuffix,
                            QChar maskChar,
                            bool *matchedOut = nullptr) {
    if (matchedOut)
        *matchedOut = false;
    if (!regex.isValid() || input.isEmpty())
        return input;

    QRegularExpressionMatchIterator it = regex.globalMatch(input);
    if (!it.hasNext())
        return input;

    QString out;
    out.reserve(input.size());
    int lastEnd = 0;
    bool anyMatched = false;
    while (it.hasNext()) {
        const QRegularExpressionMatch match = it.next();
        const int start = match.capturedStart(0);
        const int len = match.capturedLength(0);
        if (start < lastEnd || len <= 0)
            continue;
        out.append(input.mid(lastEnd, start - lastEnd));
        out.append(maskStringValue(match.captured(0), kind, keepPrefix, keepSuffix, maskChar));
        lastEnd = start + len;
        anyMatched = true;
    }
    if (!anyMatched)
        return input;
    out.append(input.mid(lastEnd));
    if (matchedOut)
        *matchedOut = true;
    return out;
}

struct CompiledRule {
    PiiMaskRule rule;
    QRegularExpression colRegex;
    QRegularExpression valRegex;
    bool hasColPattern = false;
    bool hasValPattern = false;
    bool valid = true;
};

QVector<CompiledRule> compileRules(const PiiMaskingConfig &config) {
    QVector<CompiledRule> compiled;
    if (!config.enabled)
        return compiled;
    compiled.reserve(config.rules.size());
    for (const auto &rule : config.rules) {
        if (!rule.enabled)
            continue;
        CompiledRule entry;
        entry.rule = rule;
        const QString colPattern = rule.columnNamePattern.trimmed();
        const QString valPattern = rule.valueRegex.trimmed();
        entry.hasColPattern = !colPattern.isEmpty();
        entry.hasValPattern = !valPattern.isEmpty();
        if (!entry.hasColPattern && !entry.hasValPattern)
            continue;
        if (entry.hasColPattern) {
            entry.colRegex = QRegularExpression(colPattern, QRegularExpression::CaseInsensitiveOption);
            if (!entry.colRegex.isValid())
                entry.valid = false;
        }
        if (entry.hasValPattern) {
            entry.valRegex = QRegularExpression(valPattern);
            if (!entry.valRegex.isValid())
                entry.valid = false;
        }
        if (entry.valid)
            compiled.push_back(entry);
    }
    return compiled;
}

QString variantToMaskString(const QVariant &value, bool *skipType) {
    if (skipType)
        *skipType = false;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const int typeId = value.typeId();
#else
    const int typeId = value.userType();
#endif
    if (typeId == QMetaType::Bool) {
        if (skipType)
            *skipType = true;
        return {};
    }
    if (typeId == QMetaType::QByteArray)
        return QString::fromUtf8(value.toByteArray());
    return value.toString();
}

QVariant applyCompiledRuleToCell(const CompiledRule &compiled,
                                 bool columnMatched,
                                 const QVariant &value,
                                 bool *maskedOut) {
    if (maskedOut)
        *maskedOut = false;
    if (!value.isValid() || value.isNull())
        return value;

    bool skipType = false;
    const QString raw = variantToMaskString(value, &skipType);
    if (skipType || raw.isEmpty() || raw.trimmed().isEmpty())
        return value;

    const PiiMaskRule &rule = compiled.rule;
    if (rule.kind == PiiRuleKind::CustomRegex || !columnMatched) {
        if (compiled.hasValPattern) {
            const QString scanTarget = raw.size() > kMaxRegexCellChars ? raw.left(kMaxRegexCellChars) : raw;
            bool matched = false;
            QString masked = replaceRegexMatches(
                scanTarget, compiled.valRegex, rule.kind, rule.keepPrefix, rule.keepSuffix, rule.maskChar, &matched);
            if (!matched)
                return value;
            if (raw.size() > kMaxRegexCellChars)
                masked.append(raw.mid(kMaxRegexCellChars));
            if (maskedOut)
                *maskedOut = true;
            return QVariant(masked);
        }
        if (!columnMatched)
            return value;
    }

    const QString masked = maskStringValue(raw, rule.kind, rule.keepPrefix, rule.keepSuffix, rule.maskChar);
    if (maskedOut)
        *maskedOut = true;
    return QVariant(masked);
}

QueryResult maskQueryResultImpl(const QueryResult &input,
                                const QVector<CompiledRule> &compiled,
                                int depth) {
    if (compiled.isEmpty() || depth > kMaxMaskDepth)
        return input;

    QueryResult output = input;
    const int colCount = output.columns.size();

    QVector<int> columnRuleIndex(colCount, -1);
    QVector<int> valueOnlyRules;
    for (int r = 0; r < compiled.size(); ++r) {
        if (!compiled[r].hasColPattern && compiled[r].hasValPattern)
            valueOnlyRules.push_back(r);
    }

    for (int c = 0; c < colCount; ++c) {
        const QString &colName = output.columns.at(c);
        for (int r = 0; r < compiled.size(); ++r) {
            if (compiled[r].hasColPattern && compiled[r].colRegex.match(colName).hasMatch()) {
                columnRuleIndex[c] = r;
                break;
            }
        }
    }

    for (auto &row : output.rows) {
        const int cellCount = qMin(row.size(), colCount);
        for (int c = 0; c < cellCount; ++c) {
            const int matchedRule = columnRuleIndex.at(c);
            if (matchedRule >= 0) {
                bool masked = false;
                const QVariant next = applyCompiledRuleToCell(compiled.at(matchedRule), true, row.at(c), &masked);
                if (masked) {
                    row[c] = next;
                    continue;
                }
            }
            for (const int ruleIdx : valueOnlyRules) {
                bool masked = false;
                const QVariant next = applyCompiledRuleToCell(compiled.at(ruleIdx), false, row.at(c), &masked);
                if (masked) {
                    row[c] = next;
                    break;
                }
            }
        }
    }

    for (int i = 0; i < output.moreResults.size(); ++i)
        output.moreResults[i] = maskQueryResultImpl(output.moreResults.at(i), compiled, depth + 1);

    return output;
}

QString truncateUtf8Bounded(const QString &text, int maxBytes) {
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

QString redactSqlCredentialLiterals(const QString &text) {
    static const QRegularExpression singleQuoted(
        QStringLiteral("(\\b(?:IDENTIFIED\\s+BY|PASSWORD|PASSWD|SECRET|API_?KEY|ACCESS_?KEY|TOKEN)\\b\\s*(?:=\\s*)?)"
                       "'(?:[^'\\\\]|\\\\.|'')*'"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression doubleQuoted(
        QStringLiteral("(\\b(?:IDENTIFIED\\s+BY|PASSWORD|PASSWD|SECRET|API_?KEY|ACCESS_?KEY|TOKEN)\\b\\s*(?:=\\s*)?)"
                       "\"(?:[^\"\\\\]|\\\\.|\"\")*\""),
        QRegularExpression::CaseInsensitiveOption);

    QString out = text;
    out.replace(singleQuoted, QStringLiteral("\\1'[已脱敏]'"));
    out.replace(doubleQuoted, QStringLiteral("\\1\"[已脱敏]\""));
    return out;
}

} // namespace

QString piiRuleKindKey(PiiRuleKind kind) {
    switch (kind) {
    case PiiRuleKind::MobilePhone:
        return QStringLiteral("mobile_phone");
    case PiiRuleKind::IdCard:
        return QStringLiteral("id_card");
    case PiiRuleKind::Email:
        return QStringLiteral("email");
    case PiiRuleKind::BankCard:
        return QStringLiteral("bank_card");
    case PiiRuleKind::SecretToken:
        return QStringLiteral("secret_token");
    case PiiRuleKind::CustomRegex:
        break;
    }
    return QStringLiteral("custom_regex");
}

PiiRuleKind piiRuleKindFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("mobile_phone") || k == QLatin1String("mobilephone") || k == QLatin1String("mobile"))
        return PiiRuleKind::MobilePhone;
    if (k == QLatin1String("id_card") || k == QLatin1String("idcard"))
        return PiiRuleKind::IdCard;
    if (k == QLatin1String("email"))
        return PiiRuleKind::Email;
    if (k == QLatin1String("bank_card") || k == QLatin1String("bankcard"))
        return PiiRuleKind::BankCard;
    if (k == QLatin1String("secret_token") || k == QLatin1String("secrettoken") || k == QLatin1String("secret"))
        return PiiRuleKind::SecretToken;
    return PiiRuleKind::CustomRegex;
}

QString piiRuleKindLabel(PiiRuleKind kind) {
    switch (kind) {
    case PiiRuleKind::MobilePhone:
        return QStringLiteral("手机号");
    case PiiRuleKind::IdCard:
        return QStringLiteral("身份证号");
    case PiiRuleKind::Email:
        return QStringLiteral("电子邮箱");
    case PiiRuleKind::BankCard:
        return QStringLiteral("银行卡号");
    case PiiRuleKind::SecretToken:
        return QStringLiteral("密钥与令牌");
    case PiiRuleKind::CustomRegex:
        break;
    }
    return QStringLiteral("自定义正则");
}

bool PiiMaskRule::operator==(const PiiMaskRule &other) const {
    return std::tie(id, name, kind, columnNamePattern, valueRegex, keepPrefix, keepSuffix, maskChar, enabled) ==
           std::tie(other.id, other.name, other.kind, other.columnNamePattern, other.valueRegex, other.keepPrefix,
                    other.keepSuffix, other.maskChar, other.enabled);
}

bool PiiMaskingConfig::operator==(const PiiMaskingConfig &other) const {
    return enabled == other.enabled && rules == other.rules;
}

PiiMaskingConfig defaultPiiMaskingConfig() {
    PiiMaskingConfig config;
    config.enabled = true;
    config.rules = {
        {
            QStringLiteral("builtin-mobile-phone"),
            QStringLiteral("手机号"),
            PiiRuleKind::MobilePhone,
            QStringLiteral("(?:phone|mobile|telephone|cellphone|msisdn|(?:^|_)tel(?:_|$|no|num)|手机|电话)"),
            defaultMobileValuePattern(),
            3,
            4,
            QLatin1Char('*'),
            true,
        },
        {
            QStringLiteral("builtin-id-card"),
            QStringLiteral("身份证号"),
            PiiRuleKind::IdCard,
            QStringLiteral("(?:id_?card|identity_?(?:no|num|card)|cert_?(?:no|num)|national_?id|citizen_?id|ssn|身份证)"),
            defaultIdCardValuePattern(),
            4,
            4,
            QLatin1Char('*'),
            true,
        },
        {
            QStringLiteral("builtin-email"),
            QStringLiteral("电子邮箱"),
            PiiRuleKind::Email,
            QStringLiteral("(?:e_?mail|mail_?addr(?:ess)?|邮箱)"),
            defaultEmailValuePattern(),
            1,
            0,
            QLatin1Char('*'),
            true,
        },
        {
            QStringLiteral("builtin-bank-card"),
            QStringLiteral("银行卡号"),
            PiiRuleKind::BankCard,
            QStringLiteral("(?:bank_?(?:card|acct|account)|card_?(?:no|num(?:ber)?)|acct_?no|account_?no|银行卡)"),
            defaultBankCardValuePattern(),
            4,
            4,
            QLatin1Char('*'),
            true,
        },
        {
            QStringLiteral("builtin-secret-token"),
            QStringLiteral("密钥与令牌"),
            PiiRuleKind::SecretToken,
            QStringLiteral("(?:pass(?:word|wd)?|pwd|secret|token|api_?key|access_?key|private_?key|auth_?key|credential|密钥|密码|口令)"),
            defaultTokenValuePattern(),
            0,
            0,
            QLatin1Char('*'),
            true,
        },
    };
    return config;
}

QJsonObject piiMaskingConfigToJson(const PiiMaskingConfig &config) {
    QJsonArray rulesArray;
    for (const auto &rule : config.rules) {
        const QChar ch = rule.maskChar.isNull() ? QLatin1Char('*') : rule.maskChar;
        rulesArray.append(QJsonObject{
            {QStringLiteral("id"), rule.id},
            {QStringLiteral("name"), rule.name},
            {QStringLiteral("kind"), piiRuleKindKey(rule.kind)},
            {QStringLiteral("columnNamePattern"), rule.columnNamePattern},
            {QStringLiteral("valueRegex"), rule.valueRegex},
            {QStringLiteral("keepPrefix"), qBound(0, rule.keepPrefix, 64)},
            {QStringLiteral("keepSuffix"), qBound(0, rule.keepSuffix, 64)},
            {QStringLiteral("maskChar"), QString(ch)},
            {QStringLiteral("enabled"), rule.enabled},
        });
    }
    return QJsonObject{
        {QStringLiteral("version"), 1},
        {QStringLiteral("enabled"), config.enabled},
        {QStringLiteral("rules"), rulesArray},
    };
}

PiiMaskingConfig piiMaskingConfigFromJson(const QJsonObject &obj) {
    if (obj.isEmpty() || !obj.contains(QStringLiteral("rules")) || !obj.value(QStringLiteral("rules")).isArray())
        return defaultPiiMaskingConfig();

    PiiMaskingConfig config;
    config.enabled = obj.value(QStringLiteral("enabled")).toBool(true);
    const QJsonArray arr = obj.value(QStringLiteral("rules")).toArray();
    const int limit = qMin(arr.size(), kMaxLoadedRules);
    config.rules.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        const QJsonValue &entry = arr.at(i);
        if (!entry.isObject())
            continue;
        const QJsonObject ro = entry.toObject();
        PiiMaskRule rule;
        rule.id = ro.value(QStringLiteral("id")).toString();
        rule.name = ro.value(QStringLiteral("name")).toString();
        rule.kind = piiRuleKindFromKey(ro.value(QStringLiteral("kind")).toString());
        rule.columnNamePattern = ro.value(QStringLiteral("columnNamePattern")).toString();
        rule.valueRegex = ro.value(QStringLiteral("valueRegex")).toString();
        rule.keepPrefix = qBound(0, ro.value(QStringLiteral("keepPrefix")).toInt(3), 64);
        rule.keepSuffix = qBound(0, ro.value(QStringLiteral("keepSuffix")).toInt(4), 64);
        const QString maskStr = ro.value(QStringLiteral("maskChar")).toString();
        rule.maskChar = maskStr.isEmpty() ? QLatin1Char('*') : maskStr.at(0);
        rule.enabled = ro.value(QStringLiteral("enabled")).toBool(true);
        config.rules.push_back(rule);
    }
    return config;
}

bool loadPiiMaskingConfig(const QString &filePath, PiiMaskingConfig &out, QString *error) {
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = file.errorString();
        return false;
    }
    const QByteArray bytes = file.read(kMaxConfigFileBytes + 1);
    if (file.error() != QFileDevice::NoError) {
        if (error)
            *error = file.errorString();
        return false;
    }
    if (bytes.size() > kMaxConfigFileBytes) {
        if (error)
            *error = QStringLiteral("脱敏配置文件超过 1 MiB 上限");
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = parseError.error != QJsonParseError::NoError
                         ? parseError.errorString()
                         : QStringLiteral("脱敏配置格式无效");
        return false;
    }
    const QJsonObject obj = doc.object();
    if (!obj.contains(QStringLiteral("rules")) || !obj.value(QStringLiteral("rules")).isArray()) {
        if (error)
            *error = QStringLiteral("脱敏配置缺少 rules 数组");
        return false;
    }
    out = piiMaskingConfigFromJson(obj);
    return true;
}

bool savePiiMaskingConfig(const QString &filePath, const PiiMaskingConfig &config, QString *error) {
    const QFileInfo info(filePath);
    if (!info.absolutePath().isEmpty()) {
        QDir dir;
        if (!dir.mkpath(info.absolutePath())) {
            if (error)
                *error = QStringLiteral("无法创建配置目录");
            return false;
        }
    }
    const QByteArray bytes = QJsonDocument(piiMaskingConfigToJson(config)).toJson(QJsonDocument::Indented);
    if (bytes.size() > kMaxConfigFileBytes) {
        if (error)
            *error = QStringLiteral("脱敏配置超过 1 MiB 上限");
        return false;
    }
    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        if (error)
            *error = file.errorString();
        return false;
    }
    return true;
}

QString maskStringValue(const QString &raw,
                        PiiRuleKind kind,
                        int keepPrefix,
                        int keepSuffix,
                        QChar maskChar) {
    if (raw.isEmpty())
        return raw;

    switch (kind) {
    case PiiRuleKind::SecretToken:
        return QStringLiteral("[已脱敏]");
    case PiiRuleKind::Email:
        return maskEmailValue(raw, keepPrefix, keepSuffix, maskChar);
    case PiiRuleKind::BankCard:
        return maskBankCardValue(raw, keepPrefix, keepSuffix, maskChar);
    case PiiRuleKind::MobilePhone:
    case PiiRuleKind::IdCard:
    case PiiRuleKind::CustomRegex:
        break;
    }
    return maskPrefixSuffix(raw, keepPrefix, keepSuffix, maskChar);
}

QVariant maskCellValue(const QString &columnName,
                       const QVariant &value,
                       const PiiMaskingConfig &config,
                       bool *maskedOut) {
    if (maskedOut)
        *maskedOut = false;
    if (!config.enabled || !value.isValid() || value.isNull())
        return value;

    const auto compiled = compileRules(config);
    for (const auto &entry : compiled) {
        if (entry.hasColPattern && entry.colRegex.match(columnName).hasMatch()) {
            bool matched = false;
            const QVariant masked = applyCompiledRuleToCell(entry, true, value, &matched);
            if (matched) {
                if (maskedOut)
                    *maskedOut = true;
                return masked;
            }
        }
    }
    for (const auto &entry : compiled) {
        if (!entry.hasColPattern && entry.hasValPattern) {
            bool matched = false;
            const QVariant masked = applyCompiledRuleToCell(entry, false, value, &matched);
            if (matched) {
                if (maskedOut)
                    *maskedOut = true;
                return masked;
            }
        }
    }
    return value;
}

QueryResult maskQueryResult(const QueryResult &input, const PiiMaskingConfig &config) {
    const auto compiled = compileRules(config);
    if (compiled.isEmpty())
        return input;
    return maskQueryResultImpl(input, compiled, 0);
}

QString maskSqlOrTextForAi(const QString &text, const PiiMaskingConfig &config, int maxBytes) {
    if (maxBytes <= 0 || text.isEmpty())
        return {};

    // Cap input characters before regex scanning to keep work bounded even on huge scripts.
    const int charLimit = qMin(text.size(), maxBytes + 256);
    QString result = text.left(charLimit);

    if (config.enabled) {
        auto applyKind = [&](PiiRuleKind targetKind, const QString &fallbackPattern) {
            for (const auto &rule : config.rules) {
                if (!rule.enabled || rule.kind != targetKind)
                    continue;
                const QString pattern = rule.valueRegex.trimmed().isEmpty() ? fallbackPattern : rule.valueRegex.trimmed();
                if (pattern.isEmpty())
                    continue;
                const QRegularExpression regex(pattern);
                if (!regex.isValid())
                    continue;
                result = replaceRegexMatches(
                    result, regex, rule.kind, rule.keepPrefix, rule.keepSuffix, rule.maskChar);
            }
        };

        bool secretTokenEnabled = false;
        for (const auto &rule : config.rules) {
            if (rule.enabled && rule.kind == PiiRuleKind::SecretToken) {
                secretTokenEnabled = true;
                break;
            }
        }

        // Order matters: tokens -> SQL credential literals -> emails -> ID cards -> bank cards -> phones -> custom.
        applyKind(PiiRuleKind::SecretToken, defaultTokenValuePattern());
        if (secretTokenEnabled)
            result = redactSqlCredentialLiterals(result);
        applyKind(PiiRuleKind::Email, defaultEmailValuePattern());
        applyKind(PiiRuleKind::IdCard, defaultIdCardValuePattern());
        applyKind(PiiRuleKind::BankCard, defaultBankCardValuePattern());
        applyKind(PiiRuleKind::MobilePhone, defaultMobileValuePattern());
        applyKind(PiiRuleKind::CustomRegex, QString());
    }

    return truncateUtf8Bounded(result, maxBytes);
}

} // namespace quesail
