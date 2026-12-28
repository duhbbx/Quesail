// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/result_profiler.hpp"

#include "quesail/i18n.hpp"

#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>
#include <limits>

namespace quesail {
namespace {

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load(std::memory_order_relaxed);
}

bool isNumericMetaType(int typeId) {
    return typeId == QMetaType::Int || typeId == QMetaType::UInt ||
           typeId == QMetaType::LongLong || typeId == QMetaType::ULongLong ||
           typeId == QMetaType::Double || typeId == QMetaType::Float ||
           typeId == QMetaType::Short || typeId == QMetaType::UShort;
}

bool isDeclaredNumericType(const QString &typeName) {
    const QString t = typeName.toLower();
    return t.contains(QLatin1String("int")) || t.contains(QLatin1String("decimal")) ||
           t.contains(QLatin1String("numeric")) || t.contains(QLatin1String("float")) ||
           t.contains(QLatin1String("double")) || t.contains(QLatin1String("real")) ||
           t.contains(QLatin1String("number")) || t.contains(QLatin1String("money"));
}

bool isDeclaredTemporalType(const QString &typeName) {
    const QString t = typeName.toLower();
    return t.contains(QLatin1String("date")) || t.contains(QLatin1String("time")) ||
           t.contains(QLatin1String("year"));
}

bool isDeclaredBooleanType(const QString &typeName) {
    const QString t = typeName.toLower();
    return t == QLatin1String("bool") || t == QLatin1String("boolean") ||
           t == QLatin1String("tinyint(1)");
}

bool isDeclaredBinaryType(const QString &typeName) {
    const QString t = typeName.toLower();
    return t.contains(QLatin1String("blob")) || t.contains(QLatin1String("binary")) ||
           t.contains(QLatin1String("bytea")) || t.contains(QLatin1String("raw")) ||
           t.contains(QLatin1String("image"));
}

bool isDeclaredJsonType(const QString &typeName) {
    const QString t = typeName.toLower();
    return t.contains(QLatin1String("json"));
}

bool parseDoubleStrict(const QVariant &v, double &out, bool &nonFinite) {
    nonFinite = false;
    const int tid = v.userType();
    if (tid == QMetaType::Bool || tid == QMetaType::QByteArray)
        return false;
    if (isNumericMetaType(tid)) {
        bool ok = false;
        const double d = v.toDouble(&ok);
        if (!ok)
            return false;
        if (!std::isfinite(d)) {
            nonFinite = true;
            return false;
        }
        out = d;
        return true;
    }
    const QString trimmed = v.toString().trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 64)
        return false;
    if (trimmed.compare(QLatin1String("nan"), Qt::CaseInsensitive) == 0 ||
        trimmed.compare(QLatin1String("inf"), Qt::CaseInsensitive) == 0 ||
        trimmed.compare(QLatin1String("-inf"), Qt::CaseInsensitive) == 0 ||
        trimmed.compare(QLatin1String("infinity"), Qt::CaseInsensitive) == 0 ||
        trimmed.compare(QLatin1String("-infinity"), Qt::CaseInsensitive) == 0) {
        nonFinite = true;
        return false;
    }
    bool ok = false;
    const double d = QLocale::c().toDouble(trimmed, &ok);
    if (!ok)
        return false;
    if (!std::isfinite(d)) {
        nonFinite = true;
        return false;
    }
    out = d;
    return true;
}

