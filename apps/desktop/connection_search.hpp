#pragma once

#include "quesail/i18n.hpp"
#include <QChar>
#include <QLatin1String>
#include <QString>
#include <QStringList>
#include <QVector>
#include <algorithm>
#include <iterator>
#include <utility>

namespace quesail::ui {
namespace detail {

// Sorted Unicode table for Hanzi in connection type labels (including zh_TW and common DB terms).
inline constexpr std::pair<char16_t, const char *> kConnectionHanziPinyin[] = {
    {u'\u4e03', "qi"},
    {u'\u4e32', "chuan"},
    {u'\u4e3a', "wei"},
    {u'\u4e49', "yi"},
    {u'\u4e91', "yun"},
    {u'\u4ed3', "cang"},
    {u'\u4f18', "you"},
    {u'\u4fe1', "xin"},
    {u'\u5009', "cang"},
    {u'\u503c', "zhi"},
    {u'\u50a8', "chu"},
    {u'\u512a', "you"},
    {u'\u5132', "chu"},
    {u'\u5173', "guan"},
    {u'\u517c', "jian"},
    {u'\u51c6', "zhun"},
    {u'\u5206', "fen"},
    {u'\u5217', "lie"},
    {u'\u52a1', "wu"},
    {u'\u52a8', "dong"},
    {u'\u52d5', "dong"},
    {u'\u52d9', "wu"},
    {u'\u534e', "hua"},
    {u'\u5357', "nan"},
    {u'\u539f', "yuan"},
    {u'\u53e3', "kou"},
    {u'\u5411', "xiang"},
    {u'\u548c', "he"},
    {u'\u56fe', "tu"},
    {u'\u5716', "tu"},
    {u'\u58a8', "mo"},
    {u'\u5922', "meng"},
    {u'\u5927', "da"},
    {u'\u5b58', "cun"},
    {u'\u5b98', "guan"},
    {u'\u5b9a', "ding"},
    {u'\u5bb9', "rong"},
    {u'\u5bf9', "dui"},
    {u'\u5c0d', "dui"},
    {u'\u5c71', "shan"},
    {u'\u5d16', "ya"},
    {u'\u5e03', "bu"},
    {u'\u5e8f', "xu"},
    {u'\u5e93', "ku"},
    {u'\u5eab', "ku"},
    {u'\u5f00', "kai"},
    {u'\u5f0f', "shi"},
    {u'\u6069', "en"},
    {u'\u606f', "xi"},
    {u'\u636e', "ju"},
    {u'\u63a5', "jie"},
    {u'\u641c', "sou"},
    {u'\u64da', "ju"},
    {u'\u6570', "shu"},
    {u'\u6578', "shu"},
    {u'\u6587', "wen"},
    {u'\u65b9', "fang"},
    {u'\u65f6', "shi"},
    {u'\u661f', "xing"},
    {u'\u6642', "shi"},
    {u'\u670d', "fu"},
    {u'\u6807', "biao"},
    {u'\u6863', "dang"},
    {u'\u68a6', "meng"},
    {u'\u6a19', "biao"},
    {u'\u6a21', "mo"},
    {u'\u6a94', "dang"},
    {u'\u6d77', "hai"},
    {u'\u6d88', "xiao"},
    {u'\u6e90', "yuan"},
    {u'\u6e96', "zhun"},
    {u'\u701a', "han"},
    {u'\u70ab', "xuan"},
    {u'\u70b9', "dian"},
    {u'\u70ba', "wei"},
    {u'\u7248', "ban"},
    {u'\u725b', "niu"},
    {u'\u73af', "huan"},
    {u'\u74b0', "huan"},
    {u'\u751f', "sheng"},
    {u'\u7528', "yong"},
    {u'\u795e', "shen"},
    {u'\u79d1', "ke"},
    {u'\u7bc0', "jie"},
    {u'\u7bc6', "zhuan"},
    {u'\u7cfb', "xi"},
    {u'\u7d22', "suo"},
    {u'\u7fa9', "yi"},
    {u'\u817e', "teng"},
    {u'\u81ea', "zi"},
    {u'\u8282', "jie"},
    {u'\u83ef', "hua"},
    {u'\u84dd', "lan"},
    {u'\u85cd', "lan"},
    {u'\u865a', "xu"},
    {u'\u865b', "xu"},
    {u'\u8a0a', "xun"},
    {u'\u8a66', "shi"},
    {u'\u8abf', "tiao"},
    {u'\u8baf', "xun"},
    {u'\u8bd5', "shi"},
    {u'\u8c03', "tiao"},
    {u'\u8c37', "gu"},
    {u'\u8c61', "xiang"},
    {u'\u8fbe', "da"},
    {u'\u8fde', "lian"},
    {u'\u901a', "tong"},
    {u'\u9023', "lian"},
    {u'\u9054', "da"},
    {u'\u91cc', "li"},
    {u'\u91cf', "liang"},
    {u'\u91d1', "jin"},
    {u'\u9375', "jian"},
    {u'\u952e', "jian"},
    {u'\u958b', "kai"},
    {u'\u95dc', "guan"},
    {u'\u961f', "dui"},
    {u'\u963f', "a"},
    {u'\u968a', "dui"},
    {u'\u96f2', "yun"},
    {u'\u9a30', "teng"},
    {u'\u9a45', "qu"},
    {u'\u9a71', "qu"},
    {u'\u9ad8', "gao"},
    {u'\u9ede', "dian"},
};

inline const char *lookupHanziPinyin(char16_t code) {
    const auto begin = std::begin(kConnectionHanziPinyin);
    const auto end = std::end(kConnectionHanziPinyin);
    const auto it = std::lower_bound(begin, end, code, [](const auto &entry, char16_t key) {
        return entry.first < key;
    });
    return (it != end && it->first == code) ? it->second : nullptr;
}

inline bool isAsciiAlnum(QChar ch) {
    const ushort u = ch.unicode();
    return (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9');
}

inline QChar toLowerAscii(QChar ch) {
    const ushort u = ch.unicode();
    return (u >= 'A' && u <= 'Z') ? QChar(static_cast<ushort>(u + ('a' - 'A'))) : ch;
}

inline QStringList splitWhitespaceTerms(const QString &text) {
    QStringList terms;
    QString current;
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (ch.isSpace()) {
            if (!current.isEmpty()) {
                terms.append(current);
                current.clear();
            }
        } else {
            current.append(ch);
        }
    }
    if (!current.isEmpty())
        terms.append(current);
    return terms;
}

} // namespace detail

/**
 * @brief Match a single ASCII query token against the Chinese Pinyin of @p displayName.
 * Supports full Pinyin substrings, initialisms (including trailing ASCII like `zdymysql`),
 * and syllable-boundary-anchored fuzzy Pinyin subsequences (e.g. `hano` -> `瀚高`).
 */
inline bool matchesChineseNamePinyin(const QString &displayName, const QString &term) {
    QString q;
    q.reserve(term.size());
    bool hasLetter = false;
    for (int i = 0; i < term.size(); ++i) {
        const QChar ch = term.at(i);
        if (ch.unicode() > 0x7f)
            return false;
        if (detail::isAsciiAlnum(ch)) {
            const QChar lower = detail::toLowerAscii(ch);
            if (lower.unicode() >= 'a' && lower.unicode() <= 'z')
                hasLetter = true;
            q.append(lower);
        }
    }
    if (q.isEmpty() || !hasLetter)
        return false;

    QStringList cjkSyllables;
    QString fullCombined;
    QString initialsCombined;
    QString asciiRun;
    auto flushAscii = [&] {
        if (asciiRun.isEmpty())
            return;
        fullCombined.append(asciiRun);
        initialsCombined.append(asciiRun);
        asciiRun.clear();
    };

    for (int i = 0; i < displayName.size(); ++i) {
        const QChar ch = displayName.at(i);
        if (const char *py = detail::lookupHanziPinyin(static_cast<char16_t>(ch.unicode()))) {
            flushAscii();
            const QString syllable = QString::fromLatin1(py);
            cjkSyllables.append(syllable);
            fullCombined.append(syllable);
            initialsCombined.append(syllable.at(0));
        } else if (detail::isAsciiAlnum(ch)) {
            asciiRun.append(detail::toLowerAscii(ch));
        } else {
            flushAscii();
        }
    }
    flushAscii();

    if (cjkSyllables.isEmpty())
        return false;

    if (fullCombined.contains(q) || initialsCombined.contains(q))
        return true;

    QString joined;
    QVector<int> starts;
    starts.reserve(cjkSyllables.size());
    for (const QString &syllable : cjkSyllables) {
        starts.append(joined.size());
        joined.append(syllable);
    }
    for (int st : starts) {
        if (joined.at(st) != q.at(0))
            continue;
        int qi = 1;
        for (int j = st + 1; qi < q.size() && j < joined.size(); ++j) {
            if (joined.at(j) == q.at(qi))
                ++qi;
        }
        if (qi == q.size())
            return true;
    }
    return false;
}

/**
 * @brief Match a connection type card against a search query.
 * Pinyin matching activates when the active UI language is Simplified or Traditional Chinese.
 */
inline bool matchesConnectionTypeQuery(const QString &displayName, const QString &provider,
                                       const QString &translatedProvider, const QString &rawQuery,
                                       quesail::UiLanguage language) {
    const QString trimmed = rawQuery.trimmed();
    if (trimmed.isEmpty())
        return true;

    if (displayName.contains(trimmed, Qt::CaseInsensitive) ||
        provider.contains(trimmed, Qt::CaseInsensitive) ||
        translatedProvider.contains(trimmed, Qt::CaseInsensitive)) {
        return true;
    }

    if (language != quesail::UiLanguage::ZhCn && language != quesail::UiLanguage::ZhTw)
        return false;

    const QStringList terms = detail::splitWhitespaceTerms(trimmed);
    for (const QString &term : terms) {
        const bool direct = displayName.contains(term, Qt::CaseInsensitive) ||
                            provider.contains(term, Qt::CaseInsensitive) ||
                            translatedProvider.contains(term, Qt::CaseInsensitive);
        if (!direct && !matchesChineseNamePinyin(displayName, term))
            return false;
    }
    return !terms.isEmpty();
}

} // namespace quesail::ui
