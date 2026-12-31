#include "quick_action_icons.hpp"
#include <QHash>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <cmath>
#include <unordered_map>

namespace quesail::ui {
namespace {
enum class Tone { Blue, Teal, Violet, Amber, Slate, Red };
struct Glyph {
    const char* path;
    Tone tone;
};
using Icon = QuickActionIcon;

const std::unordered_map<Icon, Glyph> glyphs{
    {Icon::Connection, {"plug-zap", Tone::Teal}},
    {Icon::NewQuery, {"file-plus", Tone::Teal}},
    {Icon::NewTable, {"table-2", Tone::Blue}},
    {Icon::EditTable, {"table-2", Tone::Blue}},
    {Icon::Tables, {":/navigation-icons/table.png", Tone::Blue}},
    {Icon::Views, {":/navigation-icons/view.png", Tone::Violet}},
    {Icon::Functions, {":/navigation-icons/function.png", Tone::Violet}},
    {Icon::Procedures, {":/navigation-icons/procedure.png", Tone::Amber}},
    {Icon::Triggers, {":/navigation-icons/trigger.png", Tone::Teal}},
    {Icon::Users, {":/navigation-icons/users.png", Tone::Violet}},
    {Icon::Events, {":/navigation-icons/event.png", Tone::Amber}},
    {Icon::Query, {":/navigation-icons/query.png", Tone::Teal}},
    {Icon::Backup, {"archive", Tone::Slate}},
    {Icon::Automation, {"zap", Tone::Teal}},
    {Icon::Model, {":/navigation-icons/network.png", Tone::Amber}},
    {Icon::Bi, {"chart-no-axes-column", Tone::Violet}},
    {Icon::Stop, {"square", Tone::Red}},
    {Icon::Folder, {":/navigation-icons/folder.png", Tone::Blue}},
    {Icon::Document, {"file-text", Tone::Blue}},
    {Icon::Plug, {"plug", Tone::Teal}},
    {Icon::Search, {"search", Tone::Slate}},
    {Icon::Open, {"folder-open", Tone::Blue}},
    {Icon::Save, {"save", Tone::Blue}},
    {Icon::Run, {"play", Tone::Teal}},
    {Icon::Format, {"align-left", Tone::Blue}},
    {Icon::Compare, {"arrow-left-right", Tone::Violet}},
    {Icon::Outline, {":/navigation-icons/columns.png", Tone::Violet}},
    {Icon::Export, {"download", Tone::Blue}},
    {Icon::Refresh, {"refresh-cw", Tone::Blue}},
    {Icon::Add, {"plus", Tone::Teal}},
    {Icon::Minus, {"minus", Tone::Teal}},
    {Icon::Remove, {"trash-2", Tone::Red}},
    {Icon::Undo, {"undo-2", Tone::Slate}},
    {Icon::Check, {"check", Tone::Teal}},
    {Icon::Previous, {"chevron-left", Tone::Slate}},
    {Icon::Next, {"chevron-right", Tone::Slate}},
    {Icon::First, {"chevrons-left", Tone::Slate}},
    {Icon::Filter, {"filter", Tone::Blue}},
    {Icon::Link, {":/navigation-icons/link.png", Tone::Violet}},
    {Icon::Sequence, {":/navigation-icons/sequence.png", Tone::Amber}},
    {Icon::Message, {"message-square", Tone::Blue}},
    {Icon::Network, {":/navigation-icons/network.png", Tone::Violet}},
    {Icon::Settings, {"sliders-horizontal", Tone::Slate}},
    {Icon::Columns, {":/navigation-icons/column.png", Tone::Slate}},
    {Icon::Copy, {"copy", Tone::Slate}},
    {Icon::Edit, {"pencil", Tone::Blue}},
    {Icon::Import, {"upload", Tone::Teal}},
    {Icon::Close, {"x", Tone::Slate}},
    {Icon::Disconnect, {"unplug", Tone::Slate}},
    {Icon::Protection, {"shield-check", Tone::Violet}},
    {Icon::Repair, {"wrench", Tone::Amber}},
    {Icon::Terminal, {"terminal", Tone::Teal}},
    {Icon::Cut, {"scissors", Tone::Slate}},
    {Icon::Paste, {"clipboard-paste", Tone::Slate}},
    {Icon::Redo, {"redo-2", Tone::Slate}},
    {Icon::SelectAll, {"scan", Tone::Slate}},
    {Icon::Disable, {"eye-off", Tone::Slate}},
    {Icon::Info, {"info", Tone::Slate}},
    {Icon::Debug, {"bug", Tone::Amber}},
    {Icon::Fold, {"fold-vertical", Tone::Slate}},
    {Icon::Unfold, {"unfold-vertical", Tone::Slate}},
    {Icon::Database, {":/navigation-icons/database.png", Tone::Amber}},
    {Icon::NewFolder, {"folder-plus", Tone::Blue}},
    {Icon::Erase, {"eraser", Tone::Red}},
    {Icon::Up, {"arrow-up", Tone::Slate}},
    {Icon::Down, {"arrow-down", Tone::Slate}},
    {Icon::Locate, {"crosshair", Tone::Slate}},
    {Icon::Key, {":/navigation-icons/key.png", Tone::Amber}},
    {Icon::LayoutBelow, {"panel-bottom", Tone::Blue}},
    {Icon::LayoutBeside, {"panel-right", Tone::Blue}},
    {Icon::Focus, {"scan-line", Tone::Slate}},
    {Icon::Indent, {"indent-increase", Tone::Slate}},
    {Icon::Outdent, {"indent-decrease", Tone::Slate}},
    {Icon::Sidebar, {"panel-left", Tone::Blue}},
    {Icon::SaveAs, {"file-pen-line", Tone::Blue}},
    {Icon::Help, {"circle-help", Tone::Slate}},
    {Icon::Tasks, {"list-checks", Tone::Blue}},
    {Icon::Pause, {"pause", Tone::Slate}},
    {Icon::Transpose, {"transpose", Tone::Blue}},
    {Icon::GitHub, {"github", Tone::Slate}},
    {Icon::Dashboard, {"dashboard", Tone::Blue}},
    {Icon::MaximizePanel, {"scan", Tone::Slate}},
    {Icon::RestorePanel, {"restore-panel", Tone::Slate}},
    {Icon::Type, {":/navigation-icons/type.png", Tone::Teal}},
    {Icon::ConnectionLink, {"connection-link", Tone::Slate}},
    {Icon::Compile, {"compile", Tone::Teal}}
};

struct Palette {
    QColor stroke;
    QColor tile;
};
const Palette palettes[]{
    {"#236bb4", "#e2effb"}, {"#107f78", "#e1f2ed"}, {"#7250a9", "#eee8fa"},
    {"#935819", "#f7ecdb"}, {"#456079", "#e6edf5"}, {"#a64652", "#fae7e9"}
};

QPixmap tintedGlyph(const char* path, const QColor& color) {
    const auto name = QString::fromLatin1(path);
    QPixmap pixmap(name.startsWith(':') ? name : ":/action-icons/" + name + ".png");
    if (!pixmap.isNull()) {
        QPainter painter(&pixmap);
        painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
        painter.fillRect(pixmap.rect(), color);
    }
    return pixmap;
}

void drawTransposeArtwork(QPainter& painter, const QRectF& box, const QColor& stroke) {
    const auto pt = [&box](qreal nx, qreal ny) {
        return QPointF(box.left() + nx * box.width(), box.top() + ny * box.height());
    };
    const auto rc = [&box](qreal nx, qreal ny, qreal nw, qreal nh) {
        return QRectF(box.left() + nx * box.width(), box.top() + ny * box.height(),
                      nw * box.width(), nh * box.height());
    };
    QColor fillTint = stroke;
    fillTint.setAlpha(48);
    const qreal penW = qMax<qreal>(1.4, box.width() * 0.068);
    painter.setPen(QPen(stroke, penW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));

    // Horizontal top row bar + vertical dividers
    const QRectF rowBar = rc(0.05, 0.06, 0.62, 0.24);
    painter.setBrush(fillTint);
    painter.drawRoundedRect(rowBar, 2.0, 2.0);
    painter.drawLine(pt(0.26, 0.07), pt(0.26, 0.29));
    painter.drawLine(pt(0.46, 0.07), pt(0.46, 0.29));

    // Vertical left column bar + horizontal dividers
    const QRectF colBar = rc(0.05, 0.37, 0.24, 0.57);
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(colBar, 2.0, 2.0);
    painter.drawLine(pt(0.06, 0.56), pt(0.28, 0.56));
    painter.drawLine(pt(0.06, 0.75), pt(0.28, 0.75));

    // Bidirectional curved transpose arrow in bottom-right
    QPainterPath arc;
    arc.moveTo(pt(0.84, 0.38));
    arc.quadTo(pt(0.88, 0.85), pt(0.43, 0.83));
    painter.drawPath(arc);

    // Upper-right arrowhead (pointing up)
    painter.drawLine(pt(0.84, 0.38), pt(0.73, 0.49));
    painter.drawLine(pt(0.84, 0.38), pt(0.95, 0.49));

    // Bottom-left arrowhead (pointing left)
    painter.drawLine(pt(0.43, 0.83), pt(0.54, 0.72));
    painter.drawLine(pt(0.43, 0.83), pt(0.54, 0.94));
}

void drawDashboardArtwork(QPainter& painter, const QRectF& box, const QColor& stroke) {
    const qreal size = qMin(box.width(), box.height());
    const QPointF center(box.center().x(), box.center().y() + size * 0.06);
    const qreal radius = size * 0.40;
    const qreal penW = qMax<qreal>(1.4, size * 0.075);
    painter.setPen(QPen(stroke, penW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);

    // 240-degree speedometer arc from 210 deg clockwise to -30 deg
    const QRectF arcRect(center.x() - radius, center.y() - radius, radius * 2.0, radius * 2.0);
    painter.drawArc(arcRect, 210 * 16, -240 * 16);

    // 3 upper radial tick marks (left-top, top, right-top)
    constexpr double kPi = 3.14159265358979323846;
    for (const double deg : {150.0, 90.0, 30.0}) {
        const double rad = deg * kPi / 180.0;
        const qreal r0 = radius * 0.68;
        const qreal r1 = radius * 0.88;
        painter.drawLine(QPointF(center.x() + std::cos(rad) * r0, center.y() - std::sin(rad) * r0),
                         QPointF(center.x() + std::cos(rad) * r1, center.y() - std::sin(rad) * r1));
    }

    // Needle pointing upper-right (~48 deg)
    const double needleRad = 48.0 * kPi / 180.0;
    const qreal needleLen = radius * 0.60;
    painter.drawLine(center, QPointF(center.x() + std::cos(needleRad) * needleLen,
                                     center.y() - std::sin(needleRad) * needleLen));

    // Center pivot dot
    painter.setPen(Qt::NoPen);
    painter.setBrush(stroke);
    const qreal dotR = qMax<qreal>(1.6, size * 0.085);
    painter.drawEllipse(center, dotR, dotR);
}

void drawRestorePanelArtwork(QPainter& painter, const QRectF& box, const QColor& stroke) {
    const auto pt = [&box](qreal nx, qreal ny) {
        return QPointF(box.left() + nx * box.width(), box.top() + ny * box.height());
    };
    const qreal penW = qMax<qreal>(1.8, qMin(box.width(), box.height()) * 0.082);
    painter.setPen(QPen(stroke, penW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);
    constexpr qreal outer = 0.14;
    constexpr qreal inner = 0.37;
    constexpr qreal r = 0.07;
    const auto corner = [&](qreal sx, qreal sy) {
        const qreal x0 = sx < 0 ? outer : 1.0 - outer;
        const qreal x1 = sx < 0 ? inner : 1.0 - inner;
        const qreal y0 = sy < 0 ? outer : 1.0 - outer;
        const qreal y1 = sy < 0 ? inner : 1.0 - inner;
        QPainterPath p;
        p.moveTo(pt(x1, y0));
        p.lineTo(pt(x1, y1 + sy * r));
        p.quadTo(pt(x1, y1), pt(x1 + sx * r, y1));
        p.lineTo(pt(x0, y1));
        painter.drawPath(p);
    };
    corner(-1.0, -1.0);
    corner(1.0, -1.0);
    corner(-1.0, 1.0);
    corner(1.0, 1.0);
}

void drawMinusArtwork(QPainter& painter, const QRectF& box, const QColor& stroke) {
    const auto pt = [&box](qreal nx, qreal ny) {
        return QPointF(box.left() + nx * box.width(), box.top() + ny * box.height());
    };
    const qreal penW = qMax<qreal>(1.8, qMin(box.width(), box.height()) * 0.085);
    painter.setPen(QPen(stroke, penW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.drawLine(pt(5.0 / 24.0, 12.0 / 24.0), pt(19.0 / 24.0, 12.0 / 24.0));
}

void drawConnectionLinkArtwork(QPainter& painter, const QRectF& box, const QColor& stroke) {
    const auto pt = [&box](qreal nx, qreal ny) {
        return QPointF(box.left() + nx * box.width(), box.top() + ny * box.height());
    };
    const auto rc = [&box](qreal nx, qreal ny, qreal nw, qreal nh) {
        return QRectF(box.left() + nx * box.width(), box.top() + ny * box.height(),
                      nw * box.width(), nh * box.height());
    };
    const qreal penW = qMax<qreal>(1.8, qMin(box.width(), box.height()) * 0.085);
    painter.setPen(QPen(stroke, penW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);

    // Left open capsule: (9,17) -> (7,17) -> arc to (7,7) -> (9,7) in 24x24 space
    QPainterPath left;
    left.moveTo(pt(9.0 / 24.0, 17.0 / 24.0));
    left.lineTo(pt(7.0 / 24.0, 17.0 / 24.0));
    left.arcTo(rc(2.0 / 24.0, 7.0 / 24.0, 10.0 / 24.0, 10.0 / 24.0), 270.0, -180.0);
    left.lineTo(pt(9.0 / 24.0, 7.0 / 24.0));
    painter.drawPath(left);

    // Right open capsule: (15,7) -> (17,7) -> arc to (17,17) -> (15,17) in 24x24 space
    QPainterPath right;
    right.moveTo(pt(15.0 / 24.0, 7.0 / 24.0));
    right.lineTo(pt(17.0 / 24.0, 7.0 / 24.0));
    right.arcTo(rc(12.0 / 24.0, 7.0 / 24.0, 10.0 / 24.0, 10.0 / 24.0), 90.0, -180.0);
    right.lineTo(pt(15.0 / 24.0, 17.0 / 24.0));
    painter.drawPath(right);

    // Center horizontal bar connecting the two links
    painter.drawLine(pt(8.0 / 24.0, 12.0 / 24.0), pt(16.0 / 24.0, 12.0 / 24.0));
}

void drawCompileArtwork(QPainter& painter, const QRectF& box, const QColor& stroke) {
    const qreal size = qMin(box.width(), box.height());
    const QPointF center = box.center();
    const qreal outerR = size * 0.43;
    const qreal rootR = size * 0.31;
    const qreal innerR = size * 0.14;
    const qreal penW = qMax<qreal>(1.5, size * 0.075);
    painter.setPen(QPen(stroke, penW, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter.setBrush(Qt::NoBrush);

    // Crisp 8-tooth symmetric gear outline.
    constexpr int kTeeth = 8;
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kStep = (2.0 * kPi) / kTeeth;
    constexpr double kTipHalf = kStep * 0.16;
    constexpr double kBaseHalf = kStep * 0.25;
    const auto polar = [&](qreal r, double angle) {
        return QPointF(center.x() + std::cos(angle) * r,
                       center.y() + std::sin(angle) * r);
    };

    QPainterPath gear;
    for (int i = 0; i < kTeeth; ++i) {
        const double a = i * kStep - kPi / 2.0;
        const QPointF p0 = polar(rootR, a - kBaseHalf);
        const QPointF p1 = polar(outerR, a - kTipHalf);
        const QPointF p2 = polar(outerR, a + kTipHalf);
        const QPointF p3 = polar(rootR, a + kBaseHalf);
        if (i == 0)
            gear.moveTo(p0);
        else
            gear.lineTo(p0);
        gear.lineTo(p1);
        gear.lineTo(p2);
        gear.lineTo(p3);
    }
    gear.closeSubpath();
    painter.drawPath(gear);
    painter.drawEllipse(center, innerR, innerR);
}
} // namespace

QIcon quickActionIcon(QuickActionIcon action, bool withTile, const QColor& foreground) {
    if (action == Icon::Terminal && withTile && !foreground.isValid()) {
        static const QIcon terminal(":/database-icons/ssh.png");
        if (!terminal.isNull()) return terminal;
    }

    static QHash<quint64, QIcon> icons;
    const quint64 tintKey = foreground.isValid() ? (quint64(foreground.rgba()) << 16) | 2 : 0;
    const quint64 key = tintKey | (quint64(action) << 2) | (withTile ? 1 : 0);
    const auto cached = icons.constFind(key);
    if (cached != icons.cend()) return *cached;

    const auto glyph = glyphs.find(action);
    if (glyph == glyphs.end()) return {};
    const auto [path, tone] = glyph->second;
    const auto& palette = palettes[static_cast<int>(tone)];
    const QColor effectiveStroke = foreground.isValid() ? foreground : palette.stroke;
    const bool customArtwork = (action == Icon::Transpose || action == Icon::Dashboard ||
                                action == Icon::RestorePanel || action == Icon::ConnectionLink ||
                                action == Icon::Minus || action == Icon::Compile);
    const auto symbol = customArtwork ? QPixmap{} : tintedGlyph(path, effectiveStroke);
    if (!customArtwork && symbol.isNull()) return {};

    QPixmap artwork(64, 64);
    artwork.fill(Qt::transparent);
    artwork.setDevicePixelRatio(2);
    {
        QPainter painter(&artwork);
        painter.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
        if (withTile) {
            painter.setPen(Qt::NoPen);
            painter.setBrush(palette.tile);
            painter.drawRoundedRect(QRectF(1, 1, 30, 30), 8, 8);
        }
        const auto area = withTile ? QRect(4, 4, 24, 24) : QRect(1, 1, 30, 30);
        if (action == Icon::Transpose)
            drawTransposeArtwork(painter, QRectF(area), effectiveStroke);
        else if (action == Icon::Dashboard)
            drawDashboardArtwork(painter, QRectF(area), effectiveStroke);
        else if (action == Icon::RestorePanel)
            drawRestorePanelArtwork(painter, QRectF(area), effectiveStroke);
        else if (action == Icon::ConnectionLink)
            drawConnectionLinkArtwork(painter, QRectF(area), effectiveStroke);
        else if (action == Icon::Minus)
            drawMinusArtwork(painter, QRectF(area), effectiveStroke);
        else if (action == Icon::Compile)
            drawCompileArtwork(painter, QRectF(area), effectiveStroke);
        else
            painter.drawPixmap(area, symbol);
        if (action == Icon::NewTable || action == Icon::EditTable) {
            const bool add = action == Icon::NewTable;
            painter.setPen(QPen(Qt::white, 1));
            painter.setBrush(add ? palettes[static_cast<int>(Tone::Teal)].stroke
                                 : palettes[static_cast<int>(Tone::Amber)].stroke);
            painter.drawEllipse(QRectF(20, 20, 10, 10));
            const auto badge = tintedGlyph(add ? "plus" : "pencil", Qt::white);
            painter.drawPixmap(QRect(21, 21, 8, 8), badge);
        }
    }
    return *icons.insert(key, QIcon(artwork));
}
} // namespace quesail::ui
