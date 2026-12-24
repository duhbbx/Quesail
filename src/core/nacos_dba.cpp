// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/nacos_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/json_integer.hpp"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

bool hasControlChars(const QString &text, bool allowWhitespace = false) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch == 0) return true;
        if ((ch < 0x20 || ch == 0x7f) && !(allowWhitespace && (ch == '\n' || ch == '\r' || ch == '\t')))
            return true;
    }
    return false;
}

QString effectiveNamespace(const QString &ns) { return ns.trimmed().isEmpty() ? QStringLiteral("public") : ns.trimmed(); }
QString effectiveGroup(const QString &g) { return g.trimmed().isEmpty() ? QStringLiteral("DEFAULT_GROUP") : g.trimmed(); }
QString urlEncode(const QString &v) { return QString::fromLatin1(QUrl::toPercentEncoding(v)); }
QString configKey(const QString &g, const QString &d) { return effectiveGroup(g) + QLatin1Char('\0') + d.trimmed(); }
QString effectiveConfigType(const QString &t) { return t.trimmed().isEmpty() ? QStringLiteral("text") : t.trimmed().toLower(); }

QString splitNormalizedNewlines(const QString &text) {
    QString norm = text;
    norm.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    norm.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return norm;
}

QStringList splitLinesKeepEmpty(const QString &text) {
    return text.isEmpty() ? QStringList{} : splitNormalizedNewlines(text).split(QLatin1Char('\n'));
}

QString ensureMd5(const NacosConfigSnapshot &snap) {
    const QString trimmed = snap.md5.trimmed().toLower();
    static const QRegularExpression hex32(QStringLiteral("^[0-9a-f]{32}$"));
    return hex32.match(trimmed).hasMatch() ? trimmed : nacosComputeMd5(snap.content);
}

void insertOptionalConfigMeta(QJsonObject &cmd, const NacosConfigSnapshot &snap) {
    if (!snap.type.trimmed().isEmpty()) cmd.insert(QStringLiteral("type"), snap.type.trimmed());
    if (!snap.appName.trimmed().isEmpty()) cmd.insert(QStringLiteral("appName"), snap.appName.trimmed());
    if (!snap.configTags.trimmed().isEmpty()) cmd.insert(QStringLiteral("configTags"), snap.configTags.trimmed());
    if (!snap.desc.trimmed().isEmpty()) cmd.insert(QStringLiteral("desc"), snap.desc.trimmed());
}

QStringList curlHeader(const ConnectionProfile &profile) {
    return QStringList{
        QStringLiteral("#!/usr/bin/env bash"),
        QStringLiteral("set -euo pipefail"),
        QStringLiteral(": \"${NACOS_TOKEN:?请先设置 NACOS_TOKEN 环境变量}\""),
        QStringLiteral("BASE_URL=%1").arg(nacosShellQuoteArg(nacosBaseUrl(profile)))
    };
}

QString curlForm(const QString &key, const QString &val, bool cont = true) {
    return QStringLiteral("  --data-urlencode %1%2")
        .arg(nacosShellQuoteArg(key + QLatin1Char('=') + val), cont ? QStringLiteral(" \\") : QString{});
}

// ---------------------------------------------------------------------------
// Minimal Tree Model for properties <-> json <-> yaml conversion
// ---------------------------------------------------------------------------

struct TreeNode {
    enum class Kind { Null, Bool, Number, String, Array, Object };
    Kind kind = Kind::Null;
    bool boolVal = false;
    double numVal = 0.0;
    QString strVal;
    QVector<TreeNode> arrayItems;
    QVector<QPair<QString, TreeNode>> objectItems;

    int findKey(const QString &key) const {
        for (int i = 0; i < int(objectItems.size()); ++i)
            if (objectItems.at(i).first == key) return i;
        return -1;
    }

    TreeNode &ensureObjectKey(const QString &key) {
        if (kind != Kind::Object) { kind = Kind::Object; objectItems.clear(); }
        const int idx = findKey(key);
        if (idx >= 0) return objectItems[idx].second;
        objectItems.append(qMakePair(key, TreeNode{}));
        return objectItems.last().second;
    }
};

TreeNode parseScalarText(const QString &raw) {
    TreeNode node;
    const QString t = raw.trimmed();
    if (t.isEmpty() || t == QLatin1String("null") || t == QLatin1String("~") || t == QLatin1String("NULL")) return node;
    if (t.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0 || t.compare(QLatin1String("false"), Qt::CaseInsensitive) == 0) {
        node.kind = TreeNode::Kind::Bool; node.boolVal = (t.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0);
        return node;
    }
    if (t.size() >= 2 && ((t.at(0) == QLatin1Char('"') && t.at(int(t.size()) - 1) == QLatin1Char('"')) ||
                          (t.at(0) == QLatin1Char('\'') && t.at(int(t.size()) - 1) == QLatin1Char('\'')))) {
        node.kind = TreeNode::Kind::String; node.strVal = t.mid(1, int(t.size()) - 2);
        if (t.at(0) == QLatin1Char('"'))
            node.strVal.replace(QStringLiteral("\\n"), QStringLiteral("\n")).replace(QStringLiteral("\\t"), QStringLiteral("\t"))
                .replace(QStringLiteral("\\\""), QStringLiteral("\"")).replace(QStringLiteral("\\\\"), QStringLiteral("\\"));
        else node.strVal.replace(QStringLiteral("''"), QStringLiteral("'"));
        return node;
    }
    static const QRegularExpression numRe(QStringLiteral("^-?(?:0|[1-9][0-9]*)(?:\\.[0-9]+)?$"));
    bool ok = false;
    const double num = numRe.match(t).hasMatch() ? t.toDouble(&ok) : 0.0;
    if (ok && std::isfinite(num)) { node.kind = TreeNode::Kind::Number; node.numVal = num; node.strVal = t; return node; }
    node.kind = TreeNode::Kind::String; node.strVal = t;
    return node;
}

QString formatNumberScalar(const TreeNode &node) {
    if (!node.strVal.isEmpty()) return node.strVal;
    if (std::floor(node.numVal) == node.numVal && std::fabs(node.numVal) < 1e15)
        return QString::number(static_cast<qint64>(node.numVal));
    return QString::number(node.numVal, 'g', 15);
}

TreeNode jsonValueToTree(const QJsonValue &val) {
    TreeNode node;
    if (val.isBool()) { node.kind = TreeNode::Kind::Bool; node.boolVal = val.toBool(); }
    else if (val.isDouble()) {
        node.kind = TreeNode::Kind::Number;
        node.numVal = val.toDouble();
        node.strVal = formatNumberScalar(node);
    } else if (val.isString()) { node.kind = TreeNode::Kind::String; node.strVal = val.toString(); }
    else if (val.isArray()) {
        node.kind = TreeNode::Kind::Array;
        const QJsonArray arr = val.toArray();
        for (int i = 0; i < int(arr.size()); ++i) node.arrayItems.append(jsonValueToTree(arr.at(i)));
    } else if (val.isObject()) {
        node.kind = TreeNode::Kind::Object;
        const QJsonObject obj = val.toObject();
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it)
            node.objectItems.append(qMakePair(it.key(), jsonValueToTree(it.value())));
    }
    return node;
}

QJsonValue treeToJsonValue(const TreeNode &node) {
    if (node.kind == TreeNode::Kind::Bool) return QJsonValue(node.boolVal);
    if (node.kind == TreeNode::Kind::Number) return QJsonValue(node.numVal);
    if (node.kind == TreeNode::Kind::String) return QJsonValue(node.strVal);
    if (node.kind == TreeNode::Kind::Array) {
        QJsonArray arr;
        for (int i = 0; i < int(node.arrayItems.size()); ++i) arr.append(treeToJsonValue(node.arrayItems.at(i)));
        return arr;
    }
    if (node.kind == TreeNode::Kind::Object) {
        QJsonObject obj;
        for (int i = 0; i < int(node.objectItems.size()); ++i)
            obj.insert(node.objectItems.at(i).first, treeToJsonValue(node.objectItems.at(i).second));
        return obj;
    }
    return QJsonValue(QJsonValue::Null);
}

