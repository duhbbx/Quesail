// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "tablespace_pane_widgets.hpp"

#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "search_highlights.hpp"

#include <QApplication>
#include <QColor>
#include <QFontDatabase>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QVariantList>
#include <QVariantMap>
#include <algorithm>
#include <cmath>
#include <limits>

namespace quesail::ui {
namespace {

QColor withAlpha(const QString &hex, qreal alpha) {
    QColor c(hex);
    if (c.isValid())
        c.setAlphaF(std::clamp(alpha, qreal(0.0), qreal(1.0)));
    return c;
}

QString localizeTypeToken(const QString &raw, bool bigfile) {
    const QString upper = raw.trimmed().toUpper();
    QString base;
    if (upper == QLatin1String("PERMANENT"))
        base = quesail::trText(QStringLiteral("永久"));
    else if (upper == QLatin1String("TEMPORARY"))
        base = quesail::trText(QStringLiteral("临时"));
    else if (upper == QLatin1String("UNDO"))
        base = quesail::trText(QStringLiteral("撤销"));
    else if (upper == QLatin1String("GENERAL"))
        base = quesail::trText(QStringLiteral("通用"));
    else if (upper == QLatin1String("SINGLE"))
        base = quesail::trText(QStringLiteral("独立"));
    else
        base = raw.trimmed();

    if (bigfile && !base.isEmpty())
        return quesail::trText(QStringLiteral("%1 · 大文件")).arg(base);
    if (bigfile)
        return quesail::trText(QStringLiteral("大文件"));
    return base;
}

TablespaceStatusKind classifyStatus(const QString &rawStatus, bool readOnlyFlag) {
    const QString upper = rawStatus.trimmed().toUpper();
    if (readOnlyFlag || upper == QLatin1String("READ ONLY") || upper == QLatin1String("READONLY") ||
        upper == QLatin1String("READ_ONLY"))
        return TablespaceStatusKind::ReadOnly;
    if (upper == QLatin1String("CORRUPT") || upper == QLatin1String("INVALID") ||
        upper == QLatin1String("ERROR") || upper == QLatin1String("RES_OFFLINE") ||
        upper == QLatin1String("NEED_RECOVERY") || upper == QLatin1String("RECOVERY"))
        return TablespaceStatusKind::Alert;
    if (upper == QLatin1String("OFFLINE") || upper == QLatin1String("DISABLED") ||
        upper == QLatin1String("INACTIVE"))
        return TablespaceStatusKind::Offline;
    if (upper == QLatin1String("ONLINE") || upper == QLatin1String("ACTIVE") ||
        upper == QLatin1String("AVAILABLE") || upper == QLatin1String("NORMAL"))
        return TablespaceStatusKind::Online;
    return TablespaceStatusKind::Unknown;
}

qint64 parsePositiveBytes(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        return -1;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok && n >= 0)
        return n;
    const double d = v.toDouble(&ok);
    if (ok && std::isfinite(d) && d >= 0.0)
        return static_cast<qint64>(d);
    return -1;
}

QFont monospaceMetricsFont(const QFont &base) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
#else
    QFontDatabase db;
    QFont f = db.systemFont(QFontDatabase::FixedFont);
#endif
    const int px = base.pixelSize() > 0 ? base.pixelSize() : 12;
    f.setPixelSize(px);
    return f;
}

