#include "quesail/er_svg_export.hpp"
#include "quesail/i18n.hpp"

#include <QHash>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QXmlStreamWriter>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail::er {
namespace {

struct SvgPalette {
    const char *bg;
    const char *groupBg;
    const char *groupStroke;
    const char *groupTitle;
    const char *cardBg;
    const char *cardStroke;
    const char *headerBg;
    const char *viewHeaderBg;
    const char *headerText;
    const char *textPrimary;
    const char *textSecondary;
    const char *textMuted;
    const char *pkBg;
    const char *pkFg;
    const char *fkBg;
    const char *fkFg;
    const char *edgeColor;
    const char *chenEntityBg;
    const char *chenEntityStroke;
    const char *chenAttrBg;
    const char *chenAttrStroke;
    const char *chenRelBg;
    const char *chenRelStroke;
};

SvgPalette paletteForTheme(bool dark) {
    if (dark) {
        return {
            "#0f172a", "#162033", "#334155", "#cbd5e1",
            "#1e293b", "#475569", "#1d3b5f", "#2e264d",
            "#93c5fd", "#e2e8f0", "#cbd5e1", "#94a3b8",
            "#422006", "#fde047", "#1e3a5f", "#93c5fd",
            "#94a3b8",
            "#1d3b5f", "#60a5fa",
            "#1e293b", "#64748b",
            "#422006", "#fbbf24"
        };
    }
    return {
        "#f8fafc", "#eef4f8", "#cbd5e1", "#334155",
        "#ffffff", "#94a3b8", "#e6f1f3", "#eeebf5",
        "#0e8790", "#1e293b", "#475569", "#64748b",
        "#fef3c7", "#92400e", "#dbeafe", "#1d4ed8",
        "#475569",
        "#dbeafe", "#1d4ed8",
        "#ffffff", "#64748b",
        "#fef3c7", "#b45309"
    };
}

QString xmlSafe(const QString &input) {
    QString out;
    out.reserve(input.size());
    for (const QChar ch : input) {
        const ushort code = ch.unicode();
        if (code == 0x9 || code == 0xA || code == 0xD || (code >= 0x20 && code <= 0xD7FF) ||
            (code >= 0xE000 && code <= 0xFFFD)) {
            out.append(ch);
        } else {
            out.append(QLatin1Char(' '));
        }
    }
    return out;
}

QString num(qreal value) {
    return QString::number(value, 'f', 1);
}

QString elideText(QString text, int maxChars) {
    text = xmlSafe(text).simplified();
    if (text.size() <= maxChars || maxChars <= 3)
        return text;
    return text.left(maxChars - 1) + QStringLiteral("…");
}

void writeSvgHeader(QXmlStreamWriter &xml, qreal width, qreal height, const SvgPalette &pal) {
    xml.setAutoFormatting(true);
    xml.setAutoFormattingIndent(2);
    xml.writeStartDocument(QStringLiteral("1.0"));
    xml.writeStartElement(QStringLiteral("svg"));
    xml.writeDefaultNamespace(QStringLiteral("http://www.w3.org/2000/svg"));
    xml.writeAttribute(QStringLiteral("version"), QStringLiteral("1.1"));
    xml.writeAttribute(QStringLiteral("width"), num(width));
    xml.writeAttribute(QStringLiteral("height"), num(height));
    xml.writeAttribute(QStringLiteral("viewBox"),
                       QStringLiteral("0 0 %1 %2").arg(num(width), num(height)));

    xml.writeStartElement(QStringLiteral("rect"));
    xml.writeAttribute(QStringLiteral("x"), QStringLiteral("0"));
    xml.writeAttribute(QStringLiteral("y"), QStringLiteral("0"));
    xml.writeAttribute(QStringLiteral("width"), num(width));
    xml.writeAttribute(QStringLiteral("height"), num(height));
    xml.writeAttribute(QStringLiteral("fill"), QString::fromLatin1(pal.bg));
    xml.writeEndElement();
}

void writeTextElement(QXmlStreamWriter &xml, qreal x, qreal y, const QString &text,
                      const char *fill, int fontSize, const char *fontWeight = nullptr,
                      const char *anchor = nullptr, bool underline = false) {
    xml.writeStartElement(QStringLiteral("text"));
    xml.writeAttribute(QStringLiteral("x"), num(x));
    xml.writeAttribute(QStringLiteral("y"), num(y));
    xml.writeAttribute(QStringLiteral("fill"), QString::fromLatin1(fill));
    xml.writeAttribute(QStringLiteral("font-family"),
                       QStringLiteral("PingFang SC, Segoe UI, Helvetica Neue, Arial, sans-serif"));
    xml.writeAttribute(QStringLiteral("font-size"), QString::number(fontSize));
    if (fontWeight)
        xml.writeAttribute(QStringLiteral("font-weight"), QString::fromLatin1(fontWeight));
    if (anchor)
        xml.writeAttribute(QStringLiteral("text-anchor"), QString::fromLatin1(anchor));
    if (underline)
        xml.writeAttribute(QStringLiteral("text-decoration"), QStringLiteral("underline"));
    xml.writeCharacters(xmlSafe(text));
    xml.writeEndElement();
}

QSet<QString> foreignKeyColumnSet(const TableDefinition &table) {
    QSet<QString> fkCols;
    for (const auto &obj : table.objects) {
        if (obj.kind == TableObjectKind::ForeignKey && obj.enabled) {
            for (const auto &col : obj.columns)
                fkCols.insert(col.toCaseFolded());
        }
    }
    return fkCols;
}

QVector<int> collectIncludedEntities(const Project &project, const Graph &graph, int maxEntities) {
    const int limit = std::clamp(maxEntities, 1, 5000);
    QVector<int> included;
    const QVector<int> source = activeDiagramEntities(project, graph);
    if (!source.isEmpty() || activeDiagram(project) != nullptr) {
        included.reserve(std::min<int>(int(source.size()), limit));
        for (int idx : source) {
            if (idx >= 0 && idx < int(project.entities.size()) && !project.entities[idx].removed) {
                included.push_back(idx);
                if (int(included.size()) >= limit)
                    break;
            }
        }
    } else {
        for (int i = 0; i < int(project.entities.size()); ++i) {
            if (!project.entities[i].removed) {
                included.push_back(i);
                if (int(included.size()) >= limit)
                    break;
            }
        }
    }
    return included;
}

QByteArray renderEmptySvg(const ErSvgOptions &options) {
    const SvgPalette pal = paletteForTheme(options.darkTheme);
    QByteArray bytes;
    QXmlStreamWriter xml(&bytes);
    writeSvgHeader(xml, 480, 200, pal);
    writeTextElement(xml, 240, 104, QStringLiteral("空 ER 模型"), pal.textMuted, 14, "600", "middle");
    xml.writeEndElement();
    xml.writeEndDocument();
    return bytes;
}

QByteArray renderCrowFootSvg(const Project &project, const Graph &graph,
                             const Arrangement &arrangement, const ErSvgOptions &options,
                             const QVector<int> &included) {
    const SvgPalette pal = paletteForTheme(options.darkTheme);
    const qreal pad = std::max(12, options.padding);

    constexpr qreal kHeaderH = 30.0;
    constexpr qreal kRowH = 22.0;
    constexpr qreal kBottomPad = 10.0;
    constexpr int kMaxShownCols = 48;
    constexpr qreal kMinCardW = 320.0;

    QSet<int> includedSet(included.cbegin(), included.cend());
    QHash<int, QRectF> boxes;
    boxes.reserve(included.size());

    // Start from per-canvas positions, arrangement boxes, or fallback grid.
    const bool conceptual = project.activeLayer == ModelLayer::Conceptual;
    const int fallbackCols = std::max(1, int(std::ceil(std::sqrt(double(included.size())))));
    for (int i = 0; i < int(included.size()); ++i) {
        const int idx = included[i];
        QRectF box;
        const std::optional<QPointF> perCanvasPos = canvasPosition(project, project.entities[idx].id);
        if (perCanvasPos.has_value()) {
            box = QRectF(*perCanvasPos, QSizeF(cardWidth, cardHeight));
        } else if (idx < int(arrangement.boxes.size()) && arrangement.boxes[idx].isValid()) {
            box = arrangement.boxes[idx];
        } else {
            const int col = i % fallbackCols;
            const int row = i / fallbackCols;
            box = QRectF(col * 460.0, row * 220.0, cardWidth, cardHeight);
        }
        const int totalCols = int(project.entities[idx].table.columns.size());
        const int shownCols = conceptual ? 1 : (std::min(totalCols, kMaxShownCols) + (totalCols > kMaxShownCols ? 1 : 0));
        const qreal wantedH = conceptual
            ? 82.0
            : std::max<qreal>(cardHeight, kHeaderH + std::max(1, shownCols) * kRowH + kBottomPad);
        const qreal wantedW = std::max(kMinCardW, box.width());
        boxes.insert(idx, QRectF(box.left(), box.top(), wantedW, wantedH));
    }

    // Resolve vertical overlaps per horizontal band so expanded cards never collide.
    QVector<int> order = included;
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        const auto &ba = boxes[a];
        const auto &bb = boxes[b];
        if (!qFuzzyCompare(ba.top(), bb.top()))
            return ba.top() < bb.top();
        return ba.left() < bb.left();
    });
    for (int i = 0; i < order.size(); ++i) {
        const int idx = order[i];
        QRectF &cur = boxes[idx];
        for (int j = 0; j < i; ++j) {
            const QRectF &prev = boxes[order[j]];
            const bool horizOverlap = cur.left() < prev.right() + 24.0 && prev.left() < cur.right() + 24.0;
            const bool vertOverlap = cur.top() < prev.bottom() + 28.0 && prev.top() < cur.bottom() + 28.0;
            if (horizOverlap && vertOverlap)
                cur.moveTop(prev.bottom() + 30.0);
        }
    }

    // Compute group bounds from expanded boxes.
    struct ComputedGroup {
        QString name;
        QRectF bounds;
    };
    QVector<ComputedGroup> groups;
    for (const auto &g : arrangement.groups) {
        QRectF groupRect;
        bool hasAny = false;
        for (int member : g.members) {
            if (!includedSet.contains(member))
                continue;
            const auto &r = boxes[member];
            groupRect = hasAny ? groupRect.united(r) : r;
            hasAny = true;
        }
        if (hasAny) {
            groups.push_back({g.name, groupRect.adjusted(-20.0, -34.0, 20.0, 20.0)});
        }
    }

    QRectF sceneBounds;
    bool hasBounds = false;
    for (int idx : included) {
        sceneBounds = hasBounds ? sceneBounds.united(boxes[idx]) : boxes[idx];
        hasBounds = true;
    }
    for (const auto &g : groups) {
        sceneBounds = hasBounds ? sceneBounds.united(g.bounds) : g.bounds;
        hasBounds = true;
    }

    const qreal dx = pad - sceneBounds.left();
    const qreal dy = pad - sceneBounds.top();
    const qreal totalW = std::max<qreal>(320.0, sceneBounds.width() + pad * 2.0);
    const qreal totalH = std::max<qreal>(200.0, sceneBounds.height() + pad * 2.0);

    for (auto it = boxes.begin(); it != boxes.end(); ++it)
        it.value().translate(dx, dy);
    for (auto &g : groups)
        g.bounds.translate(dx, dy);

    const auto portY = [&](int entityIdx, const QStringList &cols) -> qreal {
        const QRectF &box = boxes[entityIdx];
        const auto &columns = project.entities[entityIdx].table.columns;
        if (!cols.isEmpty()) {
            const int limit = std::min<int>(columns.size(), kMaxShownCols);
            for (int c = 0; c < limit; ++c) {
                if (columns[c].name.compare(cols.front(), Qt::CaseInsensitive) == 0)
                    return box.top() + kHeaderH + c * kRowH + kRowH * 0.5;
            }
        }
        return box.top() + kHeaderH * 0.5;
    };

    QByteArray bytes;
    QXmlStreamWriter xml(&bytes);
    writeSvgHeader(xml, totalW, totalH, pal);

    // 1. Group backdrops
    for (const auto &g : groups) {
        xml.writeStartElement(QStringLiteral("rect"));
        xml.writeAttribute(QStringLiteral("x"), num(g.bounds.left()));
        xml.writeAttribute(QStringLiteral("y"), num(g.bounds.top()));
        xml.writeAttribute(QStringLiteral("width"), num(g.bounds.width()));
        xml.writeAttribute(QStringLiteral("height"), num(g.bounds.height()));
        xml.writeAttribute(QStringLiteral("rx"), QStringLiteral("10"));
        xml.writeAttribute(QStringLiteral("ry"), QStringLiteral("10"));
        xml.writeAttribute(QStringLiteral("fill"), QString::fromLatin1(pal.groupBg));
        xml.writeAttribute(QStringLiteral("stroke"), QString::fromLatin1(pal.groupStroke));
        xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("1.2"));
        xml.writeAttribute(QStringLiteral("stroke-dasharray"), QStringLiteral("5 4"));
        xml.writeEndElement();

        writeTextElement(xml, g.bounds.left() + 14.0, g.bounds.top() + 21.0,
                         g.name, pal.groupTitle, 12, "600");
    }

    // 2. FK connector lines with Crow's-foot cardinality markers
    for (const auto &edge : graph.edges) {
        if (!includedSet.contains(edge.from) || !includedSet.contains(edge.to))
            continue;
        const auto &fromTable = project.entities[edge.from].table;
        if (edge.constraint < 0 || edge.constraint >= fromTable.objects.size())
            continue;
        const auto &fk = fromTable.objects[edge.constraint];

        const QRectF &fromBox = boxes[edge.from];
        const QRectF &toBox = boxes[edge.to];
        const qreal y1 = portY(edge.from, fk.columns);
        const qreal y2 = portY(edge.to, fk.referenceColumns);

        QString pathData;
        QPointF start, finish;
        qreal outDir = 1.0;
        qreal inDir = -1.0;

        if (edge.from == edge.to) {
            start = QPointF(fromBox.right(), y1);
            finish = QPointF(fromBox.right(), std::min(fromBox.bottom() - 10.0, y2 + 18.0));
            const qreal loopX = fromBox.right() + 42.0;
            pathData = QStringLiteral("M %1,%2 L %3,%2 L %3,%4 L %5,%4")
                           .arg(num(start.x()), num(start.y()), num(loopX), num(finish.y()), num(finish.x()));
            outDir = 1.0;
            inDir = 1.0;
        } else {
            const bool toIsRight = toBox.center().x() >= fromBox.center().x();
            outDir = toIsRight ? 1.0 : -1.0;
            inDir = toIsRight ? -1.0 : 1.0;
            start = QPointF(outDir > 0 ? fromBox.right() : fromBox.left(), y1);
            finish = QPointF(inDir > 0 ? toBox.right() : toBox.left(), y2);
            const qreal span = std::max(44.0, std::abs(finish.x() - start.x()) * 0.45);
            const QPointF c1(start.x() + outDir * span, start.y());
            const QPointF c2(finish.x() + inDir * span, finish.y());
            pathData = QStringLiteral("M %1,%2 C %3,%4 %5,%6 %7,%8")
                           .arg(num(start.x()), num(start.y()), num(c1.x()), num(c1.y()),
                                num(c2.x()), num(c2.y()), num(finish.x()), num(finish.y()));
        }

        bool fkNullable = false;
        for (int fc = 0; fc < int(fk.columns.size()); ++fc) {
            for (int tc = 0; tc < int(fromTable.columns.size()); ++tc) {
                if (fromTable.columns.at(tc).name.compare(fk.columns.at(fc), Qt::CaseInsensitive) == 0) {
                    if (fromTable.columns.at(tc).nullable)
                        fkNullable = true;
                    break;
                }
            }
        }
        const bool identifying = isIdentifyingForeignKey(fromTable, fk);
        const NotationMarkerSpec marker = resolveNotationMarkers(project.notation, edge.uniqueSource, fkNullable, identifying);

        xml.writeStartElement(QStringLiteral("path"));
        xml.writeAttribute(QStringLiteral("d"), pathData);
        xml.writeAttribute(QStringLiteral("fill"), QStringLiteral("none"));
        xml.writeAttribute(QStringLiteral("stroke"), QString::fromLatin1(pal.edgeColor));
        xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("1.5"));
        if (!fk.enabled || marker.dashed)
            xml.writeAttribute(QStringLiteral("stroke-dasharray"), QStringLiteral("5 4"));
        xml.writeEndElement();

        const auto writeLine = [&](qreal ax, qreal ay, qreal bx, qreal by) {
            xml.writeStartElement(QStringLiteral("line"));
            xml.writeAttribute(QStringLiteral("x1"), num(ax));
            xml.writeAttribute(QStringLiteral("y1"), num(ay));
            xml.writeAttribute(QStringLiteral("x2"), num(bx));
            xml.writeAttribute(QStringLiteral("y2"), num(by));
            xml.writeAttribute(QStringLiteral("stroke"), QString::fromLatin1(pal.edgeColor));
            xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("1.6"));
            xml.writeEndElement();
        };

        if (project.notation == NotationKind::Idef1x) {
            // IDEF1X: filled dot on child (source) side, optional diamond on parent side
            xml.writeStartElement(QStringLiteral("circle"));
            xml.writeAttribute(QStringLiteral("cx"), num(start.x() + outDir * 6.0));
            xml.writeAttribute(QStringLiteral("cy"), num(start.y()));
            xml.writeAttribute(QStringLiteral("r"), QStringLiteral("4.0"));
            xml.writeAttribute(QStringLiteral("fill"), QString::fromLatin1(pal.edgeColor));
            xml.writeEndElement();
            if (fkNullable) {
                const qreal dxPt = finish.x() + inDir * 8.0;
                const QString pts = QStringLiteral("%1,%2 %3,%4 %5,%6 %7,%8")
                    .arg(num(dxPt), num(finish.y() - 5.0),
                         num(dxPt + 5.0), num(finish.y()),
                         num(dxPt), num(finish.y() + 5.0),
                         num(dxPt - 5.0), num(finish.y()));
                xml.writeStartElement(QStringLiteral("polygon"));
                xml.writeAttribute(QStringLiteral("points"), pts);
                xml.writeAttribute(QStringLiteral("fill"), QString::fromLatin1(pal.cardBg));
                xml.writeAttribute(QStringLiteral("stroke"), QString::fromLatin1(pal.edgeColor));
                xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("1.4"));
                xml.writeEndElement();
            }
            writeTextElement(xml, start.x() + outDir * 14.0, start.y() - 7.0,
                             marker.sourceLabel, pal.textMuted, 10, "600",
                             outDir > 0 ? "start" : "end");
            writeTextElement(xml, finish.x() + inDir * 14.0, finish.y() - 7.0,
                             marker.targetLabel, pal.textMuted, 10, "600",
                             inDir > 0 ? "start" : "end");
        } else if (project.notation == NotationKind::Uml) {
            writeTextElement(xml, start.x() + outDir * 10.0, start.y() - 7.0,
                             marker.sourceLabel, pal.textMuted, 10, "600",
                             outDir > 0 ? "start" : "end");
            writeTextElement(xml, finish.x() + inDir * 10.0, finish.y() - 7.0,
                             marker.targetLabel, pal.textMuted, 10, "600",
                             inDir > 0 ? "start" : "end");
        } else {
            // Crow's Foot: parent bar + child crow's foot
            const qreal barX = finish.x() + inDir * 8.0;
            writeLine(barX, finish.y() - 6.0, barX, finish.y() + 6.0);
            writeTextElement(xml, finish.x() + inDir * 14.0, finish.y() - 7.0,
                             marker.targetLabel, pal.textMuted, 10, "600",
                             inDir > 0 ? "start" : "end");

            if (edge.uniqueSource) {
                const qreal srcBarX = start.x() + outDir * 8.0;
                writeLine(srcBarX, start.y() - 6.0, srcBarX, start.y() + 6.0);
                writeTextElement(xml, start.x() + outDir * 14.0, start.y() - 7.0,
                                 marker.sourceLabel, pal.textMuted, 10, "600",
                                 outDir > 0 ? "start" : "end");
            } else {
                const qreal forkApexX = start.x() + outDir * 11.0;
                writeLine(forkApexX, start.y(), start.x() + outDir * 1.0, start.y() - 6.0);
                writeLine(forkApexX, start.y(), start.x() + outDir * 1.0, start.y() + 6.0);
                writeTextElement(xml, start.x() + outDir * 15.0, start.y() - 7.0,
                                 marker.sourceLabel, pal.textMuted, 10, "600",
                                 outDir > 0 ? "start" : "end");
            }
        }
    }

    // 3. Entity table cards
    for (int idx : included) {
        const auto &entity = project.entities[idx];
        const auto &table = entity.table;
        const QRectF &box = boxes[idx];
        const bool isView = table.node.kind == QLatin1String("view");
        const QSet<QString> fkCols = foreignKeyColumnSet(table);

        // Card container
        xml.writeStartElement(QStringLiteral("rect"));
        xml.writeAttribute(QStringLiteral("x"), num(box.left()));
        xml.writeAttribute(QStringLiteral("y"), num(box.top()));
        xml.writeAttribute(QStringLiteral("width"), num(box.width()));
        xml.writeAttribute(QStringLiteral("height"), num(box.height()));
        xml.writeAttribute(QStringLiteral("rx"), QStringLiteral("7"));
        xml.writeAttribute(QStringLiteral("ry"), QStringLiteral("7"));
        xml.writeAttribute(QStringLiteral("fill"), QString::fromLatin1(pal.cardBg));
        xml.writeAttribute(QStringLiteral("stroke"), QString::fromLatin1(pal.cardStroke));
        xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("1.3"));
        xml.writeEndElement();

        // Header fill
        xml.writeStartElement(QStringLiteral("rect"));
        xml.writeAttribute(QStringLiteral("x"), num(box.left() + 0.8));
        xml.writeAttribute(QStringLiteral("y"), num(box.top() + 0.8));
        xml.writeAttribute(QStringLiteral("width"), num(box.width() - 1.6));
        xml.writeAttribute(QStringLiteral("height"), num(kHeaderH - 1.0));
        xml.writeAttribute(QStringLiteral("rx"), QStringLiteral("6"));
        xml.writeAttribute(QStringLiteral("ry"), QStringLiteral("6"));
        xml.writeAttribute(QStringLiteral("fill"), QString::fromLatin1(isView ? pal.viewHeaderBg : pal.headerBg));
        xml.writeEndElement();

        // Header bottom divider
        xml.writeStartElement(QStringLiteral("line"));
        xml.writeAttribute(QStringLiteral("x1"), num(box.left()));
        xml.writeAttribute(QStringLiteral("y1"), num(box.top() + kHeaderH));
        xml.writeAttribute(QStringLiteral("x2"), num(box.right()));
        xml.writeAttribute(QStringLiteral("y2"), num(box.top() + kHeaderH));
        xml.writeAttribute(QStringLiteral("stroke"), QString::fromLatin1(pal.cardStroke));
        xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("1"));
        xml.writeEndElement();

        const QString title = formatLayerEntityTitle(project, entity, project.activeLayer);
        writeTextElement(xml, box.left() + 11.0, box.top() + 20.0,
                         elideText(title, 44), pal.headerText, 13, "700");

        if (conceptual) {
            const int relCount = idx < int(graph.incidents.size()) ? int(graph.incidents.at(idx).size()) : 0;
            const QString summary = formatConceptualSummary(project, entity, relCount);
            writeTextElement(xml, box.left() + 12.0, box.top() + kHeaderH + 26.0,
                             elideText(summary, 44), pal.textSecondary, 11);
            continue;
        }

        const int totalCols = int(table.columns.size());
        const int shownCols = std::min(totalCols, kMaxShownCols);
        for (int c = 0; c < shownCols; ++c) {
            const auto &col = table.columns[c];
            const bool isFk = fkCols.contains(col.name.toCaseFolded());
            const qreal rowTop = box.top() + kHeaderH + c * kRowH;
            const qreal textY = rowTop + 15.0;
            qreal nameX = box.left() + 12.0;

            if (col.primaryKey > 0) {
                xml.writeStartElement(QStringLiteral("rect"));
                xml.writeAttribute(QStringLiteral("x"), num(nameX));
                xml.writeAttribute(QStringLiteral("y"), num(rowTop + 4.0));
                xml.writeAttribute(QStringLiteral("width"), QStringLiteral("24"));
                xml.writeAttribute(QStringLiteral("height"), QStringLiteral("14"));
                xml.writeAttribute(QStringLiteral("rx"), QStringLiteral("3"));
                xml.writeAttribute(QStringLiteral("fill"), QString::fromLatin1(pal.pkBg));
                xml.writeEndElement();
                writeTextElement(xml, nameX + 12.0, rowTop + 14.0,
                                 QStringLiteral("PK"), pal.pkFg, 9, "700", "middle");
                nameX += 30.0;
            } else if (isFk) {
                xml.writeStartElement(QStringLiteral("rect"));
                xml.writeAttribute(QStringLiteral("x"), num(nameX));
                xml.writeAttribute(QStringLiteral("y"), num(rowTop + 4.0));
                xml.writeAttribute(QStringLiteral("width"), QStringLiteral("24"));
                xml.writeAttribute(QStringLiteral("height"), QStringLiteral("14"));
                xml.writeAttribute(QStringLiteral("rx"), QStringLiteral("3"));
                xml.writeAttribute(QStringLiteral("fill"), QString::fromLatin1(pal.fkBg));
                xml.writeEndElement();
                writeTextElement(xml, nameX + 12.0, rowTop + 14.0,
                                 QStringLiteral("FK"), pal.fkFg, 9, "700", "middle");
                nameX += 30.0;
            }

            QString colDisplayName = col.name;
            if (project.activeLayer == ModelLayer::Logical) {
                const auto metaIt = project.logicalMeta.constFind(entity.id);
                if (metaIt != project.logicalMeta.cend()) {
                    const QString mapped = metaIt->logicalColumnNames.value(col.name).trimmed();
                    if (!mapped.isEmpty())
                        colDisplayName = mapped;
                }
                if (colDisplayName == col.name && !col.comment.trimmed().isEmpty())
                    colDisplayName = col.comment.trimmed();
            }
            writeTextElement(xml, nameX, textY, elideText(colDisplayName, 26),
                             pal.textPrimary, 12, col.primaryKey > 0 ? "600" : nullptr);

            const QString layerType = formatLayerColumnType(project, entity, col, project.activeLayer);
            const QString typeLabel = elideText(layerType, 20)
                + ((project.activeLayer == ModelLayer::Physical && !col.nullable) ? QStringLiteral(" NN") : QString());
            writeTextElement(xml, box.right() - 11.0, textY, typeLabel,
                             pal.textMuted, 11, nullptr, "end");
        }
        if (totalCols > kMaxShownCols) {
            const qreal rowTop = box.top() + kHeaderH + kMaxShownCols * kRowH;
            writeTextElement(xml, box.left() + 12.0, rowTop + 15.0,
                             quesail::trText(QStringLiteral("… 其余 %1 个字段已省略")).arg(totalCols - kMaxShownCols),
                             pal.textMuted, 11);
        }
    }

    xml.writeEndElement();
    xml.writeEndDocument();
    return bytes;
}

