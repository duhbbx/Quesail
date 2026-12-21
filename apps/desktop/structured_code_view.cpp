#include "structured_code_view.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "quick_action_icons.hpp"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QEvent>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QKeySequence>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QPolygonF>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QShortcut>
#include <QStyle>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextDocument>
#include <QVBoxLayout>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <algorithm>
#include <cmath>
#include <vector>

namespace quesail::ui {
namespace {

constexpr int kMaxDetectBytes = 4 * 1024 * 1024;
constexpr int kMaxDetectScanLines = 512;
constexpr int kMaxFoldScanBytes = 2 * 1024 * 1024;
constexpr int kMaxSyncFoldBytes = 256 * 1024;
constexpr int kMaxHighlightLineChars = 16384;
constexpr int kFoldChevronWidth = 14;

QColor tokenColor(const QString &primaryHex, const QString &fallbackHex) {
    QColor c(primaryHex);
    if (!c.isValid())
        c = QColor(fallbackHex);
    return c;
}

int leadingIndentSpaces(const QString &line) {
    int count = 0;
    for (const QChar ch : line) {
        if (ch == QLatin1Char(' '))
            ++count;
        else if (ch == QLatin1Char('\t'))
            count += 2;
        else
            break;
    }
    return count;
}

bool isCommentOrBlankLine(const QString &trimmed, StructuredCodeFormat fmt) {
    if (trimmed.isEmpty())
        return true;
    if (fmt == StructuredCodeFormat::Properties)
        return trimmed.startsWith(QLatin1Char('#')) || trimmed.startsWith(QLatin1Char('!'));
    if (fmt == StructuredCodeFormat::Yaml || fmt == StructuredCodeFormat::Toml)
        return trimmed.startsWith(QLatin1Char('#'));
    return false;
}

QString stripInlineCommentOutsideQuotes(const QString &line) {
    bool inSingle = false;
    bool inDouble = false;
    bool escaped = false;
    for (int i = 0; i < line.size(); ++i) {
        const QChar ch = line.at(i);
        if (inDouble) {
            if (escaped) {
                escaped = false;
            } else if (ch == QLatin1Char('\\')) {
                escaped = true;
            } else if (ch == QLatin1Char('"')) {
                inDouble = false;
            }
            continue;
        }
        if (inSingle) {
            if (ch == QLatin1Char('\''))
                inSingle = false;
            continue;
        }
        if (ch == QLatin1Char('"')) {
            inDouble = true;
        } else if (ch == QLatin1Char('\'')) {
            inSingle = true;
        } else if (ch == QLatin1Char('#')) {
            return line.left(i).trimmed();
        }
    }
    return line.trimmed();
}

bool isTomlHeaderLine(const QString &trimmedLine, QString *sectionNameOut = nullptr) {
    const QString cleaned = stripInlineCommentOutsideQuotes(trimmedLine);
    if (cleaned.size() < 3 || !cleaned.startsWith(QLatin1Char('[')))
        return false;
    const bool isArrayTable = cleaned.startsWith(QStringLiteral("[[")) && cleaned.endsWith(QStringLiteral("]]"));
    if (isArrayTable && cleaned.size() < 5)
        return false;
    if (!isArrayTable && !cleaned.endsWith(QLatin1Char(']')))
        return false;
    const QString inner = isArrayTable
        ? cleaned.mid(2, cleaned.size() - 4).trimmed()
        : cleaned.mid(1, cleaned.size() - 2).trimmed();
    if (inner.isEmpty() || inner.contains(QLatin1Char(',')))
        return false;
    static const QRegularExpression validSectionRe(
        QStringLiteral("^[A-Za-z0-9_\\-\"'.\\s]+$"));
    if (!validSectionRe.match(inner).hasMatch())
        return false;
    if (sectionNameOut)
        *sectionNameOut = inner;
    return true;
}

bool formatXmlInternal(const QString &raw, QString *formattedOut, QString *errorOut) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("XML 内容为空"));
        return false;
    }
    if (trimmed.toUtf8().size() > kMaxDetectBytes) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("XML 内容超过解析上限（4 MB）"));
        return false;
    }
    if (!trimmed.startsWith(QLatin1Char('<'))) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("XML 必须以 < 开头"));
        return false;
    }

    QString formatted;
    QXmlStreamReader reader(trimmed);
    QXmlStreamWriter writer(&formatted);
    writer.setAutoFormatting(true);
    writer.setAutoFormattingIndent(2);

    bool sawElement = false;
    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.hasError())
            break;
        switch (reader.tokenType()) {
        case QXmlStreamReader::StartDocument:
            if (!reader.documentVersion().isEmpty() || !reader.documentEncoding().isEmpty()) {
                writer.writeStartDocument(
                    reader.documentVersion().isEmpty() ? QStringLiteral("1.0")
                                                       : reader.documentVersion().toString(),
                    reader.isStandaloneDocument());
            }
            break;
        case QXmlStreamReader::EndDocument:
            if (formatted.startsWith(QStringLiteral("<?xml")))
                writer.writeEndDocument();
            break;
        case QXmlStreamReader::StartElement:
            sawElement = true;
            writer.writeStartElement(reader.qualifiedName().toString());
            writer.writeAttributes(reader.attributes());
            break;
        case QXmlStreamReader::EndElement:
            writer.writeEndElement();
            break;
        case QXmlStreamReader::Characters:
            if (reader.isCDATA())
                writer.writeCDATA(reader.text().toString());
            else if (!reader.isWhitespace())
                writer.writeCharacters(reader.text().toString());
            break;
        case QXmlStreamReader::Comment:
            writer.writeComment(reader.text().toString());
            break;
        case QXmlStreamReader::ProcessingInstruction:
            writer.writeProcessingInstruction(reader.processingInstructionTarget().toString(),
                                              reader.processingInstructionData().toString());
            break;
        case QXmlStreamReader::DTD:
            writer.writeDTD(reader.text().toString());
            break;
        default:
            break;
        }
    }

    if (reader.hasError() || !sawElement) {
        if (errorOut) {
            *errorOut = quesail::trText(QStringLiteral("XML 语法错误（第 %1 行，第 %2 列）：%3"))
                            .arg(reader.lineNumber())
                            .arg(reader.columnNumber())
                            .arg(reader.errorString());
        }
        return false;
    }

    if (formattedOut)
        *formattedOut = formatted.trimmed();
    return true;
}

bool minifyXmlInternal(const QString &raw, QString *minifiedOut, QString *errorOut) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("XML 内容为空"));
        return false;
    }
    if (trimmed.toUtf8().size() > kMaxDetectBytes) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("XML 内容超过解析上限（4 MB）"));
        return false;
    }
    QString compact;
    QXmlStreamReader reader(trimmed);
    QXmlStreamWriter writer(&compact);
    writer.setAutoFormatting(false);

    bool sawElement = false;
    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.hasError())
            break;
        switch (reader.tokenType()) {
        case QXmlStreamReader::StartDocument:
            if (!reader.documentVersion().isEmpty() || !reader.documentEncoding().isEmpty()) {
                writer.writeStartDocument(
                    reader.documentVersion().isEmpty() ? QStringLiteral("1.0")
                                                       : reader.documentVersion().toString(),
                    reader.isStandaloneDocument());
            }
            break;
        case QXmlStreamReader::StartElement:
            sawElement = true;
            writer.writeStartElement(reader.qualifiedName().toString());
            writer.writeAttributes(reader.attributes());
            break;
        case QXmlStreamReader::EndElement:
            writer.writeEndElement();
            break;
        case QXmlStreamReader::Characters:
            if (reader.isCDATA())
                writer.writeCDATA(reader.text().toString());
            else if (!reader.isWhitespace())
                writer.writeCharacters(reader.text().toString());
            break;
        case QXmlStreamReader::Comment:
            writer.writeComment(reader.text().toString());
            break;
        case QXmlStreamReader::ProcessingInstruction:
            writer.writeProcessingInstruction(reader.processingInstructionTarget().toString(),
                                              reader.processingInstructionData().toString());
            break;
        case QXmlStreamReader::DTD:
            writer.writeDTD(reader.text().toString());
            break;
        default:
            break;
        }
    }
    if (reader.hasError() || !sawElement) {
        if (errorOut) {
            *errorOut = quesail::trText(QStringLiteral("XML 语法错误（第 %1 行，第 %2 列）：%3"))
                            .arg(reader.lineNumber())
                            .arg(reader.columnNumber())
                            .arg(reader.errorString());
        }
        return false;
    }
    if (minifiedOut)
        *minifiedOut = compact.trimmed();
    return true;
}

bool formatYamlInternal(const QString &raw, QString *formattedOut, QString *errorOut) {
    if (raw.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("YAML 内容为空"));
        return false;
    }
    const QString normalized = QString(raw).replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    const QStringList lines = normalized.split(QLatin1Char('\n'));
    QStringList out;
    out.reserve(lines.size());
    for (const QString &line : lines) {
        int i = 0;
        QString indent;
        while (i < line.size()) {
            const QChar ch = line.at(i);
            if (ch == QLatin1Char(' '))
                indent.append(QLatin1Char(' '));
            else if (ch == QLatin1Char('\t'))
                indent.append(QStringLiteral("  "));
            else
                break;
            ++i;
        }
        QString rest = line.mid(i);
        while (rest.endsWith(QLatin1Char(' ')) || rest.endsWith(QLatin1Char('\t')))
            rest.chop(1);
        out.append(rest.isEmpty() ? QString() : (indent + rest));
    }
    if (formattedOut)
        *formattedOut = out.join(QLatin1Char('\n')).trimmed();
    return true;
}

bool formatTomlInternal(const QString &raw, QString *formattedOut, QString *errorOut) {
    if (raw.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("TOML 内容为空"));
        return false;
    }
    static const QRegularExpression assignRe(
        QStringLiteral("^([A-Za-z0-9_\\-\"'.]+)\\s*=\\s*(.+)$"));
    const QString normalized = QString(raw).replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    const QStringList lines = normalized.split(QLatin1Char('\n'));
    QStringList out;
    out.reserve(lines.size());
    bool inMultiline = false;
    for (const QString &line : lines) {
        QString trimmed = line.trimmed();
        if (trimmed.isEmpty()) {
            if (!out.isEmpty() && !out.last().isEmpty())
                out.append(QString());
            continue;
        }
        if (inMultiline) {
            out.append(line);
            if (trimmed.contains(QStringLiteral("\"\"\"")) || trimmed.contains(QStringLiteral("'''")))
                inMultiline = false;
            continue;
        }
        if (trimmed.startsWith(QLatin1Char('#'))) {
            out.append(trimmed);
            continue;
        }
        QString sectionName;
        if (isTomlHeaderLine(trimmed, &sectionName)) {
            if (!out.isEmpty() && !out.last().isEmpty())
                out.append(QString());
            out.append(trimmed);
            continue;
        }
        const auto m = assignRe.match(trimmed);
        if (m.hasMatch()) {
            const QString rhs = m.captured(2).trimmed();
            if ((rhs.startsWith(QStringLiteral("\"\"\"")) && rhs.count(QStringLiteral("\"\"\"")) == 1) ||
                (rhs.startsWith(QStringLiteral("'''")) && rhs.count(QStringLiteral("'''")) == 1)) {
                inMultiline = true;
            }
            out.append(m.captured(1).trimmed() + QStringLiteral(" = ") + rhs);
        } else {
            out.append(trimmed);
        }
    }
    while (!out.isEmpty() && out.last().isEmpty())
        out.removeLast();
    if (formattedOut)
        *formattedOut = out.join(QLatin1Char('\n'));
    return true;
}

