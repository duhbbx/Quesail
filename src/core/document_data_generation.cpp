#include "quesail/document_data_generation.hpp"

#include "generation_regex.hpp"
#include "generation_rules.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/i18n.hpp"
#include "quesail/result_export.hpp"
#include "quesail/search_index.hpp"
#include "quesail/table_actions.hpp"

#include <QDate>
#include <QDateTime>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>
#include <QTime>
#include <QTimeZone>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <random>

namespace quesail {
namespace {

constexpr qint64 kMaxGeneratedDocs = 100000;
constexpr int kMaxBatchDocs = 5000;
constexpr int kMaxScriptOutputBytes = 8 * 1024 * 1024;
constexpr int kPreviewDocCount = 5;

const QVector<QPair<QString, QString>> &docRuleCatalog() {
    static const QVector<QPair<QString, QString>> items{
        {QStringLiteral("sequence"), QStringLiteral("递增整数")},
        {QStringLiteral("number"), QStringLiteral("数值分布")},
        {QStringLiteral("boolean"), QStringLiteral("布尔值")},
        {QStringLiteral("name"), QStringLiteral("随机姓名")},
        {QStringLiteral("email"), QStringLiteral("电子邮箱")},
        {QStringLiteral("phone"), QStringLiteral("手机号码")},
        {QStringLiteral("uuid"), QStringLiteral("UUID v4")},
        {QStringLiteral("ip"), QStringLiteral("IPv4 地址")},
        {QStringLiteral("geo_point"), QStringLiteral("地理坐标")},
        {QStringLiteral("temporal"), QStringLiteral("日期 / 时间分布")},
        {QStringLiteral("choice"), QStringLiteral("加权候选值")},
        {QStringLiteral("regex"), QStringLiteral("正则文本")},
        {QStringLiteral("series"), QStringLiteral("文本加序号")},
        {QStringLiteral("tags"), QStringLiteral("标签数组")},
        {QStringLiteral("constant"), QStringLiteral("固定值")},
        {QStringLiteral("null"), QStringLiteral("空值 (null)")}
    };
    return items;
}

QString pickWeightedChoice(const QString &spec, std::mt19937_64 &rng, const QString &fallback) {
    struct Entry {
        QString text;
        double weight = 1.0;
    };
    QVector<Entry> entries;
    double total = 0.0;
    const auto parts = spec.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    for (const auto &rawPart : parts) {
        const auto part = rawPart.trimmed();
        if (part.isEmpty()) continue;
        const int atPos = part.lastIndexOf(QLatin1Char('@'));
        QString label = part;
        double w = 1.0;
        if (atPos > 0) {
            bool ok = false;
            const double parsed = part.mid(atPos + 1).trimmed().toDouble(&ok);
            if (ok && parsed >= 0.0) {
                label = part.left(atPos).trimmed();
                w = parsed;
            }
        }
        if (w <= 0.0) continue;
        entries.push_back({label, w});
        total += w;
    }
    if (entries.isEmpty() || total <= 0.0)
        return fallback;
    std::uniform_real_distribution<double> dist(0.0, total);
    double r = dist(rng);
    for (const auto &entry : entries) {
        r -= entry.weight;
        if (r <= 0.0)
            return entry.text;
    }
    return entries.back().text;
}

bool isFloatLikeType(const QString &fieldType) {
    const auto low = fieldType.trimmed().toLower();
    return low == QLatin1String("double") || low == QLatin1String("float") ||
           low == QLatin1String("half_float") || low == QLatin1String("scaled_float") ||
           low == QLatin1String("decimal") || low == QLatin1String("number");
}

QJsonValue generateNumericValue(const QString &param,
                                const QString &fieldType,
                                std::mt19937_64 &rng) {
    double low = 1.0;
    double high = 1000.0;
    bool integerMode = !isFloatLikeType(fieldType);
    const auto cleaned = param.trimmed();
    const int sep = cleaned.indexOf(QStringLiteral(".."));
    if (sep >= 0) {
        bool ok1 = false, ok2 = false;
        const QString left = cleaned.left(sep).trimmed();
        const QString right = cleaned.mid(sep + 2).section(QLatin1Char('@'), 0, 0).trimmed();
        const double d1 = left.toDouble(&ok1);
        const double d2 = right.toDouble(&ok2);
        if (ok1 && ok2) {
            low = std::min(d1, d2);
            high = std::max(d1, d2);
            if (left.contains(QLatin1Char('.')) || right.contains(QLatin1Char('.')))
                integerMode = false;
        }
    }
    if (integerMode) {
        const qint64 a = qint64(std::llround(low));
        const qint64 b = qint64(std::llround(high));
        std::uniform_int_distribution<qint64> dist(std::min(a, b), std::max(a, b));
        return QJsonValue(dist(rng));
    }
    std::uniform_real_distribution<double> dist(low, high);
    return QJsonValue(std::round(dist(rng) * 100.0) / 100.0);
}

QTimeZone utcTimeZone() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
    return QTimeZone::utc();
#else
    return QTimeZone(0);
#endif
}

QJsonValue generateTemporalValue(const QString &param, DataGenerationTargetKind targetKind, std::mt19937_64 &rng) {
    const QTimeZone utc = utcTimeZone();
    qint64 startSecs = QDateTime(QDate::currentDate().addDays(-30), QTime(0, 0), utc).toSecsSinceEpoch();
    qint64 endSecs = QDateTime(QDate::currentDate(), QTime(23, 59, 59), utc).toSecsSinceEpoch();
    const int sep = param.indexOf(QStringLiteral(".."));
    if (sep >= 0) {
        auto parseInstant = [&utc](const QString &s, bool endOfDay) -> std::optional<qint64> {
            const auto t = s.trimmed();
            const QDate d = QDate::fromString(t, Qt::ISODate);
            if (d.isValid() && t.size() <= 10)
                return QDateTime(d, endOfDay ? QTime(23, 59, 59) : QTime(0, 0), utc).toSecsSinceEpoch();
            QDateTime dt = QDateTime::fromString(t, Qt::ISODate);
            if (dt.isValid())
                return dt.toUTC().toSecsSinceEpoch();
            return std::nullopt;
        };
        const auto s1 = parseInstant(param.left(sep), false);
        const auto s2 = parseInstant(param.mid(sep + 2), true);
        if (s1 && s2) {
            startSecs = std::min(*s1, *s2);
            endSecs = std::max(*s1, *s2);
        }
    }
    std::uniform_int_distribution<qint64> dist(startSecs, std::max(startSecs, endSecs));
    const QDateTime generated = QDateTime::fromSecsSinceEpoch(dist(rng), utc);
    if (targetKind == DataGenerationTargetKind::Relational)
        return generated.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    return generated.toString(Qt::ISODate);
}

void setNestedJsonPath(QJsonObject &root, const QString &path, const QJsonValue &value) {
    const auto parts = path.split(QLatin1Char('.'), Qt::SkipEmptyParts);
    if (parts.isEmpty()) return;
    if (parts.size() == 1) {
        root.insert(parts.front(), value);
        return;
    }
    // Descend recursively with bounded copy-on-write on Qt QJsonObject values.
    const auto applyPath = [](auto &self, QJsonObject &obj, const QStringList &segments, int idx, const QJsonValue &val) -> void {
        const QString &key = segments.at(idx);
        if (idx + 1 == segments.size()) {
            obj.insert(key, val);
            return;
        }
        QJsonObject child = obj.value(key).toObject();
        self(self, child, segments, idx + 1, val);
        obj.insert(key, child);
    };
    applyPath(applyPath, root, parts, 0, value);
}

QString generateDocumentId(DocumentIdStrategy strategy, const QString &prefix, qint64 seq, std::mt19937_64 &rng) {
    switch (strategy) {
    case DocumentIdStrategy::ServerAuto:
        return {};
    case DocumentIdStrategy::UuidV4: {
        // Deterministic UUID v4 derived from rng so repeated seeds reproduce identical docs.
        const quint64 hi = rng();
        const quint64 lo = rng();
        const QString hex = QStringLiteral("%1%2")
                                .arg((hi & 0xffffffffffff0fffULL) | 0x0000000000004000ULL, 16, 16, QLatin1Char('0'))
                                .arg((lo & 0x3fffffffffffffffULL) | 0x8000000000000000ULL, 16, 16, QLatin1Char('0'));
        return hex.mid(0, 8) + QLatin1Char('-') + hex.mid(8, 4) + QLatin1Char('-') +
               hex.mid(12, 4) + QLatin1Char('-') + hex.mid(16, 4) + QLatin1Char('-') + hex.mid(20, 12);
    }
    case DocumentIdStrategy::Ulid:
        return generateAutoRecordId(AutoIdKind::Ulid);
    case DocumentIdStrategy::SequentialInt:
        return QString::number(seq + 1);
    case DocumentIdStrategy::SequentialPrefix:
        return (prefix.isEmpty() ? QStringLiteral("doc_") : prefix) + QString::number(seq + 1);
    }
    return {};
}

QString extractNestedRoutingValue(const QJsonObject &doc, const QString &path) {
    const auto parts = path.trimmed().split(QLatin1Char('.'), Qt::SkipEmptyParts);
    if (parts.isEmpty()) return {};
    QJsonValue cur(doc);
    for (const auto &seg : parts) {
        if (!cur.isObject()) return {};
        cur = cur.toObject().value(seg);
    }
    if (cur.isString()) return cur.toString();
    if (cur.isDouble()) return QString::number(cur.toVariant().toLongLong());
    return {};
}

QString defaultRuleForFieldHint(const QString &name, const QString &type, QString *paramOut) {
    const auto n = name.trimmed().toLower();
    const auto t = type.trimmed().toLower();
    if (t == QLatin1String("boolean") || t == QLatin1String("bool") ||
        n == QLatin1String("active") || n == QLatin1String("enabled") || n.startsWith(QLatin1String("is_"))) {
        if (paramOut) *paramOut = QStringLiteral("70");
        return QStringLiteral("boolean");
    }
    if (t == QLatin1String("geo_point") || n == QLatin1String("location") || n == QLatin1String("geo")) {
        if (paramOut) *paramOut = QStringLiteral("31.2304,121.4737");
        return QStringLiteral("geo_point");
    }
    if (t == QLatin1String("ip") || n == QLatin1String("ip") || n.endsWith(QLatin1String("_ip")) || n == QLatin1String("client_ip")) {
        if (paramOut) *paramOut = QStringLiteral("10.0.0.0/16");
        return QStringLiteral("ip");
    }
    if (t == QLatin1String("date") || n.contains(QLatin1String("time")) || n.contains(QLatin1String("date")) ||
        n.endsWith(QLatin1String("_at"))) {
        if (paramOut) *paramOut = documentGenerationRuleExample(QStringLiteral("temporal"));
        return QStringLiteral("temporal");
    }
    if (n.contains(QLatin1String("email")) || n.contains(QLatin1String("mail"))) {
        if (paramOut) *paramOut = QStringLiteral("example.com");
        return QStringLiteral("email");
    }
    if (n.contains(QLatin1String("phone")) || n.contains(QLatin1String("mobile")) || n.contains(QLatin1String("tel"))) {
        if (paramOut) *paramOut = QStringLiteral("138");
        return QStringLiteral("phone");
    }
    if (n == QLatin1String("uuid") || n == QLatin1String("trace_id") || n == QLatin1String("request_id")) {
        if (paramOut) paramOut->clear();
        return QStringLiteral("uuid");
    }
    if (n == QLatin1String("tags") || n == QLatin1String("labels") || t == QLatin1String("array")) {
        if (paramOut) *paramOut = QStringLiteral("search;hot;vip;promo;new");
        return QStringLiteral("tags");
    }
    if (n == QLatin1String("status") || n == QLatin1String("state") || n == QLatin1String("level")) {
        if (paramOut) *paramOut = QStringLiteral("active@60;pending@25;closed@15");
        return QStringLiteral("choice");
    }
    if (n.endsWith(QLatin1String("name")) || n == QLatin1String("author") || n == QLatin1String("owner")) {
        if (paramOut) *paramOut = QStringLiteral("中文");
        return QStringLiteral("name");
    }
    if (isFloatLikeType(t) || n.contains(QLatin1String("price")) || n.contains(QLatin1String("amount")) ||
        n.contains(QLatin1String("score")) || n.contains(QLatin1String("total"))) {
        if (paramOut) *paramOut = QStringLiteral("10..999.99");
        return QStringLiteral("number");
    }
    if (t == QLatin1String("long") || t == QLatin1String("integer") || t == QLatin1String("int") ||
        t == QLatin1String("short") || t == QLatin1String("byte") || t == QLatin1String("int32") ||
        t == QLatin1String("int64")) {
        if (paramOut) *paramOut = (n == QLatin1String("age")) ? QStringLiteral("18..65") : QStringLiteral("1..10000");
        return QStringLiteral("number");
    }
    if (n.endsWith(QLatin1String("_id")) || n == QLatin1String("seq")) {
        if (paramOut) *paramOut = QStringLiteral("1");
        return QStringLiteral("sequence");
    }
    if (paramOut) *paramOut = name.trimmed() + QLatin1Char('_');
    return QStringLiteral("series");
}

QJsonValue generateFieldValue(const DocumentFieldSpec &field,
                              DataGenerationTargetKind targetKind,
                              qint64 seq,
                              std::mt19937_64 &rng) {
    if (field.nullPercent > 0) {
        std::uniform_int_distribution<int> pct(1, 100);
        if (pct(rng) <= qBound(0, field.nullPercent, 100))
            return QJsonValue(QJsonValue::Null);
    }

    const QString rule = field.ruleKind.trimmed().toLower();
    const QString param = field.ruleParam.trimmed();
    if (rule == QLatin1String("null"))
        return QJsonValue(QJsonValue::Null);
    if (rule == QLatin1String("sequence")) {
        bool ok = false;
        const qint64 start = param.isEmpty() ? 1 : param.toLongLong(&ok);
        return QJsonValue((ok ? start : 1) + seq);
    }
    if (rule == QLatin1String("number"))
        return generateNumericValue(param.isEmpty() ? QStringLiteral("1..1000") : param, field.fieldType, rng);
    if (rule == QLatin1String("boolean")) {
        bool ok = false;
        const int pct = param.isEmpty() ? 50 : qBound(0, param.toInt(&ok), 100);
        std::uniform_int_distribution<int> dist(1, 100);
        return QJsonValue(dist(rng) <= (ok ? pct : 50));
    }
    if (rule == QLatin1String("name")) {
        TableColumn col;
        col.name = field.name;
        col.type = QStringLiteral("VARCHAR(120)");
        const auto ftype = generation::fieldType(col, DatabaseKind::Unknown);
        const QString val = (param.compare(QLatin1String("en"), Qt::CaseInsensitive) == 0 ||
                             param.compare(QStringLiteral("英文"), Qt::CaseInsensitive) == 0)
            ? QStringLiteral("英文")
            : QStringLiteral("中文");
        const auto prepared = generation::prepareRule(
            col, ftype, DatabaseKind::Unknown, {},
            QJsonObject{{QStringLiteral("kind"), QStringLiteral("name")}, {QStringLiteral("value"), val}});
        return prepared.generate ? QJsonValue(prepared.generate(seq, rng).toString()) : QJsonValue(QStringLiteral("Sample Name"));
    }
    if (rule == QLatin1String("email")) {
        const QString domain = param.isEmpty() ? QStringLiteral("example.com") : param;
        std::uniform_int_distribution<int> d(100, 99999);
        return QStringLiteral("user_%1_%2@%3")
            .arg(seq + 1)
            .arg(d(rng))
            .arg(domain);
    }
    if (rule == QLatin1String("phone")) {
        const QString prefix = param.isEmpty() ? QStringLiteral("138") : param.left(5);
        std::uniform_int_distribution<int> d1(1000, 9999);
        std::uniform_int_distribution<int> d2(1000, 9999);
        return prefix + QString::number(d1(rng)) + QString::number(d2(rng));
    }
    if (rule == QLatin1String("uuid"))
        return generateDocumentId(DocumentIdStrategy::UuidV4, {}, seq, rng);
    if (rule == QLatin1String("ip")) {
        const QString base = param.section(QLatin1Char('/'), 0, 0);
        const QStringList octets = base.split(QLatin1Char('.'));
        std::uniform_int_distribution<int> d(1, 254);
        const int a = octets.size() >= 1 && octets.at(0).toInt() > 0 ? octets.at(0).toInt() : 10;
        const int b = octets.size() >= 2 && octets.at(1).toInt() > 0 ? octets.at(1).toInt() : d(rng);
        return QStringLiteral("%1.%2.%3.%4").arg(a).arg(b).arg(d(rng)).arg(d(rng));
    }
    if (rule == QLatin1String("geo_point")) {
        double centerLat = 31.2304;
        double centerLon = 121.4737;
        const auto coords = param.split(QLatin1Char(','));
        if (coords.size() == 2) {
            bool okLat = false, okLon = false;
            const double lat = coords.at(0).trimmed().toDouble(&okLat);
            const double lon = coords.at(1).trimmed().toDouble(&okLon);
            if (okLat && okLon) {
                centerLat = lat;
                centerLon = lon;
            }
        }
        std::uniform_real_distribution<double> jitter(-0.25, 0.25);
        const double lat = std::round((centerLat + jitter(rng)) * 100000.0) / 100000.0;
        const double lon = std::round((centerLon + jitter(rng)) * 100000.0) / 100000.0;
        if (targetKind == DataGenerationTargetKind::MongoDb) {
            return QJsonObject{
                {QStringLiteral("type"), QStringLiteral("Point")},
                {QStringLiteral("coordinates"), QJsonArray{lon, lat}}
            };
        }
        return QJsonObject{{QStringLiteral("lat"), lat}, {QStringLiteral("lon"), lon}};
    }
    if (rule == QLatin1String("temporal"))
        return generateTemporalValue(param, targetKind, rng);
    if (rule == QLatin1String("choice"))
        return pickWeightedChoice(param.isEmpty() ? QStringLiteral("active@60;pending@40") : param,
                                  rng, QStringLiteral("active"));
    if (rule == QLatin1String("regex")) {
        try {
            const generation::Regex re(param.isEmpty() ? QStringLiteral("[A-Z]{2}-[0-9]{4}") : param);
            return re.generate(rng, 64);
        } catch (...) {
            return QStringLiteral("RE-%1").arg(seq + 1);
        }
    }
    if (rule == QLatin1String("tags")) {
        QStringList pool = (param.isEmpty() ? QStringLiteral("search;hot;vip;new") : param)
                               .split(QLatin1Char(';'), Qt::SkipEmptyParts);
        if (pool.isEmpty()) pool << QStringLiteral("tag");
        std::uniform_int_distribution<int> countDist(1, qMin(3, int(pool.size())));
        std::uniform_int_distribution<int> pickDist(0, int(pool.size()) - 1);
        const int take = countDist(rng);
        QJsonArray arr;
        QSet<QString> used;
        for (int i = 0; i < take * 2 && arr.size() < take; ++i) {
            const QString cand = pool.at(pickDist(rng)).trimmed();
            if (!cand.isEmpty() && !used.contains(cand)) {
                used.insert(cand);
                arr.append(cand);
            }
        }
        return arr;
    }
    if (rule == QLatin1String("constant")) {
        if (field.fieldType == QLatin1String("boolean"))
            return QJsonValue(param.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0);
        if (isFloatLikeType(field.fieldType)) {
            bool ok = false;
            const double v = param.toDouble(&ok);
            if (ok) return QJsonValue(v);
        }
        if (field.fieldType == QLatin1String("long") || field.fieldType == QLatin1String("integer")) {
            bool ok = false;
            const qint64 v = param.toLongLong(&ok);
            if (ok) return QJsonValue(v);
        }
        return QJsonValue(param);
    }
    const QString stem = param.isEmpty() ? (field.name + QLatin1Char('_')) : param;
    return stem + QString::number(seq + 1);
}

QString mongoTypeNameFromJsonValue(const QJsonValue &val) {
    if (val.isBool()) return QStringLiteral("boolean");
    if (val.isDouble()) {
        const double d = val.toDouble();
        return std::floor(d) == d ? QStringLiteral("long") : QStringLiteral("double");
    }
    if (val.isArray()) return QStringLiteral("array");
    if (val.isObject()) return QStringLiteral("object");
    return QStringLiteral("keyword");
}

} // namespace