QByteArray renderChenSvg(const Project &project, const Graph &graph,
                         const ErSvgOptions &options, const QVector<int> &included) {
    const SvgPalette pal = paletteForTheme(options.darkTheme);
    const qreal pad = std::max(16, options.padding);

    constexpr int kMaxAttrPerEntity = 24;
    constexpr qreal kEntityW = 160.0;
    constexpr qreal kEntityH = 48.0;
    constexpr qreal kDiamondW = 128.0;
    constexpr qreal kDiamondH = 60.0;

    QSet<int> includedSet(included.cbegin(), included.cend());

    int maxAttrs = 1;
    for (int idx : included) {
        maxAttrs = std::max<int>(maxAttrs, std::min<int>(project.entities[idx].table.columns.size(), kMaxAttrPerEntity));
    }

    const qreal outerOrbitRx = std::max<qreal>(210.0, 150.0 + maxAttrs * 10.0);
    const qreal outerOrbitRy = std::max<qreal>(145.0, 105.0 + maxAttrs * 7.5);
    const qreal cellW = 2.0 * (outerOrbitRx + 115.0) + 140.0;
    const qreal cellH = 2.0 * (outerOrbitRy + 38.0) + 120.0;
    const int gridCols = std::max(1, int(std::ceil(std::sqrt(double(included.size())))));
    const int gridRows = std::max<qsizetype>(1, (included.size() + gridCols - 1) / gridCols);

    const qreal totalW = pad * 2.0 + gridCols * cellW;
    const qreal totalH = pad * 2.0 + gridRows * cellH;

    QHash<int, QPointF> centers;
    centers.reserve(included.size());
    for (int i = 0; i < included.size(); ++i) {
        const int col = i % gridCols;
        const int row = i / gridCols;
        centers.insert(included[i], QPointF(pad + (col + 0.5) * cellW, pad + (row + 0.5) * cellH));
    }

    QByteArray bytes;
    QXmlStreamWriter xml(&bytes);
    writeSvgHeader(xml, totalW, totalH, pal);

    // Track multi-edges between the same entity pair so relationship diamonds don't stack.
    QHash<QString, int> pairCounts;
    struct ChenRelation {
        QPointF fromCenter;
        QPointF toCenter;
        QPointF diamondCenter;
        QPointF fromLabelPos;
        QPointF toLabelPos;
        QString label;
        QString fromCard;
        QString toCard;
        bool enabled = true;
    };
    QVector<ChenRelation> relations;

    for (const auto &edge : graph.edges) {
        if (!includedSet.contains(edge.from) || !includedSet.contains(edge.to))
            continue;
        const auto &fromTable = project.entities[edge.from].table;
        if (edge.constraint < 0 || edge.constraint >= fromTable.objects.size())
            continue;
        const auto &fk = fromTable.objects[edge.constraint];

        const int lo = std::min(edge.from, edge.to);
        const int hi = std::max(edge.from, edge.to);
        const QString pairKey = QStringLiteral("%1:%2").arg(lo).arg(hi);
        const int slot = pairCounts[pairKey]++;
        const int signedOffset = (slot == 0) ? 0 : ((slot % 2 == 1 ? 1 : -1) * ((slot + 1) / 2) * 76);

        const QPointF p1 = centers[edge.from];
        const QPointF p2 = centers[edge.to];
        QPointF diamond;
        if (edge.from == edge.to) {
            diamond = p1 + QPointF(outerOrbitRx + 90.0, -50.0 + signedOffset);
        } else {
            const QPointF diff = p2 - p1;
            const qreal len = std::max(1.0, std::hypot(diff.x(), diff.y()));
            const QPointF perp(-diff.y() / len, diff.x() / len);
            diamond = (p1 + p2) * 0.5 + perp * qreal(signedOffset);
        }

        ChenRelation rel;
        rel.fromCenter = p1;
        rel.toCenter = p2;
        rel.diamondCenter = diamond;
        rel.fromLabelPos = p1 + (diamond - p1) * 0.36 + QPointF(0.0, -8.0);
        rel.toLabelPos = p2 + (diamond - p2) * 0.36 + QPointF(0.0, -8.0);
        rel.label = !fk.name.trimmed().isEmpty() ? fk.name : fk.columns.join(QStringLiteral(","));
        rel.fromCard = edge.uniqueSource ? QStringLiteral("1") : QStringLiteral("N");
        rel.toCard = QStringLiteral("1");
        rel.enabled = fk.enabled;
        relations.push_back(std::move(rel));
    }

    const auto writeLine = [&](const QPointF &a, const QPointF &b, const char *stroke, qreal width, bool dashed) {
        xml.writeStartElement(QStringLiteral("line"));
        xml.writeAttribute(QStringLiteral("x1"), num(a.x()));
        xml.writeAttribute(QStringLiteral("y1"), num(a.y()));
        xml.writeAttribute(QStringLiteral("x2"), num(b.x()));
        xml.writeAttribute(QStringLiteral("y2"), num(b.y()));
        xml.writeAttribute(QStringLiteral("stroke"), QString::fromLatin1(stroke));
        xml.writeAttribute(QStringLiteral("stroke-width"), num(width));
        if (dashed)
            xml.writeAttribute(QStringLiteral("stroke-dasharray"), QStringLiteral("5 4"));
        xml.writeEndElement();
    };

    // 1. Draw relationship lines first (behind entity rects & diamonds)
    for (const auto &rel : relations) {
        writeLine(rel.fromCenter, rel.diamondCenter, pal.edgeColor, 1.6, !rel.enabled);
        writeLine(rel.diamondCenter, rel.toCenter, pal.edgeColor, 1.6, !rel.enabled);
    }

    // 2. Draw attribute lines & ovals radiating around each entity
    constexpr qreal kTwoPi = 6.283185307179586;
    for (int idx : included) {
        const auto &table = project.entities[idx].table;
        const QPointF center = centers[idx];
        const int colCount = std::min<int>(table.columns.size(), kMaxAttrPerEntity);
        const bool twoRings = colCount > 14;
        const int innerCount = twoRings ? (colCount + 1) / 2 : colCount;
        const int outerCount = twoRings ? (colCount - innerCount) : 0;

        for (int c = 0; c < colCount; ++c) {
            const auto &col = table.columns[c];
            const bool isOuter = twoRings && c >= innerCount;
            const int ringIdx = isOuter ? (c - innerCount) : c;
            const int ringTotal = std::max(1, isOuter ? outerCount : innerCount);
            const qreal angleOffset = isOuter ? (kTwoPi / (2.0 * ringTotal)) : -kTwoPi * 0.25;
            const qreal angle = angleOffset + (kTwoPi * ringIdx) / ringTotal;

            const qreal rxOrbit = twoRings ? (isOuter ? outerOrbitRx : outerOrbitRx * 0.68)
                                           : std::max<qreal>(190.0, 145.0 + colCount * 8.0);
            const qreal ryOrbit = twoRings ? (isOuter ? outerOrbitRy : outerOrbitRy * 0.68)
                                           : std::max<qreal>(132.0, 100.0 + colCount * 6.0);

            const QPointF attrCenter(center.x() + rxOrbit * std::cos(angle),
                                     center.y() + ryOrbit * std::sin(angle));
            writeLine(center, attrCenter, pal.chenAttrStroke, 1.1, false);

            const QString label = elideText(col.name, 22);
            const qreal ovalRx = std::clamp<qreal>(36.0 + label.size() * 3.6, 46.0, 96.0);
            constexpr qreal ovalRy = 17.0;

            xml.writeStartElement(QStringLiteral("ellipse"));
            xml.writeAttribute(QStringLiteral("cx"), num(attrCenter.x()));
            xml.writeAttribute(QStringLiteral("cy"), num(attrCenter.y()));
            xml.writeAttribute(QStringLiteral("rx"), num(ovalRx));
            xml.writeAttribute(QStringLiteral("ry"), num(ovalRy));
            xml.writeAttribute(QStringLiteral("fill"), QString::fromLatin1(pal.chenAttrBg));
            xml.writeAttribute(QStringLiteral("stroke"), QString::fromLatin1(pal.chenAttrStroke));
            xml.writeAttribute(QStringLiteral("stroke-width"), col.primaryKey > 0 ? QStringLiteral("1.8") : QStringLiteral("1.2"));
            if (col.nullable && col.primaryKey == 0)
                xml.writeAttribute(QStringLiteral("stroke-dasharray"), QStringLiteral("4 2"));
            xml.writeEndElement();

            writeTextElement(xml, attrCenter.x(), attrCenter.y() + 4.0,
                             label, pal.textPrimary, 11,
                             col.primaryKey > 0 ? "700" : nullptr, "middle",
                             col.primaryKey > 0);
        }
    }

    // 3. Draw relationship diamonds & cardinality labels
    for (const auto &rel : relations) {
        const QPointF &d = rel.diamondCenter;
        const qreal hw = kDiamondW * 0.5;
        const qreal hh = kDiamondH * 0.5;
        const QString pts = QStringLiteral("%1,%2 %3,%4 %5,%6 %7,%8")
                                .arg(num(d.x()), num(d.y() - hh),
                                     num(d.x() + hw), num(d.y()),
                                     num(d.x()), num(d.y() + hh),
                                     num(d.x() - hw), num(d.y()));
        xml.writeStartElement(QStringLiteral("polygon"));
        xml.writeAttribute(QStringLiteral("points"), pts);
        xml.writeAttribute(QStringLiteral("fill"), QString::fromLatin1(pal.chenRelBg));
        xml.writeAttribute(QStringLiteral("stroke"), QString::fromLatin1(pal.chenRelStroke));
        xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("1.6"));
        xml.writeEndElement();

        writeTextElement(xml, d.x(), d.y() + 4.0, elideText(rel.label, 16),
                         pal.textPrimary, 11, "600", "middle");
        writeTextElement(xml, rel.fromLabelPos.x(), rel.fromLabelPos.y(),
                         rel.fromCard, pal.chenRelStroke, 12, "700", "middle");
        writeTextElement(xml, rel.toLabelPos.x(), rel.toLabelPos.y(),
                         rel.toCard, pal.chenRelStroke, 12, "700", "middle");
    }

    // 4. Draw entity rectangles on top
    for (int idx : included) {
        const auto &table = project.entities[idx].table;
        const QPointF center = centers[idx];
        const QString entityName = elideText(table.node.object, 26);
        const qreal rectW = std::max<qreal>(kEntityW, 40.0 + entityName.size() * 7.5);
        const QRectF rect(center.x() - rectW * 0.5, center.y() - kEntityH * 0.5, rectW, kEntityH);

        xml.writeStartElement(QStringLiteral("rect"));
        xml.writeAttribute(QStringLiteral("x"), num(rect.left()));
        xml.writeAttribute(QStringLiteral("y"), num(rect.top()));
        xml.writeAttribute(QStringLiteral("width"), num(rect.width()));
        xml.writeAttribute(QStringLiteral("height"), num(rect.height()));
        xml.writeAttribute(QStringLiteral("rx"), QStringLiteral("3"));
        xml.writeAttribute(QStringLiteral("ry"), QStringLiteral("3"));
        xml.writeAttribute(QStringLiteral("fill"), QString::fromLatin1(pal.chenEntityBg));
        xml.writeAttribute(QStringLiteral("stroke"), QString::fromLatin1(pal.chenEntityStroke));
        xml.writeAttribute(QStringLiteral("stroke-width"), QStringLiteral("2"));
        xml.writeEndElement();

        writeTextElement(xml, center.x(), center.y() + 5.0, entityName,
                         pal.textPrimary, 13, "700", "middle");
    }

    xml.writeEndElement();
    xml.writeEndDocument();
    return bytes;
}

} // namespace