QString yamlQuoteIfNeeded(const QString &str) {
    if (str.isEmpty()) return QStringLiteral("\"\"");
    const bool lowerBool = (str.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0 ||
                            str.compare(QLatin1String("false"), Qt::CaseInsensitive) == 0 ||
                            str.compare(QLatin1String("null"), Qt::CaseInsensitive) == 0 ||
                            str == QLatin1String("~"));
    static const QRegularExpression numRe(QStringLiteral("^-?(?:0|[1-9][0-9]*)(?:\\.[0-9]+)?$"));
    const QChar c0 = str.at(0);
    const bool needsQuote = lowerBool || numRe.match(str).hasMatch() || str.trimmed() != str ||
                            str.contains(QLatin1Char(':')) || str.contains(QLatin1Char('#')) ||
                            str.contains(QLatin1Char('\n')) || str.contains(QLatin1Char('"')) ||
                            str.contains(QLatin1Char('\'')) || c0 == QLatin1Char('[') || c0 == QLatin1Char('{') ||
                            c0 == QLatin1Char('-') || c0 == QLatin1Char('*') || c0 == QLatin1Char('&');
    if (!needsQuote) return str;
    QString esc = str;
    esc.replace(QStringLiteral("\\"), QStringLiteral("\\\\"));
    esc.replace(QStringLiteral("\""), QStringLiteral("\\\""));
    esc.replace(QStringLiteral("\n"), QStringLiteral("\\n"));
    esc.replace(QStringLiteral("\t"), QStringLiteral("\\t"));
    return QLatin1Char('"') + esc + QLatin1Char('"');
}

QString emitYaml(const TreeNode &node, int indent = 0) {
    const QString pad(indent, QLatin1Char(' '));
    if (node.kind == TreeNode::Kind::Null) return QStringLiteral("null");
    if (node.kind == TreeNode::Kind::Bool) return node.boolVal ? QStringLiteral("true") : QStringLiteral("false");
    if (node.kind == TreeNode::Kind::Number) return formatNumberScalar(node);
    if (node.kind == TreeNode::Kind::String) return yamlQuoteIfNeeded(node.strVal);
    if (node.kind == TreeNode::Kind::Array) {
        if (node.arrayItems.isEmpty()) return QStringLiteral("[]");
        QStringList lines;
        for (int i = 0; i < int(node.arrayItems.size()); ++i) {
            const TreeNode &item = node.arrayItems.at(i);
            if (item.kind == TreeNode::Kind::Object && !item.objectItems.isEmpty()) {
                const QStringList sub = emitYaml(item, indent + 2).split(QLatin1Char('\n'));
                for (int j = 0; j < int(sub.size()); ++j)
                    lines.append(j == 0 ? (pad + QStringLiteral("- ") + sub.at(j).mid(indent + 2)) : sub.at(j));
            } else if (item.kind == TreeNode::Kind::Array && !item.arrayItems.isEmpty()) {
                lines.append(pad + QStringLiteral("-\n") + emitYaml(item, indent + 2));
            } else {
                lines.append(pad + QStringLiteral("- ") + emitYaml(item, 0));
            }
        }
        return lines.join(QLatin1Char('\n'));
    }
    if (node.objectItems.isEmpty()) return QStringLiteral("{}");
    QStringList lines;
    for (int i = 0; i < int(node.objectItems.size()); ++i) {
        const QString &key = node.objectItems.at(i).first;
        const TreeNode &val = node.objectItems.at(i).second;
        if ((val.kind == TreeNode::Kind::Object && !val.objectItems.isEmpty()) ||
            (val.kind == TreeNode::Kind::Array && !val.arrayItems.isEmpty())) {
            lines.append(pad + key + QStringLiteral(":"));
            lines.append(emitYaml(val, indent + 2));
        } else {
            lines.append(pad + key + QStringLiteral(": ") + emitYaml(val, 0));
        }
    }
    return lines.join(QLatin1Char('\n'));
}

void flattenProperties(const TreeNode &node, const QString &prefix, QStringList &out) {
    if (node.kind == TreeNode::Kind::Null) { out.append(prefix + QStringLiteral("=")); return; }
    if (node.kind == TreeNode::Kind::Bool) {
        out.append(prefix + QStringLiteral("=") + (node.boolVal ? QStringLiteral("true") : QStringLiteral("false")));
        return;
    }
    if (node.kind == TreeNode::Kind::Number) { out.append(prefix + QStringLiteral("=") + formatNumberScalar(node)); return; }
    if (node.kind == TreeNode::Kind::String) {
        QString escaped = node.strVal;
        escaped.replace(QStringLiteral("\\"), QStringLiteral("\\\\"));
        escaped.replace(QStringLiteral("\n"), QStringLiteral("\\n"));
        out.append(prefix + QStringLiteral("=") + escaped);
        return;
    }
    if (node.kind == TreeNode::Kind::Array) {
        for (int i = 0; i < int(node.arrayItems.size()); ++i)
            flattenProperties(node.arrayItems.at(i), prefix + QStringLiteral("[%1]").arg(i), out);
        return;
    }
    for (int i = 0; i < int(node.objectItems.size()); ++i) {
        const QString &k = node.objectItems.at(i).first;
        flattenProperties(node.objectItems.at(i).second, prefix.isEmpty() ? k : (prefix + QLatin1Char('.') + k), out);
    }
}

void insertDottedProperty(TreeNode &root, const QString &dottedKey, const QString &rawValue) {
    const QStringList segments = dottedKey.split(QLatin1Char('.'), Qt::KeepEmptyParts);
    TreeNode *cursor = &root;
    static const QRegularExpression arrSegRe(QStringLiteral("^([^\\[]+)\\[(\\d+)\\]$"));
    for (int i = 0; i < int(segments.size()); ++i) {
        const QString seg = segments.at(i).trimmed();
        const bool last = (i == int(segments.size()) - 1);
        const auto m = arrSegRe.match(seg);
        if (m.hasMatch()) {
            const int idx = m.captured(2).toInt();
            TreeNode &arr = cursor->ensureObjectKey(m.captured(1));
            if (arr.kind != TreeNode::Kind::Array) { arr.kind = TreeNode::Kind::Array; arr.arrayItems.clear(); }
            while (int(arr.arrayItems.size()) <= idx) arr.arrayItems.append(TreeNode{});
            if (last) arr.arrayItems[idx] = parseScalarText(rawValue);
            else cursor = &arr.arrayItems[idx];
        } else {
            if (last) cursor->ensureObjectKey(seg) = parseScalarText(rawValue);
            else cursor = &cursor->ensureObjectKey(seg);
        }
    }
}

QString stripInlineComment(const QString &line) {
    bool inSingle = false, inDouble = false;
    for (int i = 0; i < int(line.size()); ++i) {
        const QChar ch = line.at(i);
        if (ch == QLatin1Char('\\') && inDouble) { ++i; continue; }
        if (ch == QLatin1Char('\'') && !inDouble) inSingle = !inSingle;
        else if (ch == QLatin1Char('"') && !inSingle) inDouble = !inDouble;
        else if (ch == QLatin1Char('#') && !inSingle && !inDouble && (i == 0 || line.at(i - 1).isSpace()))
            return line.left(i).trimmed();
    }
    return line;
}

bool hasBalancedQuotes(const QString &text) {
    bool inSingle = false, inDouble = false;
    for (int i = 0; i < int(text.size()); ++i) {
        const QChar ch = text.at(i);
        if (ch == QLatin1Char('\\') && inDouble) { ++i; continue; }
        if (ch == QLatin1Char('\'') && !inDouble) inSingle = !inSingle;
        else if (ch == QLatin1Char('"') && !inSingle) inDouble = !inDouble;
    }
    return !inSingle && !inDouble;
}