bool detectSystemSpace(const quesail::CatalogNode &node, quesail::TablespaceFamily family) {
    const QVariantMap &props = node.tableProperties;
    if (props.value(QStringLiteral("system")).toBool() ||
        props.value(QStringLiteral("reserved")).toBool() ||
        props.value(QStringLiteral("isSystem")).toBool()) {
        return true;
    }
    const QString upper = node.object.trimmed().toUpper();
    if (family == quesail::TablespaceFamily::PostgreSql || family == quesail::TablespaceFamily::Yugabyte)
        return upper == QLatin1String("PG_DEFAULT") || upper == QLatin1String("PG_GLOBAL");
    if (family == quesail::TablespaceFamily::Oracle || family == quesail::TablespaceFamily::OceanBaseOracle)
        return upper == QLatin1String("SYSTEM") || upper == QLatin1String("SYSAUX");
    if (family == quesail::TablespaceFamily::Dameng)
        return upper == QLatin1String("SYSTEM") || upper == QLatin1String("ROLL") ||
               upper == QLatin1String("TEMP") || upper == QLatin1String("MAIN") ||
               upper == QLatin1String("HMAIN");
    if (family == quesail::TablespaceFamily::SqlServer)
        return upper == QLatin1String("PRIMARY");
    if (family == quesail::TablespaceFamily::MySql || family == quesail::TablespaceFamily::MariaDb)
        return upper == QLatin1String("INNODB_SYSTEM") || upper == QLatin1String("INNODB_TEMPORARY");
    return false;
}

} // namespace