DataGenerationTargetKind dataGenerationTargetKind(DatabaseKind kind) {
    if (supportsSearchIndexManagement(kind))
        return DataGenerationTargetKind::Elasticsearch;
    if (isMongoFamily(kind))
        return DataGenerationTargetKind::MongoDb;
    return DataGenerationTargetKind::Relational;
}

bool supportsUnifiedDataGeneration(DatabaseKind kind) {
    return supportsSearchIndexManagement(kind) || isMongoFamily(kind) ||
           supportsTableAction(kind, TableAction::GenerateData);
}

QStringList documentGenerationRuleKeys() {
    QStringList keys;
    for (const auto &item : docRuleCatalog())
        keys << item.first;
    return keys;
}

QStringList documentGenerationRuleLabels() {
    QStringList labels;
    for (const auto &item : docRuleCatalog())
        labels << item.second;
    return labels;
}

QString documentGenerationRuleExample(const QString &ruleKind, const QString &fieldType) {
    const auto k = ruleKind.trimmed().toLower();
    if (k == QLatin1String("sequence")) return QStringLiteral("1");
    if (k == QLatin1String("number"))
        return isFloatLikeType(fieldType) ? QStringLiteral("10..999.99") : QStringLiteral("1..1000");
    if (k == QLatin1String("boolean")) return QStringLiteral("70");
    if (k == QLatin1String("name")) return QStringLiteral("中文");
    if (k == QLatin1String("email")) return QStringLiteral("example.com");
    if (k == QLatin1String("phone")) return QStringLiteral("138");
    if (k == QLatin1String("ip")) return QStringLiteral("10.0.0.0/16");
    if (k == QLatin1String("geo_point")) return QStringLiteral("31.2304,121.4737");
    if (k == QLatin1String("temporal")) {
        const QDate today = QDate::currentDate();
        return today.addDays(-29).toString(Qt::ISODate) + QStringLiteral("..") + today.toString(Qt::ISODate);
    }
    if (k == QLatin1String("choice")) return QStringLiteral("active@60;pending@25;closed@15");
    if (k == QLatin1String("regex")) return QStringLiteral("[A-Z]{2}-[0-9]{4}");
    if (k == QLatin1String("series")) return QStringLiteral("item_");
    if (k == QLatin1String("tags")) return QStringLiteral("search;hot;vip;new");
    if (k == QLatin1String("constant")) return QStringLiteral("sample");
    return {};
}

