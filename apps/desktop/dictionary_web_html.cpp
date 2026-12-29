// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dictionary_web_html.hpp"
#include "quesail/i18n.hpp"
#include "quesail/partition_spec.hpp"
#include "quesail/ui_theme.hpp"

#include <QBuffer>
#include <QColor>
#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QVector>
#include <algorithm>
#include <stdexcept>

namespace quesail::ui {
namespace {

constexpr int kMaxWebHtmlChars = 32 * 1024 * 1024;
constexpr int kMaxLogoBytes = 2 * 1024 * 1024;

void checkCancel(const Cancellation& token) {
    if (token && token->load())
        throw std::runtime_error("导出已停止");
}

QString escHtml(const QString& text) {
    return text.toHtmlEscaped();
}

QString escMultiline(QString text) {
    return text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"))
        .replace(QLatin1Char('\r'), QLatin1Char('\n'))
        .toHtmlEscaped()
        .replace(QLatin1Char('\n'), QStringLiteral("<br>"));
}

QString escAttr(QString text) {
    return text.replace(QStringLiteral("\r\n"), QStringLiteral(" "))
        .replace(QLatin1Char('\r'), QLatin1Char(' '))
        .replace(QLatin1Char('\n'), QLatin1Char(' '))
        .toHtmlEscaped();
}

QString escJsonScript(const QByteArray& utf8Json) {
    QString s = QString::fromUtf8(utf8Json);
    s.replace(QStringLiteral("<"), QStringLiteral("\\u003c"));
    s.replace(QStringLiteral(">"), QStringLiteral("\\u003e"));
    s.replace(QStringLiteral("&"), QStringLiteral("\\u0026"));
    s.replace(QChar(0x2028), QStringLiteral("\\u2028"));
    s.replace(QChar(0x2029), QStringLiteral("\\u2029"));
    return s;
}

QString rgbaCss(const QColor& c, double alpha) {
    return QStringLiteral("rgba(%1,%2,%3,%4)")
        .arg(c.red())
        .arg(c.green())
        .arg(c.blue())
        .arg(QString::number(alpha, 'f', 2));
}

QString logoDataUri(const QImage& image) {
    if (image.isNull())
        return {};
    QByteArray bytes;
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::WriteOnly))
        return {};
    if (!image.save(&buffer, "PNG") || bytes.size() > kMaxLogoBytes)
        return {};
    return QStringLiteral("data:image/png;base64,") + QString::fromLatin1(bytes.toBase64());
}

QString unquoteIdent(QString part) {
    part = part.trimmed();
    while (part.size() >= 2) {
        const QChar first = part.front();
        const QChar last = part.back();
        if ((first == QLatin1Char('"') && last == QLatin1Char('"')) ||
            (first == QLatin1Char('`') && last == QLatin1Char('`')) ||
            (first == QLatin1Char('[') && last == QLatin1Char(']'))) {
            part = part.mid(1, int(part.size()) - 2).trimmed();
        } else {
            break;
        }
    }
    return part;
}

QStringList splitQualifiedName(const QString& qualified) {
    QStringList parts;
    QString cur;
    bool inDouble = false;
    bool inBack = false;
    bool inBracket = false;
    for (int i = 0; i < int(qualified.size()); ++i) {
        const QChar ch = qualified.at(i);
        if (ch == QLatin1Char('"') && !inBack && !inBracket) {
            inDouble = !inDouble;
            cur.append(ch);
        } else if (ch == QLatin1Char('`') && !inDouble && !inBracket) {
            inBack = !inBack;
            cur.append(ch);
        } else if (ch == QLatin1Char('[') && !inDouble && !inBack) {
            inBracket = true;
            cur.append(ch);
        } else if (ch == QLatin1Char(']') && inBracket) {
            inBracket = false;
            cur.append(ch);
        } else if (ch == QLatin1Char('.') && !inDouble && !inBack && !inBracket) {
            parts.append(unquoteIdent(cur));
            cur.clear();
        } else {
            cur.append(ch);
        }
    }
    if (!cur.isEmpty())
        parts.append(unquoteIdent(cur));
    return parts;
}

QString normalizeLookupKey(const QString& raw) {
    const QStringList parts = splitQualifiedName(raw);
    QStringList clean;
    for (const QString& p : parts) {
        const QString t = p.trimmed().toLower();
        if (!t.isEmpty())
            clean.append(t);
    }
    return clean.join(QLatin1Char('.'));
}

QString normalizeKindKey(const QString& rawKind) {
    if (rawKind == QLatin1String("materializedView"))
        return QStringLiteral("mview");
    if (rawKind == QLatin1String("view"))
        return QStringLiteral("view");
    return QStringLiteral("table");
}

QString kindBadgeShort(const QString& kindKey) {
    if (kindKey == QLatin1String("mview"))
        return QStringLiteral("MV");
    if (kindKey == QLatin1String("view"))
        return QStringLiteral("V");
    return QStringLiteral("T");
}

QString kindLabel(const QString& kindKey) {
    if (kindKey == QLatin1String("mview"))
        return quesail::trText(QStringLiteral("物化视图"));
    if (kindKey == QLatin1String("view"))
        return quesail::trText(QStringLiteral("视图"));
    return quesail::trText(QStringLiteral("表"));
}

struct TableMeta {
    QString schemaPrefix;
    QString shortName;
    QString kindKey;
    QString displayQualified;
    QString pkSummary;
    int indexCount = 0;
    int fkCount = 0;
    int checkCount = 0;
    int triggerCount = 0;
    bool hasPartition = false;
};

struct FkLinkInfo {
    int targetIdx = -1;
    QString targetName;
    QString targetColumn;
    QString constraintName;
    QString onDelete;
    QString onUpdate;
};

struct ReverseFkRef {
    int sourceIdx = -1;
    QString sourceShortName;
    QString sourceDisplayName;
    QString sourceColumn;
    QString targetColumn;
    QString constraintName;
};

struct NavGroup {
    QString title;
    QString description;
    int firstTable = 0;
    QVector<int> tableIndices;
    QStringList headerNotes;
};

