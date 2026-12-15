#include "quesail/brand_compatibility.hpp"
#include "quesail/generation_configuration.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <stdexcept>

namespace quesail {
namespace {
constexpr auto documentKey = "data-generation-configurations";
constexpr auto format = "quesail-data-generation";
constexpr auto presetDocumentKey = "data-generator-presets";
constexpr auto presetFormat = "quesail-data-generator-preset";
constexpr qint64 maxBytes = 1024 * 1024;

QJsonObject parseObject(const QByteArray& bytes) {
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(bytes, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        throw std::runtime_error("无法读取数据生成配置的 JSON");
    return document.object();
}

QJsonObject configurationJson(const GenerationConfiguration& configuration) {
    const auto& request = configuration.request;
    return {{"format", format}, {"version", 1},
            {"sizeMode", request.sizeMode == GenerationSizeMode::Capacity ? "capacity" : "rows"},
            {"size", request.size.trimmed()}, {"seed", QString::number(request.seed)},
            {"rules", configuration.rules}};
}

QByteArray encode(const GenerationConfiguration& configuration, QJsonDocument::JsonFormat style) {
    const auto checked = generationConfigurationFromJson(configurationJson(configuration));
    const auto bytes = QJsonDocument(configurationJson(checked)).toJson(style);
    if (bytes.size() > maxBytes) throw std::runtime_error("数据生成配置超过 1 MiB");
    return bytes;
}

bool isSensitivePresetKey(const QString& key) {
    const QString lower = key.trimmed().toLower();
    return lower == QLatin1String("password") ||
           lower == QLatin1String("passphrase") ||
           lower == QLatin1String("secret") ||
           lower == QLatin1String("credentials") ||
           lower == QLatin1String("credential") ||
           lower == QLatin1String("apikey") ||
           lower == QLatin1String("api_key") ||
           lower == QLatin1String("accesstoken") ||
           lower == QLatin1String("access_token") ||
           lower.endsWith(QLatin1String("password")) ||
           lower.endsWith(QLatin1String("_password")) ||
           lower.endsWith(QLatin1String("passphrase")) ||
           lower.endsWith(QLatin1String("_passphrase")) ||
           lower.endsWith(QLatin1String("secret"));
}

QJsonValue sanitizePresetValue(const QJsonValue& value) {
    if (value.isObject()) {
        const auto obj = value.toObject();
        QJsonObject clean;
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (isSensitivePresetKey(it.key()))
                continue;
            clean.insert(it.key(), sanitizePresetValue(it.value()));
        }
        return clean;
    }
    if (value.isArray()) {
        const auto arr = value.toArray();
        QJsonArray clean;
        for (const auto& item : arr)
            clean.append(sanitizePresetValue(item));
        return clean;
    }
    return value;
}

QJsonObject validateAndNormalizePreset(const QString& name, const QJsonObject& presetJson) {
    const QString trimmedName = name.trimmed();
    if (trimmedName.isEmpty() || trimmedName.size() > 120)
        throw std::runtime_error("方案名称须为 1 至 120 个字符");
    if (!quesail::acceptsProductFormat(presetJson.value(QLatin1String("format")).toString(),
                                       QStringLiteral("data-generator-preset"))) {
        throw std::runtime_error("此配置不是受支持的 Quesail 数据生成方案");
    }
    if (!presetJson.value(QLatin1String("version")).isDouble() ||
        presetJson.value(QLatin1String("version")).toInt() != 1) {
        throw std::runtime_error("不支持的数据生成方案版本");
    }
    const QString targetKind = presetJson.value(QLatin1String("targetKind")).toString();
    if (targetKind != QLatin1String("relational") &&
        targetKind != QLatin1String("elasticsearch") &&
        targetKind != QLatin1String("mongodb")) {
        throw std::runtime_error("数据生成方案的目标引擎类型无效");
    }
    if ((presetJson.contains(QLatin1String("driver")) && !presetJson.value(QLatin1String("driver")).isString()) ||
        (presetJson.contains(QLatin1String("scope")) && !presetJson.value(QLatin1String("scope")).isString()) ||
        (presetJson.contains(QLatin1String("object")) && !presetJson.value(QLatin1String("object")).isString())) {
        throw std::runtime_error("数据生成方案的目标信息格式无效");
    }
    if (presetJson.contains(QLatin1String("config")) && !presetJson.value(QLatin1String("config")).isObject()) {
        throw std::runtime_error("数据生成方案的配置参数格式无效");
    }
    if (presetJson.contains(QLatin1String("fields"))) {
        if (!presetJson.value(QLatin1String("fields")).isArray())
            throw std::runtime_error("数据生成方案的字段规则格式无效");
        const auto fields = presetJson.value(QLatin1String("fields")).toArray();
        for (const auto& entry : fields) {
            if (!entry.isObject())
                throw std::runtime_error("数据生成方案包含无效的字段规则项");
        }
    }

    QJsonObject clean = sanitizePresetValue(presetJson).toObject();
    clean.insert(QStringLiteral("format"), QString::fromLatin1(presetFormat));
    clean.insert(QStringLiteral("version"), 1);
    clean.insert(QStringLiteral("name"), trimmedName);
    clean.insert(QStringLiteral("targetKind"), targetKind);
    if (!clean.contains(QLatin1String("driver")))
        clean.insert(QStringLiteral("driver"), QString{});
    if (!clean.contains(QLatin1String("scope")))
        clean.insert(QStringLiteral("scope"), QString{});
    if (!clean.contains(QLatin1String("object")))
        clean.insert(QStringLiteral("object"), QString{});
    if (!clean.contains(QLatin1String("config")))
        clean.insert(QStringLiteral("config"), QJsonObject{});
    if (!clean.contains(QLatin1String("fields")))
        clean.insert(QStringLiteral("fields"), QJsonArray{});

    if (QJsonDocument(clean).toJson(QJsonDocument::Compact).size() > maxBytes)
        throw std::runtime_error("数据生成方案超过 1 MiB");
    return clean;
}
}

GenerationConfiguration generationConfigurationFromJson(const QJsonObject& json) {
    if (!quesail::acceptsProductFormat(json.value("format").toString(), "data-generation") || json.value("version") != 1)
        throw std::runtime_error("此文件不是受支持的 Quesail 数据生成配置");
    const auto mode = json.value("sizeMode").toString();
    const auto size = json.value("size").toString().trimmed();
    const auto seed = json.value("seed").toString();
    static const QRegularExpression digits("^[0-9]{1,20}$");
    bool seedValid = false;
    const auto seedValue = seed.toULongLong(&seedValid);
    const auto rulesValue = json.value("rules");
    if ((mode != "rows" && mode != "capacity") || size.isEmpty() || size.size() > 60 ||
        !seedValid || !digits.match(seed).hasMatch() || !rulesValue.isObject())
        throw std::runtime_error("数据生成配置的规模、随机种子或字段规则格式无效");
    GenerationConfiguration result;
    result.request = {mode == "capacity" ? GenerationSizeMode::Capacity : GenerationSizeMode::Rows,
                      size, seedValue, false};
    const auto keys = generationRuleKeys();
    const auto rules = rulesValue.toObject();
    for (auto it = rules.constBegin(); it != rules.constEnd(); ++it) {
        const auto rule = it.value().toObject();
        const auto kind = rule.value("kind");
        const auto value = rule.value("value");
        const auto distribution = rule.value("distribution");
        if (it.key().isEmpty() || !keys.contains(kind.toString()) ||
            !value.isString() || !distribution.isString())
            throw std::runtime_error(quesail::trText(QStringLiteral("数据生成配置包含无效的字段规则：%1")).arg(it.key()).toStdString());
        result.rules.insert(it.key(), QJsonObject{{"kind", kind}, {"value", value},
                                                  {"distribution", distribution}});
    }
    return result;
}

QJsonObject generationConfigurations(const LocalStore& store) {
    const auto bytes = store.document(documentKey);
    return bytes ? parseObject(*bytes) : QJsonObject{};
}

bool saveGenerationConfiguration(LocalStore& store, const QString& name,
                                 const GenerationConfiguration& configuration, bool replace) {
    if (name.trimmed().isEmpty() || name.size() > 120)
        throw std::runtime_error("配置名称须为 1 至 120 个字符");
    const auto bytes = encode(configuration, QJsonDocument::Compact);
    bool saved = false;
    store.transaction([&] {
        auto entries = generationConfigurations(store);
        if (entries.contains(name) && !replace) return;
        entries.insert(name, QJsonDocument::fromJson(bytes).object());
        store.putDocument(documentKey, QJsonDocument(entries).toJson(QJsonDocument::Compact));
        saved = true;
    });
    return saved;
}

GenerationConfiguration importGenerationConfiguration(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error(file.errorString().toStdString());
    const auto bytes = file.read(maxBytes + 1);
    if (file.error() != QFileDevice::NoError)
        throw std::runtime_error(file.errorString().toStdString());
    if (bytes.size() > maxBytes) throw std::runtime_error("数据生成配置超过 1 MiB");
    return generationConfigurationFromJson(parseObject(bytes));
}

void exportGenerationConfiguration(const QString& path, const GenerationConfiguration& configuration) {
    const auto bytes = encode(configuration, QJsonDocument::Indented);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        throw std::runtime_error(file.errorString().toStdString());
}

bool deleteGenerationConfiguration(LocalStore& store, const QString& name) {
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return false;
    bool removed = false;
    store.transaction([&] {
        auto entries = generationConfigurations(store);
        if (entries.contains(name)) {
            entries.remove(name);
            removed = true;
        } else if (entries.contains(trimmed)) {
            entries.remove(trimmed);
            removed = true;
        }
        if (removed)
            store.putDocument(documentKey, QJsonDocument(entries).toJson(QJsonDocument::Compact));
    });
    return removed;
}

QJsonObject dataGeneratorPresets(const LocalStore& store) {
    const auto bytes = store.document(presetDocumentKey);
    return bytes ? parseObject(*bytes) : QJsonObject{};
}

bool saveDataGeneratorPreset(LocalStore& store, const QString& name,
                             const QJsonObject& presetJson, bool replace) {
    const QString trimmedName = name.trimmed();
    const QJsonObject clean = validateAndNormalizePreset(trimmedName, presetJson);
    bool saved = false;
    store.transaction([&] {
        auto entries = dataGeneratorPresets(store);
        if (entries.contains(trimmedName) && !replace)
            return;
        entries.insert(trimmedName, clean);
        const auto bytes = QJsonDocument(entries).toJson(QJsonDocument::Compact);
        if (bytes.size() > maxBytes)
            throw std::runtime_error("数据生成方案总大小超过 1 MiB");
        store.putDocument(presetDocumentKey, bytes);
        saved = true;
    });
    return saved;
}

bool deleteDataGeneratorPreset(LocalStore& store, const QString& name) {
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return false;
    bool removed = false;
    store.transaction([&] {
        auto entries = dataGeneratorPresets(store);
        if (entries.contains(name)) {
            entries.remove(name);
            removed = true;
        } else if (entries.contains(trimmed)) {
            entries.remove(trimmed);
            removed = true;
        }
        if (removed)
            store.putDocument(presetDocumentKey, QJsonDocument(entries).toJson(QJsonDocument::Compact));
    });
    return removed;
}
}