QVector<DocumentFieldSpec> inferElasticsearchFieldsFromMapping(const QJsonObject &mappingJson,
                                                               const QString &indexName) {
    QJsonObject mappingsObj;
    if (!indexName.isEmpty() && mappingJson.contains(indexName))
        mappingsObj = mappingJson.value(indexName).toObject().value(QLatin1String("mappings")).toObject();
    if (mappingsObj.isEmpty() && mappingJson.contains(QLatin1String("mappings")))
        mappingsObj = mappingJson.value(QLatin1String("mappings")).toObject();
    if (mappingsObj.isEmpty() && !mappingJson.isEmpty()) {
        const auto firstVal = mappingJson.constBegin().value();
        if (firstVal.isObject() && firstVal.toObject().contains(QLatin1String("mappings")))
            mappingsObj = firstVal.toObject().value(QLatin1String("mappings")).toObject();
    }
    const QJsonObject props = mappingsObj.value(QLatin1String("properties")).toObject();
    QVector<DocumentFieldSpec> out;
    QSet<QString> seen;

    const auto walk = [&](auto &self, const QJsonObject &nodeProps, const QString &prefix, int depth) -> void {
        if (depth > 4 || out.size() >= 128) return;
        for (auto it = nodeProps.constBegin(); it != nodeProps.constEnd(); ++it) {
            if (out.size() >= 128) break;
            const QString path = prefix.isEmpty() ? it.key() : (prefix + QLatin1Char('.') + it.key());
            const QJsonObject def = it.value().toObject();
            const QJsonObject subProps = def.value(QLatin1String("properties")).toObject();
            if (!subProps.isEmpty()) {
                self(self, subProps, path, depth + 1);
                continue;
            }
            if (seen.contains(path)) continue;
            seen.insert(path);
            DocumentFieldSpec spec;
            spec.name = path;
            spec.fieldType = def.value(QLatin1String("type")).toString(QStringLiteral("keyword"));
            spec.ruleKind = defaultRuleForFieldHint(path, spec.fieldType, &spec.ruleParam);
            out.push_back(std::move(spec));
        }
    };
    walk(walk, props, {}, 0);
    return out;
}