bool parsePropertiesInternal(const QString &content, TreeNode &root, NacosValidationResult &vr) {
    root.kind = TreeNode::Kind::Object;
    root.objectItems.clear();
    vr.detectedFormat = NacosConfigFormat::Properties;
    vr.keyCount = 0;
    const QStringList lines = splitLinesKeepEmpty(content);
    for (int i = 0; i < int(lines.size()); ++i) {
        const int lineNo = i + 1;
        const QString trimmed = lines.at(i).trimmed();
        if (trimmed.isEmpty() || trimmed.at(0) == QLatin1Char('#') || trimmed.at(0) == QLatin1Char('!')) continue;
        int sep = -1;
        for (int j = 0; j < int(trimmed.size()); ++j) {
            const QChar ch = trimmed.at(j);
            if (ch == QLatin1Char('\\')) { ++j; continue; }
            if (ch == QLatin1Char('=') || ch == QLatin1Char(':')) { sep = j; break; }
        }
        if (sep <= 0) {
            vr.valid = false;
            vr.errorLine = lineNo;
            vr.errorColumn = sep == 0 ? 1 : int(trimmed.size()) + 1;
            vr.reason = sep == 0 ? trText(QStringLiteral("第 %1 行缺少属性键名")).arg(lineNo)
                                 : trText(QStringLiteral("第 %1 行缺少 '=' 或 ':' 分隔符")).arg(lineNo);
            return false;
        }
        const QString key = trimmed.left(sep).trimmed();
        if (key.isEmpty() || key.contains(QLatin1Char(' ')) || key.contains(QLatin1Char('\t'))) {
            vr.valid = false; vr.errorLine = lineNo; vr.errorColumn = 1;
            vr.reason = trText(QStringLiteral("第 %1 行属性键名无效或包含空白字符")).arg(lineNo);
            return false;
        }
        insertDottedProperty(root, key, trimmed.mid(sep + 1).trimmed());
        ++vr.keyCount;
    }
    vr.valid = true;
    vr.reason = trText(QStringLiteral("Properties 格式校验通过（%1 个键）")).arg(vr.keyCount);
    return true;
}

bool parseJsonInternal(const QString &content, TreeNode &root, NacosValidationResult &vr) {
    vr.detectedFormat = NacosConfigFormat::Json;
    const QByteArray bytes = content.toUtf8();
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &err);
    if (err.error != QJsonParseError::NoError || doc.isNull()) {
        int line = 1, col = 1;
        const int off = std::max(0, std::min(int(err.offset), int(bytes.size())));
        for (int i = 0; i < off; ++i) { if (bytes.at(i) == '\n') { ++line; col = 1; } else ++col; }
        vr.valid = false; vr.errorLine = line; vr.errorColumn = col;
        vr.reason = trText(QStringLiteral("JSON 语法错误（第 %1 行第 %2 列）：%3")).arg(line).arg(col).arg(err.errorString());
        return false;
    }
    root = doc.isArray() ? jsonValueToTree(doc.array()) : jsonValueToTree(doc.object());
    vr.keyCount = doc.isArray() ? int(doc.array().size()) : int(doc.object().size());
    vr.valid = true;
    vr.reason = trText(QStringLiteral("JSON 格式校验通过（%1 个顶层项）")).arg(vr.keyCount);
    return true;
}

struct YamlLine { int lineNo = 0; int indent = 0; QString text; };

int findYamlColon(const QString &text) {
    bool inSingle = false, inDouble = false;
    for (int i = 0; i < int(text.size()); ++i) {
        const QChar ch = text.at(i);
        if (ch == QLatin1Char('\\') && inDouble) { ++i; continue; }
        if (ch == QLatin1Char('\'') && !inDouble) inSingle = !inSingle;
        else if (ch == QLatin1Char('"') && !inSingle) inDouble = !inDouble;
        else if (ch == QLatin1Char(':') && !inSingle && !inDouble &&
                 (i + 1 == int(text.size()) || text.at(i + 1).isSpace()))
            return i;
    }
    return -1;
}

bool isYamlListEntry(const QString &text) {
    return text == QLatin1String("-") || (int(text.size()) > 1 && text.at(0) == QLatin1Char('-') && text.at(1).isSpace());
}

TreeNode failYaml(NacosValidationResult &vr, bool &ok, int lineNo, int col, const QString &reason) {
    ok = false; vr.valid = false; vr.errorLine = lineNo; vr.errorColumn = col; vr.reason = reason;
    return {};
}

TreeNode parseYamlInline(const QString &raw, int lineNo, NacosValidationResult &vr, bool &ok) {
    const QString t = raw.trimmed();
    if (!hasBalancedQuotes(t)) return failYaml(vr, ok, lineNo, 1, trText(QStringLiteral("第 %1 行引号未闭合")).arg(lineNo));
    if (int(t.size()) >= 2 && ((t.at(0) == QLatin1Char('[') && t.at(int(t.size()) - 1) == QLatin1Char(']')) ||
                               (t.at(0) == QLatin1Char('{') && t.at(int(t.size()) - 1) == QLatin1Char('}')))) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(t.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && !doc.isNull())
            return doc.isArray() ? jsonValueToTree(doc.array()) : jsonValueToTree(doc.object());
        if (t.at(0) == QLatin1Char('[')) {
            TreeNode arr; arr.kind = TreeNode::Kind::Array;
            const QString inner = t.mid(1, int(t.size()) - 2).trimmed();
            if (!inner.isEmpty()) {
                const QStringList parts = inner.split(QLatin1Char(','));
                for (int i = 0; i < int(parts.size()); ++i) arr.arrayItems.append(parseScalarText(parts.at(i)));
            }
            return arr;
        }
        return failYaml(vr, ok, lineNo, 1, trText(QStringLiteral("第 %1 行内联集合语法错误")).arg(lineNo));
    }
    return parseScalarText(t);
}

TreeNode parseYamlBlock(const QVector<YamlLine> &lines, int &index, int baseIndent, NacosValidationResult &vr, bool &ok) {
    if (index >= int(lines.size())) return TreeNode{};
    const bool isArray = isYamlListEntry(lines.at(index).text);
    TreeNode node;
    node.kind = isArray ? TreeNode::Kind::Array : TreeNode::Kind::Object;
    while (index < int(lines.size()) && ok) {
        const YamlLine &cur = lines.at(index);
        if (cur.indent < baseIndent) break;
        if (cur.indent > baseIndent)
            return failYaml(vr, ok, cur.lineNo, cur.indent + 1,
                            trText(QStringLiteral("第 %1 行缩进不对齐（期望 %2 空格，实际 %3 空格）"))
                                .arg(cur.lineNo).arg(baseIndent).arg(cur.indent));
        if (isArray != isYamlListEntry(cur.text))
            return failYaml(vr, ok, cur.lineNo, cur.indent + 1,
                            trText(QStringLiteral("第 %1 行混合了列表项与映射项")).arg(cur.lineNo));
        if (isArray) {
            const QString rest = cur.text.mid(1).trimmed();
            ++index;
            if (rest.isEmpty()) {
                node.arrayItems.append((index < int(lines.size()) && lines.at(index).indent > baseIndent)
                                           ? parseYamlBlock(lines, index, lines.at(index).indent, vr, ok)
                                           : TreeNode{});
            } else if (findYamlColon(rest) > 0) {
                QVector<YamlLine> syn{YamlLine{cur.lineNo, cur.indent + 2, rest}};
                while (index < int(lines.size()) && lines.at(index).indent > baseIndent) syn.append(lines.at(index++));
                int subIdx = 0;
                node.arrayItems.append(parseYamlBlock(syn, subIdx, cur.indent + 2, vr, ok));
            } else {
                node.arrayItems.append(parseYamlInline(rest, cur.lineNo, vr, ok));
            }
        } else {
            const int colon = findYamlColon(cur.text);
            if (colon <= 0)
                return failYaml(vr, ok, cur.lineNo, cur.indent + 1,
                                colon == 0 ? trText(QStringLiteral("第 %1 行缺少映射键名")).arg(cur.lineNo)
                                           : trText(QStringLiteral("第 %1 行缺少 ':' 分隔符或冒号后未留空格")).arg(cur.lineNo));
            const QString key = cur.text.left(colon).trimmed();
            const QString rest = cur.text.mid(colon + 1).trimmed();
            ++index;
            node.ensureObjectKey(key) = rest.isEmpty()
                ? ((index < int(lines.size()) && lines.at(index).indent > baseIndent)
                       ? parseYamlBlock(lines, index, lines.at(index).indent, vr, ok) : TreeNode{})
                : parseYamlInline(rest, cur.lineNo, vr, ok);
        }
        ++vr.keyCount;
    }
    return node;
}

