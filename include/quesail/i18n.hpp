// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QMetaType>
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
#include <qhashfunctions.h>
#endif
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace quesail {

/**
 * Supported desktop UI languages.
 */
enum class UiLanguage {
    ZhCn,
    ZhTw,
    EnUs,
    FrFr,
    DeDe,
    JaJp,
    KoKr,
    EsEs
};

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
inline uint qHash(UiLanguage key, uint seed = 0) noexcept {
    return ::qHash(static_cast<int>(key), seed);
}
#endif

/**
 * Coverage report for a given UI language and optional module.
 */
struct TranslationCoverage {
    int totalKeys = 0;
    int translatedKeys = 0;
    QStringList missingKeys;
};

/**
 * Returns all supported UI languages in display order.
 */
QVector<UiLanguage> supportedUiLanguages();

/**
 * Returns the stable serialization key for a UI language (e.g. "zh_CN", "zh_TW", "en_US", "fr_FR", ...).
 */
QString uiLanguageKey(UiLanguage lang);

/**
 * Parses a UI language key or BCP-47 / short alias (defaults to UiLanguage::ZhCn for empty or unknown keys).
 */
UiLanguage uiLanguageFromKey(const QString &key);

/**
 * Returns the native display label for a UI language.
 */
QString uiLanguageLabel(UiLanguage lang);

/**
 * Mutable global storage for the active UI language (defaults to UiLanguage::ZhCn).
 */
UiLanguage &currentUiLanguageStorage();

/**
 * Returns the currently active UI language.
 */
UiLanguage currentUiLanguage();

/**
 * Updates the active UI language.
 */
void setCurrentUiLanguage(UiLanguage lang);

/**
 * Loads and caches the built-in translation pack for `lang` if not already loaded.
 * Safe to call from a background worker thread without blocking active UI lookups.
 */
void preloadUiLanguage(UiLanguage lang);

/**
 * Returns true if `lang`'s built-in translation pack is resident in memory (always true for ZhCn).
 */
bool isUiLanguagePreloaded(UiLanguage lang);

/**
 * Spawns a one-shot background warmup pass to preload all built-in UI language packs.
 */
void warmupUiLanguagesAsync();

/**
 * Evicts cached built-in locale packs other than `keep` to bound runtime memory footprint.
 */
void evictInactiveUiLanguages(UiLanguage keep = currentUiLanguage());

/**
 * Returns the number of built-in locale packs currently resident in memory.
 */
int loadedBuiltinUiLanguageCount();

/**
 * Returns the ordered list of modular i18n pack IDs ("common", "menu", "connection", "query", "migration", "tools").
 */
QStringList availableTranslationModules();

/**
 * Translates a Simplified Chinese UI string into the target language across all modules.
 * Uses custom overrides first, then the built-in modular packs, falling back to zhCnText.
 */
QString trText(const QString &zhCnText, UiLanguage lang = currentUiLanguage());

/**
 * Translates a Simplified Chinese UI string prioritizing a specific i18n module (e.g. "menu", "query").
 */
QString trModuleText(const QString &moduleName,
                     const QString &zhCnText,
                     UiLanguage lang = currentUiLanguage());

/**
 * Returns all sorted zh_CN keys available across the built-in and custom dictionaries.
 */
QStringList availableTranslationKeys();

/**
 * Exports the combined zh_CN -> en_US dictionary as a sorted, indented JSON object
 * (legacy compatible; see exportTranslationJson(UiLanguage, moduleName) for modular packs).
 */
QByteArray exportTranslationJson();

/**
 * Exports a dictionary or modular pack for the requested language and optional module.
 * When moduleName is empty, exports a flat sorted zh_CN -> target JSON object.
 * When moduleName is non-empty, exports a modular schema JSON document {locale, module, version, entries}.
 */
QByteArray exportTranslationJson(UiLanguage lang, const QString &moduleName = {});

/**
 * Loads custom zh_CN -> en_US translation overrides from a JSON object (replaces prior en_US custom overrides).
 */
bool loadCustomTranslations(const QByteArray &jsonBytes, QString *error = nullptr);

/**
 * Loads custom translations for a specific language and optional module.
 * Accepts both flat { "<zh_CN>": "<text>" } objects and modular { "locale": ..., "module": ..., "entries": { ... } } packs.
 */
bool loadCustomTranslationsForLanguage(UiLanguage lang,
                                       const QByteArray &jsonBytes,
                                       const QString &moduleName = {},
                                       QString *error = nullptr);

/**
 * Configures the directory scanned for external modular or flat language packs.
 */
void setExternalTranslationsDirectory(const QString &dirPath);

/**
 * Returns the currently configured external translations directory, if any.
 */
QString externalTranslationsDirectory();

/**
 * Loads external translations from `<dirPath>/<locale>/<module>.json` and `<dirPath>/<locale>.json`.
 * Returns the number of loaded files.
 */
int loadExternalTranslationsFromDirectory(const QString &dirPath, QString *error = nullptr);

/**
 * Computes translation completion coverage for a language (and optional module filter).
 */
TranslationCoverage translationCoverage(UiLanguage lang, const QString &moduleName = {});

/**
 * Clears custom translation overrides (all languages when lang is omitted, or a single language).
 */
void resetCustomTranslations(std::optional<UiLanguage> lang = std::nullopt);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::UiLanguage)