QDateTime parseTemporalValue(const QVariant &v) {
    const int tid = v.userType();
    if (tid == QMetaType::QDateTime)
        return v.toDateTime();
    if (tid == QMetaType::QDate) {
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
        return v.toDate().startOfDay();
#else
        return QDateTime(v.toDate());
#endif
    }
    const QString s = v.toString().trimmed();
    if (s.size() < 8 || s.size() > 40)
        return {};
    const QChar c0 = s.at(0);
    if (!c0.isDigit())
        return {};
    QDateTime dt = QDateTime::fromString(s, Qt::ISODateWithMs);
    if (dt.isValid())
        return dt;
    dt = QDateTime::fromString(s, Qt::ISODate);
    if (dt.isValid())
        return dt;
    dt = QDateTime::fromString(s, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    if (dt.isValid())
        return dt;
    dt = QDateTime::fromString(s, QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
    if (dt.isValid())
        return dt;
    const QDate d = QDate::fromString(s, QStringLiteral("yyyy-MM-dd"));
    if (d.isValid()) {
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
        return d.startOfDay();
#else
        return QDateTime(d);
#endif
    }
    return {};
}

double quantileSorted(const QVector<double> &sorted, double q) {
    if (sorted.isEmpty())
        return 0.0;
    if (sorted.size() == 1)
        return sorted.at(0);
    const double pos = qBound(0.0, q, 1.0) * double(sorted.size() - 1);
    const int lo = int(std::floor(pos));
    const int hi = qMin(lo + 1, int(sorted.size()) - 1);
    const double frac = pos - double(lo);
    return sorted.at(lo) + (sorted.at(hi) - sorted.at(lo)) * frac;
}

QString formatCompactNumber(double val) {
    if (!std::isfinite(val))
        return QStringLiteral("NaN");
    const double av = std::fabs(val);
    if (av >= 1e9)
        return QString::number(val / 1e9, 'f', 1) + QLatin1Char('B');
    if (av >= 1e6)
        return QString::number(val / 1e6, 'f', 1) + QLatin1Char('M');
    if (av >= 1e4)
        return QString::number(val / 1e3, 'f', 1) + QLatin1Char('K');
    if (av > 0.0 && av < 0.01)
        return QString::number(val, 'g', 3);
    if (std::fabs(val - std::round(val)) < 1e-9 && av < 1e12)
        return QString::number(qint64(std::llround(val)));
    return QString::number(val, 'f', av >= 100.0 ? 1 : 2);
}

QString formatTemporalSpan(qint64 secs) {
    const qint64 absSecs = secs < 0 ? -secs : secs;
    if (absSecs >= 86400LL * 365LL) {
        const double years = double(absSecs) / (86400.0 * 365.25);
        return quesail::trText(QStringLiteral("%1 年")).arg(QString::number(years, 'f', 1));
    }
    if (absSecs >= 86400LL) {
        const qint64 days = absSecs / 86400LL;
        return quesail::trText(QStringLiteral("%1 天")).arg(days);
    }
    if (absSecs >= 3600LL) {
        return quesail::trText(QStringLiteral("%1 小时")).arg(absSecs / 3600LL);
    }
    if (absSecs >= 60LL) {
        return quesail::trText(QStringLiteral("%1 分钟")).arg(absSecs / 60LL);
    }
    return quesail::trText(QStringLiteral("%1 秒")).arg(absSecs);
}

QString displayKeyForValue(const QVariant &v, bool &isNull) {
    if (!v.isValid() || v.isNull()) {
        isNull = true;
        return QStringLiteral("NULL");
    }
    isNull = false;
    if (v.userType() == QMetaType::QByteArray) {
        const QByteArray bytes = v.toByteArray();
        const int preview = qMin(int(bytes.size()), 32);
        return QStringLiteral("0x") + QString::fromLatin1(bytes.left(preview).toHex()) +
               (int(bytes.size()) > preview ? QStringLiteral("…") : QString());
    }
    if (v.userType() == QMetaType::Bool)
        return v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    const QString s = v.toString();
    return s.size() > 160 ? s.left(160) : s;
}

void addQualityFlag(ColumnProfile &col,
                    const QString &code,
                    const QString &label,
                    const QString &detail,
                    ProfileQualitySeverity severity) {
    ProfileQualityFlag f;
    f.code = code;
    f.label = label;
    f.detail = detail;
    f.severity = severity;
    col.qualityFlags.push_back(f);
    if (int(severity) > int(col.maxSeverity))
        col.maxSeverity = severity;
    if (severity != ProfileQualitySeverity::Info)
        col.hasQualityWarning = true;
}

QString csvEscape(const QString &s) {
    if (s.contains(QLatin1Char(',')) || s.contains(QLatin1Char('"')) ||
        s.contains(QLatin1Char('\n')) || s.contains(QLatin1Char('\r'))) {
        QString escaped = s;
        escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + escaped + QLatin1Char('"');
    }
    return s;
}

QString mdEscape(QString s) {
    s.replace(QLatin1Char('|'), QStringLiteral("\\|"));
    s.replace(QLatin1Char('\r'), QLatin1Char(' '));
    s.replace(QLatin1Char('\n'), QLatin1Char(' '));
    return s;
}

struct PatternCounters {
    qint64 uuid = 0;
    qint64 email = 0;
    qint64 url = 0;
    qint64 ipv4 = 0;
    qint64 json = 0;
    qint64 isoDate = 0;
    qint64 pureNum = 0;
};

void classifyStringPattern(const QString &trimmed, PatternCounters &pc) {
    static const QRegularExpression kUuidRe(QStringLiteral("^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$"));
    static const QRegularExpression kEmailRe(QStringLiteral("^[^\\s@]+@[^\\s@]+\\.[^\\s@]{2,}$"));
    static const QRegularExpression kUrlRe(QStringLiteral("^https?://[^\\s]+$"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kIpv4Re(QStringLiteral("^(?:(?:25[0-5]|2[0-4]\\d|1?\\d?\\d)\\.){3}(?:25[0-5]|2[0-4]\\d|1?\\d?\\d)$"));
    static const QRegularExpression kIsoDateRe(QStringLiteral("^\\d{4}-\\d{2}-\\d{2}(?:[ T]\\d{2}:\\d{2}:\\d{2}(?:\\.\\d+)?(?:Z|[+-]\\d{2}:?\\d{2})?)?$"));
    static const QRegularExpression kPureNumRe(QStringLiteral("^[+-]?\\d+(?:\\.\\d+)?$"));

    const int n = int(trimmed.size());
    if (n == 36 && kUuidRe.match(trimmed).hasMatch()) {
        ++pc.uuid;
    } else if (n >= 7 && (trimmed.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) ||
                          trimmed.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) &&
               kUrlRe.match(trimmed).hasMatch()) {
        ++pc.url;
    } else if (n >= 5 && n <= 254 && trimmed.contains(QLatin1Char('@')) &&
               kEmailRe.match(trimmed).hasMatch()) {
        ++pc.email;
    } else if (n >= 7 && n <= 15 && kIpv4Re.match(trimmed).hasMatch()) {
        ++pc.ipv4;
    } else if (n >= 2 && ((trimmed.startsWith(QLatin1Char('{')) && trimmed.endsWith(QLatin1Char('}'))) ||
                          (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']'))))) {
        QJsonParseError err{};
        QJsonDocument::fromJson(trimmed.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError)
            ++pc.json;
    } else if (n >= 10 && n <= 35 && kIsoDateRe.match(trimmed).hasMatch()) {
        ++pc.isoDate;
    } else if (n <= 40 && kPureNumRe.match(trimmed).hasMatch()) {
        ++pc.pureNum;
    }
}

void finalizeColumnMetrics(ColumnProfile &col) {
    if (col.totalRows > 0) {
        col.fillRatePercent = double(col.nonNullCount) * 100.0 / double(col.totalRows);
        col.nullRatePercent = 100.0 - col.fillRatePercent;
        col.emptyRatePercent = double(col.emptyStringCount + col.whitespaceOnlyCount) * 100.0 / double(col.totalRows);
    }
    col.validNonEmptyCount = qMax<qint64>(0, col.nonNullCount - col.emptyStringCount - col.whitespaceOnlyCount);
    if (col.nonNullCount > 0)
        col.cardinalityPercent = double(col.distinctCount) * 100.0 / double(col.nonNullCount);
    col.inferredKindLabel = columnProfileKindLabel(col.inferredKind);

    if (col.nonNullCount == 0) {
        col.cardinalityTag = quesail::trText(QStringLiteral("全空"));
    } else if (col.distinctCount == 1) {
        col.cardinalityTag = quesail::trText(QStringLiteral("常量"));
    } else if (!col.distinctApproximate && col.nullCount == 0 && col.distinctCount == col.totalRows) {
        col.cardinalityTag = quesail::trText(QStringLiteral("主键候选"));
    } else if (col.distinctCount <= 20 && col.cardinalityPercent < 25.0) {
        col.cardinalityTag = quesail::trText(QStringLiteral("低基数枚举"));
    } else if (col.cardinalityPercent >= 80.0) {
        col.cardinalityTag = quesail::trText(QStringLiteral("高基数"));
    } else {
        col.cardinalityTag = quesail::trText(QStringLiteral("中等基数"));
    }
}

} // namespace

QString columnProfileKindLabel(ColumnProfileKind kind) {
    switch (kind) {
    case ColumnProfileKind::AllNull: return quesail::trText(QStringLiteral("全空"));
    case ColumnProfileKind::Numeric: return quesail::trText(QStringLiteral("数值"));
    case ColumnProfileKind::String: return quesail::trText(QStringLiteral("文本"));
    case ColumnProfileKind::Temporal: return quesail::trText(QStringLiteral("日期时间"));
    case ColumnProfileKind::Boolean: return quesail::trText(QStringLiteral("布尔"));
    case ColumnProfileKind::Binary: return quesail::trText(QStringLiteral("二进制"));
    case ColumnProfileKind::JsonLike: return QStringLiteral("JSON");
    case ColumnProfileKind::Mixed: return quesail::trText(QStringLiteral("混合"));
    case ColumnProfileKind::Unknown: return quesail::trText(QStringLiteral("未知"));
    }
    return quesail::trText(QStringLiteral("未知"));
}