bool formatPropertiesInternal(const QString &raw, QString *formattedOut, QString *errorOut) {
    if (raw.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Properties 内容为空"));
        return false;
    }
    static const QRegularExpression propRe(
        QStringLiteral("^([^=:\\s]+)\\s*([=:])\\s*(.*)$"));
    const QString normalized = QString(raw).replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    const QStringList lines = normalized.split(QLatin1Char('\n'));
    QStringList out;
    out.reserve(lines.size());
    bool continuation = false;
    for (const QString &line : lines) {
        if (continuation) {
            out.append(QStringLiteral("  ") + line.trimmed());
            continuation = line.trimmed().endsWith(QLatin1Char('\\'));
            continue;
        }
        const QString trimmed = line.trimmed();
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('#')) ||
            trimmed.startsWith(QLatin1Char('!')) || isTomlHeaderLine(trimmed)) {
            out.append(trimmed);
            continue;
        }
        const auto m = propRe.match(trimmed);
        if (m.hasMatch()) {
            const QString val = m.captured(3).trimmed();
            out.append(m.captured(1) + QStringLiteral(" = ") + val);
            continuation = val.endsWith(QLatin1Char('\\'));
        } else {
            out.append(trimmed);
            continuation = trimmed.endsWith(QLatin1Char('\\'));
        }
    }
    if (formattedOut)
        *formattedOut = out.join(QLatin1Char('\n')).trimmed();
    return true;
}

struct XmlLineMatchResult {
    QPair<int, int> openRange{-1, -1};
    QPair<int, int> closeRange{-1, -1};
};

XmlLineMatchResult findMatchingXmlTagPair(const QString &text, int cursorPos) {
    const int n = text.size();
    if (n == 0 || n > kMaxFoldScanBytes)
        return {};
    // Find `<...>` token enclosing cursorPos
    int lt = text.lastIndexOf(QLatin1Char('<'), qBound(0, cursorPos, n - 1));
    if (lt < 0)
        return {};
    int gt = text.indexOf(QLatin1Char('>'), lt);
    if (gt < 0 || cursorPos > gt + 1)
        return {};
    const QString inside = text.mid(lt + 1, gt - lt - 1).trimmed();
    if (inside.isEmpty() || inside.startsWith(QLatin1Char('!')) || inside.startsWith(QLatin1Char('?')) ||
        inside.endsWith(QLatin1Char('/'))) {
        return {};
    }

    const bool isClosing = inside.startsWith(QLatin1Char('/'));
    QString tagName = isClosing ? inside.mid(1).trimmed() : inside;
    const int spaceIdx = tagName.indexOf(QRegularExpression(QStringLiteral("\\s")));
    if (spaceIdx > 0)
        tagName = tagName.left(spaceIdx);
    if (tagName.isEmpty())
        return {};

    struct TagEntry {
        QString name;
        int start = -1;
        int end = -1;
    };
    std::vector<TagEntry> stack;
    int i = 0;
    while (i < n) {
        const int open = text.indexOf(QLatin1Char('<'), i);
        if (open < 0)
            break;
        if (text.mid(open, 4) == QStringLiteral("<!--")) {
            const int endComment = text.indexOf(QStringLiteral("-->"), open + 4);
            i = endComment >= 0 ? endComment + 3 : n;
            continue;
        }
        if (text.mid(open, 9) == QStringLiteral("<![CDATA[")) {
            const int endCdata = text.indexOf(QStringLiteral("]]>"), open + 9);
            i = endCdata >= 0 ? endCdata + 3 : n;
            continue;
        }
        const int close = text.indexOf(QLatin1Char('>'), open + 1);
        if (close < 0)
            break;
        const QString tok = text.mid(open + 1, close - open - 1).trimmed();
        i = close + 1;
        if (tok.isEmpty() || tok.startsWith(QLatin1Char('!')) || tok.startsWith(QLatin1Char('?')) ||
            tok.endsWith(QLatin1Char('/'))) {
            continue;
        }
        if (tok.startsWith(QLatin1Char('/'))) {
            QString name = tok.mid(1).trimmed();
            const int sp = name.indexOf(QRegularExpression(QStringLiteral("\\s")));
            if (sp > 0)
                name = name.left(sp);
            for (int k = static_cast<int>(stack.size()) - 1; k >= 0; --k) {
                if (stack.at(k).name == name) {
                    const TagEntry entry = stack.at(k);
                    stack.resize(static_cast<size_t>(k));
                    if (entry.start == lt || open == lt) {
                        return {{entry.start, entry.end + 1}, {open, close + 1}};
                    }
                    break;
                }
            }
        } else {
            QString name = tok;
            const int sp = name.indexOf(QRegularExpression(QStringLiteral("\\s")));
            if (sp > 0)
                name = name.left(sp);
            stack.push_back({name, open, close});
        }
    }
    return {};
}

} // namespace

StructuredCodeFormat structuredCodeFormatFromName(const QString &name) {
    const QString key = name.trimmed().toLower();
    if (key == QLatin1String("json"))
        return StructuredCodeFormat::Json;
    if (key == QLatin1String("xml") || key == QLatin1String("svg") || key == QLatin1String("html"))
        return StructuredCodeFormat::Xml;
    if (key == QLatin1String("yaml") || key == QLatin1String("yml"))
        return StructuredCodeFormat::Yaml;
    if (key == QLatin1String("toml"))
        return StructuredCodeFormat::Toml;
    if (key == QLatin1String("properties") || key == QLatin1String("ini") || key == QLatin1String("conf"))
        return StructuredCodeFormat::Properties;
    return StructuredCodeFormat::Plain;
}

QString structuredCodeFormatLabel(StructuredCodeFormat format) {
    switch (format) {
    case StructuredCodeFormat::Json:
        return QStringLiteral("JSON");
    case StructuredCodeFormat::Xml:
        return QStringLiteral("XML");
    case StructuredCodeFormat::Yaml:
        return QStringLiteral("YAML");
    case StructuredCodeFormat::Toml:
        return QStringLiteral("TOML");
    case StructuredCodeFormat::Properties:
        return QStringLiteral("Properties");
    case StructuredCodeFormat::Plain:
        break;
    }
    return QStringLiteral("纯文本");
}

bool looksLikeXmlText(const QString &text, QString *formattedOut) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() || !trimmed.startsWith(QLatin1Char('<')) || trimmed.toUtf8().size() > kMaxDetectBytes)
        return false;
    // Reject obvious HTML5 documents when checking strict XML
    const QString headLower = trimmed.left(128).toLower();
    if (headLower.startsWith(QStringLiteral("<!doctype html")) || headLower.startsWith(QStringLiteral("<html")))
        return false;
    return formatXmlInternal(trimmed, formattedOut, nullptr);
}

bool looksLikeYamlText(const QString &text) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() || trimmed.toUtf8().size() > kMaxDetectBytes)
        return false;
    const QChar first = trimmed.at(0);
    if (first == QLatin1Char('{') || first == QLatin1Char('<'))
        return false;

    static const QRegularExpression yamlKeyRe(
        QStringLiteral("^\"?[A-Za-z0-9_\\.\\-/]+\"?\\s*:(?:\\s+.*|\\s*)$"));
    static const QRegularExpression yamlListRe(QStringLiteral("^-\\s+\\S.*$"));
    static const QRegularExpression sqlStartRe(
        QStringLiteral("^(?:select|insert|update|delete|create|alter|drop|with)\\b"),
        QRegularExpression::CaseInsensitiveOption);

    if (sqlStartRe.match(trimmed).hasMatch())
        return false;

    const QStringList lines = trimmed.split(QLatin1Char('\n'));
    int yamlLines = 0;
    int indentedLines = 0;
    bool hasDocMarker = false;
    bool hasUrlFalsePositive = false;
    const int cap = qMin(lines.size(), kMaxDetectScanLines);
    for (int i = 0; i < cap; ++i) {
        const QString &rawLine = lines.at(i);
        const QString line = rawLine.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        if (line == QStringLiteral("---") || line == QStringLiteral("...")) {
            hasDocMarker = true;
            continue;
        }
        if (line.contains(QStringLiteral("://")) && !yamlKeyRe.match(line).hasMatch()) {
            hasUrlFalsePositive = true;
            continue;
        }
        if (line.startsWith(QStringLiteral("->")) || isTomlHeaderLine(line))
            return false;
        if (yamlKeyRe.match(line).hasMatch() || yamlListRe.match(line).hasMatch()) {
            ++yamlLines;
            if (leadingIndentSpaces(rawLine) > 0) ++indentedLines;
        } else if (leadingIndentSpaces(rawLine) == 0 || (line.contains(QLatin1Char('=')) && !line.contains(QLatin1Char(':')))) {
            return false;
        }
    }
    if (hasUrlFalsePositive && yamlLines < 2)
        return false;
    return (hasDocMarker && yamlLines >= 1) || (yamlLines >= 2 && (indentedLines >= 1 || lines.size() >= 2));
}

bool looksLikeTomlText(const QString &text) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() || trimmed.toUtf8().size() > kMaxDetectBytes)
        return false;
    const QChar first = trimmed.at(0);
    if (first == QLatin1Char('{') || first == QLatin1Char('<'))
        return false;

    static const QRegularExpression tomlAssignRe(
        QStringLiteral("^[A-Za-z0-9_\\-\"'.]+\\s*=\\s*(?:\".*\"|'.*'|true|false|\\[.*\\]|\\{.*\\}|[+-]?\\d+(?:\\.\\d+)?|\\d{4}-\\d{2}-\\d{2}.*)$"));
    const QStringList lines = trimmed.split(QLatin1Char('\n'));
    int sectionCount = 0;
    int assignCount = 0;
    const int cap = qMin(lines.size(), kMaxDetectScanLines);
    for (int i = 0; i < cap; ++i) {
        const QString line = lines.at(i).trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        if (isTomlHeaderLine(line)) {
            ++sectionCount;
            continue;
        }
        if (tomlAssignRe.match(stripInlineCommentOutsideQuotes(line)).hasMatch())
            ++assignCount;
    }
    return (sectionCount >= 1 && assignCount >= 1) || assignCount >= 2;
}

bool looksLikePropertiesText(const QString &text) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() || trimmed.toUtf8().size() > kMaxDetectBytes)
        return false;
    if (trimmed.startsWith(QLatin1Char('{')) || trimmed.startsWith(QLatin1Char('<')))
        return false;
    if (looksLikeTomlText(trimmed))
        return false;
    static const QRegularExpression propRe(
        QStringLiteral("^[A-Za-z0-9_.\\-]+\\s*=\\s*[^\\n]*$"));
    const QStringList lines = trimmed.split(QLatin1Char('\n'));
    int count = 0;
    const int cap = qMin(lines.size(), kMaxDetectScanLines);
    for (int i = 0; i < cap; ++i) {
        const QString line = lines.at(i).trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')) || line.startsWith(QLatin1Char('!')))
            continue;
        if (propRe.match(line).hasMatch())
            ++count;
    }
    return count >= 2;
}