bool parseYamlInternal(const QString &content, TreeNode &root, NacosValidationResult &vr) {
    vr.detectedFormat = NacosConfigFormat::Yaml;
    vr.keyCount = 0;
    const QStringList rawLines = splitLinesKeepEmpty(content);
    QVector<YamlLine> lines;
    for (int i = 0; i < int(rawLines.size()); ++i) {
        const QString &raw = rawLines.at(i);
        const QString tr = raw.trimmed();
        if (tr.isEmpty() || tr.at(0) == QLatin1Char('#') || tr == QLatin1String("---") || tr == QLatin1String("...")) continue;
        int indent = 0;
        for (int j = 0; j < int(raw.size()); ++j) {
            if (raw.at(j) == QLatin1Char(' ')) ++indent;
            else if (raw.at(j) == QLatin1Char('\t')) {
                bool ok = true;
                failYaml(vr, ok, i + 1, j + 1, trText(QStringLiteral("第 %1 行禁止使用 Tab 缩进，请改用空格")).arg(i + 1));
                return false;
            } else break;
        }
        const QString stripped = stripInlineComment(raw.mid(indent)).trimmed();
        if (!stripped.isEmpty()) lines.append(YamlLine{i + 1, indent, stripped});
    }
    if (lines.isEmpty()) {
        root.kind = TreeNode::Kind::Object; root.objectItems.clear();
        vr.valid = true; vr.reason = trText(QStringLiteral("YAML 格式校验通过（空文档）"));
        return true;
    }
    int idx = 0; bool ok = true;
    root = parseYamlBlock(lines, idx, lines.at(0).indent, vr, ok);
    if (!ok) return false;
    if (idx < int(lines.size())) {
        failYaml(vr, ok, lines.at(idx).lineNo, lines.at(idx).indent + 1,
                 trText(QStringLiteral("第 %1 行存在无法归属的顶层内容")).arg(lines.at(idx).lineNo));
        return false;
    }
    vr.valid = true;
    vr.reason = trText(QStringLiteral("YAML 格式校验通过（%1 个节点）")).arg(vr.keyCount);
    return true;
}

NacosConfigFormat detectFormat(const QString &content) {
    const QString t = content.trimmed();
    if (t.isEmpty()) return NacosConfigFormat::Properties;
    if (t.at(0) == QLatin1Char('{') || t.at(0) == QLatin1Char('[')) return NacosConfigFormat::Json;
    const QStringList lines = splitLinesKeepEmpty(t);
    for (int i = 0; i < int(lines.size()); ++i) {
        const QString l = lines.at(i).trimmed();
        if (l.isEmpty() || l.at(0) == QLatin1Char('#')) continue;
        if (isYamlListEntry(l) || (findYamlColon(l) > 0 && !l.contains(QLatin1Char('=')))) return NacosConfigFormat::Yaml;
        if (l.contains(QLatin1Char('='))) return NacosConfigFormat::Properties;
    }
    return NacosConfigFormat::Properties;
}

} // namespace

// ---------------------------------------------------------------------------
// Validation, URL & Hashing Helpers
// ---------------------------------------------------------------------------

QString nacosValidateIdentifier(const QString &value, const QString &label) {
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty() || int(trimmed.size()) > 255 || hasControlChars(trimmed))
        throw std::invalid_argument(trText(QStringLiteral("Nacos %1 无效。")).arg(label).toUtf8().constData());
    return trimmed;
}

QString nacosShellQuoteArg(const QString &value) {
    QString quoted = value;
    quoted.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + quoted + QLatin1Char('\'');
}

QString nacosBaseUrl(const ConnectionProfile &profile) {
    const QString scheme = profile.tls ? QStringLiteral("https") : QStringLiteral("http");
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : profile.host.trimmed();
    const int port = profile.port > 0 ? profile.port : 8848;
    const QString fmtHost = host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('['))
        ? (QLatin1Char('[') + host + QLatin1Char(']')) : host;
    return QStringLiteral("%1://%2:%3").arg(scheme, fmtHost).arg(port);
}

QString nacosComputeMd5(const QString &content) {
    return QString::fromLatin1(QCryptographicHash::hash(content.toUtf8(), QCryptographicHash::Md5).toHex());
}

// ---------------------------------------------------------------------------
// 1. Cross-Namespace / Cross-Group Config Diff & Clone/Sync Planner
// ---------------------------------------------------------------------------

QVector<NacosDiffLine> diffNacosContentLines(const QString &sourceText, const QString &targetText) {
    const QStringList src = splitLinesKeepEmpty(sourceText);
    const QStringList dst = splitLinesKeepEmpty(targetText);
    const int n = int(src.size()), m = int(dst.size());
    QVector<NacosDiffLine> lines;
    if (qint64(n) * qint64(m) > 250000) {
        int i = 0;
        while (i < n && i < m && src.at(i) == dst.at(i)) { lines.append(NacosDiffLine{QLatin1Char(' '), i + 1, i + 1, src.at(i)}); ++i; }
        for (int s = i; s < n; ++s) lines.append(NacosDiffLine{QLatin1Char('-'), s + 1, -1, src.at(s)});
        for (int t = i; t < m; ++t) lines.append(NacosDiffLine{QLatin1Char('+'), -1, t + 1, dst.at(t)});
        return lines;
    }
    const int cols = m + 1;
    QVector<int> dp((n + 1) * cols, 0);
    for (int i = n - 1; i >= 0; --i)
        for (int j = m - 1; j >= 0; --j)
            dp[i * cols + j] = (src.at(i) == dst.at(j))
                ? dp[(i + 1) * cols + (j + 1)] + 1
                : std::max(dp[(i + 1) * cols + j], dp[i * cols + (j + 1)]);
    int i = 0, j = 0;
    while (i < n && j < m) {
        if (src.at(i) == dst.at(j)) { lines.append(NacosDiffLine{QLatin1Char(' '), i + 1, j + 1, src.at(i)}); ++i; ++j; }
        else if (dp[(i + 1) * cols + j] >= dp[i * cols + (j + 1)]) { lines.append(NacosDiffLine{QLatin1Char('-'), i + 1, -1, src.at(i)}); ++i; }
        else { lines.append(NacosDiffLine{QLatin1Char('+'), -1, j + 1, dst.at(j)}); ++j; }
    }
    while (i < n) { lines.append(NacosDiffLine{QLatin1Char('-'), i + 1, -1, src.at(i)}); ++i; }
    while (j < m) { lines.append(NacosDiffLine{QLatin1Char('+'), -1, j + 1, dst.at(j)}); ++j; }
    return lines;
}

QString formatNacosUnifiedDiff(const NacosConfigDiffEntry &entry) {
    QStringList out{
        QStringLiteral("--- %1/%2").arg(effectiveGroup(entry.groupName), entry.dataId),
        QStringLiteral("+++ %1/%2").arg(effectiveGroup(entry.groupName), entry.dataId)
    };
    for (int i = 0; i < int(entry.lineDiff.size()); ++i)
        out.append(QString(entry.lineDiff.at(i).marker) + QLatin1Char(' ') + entry.lineDiff.at(i).text);
    return out.join(QLatin1Char('\n'));
}