QByteArray renderErProjectSvg(const Project &project, const Graph &graph,
                              const Arrangement &arrangement, const ErSvgOptions &options) {
    const QVector<int> included = collectIncludedEntities(project, graph, options.maxEntities);
    if (included.isEmpty())
        return renderEmptySvg(options);

    if (options.notation == ErSvgNotation::Chen)
        return renderChenSvg(project, graph, options, included);

    return renderCrowFootSvg(project, graph, arrangement, options, included);
}

void exportErProjectSvgFile(const QString &filePath, const Project &project,
                            const ErSvgOptions &options, const Cancellation &cancel) {
    if (cancel && cancel->load())
        throw std::runtime_error("导出 SVG 已停止");
    const Graph graph = makeGraph(project);
    if (cancel && cancel->load())
        throw std::runtime_error("导出 SVG 已停止");
    const Arrangement arrangement = arrange(project, graph);
    if (cancel && cancel->load())
        throw std::runtime_error("导出 SVG 已停止");
    const QByteArray svg = renderErProjectSvg(project, graph, arrangement, options);
    if (cancel && cancel->load())
        throw std::runtime_error("导出 SVG 已停止");

    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly))
        throw std::runtime_error(file.errorString().toStdString());
    if (file.write(svg) != svg.size() || !file.commit())
        throw std::runtime_error(file.errorString().toStdString());
}

