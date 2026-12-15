#include "quesail/i18n.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QtEndian>
#include <algorithm>
#include <atomic>
#include <thread>

static void initQuesailI18nResource() {
    Q_INIT_RESOURCE(i18n_meta);
}

namespace quesail {
namespace {

constexpr int kMaxTranslationJsonBytes = 32 * 1024 * 1024;
constexpr int kMaxCustomTranslationEntries = 200000;

using KeyDict = QHash<QString, QString>;
using ModuleDict = QHash<QString, KeyDict>; // module -> (zh_CN -> translated)

struct LocalePackData {
    ModuleDict modules;
    KeyDict flat; // merged non-empty translations across modules (last module wins on duplicates)
};

QMutex &translationMutex() {
    static QMutex mutex;
    return mutex;
}

QString &externalTranslationsDirStorage() {
    static QString dir;
    return dir;
}

QHash<UiLanguage, LocalePackData> &customLocalePacksStorage() {
    static QHash<UiLanguage, LocalePackData> storage;
    return storage;
}

void ensureResourcesInitialized() {
    static const bool initialized = [] {
        initQuesailI18nResource();
        return true;
    }();
    Q_UNUSED(initialized);
}

QStringList loadBuiltinModuleIds() {
    static const QStringList modules = [] {
        ensureResourcesInitialized();
        QFile file(QStringLiteral(":/i18n/modules.json"));
        if (file.open(QIODevice::ReadOnly)) {
            const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
            if (doc.isObject()) {
                const QJsonArray arr = doc.object().value(QStringLiteral("modules")).toArray();
                QStringList result;
                for (const QJsonValue &v : arr) {
                    const QString id = v.toObject().value(QStringLiteral("id")).toString().trimmed();
                    if (!id.isEmpty())
                        result.append(id);
                }
                if (!result.isEmpty())
                    return result;
            }
        }
        return QStringList{
            QStringLiteral("common"),
            QStringLiteral("menu"),
            QStringLiteral("connection"),
            QStringLiteral("query"),
            QStringLiteral("migration"),
            QStringLiteral("tools"),
        };
    }();
    return modules;
}

bool parseTranslationPayload(const QByteArray &jsonBytes,
                             QString &detectedLocaleOut,
                             QString &detectedModuleOut,
                             KeyDict &entriesOut,
                             QString *error) {
    if (jsonBytes.size() > kMaxTranslationJsonBytes) {
        if (error)
            *error = QStringLiteral("Translation JSON exceeds maximum allowed size.");
        return false;
    }

    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        if (error)
            *error = parseError.errorString();
        return false;
    }
    if (!doc.isObject()) {
        if (error)
            *error = QStringLiteral("Translation JSON root must be an object.");
        return false;
    }

    const QJsonObject root = doc.object();
    QJsonObject entriesObj = root;
    if (root.contains(QStringLiteral("entries")) && root.value(QStringLiteral("entries")).isObject()) {
        detectedLocaleOut = root.value(QStringLiteral("locale")).toString().trimmed();
        detectedModuleOut = root.value(QStringLiteral("module")).toString().trimmed();
        entriesObj = root.value(QStringLiteral("entries")).toObject();
    }

    if (entriesObj.size() > kMaxCustomTranslationEntries) {
        if (error)
            *error = QStringLiteral("Too many custom translation entries.");
        return false;
    }

    KeyDict parsed;
    parsed.reserve(entriesObj.size());
    for (auto it = entriesObj.constBegin(); it != entriesObj.constEnd(); ++it) {
        if (!it.value().isString()) {
            if (error)
                *error = QStringLiteral("Translation value for key '%1' must be a string.").arg(it.key());
            return false;
        }
        if (it.key().isEmpty())
            continue;
        parsed.insert(it.key(), it.value().toString());
    }