DatasetProfileReport computeDatasetProfile(const QueryResult &result,
                                           const DatasetProfileOptions &options,
                                           const Cancellation &cancel) {
    QElapsedTimer timer;
    timer.start();

    DatasetProfileReport report;
    report.title = result.title;
    report.columnCount = int(result.columns.size());
    report.totalRows = int(result.rows.size());
    report.estimatedBytes = result.cachedBytes;

    const int rowCap = qBound(1, options.maxRows, 100000);
    const int distinctCap = qBound(10, options.maxDistinctPerColumn, 50000);
    const int topLimit = qBound(1, options.topLimit, 100);
    const int binCount = qBound(4, options.histogramBins, 24);
    const int sampledRows = qMin(int(result.rows.size()), rowCap);
    report.sampledRows = sampledRows;
    report.truncated = result.truncated || int(result.rows.size()) > rowCap;
    report.scopeLabel = report.truncated
        ? quesail::trText(QStringLiteral("客户端采样 (%1 行 · 已截断)")).arg(sampledRows)
        : quesail::trText(QStringLiteral("客户端统计 (%1 行)")).arg(sampledRows);

    if (report.columnCount == 0) {
        report.elapsedMs = timer.elapsed();
        return report;
    }

    report.columns.reserve(report.columnCount);
    double fillRateSum = 0.0;

    for (int c = 0; c < report.columnCount; ++c) {
        if (isCancelled(cancel)) {
            report.cancelled = true;
            break;
        }
        ColumnProfile col;
        col.columnIndex = c;
        col.columnName = result.columns.at(c);
        if (c < int(result.columnTypes.size()))
            col.declaredType = result.columnTypes.at(c);
        col.totalRows = sampledRows;

        QHash<QString, qint64> freqMap;
        freqMap.reserve(qMin(sampledRows, 1024));
        QVector<double> numericVals;
        QVector<qint64> temporalSecs;
        PatternCounters pc;
        bool hasTextBounds = false;
        qint64 totalTextLen = 0;
        qint64 textCount = 0;
        qint64 totalByteLen = 0;
        qint64 binaryCount = 0;
        qint64 boolCount = 0;
        qint64 nonNumericStringCount = 0;
        qint64 patternSampled = 0;
        const int patternCap = 5000;
        qint64 minTempSec = 0;
        qint64 maxTempSec = 0;
        qint64 nullBucketCount = 0;
        bool distOverflow = false;
        double numSum = 0.0;
        qint64 numMinMaxSet = 0;

        for (int r = 0; r < sampledRows; ++r) {
            if ((r & 4095) == 0 && isCancelled(cancel)) {
                report.cancelled = true;
                break;
            }
            const auto &row = result.rows.at(r);
            const QVariant v = c < int(row.size()) ? row.at(c) : QVariant{};
            bool isNull = false;
            const QString key = displayKeyForValue(v, isNull);
            if (isNull) {
                ++col.nullCount;
                ++nullBucketCount;
                continue;
            }
            ++col.nonNullCount;

            auto fit = freqMap.find(key);
            if (fit != freqMap.end()) {
                ++(*fit);
            } else if (int(freqMap.size()) < distinctCap) {
                freqMap.insert(key, 1);
            } else {
                distOverflow = true;
            }

            const int tid = v.userType();
            if (tid == QMetaType::Bool) {
                ++boolCount;
                if (v.toBool()) ++col.trueCount;
                else ++col.falseCount;
                const QString boolText = v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
                if (!hasTextBounds) { col.minText = col.maxText = boolText; hasTextBounds = true; }
                else {
                    if (boolText < col.minText) col.minText = boolText;
                    if (boolText > col.maxText) col.maxText = boolText;
                }
                continue;
            }
            if (tid == QMetaType::QByteArray) {
                const qint64 blen = qint64(v.toByteArray().size());
                if (binaryCount == 0) {
                    col.minByteLength = col.maxByteLength = blen;
                } else {
                    if (blen < col.minByteLength) col.minByteLength = blen;
                    if (blen > col.maxByteLength) col.maxByteLength = blen;
                }
                totalByteLen += blen;
                ++binaryCount;
                continue;
            }

            const QString rawText = v.toString();
            const int len = int(rawText.size());
            if (textCount == 0) {
                col.minLength = col.maxLength = len;
            } else {
                if (len < col.minLength) col.minLength = len;
                if (len > col.maxLength) col.maxLength = len;
            }
            totalTextLen += len;
            ++textCount;

            if (!hasTextBounds) {
                col.minText = col.maxText = rawText.left(128);
                hasTextBounds = true;
            } else {
                const QString cmp = rawText.left(128);
                if (cmp < col.minText) col.minText = cmp;
                if (cmp > col.maxText) col.maxText = cmp;
            }

            if (len == 0) {
                ++col.emptyStringCount;
            } else {
                const QString trimmed = rawText.trimmed();
                if (trimmed.isEmpty()) {
                    ++col.whitespaceOnlyCount;
                } else {
                    if (int(trimmed.size()) != len)
                        ++col.leadingTrailingSpaceCount;
                    if (options.detectSemanticPatterns && patternSampled < patternCap && !isNumericMetaType(tid)) {
                        classifyStringPattern(trimmed, pc);
                        ++patternSampled;
                    }
                }
                if (len <= 4096) {
                    const auto np = visualizeNonPrintableUnicode(rawText, 4096);
                    if (np.hasHiddenChars)
                        ++col.invisibleCharCount;
                }
            }

            double numVal = 0.0;
            bool nonFinite = false;
            if (parseDoubleStrict(v, numVal, nonFinite)) {
                ++col.numericCount;
                numericVals.push_back(numVal);
                numSum += numVal;
                if (numVal == 0.0) ++col.zeroCount;
                else if (numVal < 0.0) ++col.negativeCount;
                else ++col.positiveCount;
                if (numMinMaxSet == 0) {
                    col.minNum = col.maxNum = numVal;
                    numMinMaxSet = 1;
                } else {
                    if (numVal < col.minNum) col.minNum = numVal;
                    if (numVal > col.maxNum) col.maxNum = numVal;
                }
            } else if (nonFinite) {
                ++col.nonFiniteCount;
            } else if (len > 0 && !rawText.trimmed().isEmpty()) {
                ++nonNumericStringCount;
            }

            if (tid == QMetaType::QDateTime || tid == QMetaType::QDate ||
                isDeclaredTemporalType(col.declaredType) ||
                (!isNumericMetaType(tid) && len >= 8 && len <= 35 && rawText.at(0).isDigit() && rawText.contains(QLatin1Char('-')))) {
                const QDateTime dt = parseTemporalValue(v);
                if (dt.isValid()) {
                    const qint64 sec = dt.toSecsSinceEpoch();
                    if (temporalSecs.isEmpty()) {
                        minTempSec = maxTempSec = sec;
                        col.minTemporalText = col.maxTemporalText = rawText;
                    } else {
                        if (sec < minTempSec) { minTempSec = sec; col.minTemporalText = rawText; }
                        if (sec > maxTempSec) { maxTempSec = sec; col.maxTemporalText = rawText; }
                    }
                    temporalSecs.push_back(sec);
                }
            }
        }

        if (report.cancelled)
            break;

        // Distinct & frequency distribution
        col.distinctApproximate = distOverflow;
        col.distinctCount = qint64(freqMap.size());
        qint64 uniqueOnce = 0;
        QVector<ValueFrequencyEntry> entries;
        entries.reserve(int(freqMap.size()) + (nullBucketCount > 0 ? 1 : 0));
        for (auto it = freqMap.constBegin(); it != freqMap.constEnd(); ++it) {
            if (it.value() == 1)
                ++uniqueOnce;
            ValueFrequencyEntry e;
            e.displayValue = it.key();
            e.isNull = false;
            e.count = it.value();
            e.percent = col.totalRows > 0 ? double(it.value()) * 100.0 / double(col.totalRows) : 0.0;
            entries.push_back(e);
        }
        col.uniqueOnceCount = uniqueOnce;
        col.duplicateCount = qMax<qint64>(0, col.nonNullCount - col.distinctCount);
        if (nullBucketCount > 0) {
            ValueFrequencyEntry ne;
            ne.displayValue = QStringLiteral("NULL");
            ne.isNull = true;
            ne.count = nullBucketCount;
            ne.percent = col.totalRows > 0 ? double(nullBucketCount) * 100.0 / double(col.totalRows) : 0.0;
            entries.push_back(ne);
        }
        sortValueFrequencies(entries, ValueFrequencySort::CountDesc);
        if (int(entries.size()) > topLimit) {
            col.otherDistinctCount = int(entries.size()) - topLimit;
            qint64 otherCount = 0;
            for (int i = topLimit; i < int(entries.size()); ++i)
                otherCount += entries.at(i).count;
            col.otherValueCount = otherCount;
            entries.resize(topLimit);
        }
        col.topValues = std::move(entries);

        // String length & semantic patterns
        if (textCount > 0) {
            col.hasTextLength = true;
            col.avgLength = double(totalTextLen) / double(textCount);
        }
        if (binaryCount > 0) {
            col.hasBinaryLength = true;
            col.avgByteLength = double(totalByteLen) / double(binaryCount);
        }
        if (patternSampled > 0) {
            auto pushPat = [&](const QString &k, const QString &lbl, qint64 cnt) {
                if (cnt <= 0) return;
                SemanticPatternMatch m;
                m.patternKey = k;
                m.label = lbl;
                m.count = cnt;
                m.percent = double(cnt) * 100.0 / double(patternSampled);
                col.semanticPatterns.push_back(m);
            };
            pushPat(QStringLiteral("uuid"), QStringLiteral("UUID"), pc.uuid);
            pushPat(QStringLiteral("email"), QStringLiteral("Email"), pc.email);
            pushPat(QStringLiteral("url"), QStringLiteral("URL"), pc.url);
            pushPat(QStringLiteral("ipv4"), QStringLiteral("IPv4"), pc.ipv4);
            pushPat(QStringLiteral("json"), QStringLiteral("JSON"), pc.json);
            pushPat(QStringLiteral("iso_date"), quesail::trText(QStringLiteral("ISO 日期")), pc.isoDate);
            pushPat(QStringLiteral("numeric_text"), quesail::trText(QStringLiteral("纯数字串")), pc.pureNum);
            std::sort(col.semanticPatterns.begin(), col.semanticPatterns.end(),
                      [](const SemanticPatternMatch &a, const SemanticPatternMatch &b) {
                          return a.count > b.count;
                      });
        }

        // Numeric quantiles, stdDev, outliers, histogram
        if (!numericVals.isEmpty()) {
            col.hasNumeric = true;
            col.hasNumericZeroNegStats = true;
            col.sum = numSum;
            col.mean = numSum / double(numericVals.size());
            double varSum = 0.0;
            for (double nv : numericVals) {
                const double diff = nv - col.mean;
                varSum += diff * diff;
            }
            col.stdDev = numericVals.size() > 1 ? std::sqrt(varSum / double(numericVals.size())) : 0.0;

            std::sort(numericVals.begin(), numericVals.end());
            col.hasQuantiles = true;
            col.minNum = numericVals.first();
            col.maxNum = numericVals.last();
            col.p05 = quantileSorted(numericVals, 0.05);
            col.q1 = quantileSorted(numericVals, 0.25);
            col.median = quantileSorted(numericVals, 0.50);
            col.q3 = quantileSorted(numericVals, 0.75);
            col.p95 = quantileSorted(numericVals, 0.95);
            col.iqr = col.q3 - col.q1;
            col.outlierLowerFence = col.q1 - 1.5 * col.iqr;
            col.outlierUpperFence = col.q3 + 1.5 * col.iqr;

            if (options.computeOutliers && numericVals.size() >= 8) {
                QVector<double> sampleDoubles;
                const bool useZ = col.stdDev > 1e-12;
                for (double nv : numericVals) {
                    const bool isLow = (col.iqr > 0.0) && (nv < col.outlierLowerFence);
                    const bool isHigh = (col.iqr > 0.0) && (nv > col.outlierUpperFence);
                    if (isLow) ++col.lowOutlierCount;
                    if (isHigh) ++col.highOutlierCount;
                    if ((isLow || isHigh) && int(sampleDoubles.size()) < 8)
                        sampleDoubles.push_back(nv);
                    if (useZ && std::fabs((nv - col.mean) / col.stdDev) > 3.0)
                        ++col.zScoreOutlierCount;
                }
                for (double sv : sampleDoubles)
                    col.outlierSamples.push_back(formatCompactNumber(sv));
            }

            // Equal-width histogram
            if (col.maxNum > col.minNum) {
                col.histogram.resize(binCount);
                const double span = col.maxNum - col.minNum;
                const double width = span / double(binCount);
                for (int b = 0; b < binCount; ++b) {
                    auto &bin = col.histogram[b];
                    bin.lower = col.minNum + double(b) * width;
                    bin.upper = (b == binCount - 1) ? col.maxNum : (bin.lower + width);
                    bin.label = QStringLiteral("[%1, %2%3")
                                    .arg(formatCompactNumber(bin.lower),
                                         formatCompactNumber(bin.upper),
                                         b == binCount - 1 ? QStringLiteral("]") : QStringLiteral(")"));
                    if (options.computeOutliers && numericVals.size() >= 8 && col.iqr > 0.0) {
                        if (bin.lower < col.outlierLowerFence || bin.upper > col.outlierUpperFence)
                            bin.hasOutliers = true;
                    }
                }
                for (double nv : numericVals) {
                    int idx = int(std::floor((nv - col.minNum) / width));
                    idx = qBound(0, idx, binCount - 1);
                    ++col.histogram[idx].count;
                }
                for (int b = 0; b < binCount; ++b) {
                    col.histogram[b].percent = double(col.histogram[b].count) * 100.0 / double(numericVals.size());
                }
            } else {
                NumericHistogramBin bin;
                bin.lower = bin.upper = col.minNum;
                bin.count = int(numericVals.size());
                bin.percent = 100.0;
                bin.label = formatCompactNumber(col.minNum);
                col.histogram.push_back(bin);
            }
        }

        // Temporal bucketing
        if (!temporalSecs.isEmpty()) {
            col.hasTemporal = true;
            const qint64 spanSecs = qMax<qint64>(0, maxTempSec - minTempSec);
            col.temporalSpanText = formatTemporalSpan(spanSecs);
            enum class BucketGranularity { Year, Month, Day };
            BucketGranularity gran = BucketGranularity::Day;
            if (spanSecs >= 86400LL * 365LL * 3LL) gran = BucketGranularity::Year;
            else if (spanSecs >= 86400LL * 90LL) gran = BucketGranularity::Month;

            QHash<QString, qint64> bmap;
            for (qint64 s : temporalSecs) {
                const QDateTime dt = QDateTime::fromSecsSinceEpoch(s, Qt::UTC);
                QString lbl;
                if (gran == BucketGranularity::Year) lbl = dt.toString(QStringLiteral("yyyy"));
                else if (gran == BucketGranularity::Month) lbl = dt.toString(QStringLiteral("yyyy-MM"));
                else lbl = dt.toString(QStringLiteral("yyyy-MM-dd"));
                bmap[lbl] = bmap.value(lbl) + 1;
            }
            QStringList bkeys = bmap.keys();
            bkeys.sort();
            const int maxBuckets = 16;
            const int takeBuckets = qMin(int(bkeys.size()), maxBuckets);
            for (int i = 0; i < takeBuckets; ++i) {
                const QString &bk = bkeys.at(i);
                const qint64 cnt = bmap.value(bk);
                TemporalBucket tb;
                tb.label = bk;
                tb.count = cnt;
                tb.percent = double(cnt) * 100.0 / double(temporalSecs.size());
                col.temporalBuckets.push_back(tb);
            }
        }

        // Infer logical kind
        if (col.nonNullCount == 0) {
            col.inferredKind = ColumnProfileKind::AllNull;
        } else if ((binaryCount > 0 && binaryCount >= col.nonNullCount * 0.8) || isDeclaredBinaryType(col.declaredType)) {
            col.inferredKind = ColumnProfileKind::Binary;
        } else if ((boolCount > 0 && boolCount == col.nonNullCount) || isDeclaredBooleanType(col.declaredType)) {
            col.inferredKind = ColumnProfileKind::Boolean;
        } else if (isDeclaredJsonType(col.declaredType) || (patternSampled > 0 && pc.json * 10 >= patternSampled * 8)) {
            col.inferredKind = ColumnProfileKind::JsonLike;
        } else if (col.hasTemporal && qint64(temporalSecs.size()) * 10 >= col.nonNullCount * 8) {
            col.inferredKind = ColumnProfileKind::Temporal;
        } else if (col.hasNumeric && (col.numericCount * 10 >= col.nonNullCount * 9 || isDeclaredNumericType(col.declaredType))) {
            col.inferredKind = ColumnProfileKind::Numeric;
        } else if (col.hasNumeric && nonNumericStringCount > 0 &&
                   col.numericCount > 0 &&
                   double(col.numericCount) / double(col.nonNullCount) >= 0.15) {
            col.inferredKind = ColumnProfileKind::Mixed;
        } else {
            col.inferredKind = ColumnProfileKind::String;
        }

        col.truncated = report.truncated || col.distinctApproximate;
        finalizeColumnMetrics(col);

        // Quality flags
        if (col.nonNullCount == 0 && col.totalRows > 0) {
            addQualityFlag(col, QStringLiteral("all_null"),
                           quesail::trText(QStringLiteral("全空列")),
                           quesail::trText(QStringLiteral("所有采样行均为 NULL")),
                           ProfileQualitySeverity::Critical);
        } else if (col.nullRatePercent > 90.0) {
            addQualityFlag(col, QStringLiteral("high_null"),
                           quesail::trText(QStringLiteral("极高空值")),
                           quesail::trText(QStringLiteral("NULL 占比 %1%")).arg(QString::number(col.nullRatePercent, 'f', 1)),
                           ProfileQualitySeverity::Critical);
        } else if (col.nullRatePercent > 50.0) {
            addQualityFlag(col, QStringLiteral("high_null"),
                           quesail::trText(QStringLiteral("高空值")),
                           quesail::trText(QStringLiteral("NULL 占比 %1%")).arg(QString::number(col.nullRatePercent, 'f', 1)),
                           ProfileQualitySeverity::Warning);
        }
        if (col.nonNullCount > 1 && col.distinctCount == 1) {
            addQualityFlag(col, QStringLiteral("constant_column"),
                           quesail::trText(QStringLiteral("常量列")),
                           quesail::trText(QStringLiteral("所有非空值完全相同")),
                           ProfileQualitySeverity::Info);
        }
        if (col.nullCount > 0 && (col.emptyStringCount + col.whitespaceOnlyCount) > 0) {
            addQualityFlag(col, QStringLiteral("empty_null_mix"),
                           quesail::trText(QStringLiteral("空串混用")),
                           quesail::trText(QStringLiteral("同时存在 %1 个 NULL 与 %2 个空串/空白"))
                               .arg(col.nullCount)
                               .arg(col.emptyStringCount + col.whitespaceOnlyCount),
                           ProfileQualitySeverity::Warning);
        }
        if (col.leadingTrailingSpaceCount > 0) {
            addQualityFlag(col, QStringLiteral("dirty_whitespace"),
                           quesail::trText(QStringLiteral("首尾空白")),
                           quesail::trText(QStringLiteral("发现 %1 行包含前导或尾随空白字符")).arg(col.leadingTrailingSpaceCount),
                           ProfileQualitySeverity::Warning);
        }
        if (col.invisibleCharCount > 0) {
            addQualityFlag(col, QStringLiteral("invisible_chars"),
                           quesail::trText(QStringLiteral("不可见字符")),
                           quesail::trText(QStringLiteral("发现 %1 行包含控制或零宽字符")).arg(col.invisibleCharCount),
                           ProfileQualitySeverity::Warning);
        }
        if (col.lowOutlierCount + col.highOutlierCount > 0) {
            addQualityFlag(col, QStringLiteral("outliers"),
                           quesail::trText(QStringLiteral("存在异常值")),
                           quesail::trText(QStringLiteral("IQR 离群点 %1 个（低 %2 / 高 %3）"))
                               .arg(col.lowOutlierCount + col.highOutlierCount)
                               .arg(col.lowOutlierCount)
                               .arg(col.highOutlierCount),
                           ProfileQualitySeverity::Warning);
        }
        if (col.inferredKind == ColumnProfileKind::Mixed) {
            addQualityFlag(col, QStringLiteral("mixed_types"),
                           quesail::trText(QStringLiteral("混合类型")),
                           quesail::trText(QStringLiteral("文本列中同时包含数值与非数值内容")),
                           ProfileQualitySeverity::Warning);
        }

        fillRateSum += col.fillRatePercent;
        if (col.hasQualityWarning) ++report.alertColumnCount;
        if (col.nullRatePercent > 50.0) ++report.highNullColumnCount;
        if (col.lowOutlierCount + col.highOutlierCount > 0) ++report.outlierColumnCount;
        report.columns.push_back(std::move(col));
    }

    if (!report.columns.isEmpty())
        report.avgFillRatePercent = fillRateSum / double(report.columns.size());
    report.elapsedMs = timer.elapsed();
    return report;
}