StructuredCodeFormat detectStructuredCodeFormat(const QString &text) {
    if (looksLikeJsonText(text))
        return StructuredCodeFormat::Json;
    if (looksLikeXmlText(text))
        return StructuredCodeFormat::Xml;
    if (looksLikeTomlText(text))
        return StructuredCodeFormat::Toml;
    if (looksLikeYamlText(text))
        return StructuredCodeFormat::Yaml;
    if (looksLikePropertiesText(text))
        return StructuredCodeFormat::Properties;
    return StructuredCodeFormat::Plain;
}

QMap<int, int> computeXmlFoldRanges(const QString &text, int maxLines) {
    QMap<int, int> result;
    if (text.isEmpty() || text.size() > kMaxFoldScanBytes)
        return result;

    struct Frame {
        QString name;
        int line = 0;
    };
    std::vector<Frame> stack;
    int line = 0;
    const int n = text.size();
    int i = 0;

    auto countNewlines = [&line, maxLines](const QString &chunk) {
        for (const QChar ch : chunk) {
            if (ch == QLatin1Char('\n')) {
                ++line;
                if (line >= maxLines)
                    return false;
            }
        }
        return true;
    };

    while (i < n && line < maxLines) {
        const QChar ch = text.at(i);
        if (ch == QLatin1Char('\n')) {
            ++line;
            ++i;
            continue;
        }
        if (ch != QLatin1Char('<')) {
            ++i;
            continue;
        }
        if (text.mid(i, 4) == QStringLiteral("<!--")) {
            const int startLine = line;
            const int endIdx = text.indexOf(QStringLiteral("-->"), i + 4);
            if (endIdx < 0)
                break;
            if (!countNewlines(text.mid(i, endIdx + 3 - i)))
                break;
            if (line > startLine)
                result.insert(startLine, line);
            i = endIdx + 3;
            continue;
        }
        if (text.mid(i, 9) == QStringLiteral("<![CDATA[")) {
            const int startLine = line;
            const int endIdx = text.indexOf(QStringLiteral("]]>"), i + 9);
            if (endIdx < 0)
                break;
            if (!countNewlines(text.mid(i, endIdx + 3 - i)))
                break;
            if (line > startLine)
                result.insert(startLine, line);
            i = endIdx + 3;
            continue;
        }
        const int tagStartLine = line;
        const int gt = text.indexOf(QLatin1Char('>'), i + 1);
        if (gt < 0)
            break;
        const QString rawTag = text.mid(i + 1, gt - i - 1);
        if (!countNewlines(rawTag))
            break;
        const QString trimmed = rawTag.trimmed();
        i = gt + 1;
        if (trimmed.isEmpty() || trimmed.startsWith(QLatin1Char('!')) || trimmed.startsWith(QLatin1Char('?')))
            continue;
        if (trimmed.endsWith(QLatin1Char('/'))) {
            if (line > tagStartLine)
                result.insert(tagStartLine, line);
            continue;
        }
        if (trimmed.startsWith(QLatin1Char('/'))) {
            QString name = trimmed.mid(1).trimmed();
            const int sp = name.indexOf(QRegularExpression(QStringLiteral("\\s")));
            if (sp > 0)
                name = name.left(sp);
            while (!stack.empty() && stack.back().name != name)
                stack.pop_back();
            if (!stack.empty()) {
                const int startLine = stack.back().line;
                stack.pop_back();
                if (line > startLine) {
                    const int prev = result.value(startLine, -1);
                    if (line > prev)
                        result.insert(startLine, line);
                }
            }
        } else {
            QString name = trimmed;
            const int sp = name.indexOf(QRegularExpression(QStringLiteral("\\s")));
            if (sp > 0)
                name = name.left(sp);
            if (!name.isEmpty())
                stack.push_back({name, tagStartLine});
        }
    }
    return result;
}

QMap<int, int> computeYamlFoldRanges(const QString &text, int maxLines) {
    QMap<int, int> result;
    if (text.isEmpty() || text.size() > kMaxFoldScanBytes)
        return result;

    const QStringList lines = text.split(QLatin1Char('\n'));
    const int n = qMin(lines.size(), maxLines);
    struct Entry {
        int line = 0;
        int indent = 0;
        bool isBlankOrComment = true;
    };
    QVector<Entry> info;
    info.reserve(n);
    for (int i = 0; i < n; ++i) {
        const QString &raw = lines.at(i);
        const QString trimmed = raw.trimmed();
        const bool skip = isCommentOrBlankLine(trimmed, StructuredCodeFormat::Yaml) ||
                          trimmed == QStringLiteral("---") || trimmed == QStringLiteral("...");
        info.push_back({i, leadingIndentSpaces(raw), skip});
    }

    for (int i = 0; i < n; ++i) {
        if (info.at(i).isBlankOrComment)
            continue;
        const int baseIndent = info.at(i).indent;
        int lastChildLine = -1;
        for (int j = i + 1; j < n; ++j) {
            if (info.at(j).isBlankOrComment)
                continue;
            if (info.at(j).indent > baseIndent) {
                lastChildLine = j;
            } else {
                break;
            }
        }
        if (lastChildLine > i)
            result.insert(i, lastChildLine);
    }
    return result;
}

QMap<int, int> computeTomlFoldRanges(const QString &text, int maxLines) {
    QMap<int, int> result;
    if (text.isEmpty() || text.size() > kMaxFoldScanBytes)
        return result;

    const QStringList lines = text.split(QLatin1Char('\n'));
    const int n = qMin(lines.size(), maxLines);

    int currentSectionLine = -1;
    int lastNonEmptyInSection = -1;
    for (int i = 0; i < n; ++i) {
        const QString trimmed = lines.at(i).trimmed();
        if (isTomlHeaderLine(trimmed)) {
            if (currentSectionLine >= 0 && lastNonEmptyInSection > currentSectionLine)
                result.insert(currentSectionLine, lastNonEmptyInSection);
            currentSectionLine = i;
            lastNonEmptyInSection = i;
        } else if (!trimmed.isEmpty()) {
            lastNonEmptyInSection = i;
        }
    }
    if (currentSectionLine >= 0 && lastNonEmptyInSection > currentSectionLine)
        result.insert(currentSectionLine, lastNonEmptyInSection);

    // Also include multi-line `{...}` and `[...]` array/inline-table blocks
    const QMap<int, int> braceFolds = computeJsonFoldRanges(text, maxLines);
    for (auto it = braceFolds.cbegin(); it != braceFolds.cend(); ++it) {
        if (!result.contains(it.key()))
            result.insert(it.key(), it.value());
    }
    return result;
}

QMap<int, int> computePropertiesFoldRanges(const QString &text, int maxLines) {
    QMap<int, int> result;
    if (text.isEmpty() || text.size() > kMaxFoldScanBytes)
        return result;

    const QStringList lines = text.split(QLatin1Char('\n'));
    const int n = qMin(lines.size(), maxLines);

    // Fold INI-like [section] blocks or top-level dotted key prefix groups (when >= 2 consecutive lines share prefix)
    int sectionStart = -1;
    int lastNonEmpty = -1;
    for (int i = 0; i < n; ++i) {
        const QString trimmed = lines.at(i).trimmed();
        if (isTomlHeaderLine(trimmed)) {
            if (sectionStart >= 0 && lastNonEmpty > sectionStart)
                result.insert(sectionStart, lastNonEmpty);
            sectionStart = i;
            lastNonEmpty = i;
        } else if (!trimmed.isEmpty()) {
            lastNonEmpty = i;
        }
    }
    if (sectionStart >= 0 && lastNonEmpty > sectionStart)
        result.insert(sectionStart, lastNonEmpty);

    // Fold comment blocks (>= 2 lines)
    int commentStart = -1;
    for (int i = 0; i < n; ++i) {
        const QString trimmed = lines.at(i).trimmed();
        const bool isComment = trimmed.startsWith(QLatin1Char('#')) || trimmed.startsWith(QLatin1Char('!'));
        if (isComment) {
            if (commentStart < 0)
                commentStart = i;
        } else {
            if (commentStart >= 0 && i - 1 > commentStart)
                result.insert(commentStart, i - 1);
            commentStart = -1;
        }
    }
    if (commentStart >= 0 && n - 1 > commentStart)
        result.insert(commentStart, n - 1);

    return result;
}

QMap<int, int> computeStructuredFoldRanges(const QString &text,
                                           StructuredCodeFormat format,
                                           int maxLines) {
    switch (format) {
    case StructuredCodeFormat::Json:
        return computeJsonFoldRanges(text, maxLines);
    case StructuredCodeFormat::Xml:
        return computeXmlFoldRanges(text, maxLines);
    case StructuredCodeFormat::Yaml:
        return computeYamlFoldRanges(text, maxLines);
    case StructuredCodeFormat::Toml:
        return computeTomlFoldRanges(text, maxLines);
    case StructuredCodeFormat::Properties:
        return computePropertiesFoldRanges(text, maxLines);
    case StructuredCodeFormat::Plain:
        break;
    }
    return {};
}

bool formatStructuredText(const QString &text,
                          StructuredCodeFormat format,
                          QString *formattedOut,
                          QString *error) {
    switch (format) {
    case StructuredCodeFormat::Json: {
        QJsonDocument doc;
        if (!looksLikeJsonText(text, &doc)) {
            QJsonParseError err{};
            QJsonDocument::fromJson(text.toUtf8(), &err);
            if (error) {
                *error = text.trimmed().isEmpty()
                    ? quesail::trText(QStringLiteral("JSON 内容为空"))
                    : quesail::trText(QStringLiteral("JSON 语法错误（偏移 %1）：%2"))
                          .arg(err.offset)
                          .arg(err.errorString());
            }
            return false;
        }
        if (formattedOut)
            *formattedOut = QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
        return true;
    }
    case StructuredCodeFormat::Xml:
        return formatXmlInternal(text, formattedOut, error);
    case StructuredCodeFormat::Yaml:
        return formatYamlInternal(text, formattedOut, error);
    case StructuredCodeFormat::Toml:
        return formatTomlInternal(text, formattedOut, error);
    case StructuredCodeFormat::Properties:
        return formatPropertiesInternal(text, formattedOut, error);
    case StructuredCodeFormat::Plain:
        if (formattedOut)
            *formattedOut = text;
        return true;
    }
    return false;
}

bool minifyStructuredText(const QString &text,
                          StructuredCodeFormat format,
                          QString *minifiedOut,
                          QString *error) {
    switch (format) {
    case StructuredCodeFormat::Json: {
        QJsonDocument doc;
        if (!looksLikeJsonText(text, &doc)) {
            if (error)
                *error = quesail::trText(QStringLiteral("JSON 语法无效，无法压缩"));
            return false;
        }
        if (minifiedOut)
            *minifiedOut = QString::fromUtf8(doc.toJson(QJsonDocument::Compact));
        return true;
    }
    case StructuredCodeFormat::Xml:
        return minifyXmlInternal(text, minifiedOut, error);
    case StructuredCodeFormat::Yaml:
    case StructuredCodeFormat::Toml:
    case StructuredCodeFormat::Properties:
    case StructuredCodeFormat::Plain:
        if (error) {
            *error = quesail::trText(QStringLiteral("%1 格式不支持单行压缩"))
                         .arg(structuredCodeFormatLabel(format));
        }
        return false;
    }
    return false;
}