    entriesOut = std::move(parsed);
    if (error)
        error->clear();
    return true;
}

bool parsePackedQi18n(const QByteArray &rawBytes, QJsonObject &rootOut) {
    if (rawBytes.size() <= 4)
        return false;
    const quint32 uncompressedSize =
        qFromBigEndian<quint32>(reinterpret_cast<const uchar *>(rawBytes.constData()));
    if (uncompressedSize == 0 || uncompressedSize > static_cast<quint32>(kMaxTranslationJsonBytes))
        return false;
    const QByteArray decompressed = qUncompress(rawBytes);
    if (decompressed.isEmpty() || decompressed.size() > kMaxTranslationJsonBytes)
        return false;
    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(decompressed, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject())
        return false;
    rootOut = doc.object();
    return true;
}

bool isValidI18nDir(const QDir &dir) {
    return dir.exists() &&
           (dir.exists(QStringLiteral("zh_CN.qi18n")) ||
            QFileInfo::exists(dir.filePath(QStringLiteral("zh_CN/common.json"))));
}

QString resolveBuiltinI18nDirectory() {
    const QString envDir = qEnvironmentVariable("QUESAIL_I18N_DIR").trimmed();
    if (!envDir.isEmpty()) {
        const QDir candidate(envDir);
        if (isValidI18nDir(candidate))
            return candidate.absolutePath();
    }

    if (QCoreApplication::instance() != nullptr) {
        const QDir appDir(QCoreApplication::applicationDirPath());
        const QStringList relCandidates = {
            QStringLiteral("../Resources/i18n"),
            QStringLiteral("i18n"),
            QStringLiteral("../i18n"),
            QStringLiteral("../share/quesail/i18n"),
        };
        for (const QString &rel : relCandidates) {
            const QDir candidate(QDir::cleanPath(appDir.filePath(rel)));
            if (isValidI18nDir(candidate))
                return candidate.absolutePath();
        }
    }

#ifdef QUESAIL_BUILD_I18N_DIR
    {
        const QDir buildDir(QString::fromUtf8(QUESAIL_BUILD_I18N_DIR));
        if (isValidI18nDir(buildDir))
            return buildDir.absolutePath();
    }
#endif

#ifdef QUESAIL_SOURCE_I18N_DIR
    {
        const QDir srcDir(QString::fromUtf8(QUESAIL_SOURCE_I18N_DIR));
        if (isValidI18nDir(srcDir))
            return srcDir.absolutePath();
    }
#endif

    return {};
}

QHash<QString, QStringList> loadOrderedZhModuleKeys(const QString &builtinDir,
                                                    const QStringList &modules) {
    QHash<QString, QStringList> result;
    if (!builtinDir.isEmpty()) {
        QFile packedFile(QDir(builtinDir).filePath(QStringLiteral("zh_CN.qi18n")));
        if (packedFile.open(QIODevice::ReadOnly)) {
            QJsonObject root;
            if (parsePackedQi18n(packedFile.readAll(), root)) {
                const QJsonObject modsObj = root.value(QStringLiteral("modules")).toObject();
                for (const QString &mod : modules) {
                    const QJsonArray arr = modsObj.value(mod).toArray();
                    QStringList keys;
                    keys.reserve(arr.size());
                    for (const QJsonValue &v : arr)
                        keys.append(v.toString());
                    result.insert(mod, std::move(keys));
                }
                if (!result.isEmpty())
                    return result;
            }
        }
    }

    for (const QString &mod : modules) {
        const QString fsPath = builtinDir.isEmpty()
                                   ? QString{}
                                   : QDir(builtinDir).filePath(QStringLiteral("zh_CN/%1.json").arg(mod));
        QFile f(!fsPath.isEmpty() && QFileInfo::exists(fsPath)
                    ? fsPath
                    : QStringLiteral(":/i18n/zh_CN/%1.json").arg(mod));
        if (!f.open(QIODevice::ReadOnly))
            continue;
        QString ignoredLoc, ignoredMod;
        KeyDict modEntries;
        if (!parseTranslationPayload(f.readAll(), ignoredLoc, ignoredMod, modEntries, nullptr))
            continue;
        QStringList keys = modEntries.keys();
        std::sort(keys.begin(), keys.end());
        result.insert(mod, std::move(keys));
    }
    return result;
}

QMutex &zhKeyTableMutex() {
    static QMutex mutex;
    return mutex;
}

QHash<QString, QStringList> &zhKeyTableCache() {
    static QHash<QString, QStringList> table;
    return table;
}

QHash<QString, QStringList> orderedZhModuleKeys(const QString &builtinDir,
                                                const QStringList &modules) {
    {
        QMutexLocker locker(&zhKeyTableMutex());
        if (!zhKeyTableCache().isEmpty())
            return zhKeyTableCache();
    }
    QHash<QString, QStringList> loaded = loadOrderedZhModuleKeys(builtinDir, modules);
    QMutexLocker locker(&zhKeyTableMutex());
    auto &cache = zhKeyTableCache();
    if (cache.isEmpty() && !loaded.isEmpty())
        cache = std::move(loaded);
    return cache;
}

LocalePackData loadSingleBuiltinLocalePack(UiLanguage lang) {
    ensureResourcesInitialized();
    const QStringList modules = loadBuiltinModuleIds();
    const QString locKey = uiLanguageKey(lang);
    const QString builtinDir = resolveBuiltinI18nDirectory();
    LocalePackData pack;

    if (!builtinDir.isEmpty()) {
        const QString packedPath = QDir(builtinDir).filePath(QStringLiteral("%1.qi18n").arg(locKey));
        QFile packedFile(packedPath);
        if (packedFile.open(QIODevice::ReadOnly)) {
            QJsonObject root;
            if (parsePackedQi18n(packedFile.readAll(), root)) {
                const QHash<QString, QStringList> zhKeys = orderedZhModuleKeys(builtinDir, modules);
                if (lang == UiLanguage::ZhCn) {
                    for (const QString &mod : modules) {
                        const QStringList &keys = zhKeys.value(mod);
                        KeyDict modEntries;
                        modEntries.reserve(keys.size());
                        for (const QString &k : keys) {
                            modEntries.insert(k, k);
                            if (!k.isEmpty())
                                pack.flat.insert(k, k);
                        }
                        pack.modules.insert(mod, std::move(modEntries));
                    }
                    return pack;
                }
                const QJsonObject valuesObj = root.value(QStringLiteral("values")).toObject();
                for (const QString &mod : modules) {
                    const QStringList &keys = zhKeys.value(mod);
                    const QJsonArray vals = valuesObj.value(mod).toArray();
                    const int count = qMin(keys.size(), vals.size());
                    KeyDict modEntries;
                    modEntries.reserve(keys.size());
                    for (int i = 0; i < count; ++i) {
                        const QString &k = keys.at(i);
                        const QString val = vals.at(i).toString();
                        modEntries.insert(k, val);
                        if (!val.isEmpty())
                            pack.flat.insert(k, val);
                    }
                    pack.modules.insert(mod, std::move(modEntries));
                }
                return pack;
            }
        }
    }

    for (const QString &mod : modules) {
        const QString fsPath = builtinDir.isEmpty()
                                   ? QString{}
                                   : QDir(builtinDir).filePath(QStringLiteral("%1/%2.json").arg(locKey, mod));
        QFile f(!fsPath.isEmpty() && QFileInfo::exists(fsPath)
                    ? fsPath
                    : QStringLiteral(":/i18n/%1/%2.json").arg(locKey, mod));
        if (!f.open(QIODevice::ReadOnly))
            continue;
        QString ignoredLoc, ignoredMod;
        KeyDict modEntries;
        if (!parseTranslationPayload(f.readAll(), ignoredLoc, ignoredMod, modEntries, nullptr))
            continue;
        pack.modules.insert(mod, modEntries);
        for (auto it = modEntries.constBegin(); it != modEntries.constEnd(); ++it) {
            if (!it.value().isEmpty())
                pack.flat.insert(it.key(), it.value());
        }
    }
    return pack;
}

QMutex &builtinCacheMutex() {
    static QMutex mutex;
    return mutex;
}

QHash<UiLanguage, LocalePackData> &builtinLocaleCacheStorage() {
    static QHash<UiLanguage, LocalePackData> cache;
    return cache;
}

void ensureBuiltinLocalePreloaded(UiLanguage lang) {
    if (lang == UiLanguage::ZhCn)
        return;
    {
        QMutexLocker locker(&builtinCacheMutex());
        if (builtinLocaleCacheStorage().contains(lang))
            return;
    }
    // Parse JSON outside the cache lock so concurrent lookups stay unblocked.
    LocalePackData loaded = loadSingleBuiltinLocalePack(lang);
    QMutexLocker locker(&builtinCacheMutex());
    auto &cache = builtinLocaleCacheStorage();
    if (!cache.contains(lang))
        cache.insert(lang, std::move(loaded));
}

LocalePackData builtinLocalePackCopy(UiLanguage lang) {
    if (lang != UiLanguage::ZhCn)
        ensureBuiltinLocalePreloaded(lang);
    QMutexLocker locker(&builtinCacheMutex());
    auto &cache = builtinLocaleCacheStorage();
    auto it = cache.constFind(lang);
    if (it != cache.constEnd())
        return *it;
    locker.unlock();
    LocalePackData loaded = loadSingleBuiltinLocalePack(lang);
    locker.relock();
    it = cache.constFind(lang);
    if (it == cache.constEnd())
        it = cache.insert(lang, std::move(loaded));
    return *it;
}

QString lookupBuiltinForLocale(UiLanguage lang, const QString &moduleName, const QString &key) {
    ensureBuiltinLocalePreloaded(lang);
    QMutexLocker locker(&builtinCacheMutex());
    const auto &cache = builtinLocaleCacheStorage();
    const auto it = cache.constFind(lang);
    if (it == cache.constEnd())
        return {};
    if (!moduleName.isEmpty()) {
        const auto modIt = it->modules.constFind(moduleName);
        if (modIt != it->modules.constEnd()) {
            const auto entryIt = modIt->constFind(key);
            if (entryIt != modIt->constEnd() && !entryIt.value().isEmpty())
                return entryIt.value();
        }
    }
    const auto entryIt = it->flat.constFind(key);
    if (entryIt != it->flat.constEnd() && !entryIt.value().isEmpty())
        return entryIt.value();
    return {};
}

void rebuildFlatCustomDict(LocalePackData &pack) {
    pack.flat.clear();
    // Apply named modules first, then "__global__" overrides on top.
    for (auto modIt = pack.modules.constBegin(); modIt != pack.modules.constEnd(); ++modIt) {
        if (modIt.key() == QLatin1String("__global__"))
            continue;
        for (auto it = modIt.value().constBegin(); it != modIt.value().constEnd(); ++it) {
            if (!it.value().isEmpty())
                pack.flat.insert(it.key(), it.value());
        }
    }
    const auto globalIt = pack.modules.constFind(QStringLiteral("__global__"));
    if (globalIt != pack.modules.constEnd()) {
        for (auto it = globalIt->constBegin(); it != globalIt->constEnd(); ++it) {
            if (!it.value().isEmpty())
                pack.flat.insert(it.key(), it.value());
        }
    }
}

QString lookupCustom(const LocalePackData &pack, const QString &moduleName, const QString &key) {
    if (!moduleName.isEmpty()) {
        const auto modIt = pack.modules.constFind(moduleName);
        if (modIt != pack.modules.constEnd()) {
            const auto it = modIt->constFind(key);
            if (it != modIt->constEnd() && !it.value().isEmpty())
                return it.value();
        }
    }
    const auto it = pack.flat.constFind(key);
    if (it != pack.flat.constEnd() && !it.value().isEmpty())
        return it.value();
    return {};
}

QString lookupBuiltin(const LocalePackData &pack, const QString &moduleName, const QString &key) {
    if (!moduleName.isEmpty()) {
        const auto modIt = pack.modules.constFind(moduleName);
        if (modIt != pack.modules.constEnd()) {
            const auto it = modIt->constFind(key);
            if (it != modIt->constEnd() && !it.value().isEmpty())
                return it.value();
        }
    }
    const auto it = pack.flat.constFind(key);
    if (it != pack.flat.constEnd() && !it.value().isEmpty())
        return it.value();
    return {};
}

bool textContainsCjk(const QString &text) {
    for (const QChar ch : text) {
        const ushort u = ch.unicode();
        if ((u >= 0x3400 && u <= 0x9FFF) ||
            (u >= 0x3000 && u <= 0x303F) ||
            (u >= 0xFF00 && u <= 0xFFEF)) {
            return true;
        }
    }
    return false;
}

QString lookupExact(const QString &moduleName, const QString &key, UiLanguage lang) {
    if (key.isEmpty())
        return {};
    {
        QMutexLocker locker(&translationMutex());
        const auto &customPacks = customLocalePacksStorage();
        const auto locIt = customPacks.constFind(lang);
        if (locIt != customPacks.constEnd()) {
            const QString found = lookupCustom(*locIt, moduleName, key);
            if (!found.isEmpty())
                return found;
        }
    }
    const QString found = lookupBuiltinForLocale(lang, moduleName, key);
    if (!found.isEmpty())
        return found;
    if (!key.endsWith(QLatin1Char('\n'))) {
        const QString withNewline = key + QLatin1Char('\n');
        QString nlFound;
        {
            QMutexLocker locker(&translationMutex());
            const auto &customPacks = customLocalePacksStorage();
            const auto locIt = customPacks.constFind(lang);
            if (locIt != customPacks.constEnd())
                nlFound = lookupCustom(*locIt, moduleName, withNewline);
        }
        if (nlFound.isEmpty())
            nlFound = lookupBuiltinForLocale(lang, moduleName, withNewline);
        if (!nlFound.isEmpty()) {
            while (nlFound.endsWith(QLatin1Char('\n')))
                nlFound.chop(1);
            return nlFound;
        }
    }
    return {};
}

QString translateRecursive(const QString &moduleName, const QString &text, UiLanguage lang, int depth) {
    if (lang == UiLanguage::ZhCn || text.isEmpty())
        return text;
    if (const QString exact = lookupExact(moduleName, text, lang); !exact.isEmpty())
        return exact;
    if (depth >= 3 || !textContainsCjk(text))
        return text;

    // A) Split multi-line notices/errors line by line.
    if (text.contains(QLatin1Char('\n'))) {
        QStringList lines = text.split(QLatin1Char('\n'), Qt::KeepEmptyParts);
        bool changed = false;
        for (QString &line : lines) {
            if (line.isEmpty())
                continue;
            const QString trLine = translateRecursive(moduleName, line, lang, depth + 1);
            if (trLine != line) {
                line = trLine;
                changed = true;
            }
        }
        if (changed)
            return lines.join(QLatin1Char('\n'));
    }

    // B) Split middle-dot composed titles/status strings (e.g. "编辑数据库 · QuesailDemo").
    for (const QString &sep : {QStringLiteral("  ·  "), QStringLiteral(" · ")}) {
        if (!text.contains(sep))
            continue;
        QStringList parts = text.split(sep, Qt::KeepEmptyParts);
        bool changed = false;
        for (QString &part : parts) {
            if (part.isEmpty())
                continue;
            const QString trPart = translateRecursive(moduleName, part, lang, depth + 1);
            if (trPart != part) {
                part = trPart;
                changed = true;
            }
        }
        if (changed)
            return parts.join(sep);
    }

    // C) Split "<Chinese label>：<reason>" / "<label>: <reason>".
    int colonIdx = text.indexOf(QStringLiteral("："));
    int colonLen = 1;
    if (colonIdx < 0) {
        colonIdx = text.indexOf(QStringLiteral(": "));
        colonLen = 2;
    }
    if (colonIdx > 0) {
        const QString prefix = text.left(colonIdx);
        const QString rest = text.mid(colonIdx + colonLen).trimmed();
        QString trPrefix = lookupExact(moduleName, prefix + QStringLiteral("："), lang);
        if (trPrefix.isEmpty())
            trPrefix = lookupExact(moduleName, prefix + QStringLiteral(":"), lang);
        if (trPrefix.isEmpty())
            trPrefix = lookupExact(moduleName, prefix, lang);
        if (!trPrefix.isEmpty()) {
            const QString trRest = rest.isEmpty() ? QString{} : translateRecursive(moduleName, rest, lang, depth + 1);
            if (trRest.isEmpty())
                return trPrefix;
            const bool compactColon = (lang == UiLanguage::ZhCn || lang == UiLanguage::ZhTw || lang == UiLanguage::JaJp);
            const QString trimmedPrefix = trPrefix.trimmed();
            if (trimmedPrefix.endsWith(QLatin1Char(':')) || trimmedPrefix.endsWith(QChar(0xFF1A)))
                return trimmedPrefix + (compactColon ? QString{} : QStringLiteral(" ")) + trRest;
            return trimmedPrefix + (compactColon ? QStringLiteral("：") : QStringLiteral(": ")) + trRest;
        }
        if (!textContainsCjk(prefix) && textContainsCjk(rest)) {
            const QString trRest = translateRecursive(moduleName, rest, lang, depth + 1);
            if (trRest != rest)
                return prefix + (colonLen == 1 ? QStringLiteral("：") : QStringLiteral(": ")) + trRest;
        }
    }

    // D) Match "<action verb><catalog noun>" (e.g. "级联删除数据库").
    static const QStringList actionVerbs{
        QStringLiteral("批量级联删除"),
        QStringLiteral("级联删除"),
        QStringLiteral("强制删除"),
        QStringLiteral("批量删除"),
        QStringLiteral("启用"),
        QStringLiteral("禁用"),
        QStringLiteral("重命名"),
        QStringLiteral("设计"),
        QStringLiteral("添加"),
        QStringLiteral("删除"),
        QStringLiteral("新建"),
        QStringLiteral("编辑"),
    };
    for (const QString &verb : actionVerbs) {
        if (!text.startsWith(verb))
            continue;
        const QString noun = text.mid(verb.size()).trimmed();
        if (noun.isEmpty())
            continue;
        const QString trVerb = lookupExact(moduleName, verb, lang);
        QString trNoun = lookupExact(moduleName, noun, lang);
        if (trNoun.isEmpty()) {
            if (!textContainsCjk(noun)) {
                trNoun = noun;
            } else {
                const QString recNoun = translateRecursive(moduleName, noun, lang, depth + 1);
                if (!textContainsCjk(recNoun))
                    trNoun = recNoun;
            }
        }
        if (!trVerb.isEmpty() && !trNoun.isEmpty()) {
            const bool compactJoin = (lang == UiLanguage::ZhCn || lang == UiLanguage::ZhTw || lang == UiLanguage::JaJp);
            return compactJoin ? (trVerb + trNoun) : (trVerb + QLatin1Char(' ') + trNoun);
        }
    }

    // E) Match dynamic SQL compiler/optimizer templates constructed without Qt i18n headers.
    static const QString kGroupColsSuffix = QStringLiteral(" 个分组字段");
    if (text.endsWith(kGroupColsSuffix)) {
        const QString num = text.left(text.size() - kGroupColsSuffix.size()).trimmed();
        bool ok = false;
        num.toInt(&ok);
        if (ok) {
            const QString trSuffix = lookupExact(moduleName, kGroupColsSuffix, lang);
            if (!trSuffix.isEmpty())
                return num + trSuffix;
        }
    }
    static const QString kScanPrefix = QStringLiteral("估计扫描 ");
    static const QString kScanMid = QStringLiteral(" 的全部行。");
    if (text.startsWith(kScanPrefix)) {
        const int midIdx = text.indexOf(kScanMid, kScanPrefix.size());
        if (midIdx > kScanPrefix.size()) {
            const QString objectName = text.mid(kScanPrefix.size(), midIdx - kScanPrefix.size());
            const QString suffixKey = text.mid(midIdx);
            const QString trPrefix = lookupExact(moduleName, kScanPrefix, lang);
            const QString trSuffix = lookupExact(moduleName, suffixKey, lang);
            if (!trPrefix.isEmpty() && !trSuffix.isEmpty())
                return trPrefix + objectName + trSuffix;
        }
    }
    static const QString kHepAdviceMarker =
        QStringLiteral("。这是本地逻辑模型的候选；没有执行或改写原 SQL。请确认这是否符合预期。");
    if (text.endsWith(kHepAdviceMarker) && text.size() > kHepAdviceMarker.size()) {
        const QString reason = text.left(text.size() - kHepAdviceMarker.size());
        const QString trReason = translateRecursive(moduleName, reason, lang, depth + 1);
        const QString trMarker = lookupExact(moduleName, kHepAdviceMarker, lang);
        if (!trMarker.isEmpty())
            return trReason + trMarker;
    }

    return text;
}

} // namespace