namespace {
QString sanitizeMermaidId(const QString &raw) {
    QString out = raw.trimmed();
    static const QRegularExpression nonWordRe(QStringLiteral("[^A-Za-z0-9_]"));
    out.replace(nonWordRe, QStringLiteral("_"));
    if (out.isEmpty() || out.at(0).isDigit())
        out.prepend(QStringLiteral("t_"));
    return out;
}

QString sanitizeMermaidType(const QString &rawType) {
    QString out = rawType.simplified();
    out.replace(QLatin1Char(' '), QLatin1Char('_'));
    out.remove(QLatin1Char('"'));
    out.remove(QLatin1Char('{'));
    out.remove(QLatin1Char('}'));
    if (out.isEmpty())
        return QStringLiteral("unknown");
    return out;
}

QString escapeDotLabel(QString text) {
    text.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    text.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    text.replace(QLatin1Char('<'), QStringLiteral("\\<"));
    text.replace(QLatin1Char('>'), QStringLiteral("\\>"));
    text.replace(QLatin1Char('{'), QStringLiteral("\\{"));
    text.replace(QLatin1Char('}'), QStringLiteral("\\}"));
    text.replace(QLatin1Char('|'), QStringLiteral("\\|"));
    text.replace(QLatin1Char('\r'), QLatin1Char(' '));
    text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    return text;
}
} // namespace