QString formatStorageBytes(qint64 bytes) {
    if (bytes < 0)
        return QStringLiteral("-");
    if (bytes == 0)
        return QStringLiteral("0 B");
    static const char *kUnits[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB"};
    double value = static_cast<double>(bytes);
    int unitIdx = 0;
    while (value >= 1024.0 && unitIdx < 5) {
        value /= 1024.0;
        ++unitIdx;
    }
    if (unitIdx == 0)
        return QStringLiteral("%1 B").arg(bytes);
    const int precision = (value >= 100.0) ? 0 : (value >= 10.0 ? 1 : 2);
    return QStringLiteral("%1 %2").arg(QString::number(value, 'f', precision), QLatin1String(kUnits[unitIdx]));
}

QString formatPropertySizeHint(const QString &propertyLabel, const QString &rawValue) {
    const QString trimmed = rawValue.trimmed();
    if (propertyLabel.contains(QStringLiteral("自动扩展步长")) &&
        (trimmed == quesail::trText(QStringLiteral("服务器默认")) || trimmed == QStringLiteral("服务器默认"))) {
        return quesail::trText(QStringLiteral("动态：1 页 → 1 MiB → 4 MiB"));
    }
    QString numeric = trimmed;
    const QString byteSuffix = quesail::trText(QStringLiteral(" 字节"));
    bool explicitBytes = false;
    if (numeric.endsWith(QStringLiteral(" 字节"))) {
        numeric.chop(3);
        explicitBytes = true;
    } else if (numeric.endsWith(byteSuffix)) {
        numeric.chop(byteSuffix.size());
        explicitBytes = true;
    }
    bool ok = false;
    const qint64 n = numeric.trimmed().toLongLong(&ok);
    if (!ok || n < 1024)
        return {};
    const QString label = propertyLabel;
    if (explicitBytes || label.contains(QStringLiteral("字节")) || label.contains(QLatin1String("bytes"), Qt::CaseInsensitive))
        return formatStorageBytes(n);
    if (label.contains(QLatin1String("KiB"), Qt::CaseInsensitive) || label.contains(QLatin1String("KB"), Qt::CaseInsensitive)) {
        if (n <= std::numeric_limits<qint64>::max() / 1024)
            return formatStorageBytes(n * 1024);
    } else if (label.contains(QLatin1String("MiB"), Qt::CaseInsensitive) || label.contains(QLatin1String("MB"), Qt::CaseInsensitive)) {
        if (n <= std::numeric_limits<qint64>::max() / 1048576)
            return formatStorageBytes(n * 1048576);
    }
    return {};
}

QString formatTablespacePropertyDisplay(const QString &propertyLabel, const QString &rawValue) {
    const QString trimmed = rawValue.trimmed();
    const QString upper = trimmed.toUpper();
    if (propertyLabel.contains(QStringLiteral("加密")) && !propertyLabel.contains(QStringLiteral("算法"))) {
        if (upper == QLatin1String("Y") || upper == QLatin1String("YES") ||
            upper == QLatin1String("TRUE") || upper == QLatin1String("1"))
            return quesail::trText(QStringLiteral("已加密"));
        if (upper == QLatin1String("N") || upper == QLatin1String("NO") ||
            upper == QLatin1String("FALSE") || upper == QLatin1String("0"))
            return quesail::trText(QStringLiteral("未加密"));
    }
    if (propertyLabel == QStringLiteral("用途"))
        return localizeTypeToken(trimmed, false);
    if (propertyLabel == QStringLiteral("状态")) {
        const auto kind = classifyStatus(trimmed, false);
        if (kind != TablespaceStatusKind::Unknown)
            return formatTablespaceStatusLabel(kind, trimmed);
    }
    if (propertyLabel.contains(QStringLiteral("自动扩展")) && !propertyLabel.contains(QStringLiteral("步长"))) {
        if (upper == QLatin1String("YES") || upper == QLatin1String("Y") ||
            upper == QLatin1String("ON") || upper == QLatin1String("TRUE"))
            return quesail::trText(QStringLiteral("是"));
        if (upper == QLatin1String("NO") || upper == QLatin1String("N") ||
            upper == QLatin1String("OFF") || upper == QLatin1String("FALSE"))
            return quesail::trText(QStringLiteral("否"));
    }
    return rawValue;
}

QString formatTablespaceStatusLabel(TablespaceStatusKind kind, const QString &rawStatus) {
    switch (kind) {
    case TablespaceStatusKind::Online:
        return quesail::trText(QStringLiteral("在线"));
    case TablespaceStatusKind::Offline:
        return quesail::trText(QStringLiteral("脱机"));
    case TablespaceStatusKind::ReadOnly:
        return quesail::trText(QStringLiteral("只读"));
    case TablespaceStatusKind::Alert:
        return quesail::trText(QStringLiteral("异常"));
    case TablespaceStatusKind::Unknown:
        return rawStatus.trimmed().isEmpty() ? quesail::trText(QStringLiteral("未知")) : rawStatus.trimmed();
    }
    return quesail::trText(QStringLiteral("未知"));
}

TablespaceRowMetrics extractTablespaceRowMetrics(const quesail::CatalogNode &node,
                                                 const quesail::CatalogObjectDetails *details,
                                                 quesail::TablespaceFamily family) {
    TablespaceRowMetrics m;
    const QVariantMap &props = node.tableProperties;
    const bool bigfile = props.value(QStringLiteral("bigfile")).toString().compare(
                             QLatin1String("YES"), Qt::CaseInsensitive) == 0;
    m.typeLabel = localizeTypeToken(node.detail, bigfile);
    if (m.typeLabel.isEmpty()) {
        if (family == quesail::TablespaceFamily::PostgreSql ||
            family == quesail::TablespaceFamily::Yugabyte)
            m.typeLabel = quesail::trText(QStringLiteral("常规"));
        else if (family == quesail::TablespaceFamily::SqlServer)
            m.typeLabel = quesail::trText(QStringLiteral("文件组"));
        else if (family == quesail::TablespaceFamily::Informix)
            m.typeLabel = QStringLiteral("Dbspace");
        else if (family == quesail::TablespaceFamily::ClickHouse)
            m.typeLabel = quesail::trText(QStringLiteral("存储策略"));
    }

    m.owner = props.value(QStringLiteral("owner")).toString().trimmed();
    m.comment = node.comment.trimmed();
    m.isDefault = props.value(QStringLiteral("default")).toBool();
    m.isSystem = detectSystemSpace(node, family);

    const QString maxRaw = props.value(QStringLiteral("maxSize")).toString().trimmed();
    m.maxSizeText = !maxRaw.isEmpty() ? maxRaw : props.value(QStringLiteral("quota")).toString().trimmed();
    if (m.maxSizeText.isEmpty() && props.contains(QStringLiteral("quotaBytes"))) {
        const qint64 qb = parsePositiveBytes(props.value(QStringLiteral("quotaBytes")));
        if (qb > 0)
            m.maxSizeText = formatStorageBytes(qb);
    }

    const QString encRaw = props.value(QStringLiteral("encryption")).toString().trimmed();
    if (!encRaw.isEmpty()) {
        m.encryptionText = (encRaw.compare(QLatin1String("Y"), Qt::CaseInsensitive) == 0 ||
                            encRaw.compare(QLatin1String("YES"), Qt::CaseInsensitive) == 0)
                               ? quesail::trText(QStringLiteral("已加密"))
                               : (encRaw.compare(QLatin1String("N"), Qt::CaseInsensitive) == 0 ||
                                  encRaw.compare(QLatin1String("NO"), Qt::CaseInsensitive) == 0)
                                     ? quesail::trText(QStringLiteral("未加密"))
                                     : encRaw;
    } else if (props.contains(QStringLiteral("encrypted"))) {
        m.encryptionText = props.value(QStringLiteral("encrypted")).toBool()
                               ? quesail::trText(QStringLiteral("已加密"))
                               : quesail::trText(QStringLiteral("未加密"));
    }

    const QString rawStatus = props.value(QStringLiteral("status")).toString();
    const bool readOnlyFlag = props.value(QStringLiteral("readOnly")).toBool();
    m.status = classifyStatus(rawStatus, readOnlyFlag);
    if (m.status == TablespaceStatusKind::Unknown && !rawStatus.isEmpty()) {
        m.statusText = formatTablespaceStatusLabel(m.status, rawStatus);
    } else if (m.status == TablespaceStatusKind::Unknown && rawStatus.isEmpty() &&
               family != quesail::TablespaceFamily::Oracle &&
               family != quesail::TablespaceFamily::Dameng &&
               family != quesail::TablespaceFamily::Unsupported) {
        m.status = TablespaceStatusKind::Online;
        m.statusText = formatTablespaceStatusLabel(m.status);
    } else {
        m.statusText = formatTablespaceStatusLabel(m.status, rawStatus);
    }

    const qint64 propBytes = parsePositiveBytes(props.value(QStringLiteral("bytes")));
    const qint64 propUsedBytes = parsePositiveBytes(props.value(QStringLiteral("usedBytes")));
    const qint64 propFreeBytes = parsePositiveBytes(props.value(QStringLiteral("freeBytes")));
    if (propBytes >= 0) {
        m.totalBytes = propBytes;
        // MySQL/MariaDB ALLOCATED_SIZE measures OS block allocation rather than used InnoDB pages,
        // so do not treat it as logical utilization percentage.
        if (propFreeBytes >= 0)
            m.usedBytes = std::max<qint64>(0, propBytes - propFreeBytes);
        else if (propUsedBytes >= 0)
            m.usedBytes = std::min(propUsedBytes, propBytes);
    }

    if (props.contains(QStringLiteral("files")))
        m.fileCount = std::max(0, props.value(QStringLiteral("files")).toInt());
    m.primaryPath = props.value(QStringLiteral("location")).toString();
    if (m.primaryPath.isEmpty())
        m.primaryPath = props.value(QStringLiteral("dataFile")).toString();

    if (props.contains(QStringLiteral("autoExtendBytes"))) {
        const qint64 aeBytes = parsePositiveBytes(props.value(QStringLiteral("autoExtendBytes")));
        if (aeBytes > 0) {
            m.autoExtendState = 1;
            m.autoExtendText = quesail::trText(QStringLiteral("是 (%1)")).arg(formatStorageBytes(aeBytes));
        } else if (aeBytes == 0) {
            m.autoExtendState = 1;
            m.autoExtendText = quesail::trText(QStringLiteral("服务器默认"));
        }
    } else if (family == quesail::TablespaceFamily::Db2 && props.contains(QStringLiteral("db2Growth"))) {
        const QVariantList members = props.value(QStringLiteral("db2Growth")).toList();
        bool anyAuto = false;
        for (const QVariant &item : members) {
            if (item.toList().value(3).toInt() == 1) {
                anyAuto = true;
                break;
            }
        }
        if (!members.isEmpty())
            m.autoExtendState = anyAuto ? 1 : 0;
    }

    if (details) {
        const QVariantList files = details->settings.value(QStringLiteral("files")).toList();
        if (!files.isEmpty()) {
            m.fileCount = int(files.size());
            qint64 sumSize = 0;
            bool hasSize = false;
            bool anyAuto = false;
            bool sawAutoFlag = false;
            qint64 maxLimit = 0;
            bool hasUnlimited = false;
            for (const QVariant &f : files) {
                const QVariantMap info = f.toMap();
                if (m.primaryPath.isEmpty())
                    m.primaryPath = info.value(QStringLiteral("path")).toString();
                const qint64 sz = parsePositiveBytes(info.value(QStringLiteral("sizeBytes")));
                if (sz >= 0) {
                    sumSize += sz;
                    hasSize = true;
                }
                if (info.contains(QStringLiteral("autoExtend"))) {
                    sawAutoFlag = true;
                    if (info.value(QStringLiteral("autoExtend")).toBool()) {
                        anyAuto = true;
                        const qint64 lim = parsePositiveBytes(info.value(QStringLiteral("limitBytes")));
                        if (lim <= 0)
                            hasUnlimited = true;
                        else
                            maxLimit = std::max(maxLimit, lim);
                    }
                }
                if (m.status == TablespaceStatusKind::Unknown) {
                    const QString fStatus = info.value(QStringLiteral("statusText")).toString();
                    if (!fStatus.isEmpty()) {
                        const auto classified = classifyStatus(fStatus, false);
                        if (classified != TablespaceStatusKind::Unknown) {
                            m.status = classified;
                            m.statusText = formatTablespaceStatusLabel(m.status, fStatus);
                        }
                    }
                }
            }
            if (hasSize && m.totalBytes <= 0)
                m.totalBytes = sumSize;
            if (sawAutoFlag) {
                m.autoExtendState = anyAuto ? 1 : 0;
                if (anyAuto) {
                    if (hasUnlimited)
                        m.autoExtendText = quesail::trText(QStringLiteral("是 · 不限"));
                    else if (maxLimit > 0)
                        m.autoExtendText = quesail::trText(QStringLiteral("是 (%1)")).arg(formatStorageBytes(maxLimit));
                    else
                        m.autoExtendText = quesail::trText(QStringLiteral("是"));
                } else {
                    m.autoExtendText = quesail::trText(QStringLiteral("否"));
                }
            }
        }

        for (const auto &prop : details->properties) {
            if (m.totalBytes < 0 &&
                (prop.first.contains(QStringLiteral("文件大小")) || prop.first.contains(QStringLiteral("容量（字节）")))) {
                m.totalBytes = parsePositiveBytes(prop.second);
            } else if (m.usedBytes < 0 && prop.first.contains(QStringLiteral("空闲空间")) && m.totalBytes >= 0) {
                const qint64 freeB = parsePositiveBytes(prop.second);
                if (freeB >= 0)
                    m.usedBytes = std::max<qint64>(0, m.totalBytes - freeB);
            }
        }
    }

    if (m.autoExtendText.isEmpty()) {
        if (m.autoExtendState == 1)
            m.autoExtendText = quesail::trText(QStringLiteral("是"));
        else if (m.autoExtendState == 0)
            m.autoExtendText = quesail::trText(QStringLiteral("否"));
        else
            m.autoExtendText = QStringLiteral("-");
    }

    if (m.totalBytes > 0 && m.usedBytes >= 0) {
        m.usagePercent = std::clamp((static_cast<double>(m.usedBytes) * 100.0) /
                                        static_cast<double>(m.totalBytes),
                                    0.0, 100.0);
    }

    return m;
}

TablespaceUsageDelegate::TablespaceUsageDelegate(int usageColumn, int statusColumn, QObject *parent)
    : QStyledItemDelegate(parent),
      usageColumn_(usageColumn),
      statusColumn_(statusColumn) {}

void TablespaceUsageDelegate::setColumns(int usageColumn, int statusColumn) {
    usageColumn_ = usageColumn;
    statusColumn_ = statusColumn;
}

void TablespaceUsageDelegate::paint(QPainter *painter,
                                    const QStyleOptionViewItem &option,
                                    const QModelIndex &index) const {
    if (usageColumn_ >= 0 && index.column() == usageColumn_) {
        const double pct = index.data(kTablespaceUsageRole).toDouble();
        const bool hasPct = index.data(kTablespaceUsageRole).isValid() && pct >= 0.0;
        paintUsageCell(painter, option, hasPct ? pct : -1.0);
        return;
    }
    if (statusColumn_ >= 0 && index.column() == statusColumn_) {
        const auto kind = static_cast<TablespaceStatusKind>(index.data(kTablespaceStatusRole).toInt());
        const QString label = index.data(kTablespaceStatusLabelRole).toString();
        paintStatusCell(painter, option, kind, label.isEmpty() ? index.data(Qt::DisplayRole).toString() : label);
        return;
    }

    QStyleOptionViewItem opt(option);
    initStyleOption(&opt, index);
    QStyle *style = opt.widget ? opt.widget->style() : QApplication::style();
    if (style && quesail::ui::paintViewSearchHighlights(painter, *style, opt, index))
        return;
    QStyledItemDelegate::paint(painter, option, index);
}

QSize TablespaceUsageDelegate::sizeHint(const QStyleOptionViewItem &option,
                                        const QModelIndex &index) const {
    QSize s = QStyledItemDelegate::sizeHint(option, index);
    s.setHeight(std::max(s.height(), 32));
    return s;
}

void TablespaceUsageDelegate::paintUsageCell(QPainter *painter,
                                             const QStyleOptionViewItem &option,
                                             double percent) const {
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    const auto &c = quesail::activeThemeSpec().colors;
    const bool selected = (option.state & QStyle::State_Selected) != 0;
    if (selected)
        painter->fillRect(option.rect, QColor(c.bgSelected));

    if (percent < 0.0) {
        painter->setPen(QColor(c.textMuted));
        painter->drawText(option.rect.adjusted(8, 0, -8, 0),
                          Qt::AlignCenter,
                          QStringLiteral("-"));
        painter->restore();
        return;
    }

    const double clamped = std::clamp(percent, 0.0, 100.0);
    const QString fillHex = (clamped >= 85.0) ? c.danger : (clamped >= 70.0 ? c.warning : c.success);
    const QRect inner = option.rect.adjusted(8, 0, -8, 0);
    const int labelWidth = 42;
    const int barHeight = 7;
    const int barWidth = std::max(24, inner.width() - labelWidth - 6);
    const QRectF barRect(inner.left(),
                         inner.center().y() - (barHeight / 2.0) + 0.5,
                         barWidth,
                         barHeight);

    painter->setPen(QPen(QColor(c.borderSubtle), 1.0));
    painter->setBrush(QColor(c.bgSubtle));
    painter->drawRoundedRect(barRect, 3.5, 3.5);

    if (clamped > 0.0) {
        const qreal fw = std::max<qreal>(4.0, barRect.width() * (clamped / 100.0));
        const QRectF fillRect(barRect.left(), barRect.top(), std::min(fw, barRect.width()), barRect.height());
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(fillHex));
        painter->drawRoundedRect(fillRect, 3.5, 3.5);
    }

    painter->setFont(monospaceMetricsFont(option.font));
    painter->setPen(clamped >= 85.0 ? QColor(c.danger) : QColor(selected ? c.textSelected : c.textSecondary));
    const QRect textRect(inner.right() - labelWidth + 1, inner.top(), labelWidth, inner.height());
    painter->drawText(textRect, Qt::AlignRight | Qt::AlignVCenter,
                      QStringLiteral("%1%").arg(QString::number(clamped, 'f', clamped < 10.0 ? 1 : 0)));
    painter->restore();
}