QVector<UiLanguage> supportedUiLanguages() {
    return {
        UiLanguage::ZhCn,
        UiLanguage::ZhTw,
        UiLanguage::EnUs,
        UiLanguage::FrFr,
        UiLanguage::DeDe,
        UiLanguage::JaJp,
        UiLanguage::KoKr,
        UiLanguage::EsEs,
    };
}

QString uiLanguageKey(UiLanguage lang) {
    switch (lang) {
    case UiLanguage::ZhCn:
        return QStringLiteral("zh_CN");
    case UiLanguage::ZhTw:
        return QStringLiteral("zh_TW");
    case UiLanguage::EnUs:
        return QStringLiteral("en_US");
    case UiLanguage::FrFr:
        return QStringLiteral("fr_FR");
    case UiLanguage::DeDe:
        return QStringLiteral("de_DE");
    case UiLanguage::JaJp:
        return QStringLiteral("ja_JP");
    case UiLanguage::KoKr:
        return QStringLiteral("ko_KR");
    case UiLanguage::EsEs:
        return QStringLiteral("es_ES");
    }
    return QStringLiteral("zh_CN");
}

UiLanguage uiLanguageFromKey(const QString &key) {
    QString normalized = key.trimmed().toLower();
    normalized.replace(QLatin1Char('-'), QLatin1Char('_'));
    if (normalized == QLatin1String("zh_tw") || normalized == QLatin1String("zh_hant") ||
        normalized == QLatin1String("zh_hk") || normalized == QLatin1String("cht")) {
        return UiLanguage::ZhTw;
    }
    if (normalized == QLatin1String("en_us") || normalized == QLatin1String("en_gb") ||
        normalized == QLatin1String("en") || normalized == QLatin1String("english")) {
        return UiLanguage::EnUs;
    }
    if (normalized == QLatin1String("fr_fr") || normalized == QLatin1String("fr") ||
        normalized == QLatin1String("french")) {
        return UiLanguage::FrFr;
    }
    if (normalized == QLatin1String("de_de") || normalized == QLatin1String("de") ||
        normalized == QLatin1String("german")) {
        return UiLanguage::DeDe;
    }
    if (normalized == QLatin1String("ja_jp") || normalized == QLatin1String("ja") ||
        normalized == QLatin1String("jp") || normalized == QLatin1String("japanese")) {
        return UiLanguage::JaJp;
    }
    if (normalized == QLatin1String("ko_kr") || normalized == QLatin1String("ko") ||
        normalized == QLatin1String("kr") || normalized == QLatin1String("korean")) {
        return UiLanguage::KoKr;
    }
    if (normalized == QLatin1String("es_es") || normalized == QLatin1String("es") ||
        normalized == QLatin1String("spanish")) {
        return UiLanguage::EsEs;
    }
    return UiLanguage::ZhCn;
}

