#pragma once

#include <QByteArray>
#include <QMetaType>
#include <QString>
#include <QStringList>

namespace quesail {

/**
 * Supported desktop UI languages.
 */
enum class UiLanguage {
    ZhCn,
    EnUs
};

/**
 * Returns the stable serialization key for a UI language ("zh_CN" or "en_US").
 */
QString uiLanguageKey(UiLanguage lang);

/**
 * Parses a UI language key (defaults to UiLanguage::ZhCn for empty or unknown keys).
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
 * Translates a Simplified Chinese UI string into the target language.
 * Uses custom overrides first, then the built-in dictionary, falling back to zhCnText.
 */
QString trText(const QString &zhCnText, UiLanguage lang = currentUiLanguage());

/**
 * Returns all sorted zh_CN keys available across the built-in and custom dictionaries.
 */
QStringList availableTranslationKeys();

/**
 * Exports the combined zh_CN -> en_US dictionary as a sorted, indented JSON object.
 */
QByteArray exportTranslationJson();

/**
 * Loads custom zh_CN -> en_US translation overrides from a JSON object.
 * Replaces any previously loaded custom overrides on success.
 */
bool loadCustomTranslations(const QByteArray &jsonBytes, QString *error = nullptr);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::UiLanguage)