QVector<DocumentFieldSpec> inferMongoFieldsFromSample(const QVector<QJsonObject> &sampleDocs) {
    QVector<DocumentFieldSpec> out;
    QSet<QString> seen;

    const auto collect = [&](auto &self, const QJsonObject &doc, const QString &prefix, int depth) -> void {
        if (depth > 3 || out.size() >= 128) return;
        for (auto it = doc.constBegin(); it != doc.constEnd(); ++it) {
            if (out.size() >= 128) break;
            if (depth == 0 && it.key() == QLatin1String("_id")) continue;
            const QString path = prefix.isEmpty() ? it.key() : (prefix + QLatin1Char('.') + it.key());
            const QJsonValue &val = it.value();
            if (val.isObject()) {
                const QJsonObject sub = val.toObject();
                // Preserve Mongo Extended JSON wrappers ($oid, $date, $uuid) as leaf fields.
                bool extendedWrapper = false;
                for (auto subIt = sub.constBegin(); subIt != sub.constEnd(); ++subIt) {
                    if (subIt.key().startsWith(QLatin1Char('$'))) {
                        extendedWrapper = true;
                        break;
                    }
                }
                if (!extendedWrapper && !sub.isEmpty()) {
                    self(self, sub, path, depth + 1);
                    continue;
                }
            }
            if (seen.contains(path)) continue;
            seen.insert(path);
            DocumentFieldSpec spec;
            spec.name = path;
            spec.fieldType = mongoTypeNameFromJsonValue(val);
            spec.ruleKind = defaultRuleForFieldHint(path, spec.fieldType, &spec.ruleParam);
            out.push_back(std::move(spec));
        }
    };

    for (const auto &doc : sampleDocs)
        collect(collect, doc, {}, 0);
    return out;
}