QString uiLanguageLabel(UiLanguage lang) {
    switch (lang) {
    case UiLanguage::ZhCn:
        return QStringLiteral("简体中文");
    case UiLanguage::ZhTw:
        return QStringLiteral("繁體中文");
    case UiLanguage::EnUs:
        return QStringLiteral("English");
    case UiLanguage::FrFr:
        return QStringLiteral("Français");
    case UiLanguage::DeDe:
        return QStringLiteral("Deutsch");
    case UiLanguage::JaJp:
        return QStringLiteral("日本語");
    case UiLanguage::KoKr:
        return QStringLiteral("한국어");
    case UiLanguage::EsEs:
        return QStringLiteral("Español");
    }
    return QStringLiteral("简体中文");
}

UiLanguage &currentUiLanguageStorage() {
    static UiLanguage storage = UiLanguage::ZhCn;
    return storage;
}

UiLanguage currentUiLanguage() {
    return currentUiLanguageStorage();
}

void setCurrentUiLanguage(UiLanguage lang) {
    currentUiLanguageStorage() = lang;
}

void preloadUiLanguage(UiLanguage lang) {
    ensureBuiltinLocalePreloaded(lang);
}

bool isUiLanguagePreloaded(UiLanguage lang) {
    if (lang == UiLanguage::ZhCn)
        return true;
    QMutexLocker locker(&builtinCacheMutex());
    return builtinLocaleCacheStorage().contains(lang);
}