class StructuredCodeEdit::StructuredHighlighter final : public QSyntaxHighlighter {
public:
    explicit StructuredHighlighter(QTextDocument *doc) : QSyntaxHighlighter(doc) {}

    void setCodeFormat(StructuredCodeFormat fmt) {
        if (format_ == fmt)
            return;
        format_ = fmt;
        rehighlight();
    }

    StructuredCodeFormat codeFormat() const { return format_; }

protected:
    void highlightBlock(const QString &text) override {
        if (format_ == StructuredCodeFormat::Plain || format_ == StructuredCodeFormat::Json ||
            text.isEmpty() || text.size() > kMaxHighlightLineChars) {
            return;
        }

        const auto spec = quesail::activeThemeSpec();
        const auto &ed = spec.editor;

        QTextCharFormat keyFmt;
        keyFmt.setForeground(tokenColor(ed.identifierSchema, ed.functionName));
        keyFmt.setFontWeight(QFont::DemiBold);

        QTextCharFormat tagFmt;
        tagFmt.setForeground(tokenColor(ed.keyword, ed.functionName));
        tagFmt.setFontWeight(QFont::DemiBold);

        QTextCharFormat attrFmt;
        attrFmt.setForeground(tokenColor(ed.identifierAlias, ed.identifierSchema));

        QTextCharFormat stringFmt;
        stringFmt.setForeground(tokenColor(ed.stringLiteral, ed.foreground));

        QTextCharFormat numberFmt;
        numberFmt.setForeground(tokenColor(ed.number, ed.foreground));

        QTextCharFormat keywordFmt;
        keywordFmt.setForeground(tokenColor(ed.keyword, ed.foreground));
        keywordFmt.setFontWeight(QFont::DemiBold);

        QTextCharFormat commentFmt;
        commentFmt.setForeground(tokenColor(ed.comment, spec.colors.textMuted));
        commentFmt.setFontItalic(true);

        QTextCharFormat punctFmt;
        punctFmt.setForeground(tokenColor(ed.operatorSymbol, ed.foreground));

        QTextCharFormat varFmt;
        varFmt.setForeground(tokenColor(ed.variableName, ed.functionName));

        switch (format_) {
        case StructuredCodeFormat::Xml:
            highlightXml(text, tagFmt, attrFmt, stringFmt, commentFmt, punctFmt, varFmt, keywordFmt);
            break;
        case StructuredCodeFormat::Yaml:
            highlightYaml(text, keyFmt, stringFmt, numberFmt, keywordFmt, commentFmt, punctFmt, varFmt);
            break;
        case StructuredCodeFormat::Toml:
            highlightToml(text, keyFmt, stringFmt, numberFmt, keywordFmt, commentFmt, punctFmt);
            break;
        case StructuredCodeFormat::Properties:
            highlightProperties(text, keyFmt, stringFmt, commentFmt, punctFmt, varFmt, keywordFmt);
            break;
        case StructuredCodeFormat::Json:
        case StructuredCodeFormat::Plain:
            break;
        }
    }

private:
    enum BlockState {
        StateNormal = 0,
        StateXmlComment = 1,
        StateXmlCdata = 2,
        StateTomlDoubleMultiline = 3,
        StateTomlSingleMultiline = 4
    };