NacosConfigDiffReport diffNacosConfigs(const QString &sourceNamespace,
                                       const QVector<NacosConfigSnapshot> &sourceConfigs,
                                       const QString &targetNamespace,
                                       const QVector<NacosConfigSnapshot> &targetConfigs) {
    NacosConfigDiffReport report;
    report.sourceNamespace = effectiveNamespace(sourceNamespace);
    report.targetNamespace = effectiveNamespace(targetNamespace);
    QMap<QString, NacosConfigSnapshot> srcMap, dstMap;
    QSet<QString> allKeys;
    for (int i = 0; i < int(sourceConfigs.size()); ++i) {
        NacosConfigSnapshot s = sourceConfigs.at(i);
        s.namespaceId = report.sourceNamespace; s.groupName = effectiveGroup(s.groupName); s.md5 = ensureMd5(s);
        const QString k = configKey(s.groupName, s.dataId);
        srcMap.insert(k, s); allKeys.insert(k);
    }
    for (int i = 0; i < int(targetConfigs.size()); ++i) {
        NacosConfigSnapshot t = targetConfigs.at(i);
        t.namespaceId = report.targetNamespace; t.groupName = effectiveGroup(t.groupName); t.md5 = ensureMd5(t);
        const QString k = configKey(t.groupName, t.dataId);
        dstMap.insert(k, t); allKeys.insert(k);
    }
    QStringList keys = allKeys.values();
    keys.sort();
    for (int i = 0; i < int(keys.size()); ++i) {
        const QString &k = keys.at(i);
        const bool inSrc = srcMap.contains(k), inDst = dstMap.contains(k);
        NacosConfigDiffEntry e;
        if (inSrc && !inDst) {
            e.kind = NacosDiffKind::Added; e.source = srcMap.value(k);
            e.groupName = e.source.groupName; e.dataId = e.source.dataId;
            e.sourceMd5 = e.source.md5; e.sourceType = effectiveConfigType(e.source.type);
            e.lineDiff = diffNacosContentLines(QString{}, e.source.content);
            e.addedLines = int(e.lineDiff.size()); ++report.addedCount;
        } else if (!inSrc && inDst) {
            e.kind = NacosDiffKind::Removed; e.target = dstMap.value(k);
            e.groupName = e.target.groupName; e.dataId = e.target.dataId;
            e.targetMd5 = e.target.md5; e.targetType = effectiveConfigType(e.target.type);
            e.lineDiff = diffNacosContentLines(e.target.content, QString{});
            e.removedLines = int(e.lineDiff.size()); ++report.removedCount;
        } else {
            e.source = srcMap.value(k); e.target = dstMap.value(k);
            e.groupName = e.source.groupName; e.dataId = e.source.dataId;
            e.sourceMd5 = e.source.md5; e.targetMd5 = e.target.md5;
            e.sourceType = effectiveConfigType(e.source.type); e.targetType = effectiveConfigType(e.target.type);
            if (e.source.md5 == e.target.md5 && e.source.content == e.target.content) {
                e.kind = NacosDiffKind::Unchanged; ++report.unchangedCount;
            } else {
                e.kind = NacosDiffKind::Modified;
                e.lineDiff = diffNacosContentLines(e.target.content, e.source.content);
                for (int d = 0; d < int(e.lineDiff.size()); ++d) {
                    if (e.lineDiff.at(d).marker == QLatin1Char('+')) ++e.addedLines;
                    else if (e.lineDiff.at(d).marker == QLatin1Char('-')) ++e.removedLines;
                }
                ++report.modifiedCount;
            }
        }
        report.entries.append(std::move(e));
    }
    return report;
}

QVector<QJsonObject> buildNacosSyncCommands(const NacosConfigDiffReport &report, bool includeUnchanged, bool includeDeletes) {
    QVector<QJsonObject> cmds;
    const QString targetNs = effectiveNamespace(report.targetNamespace);
    auto baseCmd = [&](const char *op, const NacosConfigDiffEntry &e) {
        return QJsonObject{{QStringLiteral("operation"), QLatin1String(op)},
                           {QStringLiteral("namespaceId"), targetNs},
                           {QStringLiteral("groupName"), effectiveGroup(e.groupName)},
                           {QStringLiteral("dataId"), e.dataId}};
    };
    auto addExpected = [](QJsonObject &cmd, const NacosConfigSnapshot &target) {
        cmd.insert(QStringLiteral("expectedMd5"), ensureMd5(target));
        cmd.insert(QStringLiteral("expectedId"), target.id.trimmed());
        cmd.insert(QStringLiteral("expectedModified"), target.modifyTime.trimmed());
    };
    for (int i = 0; i < int(report.entries.size()); ++i) {
        const auto &e = report.entries.at(i);
        if (e.kind == NacosDiffKind::Added) {
            QJsonObject cmd = baseCmd("createConfig", e);
            cmd.insert(QStringLiteral("content"), e.source.content);
            insertOptionalConfigMeta(cmd, e.source);
            cmds.append(cmd);
        } else if (e.kind == NacosDiffKind::Modified || (includeUnchanged && e.kind == NacosDiffKind::Unchanged)) {
            QJsonObject cmd = baseCmd("updateConfig", e);
            cmd.insert(QStringLiteral("content"), e.source.content);
            addExpected(cmd, e.target); insertOptionalConfigMeta(cmd, e.source);
            cmds.append(cmd);
        } else if (includeDeletes && e.kind == NacosDiffKind::Removed) {
            QJsonObject cmd = baseCmd("deleteConfig", e);
            cmd.insert(QStringLiteral("confirm"), e.dataId);
            addExpected(cmd, e.target); cmds.append(cmd);
        }
    }
    return cmds;
}

QString formatNacosSyncCommandsJson(const QVector<QJsonObject> &commands) {
    QJsonArray arr;
    for (int i = 0; i < int(commands.size()); ++i) arr.append(commands.at(i));
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Indented));
}

QString buildNacosSyncCurlScript(const ConnectionProfile &profile, const NacosConfigDiffReport &report, bool includeDeletes) {
    const QString targetNs = effectiveNamespace(report.targetNamespace);
    QStringList lines = curlHeader(profile);
    lines.append(QStringLiteral("# Sync plan: %1 -> %2 (+%3 ~%4 -%5)")
                     .arg(report.sourceNamespace, targetNs).arg(report.addedCount).arg(report.modifiedCount).arg(report.removedCount));
    for (int i = 0; i < int(report.entries.size()); ++i) {
        const auto &e = report.entries.at(i);
        if (e.kind == NacosDiffKind::Added || e.kind == NacosDiffKind::Modified) {
            lines << QStringLiteral("curl -sfS -X POST \"${BASE_URL}/nacos/v3/admin/cs/config?accessToken=${NACOS_TOKEN}\" \\")
                  << curlForm(QStringLiteral("namespaceId"), targetNs)
                  << curlForm(QStringLiteral("groupName"), effectiveGroup(e.groupName))
                  << curlForm(QStringLiteral("dataId"), e.dataId)
                  << curlForm(QStringLiteral("type"), effectiveConfigType(e.source.type))
                  << curlForm(QStringLiteral("content"), e.source.content, false);
        } else if (includeDeletes && e.kind == NacosDiffKind::Removed) {
            lines.append(QStringLiteral("curl -sfS -X DELETE \"${BASE_URL}/nacos/v3/admin/cs/config?namespaceId=%1&groupName=%2&dataId=%3&accessToken=${NACOS_TOKEN}\"")
                             .arg(urlEncode(targetNs), urlEncode(effectiveGroup(e.groupName)), urlEncode(e.dataId)));
        }
    }
    return lines.join(QLatin1Char('\n'));
}

// ---------------------------------------------------------------------------
// 2. Config Format Validator & Converter
// ---------------------------------------------------------------------------

NacosConfigFormat nacosFormatFromString(const QString &formatName) {
    const QString l = formatName.trimmed().toLower();
    if (l == QLatin1String("properties") || l == QLatin1String("prop")) return NacosConfigFormat::Properties;
    if (l == QLatin1String("json")) return NacosConfigFormat::Json;
    if (l == QLatin1String("yaml") || l == QLatin1String("yml")) return NacosConfigFormat::Yaml;
    return NacosConfigFormat::Auto;
}

QString nacosFormatKey(NacosConfigFormat format) {
    if (format == NacosConfigFormat::Properties) return QStringLiteral("properties");
    if (format == NacosConfigFormat::Json) return QStringLiteral("json");
    if (format == NacosConfigFormat::Yaml) return QStringLiteral("yaml");
    return QStringLiteral("auto");
}

NacosValidationResult validateNacosConfigContent(const QString &content, NacosConfigFormat format) {
    const NacosConfigFormat target = (format == NacosConfigFormat::Auto) ? detectFormat(content) : format;
    NacosValidationResult vr;
    TreeNode root;
    if (target == NacosConfigFormat::Properties) parsePropertiesInternal(content, root, vr);
    else if (target == NacosConfigFormat::Json) parseJsonInternal(content, root, vr);
    else parseYamlInternal(content, root, vr);
    return vr;
}