QVector<DocumentFieldSpec> defaultDocumentFieldSpecs(DatabaseKind kind) {
    Q_UNUSED(kind);
    return {
        {QStringLiteral("title"), QStringLiteral("text"), QStringLiteral("series"), QStringLiteral("item_"), 0},
        {QStringLiteral("status"), QStringLiteral("keyword"), QStringLiteral("choice"), QStringLiteral("active@60;pending@25;closed@15"), 0},
        {QStringLiteral("amount"), QStringLiteral("double"), QStringLiteral("number"), QStringLiteral("10..999.99"), 0},
        {QStringLiteral("customer.name"), QStringLiteral("keyword"), QStringLiteral("name"), QStringLiteral("中文"), 0},
        {QStringLiteral("customer.email"), QStringLiteral("keyword"), QStringLiteral("email"), QStringLiteral("example.com"), 0},
        {QStringLiteral("tags"), QStringLiteral("keyword"), QStringLiteral("tags"), QStringLiteral("search;hot;vip;new"), 0},
        {QStringLiteral("active"), QStringLiteral("boolean"), QStringLiteral("boolean"), QStringLiteral("80"), 0},
        {QStringLiteral("created_at"), QStringLiteral("date"), QStringLiteral("temporal"), documentGenerationRuleExample(QStringLiteral("temporal")), 0}
    };
}

QVector<QJsonObject> generateDocumentBatch(const DocumentGenerationSpec &spec,
                                           qint64 startIndex,
                                           int count) {
    QVector<QJsonObject> out;
    if (count <= 0 || spec.fields.isEmpty()) return out;
    out.reserve(count);
    for (int i = 0; i < count; ++i) {
        const qint64 seq = startIndex + i;
        std::mt19937_64 rng(spec.seed ^ (quint64(seq + 1) * 0x9e3779b97f4a7c15ULL));
        QJsonObject doc;
        for (const auto &field : spec.fields) {
            if (field.name.trimmed().isEmpty()) continue;
            setNestedJsonPath(doc, field.name.trimmed(),
                              generateFieldValue(field, spec.targetKind, seq, rng));
        }
        out.push_back(std::move(doc));
    }
    return out;
}

QString formatElasticsearchBulkNdjson(const QString &index,
                                      const QVector<QJsonObject> &docs,
                                      const DocumentGenerationSpec &spec,
                                      qint64 startIndex) {
    const QString targetIndex = index.trimmed().isEmpty() ? QStringLiteral("sample_index") : index.trimmed();
    QString out;
    out.reserve(docs.size() * 192);
    for (int i = 0; i < docs.size(); ++i) {
        const qint64 seq = startIndex + i;
        std::mt19937_64 idRng((spec.seed + 17ULL) ^ (quint64(seq + 1) * 0xbf58476d1ce4e5b9ULL));
        QJsonObject actionBody;
        actionBody.insert(QStringLiteral("_index"), targetIndex);
        const QString docId = generateDocumentId(spec.idStrategy, spec.idPrefix, seq, idRng);
        if (!docId.isEmpty())
            actionBody.insert(QStringLiteral("_id"), docId);
        if (!spec.esRoutingField.trimmed().isEmpty()) {
            const QString routing = extractNestedRoutingValue(docs.at(i), spec.esRoutingField);
            if (!routing.isEmpty())
                actionBody.insert(QStringLiteral("routing"), routing);
        }
        const QJsonObject metaLine{{QStringLiteral("index"), actionBody}};
        out += QString::fromUtf8(QJsonDocument(metaLine).toJson(QJsonDocument::Compact));
        out += QLatin1Char('\n');
        out += QString::fromUtf8(QJsonDocument(docs.at(i)).toJson(QJsonDocument::Compact));
        out += QLatin1Char('\n');
    }
    return out;
}

QString formatMongoInsertScript(const QString &collection,
                                const QVector<QJsonObject> &docs,
                                bool ordered,
                                bool mongoshStyle) {
    const QString coll = collection.trimmed().isEmpty() ? QStringLiteral("sample_collection") : collection.trimmed();
    QJsonArray arr;
    for (const auto &doc : docs)
        arr.append(doc);
    if (mongoshStyle) {
        QString escaped = coll;
        escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"))
               .replace(QLatin1Char('"'), QStringLiteral("\\\""));
        const QString docsJson = QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Indented));
        const QJsonObject opts{{QStringLiteral("ordered"), ordered}};
        const QString optsJson = QString::fromUtf8(QJsonDocument(opts).toJson(QJsonDocument::Compact));
        return QStringLiteral("db.getCollection(\"%1\").insertMany(%2, %3);").arg(escaped, docsJson, optsJson);
    }
    QJsonObject cmd = buildMongoInsertCommand(coll, arr);
    cmd.insert(QStringLiteral("ordered"), ordered);
    return QString::fromUtf8(QJsonDocument(cmd).toJson(QJsonDocument::Indented));
}