    void highlightXml(const QString &text,
                      const QTextCharFormat &tagFmt,
                      const QTextCharFormat &attrFmt,
                      const QTextCharFormat &stringFmt,
                      const QTextCharFormat &commentFmt,
                      const QTextCharFormat &punctFmt,
                      const QTextCharFormat &varFmt,
                      const QTextCharFormat &keywordFmt) {
        const int n = text.size();
        int i = 0;
        int state = previousBlockState();
        if (state == StateXmlComment) {
            const int end = text.indexOf(QStringLiteral("-->"));
            if (end < 0) {
                setFormat(0, n, commentFmt);
                setCurrentBlockState(StateXmlComment);
                return;
            }
            setFormat(0, end + 3, commentFmt);
            i = end + 3;
            state = StateNormal;
        } else if (state == StateXmlCdata) {
            const int end = text.indexOf(QStringLiteral("]]>"));
            if (end < 0) {
                setFormat(0, n, stringFmt);
                setCurrentBlockState(StateXmlCdata);
                return;
            }
            setFormat(0, end + 3, stringFmt);
            i = end + 3;
            state = StateNormal;
        }

        while (i < n) {
            if (text.mid(i, 4) == QStringLiteral("<!--")) {
                const int end = text.indexOf(QStringLiteral("-->"), i + 4);
                if (end < 0) {
                    setFormat(i, n - i, commentFmt);
                    setCurrentBlockState(StateXmlComment);
                    return;
                }
                setFormat(i, end + 3 - i, commentFmt);
                i = end + 3;
                continue;
            }
            if (text.mid(i, 9) == QStringLiteral("<![CDATA[")) {
                const int end = text.indexOf(QStringLiteral("]]>"), i + 9);
                if (end < 0) {
                    setFormat(i, n - i, stringFmt);
                    setCurrentBlockState(StateXmlCdata);
                    return;
                }
                setFormat(i, end + 3 - i, stringFmt);
                i = end + 3;
                continue;
            }
            if (text.at(i) == QLatin1Char('<')) {
                const int start = i++;
                const bool isPiOrDecl = i < n && (text.at(i) == QLatin1Char('?') || text.at(i) == QLatin1Char('!'));
                const bool isClosing = i < n && text.at(i) == QLatin1Char('/');
                if (isPiOrDecl || isClosing)
                    ++i;
                setFormat(start, i - start, punctFmt);

                while (i < n && text.at(i).isSpace())
                    ++i;
                const int nameStart = i;
                while (i < n && !text.at(i).isSpace() && text.at(i) != QLatin1Char('>') &&
                       text.at(i) != QLatin1Char('/')) {
                    ++i;
                }
                if (i > nameStart)
                    setFormat(nameStart, i - nameStart, isPiOrDecl ? keywordFmt : tagFmt);

                while (i < n) {
                    const QChar c = text.at(i);
                    if (c == QLatin1Char('>')) {
                        setFormat(i, 1, punctFmt);
                        ++i;
                        break;
                    }
                    if (c == QLatin1Char('/') && i + 1 < n && text.at(i + 1) == QLatin1Char('>')) {
                        setFormat(i, 2, punctFmt);
                        i += 2;
                        break;
                    }
                    if (c == QLatin1Char('?') && i + 1 < n && text.at(i + 1) == QLatin1Char('>')) {
                        setFormat(i, 2, punctFmt);
                        i += 2;
                        break;
                    }
                    if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
                        const QChar quote = c;
                        const int qs = i++;
                        while (i < n && text.at(i) != quote)
                            ++i;
                        if (i < n)
                            ++i;
                        setFormat(qs, i - qs, stringFmt);
                        continue;
                    }
                    if (c == QLatin1Char('=')) {
                        setFormat(i, 1, punctFmt);
                        ++i;
                        continue;
                    }
                    if (c.isLetter() || c == QLatin1Char('_') || c == QLatin1Char(':')) {
                        const int as = i++;
                        while (i < n && (text.at(i).isLetterOrNumber() || text.at(i) == QLatin1Char('_') ||
                                         text.at(i) == QLatin1Char('-') || text.at(i) == QLatin1Char(':'))) {
                            ++i;
                        }
                        setFormat(as, i - as, attrFmt);
                        continue;
                    }
                    ++i;
                }
                continue;
            }
            if (text.at(i) == QLatin1Char('&')) {
                const int semi = text.indexOf(QLatin1Char(';'), i + 1);
                if (semi > i + 1 && semi - i <= 12) {
                    setFormat(i, semi - i + 1, varFmt);
                    i = semi + 1;
                    continue;
                }
            }
            ++i;
        }
        setCurrentBlockState(StateNormal);
    }

    static void highlightYamlValueFragment(const QString &text,
                                           int from,
                                           int endLimit,
                                           const QTextCharFormat &stringFmt,
                                           const QTextCharFormat &numberFmt,
                                           const QTextCharFormat &keywordFmt,
                                           const QTextCharFormat &punctFmt,
                                           const QTextCharFormat &varFmt,
                                           QSyntaxHighlighter *self,
                                           const std::function<void(int, int, const QTextCharFormat &)> &applyFmt) {
        Q_UNUSED(self);
        int i = from;
        while (i < endLimit) {
            const QChar ch = text.at(i);
            if (ch.isSpace()) {
                ++i;
                continue;
            }
            if (ch == QLatin1Char('"') || ch == QLatin1Char('\'')) {
                const QChar q = ch;
                const int s = i++;
                bool esc = false;
                while (i < endLimit) {
                    const QChar c = text.at(i++);
                    if (q == QLatin1Char('"') && !esc && c == QLatin1Char('\\')) {
                        esc = true;
                        continue;
                    }
                    if (!esc && c == q)
                        break;
                    esc = false;
                }
                applyFmt(s, i - s, stringFmt);
                continue;
            }
            if (ch == QLatin1Char('&') || ch == QLatin1Char('*') || ch == QLatin1Char('!')) {
                const int s = i++;
                while (i < endLimit && !text.at(i).isSpace() && text.at(i) != QLatin1Char(','))
                    ++i;
                applyFmt(s, i - s, varFmt);
                continue;
            }
            if (ch == QLatin1Char('[') || ch == QLatin1Char(']') || ch == QLatin1Char('{') ||
                ch == QLatin1Char('}') || ch == QLatin1Char(',') || ch == QLatin1Char('|') ||
                ch == QLatin1Char('>')) {
                applyFmt(i, 1, punctFmt);
                ++i;
                continue;
            }
            if (ch.isDigit() || (ch == QLatin1Char('-') && i + 1 < endLimit && text.at(i + 1).isDigit())) {
                const int s = i++;
                while (i < endLimit && (text.at(i).isLetterOrNumber() || text.at(i) == QLatin1Char('.') ||
                                        text.at(i) == QLatin1Char('e') || text.at(i) == QLatin1Char('E') ||
                                        text.at(i) == QLatin1Char('+'))) {
                    ++i;
                }
                applyFmt(s, i - s, numberFmt);
                continue;
            }
            if (ch.isLetter() || ch == QLatin1Char('~')) {
                const int s = i++;
                while (i < endLimit && (text.at(i).isLetterOrNumber() || text.at(i) == QLatin1Char('_')))
                    ++i;
                const QString w = text.mid(s, i - s).toLower();
                if (w == QLatin1String("true") || w == QLatin1String("false") ||
                    w == QLatin1String("null") || w == QLatin1String("~") ||
                    w == QLatin1String("yes") || w == QLatin1String("no")) {
                    applyFmt(s, i - s, keywordFmt);
                } else {
                    applyFmt(s, i - s, stringFmt);
                }
                continue;
            }
            ++i;
        }
    }

    void highlightYaml(const QString &text,
                       const QTextCharFormat &keyFmt,
                       const QTextCharFormat &stringFmt,
                       const QTextCharFormat &numberFmt,
                       const QTextCharFormat &keywordFmt,
                       const QTextCharFormat &commentFmt,
                       const QTextCharFormat &punctFmt,
                       const QTextCharFormat &varFmt) {
        setCurrentBlockState(StateNormal);
        const int n = text.size();
        const QString trimmed = text.trimmed();
        if (trimmed == QStringLiteral("---") || trimmed == QStringLiteral("...")) {
            setFormat(0, n, keywordFmt);
            return;
        }

        // Find unquoted `#` comment
        int commentPos = -1;
        bool inS = false;
        bool inD = false;
        bool esc = false;
        for (int i = 0; i < n; ++i) {
            const QChar c = text.at(i);
            if (inD) {
                if (esc)
                    esc = false;
                else if (c == QLatin1Char('\\'))
                    esc = true;
                else if (c == QLatin1Char('"'))
                    inD = false;
            } else if (inS) {
                if (c == QLatin1Char('\''))
                    inS = false;
            } else if (c == QLatin1Char('"')) {
                inD = true;
            } else if (c == QLatin1Char('\'')) {
                inS = true;
            } else if (c == QLatin1Char('#') && (i == 0 || text.at(i - 1).isSpace())) {
                commentPos = i;
                break;
            }
        }
        const int limit = (commentPos >= 0) ? commentPos : n;
        if (commentPos >= 0)
            setFormat(commentPos, n - commentPos, commentFmt);

        int pos = 0;
        while (pos < limit && text.at(pos).isSpace())
            ++pos;
        if (pos + 1 < limit && text.at(pos) == QLatin1Char('-') && text.at(pos + 1).isSpace()) {
            setFormat(pos, 1, punctFmt);
            pos += 2;
            while (pos < limit && text.at(pos).isSpace())
                ++pos;
        }

        // Check for `key:`
        int colonPos = -1;
        bool kS = false;
        bool kD = false;
        for (int i = pos; i < limit; ++i) {
            const QChar c = text.at(i);
            if (c == QLatin1Char('\'') && !kD)
                kS = !kS;
            else if (c == QLatin1Char('"') && !kS)
                kD = !kD;
            else if (!kS && !kD && c == QLatin1Char(':') &&
                     (i + 1 == limit || text.at(i + 1).isSpace())) {
                colonPos = i;
                break;
            }
        }
        auto applyFmt = [this](int start, int len, const QTextCharFormat &fmt) {
            setFormat(start, len, fmt);
        };
        if (colonPos > pos) {
            setFormat(pos, colonPos - pos, keyFmt);
            setFormat(colonPos, 1, punctFmt);
            highlightYamlValueFragment(text, colonPos + 1, limit, stringFmt, numberFmt, keywordFmt,
                                       punctFmt, varFmt, this, applyFmt);
        } else {
            highlightYamlValueFragment(text, pos, limit, stringFmt, numberFmt, keywordFmt,
                                       punctFmt, varFmt, this, applyFmt);
        }
    }

    void highlightToml(const QString &text,
                       const QTextCharFormat &keyFmt,
                       const QTextCharFormat &stringFmt,
                       const QTextCharFormat &numberFmt,
                       const QTextCharFormat &keywordFmt,
                       const QTextCharFormat &commentFmt,
                       const QTextCharFormat &punctFmt) {
        const int n = text.size();
        int state = previousBlockState();
        int i = 0;
        if (state == StateTomlDoubleMultiline || state == StateTomlSingleMultiline) {
            const QString delim = (state == StateTomlDoubleMultiline) ? QStringLiteral("\"\"\"")
                                                                      : QStringLiteral("'''");
            const int end = text.indexOf(delim);
            if (end < 0) {
                setFormat(0, n, stringFmt);
                setCurrentBlockState(state);
                return;
            }
            setFormat(0, end + 3, stringFmt);
            i = end + 3;
            state = StateNormal;
        }
        setCurrentBlockState(StateNormal);

        int pos = i;
        while (pos < n && text.at(pos).isSpace())
            ++pos;
        if (pos >= n)
            return;

        if (isTomlHeaderLine(text.trimmed())) {
            setFormat(pos, n - pos, keywordFmt);
            const int hashPos = text.indexOf(QLatin1Char('#'), pos);
            if (hashPos > pos)
                setFormat(hashPos, n - hashPos, commentFmt);
            return;
        }

        // Scan key = value or comments/strings/numbers
        bool seenEq = false;
        while (pos < n) {
            const QChar c = text.at(pos);
            if (c.isSpace()) {
                ++pos;
                continue;
            }
            if (c == QLatin1Char('#')) {
                setFormat(pos, n - pos, commentFmt);
                break;
            }
            if (text.mid(pos, 3) == QStringLiteral("\"\"\"") ||
                text.mid(pos, 3) == QStringLiteral("'''")) {
                const bool dbl = text.at(pos) == QLatin1Char('"');
                const QString delim = dbl ? QStringLiteral("\"\"\"") : QStringLiteral("'''");
                const int end = text.indexOf(delim, pos + 3);
                if (end < 0) {
                    setFormat(pos, n - pos, stringFmt);
                    setCurrentBlockState(dbl ? StateTomlDoubleMultiline : StateTomlSingleMultiline);
                    return;
                }
                setFormat(pos, end + 3 - pos, stringFmt);
                pos = end + 3;
                continue;
            }
            if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
                const QChar q = c;
                const int s = pos++;
                bool esc = false;
                while (pos < n) {
                    const QChar sc = text.at(pos++);
                    if (q == QLatin1Char('"') && !esc && sc == QLatin1Char('\\')) {
                        esc = true;
                        continue;
                    }
                    if (!esc && sc == q)
                        break;
                    esc = false;
                }
                setFormat(s, pos - s, seenEq ? stringFmt : keyFmt);
                continue;
            }
            if (c == QLatin1Char('=')) {
                setFormat(pos, 1, punctFmt);
                seenEq = true;
                ++pos;
                continue;
            }
            if (c == QLatin1Char('[') || c == QLatin1Char(']') || c == QLatin1Char('{') ||
                c == QLatin1Char('}') || c == QLatin1Char(',') || c == QLatin1Char('.')) {
                setFormat(pos, 1, punctFmt);
                ++pos;
                continue;
            }
            if (seenEq && (c.isDigit() || c == QLatin1Char('+') || c == QLatin1Char('-'))) {
                const int s = pos++;
                while (pos < n && !text.at(pos).isSpace() && text.at(pos) != QLatin1Char(',') &&
                       text.at(pos) != QLatin1Char(']') && text.at(pos) != QLatin1Char('}') &&
                       text.at(pos) != QLatin1Char('#')) {
                    ++pos;
                }
                setFormat(s, pos - s, numberFmt);
                continue;
            }
            if (c.isLetter() || c == QLatin1Char('_')) {
                const int s = pos++;
                while (pos < n && (text.at(pos).isLetterOrNumber() || text.at(pos) == QLatin1Char('_') ||
                                   text.at(pos) == QLatin1Char('-'))) {
                    ++pos;
                }
                const QString w = text.mid(s, pos - s);
                if (!seenEq) {
                    setFormat(s, pos - s, keyFmt);
                } else if (w == QLatin1String("true") || w == QLatin1String("false")) {
                    setFormat(s, pos - s, keywordFmt);
                }
                continue;
            }
            ++pos;
        }
    }

    void highlightProperties(const QString &text,
                             const QTextCharFormat &keyFmt,
                             const QTextCharFormat &stringFmt,
                             const QTextCharFormat &commentFmt,
                             const QTextCharFormat &punctFmt,
                             const QTextCharFormat &varFmt,
                             const QTextCharFormat &keywordFmt) {
        setCurrentBlockState(StateNormal);
        const int n = text.size();
        int pos = 0;
        while (pos < n && text.at(pos).isSpace())
            ++pos;
        if (pos >= n)
            return;
        if (text.at(pos) == QLatin1Char('#') || text.at(pos) == QLatin1Char('!')) {
            setFormat(pos, n - pos, commentFmt);
            return;
        }
        if (isTomlHeaderLine(text.trimmed())) {
            setFormat(pos, n - pos, keywordFmt);
            return;
        }

        int sepPos = -1;
        for (int i = pos; i < n; ++i) {
            const QChar c = text.at(i);
            if (c == QLatin1Char('\\') && i + 1 < n) {
                ++i;
                continue;
            }
            if (c == QLatin1Char('=') || c == QLatin1Char(':')) {
                sepPos = i;
                break;
            }
        }
        if (sepPos > pos) {
            setFormat(pos, sepPos - pos, keyFmt);
            setFormat(sepPos, 1, punctFmt);
            setFormat(sepPos + 1, n - sepPos - 1, stringFmt);
            static const QRegularExpression placeholderRe(QStringLiteral("\\$\\{[^}]+\\}"));
            auto it = placeholderRe.globalMatch(text, sepPos + 1);
            while (it.hasNext()) {
                const auto m = it.next();
                setFormat(m.capturedStart(), m.capturedLength(), varFmt);
            }
        }
    }

    StructuredCodeFormat format_ = StructuredCodeFormat::Plain;
};

class StructuredCodeEdit::StructuredGutter final : public QWidget {
public:
    explicit StructuredGutter(StructuredCodeEdit *editor) : QWidget(editor), editor_(editor) {}

    QSize sizeHint() const override { return {editor_->structuredGutterWidth(), 0}; }

protected:
    void paintEvent(QPaintEvent *event) override { editor_->paintStructuredGutter(event); }
    void mousePressEvent(QMouseEvent *event) override {
        if (!editor_->handleStructuredGutterPress(event))
            QWidget::mousePressEvent(event);
    }

private:
    StructuredCodeEdit *editor_ = nullptr;
};

StructuredCodeEdit::StructuredCodeEdit(QWidget *parent) : JsonCodeEdit(parent) {
    structuredGutter_ = new StructuredGutter(this);
    structuredGutter_->hide();
    structuredHighlighter_ = new StructuredHighlighter(document());

    structuredFoldTimer_.setSingleShot(true);
    connect(&structuredFoldTimer_, &QTimer::timeout, this, &StructuredCodeEdit::recomputeStructuredFoldRanges);

    connect(this, &QPlainTextEdit::blockCountChanged, this, [this](int) {
        if (!usesStructuredMode())
            return;
        updateStructuredMargins();
        if (structuredGutter_)
            structuredGutter_->update();
    });
    connect(this, &QPlainTextEdit::updateRequest, this, [this](const QRect &rect, int dy) {
        if (!usesStructuredMode())
            return;
        if (structuredGutter_) {
            if (dy != 0)
                structuredGutter_->scroll(0, dy);
            else
                structuredGutter_->update(0, rect.y(), structuredGutter_->width(), rect.height());
        }
        if (rect.contains(viewport()->rect()))
            updateStructuredMargins();
    });
    connect(this, &QPlainTextEdit::cursorPositionChanged, this, [this] {
        if (!usesStructuredMode())
            return;
        updateStructuredMatchSelections();
        if (structuredGutter_)
            structuredGutter_->update();
    });
    connect(document(), &QTextDocument::contentsChange, this,
            [this](int pos, int removed, int added) {
                if (!usesStructuredMode() || updatingVisibility_ || (!removed && !added))
                    return;
                const int before = structuredCollapsed_.size();
                structuredCollapsed_.erase(
                    std::remove_if(structuredCollapsed_.begin(), structuredCollapsed_.end(),
                                   [pos, removed, added](const CollapsedRange &r) {
                                       return !r.first.isValid() || !r.last.isValid() ||
                                              (pos <= r.last.position() + r.last.length() &&
                                               pos + std::max(removed, added) >= r.first.position());
                                   }),
                    structuredCollapsed_.end());
                if (before != structuredCollapsed_.size() || !structuredCollapsed_.isEmpty())
                    QTimer::singleShot(0, this, [this] { applyStructuredFolds(); });
                scheduleStructuredFoldRecompute(220);
            });

    quesail::ui::bindThemeRefresh(this, [this] { refreshStructuredTheme(); });
    setJsonFeaturesEnabled(false); if (structuredHighlighter_) structuredHighlighter_->setCodeFormat(StructuredCodeFormat::Plain);
}