NacosConversionResult convertNacosConfigFormat(const QString &content,
                                               NacosConfigFormat sourceFormat,
                                               NacosConfigFormat targetFormat) {
    NacosConversionResult out;
    const NacosConfigFormat src = (sourceFormat == NacosConfigFormat::Auto) ? detectFormat(content) : sourceFormat;
    const NacosConfigFormat dst = (targetFormat == NacosConfigFormat::Auto) ? NacosConfigFormat::Yaml : targetFormat;
    TreeNode root;
    NacosValidationResult vr;
    const bool ok = (src == NacosConfigFormat::Properties) ? parsePropertiesInternal(content, root, vr)
                  : (src == NacosConfigFormat::Json) ? parseJsonInternal(content, root, vr)
                  : parseYamlInternal(content, root, vr);
    if (!ok) { out.errorLine = vr.errorLine; out.reason = vr.reason; return out; }
    if (dst == NacosConfigFormat::Json) {
        const QJsonValue jv = treeToJsonValue(root);
        const QJsonDocument doc = jv.isArray() ? QJsonDocument(jv.toArray()) : QJsonDocument(jv.toObject());
        out.output = QString::fromUtf8(doc.toJson(QJsonDocument::Indented)).trimmed();
    } else if (dst == NacosConfigFormat::Yaml) {
        out.output = emitYaml(root, 0).trimmed();
    } else {
        QStringList propLines;
        flattenProperties(root, QString{}, propLines);
        out.output = propLines.join(QLatin1Char('\n'));
    }
    out.ok = true;
    out.reason = trText(QStringLiteral("已从 %1 转换为 %2")).arg(nacosFormatKey(src), nacosFormatKey(dst));
    return out;
}

// ---------------------------------------------------------------------------
// 3. Config History, Rollback & Listener MD5 Consistency Checker
// ---------------------------------------------------------------------------

QJsonObject buildNacosHistoryCommand(const NacosHistoryQueryOptions &opts) {
    return QJsonObject{
        {QStringLiteral("operation"), QStringLiteral("history")},
        {QStringLiteral("namespaceId"), effectiveNamespace(opts.namespaceId)},
        {QStringLiteral("groupName"), effectiveGroup(opts.groupName)},
        {QStringLiteral("dataId"), nacosValidateIdentifier(opts.dataId, trText(QStringLiteral("配置 ID")))},
        {QStringLiteral("pageNo"), std::max(1, opts.pageNo)},
        {QStringLiteral("pageSize"), std::max(1, std::min(opts.pageSize, 500))}
    };
}

QJsonObject buildNacosHistoryVersionCommand(const NacosHistoryQueryOptions &opts) {
    return QJsonObject{
        {QStringLiteral("operation"), QStringLiteral("historyVersion")},
        {QStringLiteral("namespaceId"), effectiveNamespace(opts.namespaceId)},
        {QStringLiteral("groupName"), effectiveGroup(opts.groupName)},
        {QStringLiteral("dataId"), nacosValidateIdentifier(opts.dataId, trText(QStringLiteral("配置 ID")))},
        {QStringLiteral("historyId"), nacosValidateIdentifier(opts.historyId, trText(QStringLiteral("历史版本 ID")))}
    };
}

QString buildNacosHistoryCurlScript(const ConnectionProfile &profile, const NacosHistoryQueryOptions &opts) {
    const QString ns = effectiveNamespace(opts.namespaceId);
    const QString group = effectiveGroup(opts.groupName);
    const QString dataId = nacosValidateIdentifier(opts.dataId, trText(QStringLiteral("配置 ID")));
    const int pageNo = std::max(1, opts.pageNo), pageSize = std::max(1, std::min(opts.pageSize, 500));
    QStringList lines = curlHeader(profile);
    lines.append(QStringLiteral("curl -sfS \"${BASE_URL}/nacos/v1/cs/history?search=accurate&dataId=%1&group=%2&tenant=%3&pageNo=%4&pageSize=%5&accessToken=${NACOS_TOKEN}\"")
                     .arg(urlEncode(dataId), urlEncode(group), urlEncode(ns)).arg(pageNo).arg(pageSize));
    lines.append(QStringLiteral("curl -sfS \"${BASE_URL}/nacos/v2/cs/history/list?dataId=%1&group=%2&namespaceId=%3&pageNo=%4&pageSize=%5&accessToken=${NACOS_TOKEN}\"")
                     .arg(urlEncode(dataId), urlEncode(group), urlEncode(ns)).arg(pageNo).arg(pageSize));
    if (!opts.historyId.trimmed().isEmpty()) {
        lines.append(QStringLiteral("curl -sfS \"${BASE_URL}/nacos/v2/cs/history?nid=%1&dataId=%2&group=%3&namespaceId=%4&accessToken=${NACOS_TOKEN}\"")
                         .arg(urlEncode(opts.historyId.trimmed()), urlEncode(dataId), urlEncode(group), urlEncode(ns)));
    }
    return lines.join(QLatin1Char('\n'));
}

QString buildNacosRollbackCurlScript(const ConnectionProfile &profile, const NacosHistoryQueryOptions &opts) {
    const QString ns = effectiveNamespace(opts.namespaceId), group = effectiveGroup(opts.groupName);
    const QString dataId = nacosValidateIdentifier(opts.dataId, trText(QStringLiteral("配置 ID")));
    const QString nid = opts.historyId.trimmed().isEmpty() ? QStringLiteral("<HISTORY_NID>") : opts.historyId.trimmed();
    const QString cfgType = effectiveConfigType(opts.type);
    QStringList lines = curlHeader(profile);
    lines << QStringLiteral("curl -sfS \"${BASE_URL}/nacos/v2/cs/history?nid=%1&dataId=%2&group=%3&namespaceId=%4&accessToken=${NACOS_TOKEN}\"")
                 .arg(urlEncode(nid), urlEncode(dataId), urlEncode(group), urlEncode(ns))
          << QStringLiteral("curl -sfS -X POST \"${BASE_URL}/nacos/v2/cs/config?accessToken=${NACOS_TOKEN}\" \\")
          << curlForm(QStringLiteral("namespaceId"), ns) << curlForm(QStringLiteral("group"), group)
          << curlForm(QStringLiteral("dataId"), dataId) << curlForm(QStringLiteral("type"), cfgType)
          << (opts.rollbackContent.isEmpty() ? QStringLiteral("  --data-urlencode \"content@rollback_snapshot.%1\"").arg(cfgType)
                                             : curlForm(QStringLiteral("content"), opts.rollbackContent, false));
    return lines.join(QLatin1Char('\n'));
}

NacosListenerConsistencyReport analyzeNacosListenerMd5(const QString &content, const QString &listenerJsonOrLines) {
    NacosListenerConsistencyReport report;
    report.localMd5 = nacosComputeMd5(content).toLower();
    const QString trimmed = listenerJsonOrLines.trimmed();
    if (trimmed.isEmpty()) return report;
    auto addClient = [&](const QString &ip, const QString &md5) {
        if (ip.trimmed().isEmpty()) return;
        const QString got = md5.trimmed().toLower();
        const bool match = (got == report.localMd5);
        report.clients.append(NacosListenerCheckEntry{
            ip.trimmed(), got, match, match ? trText(QStringLiteral("一致")) : trText(QStringLiteral("不一致（漂移）"))});
        ++report.totalClients;
        if (match) ++report.consistentClients; else ++report.inconsistentClients;
    };
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error == QJsonParseError::NoError && doc.isObject()) {
        QJsonObject m = doc.object();
        if (m.contains(QStringLiteral("lisentersGroupkeyStatus"))) m = m.value(QStringLiteral("lisentersGroupkeyStatus")).toObject();
        else if (m.contains(QStringLiteral("listenersStatus"))) m = m.value(QStringLiteral("listenersStatus")).toObject();
        else if (m.value(QStringLiteral("data")).isObject()) m = m.value(QStringLiteral("data")).toObject();
        for (auto it = m.constBegin(); it != m.constEnd(); ++it) addClient(it.key(), it.value().toString());
        return report;
    }
    const QStringList lines = splitLinesKeepEmpty(trimmed);
    for (int i = 0; i < int(lines.size()); ++i) {
        const QString line = lines.at(i).trimmed();
        if (line.isEmpty() || line.at(0) == QLatin1Char('#')) continue;
        const int sep = line.indexOf(QLatin1Char('=')), alt = line.indexOf(QStringLiteral("->"));
        if (sep > 0) addClient(line.left(sep), line.mid(sep + 1));
        else if (alt > 0) addClient(line.left(alt), line.mid(alt + 2));
        else {
            const QStringList parts = line.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
            if (int(parts.size()) >= 2) addClient(parts.at(0), parts.at(1));
        }
    }
    return report;
}