QString normalizeRelationalTemporalCell(const QString &raw, const QString &colType) {
    static const QRegularExpression isoTimestampRe(
        QStringLiteral(R"(\A([0-9]{4}-[0-9]{2}-[0-9]{2})T([0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]{1,9})?)(?:Z|[+-][0-9]{2}:[0-9]{2})?\z)"));
    const auto upper = colType.trimmed().section(QLatin1Char('('), 0, 0).trimmed().toUpper();
    const bool isDate = upper == QLatin1String("DATE");
    const bool isTimestamp = upper.startsWith(QLatin1String("TIMESTAMP")) ||
                             upper.startsWith(QLatin1String("DATETIME"));
    if (!isDate && !isTimestamp)
        return raw;
    const auto m = isoTimestampRe.match(raw.trimmed());
    if (!m.hasMatch())
        return raw;
    if (isDate)
        return m.captured(1);
    return m.captured(1) + QLatin1Char(' ') + m.captured(2);
}

QString fallbackRelationalSqlLiteral(const QVariant &value, DatabaseKind driver) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    const int mt = value.userType();
    if (mt == QMetaType::Bool)
        return value.toBool() ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
    if (mt == QMetaType::Int || mt == QMetaType::UInt ||
        mt == QMetaType::LongLong || mt == QMetaType::ULongLong ||
        mt == QMetaType::Double) {
        if (mt == QMetaType::Double) {
            const double d = value.toDouble();
            if (!std::isfinite(d))
                return QStringLiteral("NULL");
        }
        return value.toString();
    }
    return escapeSqlStringLiteralForDialect(driver, value.toString());
}

QString fallbackRelationalInsertSql(DatabaseKind driver,
                                    const CatalogNode &table,
                                    const QueryResult &rows) {
    QStringList tableParts;
    if (!table.schema.trimmed().isEmpty())
        tableParts << quoteIdentifier(table.schema.trimmed(), driver);
    else if (isMySqlFamily(driver) && !table.database.trimmed().isEmpty())
        tableParts << quoteIdentifier(table.database.trimmed(), driver);
    const QString targetName = table.object.trimmed().isEmpty() ? QStringLiteral("sample_table") : table.object.trimmed();
    tableParts << quoteIdentifier(targetName, driver);
    const QString qualifiedTable = tableParts.join(QLatin1Char('.'));

    QStringList quotedCols;
    quotedCols.reserve(rows.columns.size());
    for (const auto &col : rows.columns)
        quotedCols << quoteIdentifier(col, driver);
    const QString prefix = QStringLiteral("INSERT INTO %1 (%2) VALUES (")
                               .arg(qualifiedTable, quotedCols.join(QStringLiteral(", ")));

    QString out;
    for (const auto &row : rows.rows) {
        QStringList vals;
        vals.reserve(rows.columns.size());
        for (int c = 0; c < rows.columns.size(); ++c) {
            const QVariant val = c < row.size() ? row.at(c) : QVariant{};
            vals << fallbackRelationalSqlLiteral(val, driver);
        }
        out += prefix + vals.join(QStringLiteral(", ")) + QStringLiteral(");\n");
    }
    return out;
}

QString formatRelationalInsertSql(DatabaseKind driver,
                                  const CatalogNode &table,
                                  const TableDefinition &def,
                                  const QueryResult &rows,
                                  int maxRows) {
    if (rows.columns.isEmpty() || rows.rows.isEmpty())
        return {};
    QueryResult sliced;
    sliced.columns = rows.columns;
    sliced.columnTypes = rows.columnTypes;
    const int limit = qBound(1, maxRows, int(rows.rows.size()));
    sliced.rows.reserve(limit);
    for (int i = 0; i < limit; ++i) {
        QVector<QVariant> row = rows.rows.at(i);
        for (int c = 0; c < row.size(); ++c) {
            if (row.at(c).userType() == QMetaType::QString) {
                const QString colType = c < sliced.columnTypes.size() ? sliced.columnTypes.at(c) : QString{};
                row[c] = normalizeRelationalTemporalCell(row.at(c).toString(), colType);
            }
        }
        sliced.rows.push_back(std::move(row));
    }

    ExportOptions opts;
    opts.minimalIdentifierQuoting = false;
    try {
        const TableInsertProjection proj = projectTableInsert(sliced, def, driver);
        const QString targetName = table.object.trimmed().isEmpty() ? QStringLiteral("sample_table") : table.object.trimmed();
        return QString::fromUtf8(exportInsertRows(proj.result, driver, table.schema, targetName,
                                                  cancellation(), proj.identityInsert, table.database, opts));
    } catch (const std::exception &) {
        return fallbackRelationalInsertSql(driver, table, sliced);
    }
}