QString renderErProjectMermaid(const Project &project, const Graph &graph, int maxEntities) {
    const QVector<int> included = collectIncludedEntities(project, graph, maxEntities);
    const QSet<int> includedSet(included.begin(), included.end());

    QStringList lines;
    lines << QStringLiteral("erDiagram");

    QHash<int, QString> nodeIds;
    nodeIds.reserve(included.size());
    for (int idx : included) {
        const auto &table = project.entities[idx].table;
        QString nodeId = sanitizeMermaidId(table.node.object);
        nodeIds.insert(idx, nodeId);
        const QSet<QString> fkCols = foreignKeyColumnSet(table);
        lines << QStringLiteral("    %1 {").arg(nodeId);
        for (const auto &col : table.columns) {
            const QString colType = sanitizeMermaidType(col.type);
            const QString colName = sanitizeMermaidId(col.name);
            QStringList tags;
            if (col.primaryKey > 0)
                tags << QStringLiteral("PK");
            if (fkCols.contains(col.name.toCaseFolded()))
                tags << QStringLiteral("FK");
            QString entry = QStringLiteral("        %1 %2").arg(colType, colName);
            if (!tags.isEmpty())
                entry += QLatin1Char(' ') + tags.join(QLatin1Char(','));
            const QString comment = col.comment.simplified().replace(QLatin1Char('"'), QLatin1Char('\''));
            if (!comment.isEmpty())
                entry += QStringLiteral(" \"%1\"").arg(comment);
            lines << entry;
        }
        lines << QStringLiteral("    }");
    }

    for (const auto &edge : graph.edges) {
        if (!includedSet.contains(edge.from) || !includedSet.contains(edge.to))
            continue;
        const QString fromId = nodeIds.value(edge.from);
        const QString toId = nodeIds.value(edge.to);
        if (fromId.isEmpty() || toId.isEmpty())
            continue;
        QString label = QStringLiteral("fk");
        const auto &fromTable = project.entities[edge.from].table;
        if (edge.constraint >= 0 && edge.constraint < fromTable.objects.size()) {
            const QString fkName = fromTable.objects[edge.constraint].name.trimmed();
            if (!fkName.isEmpty())
                label = fkName;
        }
        label.replace(QLatin1Char('"'), QLatin1Char('\''));
        const QString connector = edge.uniqueSource ? QStringLiteral("||--o|") : QStringLiteral("||--o{");
        lines << QStringLiteral("    %1 %2 %3 : \"%4\"").arg(toId, connector, fromId, label);
    }

    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString renderErProjectDot(const Project &project, const Graph &graph, int maxEntities) {
    const QVector<int> included = collectIncludedEntities(project, graph, maxEntities);
    const QSet<int> includedSet(included.begin(), included.end());

    QString title = project.title.trimmed().isEmpty() ? QStringLiteral("ERDiagram") : project.title.trimmed();
    QStringList lines;
    lines << QStringLiteral("digraph \"%1\" {").arg(escapeDotLabel(title));
    lines << QStringLiteral("  rankdir=LR;");
    lines << QStringLiteral("  node [shape=record, fontname=\"Helvetica\"];");

    QHash<int, QString> nodeIds;
    nodeIds.reserve(included.size());
    for (int idx : included) {
        const auto &table = project.entities[idx].table;
        const QString nodeId = sanitizeMermaidId(table.node.object);
        nodeIds.insert(idx, nodeId);
        const QSet<QString> fkCols = foreignKeyColumnSet(table);
        QStringList fieldRows;
        fieldRows.reserve(table.columns.size());
        for (const auto &col : table.columns) {
            QStringList tags;
            if (col.primaryKey > 0)
                tags << QStringLiteral("PK");
            if (fkCols.contains(col.name.toCaseFolded()))
                tags << QStringLiteral("FK");
            QString row = escapeDotLabel(col.name) + QStringLiteral(" : ") + escapeDotLabel(col.type);
            if (!tags.isEmpty())
                row += QStringLiteral(" [") + tags.join(QLatin1Char(',')) + QLatin1Char(']');
            fieldRows << row;
        }
        const QString body = fieldRows.join(QStringLiteral("\\l")) + (fieldRows.isEmpty() ? QString() : QStringLiteral("\\l"));
        lines << QStringLiteral("  %1 [label=\"{%2|%3}\"];")
                     .arg(nodeId, escapeDotLabel(table.node.object), body);
    }

    for (const auto &edge : graph.edges) {
        if (!includedSet.contains(edge.from) || !includedSet.contains(edge.to))
            continue;
        const QString fromId = nodeIds.value(edge.from);
        const QString toId = nodeIds.value(edge.to);
        if (fromId.isEmpty() || toId.isEmpty())
            continue;
        QString label = QStringLiteral("fk");
        const auto &fromTable = project.entities[edge.from].table;
        if (edge.constraint >= 0 && edge.constraint < fromTable.objects.size()) {
            const QString fkName = fromTable.objects[edge.constraint].name.trimmed();
            if (!fkName.isEmpty())
                label = fkName;
        }
        lines << QStringLiteral("  %1 -> %2 [label=\"%3\"];").arg(fromId, toId, escapeDotLabel(label));
    }

    lines << QStringLiteral("}");
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

} // namespace quesail::er