StructuredCodeEdit::~StructuredCodeEdit() = default;

bool StructuredCodeEdit::usesStructuredMode() const {
    return format_ != StructuredCodeFormat::Plain && format_ != StructuredCodeFormat::Json;
}

void StructuredCodeEdit::setFormat(StructuredCodeFormat format) {
    if (format_ == format && (format == StructuredCodeFormat::Json) == jsonFeaturesEnabled())
        return;
    unfoldAll();
    format_ = format;

    if (format_ == StructuredCodeFormat::Json) {
        if (structuredHighlighter_)
            structuredHighlighter_->setCodeFormat(StructuredCodeFormat::Plain);
        if (structuredGutter_)
            structuredGutter_->hide();
        structuredFolds_.clear();
        structuredCollapsedEnds_.clear();
        setJsonFeaturesEnabled(true);
        return;
    }

    setJsonFeaturesEnabled(false);

    if (format_ == StructuredCodeFormat::Plain) {
        if (structuredHighlighter_) structuredHighlighter_->setCodeFormat(StructuredCodeFormat::Plain);
        if (structuredGutter_) structuredGutter_->hide();
        structuredFolds_.clear(); structuredCollapsedEnds_.clear();
        QList<QTextEdit::ExtraSelection> extras; appendSearchHighlightSelections(extras); setExtraSelections(extras);
        viewport()->update(); return;
    }

    if (structuredHighlighter_)
        structuredHighlighter_->setCodeFormat(format_);
    if (structuredGutter_) {
        structuredGutter_->show();
        structuredGutter_->raise();
    }
    if (toPlainText().size() <= kMaxSyncFoldBytes)
        recomputeStructuredFoldRanges();
    else
        scheduleStructuredFoldRecompute(0);
    updateStructuredMargins();
    updateStructuredMatchSelections();
    if (structuredGutter_)
        structuredGutter_->update();
    viewport()->update();
}

void StructuredCodeEdit::setPlainText(const QString &text) {
    unfoldAll();
    JsonCodeEdit::setPlainText(text);
    if (usesStructuredMode()) {
        if (text.size() <= kMaxSyncFoldBytes)
            recomputeStructuredFoldRanges();
        else
            scheduleStructuredFoldRecompute(0);
        updateStructuredMargins();
        updateStructuredMatchSelections();
    }
}

bool StructuredCodeEdit::formatContent(QString *error) {
    if (format_ == StructuredCodeFormat::Json)
        return formatJson(error);
    if (format_ == StructuredCodeFormat::Plain)
        return true;
    QString formatted;
    if (!formatStructuredText(toPlainText(), format_, &formatted, error))
        return false;
    unfoldAll();
    if (isReadOnly()) {
        setPlainText(formatted);
    } else {
        QTextCursor cursor = textCursor();
        cursor.beginEditBlock();
        cursor.select(QTextCursor::Document);
        cursor.insertText(formatted);
        cursor.endEditBlock();
        cursor.movePosition(QTextCursor::Start);
        setTextCursor(cursor);
    }
    if (usesStructuredMode() && formatted.size() <= kMaxSyncFoldBytes)
        recomputeStructuredFoldRanges();
    return true;
}

bool StructuredCodeEdit::minifyContent(QString *error) {
    if (format_ == StructuredCodeFormat::Json)
        return minifyJson(error);
    QString compact;
    if (!minifyStructuredText(toPlainText(), format_, &compact, error))
        return false;
    unfoldAll();
    if (isReadOnly()) {
        setPlainText(compact);
    } else {
        QTextCursor cursor = textCursor();
        cursor.beginEditBlock();
        cursor.select(QTextCursor::Document);
        cursor.insertText(compact);
        cursor.endEditBlock();
        cursor.movePosition(QTextCursor::Start);
        setTextCursor(cursor);
    }
    if (usesStructuredMode())
        recomputeStructuredFoldRanges();
    return true;
}

bool StructuredCodeEdit::isValidContent(QString *error) const {
    if (format_ == StructuredCodeFormat::Json)
        return isValidJson(error);
    if (format_ == StructuredCodeFormat::Xml)
        return formatXmlInternal(toPlainText(), nullptr, error);
    return !toPlainText().trimmed().isEmpty();
}

bool StructuredCodeEdit::supportsMinify() const {
    return format_ == StructuredCodeFormat::Json || format_ == StructuredCodeFormat::Xml;
}

int StructuredCodeEdit::structuredFoldStartForCursor() const {
    const int curLine = textCursor().blockNumber();
    if (structuredFolds_.contains(curLine))
        return curLine;
    int bestStart = -1;
    for (auto it = structuredFolds_.cbegin(); it != structuredFolds_.cend(); ++it) {
        if (it.key() <= curLine && it.value() >= curLine && it.key() > bestStart)
            bestStart = it.key();
    }
    return bestStart;
}

void StructuredCodeEdit::foldCurrentBlock() {
    if (format_ == StructuredCodeFormat::Json) {
        JsonCodeEdit::foldCurrentBlock();
        return;
    }
    if (!usesStructuredMode())
        return;
    if (structuredFolds_.isEmpty())
        recomputeStructuredFoldRanges();
    const int startLine = structuredFoldStartForCursor();
    if (startLine >= 0)
        toggleFoldAtLine(startLine);
}

void StructuredCodeEdit::foldAll() {
    if (format_ == StructuredCodeFormat::Json) {
        JsonCodeEdit::foldAll();
        return;
    }
    if (!usesStructuredMode())
        return;
    if (structuredFolds_.isEmpty())
        recomputeStructuredFoldRanges();
    if (structuredFolds_.isEmpty())
        return;

    QVector<CollapsedRange> topLevel;
    int coveredUntil = -1;
    for (auto it = structuredFolds_.cbegin(); it != structuredFolds_.cend(); ++it) {
        if (it.key() <= coveredUntil)
            continue;
        const QTextBlock first = document()->findBlockByNumber(it.key());
        const QTextBlock last = document()->findBlockByNumber(it.value());
        if (first.isValid() && last.isValid() && first.blockNumber() < last.blockNumber()) {
            topLevel.push_back({first, last});
            coveredUntil = it.value();
        }
    }
    structuredCollapsed_ = std::move(topLevel);
    applyStructuredFolds();
}

void StructuredCodeEdit::unfoldAll() {
    if (format_ == StructuredCodeFormat::Json) {
        JsonCodeEdit::unfoldAll();
        return;
    }
    if (structuredCollapsed_.isEmpty())
        return;
    structuredCollapsed_.clear();
    applyStructuredFolds();
}

bool StructuredCodeEdit::toggleFoldAtLine(int line) {
    if (format_ == StructuredCodeFormat::Json)
        return JsonCodeEdit::toggleFoldAtLine(line);
    if (!usesStructuredMode() || !structuredFolds_.contains(line))
        return false;
    const int endLine = structuredFolds_.value(line);
    if (endLine <= line)
        return false;
    const QTextBlock first = document()->findBlockByNumber(line);
    const QTextBlock last = document()->findBlockByNumber(endLine);
    if (!first.isValid() || !last.isValid())
        return false;

    for (int i = 0; i < structuredCollapsed_.size(); ++i) {
        if (structuredCollapsed_.at(i).first.blockNumber() == line) {
            structuredCollapsed_.removeAt(i);
            applyStructuredFolds();
            return true;
        }
    }
    structuredCollapsed_.push_back({first, last});
    applyStructuredFolds();
    return true;
}

int StructuredCodeEdit::foldableBlockCount() const {
    if (format_ == StructuredCodeFormat::Json)
        return JsonCodeEdit::foldableBlockCount();
    return usesStructuredMode() ? structuredFolds_.size() : 0;
}

int StructuredCodeEdit::collapsedBlockCount() const {
    if (format_ == StructuredCodeFormat::Json)
        return JsonCodeEdit::collapsedBlockCount();
    return usesStructuredMode() ? structuredCollapsed_.size() : 0;
}

int StructuredCodeEdit::structuredGutterWidth() const {
    int digits = 2;
    int maxLines = std::max(1, blockCount());
    while (maxLines >= 100) {
        maxLines /= 10;
        ++digits;
    }
    const int textW = fontMetrics().horizontalAdvance(QLatin1Char('9')) * digits;
    return 10 + textW + (usesStructuredMode() ? kFoldChevronWidth + 4 : 6);
}

void StructuredCodeEdit::refreshStructuredTheme() {
    JsonCodeEdit::refreshTheme();
    if (structuredHighlighter_ && usesStructuredMode())
        structuredHighlighter_->rehighlight();
    if (usesStructuredMode())
        updateStructuredMatchSelections();
    if (structuredGutter_)
        structuredGutter_->update();
}

void StructuredCodeEdit::changeEvent(QEvent *event) {
    JsonCodeEdit::changeEvent(event);
    if (usesStructuredMode() && event &&
        (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange ||
         event->type() == QEvent::FontChange)) {
        updateStructuredMargins();
        if (structuredGutter_)
            structuredGutter_->update();
        if (event->type() == QEvent::PaletteChange && structuredHighlighter_)
            structuredHighlighter_->rehighlight();
    }
}

void StructuredCodeEdit::resizeEvent(QResizeEvent *event) {
    JsonCodeEdit::resizeEvent(event);
    if (usesStructuredMode() && structuredGutter_) {
        const QRect cr = contentsRect();
        structuredGutter_->setGeometry(cr.left(), cr.top(), structuredGutterWidth(), cr.height());
        structuredGutter_->raise();
    }
}