void warmupUiLanguagesAsync() {
    static std::atomic<bool> started{false};
    if (started.exchange(true))
        return;
    ensureResourcesInitialized();
    (void)loadBuiltinModuleIds();
    const QVector<UiLanguage> langs = supportedUiLanguages();
    const UiLanguage active = currentUiLanguage();
    std::thread([langs, active]() {
        for (const UiLanguage lang : langs) {
            if (QCoreApplication::closingDown())
                return;
            if (lang == UiLanguage::ZhCn || lang == active)
                continue;
            preloadUiLanguage(lang);
        }
    }).detach();
}

void evictInactiveUiLanguages(UiLanguage keep) {
    QMutexLocker locker(&builtinCacheMutex());
    auto &cache = builtinLocaleCacheStorage();
    for (auto it = cache.begin(); it != cache.end(); ) {
        if (it.key() != keep || keep == UiLanguage::ZhCn)
            it = cache.erase(it);
        else
            ++it;
    }
}

int loadedBuiltinUiLanguageCount() {
    QMutexLocker locker(&builtinCacheMutex());
    return builtinLocaleCacheStorage().size();
}

QStringList availableTranslationModules() {
    return loadBuiltinModuleIds();
}

QString trModuleText(const QString &moduleName, const QString &zhCnText, UiLanguage lang) {
    return translateRecursive(moduleName, zhCnText, lang, 0);
}