DocumentGenerationResult executeDocumentDataGeneration(const ConnectionProfile &profile,
                                                       const DocumentGenerationSpec &spec,
                                                       Cancellation cancel,
                                                       GenerationProgress progress) {
    DocumentGenerationResult out;
    if (!cancel)
        cancel = cancellation();

    const DataGenerationTargetKind targetKind = dataGenerationTargetKind(profile.driver);
    if (targetKind == DataGenerationTargetKind::Relational) {
        out.error = trText(QStringLiteral("当前驱动属于关系型引擎，请使用表数据生成流程。"));
        return out;
    }
    if (spec.fields.isEmpty()) {
        out.error = trText(QStringLiteral("请至少配置一个生成字段规则。"));
        return out;
    }

    const qint64 total = qBound<qint64>(1, spec.count, kMaxGeneratedDocs);
    const int batchSize = qBound(1, spec.batchSize, kMaxBatchDocs);
    const QString targetName = spec.targetObject.trimmed().isEmpty()
        ? (targetKind == DataGenerationTargetKind::Elasticsearch
               ? QStringLiteral("sample_index")
               : QStringLiteral("sample_collection"))
        : spec.targetObject.trimmed();

    DocumentGenerationSpec effective = spec;
    effective.targetKind = targetKind;
    effective.targetObject = targetName;
    if (effective.esRefreshPolicy != QLatin1String("true") &&
        effective.esRefreshPolicy != QLatin1String("false"))
        effective.esRefreshPolicy = QStringLiteral("wait_for");

    const auto attachIdsForMongo = [&](const QVector<QJsonObject> &docs, qint64 offset) {
        if (effective.idStrategy == DocumentIdStrategy::ServerAuto)
            return docs;
        QVector<QJsonObject> withIds;
        withIds.reserve(docs.size());
        for (int i = 0; i < docs.size(); ++i) {
            QJsonObject d = docs.at(i);
            std::mt19937_64 idRng((effective.seed + 17ULL) ^ (quint64(offset + i + 1) * 0xbf58476d1ce4e5b9ULL));
            const QString id = generateDocumentId(effective.idStrategy, effective.idPrefix, offset + i, idRng);
            if (!id.isEmpty())
                d.insert(QStringLiteral("_id"), id);
            withIds.push_back(std::move(d));
        }
        return withIds;
    };

    const auto formatChunk = [&](const QVector<QJsonObject> &docs, qint64 offset, bool previewMode) {
        if (targetKind == DataGenerationTargetKind::Elasticsearch)
            return formatElasticsearchBulkNdjson(targetName, docs, effective, offset);
        const QVector<QJsonObject> mongoDocs = attachIdsForMongo(docs, offset);
        Q_UNUSED(previewMode);
        return formatMongoInsertScript(targetName, mongoDocs, effective.mongoOrdered, false);
    };

    if (effective.outputMode == DocumentOutputMode::ScriptOnly) {
        QString script;
        QString preview;
        bool truncated = false;
        qint64 generated = 0;
        QElapsedTimer elapsed;
        elapsed.start();
        for (qint64 offset = 0; offset < total; offset += batchSize) {
            if (cancel->load()) {
                out.cancelled = true;
                out.error = trText(QStringLiteral("数据生成已停止。"));
                return out;
            }
            const int take = int(qMin<qint64>(batchSize, total - offset));
            const auto docs = generateDocumentBatch(effective, offset, take);
            if (preview.isEmpty()) {
                const auto sample = docs.mid(0, qMin(int(docs.size()), kPreviewDocCount));
                preview = formatChunk(sample, offset, true);
            }
            const QString chunkText = formatChunk(docs, offset, false);
            if (script.toUtf8().size() + chunkText.toUtf8().size() <= kMaxScriptOutputBytes) {
                if (!script.isEmpty() && targetKind == DataGenerationTargetKind::MongoDb)
                    script += QLatin1String("\n\n");
                script += chunkText;
            } else {
                truncated = true;
            }
            generated += take;
            ++out.batches;
            if (progress && (elapsed.elapsed() >= 250 || generated == total)) {
                progress(generated, total);
                elapsed.restart();
            }
        }
        out.applied = true;
        out.generatedCount = generated;
        out.samplePreview = preview;
        out.fullOutputScript = script;
        if (targetKind == DataGenerationTargetKind::Elasticsearch) {
            out.report = truncated
                ? trText(QStringLiteral("已生成 %1 条 Elasticsearch Bulk NDJSON 脚本，完整输出因超过 8 MiB 上限已截断（可导出文件或改用直接写入）。"))
                      .arg(QLocale().toString(generated))
                : trText(QStringLiteral("已生成 %1 条 Elasticsearch Bulk NDJSON 脚本，共 %2 批。"))
                      .arg(QLocale().toString(generated))
                      .arg(out.batches);
        } else {
            out.report = truncated
                ? trText(QStringLiteral("已生成 %1 条 MongoDB 插入脚本，完整输出因超过 8 MiB 上限已截断（可导出文件或改用直接写入）。"))
                      .arg(QLocale().toString(generated))
                : trText(QStringLiteral("已生成 %1 条 MongoDB 插入脚本，共 %2 批。"))
                      .arg(QLocale().toString(generated))
                      .arg(out.batches);
        }
        return out;
    }

    if (profile.readOnly) {
        out.error = trText(QStringLiteral("当前连接处于只读模式，禁止执行数据写入。"));
        return out;
    }
    if (spec.targetObject.trimmed().isEmpty()) {
        out.error = targetKind == DataGenerationTargetKind::Elasticsearch
            ? trText(QStringLiteral("直接写入索引前请先输入或选择目标索引名称。"))
            : trText(QStringLiteral("直接写入集合前请先输入或选择目标集合名称。"));
        return out;
    }

    ConnectionProfile scoped = profile;
    if (targetKind == DataGenerationTargetKind::MongoDb && !effective.database.trimmed().isEmpty()) {
        CatalogNode dbNode;
        dbNode.kind = QStringLiteral("database");
        dbNode.database = effective.database.trimmed();
        scoped = scopeDatabase(profile, dbNode);
    }

    try {
        auto db = connectDatabase(scoped);
        QElapsedTimer elapsed;
        elapsed.start();
        for (qint64 offset = 0; offset < total; offset += batchSize) {
            if (cancel->load()) {
                out.cancelled = true;
                out.error = trText(QStringLiteral("数据生成已停止，已完成 %1 / %2 条。"))
                                .arg(QLocale().toString(out.writtenCount), QLocale().toString(total));
                return out;
            }
            const int take = int(qMin<qint64>(batchSize, total - offset));
            const auto docs = generateDocumentBatch(effective, offset, take);
            if (out.samplePreview.isEmpty())
                out.samplePreview = formatChunk(docs.mid(0, qMin(int(docs.size()), kPreviewDocCount)), offset, true);

            QString command;
            if (targetKind == DataGenerationTargetKind::Elasticsearch) {
                const QString ndjson = formatElasticsearchBulkNdjson(targetName, docs, effective, offset);
                const QJsonObject payload{
                    {QStringLiteral("operation"), QStringLiteral("bulk")},
                    {QStringLiteral("index"), targetName},
                    {QStringLiteral("ndjson"), ndjson},
                    {QStringLiteral("refresh"), effective.esRefreshPolicy}
                };
                command = QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact));
            } else {
                const QVector<QJsonObject> mongoDocs = attachIdsForMongo(docs, offset);
                QJsonArray arr;
                for (const auto &d : mongoDocs)
                    arr.append(d);
                QJsonObject payload = buildMongoInsertCommand(targetName, arr);
                payload.insert(QStringLiteral("ordered"), effective.mongoOrdered);
                command = QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact));
            }

            QueryLimits limits;
            limits.maxRows = 1000;
            const auto res = db->execute(command, limits, cancel);
            if (!res.error.isEmpty()) {
                out.error = res.error;
                return out;
            }
            qint64 batchWritten = take;
            if (targetKind == DataGenerationTargetKind::Elasticsearch &&
                !res.rows.isEmpty() && res.rows.first().size() >= 4) {
                const int succeeded = res.rows.first().at(2).toInt();
                const int failed = res.rows.first().at(3).toInt();
                batchWritten = succeeded > 0 ? succeeded : (failed == 0 ? take : 0);
                if (failed > 0) {
                    out.writtenCount += batchWritten;
                    out.error = trText(QStringLiteral("Bulk 写入第 %1 批出现 %2 条失败（已成功写入 %3 条）。"))
                                    .arg(out.batches + 1)
                                    .arg(failed)
                                    .arg(QLocale().toString(out.writtenCount));
                    return out;
                }
            }
            out.generatedCount += take;
            out.writtenCount += batchWritten;
            ++out.batches;
            if (progress && (elapsed.elapsed() >= 250 || out.writtenCount == total)) {
                progress(out.writtenCount, total);
                elapsed.restart();
            }
        }
        out.applied = true;
        out.report = trText(QStringLiteral("已向 %1 写入 %2 条生成文档（共 %3 批）。"))
                         .arg(targetName, QLocale().toString(out.writtenCount))
                         .arg(out.batches);
    } catch (const std::exception &e) {
        out.error = QString::fromUtf8(e.what());
    }
    return out;
}