void StructuredCodeEdit::paintEvent(QPaintEvent *event) {
    JsonCodeEdit::paintEvent(event);
    if (!usesStructuredMode() || structuredCollapsedEnds_.isEmpty())
        return;

    const auto spec = quesail::activeThemeSpec();
    const auto &ed = spec.editor;
    QPainter painter(viewport());
    painter.setRenderHint(QPainter::Antialiasing, true);

    const QColor badgeBg = tokenColor(ed.foldBadgeBg, spec.colors.bgSelected);
    const QColor badgeFg = tokenColor(ed.foldBadgeFg, spec.colors.textSecondary);
    const QFont badgeFont = quesail::ui::adjustedFont(font(), -1.5, 8.0);
    painter.setFont(badgeFont);
    const QFontMetrics fm(badgeFont);

    QTextBlock block = firstVisibleBlock();
    const qreal topBound = event->rect().top();
    const qreal bottomBound = event->rect().bottom();
    const int contentBottom = viewport()->height();

    while (block.isValid()) {
        if (!block.isVisible()) {
            block = block.next();
            continue;
        }
        const QRectF geom = blockBoundingGeometry(block).translated(contentOffset());
        if (geom.top() > bottomBound || geom.top() > contentBottom)
            break;
        if (geom.bottom() >= topBound && structuredCollapsedEnds_.contains(block.blockNumber())) {
            const int endLine = structuredCollapsedEnds_.value(block.blockNumber());
            const int hiddenLines = std::max(1, endLine - block.blockNumber());
            const QString badgeText =
                quesail::trText(QStringLiteral("… %1 行")).arg(hiddenLines);
            const QTextLayout *layout = block.layout();
            qreal textRight = geom.left() + 8.0;
            if (layout && layout->lineCount() > 0)
                textRight = geom.left() + layout->lineAt(0).naturalTextWidth() + 10.0;
            const int w = fm.horizontalAdvance(badgeText) + 12;
            const int h = std::max(14, fm.height() + 2);
            const QRectF pillRect(std::max(textRight, geom.left() + 12.0),
                                  geom.top() + (geom.height() - h) * 0.5,
                                  w, h);
            if (pillRect.right() <= viewport()->width() - 4) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(badgeBg);
                painter.drawRoundedRect(pillRect, 4.0, 4.0);
                painter.setPen(badgeFg);
                painter.drawText(pillRect, Qt::AlignCenter, badgeText);
            }
        }
        block = block.next();
    }
}

void StructuredCodeEdit::mouseDoubleClickEvent(QMouseEvent *event) {
    if (usesStructuredMode() && event && event->button() == Qt::LeftButton) {
        const QTextBlock block = structuredBlockAtViewportY(event->pos().y());
        if (block.isValid() && structuredCollapsedEnds_.contains(block.blockNumber())) {
            toggleFoldAtLine(block.blockNumber());
            event->accept();
            return;
        }
    }
    JsonCodeEdit::mouseDoubleClickEvent(event);
}

void StructuredCodeEdit::contextMenuEvent(QContextMenuEvent *event) {
    if (!usesStructuredMode()) {
        JsonCodeEdit::contextMenuEvent(event);
        return;
    }
    QMenu *menu = createStandardContextMenu();
    if (!menu)
        return;
    menu->addSeparator();
    const QString fmtLabel = structuredCodeFormatLabel(format_);
    QAction *fmtAct = menu->addAction(
        quesail::trText(QStringLiteral("格式化 %1")).arg(fmtLabel));
    connect(fmtAct, &QAction::triggered, this, [this] { formatContent(); });
    if (supportsMinify()) {
        QAction *minAct = menu->addAction(
            quesail::trText(QStringLiteral("压缩 %1")).arg(fmtLabel));
        connect(minAct, &QAction::triggered, this, [this] { minifyContent(); });
    }
    if (!structuredFolds_.isEmpty()) {
        menu->addSeparator();
        QAction *foldCurAct = menu->addAction(quesail::trText(QStringLiteral("折叠当前块")));
        connect(foldCurAct, &QAction::triggered, this, &StructuredCodeEdit::foldCurrentBlock);
        QAction *foldAllAct = menu->addAction(quesail::trText(QStringLiteral("折叠全部")));
        connect(foldAllAct, &QAction::triggered, this, &StructuredCodeEdit::foldAll);
        QAction *unfoldAllAct = menu->addAction(quesail::trText(QStringLiteral("展开全部")));
        connect(unfoldAllAct, &QAction::triggered, this, &StructuredCodeEdit::unfoldAll);
    }
    menu->exec(event->globalPos());
    menu->deleteLater();
}

void StructuredCodeEdit::updateStructuredMargins() {
    if (!usesStructuredMode())
        return;
    setViewportMargins(structuredGutterWidth(), 0, 0, 0);
    if (structuredGutter_) {
        const QRect cr = contentsRect();
        structuredGutter_->setGeometry(cr.left(), cr.top(), structuredGutterWidth(), cr.height());
        structuredGutter_->raise();
    }
}

void StructuredCodeEdit::scheduleStructuredFoldRecompute(int delayMs) {
    if (!usesStructuredMode()) {
        structuredFoldTimer_.stop();
        return;
    }
    structuredFoldTimer_.start(std::max(0, delayMs));
}

void StructuredCodeEdit::recomputeStructuredFoldRanges() {
    if (!usesStructuredMode()) {
        structuredFolds_.clear();
        structuredCollapsed_.clear();
        structuredCollapsedEnds_.clear();
        if (structuredGutter_)
            structuredGutter_->update();
        return;
    }
    structuredFolds_ = computeStructuredFoldRanges(toPlainText(), format_);
    structuredCollapsed_.erase(
        std::remove_if(structuredCollapsed_.begin(), structuredCollapsed_.end(),
                       [this](const CollapsedRange &r) {
                           return !r.first.isValid() || !r.last.isValid() ||
                                  structuredFolds_.value(r.first.blockNumber(), -1) != r.last.blockNumber();
                       }),
        structuredCollapsed_.end());
    applyStructuredFolds();
}

void StructuredCodeEdit::applyStructuredFolds() {
    const QScopedValueRollback<bool> guard(updatingVisibility_, true);
    structuredCollapsedEnds_.clear();
    for (const CollapsedRange &r : std::as_const(structuredCollapsed_)) {
        if (r.first.isValid() && r.last.isValid() && r.first.blockNumber() < r.last.blockNumber())
            structuredCollapsedEnds_.insert(r.first.blockNumber(), r.last.blockNumber());
    }

    QVector<QPair<int, int>> ranges;
    ranges.reserve(structuredCollapsedEnds_.size());
    for (auto it = structuredCollapsedEnds_.cbegin(); it != structuredCollapsedEnds_.cend(); ++it)
        ranges.push_back({it.key(), it.value()});

    const int curLine = textCursor().blockNumber();
    QTextBlock block = document()->begin();
    bool anyChange = false;
    while (block.isValid()) {
        const int ln = block.blockNumber();
        bool shouldHide = false;
        for (const auto &rng : std::as_const(ranges)) {
            if (ln > rng.first && ln <= rng.second) {
                shouldHide = true;
                break;
            }
        }
        if (block.isVisible() == shouldHide) {
            block.setVisible(!shouldHide);
            anyChange = true;
        }
        block = block.next();
    }

    for (const auto &rng : std::as_const(ranges)) {
        if (curLine > rng.first && curLine <= rng.second) {
            const QTextBlock target = document()->findBlockByNumber(rng.first);
            if (target.isValid()) {
                QTextCursor c(target);
                setTextCursor(c);
            }
            break;
        }
    }

    if (anyChange) {
        document()->markContentsDirty(0, std::max(1, document()->characterCount()));
        if (auto *layout = document()->documentLayout())
            layout->update();
    }
    if (structuredGutter_)
        structuredGutter_->update();
    viewport()->update();
}

void StructuredCodeEdit::updateStructuredMatchSelections() {
    if (!usesStructuredMode()) return;
    QList<QTextEdit::ExtraSelection> extras;
    if (format_ == StructuredCodeFormat::Xml) {
        const QString text = toPlainText();
        if (text.size() <= kMaxFoldScanBytes) {
            const auto matched = findMatchingXmlTagPair(text, textCursor().position());
            if (matched.openRange.first >= 0 && matched.closeRange.first >= 0) {
                const auto spec = quesail::activeThemeSpec();
                const QColor pairBg = tokenColor(spec.editor.pairBg, spec.colors.bgSelected);
                for (const auto &range : {matched.openRange, matched.closeRange}) {
                    QTextEdit::ExtraSelection sel; sel.format.setBackground(pairBg);
                    QTextCursor c(document()); c.setPosition(range.first); c.setPosition(range.second, QTextCursor::KeepAnchor);
                    sel.cursor = c; extras.push_back(sel);
                }
            }
        }
    }
    appendSearchHighlightSelections(extras);
    setExtraSelections(extras);
}

QTextBlock StructuredCodeEdit::structuredBlockAtViewportY(int y) const {
    QTextBlock block = firstVisibleBlock();
    while (block.isValid()) {
        if (block.isVisible()) {
            const QRectF geom = blockBoundingGeometry(block).translated(contentOffset());
            if (y >= geom.top() && y <= geom.bottom())
                return block;
            if (geom.top() > y)
                break;
        }
        block = block.next();
    }
    return {};
}

bool StructuredCodeEdit::handleStructuredGutterPress(QMouseEvent *event) {
    if (!usesStructuredMode() || !event || event->button() != Qt::LeftButton)
        return false;
    const QTextBlock block = structuredBlockAtViewportY(event->pos().y());
    if (!block.isValid())
        return false;
    const int ln = block.blockNumber();
    if (structuredFolds_.contains(ln) &&
        event->pos().x() >= structuredGutter_->width() - kFoldChevronWidth - 4) {
        return toggleFoldAtLine(ln);
    }
    return false;
}

void StructuredCodeEdit::paintStructuredGutter(QPaintEvent *event) {
    const auto spec = quesail::activeThemeSpec();
    const auto &ed = spec.editor;
    QPainter painter(structuredGutter_);
    const QColor gutterBg = tokenColor(ed.gutterBg, spec.colors.bgPanelHeader);
    const QColor gutterBorder(spec.colors.borderSubtle);
    const QColor textColor = tokenColor(ed.gutterText, spec.colors.textMuted);
    const QColor activeLineColor = tokenColor(ed.foreground, spec.colors.textPrimary);
    const QColor markerColor = tokenColor(ed.gutterMarker, spec.colors.accent);

    painter.fillRect(event->rect(), gutterBg);
    painter.setPen(gutterBorder);
    painter.drawLine(structuredGutter_->width() - 1, event->rect().top(),
                     structuredGutter_->width() - 1, event->rect().bottom());

    painter.setFont(font());
    const int currentLine = textCursor().blockNumber();
    const int foldReserve = usesStructuredMode() ? kFoldChevronWidth : 4;
    QTextBlock block = firstVisibleBlock();

    while (block.isValid()) {
        if (!block.isVisible()) {
            block = block.next();
            continue;
        }
        const QRectF geom = blockBoundingGeometry(block).translated(contentOffset());
        const int top = qRound(geom.top());
        const int height = qRound(geom.height());
        if (top > event->rect().bottom())
            break;
        if (top + height >= event->rect().top()) {
            const int ln = block.blockNumber();
            painter.setPen(ln == currentLine ? activeLineColor : textColor);
            painter.drawText(2, top, structuredGutter_->width() - foldReserve - 4, height,
                             Qt::AlignRight | Qt::AlignVCenter, QString::number(ln + 1));

            if (usesStructuredMode() && structuredFolds_.contains(ln)) {
                const bool folded = structuredCollapsedEnds_.contains(ln);
                const QPointF center(structuredGutter_->width() - foldReserve * 0.5 - 1.0,
                                     top + height * 0.5);
                painter.setRenderHint(QPainter::Antialiasing, true);
                painter.setPen(QPen(folded ? markerColor : textColor, 1.5, Qt::SolidLine,
                                    Qt::RoundCap, Qt::RoundJoin));
                painter.setBrush(Qt::NoBrush);
                QPolygonF chevron;
                if (folded) {
                    chevron << QPointF(center.x() - 2.2, center.y() - 3.8)
                            << QPointF(center.x() + 2.4, center.y())
                            << QPointF(center.x() - 2.2, center.y() + 3.8);
                } else {
                    chevron << QPointF(center.x() - 3.8, center.y() - 2.0)
                            << QPointF(center.x(), center.y() + 2.4)
                            << QPointF(center.x() + 3.8, center.y() - 2.0);
                }
                painter.drawPolyline(chevron);
            }
        }
        block = block.next();
    }
}