void TablespaceUsageDelegate::paintStatusCell(QPainter *painter,
                                              const QStyleOptionViewItem &option,
                                              TablespaceStatusKind kind,
                                              const QString &label) const {
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    const auto &c = quesail::activeThemeSpec().colors;
    const bool selected = (option.state & QStyle::State_Selected) != 0;
    if (selected)
        painter->fillRect(option.rect, QColor(c.bgSelected));

    QString dotHex = c.textMuted;
    switch (kind) {
    case TablespaceStatusKind::Online:
        dotHex = c.success;
        break;
    case TablespaceStatusKind::Offline:
        dotHex = c.textMuted;
        break;
    case TablespaceStatusKind::ReadOnly:
        dotHex = c.accent;
        break;
    case TablespaceStatusKind::Alert:
        dotHex = c.danger;
        break;
    case TablespaceStatusKind::Unknown:
        dotHex = c.textMuted;
        break;
    }

    const QFontMetrics fm(option.font);
    const QString text = label.isEmpty() ? formatTablespaceStatusLabel(kind) : label;
    const int pillPadX = 8;
    const int dotSize = 6;
    const int gap = 5;
    const int pillWidth = std::min(option.rect.width() - 12,
                                   pillPadX * 2 + dotSize + gap + fm.horizontalAdvance(text) + 2);
    const int pillHeight = std::min(22, option.rect.height() - 8);
    const QRectF pillRect(option.rect.left() + 8,
                          option.rect.center().y() - (pillHeight / 2.0) + 0.5,
                          std::max(36, pillWidth),
                          std::max(18, pillHeight));

    painter->setPen(QPen(withAlpha(dotHex, 0.35), 1.0));
    painter->setBrush(withAlpha(dotHex, 0.12));
    painter->drawRoundedRect(pillRect, pillRect.height() / 2.0, pillRect.height() / 2.0);

    painter->setPen(Qt::NoPen);
    painter->setBrush(QColor(dotHex));
    const QRectF dotRect(pillRect.left() + pillPadX,
                         pillRect.center().y() - (dotSize / 2.0),
                         dotSize,
                         dotSize);
    painter->drawEllipse(dotRect);

    painter->setPen(QColor(kind == TablespaceStatusKind::Online || kind == TablespaceStatusKind::Alert ||
                                   kind == TablespaceStatusKind::ReadOnly
                               ? dotHex
                               : c.textSecondary));
    const QRectF textRect(dotRect.right() + gap, pillRect.top(),
                          pillRect.right() - dotRect.right() - gap - pillPadX, pillRect.height());
    painter->drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter,
                      fm.elidedText(text, Qt::ElideRight, int(textRect.width())));
    painter->restore();
}