QJsonObject serializeDocumentGenerationSpec(const DocumentGenerationSpec &spec) {
    QJsonArray fieldArr;
    for (const auto &f : spec.fields) {
        fieldArr.append(QJsonObject{
            {QStringLiteral("name"), f.name},
            {QStringLiteral("fieldType"), f.fieldType},
            {QStringLiteral("ruleKind"), f.ruleKind},
            {QStringLiteral("ruleParam"), f.ruleParam},
            {QStringLiteral("nullPercent"), f.nullPercent}
        });
    }
    return QJsonObject{
        {QStringLiteral("version"), 1},
        {QStringLiteral("targetKind"),
         spec.targetKind == DataGenerationTargetKind::Elasticsearch
             ? QStringLiteral("elasticsearch")
             : (spec.targetKind == DataGenerationTargetKind::MongoDb
                    ? QStringLiteral("mongodb")
                    : QStringLiteral("relational"))},
        {QStringLiteral("database"), spec.database},
        {QStringLiteral("targetObject"), spec.targetObject},
        {QStringLiteral("count"), spec.count},
        {QStringLiteral("seed"), QString::number(spec.seed)},
        {QStringLiteral("batchSize"), spec.batchSize},
        {QStringLiteral("idStrategy"), int(spec.idStrategy)},
        {QStringLiteral("idPrefix"), spec.idPrefix},
        {QStringLiteral("esRefreshPolicy"), spec.esRefreshPolicy},
        {QStringLiteral("esRoutingField"), spec.esRoutingField},
        {QStringLiteral("mongoOrdered"), spec.mongoOrdered},
        {QStringLiteral("outputMode"), int(spec.outputMode)},
        {QStringLiteral("fields"), fieldArr}
    };
}

DocumentGenerationSpec parseDocumentGenerationSpec(const QJsonObject &json) {
    DocumentGenerationSpec spec;
    const QString kind = json.value(QLatin1String("targetKind")).toString();
    if (kind == QLatin1String("mongodb"))
        spec.targetKind = DataGenerationTargetKind::MongoDb;
    else if (kind == QLatin1String("relational"))
        spec.targetKind = DataGenerationTargetKind::Relational;
    else
        spec.targetKind = DataGenerationTargetKind::Elasticsearch;
    spec.database = json.value(QLatin1String("database")).toString();
    spec.targetObject = json.value(QLatin1String("targetObject")).toString();
    spec.count = qBound<qint64>(1, json.value(QLatin1String("count")).toVariant().toLongLong(), kMaxGeneratedDocs);
    bool seedOk = false;
    const quint64 seed = json.value(QLatin1String("seed")).toString().toULongLong(&seedOk);
    spec.seed = seedOk ? seed : quint64(qMax<qint64>(1, json.value(QLatin1String("seed")).toVariant().toLongLong()));
    spec.batchSize = qBound(1, json.value(QLatin1String("batchSize")).toInt(500), kMaxBatchDocs);
    spec.idStrategy = static_cast<DocumentIdStrategy>(qBound(0, json.value(QLatin1String("idStrategy")).toInt(0), 4));
    spec.idPrefix = json.value(QLatin1String("idPrefix")).toString(QStringLiteral("doc_"));
    spec.esRefreshPolicy = json.value(QLatin1String("esRefreshPolicy")).toString(QStringLiteral("wait_for"));
    spec.esRoutingField = json.value(QLatin1String("esRoutingField")).toString();
    spec.mongoOrdered = json.value(QLatin1String("mongoOrdered")).toBool(true);
    spec.outputMode = static_cast<DocumentOutputMode>(qBound(0, json.value(QLatin1String("outputMode")).toInt(0), 1));
    const QJsonArray fieldArr = json.value(QLatin1String("fields")).toArray();
    for (const auto &v : fieldArr) {
        if (!v.isObject()) continue;
        const auto o = v.toObject();
        DocumentFieldSpec f;
        f.name = o.value(QLatin1String("name")).toString();
        f.fieldType = o.value(QLatin1String("fieldType")).toString(QStringLiteral("keyword"));
        f.ruleKind = o.value(QLatin1String("ruleKind")).toString(QStringLiteral("series"));
        f.ruleParam = o.value(QLatin1String("ruleParam")).toString();
        f.nullPercent = qBound(0, o.value(QLatin1String("nullPercent")).toInt(0), 100);
        if (!f.name.trimmed().isEmpty())
            spec.fields.push_back(std::move(f));
    }
    return spec;
}

SafeResult<QString> tryFormatRelationalInsertSql(DatabaseKind driver,
                                                 const CatalogNode &table,
                                                 const TableDefinition &def,
                                                 const QueryResult &rows,
                                                 int maxRows) noexcept {
    return catchToSafeResult([&] {
        return formatRelationalInsertSql(driver, table, def, rows, maxRows);
    });
}

} // namespace quesail