StructuredCodeViewerWidget::StructuredCodeViewerWidget(QWidget *parent) : QWidget(parent) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);

    toolbar_ = new QWidget(this);
    auto *bar = new QHBoxLayout(toolbar_);
    bar->setContentsMargins(0, 0, 0, 0);
    bar->setSpacing(4);

    formatSelect_ = new Select(toolbar_);
    formatSelect_->setObjectName(QStringLiteral("structuredViewerFormat"));
    formatSelect_->addItem(QStringLiteral("纯文本"), int(StructuredCodeFormat::Plain));
    formatSelect_->addItem(QStringLiteral("JSON"), int(StructuredCodeFormat::Json));
    formatSelect_->addItem(QStringLiteral("XML"), int(StructuredCodeFormat::Xml));
    formatSelect_->addItem(QStringLiteral("YAML"), int(StructuredCodeFormat::Yaml));
    formatSelect_->addItem(QStringLiteral("TOML"), int(StructuredCodeFormat::Toml));
    formatSelect_->addItem(QStringLiteral("Properties"), int(StructuredCodeFormat::Properties));
    formatSelect_->hide();

    formatBtn_ = new Button(QStringLiteral("格式化"), QStringLiteral("structuredViewerFormatBtn"),
                            QuickActionIcon::Format, toolbar_);
    minifyBtn_ = new Button(QStringLiteral("压缩"), QStringLiteral("structuredViewerMinify"),
                            QuickActionIcon::Indent, toolbar_);
    foldAllBtn_ = new Button(QStringLiteral("折叠全部"), QStringLiteral("structuredViewerFoldAll"),
                             QuickActionIcon::Fold, toolbar_);
    unfoldAllBtn_ = new Button(QStringLiteral("展开全部"), QStringLiteral("structuredViewerUnfoldAll"),
                               QuickActionIcon::Unfold, toolbar_);
    wrapBtn_ = new Button(QStringLiteral("自动换行"), QStringLiteral("structuredViewerWrap"),
                          QuickActionIcon::Outdent, toolbar_);
    wrapBtn_->setCheckable(true);
    findBtn_ = new Button(QStringLiteral("查找"), QStringLiteral("structuredViewerFind"),
                          QuickActionIcon::Search, toolbar_);
    copyBtn_ = new Button(QStringLiteral("复制"), QStringLiteral("structuredViewerCopy"),
                          QuickActionIcon::Copy, toolbar_);

    statusLabel_ = new QLabel(toolbar_);
    statusLabel_->setObjectName(QStringLiteral("structuredViewerStatus"));
    statusLabel_->setTextFormat(Qt::PlainText);

    bar->addWidget(formatSelect_);
    bar->addWidget(formatBtn_);
    bar->addWidget(minifyBtn_);
    bar->addWidget(foldAllBtn_);
    bar->addWidget(unfoldAllBtn_);
    bar->addWidget(wrapBtn_);
    bar->addWidget(findBtn_);
    bar->addWidget(copyBtn_);
    bar->addStretch(1);
    bar->addWidget(statusLabel_);
    root->addWidget(toolbar_);

    findBar_ = new QWidget(this);
    findBar_->setVisible(false);
    auto *findLayout = new QHBoxLayout(findBar_);
    findLayout->setContentsMargins(0, 0, 0, 0);
    findLayout->setSpacing(4);
    findInput_ = new TextInput(findBar_);
    findInput_->setObjectName(QStringLiteral("structuredViewerFindInput"));
    findInput_->setPlaceholderText(QStringLiteral("查找内容"));
    findPrevBtn_ = new Button(QStringLiteral("上一个"), QStringLiteral("structuredViewerFindPrev"),
                              QuickActionIcon::Previous, findBar_);
    findNextBtn_ = new Button(QStringLiteral("下一个"), QStringLiteral("structuredViewerFindNext"),
                              QuickActionIcon::Next, findBar_);
    findCloseBtn_ = new Button(QStringLiteral("关闭"), QStringLiteral("structuredViewerFindClose"),
                               QuickActionIcon::Close, findBar_);
    findLayout->addWidget(findInput_, 1);
    findLayout->addWidget(findPrevBtn_);
    findLayout->addWidget(findNextBtn_);
    findLayout->addWidget(findCloseBtn_);
    root->addWidget(findBar_);

    editor_ = new StructuredCodeEdit(this);
    editor_->setLineWrapMode(QPlainTextEdit::NoWrap);
    root->addWidget(editor_, 1);

    connect(formatSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx < 0)
            return;
        const auto fmt = static_cast<StructuredCodeFormat>(formatSelect_->itemData(idx).toInt());
        editor_->setFormat(fmt);
        syncToolbarButtons();
        emit formatChanged(fmt);
    });
    connect(formatBtn_, &QToolButton::clicked, this, [this] { runFormat(false); });
    connect(minifyBtn_, &QToolButton::clicked, this, [this] { runFormat(true); });
    connect(foldAllBtn_, &QToolButton::clicked, editor_, &StructuredCodeEdit::foldAll);
    connect(unfoldAllBtn_, &QToolButton::clicked, editor_, &StructuredCodeEdit::unfoldAll);
    connect(wrapBtn_, &QToolButton::toggled, this, [this](bool checked) {
        editor_->setLineWrapMode(checked ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
    });
    connect(findBtn_, &QToolButton::clicked, this, &StructuredCodeViewerWidget::openFindBar);
    connect(copyBtn_, &QToolButton::clicked, this, [this] {
        QApplication::clipboard()->setText(editor_->toPlainText());
        updateStatus(quesail::trText(QStringLiteral("已复制内容")));
    });
    connect(findNextBtn_, &QToolButton::clicked, this, [this] { findMatch(false); });
    connect(findPrevBtn_, &QToolButton::clicked, this, [this] { findMatch(true); });
    connect(findInput_, &QLineEdit::textChanged, this, [this](const QString &q) {
        const int n = editor_->setSearchHighlight(q, -1);
        updateStatus(q.isEmpty() ? QString{} : n > 0 ? quesail::trText(QStringLiteral("%1 项")).arg(n) : quesail::trText(QStringLiteral("未找到匹配项")), !q.isEmpty() && n == 0);
    });
    connect(findInput_, &QLineEdit::returnPressed, this, [this] { findMatch(false); });
    connect(findCloseBtn_, &QToolButton::clicked, this, [this] { findBar_->hide(); editor_->setSearchHighlight({}, -1); updateStatus(QString{}); });

    auto *findShortcut = new QShortcut(QKeySequence::Find, this);
    findShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(findShortcut, &QShortcut::activated, this, &StructuredCodeViewerWidget::openFindBar);

    syncToolbarButtons();
}

void StructuredCodeViewerWidget::setFormat(StructuredCodeFormat format) {
    editor_->setFormat(format);
    const int idx = formatSelect_->findData(int(format));
    if (idx >= 0 && formatSelect_->currentIndex() != idx) {
        const QSignalBlocker block(formatSelect_);
        formatSelect_->setCurrentIndex(idx);
    }
    syncToolbarButtons();
}

StructuredCodeFormat StructuredCodeViewerWidget::format() const {
    return editor_->format();
}

void StructuredCodeViewerWidget::setFormatSelectorVisible(bool visible) {
    formatSelect_->setVisible(visible);
}

void StructuredCodeViewerWidget::setPlainText(const QString &text) { statusLabel_->clear(); editor_->setPlainText(text); editor_->setSearchHighlight(findBar_->isVisible() ? findInput_->text() : QString{}, -1); }

QString StructuredCodeViewerWidget::toPlainText() const {
    return editor_->toPlainText();
}

void StructuredCodeViewerWidget::setReadOnly(bool readOnly) {
    editor_->setReadOnly(readOnly);
}

bool StructuredCodeViewerWidget::isReadOnly() const {
    return editor_->isReadOnly();
}

void StructuredCodeViewerWidget::setToolbarVisible(bool visible) {
    toolbar_->setVisible(visible);
}

void StructuredCodeViewerWidget::setEditorObjectName(const QString &objectName) {
    editor_->setObjectName(objectName);
}

void StructuredCodeViewerWidget::openFindBar() { findBar_->show(); findInput_->setFocus(); findInput_->selectAll(); if (!findInput_->text().isEmpty()) editor_->setSearchHighlight(findInput_->text(), -1); }

void StructuredCodeViewerWidget::syncToolbarButtons() {
    const bool structured = editor_->format() != StructuredCodeFormat::Plain;
    formatBtn_->setEnabled(structured);
    minifyBtn_->setEnabled(editor_->supportsMinify());
    foldAllBtn_->setEnabled(structured);
    unfoldAllBtn_->setEnabled(structured);
}

void StructuredCodeViewerWidget::runFormat(bool compact) {
    QString err;
    const bool ok = compact ? editor_->minifyContent(&err) : editor_->formatContent(&err);
    if (!ok) {
        updateStatus(err, true);
        return;
    }
    const QString label = structuredCodeFormatLabel(editor_->format());
    updateStatus(compact ? quesail::trText(QStringLiteral("已压缩 %1")).arg(label)
                         : quesail::trText(QStringLiteral("已格式化 %1")).arg(label));
}

void StructuredCodeViewerWidget::findMatch(bool backward) {
    const QString query = findInput_->text();
    if (query.isEmpty()) { editor_->setSearchHighlight({}, -1); updateStatus(QString{}); return; }
    const QTextDocument::FindFlags flags = backward ? QTextDocument::FindBackward : QTextDocument::FindFlags{};
    bool found = editor_->find(query, flags);
    if (!found) { QTextCursor wrap = editor_->textCursor(); wrap.movePosition(backward ? QTextCursor::End : QTextCursor::Start); editor_->setTextCursor(wrap); found = editor_->find(query, flags); }
    const int n = editor_->setSearchHighlight(query, found ? editor_->textCursor().selectionStart() : -1);
    updateStatus(found ? (n > 0 ? quesail::trText(QStringLiteral("%1 项")).arg(n) : QString{}) : quesail::trText(QStringLiteral("未找到匹配项")), !found);
}

void StructuredCodeViewerWidget::updateStatus(const QString &text, bool isError) {
    statusLabel_->setProperty("sqlSeverity", isError ? QStringLiteral("error") : QString{});
    statusLabel_->setText(text);
    if (statusLabel_->style()) {
        statusLabel_->style()->unpolish(statusLabel_);
        statusLabel_->style()->polish(statusLabel_);
    }
}

} // namespace quesail::ui