void TablespacePropertyValueDelegate::paint(QPainter *painter,
                                            const QStyleOptionViewItem &option,
                                            const QModelIndex &index) const {
    const QString hint = index.column() == 1 ? index.data(kTablespaceValueHintRole).toString() : QString{};
    if (hint.isEmpty()) {
        QStyledItemDelegate::paint(painter, option, index);
        return;
    }

    QStyleOptionViewItem opt(option);
    initStyleOption(&opt, index);
    const QString primary = opt.text;
    opt.text.clear();

    QStyle *style = opt.widget ? opt.widget->style() : QApplication::style();
    if (style)
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);

    painter->save();
    const auto &c = quesail::activeThemeSpec().colors;
    const bool selected = (option.state & QStyle::State_Selected) != 0;
    const QRect textRect = style ? style->subElementRect(QStyle::SE_ItemViewItemText, &opt, opt.widget)
                                 : option.rect.adjusted(6, 0, -6, 0);
    const QFontMetrics fm(option.font);
    const int primaryWidth = fm.horizontalAdvance(primary);

    painter->setFont(option.font);
    painter->setPen(QColor(selected ? c.textSelected : c.textPrimary));
    painter->drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter,
                      fm.elidedText(primary, Qt::ElideRight, textRect.width()));

    const int gap = 8;
    const int avail = textRect.width() - primaryWidth - gap;
    if (avail > 16) {
        const QString suffix = QStringLiteral("(%1)").arg(hint);
        painter->setPen(QColor(c.textMuted));
        painter->drawText(textRect.adjusted(primaryWidth + gap, 0, 0, 0),
                          Qt::AlignLeft | Qt::AlignVCenter,
                          fm.elidedText(suffix, Qt::ElideRight, avail));
    }
    painter->restore();
}

} // namespace quesail::ui