QString trText(const QString &zhCnText, UiLanguage lang) {
    return trModuleText(QString{}, zhCnText, lang);
}

QStringList availableTranslationKeys() {
    QSet<QString> keySet;
    const LocalePackData zhPack = builtinLocalePackCopy(UiLanguage::ZhCn);
    for (auto it = zhPack.flat.constBegin(); it != zhPack.flat.constEnd(); ++it)
        keySet.insert(it.key());
    for (const UiLanguage lang : supportedUiLanguages()) {
        if (lang == UiLanguage::ZhCn)
            continue;
        const LocalePackData pack = builtinLocalePackCopy(lang);
        for (auto it = pack.flat.constBegin(); it != pack.flat.constEnd(); ++it)
            keySet.insert(it.key());
    }

    {
        QMutexLocker locker(&translationMutex());
        const auto &customPacks = customLocalePacksStorage();
        for (auto locIt = customPacks.constBegin(); locIt != customPacks.constEnd(); ++locIt) {
            for (auto modIt = locIt->modules.constBegin(); modIt != locIt->modules.constEnd(); ++modIt) {
                for (auto it = modIt->constBegin(); it != modIt->constEnd(); ++it)
                    keySet.insert(it.key());
            }
        }
    }

    QStringList keys = keySet.values();
    std::sort(keys.begin(), keys.end());
    return keys;
}