QString buildCss(const DictionaryLayout& layout) {
    const auto light = quesail::themeSpecById(QStringLiteral("light")).colors;
    const auto dark = quesail::themeSpecById(QStringLiteral("dark")).colors;
    const auto dc = dictionaryColors(layout.theme);
    const QColor accentLight = dc.accent;
    const QColor accentDark = dc.accent.lighter(145);
    const QColor lightBg(light.bgCanvas);
    const QColor lightSurface(light.bgSurface);
    const QColor lightSubtle(light.bgSubtle);
    const QColor lightBorder(light.border);
    const QColor lightText(light.textPrimary);
    const QColor lightMuted(light.textSecondary);
    const QColor lightSoft(light.textMuted);
    const QColor lightSuccess(light.success);
    const QColor lightWarning(light.warning);
    const QColor lightDanger(light.danger);

    const QColor darkBg(dark.bgCanvas);
    const QColor darkSurface(dark.bgSurface);
    const QColor darkSubtle(dark.bgSubtle);
    const QColor darkBorder(dark.border);
    const QColor darkText(dark.textPrimary);
    const QColor darkMuted(dark.textSecondary);
    const QColor darkSoft(dark.textMuted);
    const QColor darkSuccess(dark.success);
    const QColor darkWarning(dark.warning);
    const QColor darkDanger(dark.danger);

    QString css;
    css.reserve(16384);
    css += QStringLiteral(":root{");
    css += QStringLiteral("--bg:%1;--surface:%2;--surface-alt:%3;--border:%4;--border-soft:%5;")
               .arg(lightBg.name(), lightSurface.name(), lightSubtle.name(),
                    lightBorder.name(), rgbaCss(lightBorder, 0.60));
    css += QStringLiteral("--text:%1;--text-muted:%2;--text-soft:%3;")
               .arg(lightText.name(), lightMuted.name(), lightSoft.name());
    css += QStringLiteral("--accent:%1;--accent-soft:%2;--accent-border:%3;--accent-ink:%4;")
               .arg(accentLight.name(), rgbaCss(accentLight, 0.10),
                    rgbaCss(accentLight, 0.28), lightSurface.name());
    css += QStringLiteral("--topbar-bg:%1;--hover:%2;--code-bg:%3;--shadow-sm:0 1px 2px %4;--shadow-md:0 12px 32px %5;")
               .arg(rgbaCss(lightSurface, 0.90), rgbaCss(accentLight, 0.06),
                    rgbaCss(lightText, 0.05), rgbaCss(lightText, 0.05), rgbaCss(lightText, 0.16));
    css += QStringLiteral("--tbl-bg:%1;--tbl-fg:%2;--view-bg:%3;--view-fg:%4;--mview-bg:%5;--mview-fg:%6;")
               .arg(rgbaCss(accentLight, 0.11), accentLight.name(),
                    rgbaCss(lightSuccess, 0.12), lightSuccess.name(),
                    rgbaCss(lightWarning, 0.14), lightWarning.name());
    css += QStringLiteral("--danger:%1;--danger-bg:%2;--success:%3;--warning:%4;--backdrop:%5;--backdrop-soft:%6;")
               .arg(lightDanger.name(), rgbaCss(lightDanger, 0.10), lightSuccess.name(), lightWarning.name(),
                    rgbaCss(darkBg, 0.45), rgbaCss(darkBg, 0.38));
    css += QStringLiteral("--sidebar-w:284px;--topbar-h:56px;");
    css += QStringLiteral("--font-sans:'PingFang SC','Microsoft YaHei','Noto Sans CJK SC',-apple-system,BlinkMacSystemFont,'Segoe UI',system-ui,sans-serif;");
    css += QStringLiteral("--font-mono:'JetBrains Mono','Menlo','Consolas','DejaVu Sans Mono',ui-monospace,monospace;}");

    css += QStringLiteral("[data-theme=\"dark\"]{");
    css += QStringLiteral("--bg:%1;--surface:%2;--surface-alt:%3;--border:%4;--border-soft:%5;")
               .arg(darkBg.name(), darkSurface.name(), darkSubtle.name(),
                    darkBorder.name(), rgbaCss(darkBorder, 0.58));
    css += QStringLiteral("--text:%1;--text-muted:%2;--text-soft:%3;")
               .arg(darkText.name(), darkMuted.name(), darkSoft.name());
    css += QStringLiteral("--accent:%1;--accent-soft:%2;--accent-border:%3;--accent-ink:%4;")
               .arg(accentDark.name(), rgbaCss(accentDark, 0.16),
                    rgbaCss(accentDark, 0.36), darkBg.name());
    css += QStringLiteral("--topbar-bg:%1;--hover:%2;--code-bg:%3;--shadow-sm:0 1px 2px %4;--shadow-md:0 16px 40px %5;")
               .arg(rgbaCss(darkSurface, 0.90), rgbaCss(accentDark, 0.10),
                    rgbaCss(darkText, 0.08), rgbaCss(darkBg, 0.45), rgbaCss(darkBg, 0.65));
    css += QStringLiteral("--tbl-bg:%1;--tbl-fg:%2;--view-bg:%3;--view-fg:%4;--mview-bg:%5;--mview-fg:%6;")
               .arg(rgbaCss(accentDark, 0.16), accentDark.name(),
                    rgbaCss(darkSuccess, 0.18), darkSuccess.name(),
                    rgbaCss(darkWarning, 0.18), darkWarning.name());
    css += QStringLiteral("--danger:%1;--danger-bg:%2;--success:%3;--warning:%4;--backdrop:%5;--backdrop-soft:%6;}")
               .arg(darkDanger.name(), rgbaCss(darkDanger, 0.16), darkSuccess.name(), darkWarning.name(),
                    rgbaCss(darkBg, 0.62), rgbaCss(darkBg, 0.50));

    css += QStringLiteral(
        "*,*::before,*::after{box-sizing:border-box}"
        "html{scroll-behavior:smooth;font-size:14px}"
        "body{margin:0;background:var(--bg);color:var(--text);font-family:var(--font-sans);line-height:1.58;-webkit-font-smoothing:antialiased}"
        "a{color:var(--accent);text-decoration:none}"
        "a:hover{text-decoration:underline}"
        "code{font-family:var(--font-mono);font-size:12.5px;background:var(--code-bg);padding:2px 6px;border-radius:5px;color:var(--text);word-break:break-word}"
        ".topbar{position:sticky;top:0;z-index:40;height:var(--topbar-h);display:flex;align-items:center;gap:12px;padding:0 16px;background:var(--topbar-bg);backdrop-filter:blur(12px);border-bottom:1px solid var(--border)}"
        ".brand{display:flex;align-items:center;gap:10px;min-width:0;flex:0 1 auto;color:var(--text)}"
        ".brand:hover{text-decoration:none}"
        ".brand-mark{width:28px;height:28px;border-radius:8px;background:var(--accent);color:var(--accent-ink);display:inline-flex;align-items:center;justify-content:center;flex:none;font-weight:700;font-size:13px;overflow:hidden}"
        ".brand-mark img{width:100%;height:100%;object-fit:contain;background:var(--surface)}"
        ".brand-title{font-weight:700;font-size:15px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;max-width:260px}"
        ".version-pill{font-size:11.5px;color:var(--text-muted);background:var(--surface-alt);border:1px solid var(--border-soft);border-radius:999px;padding:2px 9px;white-space:nowrap;max-width:220px;overflow:hidden;text-overflow:ellipsis}"
        ".search-trigger{margin:0 auto;display:flex;align-items:center;gap:8px;width:min(380px,42vw);height:34px;padding:0 12px;border-radius:9px;border:1px solid var(--border);background:var(--surface);color:var(--text-muted);cursor:pointer;font-family:inherit;font-size:13px;transition:border-color .15s,box-shadow .15s}"
        ".search-trigger:hover{border-color:var(--accent);box-shadow:0 0 0 3px var(--accent-soft)}"
        ".search-trigger span.label{flex:1;text-align:left;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}"
        ".kbd{font-family:var(--font-mono);font-size:11px;padding:1px 6px;border-radius:5px;border:1px solid var(--border);background:var(--surface-alt);color:var(--text-muted)}"
        ".topbar-actions{display:flex;align-items:center;gap:6px;flex:none}"
        ".icon-btn{display:inline-flex;align-items:center;justify-content:center;gap:5px;height:32px;min-width:32px;padding:0 8px;border-radius:8px;border:1px solid transparent;background:transparent;color:var(--text-muted);cursor:pointer;font-family:inherit;font-size:12.5px;transition:background .15s,color .15s,border-color .15s}"
        ".icon-btn:hover{background:var(--hover);color:var(--text);border-color:var(--border-soft)}"
        ".icon-btn svg,.search-trigger svg{width:16px;height:16px;flex:none;stroke:currentColor;fill:none;stroke-width:1.8;stroke-linecap:round;stroke-linejoin:round}"
        ".shell{display:flex;min-height:calc(100vh - var(--topbar-h));position:relative}"
        ".sidebar{width:var(--sidebar-w);flex:none;position:sticky;top:var(--topbar-h);height:calc(100vh - var(--topbar-h));background:var(--surface);border-right:1px solid var(--border);display:flex;flex-direction:column;overflow:hidden;z-index:30}"
        ".shell.sidebar-collapsed .sidebar{display:none}"
        ".sidebar-resizer{width:5px;cursor:col-resize;position:absolute;top:0;right:-2px;bottom:0;z-index:5;background:transparent;transition:background .15s}"
        ".sidebar-resizer:hover,.sidebar-resizer.dragging{background:var(--accent-border)}"
        ".sidebar-head{padding:12px 12px 10px;border-bottom:1px solid var(--border-soft);display:flex;flex-direction:column;gap:9px}"
        ".sidebar-filter{width:100%;height:32px;padding:0 10px;border-radius:8px;border:1px solid var(--border);background:var(--bg);color:var(--text);font-family:inherit;font-size:12.5px;outline:none}"
        ".sidebar-filter:focus{border-color:var(--accent);box-shadow:0 0 0 3px var(--accent-soft)}"
        ".kind-pills{display:flex;flex-wrap:wrap;gap:5px}"
        ".kind-pill{display:inline-flex;align-items:center;gap:4px;padding:2px 8px;border-radius:999px;border:1px solid var(--border-soft);background:var(--surface-alt);color:var(--text-muted);font-family:inherit;font-size:11.5px;cursor:pointer;transition:all .15s}"
        ".kind-pill:hover{border-color:var(--accent-border);color:var(--text)}"
        ".kind-pill.active{background:var(--accent);border-color:var(--accent);color:var(--accent-ink);font-weight:600}"
        ".sidebar-scroll{flex:1;overflow-y:auto;padding:10px 8px 24px}"
        ".nav-quick{display:flex;flex-direction:column;gap:2px;margin-bottom:10px;padding-bottom:10px;border-bottom:1px solid var(--border-soft)}"
        ".nav-link,.nav-item{display:flex;align-items:center;gap:7px;padding:6px 8px;border-radius:7px;color:var(--text-muted);font-size:12.5px;line-height:1.35;transition:background .12s,color .12s}"
        ".nav-link:hover,.nav-item:hover{background:var(--hover);color:var(--text);text-decoration:none}"
        ".nav-link.active,.nav-item.active{background:var(--accent-soft);color:var(--accent);font-weight:600}"
        ".nav-group{margin-bottom:6px}"
        ".nav-group-btn{width:100%;display:flex;align-items:center;gap:6px;padding:6px 6px;border:0;background:transparent;color:var(--text);font-family:inherit;font-size:12px;font-weight:700;cursor:pointer;text-align:left;border-radius:6px}"
        ".nav-group-btn:hover{background:var(--hover)}"
        ".nav-group-btn .caret{display:inline-block;width:12px;font-size:11px;color:var(--text-soft);transition:transform .15s}"
        ".nav-group.collapsed .caret{transform:rotate(-90deg)}"
        ".nav-group.collapsed .nav-group-list{display:none}"
        ".nav-group-title{flex:1;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}"
        ".nav-group-count{font-size:11px;font-weight:600;color:var(--text-soft);background:var(--surface-alt);border-radius:999px;padding:1px 6px}"
        ".nav-group-list{display:flex;flex-direction:column;gap:1px;padding:2px 0 4px 6px}"
        ".nav-item-name{flex:1;min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}"
        ".nav-item-cols{font-size:11px;color:var(--text-soft);font-variant-numeric:tabular-nums}"
        ".nav-item.hidden{display:none}"
        ".nav-empty{padding:16px 10px;text-align:center;color:var(--text-soft);font-size:12.5px;display:none}"
        ".kind-dot{display:inline-flex;align-items:center;justify-content:center;min-width:20px;height:17px;padding:0 4px;border-radius:4px;font-size:10px;font-weight:700;letter-spacing:.02em;flex:none}"
        ".kind-table{background:var(--tbl-bg);color:var(--tbl-fg)}"
        ".kind-view{background:var(--view-bg);color:var(--view-fg)}"
        ".kind-mview{background:var(--mview-bg);color:var(--mview-fg)}"
        ".content{flex:1;min-width:0;padding:24px 28px 80px}"
        ".container{max-width:1120px;margin:0 auto;display:flex;flex-direction:column;gap:20px}"
        ".hero-card{background:var(--surface);border:1px solid var(--border);border-radius:14px;overflow:hidden;box-shadow:var(--shadow-sm)}"
        ".hero-stripe{height:4px;background:var(--accent)}"
        ".hero-body{padding:22px 26px 24px}"
        ".hero-eyebrow{font-size:12px;color:var(--accent);font-weight:600;margin-bottom:6px}"
        ".hero-title{margin:0;font-size:26px;font-weight:800;letter-spacing:-0.02em;color:var(--text);line-height:1.25}"
        ".hero-subtitle{margin:6px 0 0;font-size:14.5px;color:var(--text-muted)}"
        ".hero-meta{display:flex;flex-wrap:wrap;gap:8px 16px;margin-top:14px;font-size:12.5px;color:var(--text-muted)}"
        ".hero-notes{margin-top:12px;padding:10px 14px;border-left:3px solid var(--accent);background:var(--accent-soft);border-radius:0 8px 8px 0;font-size:13px;color:var(--text)}"
        ".stats-grid{display:grid;grid-template-columns:repeat(4,minmax(0,1fr));gap:12px;margin-top:18px}"
        ".stat-card{background:var(--surface-alt);border:1px solid var(--border-soft);border-radius:10px;padding:13px 15px}"
        ".stat-value{font-size:22px;font-weight:800;color:var(--text);font-variant-numeric:tabular-nums;line-height:1.2}"
        ".stat-label{font-size:12px;color:var(--text-muted);margin-top:3px}"
        ".stat-sub{font-size:11.5px;color:var(--text-soft);margin-top:2px}"
        ".panel-card{background:var(--surface);border:1px solid var(--border);border-radius:12px;padding:18px 22px;box-shadow:var(--shadow-sm);scroll-margin-top:72px}"
        ".panel-title{margin:0 0 10px;font-size:15.5px;font-weight:700;color:var(--text);display:flex;align-items:center;gap:8px}"
        "details.panel-card>summary{cursor:pointer;list-style:none;font-size:15px;font-weight:700;color:var(--text);display:flex;align-items:center;gap:8px;user-select:none}"
        "details.panel-card>summary::-webkit-details-marker{display:none}"
        "details.panel-card>summary::before{content:'▾';color:var(--text-soft);font-size:12px;transition:transform .15s}"
        "details.panel-card:not([open])>summary::before{transform:rotate(-90deg)}"
        "details.panel-card[open]>summary{margin-bottom:12px}"
        ".section-banner{padding:12px 16px;border-left:4px solid var(--accent);background:var(--surface);border-top:1px solid var(--border-soft);border-right:1px solid var(--border-soft);border-bottom:1px solid var(--border-soft);border-radius:0 10px 10px 0;margin-top:8px;scroll-margin-top:72px}"
        ".section-banner h2{margin:0;font-size:18px;font-weight:750;color:var(--text)}"
        ".section-banner p{margin:4px 0 0;font-size:13px;color:var(--text-muted)}"
        ".obj-card{background:var(--surface);border:1px solid var(--border);border-radius:12px;overflow:hidden;box-shadow:var(--shadow-sm);scroll-margin-top:72px;transition:border-color .2s,box-shadow .2s}"
        ".obj-card.focused{border-color:var(--accent);box-shadow:0 0 0 3px var(--accent-soft)}"
        ".obj-head{padding:15px 18px 13px;border-bottom:1px solid var(--border-soft);display:flex;align-items:flex-start;justify-content:space-between;gap:12px;flex-wrap:wrap}"
        ".obj-title-wrap{display:flex;align-items:center;flex-wrap:wrap;gap:8px;min-width:0}"
        ".obj-kind-pill{display:inline-flex;align-items:center;padding:2px 8px;border-radius:6px;font-size:11.5px;font-weight:700}"
        ".obj-name{margin:0;font-size:17px;font-weight:750;letter-spacing:-0.01em;word-break:break-word}"
        ".obj-schema{color:var(--text-soft);font-weight:500}"
        ".obj-tools{display:flex;align-items:center;gap:4px;margin-left:2px}"
        ".mini-btn{height:24px;padding:0 8px;border-radius:6px;border:1px solid var(--border-soft);background:var(--surface-alt);color:var(--text-muted);font-family:inherit;font-size:11.5px;cursor:pointer;transition:all .12s;white-space:nowrap}"
        ".mini-btn:hover{border-color:var(--accent-border);color:var(--accent);background:var(--accent-soft)}"
        ".obj-meta{display:flex;align-items:center;flex-wrap:wrap;gap:6px}"
        ".meta-pill{font-size:11.5px;color:var(--text-muted);background:var(--surface-alt);border:1px solid var(--border-soft);border-radius:999px;padding:2px 9px;white-space:nowrap}"
        ".obj-comment{padding:10px 18px;background:var(--surface-alt);border-bottom:1px solid var(--border-soft);font-size:13px;color:var(--text-muted)}"
        ".ref-by-bar{padding:8px 18px;border-bottom:1px solid var(--border-soft);display:flex;align-items:center;flex-wrap:wrap;gap:6px;font-size:12px;color:var(--text-muted)}"
        ".ref-pill{display:inline-flex;align-items:center;gap:4px;padding:2px 9px;border-radius:999px;background:var(--accent-soft);border:1px solid var(--accent-border);color:var(--accent);font-size:11.5px;font-weight:600;transition:background .12s}"
        ".ref-pill:hover{text-decoration:none;filter:brightness(0.95)}"
        ".table-wrap{width:100%;overflow-x:auto}"
        "table.dict-table{width:100%;border-collapse:collapse;font-size:13px}"
        "table.dict-table thead th{background:var(--surface-alt);color:var(--text-muted);font-size:11.5px;font-weight:700;letter-spacing:.02em;text-align:left;padding:9px 14px;border-bottom:1px solid var(--border);white-space:nowrap}"
        "table.dict-table tbody td{padding:9px 14px;border-bottom:1px solid var(--border-soft);vertical-align:top;color:var(--text)}"
        "table.dict-table tbody tr:last-child td{border-bottom:0}"
        "table.dict-table tbody tr:hover td{background:var(--hover)}"
        "table.dict-table td.idx-col{width:46px;color:var(--text-soft);font-variant-numeric:tabular-nums;font-size:12px}"
        "table.dict-table td.col-name{font-weight:650;white-space:nowrap}"
        "table.dict-table td.col-comment{color:var(--text-muted);min-width:160px}"
        "table.dict-table tr.row-pulse td{animation:rowPulse 2.2s ease-out}"
        "@keyframes rowPulse{0%{background:var(--accent-soft)}100%{background:transparent}}"
        ".muted-dash{color:var(--text-soft)}"
        ".badge-group{display:flex;flex-wrap:wrap;gap:4px;align-items:center}"
        ".c-badge{display:inline-flex;align-items:center;padding:1px 7px;border-radius:5px;font-size:11px;font-weight:700;line-height:1.5;white-space:nowrap}"
        ".b-pk{background:var(--accent-soft);color:var(--accent);border:1px solid var(--accent-border)}"
        ".b-fk{background:var(--mview-bg);color:var(--mview-fg);border:1px solid var(--border-soft);cursor:pointer}"
        ".b-fk:hover{text-decoration:none;filter:brightness(0.95)}"
        ".b-nn{background:var(--danger-bg);color:var(--danger)}"
        ".b-null{background:var(--surface-alt);color:var(--text-soft)}"
        ".b-uniq{background:var(--view-bg);color:var(--view-fg)}"
        ".sub-section{border-top:1px solid var(--border);background:var(--bg)}"
        ".sub-tabs{display:flex;flex-wrap:wrap;gap:6px;padding:10px 18px 0}"
        ".sub-tab{display:inline-flex;align-items:center;gap:6px;padding:5px 11px;border-radius:8px 8px 0 0;border:1px solid transparent;border-bottom:0;background:transparent;color:var(--text-muted);font-family:inherit;font-size:12.5px;font-weight:600;cursor:pointer}"
        ".sub-tab:hover{color:var(--text)}"
        ".sub-tab.active{background:var(--surface);border-color:var(--border);color:var(--accent);position:relative;top:1px}"
        ".sub-tab .cnt{font-size:11px;padding:0 5px;border-radius:999px;background:var(--surface-alt);color:var(--text-muted)}"
        ".sub-panel{display:none;background:var(--surface);border-top:1px solid var(--border)}"
        ".sub-panel.active{display:block}"
        ".sub-panel-print-title{display:none;margin:0;padding:10px 14px 6px;font-size:12.5px;font-weight:700;color:var(--text-muted)}"
        ".part-meta{padding:10px 14px;display:flex;flex-wrap:wrap;gap:8px;border-bottom:1px solid var(--border-soft);background:var(--surface-alt)}"
        ".site-footer{margin-top:8px;padding:14px 4px 0;border-top:1px solid var(--border);display:flex;flex-wrap:wrap;justify-content:space-between;gap:8px;font-size:12px;color:var(--text-soft)}"
        ".modal-backdrop{position:fixed;inset:0;z-index:80;background:var(--backdrop);display:none;align-items:flex-start;justify-content:center;padding:10vh 16px 24px}"
        ".modal-backdrop.open{display:flex}"
        ".modal{width:min(640px,100%);background:var(--surface);border:1px solid var(--border);border-radius:14px;box-shadow:var(--shadow-md);overflow:hidden;display:flex;flex-direction:column;max-height:74vh}"
        ".modal-search-wrap{display:flex;align-items:center;gap:10px;padding:12px 16px;border-bottom:1px solid var(--border)}"
        ".modal-search{flex:1;border:0;outline:none;background:transparent;color:var(--text);font-family:inherit;font-size:15px}"
        ".modal-results{overflow-y:auto;padding:8px;display:flex;flex-direction:column;gap:2px}"
        ".search-hit{width:100%;display:flex;align-items:center;gap:10px;padding:9px 11px;border-radius:8px;border:0;background:transparent;color:var(--text);font-family:inherit;text-align:left;cursor:pointer}"
        ".search-hit:hover,.search-hit.active{background:var(--accent-soft)}"
        ".search-hit-main{flex:1;min-width:0;display:flex;flex-direction:column;gap:2px}"
        ".search-hit-title{font-weight:650;font-size:13.5px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}"
        ".search-hit-sub{font-size:12px;color:var(--text-muted);overflow:hidden;text-overflow:ellipsis;white-space:nowrap}"
        ".search-empty{padding:28px 16px;text-align:center;color:var(--text-soft);font-size:13px}"
        ".modal-foot{padding:8px 16px;border-top:1px solid var(--border-soft);background:var(--surface-alt);font-size:11.5px;color:var(--text-soft);display:flex;gap:14px;flex-wrap:wrap}"
        ".fab-stack{position:fixed;right:20px;bottom:22px;z-index:35;display:flex;flex-direction:column;gap:8px;align-items:flex-end}"
        ".fab-btn{display:none;align-items:center;gap:6px;height:36px;padding:0 13px;border-radius:999px;border:1px solid var(--border);background:var(--surface);color:var(--text);box-shadow:var(--shadow-sm);cursor:pointer;font-family:inherit;font-size:12.5px;font-weight:600}"
        ".fab-btn.visible{display:inline-flex}"
        ".fab-btn:hover{border-color:var(--accent);color:var(--accent)}"
        ".toast{position:fixed;left:50%;bottom:24px;transform:translateX(-50%) translateY(16px);opacity:0;pointer-events:none;z-index:90;background:var(--text);color:var(--surface);padding:8px 16px;border-radius:999px;font-size:12.5px;font-weight:600;transition:opacity .18s,transform .18s}"
        ".toast.show{opacity:1;transform:translateX(-50%) translateY(0)}"
        ".drawer-backdrop{display:none;position:fixed;inset:0;z-index:25;background:var(--backdrop-soft)}"
        "@media (max-width:960px){"
        ".stats-grid{grid-template-columns:repeat(2,minmax(0,1fr))}"
        ".content{padding:16px 14px 72px}"
        ".version-pill{display:none}"
        ".sidebar{position:fixed;left:0;top:var(--topbar-h);bottom:0;transform:translateX(-100%);transition:transform .2s ease;box-shadow:var(--shadow-md)}"
        ".shell.mobile-open .sidebar{transform:translateX(0);display:flex}"
        ".shell.mobile-open .drawer-backdrop{display:block}"
        ".sidebar-resizer{display:none}"
        "}"
        "@media (max-width:560px){.stats-grid{grid-template-columns:1fr}.search-trigger span.label,.search-trigger .kbd{display:none}.search-trigger{width:36px;padding:0;justify-content:center}}"
        "@media print{"
        ".topbar,.sidebar,.drawer-backdrop,.fab-stack,.modal-backdrop,.toast,.obj-tools,.sub-tabs{display:none!important}"
        "body{background:none;color:var(--text)}"
        ".content{padding:0}"
        ".container{max-width:none;gap:14px}"
        ".hero-card,.panel-card,.obj-card{box-shadow:none;break-inside:avoid-page;border-radius:8px}"
        ".sub-panel{display:block!important}"
        ".sub-panel-print-title{display:block!important}"
        "details.panel-card{display:block}"
        "}");
    return css;
}