QString exportDatasetProfileMarkdown(const DatasetProfileReport &report) {
    QStringList lines;
    lines << QStringLiteral("# %1").arg(report.title.isEmpty() ? quesail::trText(QStringLiteral("数据剖析报告")) : report.title);
    lines << QString();
    lines << QStringLiteral("- **%1**: %2").arg(quesail::trText(QStringLiteral("统计范围")), report.scopeLabel);
    lines << QStringLiteral("- **%1**: %2 | **%3**: %4 | **%5**: %6% | **%7**: %8 | **%9**: %10 ms")
                 .arg(quesail::trText(QStringLiteral("总行数")))
                 .arg(report.totalRows)
                 .arg(quesail::trText(QStringLiteral("字段数")))
                 .arg(report.columnCount)
                 .arg(quesail::trText(QStringLiteral("平均填充率")))
                 .arg(QString::number(report.avgFillRatePercent, 'f', 1))
                 .arg(quesail::trText(QStringLiteral("质量提示字段")))
                 .arg(report.alertColumnCount)
                 .arg(quesail::trText(QStringLiteral("耗时")))
                 .arg(report.elapsedMs);
    lines << QString();
    lines << QStringLiteral("| # | %1 | %2 | %3 | %4 | %5 | %6 | %7 | %8 |")
                 .arg(quesail::trText(QStringLiteral("字段")),
                      quesail::trText(QStringLiteral("类型")),
                      quesail::trText(QStringLiteral("填充率")),
                      quesail::trText(QStringLiteral("空值")),
                      quesail::trText(QStringLiteral("去重")),
                      quesail::trText(QStringLiteral("最小值")),
                      quesail::trText(QStringLiteral("最大值")),
                      quesail::trText(QStringLiteral("质量提示")));
    lines << QStringLiteral("|---:|---|---|---:|---:|---:|---|---|---|");
    for (const auto &c : report.columns) {
        QStringList flagLabels;
        for (const auto &f : c.qualityFlags)
            flagLabels.push_back(f.label);
        lines << QStringLiteral("| %1 | %2 | %3 | %4% | %5 | %6%7 | %8 | %9 | %10 |")
                     .arg(c.columnIndex + 1)
                     .arg(mdEscape(c.columnName),
                          mdEscape(c.declaredType.isEmpty() ? c.inferredKindLabel : c.declaredType))
                     .arg(QString::number(c.fillRatePercent, 'f', 1))
                     .arg(c.nullCount)
                     .arg(c.distinctCount)
                     .arg(c.distinctApproximate ? QStringLiteral("+") : QString())
                     .arg(mdEscape(c.minText.left(32)),
                          mdEscape(c.maxText.left(32)),
                          mdEscape(flagLabels.join(QStringLiteral(", "))));
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString exportDatasetProfileCsv(const DatasetProfileReport &report) {
    QStringList lines;
    lines << QStringLiteral("index,column,declared_type,inferred_kind,total_rows,non_null,null_count,empty_count,fill_rate_pct,distinct_count,cardinality_pct,cardinality_tag,min_value,max_value,mean,median,stddev,outliers,quality_flags");
    for (const auto &c : report.columns) {
        QStringList flags;
        for (const auto &f : c.qualityFlags)
            flags.push_back(f.code);
        lines << QStringList{
            QString::number(c.columnIndex + 1),
            csvEscape(c.columnName),
            csvEscape(c.declaredType),
            csvEscape(c.inferredKindLabel),
            QString::number(c.totalRows),
            QString::number(c.nonNullCount),
            QString::number(c.nullCount),
            QString::number(c.emptyStringCount + c.whitespaceOnlyCount),
            QString::number(c.fillRatePercent, 'f', 2),
            QString::number(c.distinctCount),
            QString::number(c.cardinalityPercent, 'f', 2),
            csvEscape(c.cardinalityTag),
            csvEscape(c.minText.left(80)),
            csvEscape(c.maxText.left(80)),
            c.hasNumeric ? QString::number(c.mean, 'g', 8) : QString(),
            c.hasQuantiles ? QString::number(c.median, 'g', 8) : QString(),
            c.hasNumeric ? QString::number(c.stdDev, 'g', 8) : QString(),
            QString::number(c.lowOutlierCount + c.highOutlierCount),
            csvEscape(flags.join(QLatin1Char(';')))
        }.join(QLatin1Char(','));
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString exportDatasetProfileJson(const DatasetProfileReport &report) {
    QJsonArray colsArr;
    for (const auto &c : report.columns) {
        QJsonArray flagsArr;
        for (const auto &f : c.qualityFlags) {
            flagsArr.push_back(QJsonObject{
                {QStringLiteral("code"), f.code},
                {QStringLiteral("label"), f.label},
                {QStringLiteral("detail"), f.detail},
                {QStringLiteral("severity"), int(f.severity)}
            });
        }
        QJsonArray topsArr;
        for (const auto &tv : c.topValues) {
            topsArr.push_back(QJsonObject{
                {QStringLiteral("value"), tv.displayValue},
                {QStringLiteral("isNull"), tv.isNull},
                {QStringLiteral("count"), double(tv.count)},
                {QStringLiteral("percent"), tv.percent}
            });
        }
        QJsonObject co{
            {QStringLiteral("columnIndex"), c.columnIndex},
            {QStringLiteral("columnName"), c.columnName},
            {QStringLiteral("declaredType"), c.declaredType},
            {QStringLiteral("inferredKind"), c.inferredKindLabel},
            {QStringLiteral("totalRows"), double(c.totalRows)},
            {QStringLiteral("nonNullCount"), double(c.nonNullCount)},
            {QStringLiteral("nullCount"), double(c.nullCount)},
            {QStringLiteral("emptyStringCount"), double(c.emptyStringCount)},
            {QStringLiteral("whitespaceOnlyCount"), double(c.whitespaceOnlyCount)},
            {QStringLiteral("fillRatePercent"), c.fillRatePercent},
            {QStringLiteral("distinctCount"), double(c.distinctCount)},
            {QStringLiteral("cardinalityPercent"), c.cardinalityPercent},
            {QStringLiteral("cardinalityTag"), c.cardinalityTag},
            {QStringLiteral("minText"), c.minText},
            {QStringLiteral("maxText"), c.maxText},
            {QStringLiteral("qualityFlags"), flagsArr},
            {QStringLiteral("topValues"), topsArr}
        };
        if (c.hasNumeric) {
            co.insert(QStringLiteral("mean"), c.mean);
            co.insert(QStringLiteral("stdDev"), c.stdDev);
            co.insert(QStringLiteral("zeroCount"), double(c.zeroCount));
            co.insert(QStringLiteral("negativeCount"), double(c.negativeCount));
            co.insert(QStringLiteral("outliers"), double(c.lowOutlierCount + c.highOutlierCount));
        }
        if (c.hasQuantiles) {
            co.insert(QStringLiteral("q1"), c.q1);
            co.insert(QStringLiteral("median"), c.median);
            co.insert(QStringLiteral("q3"), c.q3);
        }
        colsArr.push_back(co);
    }
    QJsonObject root{
        {QStringLiteral("title"), report.title},
        {QStringLiteral("scopeLabel"), report.scopeLabel},
        {QStringLiteral("totalRows"), double(report.totalRows)},
        {QStringLiteral("sampledRows"), double(report.sampledRows)},
        {QStringLiteral("columnCount"), report.columnCount},
        {QStringLiteral("avgFillRatePercent"), report.avgFillRatePercent},
        {QStringLiteral("alertColumnCount"), report.alertColumnCount},
        {QStringLiteral("truncated"), report.truncated},
        {QStringLiteral("serverExact"), report.serverExact},
        {QStringLiteral("elapsedMs"), double(report.elapsedMs)},
        {QStringLiteral("columns"), colsArr}
    };
    return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

QString buildDatasetProfileAiPrompt(const DatasetProfileReport &report,
                                    const QString &tableOrSqlHint) {
    QStringList lines;
    lines << quesail::trText(QStringLiteral("请基于以下数据剖析报告，分析数据质量问题、潜在业务异常，并给出建索引、约束与清洗建议："));
    if (!tableOrSqlHint.trimmed().isEmpty())
        lines << QStringLiteral("%1: %2").arg(quesail::trText(QStringLiteral("数据来源")), tableOrSqlHint.trimmed().left(300));
    lines << quesail::trText(QStringLiteral("概览：总行数 %1，字段数 %2，平均填充率 %3%，质量提示字段 %4 个（%5）"))
                 .arg(report.totalRows)
                 .arg(report.columnCount)
                 .arg(QString::number(report.avgFillRatePercent, 'f', 1))
                 .arg(report.alertColumnCount)
                 .arg(report.scopeLabel);
    lines << QString();
    const int limit = qMin(int(report.columns.size()), 40);
    for (int i = 0; i < limit; ++i) {
        const auto &c = report.columns.at(i);
        QStringList flags;
        for (const auto &f : c.qualityFlags)
            flags.push_back(f.label);
        QString line = quesail::trText(QStringLiteral("- `%1` (%2): 填充率 %3%, NULL %4, 去重 %5%6 (%7)"))
                           .arg(c.columnName,
                                c.declaredType.isEmpty() ? c.inferredKindLabel : c.declaredType,
                                QString::number(c.fillRatePercent, 'f', 1))
                           .arg(c.nullCount)
                           .arg(c.distinctCount)
                           .arg(c.distinctApproximate ? QStringLiteral("+") : QString(),
                                c.cardinalityTag);
        if (c.hasNumeric) {
            line += QStringLiteral(", min=%1 max=%2 mean=%3")
                        .arg(formatCompactNumber(c.minNum),
                             formatCompactNumber(c.maxNum),
                             formatCompactNumber(c.mean));
            if (c.lowOutlierCount + c.highOutlierCount > 0)
                line += QStringLiteral(" outliers=%1").arg(c.lowOutlierCount + c.highOutlierCount);
        }
        if (!flags.isEmpty())
            line += QStringLiteral(" [%1]").arg(flags.join(QStringLiteral(", ")));
        lines << line;
    }
    if (int(report.columns.size()) > limit)
        lines << quesail::trText(QStringLiteral("（其余 %1 个字段已省略）")).arg(int(report.columns.size()) - limit);
    return lines.join(QLatin1Char('\n'));
}

DatasetProfileDiffReport compareDatasetProfiles(const DatasetProfileReport &left,
                                                const DatasetProfileReport &right) {
    DatasetProfileDiffReport diff;
    diff.leftTitle = left.title;
    diff.rightTitle = right.title;
    diff.leftRows = left.totalRows;
    diff.rightRows = right.totalRows;

    QHash<QString, int> rightIndex;
    for (int i = 0; i < int(right.columns.size()); ++i)
        rightIndex.insert(right.columns.at(i).columnName, i);

    QVector<bool> seenRight(int(right.columns.size()), false);

    for (const auto &lc : left.columns) {
        ColumnProfileDrift d;
        d.columnName = lc.columnName;
        d.leftFillRate = lc.fillRatePercent;
        d.leftDistinct = lc.distinctCount;
        d.leftCardinality = lc.cardinalityPercent;
        d.leftTop1 = lc.topValues.isEmpty() ? QString() : lc.topValues.first().displayValue;

        if (!rightIndex.contains(lc.columnName)) {
            d.driftKind = ColumnDriftKind::Removed;
            d.significantDrift = true;
            d.summary = quesail::trText(QStringLiteral("右侧缺失该列"));
            ++diff.removedCount;
            diff.columns.push_back(d);
            continue;
        }
        const int rIdx = rightIndex.value(lc.columnName);
        seenRight[rIdx] = true;
        const auto &rc = right.columns.at(rIdx);
        d.rightFillRate = rc.fillRatePercent;
        d.fillRateDelta = rc.fillRatePercent - lc.fillRatePercent;
        d.rightDistinct = rc.distinctCount;
        d.rightCardinality = rc.cardinalityPercent;
        d.cardinalityDelta = rc.cardinalityPercent - lc.cardinalityPercent;
        d.rightTop1 = rc.topValues.isEmpty() ? QString() : rc.topValues.first().displayValue;
        d.topValueChanged = (d.leftTop1 != d.rightTop1);

        QStringList reasons;
        if (std::fabs(d.fillRateDelta) >= 5.0) {
            d.significantDrift = true;
            reasons << quesail::trText(QStringLiteral("填充率 %1%"))
                           .arg((d.fillRateDelta >= 0 ? QStringLiteral("+") : QString()) + QString::number(d.fillRateDelta, 'f', 1));
        }
        if (lc.hasNumeric && rc.hasNumeric) {
            d.hasNumericMean = true;
            d.leftMean = lc.mean;
            d.rightMean = rc.mean;
            if (std::fabs(lc.mean) > 1e-9)
                d.meanDeltaPercent = (rc.mean - lc.mean) * 100.0 / std::fabs(lc.mean);
            else if (std::fabs(rc.mean) > 1e-9)
                d.meanDeltaPercent = 100.0;
            if (std::fabs(d.meanDeltaPercent) >= 15.0) {
                d.significantDrift = true;
                reasons << quesail::trText(QStringLiteral("均值 %1%"))
                               .arg((d.meanDeltaPercent >= 0 ? QStringLiteral("+") : QString()) + QString::number(d.meanDeltaPercent, 'f', 1));
            }
        }
        if (d.topValueChanged && (!d.leftTop1.isEmpty() || !d.rightTop1.isEmpty())) {
            d.significantDrift = true;
            reasons << quesail::trText(QStringLiteral("Top-1 变化"));
        }
        if (std::fabs(d.cardinalityDelta) >= 15.0) {
            d.significantDrift = true;
            reasons << quesail::trText(QStringLiteral("基数率 %1%"))
                           .arg((d.cardinalityDelta >= 0 ? QStringLiteral("+") : QString()) + QString::number(d.cardinalityDelta, 'f', 1));
        }

        if (d.significantDrift) {
            d.driftKind = ColumnDriftKind::Drifted;
            ++diff.driftedCount;
            d.summary = reasons.join(QStringLiteral(" · "));
        } else {
            d.driftKind = ColumnDriftKind::Unchanged;
            d.summary = quesail::trText(QStringLiteral("分布基本稳定"));
        }
        diff.columns.push_back(d);
    }

    for (int i = 0; i < int(right.columns.size()); ++i) {
        if (seenRight.at(i))
            continue;
        const auto &rc = right.columns.at(i);
        ColumnProfileDrift d;
        d.columnName = rc.columnName;
        d.driftKind = ColumnDriftKind::Added;
        d.significantDrift = true;
        d.rightFillRate = rc.fillRatePercent;
        d.rightDistinct = rc.distinctCount;
        d.rightCardinality = rc.cardinalityPercent;
        d.rightTop1 = rc.topValues.isEmpty() ? QString() : rc.topValues.first().displayValue;
        d.summary = quesail::trText(QStringLiteral("右侧新增该列"));
        ++diff.addedCount;
        diff.columns.push_back(d);
    }
    return diff;
}

QString exportDatasetProfileDiffMarkdown(const DatasetProfileDiffReport &diff) {
    QStringList lines;
    lines << QStringLiteral("# %1").arg(quesail::trText(QStringLiteral("数据分布对比报告")));
    lines << QString();
    lines << QStringLiteral("- %1: **%2** (%3 rows) vs **%4** (%5 rows)")
                 .arg(quesail::trText(QStringLiteral("对比对象")), diff.leftTitle)
                 .arg(diff.leftRows)
                 .arg(diff.rightTitle)
                 .arg(diff.rightRows);
    lines << QStringLiteral("- %1: %2 | %3: %4 | %5: %6")
                 .arg(quesail::trText(QStringLiteral("显著偏移")))
                 .arg(diff.driftedCount)
                 .arg(quesail::trText(QStringLiteral("新增列")))
                 .arg(diff.addedCount)
                 .arg(quesail::trText(QStringLiteral("移除列")))
                 .arg(diff.removedCount);
    lines << QString();
    lines << QStringLiteral("| %1 | %2 | %3 | %4 | Top-1 | %5 |")
                 .arg(quesail::trText(QStringLiteral("字段")),
                      quesail::trText(QStringLiteral("填充率 Δ")),
                      quesail::trText(QStringLiteral("基数 Δ")),
                      quesail::trText(QStringLiteral("均值 Δ%")),
                      quesail::trText(QStringLiteral("结论")));
    lines << QStringLiteral("|---|---:|---:|---:|---|---|");
    for (const auto &d : diff.columns) {
        const QString topShift = (d.leftTop1.isEmpty() && d.rightTop1.isEmpty())
            ? QStringLiteral("-")
            : (d.topValueChanged ? QStringLiteral("%1 → %2").arg(mdEscape(d.leftTop1.left(18)), mdEscape(d.rightTop1.left(18)))
                                 : mdEscape(d.leftTop1.left(24)));
        lines << QStringLiteral("| %1 | %2% | %3% | %4 | %5 | %6 |")
                     .arg(mdEscape(d.columnName))
                     .arg((d.fillRateDelta >= 0 ? QStringLiteral("+") : QString()) + QString::number(d.fillRateDelta, 'f', 1))
                     .arg((d.cardinalityDelta >= 0 ? QStringLiteral("+") : QString()) + QString::number(d.cardinalityDelta, 'f', 1))
                     .arg(d.hasNumericMean
                              ? ((d.meanDeltaPercent >= 0 ? QStringLiteral("+") : QString()) + QString::number(d.meanDeltaPercent, 'f', 1) + QLatin1Char('%'))
                              : QStringLiteral("-"))
                     .arg(topShift, mdEscape(d.summary));
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

} // namespace quesail