QString buildNacosListenerInspectCurlScript(const ConnectionProfile &profile, const QString &namespaceId,
                                            const QString &groupName, const QString &dataId, const QString &localContent) {
    const QString ns = effectiveNamespace(namespaceId), group = effectiveGroup(groupName);
    const QString id = nacosValidateIdentifier(dataId, trText(QStringLiteral("配置 ID")));
    QStringList lines = curlHeader(profile);
    lines.append(QStringLiteral("LOCAL_MD5=%1").arg(nacosShellQuoteArg(nacosComputeMd5(localContent))));
    lines.append(QStringLiteral("curl -sfS \"${BASE_URL}/nacos/v1/cs/configs/listener?dataId=%1&group=%2&tenant=%3&accessToken=${NACOS_TOKEN}\"")
                     .arg(urlEncode(id), urlEncode(group), urlEncode(ns)));
    lines.append(QStringLiteral("curl -sfS \"${BASE_URL}/nacos/v2/cs/config/listener?dataId=%1&group=%2&namespaceId=%3&accessToken=${NACOS_TOKEN}\"")
                     .arg(urlEncode(id), urlEncode(group), urlEncode(ns)));
    return lines.join(QLatin1Char('\n'));
}

// ---------------------------------------------------------------------------
// 4. Service Registry & Instance Health Inspector
// ---------------------------------------------------------------------------

QVector<NacosInstanceInfo> parseNacosInstances(const QString &rawJson) {
    QVector<NacosInstanceInfo> result;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(rawJson.trimmed().toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || doc.isNull()) return result;
    QJsonArray hosts;
    if (doc.isArray()) hosts = doc.array();
    else if (doc.isObject()) {
        const QJsonObject obj = doc.object();
        if (obj.value(QStringLiteral("hosts")).isArray()) hosts = obj.value(QStringLiteral("hosts")).toArray();
        else if (obj.value(QStringLiteral("data")).isArray()) hosts = obj.value(QStringLiteral("data")).toArray();
        else if (obj.value(QStringLiteral("data")).toObject().value(QStringLiteral("hosts")).isArray())
            hosts = obj.value(QStringLiteral("data")).toObject().value(QStringLiteral("hosts")).toArray();
    }
    for (int i = 0; i < int(hosts.size()); ++i) {
        const QJsonObject item = hosts.at(i).toObject();
        if (item.isEmpty()) continue;
        NacosInstanceInfo info;
        info.instanceId = item.value(QStringLiteral("instanceId")).toString();
        info.ip = item.value(QStringLiteral("ip")).toString();
        info.port = int(jsonInteger(item.value(QStringLiteral("port")), 0));
        info.weight = item.value(QStringLiteral("weight")).toDouble(1.0);
        info.healthy = item.value(QStringLiteral("healthy")).toBool(true);
        info.enabled = item.value(QStringLiteral("enabled")).toBool(true);
        info.ephemeral = item.value(QStringLiteral("ephemeral")).toBool(true);
        info.clusterName = item.value(QStringLiteral("clusterName")).toString(QStringLiteral("DEFAULT"));
        if (info.clusterName.isEmpty()) info.clusterName = QStringLiteral("DEFAULT");
        info.serviceName = item.value(QStringLiteral("serviceName")).toString();
        info.groupName = item.value(QStringLiteral("groupName")).toString();
        if (item.value(QStringLiteral("metadata")).isObject())
            info.metadataJson = QString::fromUtf8(QJsonDocument(item.value(QStringLiteral("metadata")).toObject()).toJson(QJsonDocument::Compact));
        result.append(info);
    }
    return result;
}

NacosServiceHealthReport analyzeNacosServiceHealth(const QString &serviceName, const QString &groupName,
                                                   const QVector<NacosInstanceInfo> &instances) {
    NacosServiceHealthReport report;
    report.serviceName = serviceName.trimmed();
    report.groupName = effectiveGroup(groupName);
    report.instances = instances;
    report.totalCount = int(instances.size());
    for (int i = 0; i < int(instances.size()); ++i) {
        const auto &inst = instances.at(i);
        if (inst.healthy) ++report.healthyCount; else ++report.unhealthyCount;
        if (inst.enabled) ++report.enabledCount; else ++report.disabledCount;
        if (inst.weight <= 0.0) ++report.zeroWeightCount;
        if (inst.ephemeral) ++report.ephemeralCount; else ++report.persistentCount;
        const QString c = inst.clusterName.trimmed().isEmpty() ? QStringLiteral("DEFAULT") : inst.clusterName.trimmed();
        report.clusterDistribution[c] = report.clusterDistribution.value(c, 0) + 1;
    }
    if (int(report.clusterDistribution.size()) > 1) {
        int maxC = 0, minC = report.totalCount;
        for (auto it = report.clusterDistribution.constBegin(); it != report.clusterDistribution.constEnd(); ++it) {
            maxC = std::max(maxC, it.value()); minC = std::min(minC, it.value());
        }
        report.clusterSkewRatio = (minC > 0) ? (double(maxC) / double(minC)) : double(maxC);
        report.hasClusterSkew = (report.clusterSkewRatio >= 2.0);
        if (report.hasClusterSkew)
            report.warnings.append(trText(QStringLiteral("集群实例分布不均（最大/最小比例 %1）")).arg(QString::number(report.clusterSkewRatio, 'f', 2)));
    }
    if (report.unhealthyCount > 0) report.warnings.append(trText(QStringLiteral("存在 %1 个不健康实例")).arg(report.unhealthyCount));
    if (report.disabledCount > 0) report.warnings.append(trText(QStringLiteral("存在 %1 个已下线（disabled）实例")).arg(report.disabledCount));
    if (report.zeroWeightCount > 0) report.warnings.append(trText(QStringLiteral("存在 %1 个零权重实例")).arg(report.zeroWeightCount));
    return report;
}

QString buildNacosInstanceListCurlScript(const ConnectionProfile &profile, const QString &namespaceId,
                                         const QString &groupName, const QString &serviceName, bool healthyOnly) {
    QStringList lines = curlHeader(profile);
    lines.append(QStringLiteral("curl -sfS \"${BASE_URL}/nacos/v2/ns/instance/list?serviceName=%1&groupName=%2&namespaceId=%3&healthyOnly=%4&accessToken=${NACOS_TOKEN}\"")
                     .arg(urlEncode(nacosValidateIdentifier(serviceName, trText(QStringLiteral("服务名")))),
                          urlEncode(effectiveGroup(groupName)), urlEncode(effectiveNamespace(namespaceId)),
                          healthyOnly ? QStringLiteral("true") : QStringLiteral("false")));
    return lines.join(QLatin1Char('\n'));
}

QString buildNacosInstanceUpdateCurlScript(const ConnectionProfile &profile, const NacosInstanceUpdateOptions &opts) {
    if (opts.port < 1 || opts.port > 65535)
        throw std::invalid_argument(trText(QStringLiteral("实例端口必须在 1 到 65535 之间。")).toUtf8().constData());
    const double weight = std::max(0.0, std::min(opts.weight, 10000.0));
    const QString cluster = opts.clusterName.trimmed().isEmpty() ? QStringLiteral("DEFAULT") : opts.clusterName.trimmed();
    QStringList lines = curlHeader(profile);
    lines << QStringLiteral("curl -sfS -X PUT \"${BASE_URL}/nacos/v2/ns/instance?accessToken=${NACOS_TOKEN}\" \\")
          << curlForm(QStringLiteral("namespaceId"), effectiveNamespace(opts.namespaceId))
          << curlForm(QStringLiteral("groupName"), effectiveGroup(opts.groupName))
          << curlForm(QStringLiteral("serviceName"), nacosValidateIdentifier(opts.serviceName, trText(QStringLiteral("服务名"))))
          << curlForm(QStringLiteral("clusterName"), cluster)
          << curlForm(QStringLiteral("ip"), nacosValidateIdentifier(opts.ip, trText(QStringLiteral("实例 IP"))))
          << curlForm(QStringLiteral("port"), QString::number(opts.port))
          << curlForm(QStringLiteral("weight"), QString::number(weight, 'f', 2))
          << curlForm(QStringLiteral("enabled"), opts.enabled ? QStringLiteral("true") : QStringLiteral("false"));
    if (!opts.metadataJson.trimmed().isEmpty()) lines << curlForm(QStringLiteral("metadata"), opts.metadataJson.trimmed());
    lines << curlForm(QStringLiteral("ephemeral"), opts.ephemeral ? QStringLiteral("true") : QStringLiteral("false"), false);
    return lines.join(QLatin1Char('\n'));
}