QByteArray exportTranslationJson(UiLanguage lang, const QString &moduleName) {
    const LocalePackData zhPack = builtinLocalePackCopy(UiLanguage::ZhCn);
    const LocalePackData targetPack =
        (lang == UiLanguage::ZhCn) ? zhPack : builtinLocalePackCopy(lang);

    KeyDict merged;
    if (!moduleName.isEmpty()) {
        const KeyDict zhMod = zhPack.modules.value(moduleName);
        const KeyDict targetMod = targetPack.modules.value(moduleName);
        for (auto it = zhMod.constBegin(); it != zhMod.constEnd(); ++it)
            merged.insert(it.key(), targetMod.value(it.key()));
    } else {
        for (auto it = zhPack.flat.constBegin(); it != zhPack.flat.constEnd(); ++it)
            merged.insert(it.key(), targetPack.flat.value(it.key()));
        for (auto it = targetPack.flat.constBegin(); it != targetPack.flat.constEnd(); ++it) {
            if (!merged.contains(it.key()))
                merged.insert(it.key(), it.value());
        }
    }

    {
        QMutexLocker locker(&translationMutex());
        const auto &customPacks = customLocalePacksStorage();
        const auto locIt = customPacks.constFind(lang);
        if (locIt != customPacks.constEnd()) {
            if (!moduleName.isEmpty()) {
                const KeyDict customMod = locIt->modules.value(moduleName);
                for (auto it = customMod.constBegin(); it != customMod.constEnd(); ++it)
                    merged.insert(it.key(), it.value());
            } else {
                for (auto it = locIt->flat.constBegin(); it != locIt->flat.constEnd(); ++it)
                    merged.insert(it.key(), it.value());
            }
        }
    }

    QStringList keys = merged.keys();
    std::sort(keys.begin(), keys.end());

    QJsonObject entriesObj;
    for (const QString &key : keys) {
        const QString val = (lang == UiLanguage::ZhCn && merged.value(key).isEmpty())
                                ? key
                                : merged.value(key);
        entriesObj.insert(key, val);
    }

    if (!moduleName.isEmpty()) {
        QJsonObject wrapper;
        wrapper.insert(QStringLiteral("locale"), uiLanguageKey(lang));
        wrapper.insert(QStringLiteral("module"), moduleName);
        wrapper.insert(QStringLiteral("version"), 1);
        wrapper.insert(QStringLiteral("entries"), entriesObj);
        return QJsonDocument(wrapper).toJson(QJsonDocument::Indented);
    }

    return QJsonDocument(entriesObj).toJson(QJsonDocument::Indented);
}

QByteArray exportTranslationJson() {
    return exportTranslationJson(UiLanguage::EnUs, QString{});
}

bool loadCustomTranslationsForLanguage(UiLanguage lang,
                                       const QByteArray &jsonBytes,
                                       const QString &moduleName,
                                       QString *error) {
    QString detectedLocale;
    QString detectedModule;
    KeyDict parsed;
    if (!parseTranslationPayload(jsonBytes, detectedLocale, detectedModule, parsed, error))
        return false;

    const UiLanguage targetLang = detectedLocale.isEmpty() ? lang : uiLanguageFromKey(detectedLocale);
    const QString targetModule = !moduleName.trimmed().isEmpty()
                                     ? moduleName.trimmed()
                                     : (!detectedModule.isEmpty() ? detectedModule : QStringLiteral("__global__"));

    {
        QMutexLocker locker(&translationMutex());
        auto &packs = customLocalePacksStorage();
        LocalePackData &pack = packs[targetLang];
        if (parsed.isEmpty() && targetModule == QLatin1String("__global__")) {
            pack.modules.clear();
        } else {
            pack.modules[targetModule] = std::move(parsed);
        }
        rebuildFlatCustomDict(pack);
    }
    if (error)
        error->clear();
    return true;
}