QString buildScript(const QString& copyOkMsg,
                    const QString& copyFailMsg,
                    const QString& noResultsMsg,
                    const QString& backLabel,
                    const QString& colHitLabel,
                    const QString& tableHitLabel) {
    QString js;
    js.reserve(12288);
    js += QStringLiteral("(function(){\n'use strict';\n");
    js += QStringLiteral("var COPY_OK=%1,COPY_FAIL=%2,NO_RES=%3,BACK_LBL=%4,COL_HIT=%5,TBL_HIT=%6;\n")
              .arg(QString::fromUtf8(QJsonDocument(QJsonArray{copyOkMsg}).toJson(QJsonDocument::Compact)).mid(1).chopped(1),
                   QString::fromUtf8(QJsonDocument(QJsonArray{copyFailMsg}).toJson(QJsonDocument::Compact)).mid(1).chopped(1),
                   QString::fromUtf8(QJsonDocument(QJsonArray{noResultsMsg}).toJson(QJsonDocument::Compact)).mid(1).chopped(1),
                   QString::fromUtf8(QJsonDocument(QJsonArray{backLabel}).toJson(QJsonDocument::Compact)).mid(1).chopped(1),
                   QString::fromUtf8(QJsonDocument(QJsonArray{colHitLabel}).toJson(QJsonDocument::Compact)).mid(1).chopped(1),
                   QString::fromUtf8(QJsonDocument(QJsonArray{tableHitLabel}).toJson(QJsonDocument::Compact)).mid(1).chopped(1));
    js += QStringLiteral(
        "var root=document.documentElement,shell=document.getElementById('shell');\n"
        "var toastEl=document.getElementById('toast'),toastTimer=null;\n"
        "function showToast(msg){if(!toastEl)return;toastEl.textContent=msg;toastEl.classList.add('show');clearTimeout(toastTimer);toastTimer=setTimeout(function(){toastEl.classList.remove('show');},1800);}\n"
        "function copyText(text){if(!text)return;if(navigator.clipboard&&navigator.clipboard.writeText){navigator.clipboard.writeText(text).then(function(){showToast(COPY_OK);},function(){fallbackCopy(text);});}else{fallbackCopy(text);}}\n"
        "function fallbackCopy(text){try{var ta=document.createElement('textarea');ta.value=text;ta.style.position='fixed';ta.style.opacity='0';document.body.appendChild(ta);ta.select();document.execCommand('copy');document.body.removeChild(ta);showToast(COPY_OK);}catch(e){showToast(COPY_FAIL);}}\n"
        "try{var savedTheme=localStorage.getItem('quesail-dict-theme');if(savedTheme==='dark'||savedTheme==='light'){root.setAttribute('data-theme',savedTheme);}}catch(e){}\n"
        "var themeBtn=document.getElementById('themeToggle');\n"
        "if(themeBtn){themeBtn.addEventListener('click',function(){var next=root.getAttribute('data-theme')==='dark'?'light':'dark';root.setAttribute('data-theme',next);try{localStorage.setItem('quesail-dict-theme',next);}catch(e){}});}\n"
        "var sidebarBtn=document.getElementById('sidebarToggle'),drawerBackdrop=document.getElementById('drawerBackdrop');\n"
        "function isMobile(){return window.innerWidth<=960;}\n"
        "if(sidebarBtn){sidebarBtn.addEventListener('click',function(){if(isMobile()){shell.classList.toggle('mobile-open');}else{shell.classList.toggle('sidebar-collapsed');}});}\n"
        "if(drawerBackdrop){drawerBackdrop.addEventListener('click',function(){shell.classList.remove('mobile-open');});}\n"
        "var printBtn=document.getElementById('printBtn');\n"
        "if(printBtn){printBtn.addEventListener('click',function(){window.print();});}\n"
        "var resizer=document.getElementById('sidebarResizer');\n"
        "if(resizer){var drag=false;resizer.addEventListener('mousedown',function(e){drag=true;resizer.classList.add('dragging');e.preventDefault();});\n"
        "document.addEventListener('mousemove',function(e){if(!drag)return;var w=Math.max(210,Math.min(460,e.clientX));root.style.setProperty('--sidebar-w',w+'px');});\n"
        "document.addEventListener('mouseup',function(){if(drag){drag=false;resizer.classList.remove('dragging');}});}\n"
        "document.querySelectorAll('.nav-group-btn').forEach(function(btn){btn.addEventListener('click',function(){btn.parentElement.classList.toggle('collapsed');});});\n"
        "var navFilter=document.getElementById('sidebarFilter'),kindPills=document.querySelectorAll('.kind-pill'),activeKind='all',navEmpty=document.getElementById('navEmpty');\n"
        "function applyNavFilter(){var q=(navFilter?navFilter.value:'').trim().toLowerCase(),shown=0;\n"
        "document.querySelectorAll('.nav-group').forEach(function(group){var gShown=0;\n"
        "group.querySelectorAll('.nav-item').forEach(function(item){var k=item.getAttribute('data-kind')||'table';var hay=(item.getAttribute('data-search')||'').toLowerCase();\n"
        "var ok=(activeKind==='all'||k===activeKind)&&(!q||hay.indexOf(q)!==-1);\n"
        "item.classList.toggle('hidden',!ok);if(ok){gShown++;shown++;}});\n"
        "group.style.display=gShown>0?'':'none';var cnt=group.querySelector('.nav-group-count');if(cnt){cnt.textContent=String(gShown);}\n"
        "if(q&&gShown>0){group.classList.remove('collapsed');}});\n"
        "if(navEmpty){navEmpty.style.display=shown===0?'block':'none';}}\n"
        "var filterTimer=null;if(navFilter){navFilter.addEventListener('input',function(){clearTimeout(filterTimer);filterTimer=setTimeout(applyNavFilter,80);});}\n"
        "kindPills.forEach(function(p){p.addEventListener('click',function(){kindPills.forEach(function(x){x.classList.remove('active');});p.classList.add('active');activeKind=p.getAttribute('data-kind')||'all';applyNavFilter();});});\n"
        "var backStack=[],backBtn=document.getElementById('backFab'),topBtn=document.getElementById('topFab');\n"
        "function updateBackBtn(){if(!backBtn)return;if(backStack.length>0){backBtn.classList.add('visible');backBtn.textContent=BACK_LBL;}else{backBtn.classList.remove('visible');}}\n"
        "function currentVisibleObjectId(){var cards=document.querySelectorAll('.obj-card'),best=null,bestDist=1e9;\n"
        "for(var i=0;i<cards.length;i++){var r=cards[i].getBoundingClientRect();var d=Math.abs(r.top-84);if(r.bottom>84&&d<bestDist){bestDist=d;best=cards[i].id;}}return best;}\n"
        "function pulseEl(el){if(!el)return;el.classList.remove('row-pulse','focused');void el.offsetWidth;el.classList.add(el.classList.contains('obj-card')?'focused':'row-pulse');setTimeout(function(){el.classList.remove('focused');},2000);}\n"
        "function jumpToId(id,pushBack,fromId){var target=document.getElementById(id);if(!target)return;if(pushBack){var src=fromId||currentVisibleObjectId();if(src&&src!==id){backStack.push(src);if(backStack.length>20)backStack.shift();updateBackBtn();}}\n"
        "if(isMobile())shell.classList.remove('mobile-open');\n"
        "target.scrollIntoView({behavior:'smooth',block:target.classList.contains('obj-card')?'start':'center'});\n"
        "try{history.pushState(null,'','#'+id);}catch(e){}\n"
        "pulseEl(target);}\n"
        "if(backBtn){backBtn.addEventListener('click',function(){var prev=backStack.pop();updateBackBtn();if(prev)jumpToId(prev,false);});}\n"
        "if(topBtn){topBtn.addEventListener('click',function(){window.scrollTo({top:0,behavior:'smooth'});});}\n"
        "window.addEventListener('scroll',function(){if(topBtn){topBtn.classList.toggle('visible',window.scrollY>360);}},{passive:true});\n"
        "document.addEventListener('click',function(e){var a=e.target.closest('a[data-jump]');if(a){e.preventDefault();jumpToId(a.getAttribute('data-jump'),a.hasAttribute('data-push-back'),a.getAttribute('data-from'));return;}\n"
        "var cp=e.target.closest('[data-copy]');if(cp){e.preventDefault();copyText(cp.getAttribute('data-copy'));return;}\n"
        "var lk=e.target.closest('[data-copy-link]');if(lk){e.preventDefault();var base=location.href.split('#')[0];copyText(base+'#'+lk.getAttribute('data-copy-link'));return;}\n"
        "var md=e.target.closest('[data-copy-md]');if(md){e.preventDefault();var card=document.getElementById(md.getAttribute('data-copy-md'));if(card){copyText(buildMarkdown(card));}return;}\n"
        "var tab=e.target.closest('.sub-tab');if(tab){var box=tab.closest('.sub-section');if(!box)return;var targetPanel=tab.getAttribute('data-panel');\n"
        "box.querySelectorAll('.sub-tab').forEach(function(t){t.classList.toggle('active',t===tab);});\n"
        "box.querySelectorAll('.sub-panel').forEach(function(p){p.classList.toggle('active',p.getAttribute('data-panel')===targetPanel);});}});\n"
        "function buildMarkdown(card){var name=card.getAttribute('data-full-name')||card.id;var lines=['### '+name,''];var rows=card.querySelectorAll('table.cols-table tbody tr');\n"
        "lines.push('| # | Field | Type | Constraints | Default | Comment |');lines.push('| --- | --- | --- | --- | --- | --- |');\n"
        "rows.forEach(function(tr){var tds=tr.querySelectorAll('td');var vals=[];for(var i=0;i<tds.length;i++){vals.push((tds[i].textContent||'').replace(/\\s+/g,' ').trim().replace(/\\|/g,'\\\\|'));}while(vals.length<6)vals.push('');lines.push('| '+vals.join(' | ')+' |');});return lines.join('\\n');}\n"
        "var navMap={};document.querySelectorAll('.nav-item[data-target],.nav-link[data-target]').forEach(function(el){navMap[el.getAttribute('data-target')]=el;});\n"
        "var activeNav=null;function setActiveNav(id){if(activeNav===navMap[id])return;if(activeNav)activeNav.classList.remove('active');activeNav=navMap[id]||null;if(activeNav){activeNav.classList.add('active');var g=activeNav.closest('.nav-group');if(g&&g.classList.contains('collapsed'))g.classList.remove('collapsed');try{activeNav.scrollIntoView({block:'nearest'});}catch(e){}}}\n"
        "if('IntersectionObserver' in window){var io=new IntersectionObserver(function(entries){var visible=entries.filter(function(en){return en.isIntersecting;}).sort(function(a,b){return a.boundingClientRect.top-b.boundingClientRect.top;});if(visible.length>0){setActiveNav(visible[0].target.id);}},{rootMargin:'-64px 0px -65% 0px',threshold:0});\n"
        "document.querySelectorAll('.obj-card,#overview,#introduction,#contents').forEach(function(el){io.observe(el);});}\n"
        "var searchDataEl=document.getElementById('dict-search-data'),searchData=[];\n"
        "try{if(searchDataEl){searchData=JSON.parse(searchDataEl.textContent||'[]');}}catch(e){searchData=[];}\n"
        "var modal=document.getElementById('searchModal'),modalInput=document.getElementById('modalSearch'),modalResults=document.getElementById('modalResults'),searchOpenBtn=document.getElementById('searchTrigger');\n"
        "var hits=[],selectedHit=0,searchTimer=null;\n"
        "function openSearch(){if(!modal)return;modal.classList.add('open');if(modalInput){modalInput.focus();modalInput.select();}renderHits();}\n"
        "function closeSearch(){if(!modal)return;modal.classList.remove('open');}\n"
        "function computeHits(q){var out=[];q=(q||'').trim().toLowerCase();var limit=45;\n"
        "for(var i=0;i<searchData.length&&out.length<limit;i++){var t=searchData[i];var tn=(t.n||'').toLowerCase(),tc=(t.c||'').toLowerCase();\n"
        "if(!q||tn.indexOf(q)!==-1||tc.indexOf(q)!==-1){out.push({id:'object-'+t.i,kind:t.k,badge:t.b,title:t.n,sub:t.c||TBL_HIT});}}\n"
        "if(q){for(var i=0;i<searchData.length&&out.length<limit;i++){var t=searchData[i];var cols=t.f||[];\n"
        "for(var j=0;j<cols.length&&out.length<limit;j++){var f=cols[j];var fn=(f[0]||'').toLowerCase(),ft=(f[1]||'').toLowerCase(),fc=(f[2]||'').toLowerCase();\n"
        "if(fn.indexOf(q)!==-1||ft.indexOf(q)!==-1||fc.indexOf(q)!==-1){out.push({id:'obj-'+t.i+'-col-'+j,kind:t.k,badge:t.b,title:t.n+'.'+f[0],sub:f[1]+(f[2]?' · '+f[2]:' · '+COL_HIT)});}}}}\n"
        "return out;}\n"
        "function renderHits(){if(!modalResults)return;hits=computeHits(modalInput?modalInput.value:'');selectedHit=0;modalResults.textContent='';\n"
        "if(hits.length===0){var emp=document.createElement('div');emp.className='search-empty';emp.textContent=NO_RES;modalResults.appendChild(emp);return;}\n"
        "hits.forEach(function(h,idx){var btn=document.createElement('button');btn.type='button';btn.className='search-hit'+(idx===0?' active':'');\n"
        "var dot=document.createElement('span');dot.className='kind-dot kind-'+h.kind;dot.textContent=h.badge;\n"
        "var main=document.createElement('span');main.className='search-hit-main';\n"
        "var tt=document.createElement('span');tt.className='search-hit-title';tt.textContent=h.title;\n"
        "var sub=document.createElement('span');sub.className='search-hit-sub';sub.textContent=h.sub;\n"
        "main.appendChild(tt);main.appendChild(sub);btn.appendChild(dot);btn.appendChild(main);\n"
        "btn.addEventListener('mouseenter',function(){selectedHit=idx;highlightHit();});\n"
        "btn.addEventListener('click',function(){closeSearch();jumpToId(h.id,true);});\n"
        "modalResults.appendChild(btn);});}\n"
        "function highlightHit(){if(!modalResults)return;var items=modalResults.querySelectorAll('.search-hit');items.forEach(function(el,idx){el.classList.toggle('active',idx===selectedHit);if(idx===selectedHit){try{el.scrollIntoView({block:'nearest'});}catch(e){}}});}\n"
        "if(searchOpenBtn){searchOpenBtn.addEventListener('click',openSearch);}\n"
        "if(modal){modal.addEventListener('click',function(e){if(e.target===modal)closeSearch();});}\n"
        "if(modalInput){modalInput.addEventListener('input',function(){clearTimeout(searchTimer);searchTimer=setTimeout(renderHits,60);});\n"
        "modalInput.addEventListener('keydown',function(e){if(e.key==='ArrowDown'){e.preventDefault();if(hits.length){selectedHit=(selectedHit+1)%hits.length;highlightHit();}}\n"
        "else if(e.key==='ArrowUp'){e.preventDefault();if(hits.length){selectedHit=(selectedHit-1+hits.length)%hits.length;highlightHit();}}\n"
        "else if(e.key==='Enter'){e.preventDefault();if(hits[selectedHit]){var id=hits[selectedHit].id;closeSearch();jumpToId(id,true);}}\n"
        "else if(e.key==='Escape'){closeSearch();}});}\n"
        "document.addEventListener('keydown',function(e){var tag=(document.activeElement&&document.activeElement.tagName)||'';var typing=tag==='INPUT'||tag==='TEXTAREA';\n"
        "if((e.metaKey||e.ctrlKey)&&e.key.toLowerCase()==='k'){e.preventDefault();openSearch();}\n"
        "else if(e.key==='/'&&!typing&&!(modal&&modal.classList.contains('open'))){e.preventDefault();openSearch();}\n"
        "else if(e.key==='Escape'&&modal&&modal.classList.contains('open')){closeSearch();}\n"
        "else if(e.key==='['&&!typing&&!(modal&&modal.classList.contains('open'))){if(isMobile())shell.classList.toggle('mobile-open');else shell.classList.toggle('sidebar-collapsed');}});\n"
        "if(location.hash&&location.hash.length>1){var initial=location.hash.slice(1);setTimeout(function(){setActiveNav(initial);},60);}\n"
        "})();");
    return js;
}

} // namespace