// ---------------------------------------------------------------------------
// 5. Cluster Node / Raft Health & RBAC Maintenance Script Builders
// ---------------------------------------------------------------------------

QVector<NacosClusterNodeInfo> parseNacosClusterNodes(const QString &rawJson) {
    QVector<NacosClusterNodeInfo> nodes;
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(rawJson.trimmed().toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || doc.isNull()) return nodes;
    QJsonArray arr;
    if (doc.isArray()) arr = doc.array();
    else if (doc.isObject()) {
        const QJsonObject obj = doc.object();
        arr = obj.value(QStringLiteral("data")).isArray() ? obj.value(QStringLiteral("data")).toArray()
                                                           : obj.value(QStringLiteral("servers")).toArray();
    }
    for (int i = 0; i < int(arr.size()); ++i) {
        const QJsonObject item = arr.at(i).toObject();
        NacosClusterNodeInfo n;
        n.address = item.value(QStringLiteral("address")).toString();
        n.state = item.value(QStringLiteral("state")).toString();
        n.lastRefreshTime = jsonInteger(item.value(QStringLiteral("lastRefreshTime")), 0);
        const QJsonObject ext = item.value(QStringLiteral("extendInfo")).toObject();
        n.version = ext.value(QStringLiteral("version")).toString(item.value(QStringLiteral("version")).toString());
        const QJsonObject metaMap = ext.value(QStringLiteral("raftMetaData")).toObject().value(QStringLiteral("metaDataMap")).toObject();
        for (auto it = metaMap.constBegin(); it != metaMap.constEnd(); ++it) {
            const QString leader = it.value().toObject().value(QStringLiteral("leader")).toString();
            if (!leader.isEmpty()) { n.raftRole = (leader == n.address) ? QStringLiteral("LEADER") : QStringLiteral("FOLLOWER"); break; }
        }
        if (n.raftRole.isEmpty()) n.raftRole = ext.value(QStringLiteral("role")).toString(QStringLiteral("-"));
        n.healthy = (n.state.compare(QLatin1String("UP"), Qt::CaseInsensitive) == 0);
        if (!n.address.isEmpty()) nodes.append(n);
    }
    return nodes;
}

QString buildNacosClusterHealthScript(const ConnectionProfile &profile, bool includeV2) {
    QStringList lines = curlHeader(profile);
    lines.append(QStringLiteral("curl -sfS \"${BASE_URL}/nacos/v1/core/cluster/nodes?accessToken=${NACOS_TOKEN}\""));
    if (includeV2) lines.append(QStringLiteral("curl -sfS \"${BASE_URL}/nacos/v2/core/cluster/node/list?accessToken=${NACOS_TOKEN}\""));
    lines.append(QStringLiteral("curl -sfS \"${BASE_URL}/nacos/v1/console/server/state\""));
    return lines.join(QLatin1Char('\n'));
}

QString buildNacosNamespaceMaintenanceScript(const ConnectionProfile &profile, const NacosRbacScriptOptions &opts) {
    const QString nsId = opts.namespaceId.trimmed().isEmpty() ? QStringLiteral("app-prod") : opts.namespaceId.trimmed();
    const QString nsName = opts.namespaceName.trimmed().isEmpty() ? nsId : opts.namespaceName.trimmed();
    QStringList lines = curlHeader(profile);
    lines << QStringLiteral("curl -sfS \"${BASE_URL}/nacos/v1/console/namespaces?accessToken=${NACOS_TOKEN}\"")
          << QStringLiteral("curl -sfS -X POST \"${BASE_URL}/nacos/v1/console/namespaces?accessToken=${NACOS_TOKEN}\" \\")
          << curlForm(QStringLiteral("customNamespaceId"), nsId)
          << curlForm(QStringLiteral("namespaceName"), nsName)
          << curlForm(QStringLiteral("namespaceDesc"), opts.namespaceDesc.trimmed(), false);
    return lines.join(QLatin1Char('\n'));
}

QString buildNacosRbacMaintenanceScript(const ConnectionProfile &profile, const NacosRbacScriptOptions &opts) {
    const QString user = opts.username.trimmed().isEmpty() ? QStringLiteral("app_reader") : opts.username.trimmed();
    const QString role = opts.roleName.trimmed().isEmpty() ? QStringLiteral("ROLE_CONFIG_READER") : opts.roleName.trimmed();
    const QString res = opts.resourcePattern.trimmed().isEmpty() ? QStringLiteral("public:*:*") : opts.resourcePattern.trimmed();
    const QString act = opts.permissionAction.trimmed().isEmpty() ? QStringLiteral("r") : opts.permissionAction.trimmed();
    QStringList lines = curlHeader(profile);
    lines << QStringLiteral(": \"${NACOS_NEW_USER_PASSWORD:?请先设置 NACOS_NEW_USER_PASSWORD 环境变量}\"")
          << QStringLiteral("curl -sfS -X POST \"${BASE_URL}/nacos/v1/auth/users?accessToken=${NACOS_TOKEN}\" \\")
          << curlForm(QStringLiteral("username"), user)
          << QStringLiteral("  --data-urlencode \"password=${NACOS_NEW_USER_PASSWORD}\"")
          << QStringLiteral("curl -sfS -X POST \"${BASE_URL}/nacos/v1/auth/roles?accessToken=${NACOS_TOKEN}\" \\")
          << curlForm(QStringLiteral("role"), role) << curlForm(QStringLiteral("username"), user, false)
          << QStringLiteral("curl -sfS -X POST \"${BASE_URL}/nacos/v1/auth/permissions?accessToken=${NACOS_TOKEN}\" \\")
          << curlForm(QStringLiteral("role"), role) << curlForm(QStringLiteral("resource"), res)
          << curlForm(QStringLiteral("action"), act, false);
    return lines.join(QLatin1Char('\n'));
}

// ---------------------------------------------------------------------------
// 6. Bounded Live Command Execution
// ---------------------------------------------------------------------------

QueryResult nacosDbaExecuteCommand(const ConnectionProfile &profile, const QJsonObject &command,
                                   const Cancellation &cancel, QueryLimits limits) {
    if (cancel && cancel->load()) { QueryResult c; c.cancelled = true; return c; }
    try {
        QueryLimits bounded = limits;
        bounded.maxRows = int(std::max<qint64>(1, std::min<qint64>(limits.maxRows, 500)));
        bounded.maxBytes = std::max<qint64>(1024, std::min<qint64>(limits.maxBytes, 16 * 1024 * 1024));
        bounded.maxCellBytes = int(std::max<qint64>(256, std::min<qint64>(limits.maxCellBytes, 256 * 1024)));
        auto db = connectDatabase(profile);
        if (!db) { QueryResult err; err.error = trText(QStringLiteral("无法创建 Nacos 会话")); return err; }
        return db->execute(QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Compact)), bounded, cancel);
    } catch (const std::exception &e) {
        QueryResult err; err.error = QString::fromUtf8(e.what()); return err;
    } catch (...) {
        QueryResult err; err.error = trText(QStringLiteral("执行 Nacos 运维命令时发生未知错误")); return err;
    }
}

QVector<NacosConfigSnapshot> parseNacosConfigListResult(const QueryResult &result, const QString &fallbackNamespace) {
    QVector<NacosConfigSnapshot> out;
    const QString fallbackNs = effectiveNamespace(fallbackNamespace);
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        if (int(row.size()) < 3) continue;
        NacosConfigSnapshot snap;
        snap.dataId = row.at(0).toString();
        snap.groupName = effectiveGroup(row.at(1).toString());
        snap.namespaceId = row.at(2).toString().trimmed().isEmpty() ? fallbackNs : row.at(2).toString().trimmed();
        if (int(row.size()) > 3) snap.type = row.at(3).toString();
        if (int(row.size()) > 4) snap.appName = row.at(4).toString();
        if (int(row.size()) > 5) snap.id = row.at(5).toString();
        out.append(snap);
    }
    return out;
}

} // namespace quesail