bool loadCustomTranslations(const QByteArray &jsonBytes, QString *error) {
    return loadCustomTranslationsForLanguage(UiLanguage::EnUs, jsonBytes, QString{}, error);
}

void setExternalTranslationsDirectory(const QString &dirPath) {
    QMutexLocker locker(&translationMutex());
    externalTranslationsDirStorage() = QDir::cleanPath(dirPath.trimmed());
}

QString externalTranslationsDirectory() {
    QMutexLocker locker(&translationMutex());
    return externalTranslationsDirStorage();
}

int loadExternalTranslationsFromDirectory(const QString &dirPath, QString *error) {
    const QString trimmed = dirPath.trimmed();
    if (trimmed.isEmpty()) {
        if (error)
            error->clear();
        return 0;
    }
    const QDir root(trimmed);
    if (!root.exists()) {
        if (error)
            error->clear();
        return 0;
    }

    int count = 0;
    QStringList errs;
    const QStringList jsonFilters = {QStringLiteral("*.json")};

    // 1. `<dir>/<locale>.json` flat packs
    const QFileInfoList topFiles = root.entryInfoList(jsonFilters, QDir::Files | QDir::Readable);
    for (const QFileInfo &fi : topFiles) {
        const QString base = fi.completeBaseName();
        if (base == QLatin1String("modules") || base == QLatin1String("schema"))
            continue;
        QFile f(fi.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly))
            continue;
        QString err;
        if (loadCustomTranslationsForLanguage(uiLanguageFromKey(base), f.readAll(), QString{}, &err))
            ++count;
        else if (!err.isEmpty())
            errs << QStringLiteral("%1: %2").arg(fi.fileName(), err);
    }

    // 2. `<dir>/<locale>/<module>.json` modular packs
    const QFileInfoList subDirs = root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QFileInfo &dirInfo : subDirs) {
        const UiLanguage lang = uiLanguageFromKey(dirInfo.fileName());
        if (uiLanguageKey(lang).compare(dirInfo.fileName(), Qt::CaseInsensitive) != 0 &&
            dirInfo.fileName().compare(QStringLiteral("zh-tw"), Qt::CaseInsensitive) != 0) {
            // Skip unrelated directories, but allow standard locale folder names.
            const QString normalized = dirInfo.fileName().toLower().replace(QLatin1Char('-'), QLatin1Char('_'));
            if (normalized != QLatin1String("zh_cn") && normalized != QLatin1String("zh_tw") &&
                normalized != QLatin1String("en_us") && normalized != QLatin1String("fr_fr") &&
                normalized != QLatin1String("de_de") && normalized != QLatin1String("ja_jp") &&
                normalized != QLatin1String("ko_kr") && normalized != QLatin1String("es_es")) {
                continue;
            }
        }
        const QDir locDir(dirInfo.absoluteFilePath());
        const QFileInfoList modFiles = locDir.entryInfoList(jsonFilters, QDir::Files | QDir::Readable);
        for (const QFileInfo &fi : modFiles) {
            const QString base = fi.completeBaseName();
            if (base == QLatin1String("manifest"))
                continue;
            QFile f(fi.absoluteFilePath());
            if (!f.open(QIODevice::ReadOnly))
                continue;
            QString err;
            if (loadCustomTranslationsForLanguage(lang, f.readAll(), base, &err))
                ++count;
            else if (!err.isEmpty())
                errs << QStringLiteral("%1/%2: %3").arg(dirInfo.fileName(), fi.fileName(), err);
        }
    }

    if (error)
        *error = errs.join(QStringLiteral("; "));
    return count;
}

TranslationCoverage translationCoverage(UiLanguage lang, const QString &moduleName) {
    TranslationCoverage cov;
    const LocalePackData zhPack = builtinLocalePackCopy(UiLanguage::ZhCn);
    const LocalePackData targetPack =
        (lang == UiLanguage::ZhCn) ? zhPack : builtinLocalePackCopy(lang);

    QStringList keys;
    if (!moduleName.isEmpty()) {
        keys = zhPack.modules.value(moduleName).keys();
    } else {
        keys = zhPack.flat.keys();
    }
    std::sort(keys.begin(), keys.end());
    cov.totalKeys = keys.size();

    QMutexLocker locker(&translationMutex());
    const auto customLocIt = customLocalePacksStorage().constFind(lang);
    for (const QString &key : keys) {
        if (lang == UiLanguage::ZhCn) {
            ++cov.translatedKeys;
            continue;
        }
        QString val;
        if (customLocIt != customLocalePacksStorage().constEnd())
            val = lookupCustom(*customLocIt, moduleName, key);
        if (val.isEmpty())
            val = lookupBuiltin(targetPack, moduleName, key);
        if (!val.isEmpty())
            ++cov.translatedKeys;
        else
            cov.missingKeys.append(key);
    }
    return cov;
}

void resetCustomTranslations(std::optional<UiLanguage> lang) {
    QMutexLocker locker(&translationMutex());
    if (!lang.has_value()) {
        customLocalePacksStorage().clear();
    } else {
        customLocalePacksStorage().remove(*lang);
    }
}

} // namespace quesail