QString dictionaryWebHtml(const DatabaseDictionary& dictionary,
                          const DictionaryLayout& layout,
                          const Cancellation& cancel) {
    checkCancel(cancel);
    const int nTables = int(dictionary.tables.size());
    QVector<TableMeta> metas;
    metas.reserve(nTables);
    QHash<QString, int> lookupFull;
    QHash<QString, int> lookupShort;

    int countTable = 0;
    int countView = 0;
    int countMView = 0;
    int totalCols = 0;
    int totalIndexes = 0;
    int totalFks = 0;
    int totalChecks = 0;
    int totalTriggers = 0;
    int totalPartitioned = 0;

    for (int i = 0; i < nTables; ++i) {
        checkCancel(cancel);
        const auto& t = dictionary.tables[i];
        TableMeta m;
        m.kindKey = normalizeKindKey(t.kind);
        if (m.kindKey == QLatin1String("mview"))
            ++countMView;
        else if (m.kindKey == QLatin1String("view"))
            ++countView;
        else
            ++countTable;

        const QStringList parts = splitQualifiedName(t.name);
        if (!t.object.trimmed().isEmpty()) {
            m.shortName = t.object.trimmed();
            if (int(parts.size()) >= 2) {
                QStringList pref = parts;
                pref.removeLast();
                m.schemaPrefix = pref.join(QLatin1Char('.'));
            }
        } else if (int(parts.size()) >= 2) {
            m.shortName = parts.last();
            QStringList pref = parts;
            pref.removeLast();
            m.schemaPrefix = pref.join(QLatin1Char('.'));
        } else {
            m.shortName = parts.isEmpty() ? t.name : parts.last();
        }
        m.displayQualified = m.schemaPrefix.isEmpty()
            ? m.shortName
            : m.schemaPrefix + QLatin1Char('.') + m.shortName;

        QStringList pkCols;
        QVector<QPair<int, QString>> pkOrdered;
        for (const auto& col : t.columns) {
            if (col.primaryKey > 0)
                pkOrdered.append({col.primaryKey, col.name});
        }
        std::sort(pkOrdered.begin(), pkOrdered.end(), [](const auto& a, const auto& b) {
            return a.first < b.first;
        });
        for (const auto& p : pkOrdered)
            pkCols.append(p.second);
        m.pkSummary = pkCols.join(QStringLiteral(", "));

        totalCols += int(t.columns.size());
        for (const auto& obj : t.objects) {
            if (obj.kind == TableObjectKind::Index) ++m.indexCount;
            else if (obj.kind == TableObjectKind::ForeignKey) ++m.fkCount;
            else if (obj.kind == TableObjectKind::Check) ++m.checkCount;
            else if (obj.kind == TableObjectKind::Trigger) ++m.triggerCount;
        }
        totalIndexes += m.indexCount;
        totalFks += m.fkCount;
        totalChecks += m.checkCount;
        totalTriggers += m.triggerCount;
        m.hasPartition = t.partitionSpec.enabled;
        if (m.hasPartition)
            ++totalPartitioned;

        const QString fullKey = normalizeLookupKey(t.name);
        if (!fullKey.isEmpty() && !lookupFull.contains(fullKey))
            lookupFull.insert(fullKey, i);
        const QString dispKey = normalizeLookupKey(m.displayQualified);
        if (!dispKey.isEmpty() && !lookupFull.contains(dispKey))
            lookupFull.insert(dispKey, i);
        const QString shortKey = m.shortName.trimmed().toLower();
        if (!shortKey.isEmpty() && !lookupShort.contains(shortKey))
            lookupShort.insert(shortKey, i);

        metas.append(m);
    }

    // Build bi-directional FK maps
    QVector<QHash<QString, FkLinkInfo>> colFkMap(nTables);
    QVector<QVector<ReverseFkRef>> referencedBy(nTables);
    QVector<QVector<int>> fkTargetByObj(nTables);

    for (int i = 0; i < nTables; ++i) {
        const auto& t = dictionary.tables[i];
        fkTargetByObj[i].resize(int(t.objects.size()));
        fkTargetByObj[i].fill(-1);
        for (int oi = 0; oi < int(t.objects.size()); ++oi) {
            const auto& obj = t.objects[oi];
            if (obj.kind != TableObjectKind::ForeignKey)
                continue;
            const QString refQualified = obj.referenceSchema.trimmed().isEmpty()
                ? obj.referenceTable.trimmed()
                : obj.referenceSchema.trimmed() + QLatin1Char('.') + obj.referenceTable.trimmed();
            const QString normRef = normalizeLookupKey(refQualified);
            int targetIdx = lookupFull.value(normRef, -1);
            if (targetIdx < 0 && !obj.referenceTable.trimmed().isEmpty()) {
                const QString shortRef = unquoteIdent(obj.referenceTable).trimmed().toLower();
                targetIdx = lookupFull.value(shortRef, -1);
                if (targetIdx < 0)
                    targetIdx = lookupShort.value(shortRef, -1);
            }
            fkTargetByObj[i][oi] = targetIdx;
            for (int ci = 0; ci < int(obj.columns.size()); ++ci) {
                const QString srcCol = obj.columns[ci].trimmed();
                const QString refCol = (ci < int(obj.referenceColumns.size()))
                    ? obj.referenceColumns[ci].trimmed()
                    : QString();
                FkLinkInfo info;
                info.targetIdx = targetIdx;
                info.targetName = targetIdx >= 0 ? metas[targetIdx].displayQualified : refQualified;
                info.targetColumn = refCol;
                info.constraintName = obj.name;
                info.onDelete = obj.onDelete;
                info.onUpdate = obj.onUpdate;
                colFkMap[i].insert(srcCol.toLower(), info);
                if (targetIdx >= 0 && targetIdx != i) {
                    ReverseFkRef rev;
                    rev.sourceIdx = i;
                    rev.sourceShortName = metas[i].shortName;
                    rev.sourceDisplayName = metas[i].displayQualified;
                    rev.sourceColumn = srcCol;
                    rev.targetColumn = refCol;
                    rev.constraintName = obj.name;
                    referencedBy[targetIdx].append(rev);
                }
            }
        }
    }

    // Group sections cleanly for sidebar navigation
    QVector<NavGroup> groups;
    if (dictionary.sections.isEmpty()) {
        NavGroup g;
        g.title = dictionary.scope.isEmpty() ? quesail::trText(QStringLiteral("全部对象")) : dictionary.scope;
        for (int i = 0; i < nTables; ++i)
            g.tableIndices.append(i);
        groups.append(g);
    } else {
        int secIdx = 0;
        const int nSec = int(dictionary.sections.size());
        while (secIdx < nSec) {
            const int startTbl = dictionary.sections[secIdx].firstTable;
            // Combine consecutive sections at same firstTable so server-info banner + schema name stay crisp
            NavGroup g;
            g.firstTable = startTbl;
            QVector<int> run;
            while (secIdx < nSec && dictionary.sections[secIdx].firstTable == startTbl) {
                run.append(secIdx);
                ++secIdx;
            }
            const int primarySec = run.last();
            g.title = dictionary.sections[primarySec].title;
            g.description = dictionary.sections[primarySec].description;
            for (int r = 0; r < int(run.size()) - 1; ++r) {
                const auto& s = dictionary.sections[run[r]];
                const QString note = s.description.trimmed().isEmpty()
                    ? s.title
                    : s.title + QStringLiteral(" · ") + s.description.trimmed();
                g.headerNotes.append(note);
            }
            const int nextTbl = (secIdx < nSec) ? dictionary.sections[secIdx].firstTable : nTables;
            for (int ti = qMax(0, startTbl); ti < qMin(nTables, nextTbl); ++ti)
                g.tableIndices.append(ti);
            groups.append(g);
        }
    }

    // Build compact JSON search index
    QJsonArray searchArr;
    for (int i = 0; i < nTables; ++i) {
        const auto& t = dictionary.tables[i];
        const auto& m = metas[i];
        QJsonObject obj;
        obj[QStringLiteral("i")] = i;
        obj[QStringLiteral("n")] = m.displayQualified;
        obj[QStringLiteral("k")] = m.kindKey;
        obj[QStringLiteral("b")] = kindBadgeShort(m.kindKey);
        if (layout.comments && !t.comment.trimmed().isEmpty())
            obj[QStringLiteral("c")] = t.comment.trimmed().left(240);
        QJsonArray colsArr;
        for (const auto& col : t.columns) {
            QJsonArray entry;
            entry.append(col.name);
            entry.append(col.type);
            if (layout.comments && !col.comment.trimmed().isEmpty())
                entry.append(col.comment.trimmed().left(160));
            else
                entry.append(QString());
            colsArr.append(entry);
        }
        obj[QStringLiteral("f")] = colsArr;
        searchArr.append(obj);
    }

    const QString title = dictionaryTitle(dictionary, layout);
    const QString subtitle = dictionaryText(layout.subtitle, dictionary);
    const QString generatedAt = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"));
    const QString logoUri = logoDataUri(layout.logo);
    const QString versionBadge = !dictionary.serverVersion.trimmed().isEmpty()
        ? dictionary.serverVersion.trimmed()
        : dictionary.scope.trimmed();

    const QString lblOverview = quesail::trText(QStringLiteral("概览统计"));
    const QString lblIntro = quesail::trText(QStringLiteral("引言"));
    const QString lblContents = quesail::trText(QStringLiteral("对象总览"));
    const QString lblAll = quesail::trText(QStringLiteral("全部"));
    const QString lblTables = quesail::trText(QStringLiteral("表"));
    const QString lblViews = quesail::trText(QStringLiteral("视图"));
    const QString lblMViews = quesail::trText(QStringLiteral("物化视图"));
    const QString lblSearchPlaceholder = quesail::trText(QStringLiteral("搜索表名、字段名、类型或注释"));
    const QString lblFilterPlaceholder = quesail::trText(QStringLiteral("筛选对象或注释"));
    const QString lblNoMatch = quesail::trText(QStringLiteral("没有匹配的对象"));
    const QString lblToggleSidebar = quesail::trText(QStringLiteral("展开或收起导航栏"));
    const QString lblToggleTheme = quesail::trText(QStringLiteral("切换浅色或深色主题"));
    const QString lblPrint = quesail::trText(QStringLiteral("打印或另存 PDF"));
    const QString lblCopyName = quesail::trText(QStringLiteral("复制名称"));
    const QString lblCopyMd = quesail::trText(QStringLiteral("复制 Markdown"));
    const QString lblCopyLink = quesail::trText(QStringLiteral("复制链接"));
    const QString lblCopied = quesail::trText(QStringLiteral("已复制到剪贴板"));
    const QString lblCopyFail = quesail::trText(QStringLiteral("复制失败"));
    const QString lblBackRef = quesail::trText(QStringLiteral("返回来源表"));
    const QString lblTop = quesail::trText(QStringLiteral("回到顶部"));
    const QString lblColHit = quesail::trText(QStringLiteral("字段匹配"));
    const QString lblTblHit = quesail::trText(QStringLiteral("对象"));
    const QString lblReferencedBy = quesail::trText(QStringLiteral("被以下表引用"));

    QString html;
    html.reserve(65536 + nTables * 1024);
    html += QStringLiteral("<!doctype html><html lang='zh-CN'><head><meta charset='utf-8'>");
    html += QStringLiteral("<meta name='viewport' content='width=device-width,initial-scale=1'>");
    html += QStringLiteral("<title>") + escHtml(title) + QStringLiteral("</title>");
    html += QStringLiteral("<style>") + buildCss(layout) + QStringLiteral("</style></head><body>");

    // Sticky top bar
    html += QStringLiteral("<header class='topbar'>");
    html += QStringLiteral("<a class='brand' href='#overview' data-jump='overview'>");
    html += QStringLiteral("<span class='brand-mark'>");
    if (!logoUri.isEmpty())
        html += QStringLiteral("<img alt='' src='") + escAttr(logoUri) + QStringLiteral("'>");
    else
        html += QStringLiteral("Q");
    html += QStringLiteral("</span><span class='brand-title'>") + escHtml(title) + QStringLiteral("</span></a>");
    if (!versionBadge.isEmpty())
        html += QStringLiteral("<span class='version-pill' title='") + escAttr(versionBadge) + QStringLiteral("'>")
                + escHtml(versionBadge) + QStringLiteral("</span>");
    html += QStringLiteral("<button type='button' id='searchTrigger' class='search-trigger'>");
    html += QStringLiteral("<svg viewBox='0 0 24 24'><circle cx='11' cy='11' r='7'/><path d='m20 20-3.5-3.5'/></svg>");
    html += QStringLiteral("<span class='label'>") + escHtml(lblSearchPlaceholder) + QStringLiteral("</span>");
    html += QStringLiteral("<span class='kbd'>⌘K</span></button>");
    html += QStringLiteral("<div class='topbar-actions'>");
    html += QStringLiteral("<button type='button' id='sidebarToggle' class='icon-btn' title='") + escAttr(lblToggleSidebar) + QStringLiteral("'>");
    html += QStringLiteral("<svg viewBox='0 0 24 24'><rect x='3' y='4' width='18' height='16' rx='2'/><path d='M9 4v16'/></svg></button>");
    html += QStringLiteral("<button type='button' id='themeToggle' class='icon-btn' title='") + escAttr(lblToggleTheme) + QStringLiteral("'>");
    html += QStringLiteral("<svg viewBox='0 0 24 24'><path d='M21 12.8A9 9 0 1 1 11.2 3a7 7 0 0 0 9.8 9.8Z'/></svg></button>");
    html += QStringLiteral("<button type='button' id='printBtn' class='icon-btn' title='") + escAttr(lblPrint) + QStringLiteral("'>");
    html += QStringLiteral("<svg viewBox='0 0 24 24'><path d='M6 9V3h12v6M6 18H4a2 2 0 0 1-2-2v-5a2 2 0 0 1 2-2h16a2 2 0 0 1 2 2v5a2 2 0 0 1-2 2h-2'/><rect x='6' y='14' width='12' height='7'/></svg></button>");
    html += QStringLiteral("</div></header>");

    // Main shell
    html += QStringLiteral("<div id='shell' class='shell'>");
    html += QStringLiteral("<div id='drawerBackdrop' class='drawer-backdrop'></div>");

    // Left fixed sidebar
    html += QStringLiteral("<aside class='sidebar' aria-label='") + escAttr(lblContents) + QStringLiteral("'>");
    html += QStringLiteral("<div id='sidebarResizer' class='sidebar-resizer'></div>");
    html += QStringLiteral("<div class='sidebar-head'>");
    html += QStringLiteral("<input id='sidebarFilter' class='sidebar-filter' type='search' placeholder='")
            + escAttr(lblFilterPlaceholder) + QStringLiteral("'>");
    html += QStringLiteral("<div class='kind-pills'>");
    html += QStringLiteral("<button type='button' class='kind-pill active' data-kind='all'>")
            + escHtml(lblAll) + QStringLiteral(" ") + QString::number(nTables) + QStringLiteral("</button>");
    if (countTable > 0)
        html += QStringLiteral("<button type='button' class='kind-pill' data-kind='table'>")
                + escHtml(lblTables) + QStringLiteral(" ") + QString::number(countTable) + QStringLiteral("</button>");
    if (countView > 0)
        html += QStringLiteral("<button type='button' class='kind-pill' data-kind='view'>")
                + escHtml(lblViews) + QStringLiteral(" ") + QString::number(countView) + QStringLiteral("</button>");
    if (countMView > 0)
        html += QStringLiteral("<button type='button' class='kind-pill' data-kind='mview'>")
                + escHtml(lblMViews) + QStringLiteral(" ") + QString::number(countMView) + QStringLiteral("</button>");
    html += QStringLiteral("</div></div>");

    html += QStringLiteral("<nav class='sidebar-scroll'>");
    html += QStringLiteral("<div class='nav-quick'>");
    html += QStringLiteral("<a class='nav-link active' href='#overview' data-jump='overview' data-target='overview'>")
            + escHtml(lblOverview) + QStringLiteral("</a>");
    if (layout.introduction && !layout.introductionText.trimmed().isEmpty())
        html += QStringLiteral("<a class='nav-link' href='#introduction' data-jump='introduction' data-target='introduction'>")
                + escHtml(lblIntro) + QStringLiteral("</a>");
    if (layout.contents && nTables > 0)
        html += QStringLiteral("<a class='nav-link' href='#contents' data-jump='contents' data-target='contents'>")
                + escHtml(lblContents) + QStringLiteral("</a>");
    html += QStringLiteral("</div>");

    for (const auto& g : groups) {
        if (g.tableIndices.isEmpty())
            continue;
        html += QStringLiteral("<div class='nav-group'>");
        html += QStringLiteral("<button type='button' class='nav-group-btn'><span class='caret'>▾</span>");
        html += QStringLiteral("<span class='nav-group-title' title='") + escAttr(g.title) + QStringLiteral("'>")
                + escHtml(g.title) + QStringLiteral("</span>");
        html += QStringLiteral("<span class='nav-group-count'>") + QString::number(g.tableIndices.size())
                + QStringLiteral("</span></button><div class='nav-group-list'>");
        for (int ti : g.tableIndices) {
            const auto& t = dictionary.tables[ti];
            const auto& m = metas[ti];
            const QString searchText = m.displayQualified + QLatin1Char(' ') + (layout.comments ? t.comment : QString());
            const QString tip = (layout.comments && !t.comment.trimmed().isEmpty())
                ? m.displayQualified + QStringLiteral(" — ") + t.comment.trimmed()
                : m.displayQualified;
            const QString targetId = QStringLiteral("object-") + QString::number(ti);
            html += QStringLiteral("<a class='nav-item' href='#") + targetId
                    + QStringLiteral("' data-jump='") + targetId
                    + QStringLiteral("' data-target='") + targetId
                    + QStringLiteral("' data-kind='") + m.kindKey
                    + QStringLiteral("' data-search='") + escAttr(searchText)
                    + QStringLiteral("' title='") + escAttr(tip) + QStringLiteral("'>");
            html += QStringLiteral("<span class='kind-dot kind-") + m.kindKey + QStringLiteral("'>")
                    + kindBadgeShort(m.kindKey) + QStringLiteral("</span>");
            html += QStringLiteral("<span class='nav-item-name'>") + escHtml(m.shortName) + QStringLiteral("</span>");
            html += QStringLiteral("<span class='nav-item-cols'>") + QString::number(t.columns.size()) + QStringLiteral("</span></a>");
        }
        html += QStringLiteral("</div></div>");
    }
    html += QStringLiteral("<div id='navEmpty' class='nav-empty'>") + escHtml(lblNoMatch) + QStringLiteral("</div>");
    html += QStringLiteral("</nav></aside>");

    // Content column
    html += QStringLiteral("<main class='content'><div class='container'>");

    // Overview hero card
    html += QStringLiteral("<section id='overview' class='hero-card'><div class='hero-stripe'></div><div class='hero-body'>");
    if (!layout.coverHeader.trimmed().isEmpty())
        html += QStringLiteral("<div class='hero-eyebrow'>") + escHtml(dictionaryText(layout.coverHeader, dictionary)) + QStringLiteral("</div>");
    html += QStringLiteral("<h1 class='hero-title'>") + escHtml(title) + QStringLiteral("</h1>");
    if (!subtitle.trimmed().isEmpty())
        html += QStringLiteral("<p class='hero-subtitle'>") + escHtml(subtitle) + QStringLiteral("</p>");
    html += QStringLiteral("<div class='hero-meta'>");
    if (!dictionary.scope.trimmed().isEmpty())
        html += QStringLiteral("<span>") + escHtml(quesail::trText(QString("范围：%1")).arg(dictionary.scope)) + QStringLiteral("</span>");
    if (!dictionary.serverVersion.trimmed().isEmpty())
        html += QStringLiteral("<span>") + escHtml(quesail::trText(QString("版本：%1")).arg(dictionary.serverVersion)) + QStringLiteral("</span>");
    html += QStringLiteral("<span>") + escHtml(quesail::trText(QString("生成时间：%1")).arg(generatedAt)) + QStringLiteral("</span>");
    html += QStringLiteral("</div>");
    if (!layout.notes.trimmed().isEmpty())
        html += QStringLiteral("<div class='hero-notes'>") + escMultiline(dictionaryText(layout.notes, dictionary)) + QStringLiteral("</div>");

    // 4-card stats grid
    QStringList objBreakdown;
    if (countTable > 0) objBreakdown.append(quesail::trText(QString("表 %1")).arg(countTable));
    if (countView > 0) objBreakdown.append(quesail::trText(QString("视图 %1")).arg(countView));
    if (countMView > 0) objBreakdown.append(quesail::trText(QString("物化视图 %1")).arg(countMView));
    html += QStringLiteral("<div class='stats-grid'>");
    html += QStringLiteral("<div class='stat-card'><div class='stat-value'>") + QString::number(nTables)
            + QStringLiteral("</div><div class='stat-label'>") + escHtml(quesail::trText(QStringLiteral("总对象数")))
            + QStringLiteral("</div><div class='stat-sub'>") + escHtml(objBreakdown.join(QStringLiteral(" · "))) + QStringLiteral("</div></div>");
    html += QStringLiteral("<div class='stat-card'><div class='stat-value'>") + QString::number(totalCols)
            + QStringLiteral("</div><div class='stat-label'>") + escHtml(quesail::trText(QStringLiteral("总字段数")))
            + QStringLiteral("</div><div class='stat-sub'>") + escHtml(quesail::trText(QString("含分区对象 %1 个")).arg(totalPartitioned)) + QStringLiteral("</div></div>");
    html += QStringLiteral("<div class='stat-card'><div class='stat-value'>") + QString::number(totalIndexes + totalChecks + totalTriggers)
            + QStringLiteral("</div><div class='stat-label'>") + escHtml(quesail::trText(QStringLiteral("索引与约束")))
            + QStringLiteral("</div><div class='stat-sub'>")
            + escHtml(quesail::trText(QString("索引 %1 · 检查 %2 · 触发器 %3")).arg(totalIndexes).arg(totalChecks).arg(totalTriggers))
            + QStringLiteral("</div></div>");
    html += QStringLiteral("<div class='stat-card'><div class='stat-value'>") + QString::number(totalFks)
            + QStringLiteral("</div><div class='stat-label'>") + escHtml(quesail::trText(QStringLiteral("外键关联")))
            + QStringLiteral("</div><div class='stat-sub'>") + escHtml(quesail::trText(QStringLiteral("支持双向跳转定位"))) + QStringLiteral("</div></div>");
    html += QStringLiteral("</div></div></section>");

    // Introduction card
    if (layout.introduction && !layout.introductionText.trimmed().isEmpty()) {
        html += QStringLiteral("<section id='introduction' class='panel-card'><h2 class='panel-title'>")
                + escHtml(lblIntro) + QStringLiteral("</h2><p style='margin:0;color:var(--text-muted)'>")
                + escMultiline(dictionaryText(layout.introductionText, dictionary)) + QStringLiteral("</p></section>");
    }

    // Collapsible Overview Summary Table
    if (layout.contents && nTables > 0) {
        html += QStringLiteral("<details id='contents' class='panel-card' open><summary>")
                + escHtml(lblContents) + QStringLiteral(" <span class='meta-pill'>")
                + QString::number(nTables) + QStringLiteral("</span></summary>");
        html += QStringLiteral("<div class='table-wrap'><table class='dict-table'><thead><tr>");
        html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("对象名称"))) + QStringLiteral("</th>");
        html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("类型"))) + QStringLiteral("</th>");
        html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("字段数"))) + QStringLiteral("</th>");
        html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("主键"))) + QStringLiteral("</th>");
        if (layout.comments)
            html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("注释"))) + QStringLiteral("</th>");
        html += QStringLiteral("</tr></thead><tbody>");
        for (int i = 0; i < nTables; ++i) {
            const auto& t = dictionary.tables[i];
            const auto& m = metas[i];
            const QString targetId = QStringLiteral("object-") + QString::number(i);
            html += QStringLiteral("<tr><td><a href='#") + targetId + QStringLiteral("' data-jump='") + targetId
                    + QStringLiteral("' data-push-back='1'><b>") + escHtml(m.displayQualified) + QStringLiteral("</b></a></td>");
            html += QStringLiteral("<td><span class='obj-kind-pill kind-") + m.kindKey + QStringLiteral("'>")
                    + escHtml(kindLabel(m.kindKey)) + QStringLiteral("</span></td>");
            html += QStringLiteral("<td>") + QString::number(t.columns.size()) + QStringLiteral("</td>");
            html += QStringLiteral("<td>") + (m.pkSummary.isEmpty()
                ? QStringLiteral("<span class='muted-dash'>—</span>")
                : QStringLiteral("<code>") + escHtml(m.pkSummary) + QStringLiteral("</code>")) + QStringLiteral("</td>");
            if (layout.comments)
                html += QStringLiteral("<td class='col-comment'>") + (t.comment.trimmed().isEmpty()
                    ? QStringLiteral("<span class='muted-dash'>—</span>")
                    : escMultiline(t.comment.trimmed())) + QStringLiteral("</td>");
            html += QStringLiteral("</tr>");
        }
        html += QStringLiteral("</tbody></table></div></details>");
    }

    // Sections & Object Cards
    for (int gi = 0; gi < int(groups.size()); ++gi) {
        const auto& g = groups[gi];
        checkCancel(cancel);
        if (!dictionary.sections.isEmpty()) {
            html += QStringLiteral("<div id='section-") + QString::number(gi) + QStringLiteral("' class='section-banner'>");
            html += QStringLiteral("<h2>") + escHtml(g.title) + QStringLiteral("</h2>");
            QString desc = g.description.trimmed();
            if (!g.headerNotes.isEmpty()) {
                const QString joined = g.headerNotes.join(QStringLiteral(" · "));
                desc = desc.isEmpty() ? joined : desc + QStringLiteral(" · ") + joined;
            }
            if (!desc.isEmpty())
                html += QStringLiteral("<p>") + escHtml(desc) + QStringLiteral("</p>");
            html += QStringLiteral("</div>");
        }

        for (int ti : g.tableIndices) {
            checkCancel(cancel);
            const auto& t = dictionary.tables[ti];
            const auto& m = metas[ti];
            const QString objId = QStringLiteral("object-") + QString::number(ti);

            html += QStringLiteral("<article id='") + objId + QStringLiteral("' class='obj-card' data-full-name='")
                    + escAttr(m.displayQualified) + QStringLiteral("'>");
            html += QStringLiteral("<header class='obj-head'><div class='obj-title-wrap'>");
            html += QStringLiteral("<span class='obj-kind-pill kind-") + m.kindKey + QStringLiteral("'>")
                    + escHtml(kindLabel(m.kindKey)) + QStringLiteral("</span>");
            html += QStringLiteral("<h3 class='obj-name'>");
            if (!m.schemaPrefix.isEmpty())
                html += QStringLiteral("<span class='obj-schema'>") + escHtml(m.schemaPrefix) + QStringLiteral(".</span>");
            html += escHtml(m.shortName) + QStringLiteral("</h3>");
            html += QStringLiteral("<div class='obj-tools'>");
            html += QStringLiteral("<button type='button' class='mini-btn' data-copy='") + escAttr(m.displayQualified)
                    + QStringLiteral("'>") + escHtml(lblCopyName) + QStringLiteral("</button>");
            html += QStringLiteral("<button type='button' class='mini-btn' data-copy-md='") + objId
                    + QStringLiteral("'>") + escHtml(lblCopyMd) + QStringLiteral("</button>");
            html += QStringLiteral("<button type='button' class='mini-btn' data-copy-link='") + objId
                    + QStringLiteral("'>") + escHtml(lblCopyLink) + QStringLiteral("</button>");
            html += QStringLiteral("</div></div><div class='obj-meta'>");
            html += QStringLiteral("<span class='meta-pill'>") + escHtml(quesail::trText(QString("%1 字段")).arg(t.columns.size())) + QStringLiteral("</span>");
            if (m.indexCount > 0)
                html += QStringLiteral("<span class='meta-pill'>") + escHtml(quesail::trText(QString("%1 索引")).arg(m.indexCount)) + QStringLiteral("</span>");
            if (m.fkCount > 0)
                html += QStringLiteral("<span class='meta-pill'>") + escHtml(quesail::trText(QString("%1 外键")).arg(m.fkCount)) + QStringLiteral("</span>");
            if (m.triggerCount > 0)
                html += QStringLiteral("<span class='meta-pill'>") + escHtml(quesail::trText(QString("%1 触发器")).arg(m.triggerCount)) + QStringLiteral("</span>");
            if (m.hasPartition)
                html += QStringLiteral("<span class='meta-pill'>") + escHtml(quesail::trText(QStringLiteral("已分区"))) + QStringLiteral("</span>");
            html += QStringLiteral("</div></header>");

            if (layout.comments && !t.comment.trimmed().isEmpty()) {
                html += QStringLiteral("<div class='obj-comment'>") + escMultiline(t.comment.trimmed()) + QStringLiteral("</div>");
            }

            if (!referencedBy[ti].isEmpty()) {
                html += QStringLiteral("<div class='ref-by-bar'><span>") + escHtml(lblReferencedBy) + QStringLiteral("</span>");
                QSet<QString> seenRef;
                for (const auto& rev : referencedBy[ti]) {
                    const QString key = QString::number(rev.sourceIdx) + QLatin1Char(':') + rev.sourceColumn;
                    if (seenRef.contains(key))
                        continue;
                    seenRef.insert(key);
                    const QString srcId = QStringLiteral("object-") + QString::number(rev.sourceIdx);
                    const QString label = rev.sourceShortName + QLatin1Char('.') + rev.sourceColumn;
                    const QString tip = rev.targetColumn.isEmpty()
                        ? rev.sourceDisplayName + QLatin1Char('.') + rev.sourceColumn
                        : rev.sourceDisplayName + QLatin1Char('.') + rev.sourceColumn + QStringLiteral(" → ") + rev.targetColumn;
                    html += QStringLiteral("<a class='ref-pill' href='#") + srcId
                            + QStringLiteral("' data-jump='") + srcId
                            + QStringLiteral("' data-push-back='1' data-from='") + objId
                            + QStringLiteral("' title='") + escAttr(tip) + QStringLiteral("'>← ")
                            + escHtml(label) + QStringLiteral("</a>");
                }
                html += QStringLiteral("</div>");
            }

            // Columns table
            if (!t.columns.isEmpty()) {
                html += QStringLiteral("<div class='table-wrap'><table class='dict-table cols-table'><thead><tr>");
                html += QStringLiteral("<th class='idx-col'>#</th>");
                html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("字段"))) + QStringLiteral("</th>");
                html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("数据类型"))) + QStringLiteral("</th>");
                html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("约束"))) + QStringLiteral("</th>");
                html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("默认值"))) + QStringLiteral("</th>");
                if (layout.comments)
                    html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("注释"))) + QStringLiteral("</th>");
                html += QStringLiteral("</tr></thead><tbody>");

                for (int ci = 0; ci < int(t.columns.size()); ++ci) {
                    const auto& col = t.columns[ci];
                    const QString rowId = QStringLiteral("obj-") + QString::number(ti) + QStringLiteral("-col-") + QString::number(ci);
                    html += QStringLiteral("<tr id='") + rowId + QStringLiteral("'>");
                    html += QStringLiteral("<td class='idx-col'>") + QString::number(ci + 1) + QStringLiteral("</td>");
                    html += QStringLiteral("<td class='col-name'>") + escHtml(col.name) + QStringLiteral("</td>");
                    html += QStringLiteral("<td><code>") + escHtml(col.type) + QStringLiteral("</code></td>");
                    html += QStringLiteral("<td><div class='badge-group'>");
                    if (col.primaryKey > 0) {
                        const QString pkLbl = (m.pkSummary.contains(QLatin1Char(',')))
                            ? QStringLiteral("PK ") + QString::number(col.primaryKey)
                            : QStringLiteral("PK");
                        html += QStringLiteral("<span class='c-badge b-pk'>") + pkLbl + QStringLiteral("</span>");
                    }
                    const auto fkIt = colFkMap[ti].constFind(col.name.trimmed().toLower());
                    if (fkIt != colFkMap[ti].cend()) {
                        const auto& fk = fkIt.value();
                        const QString fkTip = QStringLiteral("→ ") + fk.targetName
                            + (fk.targetColumn.isEmpty() ? QString() : QLatin1Char('(') + fk.targetColumn + QLatin1Char(')'));
                        if (fk.targetIdx >= 0) {
                            const QString dstId = QStringLiteral("object-") + QString::number(fk.targetIdx);
                            html += QStringLiteral("<a class='c-badge b-fk' href='#") + dstId
                                    + QStringLiteral("' data-jump='") + dstId
                                    + QStringLiteral("' data-push-back='1' data-from='") + objId
                                    + QStringLiteral("' title='") + escAttr(fkTip) + QStringLiteral("'>FK ↗</a>");
                        } else {
                            html += QStringLiteral("<span class='c-badge b-fk' title='") + escAttr(fkTip) + QStringLiteral("'>FK</span>");
                        }
                    }
                    if (!col.nullable)
                        html += QStringLiteral("<span class='c-badge b-nn'>NOT NULL</span>");
                    else
                        html += QStringLiteral("<span class='c-badge b-null'>NULL</span>");
                    html += QStringLiteral("</div></td>");
                    html += QStringLiteral("<td>");
                    if (!col.defaultExpression.trimmed().isEmpty())
                        html += QStringLiteral("<code>") + escHtml(col.defaultExpression) + QStringLiteral("</code>");
                    else
                        html += QStringLiteral("<span class='muted-dash'>—</span>");
                    html += QStringLiteral("</td>");
                    if (layout.comments) {
                        html += QStringLiteral("<td class='col-comment'>");
                        if (!col.comment.trimmed().isEmpty())
                            html += escMultiline(col.comment.trimmed());
                        else
                            html += QStringLiteral("<span class='muted-dash'>—</span>");
                        html += QStringLiteral("</td>");
                    }
                    html += QStringLiteral("</tr>");
                }
                html += QStringLiteral("</tbody></table></div>");
            }

            // Sub-object tabs: Indexes / FKs / Checks / Triggers / Partitions
            if (layout.details && (m.indexCount > 0 || m.fkCount > 0 || m.checkCount > 0 || m.triggerCount > 0 || m.hasPartition)) {
                html += QStringLiteral("<div class='sub-section'><div class='sub-tabs'>");
                bool firstTab = true;
                auto appendTab = [&](const QString& panelKey, const QString& label, int cnt) {
                    html += QStringLiteral("<button type='button' class='sub-tab")
                            + (firstTab ? QStringLiteral(" active") : QString())
                            + QStringLiteral("' data-panel='") + panelKey + QStringLiteral("'>")
                            + escHtml(label) + QStringLiteral("<span class='cnt'>") + QString::number(cnt)
                            + QStringLiteral("</span></button>");
                    firstTab = false;
                };
                if (m.indexCount > 0) appendTab(QStringLiteral("idx"), tableObjectKindName(TableObjectKind::Index), m.indexCount);
                if (m.fkCount > 0) appendTab(QStringLiteral("fk"), tableObjectKindName(TableObjectKind::ForeignKey), m.fkCount);
                if (m.checkCount > 0) appendTab(QStringLiteral("chk"), tableObjectKindName(TableObjectKind::Check), m.checkCount);
                if (m.triggerCount > 0) appendTab(QStringLiteral("trg"), tableObjectKindName(TableObjectKind::Trigger), m.triggerCount);
                if (m.hasPartition) appendTab(QStringLiteral("part"), quesail::trText(QStringLiteral("分区定义")), int(t.partitionSpec.partitions.size()));
                html += QStringLiteral("</div>");

                bool firstPanel = true;
                auto renderObjPanel = [&](const QString& panelKey, TableObjectKind kind) {
                    const QString kindTitle = tableObjectKindName(kind);
                    html += QStringLiteral("<div class='sub-panel")
                            + (firstPanel ? QStringLiteral(" active") : QString())
                            + QStringLiteral("' data-panel='") + panelKey + QStringLiteral("'>");
                    firstPanel = false;
                    html += QStringLiteral("<div class='sub-panel-print-title'>") + escHtml(kindTitle) + QStringLiteral("</div>");
                    html += QStringLiteral("<div class='table-wrap'><table class='dict-table'><thead><tr>");
                    html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("名称"))) + QStringLiteral("</th>");
                    html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("字段"))) + QStringLiteral("</th>");
                    html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("定义或引用"))) + QStringLiteral("</th>");
                    html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("规则"))) + QStringLiteral("</th>");
                    if (layout.comments)
                        html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("注释"))) + QStringLiteral("</th>");
                    html += QStringLiteral("</tr></thead><tbody>");
                    for (int oi = 0; oi < int(t.objects.size()); ++oi) {
                        const auto& obj = t.objects[oi];
                        if (obj.kind != kind)
                            continue;
                        const QStringList cells = dictionaryObjectCells(obj);
                        html += QStringLiteral("<tr><td class='col-name'>") + escHtml(cells[0]) + QStringLiteral("</td>");
                        html += QStringLiteral("<td>") + (cells[1].isEmpty()
                            ? QStringLiteral("<span class='muted-dash'>—</span>")
                            : QStringLiteral("<code>") + escHtml(cells[1]) + QStringLiteral("</code>")) + QStringLiteral("</td>");
                        html += QStringLiteral("<td>");
                        if (kind == TableObjectKind::ForeignKey && fkTargetByObj[ti][oi] >= 0) {
                            const int targetIdx = fkTargetByObj[ti][oi];
                            const QString dstId = QStringLiteral("object-") + QString::number(targetIdx);
                            html += QStringLiteral("<a class='ref-pill' href='#") + dstId
                                    + QStringLiteral("' data-jump='") + dstId
                                    + QStringLiteral("' data-push-back='1' data-from='") + objId + QStringLiteral("'>")
                                    + escHtml(cells[2]) + QStringLiteral(" ↗</a>");
                        } else if (!cells[2].isEmpty()) {
                            html += QStringLiteral("<code>") + escHtml(cells[2]) + QStringLiteral("</code>");
                        } else {
                            html += QStringLiteral("<span class='muted-dash'>—</span>");
                        }
                        html += QStringLiteral("</td><td>");
                        if (kind == TableObjectKind::Index && obj.unique)
                            html += QStringLiteral("<span class='c-badge b-uniq'>UNIQUE</span>");
                        else if (!cells[3].isEmpty())
                            html += escMultiline(cells[3]);
                        else
                            html += QStringLiteral("<span class='muted-dash'>—</span>");
                        html += QStringLiteral("</td>");
                        if (layout.comments)
                            html += QStringLiteral("<td class='col-comment'>") + (cells[4].isEmpty()
                                ? QStringLiteral("<span class='muted-dash'>—</span>")
                                : escMultiline(cells[4])) + QStringLiteral("</td>");
                        html += QStringLiteral("</tr>");
                    }
                    html += QStringLiteral("</tbody></table></div></div>");
                };

                if (m.indexCount > 0) renderObjPanel(QStringLiteral("idx"), TableObjectKind::Index);
                if (m.fkCount > 0) renderObjPanel(QStringLiteral("fk"), TableObjectKind::ForeignKey);
                if (m.checkCount > 0) renderObjPanel(QStringLiteral("chk"), TableObjectKind::Check);
                if (m.triggerCount > 0) renderObjPanel(QStringLiteral("trg"), TableObjectKind::Trigger);
                if (m.hasPartition) {
                    const auto& ps = t.partitionSpec;
                    html += QStringLiteral("<div class='sub-panel")
                            + (firstPanel ? QStringLiteral(" active") : QString())
                            + QStringLiteral("' data-panel='part'>");
                    html += QStringLiteral("<div class='sub-panel-print-title'>")
                            + escHtml(quesail::trText(QStringLiteral("分区定义"))) + QStringLiteral("</div>");
                    html += QStringLiteral("<div class='part-meta'>");
                    html += QStringLiteral("<span class='meta-pill'>")
                            + escHtml(quesail::trText(QStringLiteral("策略：%1")).arg(partitionStrategyLabel(ps.strategy)))
                            + QStringLiteral("</span>");
                    const QString keyText = !ps.keyExpression.trimmed().isEmpty()
                        ? ps.keyExpression.trimmed()
                        : ps.keyColumns.join(QStringLiteral(", "));
                    if (!keyText.isEmpty())
                        html += QStringLiteral("<span class='meta-pill'>")
                                + escHtml(quesail::trText(QStringLiteral("分区键：%1")).arg(keyText))
                                + QStringLiteral("</span>");
                    if (!ps.intervalExpression.trimmed().isEmpty())
                        html += QStringLiteral("<span class='meta-pill'>")
                                + escHtml(quesail::trText(QStringLiteral("间隔：%1")).arg(ps.intervalExpression.trimmed()))
                                + QStringLiteral("</span>");
                    if (ps.subpartitionStrategy != PartitionStrategy::None)
                        html += QStringLiteral("<span class='meta-pill'>")
                                + escHtml(quesail::trText(QStringLiteral("子分区：%1")).arg(partitionStrategyLabel(ps.subpartitionStrategy)))
                                + QStringLiteral("</span>");
                    html += QStringLiteral("</div>");
                    if (!ps.partitions.isEmpty()) {
                        html += QStringLiteral("<div class='table-wrap'><table class='dict-table'><thead><tr>");
                        html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("分区名称"))) + QStringLiteral("</th>");
                        html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("边界定义"))) + QStringLiteral("</th>");
                        html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("表空间"))) + QStringLiteral("</th>");
                        if (layout.comments)
                            html += QStringLiteral("<th>") + escHtml(quesail::trText(QStringLiteral("注释"))) + QStringLiteral("</th>");
                        html += QStringLiteral("</tr></thead><tbody>");
                        for (const auto& part : ps.partitions) {
                            html += QStringLiteral("<tr><td class='col-name'>") + escHtml(part.name) + QStringLiteral("</td>");
                            html += QStringLiteral("<td><code>") + escHtml(formatPartitionBoundDisplay(part)) + QStringLiteral("</code></td>");
                            html += QStringLiteral("<td>") + (part.tablespace.isEmpty()
                                ? QStringLiteral("<span class='muted-dash'>—</span>")
                                : escHtml(part.tablespace)) + QStringLiteral("</td>");
                            if (layout.comments)
                                html += QStringLiteral("<td class='col-comment'>") + (part.comment.trimmed().isEmpty()
                                    ? QStringLiteral("<span class='muted-dash'>—</span>")
                                    : escMultiline(part.comment.trimmed())) + QStringLiteral("</td>");
                            html += QStringLiteral("</tr>");
                        }
                        html += QStringLiteral("</tbody></table></div>");
                    }
                    html += QStringLiteral("</div>");
                }
                html += QStringLiteral("</div>");
            }
            html += QStringLiteral("</article>");
            if (int(html.size()) > kMaxWebHtmlChars)
                throw std::runtime_error("数据字典 HTML 超过 32 MiB，请缩小范围");
        }
    }

    // Footer
    const QString leftFooter = layout.footer
        ? dictionaryText(layout.footerText.trimmed().isEmpty() ? layout.coverFooter : layout.footerText, dictionary)
        : QString();
    const QString rightFooter = quesail::trText(QString("由 Quesail 生成 · %1")).arg(generatedAt);
    html += QStringLiteral("<footer class='site-footer'><span>") + escHtml(leftFooter)
            + QStringLiteral("</span><span>") + escHtml(rightFooter) + QStringLiteral("</span></footer>");
    html += QStringLiteral("</div></main></div>");

    // Global command palette modal
    html += QStringLiteral("<div id='searchModal' class='modal-backdrop' role='dialog' aria-modal='true'>");
    html += QStringLiteral("<div class='modal'><div class='modal-search-wrap'>");
    html += QStringLiteral("<input id='modalSearch' class='modal-search' type='search' placeholder='")
            + escAttr(lblSearchPlaceholder) + QStringLiteral("'>");
    html += QStringLiteral("<span class='kbd'>Esc</span></div>");
    html += QStringLiteral("<div id='modalResults' class='modal-results'></div>");
    html += QStringLiteral("<div class='modal-foot'><span>↑↓ ")
            + escHtml(quesail::trText(QStringLiteral("选择"))) + QStringLiteral("</span><span>Enter ")
            + escHtml(quesail::trText(QStringLiteral("跳转"))) + QStringLiteral("</span><span>/ ")
            + escHtml(quesail::trText(QStringLiteral("快捷搜索"))) + QStringLiteral("</span></div></div></div>");

    // Floating buttons & toast
    html += QStringLiteral("<div class='fab-stack'>");
    html += QStringLiteral("<button type='button' id='backFab' class='fab-btn'></button>");
    html += QStringLiteral("<button type='button' id='topFab' class='fab-btn'>↑ ") + escHtml(lblTop) + QStringLiteral("</button>");
    html += QStringLiteral("</div><div id='toast' class='toast'></div>");

    // Embedded JSON search index & zero-dependency script
    html += QStringLiteral("<script id='dict-search-data' type='application/json'>")
            + escJsonScript(QJsonDocument(searchArr).toJson(QJsonDocument::Compact))
            + QStringLiteral("</script>");
    html += QStringLiteral("<script>")
            + buildScript(lblCopied, lblCopyFail, lblNoMatch, lblBackRef, lblColHit, lblTblHit)
            + QStringLiteral("</script></body></html>");
    return html;
}

} // namespace quesail::ui
