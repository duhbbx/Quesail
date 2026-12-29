#include "ssh_terminal.hpp"
#include "application_settings.hpp"
#include "components.hpp"
#include <QUrl>
#include <QDir>
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QFontDatabase>
#include <QFontInfo>
#include <QFontMetricsF>
#include <QInputMethodEvent>
#include <QInputMethod>
#include <QKeyEvent>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPalette>
#include <QRegularExpression>
#include <QScrollBar>
#include <QShowEvent>
#include <QTextBlock>
#include <QWheelEvent>
#include <vterm.h>
#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <utility>

namespace {
constexpr int maxColumns = 300;
constexpr int maxRows = 120;
constexpr int maxHistoryCharacters = 1024 * 1024;
constexpr int maxMatches = 1000;
constexpr int maxSyntaxLineLength = 1024;

QFont resolvedTerminalFont() {
    const QFont sysFixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    const QString family = QFontInfo(sysFixed).family();
    QFont mono(family.isEmpty() ? sysFixed.family() : family);
    mono.setStyleHint(QFont::Monospace);
    mono.setFixedPitch(true);
    mono.setPixelSize(qBound(11, quesail::ui::currentUiFontSizePx(), 24));
    return mono;
}

struct TerminalHighlightFormats {
    QTextCharFormat promptUserHost;
    QTextCharFormat promptPath;
    QTextCharFormat promptHash;
    QTextCharFormat promptDollar;
    QTextCharFormat command;
    QTextCharFormat flag;
    QTextCharFormat stringLit;
    QTextCharFormat path;
    QTextCharFormat number;
    QTextCharFormat fileExt;
    QTextCharFormat error;
    QTextCharFormat warning;
    QTextCharFormat statusOk;
    QTextCharFormat muted;
};

QTextCharFormat makeFgFormat(const QTextCharFormat &base, const QString &colorToken, bool bold = false) {
    QTextCharFormat fmt = base;
    if (!colorToken.isEmpty())
        fmt.setForeground(QColor(colorToken));
    if (bold)
        fmt.setFontWeight(QFont::Bold);
    return fmt;
}

TerminalHighlightFormats buildTerminalHighlightFormats(const QTextCharFormat &base) {
    const auto &spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &e = spec.editor;
    TerminalHighlightFormats f;
    f.promptUserHost = makeFgFormat(base, e.stringLiteral, true);
    f.promptPath = makeFgFormat(base, e.functionName, true);
    f.promptHash = makeFgFormat(base, c.warning, true);
    f.promptDollar = makeFgFormat(base, c.textMuted, false);
    f.command = makeFgFormat(base, e.keyword, true);
    f.flag = makeFgFormat(base, e.identifierSchema, false);
    f.stringLit = makeFgFormat(base, e.stringLiteral, false);
    f.path = makeFgFormat(base, e.functionName, false);
    f.number = makeFgFormat(base, e.number, false);
    f.fileExt = makeFgFormat(base, e.quotedIdentifier, false);
    f.error = makeFgFormat(base, c.danger, true);
    f.warning = makeFgFormat(base, c.warning, true);
    f.statusOk = makeFgFormat(base, c.success, false);
    f.muted = makeFgFormat(base, c.textMuted, false);
    return f;
}

bool isQuoteOpenerBoundary(const QString &text, int pos) {
    if (pos == 0)
        return true;
    const QChar prev = text.at(pos - 1);
    return prev.isSpace() || prev == QLatin1Char('=') || prev == QLatin1Char(':') ||
           prev == QLatin1Char('(') || prev == QLatin1Char('[') || prev == QLatin1Char(',');
}

int findClosingQuote(const QString &text, int openPos, QChar quote) {
    for (int i = openPos + 1; i < text.size(); ++i) {
        if (text.at(i) == QLatin1Char('\\') && quote == QLatin1Char('"')) {
            ++i;
            continue;
        }
        if (text.at(i) == quote)
            return i;
    }
    return -1;
}

bool isIpOrCidrOrPort(const QString &tok) {
    static const QRegularExpression re(QStringLiteral(R"(^(?:\d{1,3}\.){3}\d{1,3}(?:/\d{1,2}|:\d{1,5})?$)"));
    return re.match(tok).hasMatch();
}

bool isTimestampOrDate(const QString &tok) {
    static const QRegularExpression re(QStringLiteral(R"(^(?:\d{2}:\d{2}:\d{2}(?:\.\d+)?|\d{4}-\d{2}-\d{2}(?:[T ]\d{2}:\d{2}:\d{2})?)$)"));
    return re.match(tok).hasMatch();
}

bool isUnixPath(const QString &tok) {
    if (tok.size() < 2)
        return false;
    return (tok.startsWith(QLatin1Char('/')) && !tok.startsWith(QStringLiteral("//"))) ||
           tok.startsWith(QStringLiteral("./")) || tok.startsWith(QStringLiteral("../")) ||
           tok.startsWith(QStringLiteral("~/"));
}

bool isCliFlag(const QString &tok) {
    if (tok.size() < 2 || tok.at(0) != QLatin1Char('-'))
        return false;
    if (tok == QStringLiteral("--") || tok == QStringLiteral("-"))
        return false;
    const QChar second = tok.at(1);
    return second == QLatin1Char('-') || second.isLetter();
}

bool hasHighlightedExtension(const QString &tok) {
    static const QStringList exts = {
        QStringLiteral(".tar.xz"), QStringLiteral(".tar.gz"), QStringLiteral(".tar.bz2"),
        QStringLiteral(".tgz"),    QStringLiteral(".sql"),    QStringLiteral(".json"),
        QStringLiteral(".yaml"),   QStringLiteral(".yml"),    QStringLiteral(".toml"),
        QStringLiteral(".conf"),   QStringLiteral(".cnf"),    QStringLiteral(".log"),
        QStringLiteral(".sh"),     QStringLiteral(".py"),     QStringLiteral(".js"),
        QStringLiteral(".ts"),     QStringLiteral(".zip"),    QStringLiteral(".gz"),
        QStringLiteral(".xz"),     QStringLiteral(".xml"),    QStringLiteral(".service"),
        QStringLiteral(".socket"), QStringLiteral(".pid"),    QStringLiteral(".env")
    };
    const QString lower = tok.toLower();
    for (const QString &ext : exts) {
        if (lower.endsWith(ext) && lower.size() > ext.size())
            return true;
    }
    return false;
}

QString stripPunctuation(const QString &tok) {
    int start = 0;
    int end = tok.size();
    while (start < end && QStringLiteral("()[]<>,.:;\"'").contains(tok.at(start)))
        ++start;
    while (end > start && QStringLiteral("()[]<>,.:;\"'!?").contains(tok.at(end - 1)))
        --end;
    return tok.mid(start, end - start);
}

bool inWordSet(const QString &word, const QStringList &set) {
    for (const QString &candidate : set) {
        if (word.compare(candidate, Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}

QTextCharFormat classifyOutputToken(const QString &rawTok, const TerminalHighlightFormats &f, const QTextCharFormat &base) {
    if (isCliFlag(rawTok))
        return f.flag;
    const QString core = stripPunctuation(rawTok);
    if (core.isEmpty())
        return base;

    static const QStringList errorWords = {
        QStringLiteral("error"), QStringLiteral("err"), QStringLiteral("fatal"),
        QStringLiteral("failed"), QStringLiteral("failure"), QStringLiteral("panic"),
        QStringLiteral("exception"), QStringLiteral("denied"), QStringLiteral("refused"),
        QStringLiteral("critical"), QStringLiteral("crit"), QStringLiteral("segfault"),
        QStringLiteral("killed"), QStringLiteral("traceback")
    };
    static const QStringList warnWords = {
        QStringLiteral("warn"), QStringLiteral("warning"), QStringLiteral("timeout"),
        QStringLiteral("deprecated"), QStringLiteral("retry")
    };
    static const QStringList okWords = {
        QStringLiteral("ok"), QStringLiteral("active"), QStringLiteral("running"),
        QStringLiteral("listen"), QStringLiteral("listening"), QStringLiteral("established"),
        QStringLiteral("healthy"), QStringLiteral("success"), QStringLiteral("succeeded"),
        QStringLiteral("connected"), QStringLiteral("welcome")
    };

    if (inWordSet(core, errorWords))
        return f.error;
    if (inWordSet(core, warnWords))
        return f.warning;
    if (inWordSet(core, okWords))
        return f.statusOk;
    if (isUnixPath(core))
        return f.path;
    if (isIpOrCidrOrPort(core) || isTimestampOrDate(core))
        return f.number;
    if (hasHighlightedExtension(core))
        return f.fileExt;
    bool allDigits = true;
    for (int i = 0; i < core.size(); ++i) {
        const QChar ch = core.at(i);
        if (!ch.isDigit() && ch != QLatin1Char('.') && ch != QLatin1Char('%')) {
            allDigits = false;
            break;
        }
    }
    if (allDigits && core.at(0).isDigit() && !core.endsWith(QLatin1Char('.')))
        return f.number;
    return base;
}

template <typename EmitFn>
void highlightCommandTokens(const QString &text, int startPos, const TerminalHighlightFormats &f,
                            const QTextCharFormat &base, EmitFn &&emitSlice) {
    bool expectCommand = true;
    int pos = startPos;
    const int len = text.size();
    while (pos < len) {
        if (text.at(pos).isSpace()) {
            int end = pos + 1;
            while (end < len && text.at(end).isSpace())
                ++end;
            emitSlice(pos, end - pos, base);
            pos = end;
            continue;
        }
        const QChar ch = text.at(pos);
        if ((ch == QLatin1Char('"') || ch == QLatin1Char('\'')) && isQuoteOpenerBoundary(text, pos)) {
            const int close = findClosingQuote(text, pos, ch);
            const int end = close >= 0 ? close + 1 : len;
            emitSlice(pos, end - pos, f.stringLit);
            expectCommand = false;
            pos = end;
            continue;
        }
        int end = pos;
        while (end < len && !text.at(end).isSpace())
            ++end;
        const QString tok = text.mid(pos, end - pos);
        if (tok == QStringLiteral("|") || tok == QStringLiteral("&&") ||
            tok == QStringLiteral("||") || tok == QStringLiteral(";")) {
            emitSlice(pos, end - pos, f.muted);
            expectCommand = true;
        } else if (isCliFlag(tok)) {
            emitSlice(pos, end - pos, f.flag);
        } else if (expectCommand) {
            emitSlice(pos, end - pos, f.command);
            expectCommand = (tok == QStringLiteral("sudo") || tok == QStringLiteral("env"));
        } else if (isUnixPath(tok)) {
            emitSlice(pos, end - pos, f.path);
        } else {
            emitSlice(pos, end - pos, classifyOutputToken(tok, f, base));
        }
        pos = end;
    }
}

template <typename EmitFn>
void highlightPlainSegment(const QString &text, const QTextCharFormat &base, bool atLineStart, EmitFn &&emitSlice) {
    const TerminalHighlightFormats f = buildTerminalHighlightFormats(base);
    int pos = 0;

    if (atLineStart) {
        static const QRegularExpression colonPromptRe(
            QStringLiteral(R"(^([A-Za-z0-9._-]+@[A-Za-z0-9._-]+)(:)([^\s#$>]+)([#$>])(?:\s|$))"));
        static const QRegularExpression bracketPromptRe(
            QStringLiteral(R"(^(\[)([A-Za-z0-9._-]+@[A-Za-z0-9._-]+)(\s+)([^\]\s]+)(\])([#$>])(?:\s|$))"));
        if (const auto m = colonPromptRe.match(text); m.hasMatch()) {
            emitSlice(m.capturedStart(1), m.capturedLength(1), f.promptUserHost);
            emitSlice(m.capturedStart(2), m.capturedLength(2), f.muted);
            emitSlice(m.capturedStart(3), m.capturedLength(3), f.promptPath);
            const bool isRoot = text.mid(m.capturedStart(4), m.capturedLength(4)) == QStringLiteral("#");
            emitSlice(m.capturedStart(4), m.capturedLength(4), isRoot ? f.promptHash : f.promptDollar);
            pos = m.capturedEnd(4);
            highlightCommandTokens(text, pos, f, base, emitSlice);
            return;
        }
        if (const auto m = bracketPromptRe.match(text); m.hasMatch()) {
            emitSlice(m.capturedStart(1), m.capturedLength(1), f.muted);
            emitSlice(m.capturedStart(2), m.capturedLength(2), f.promptUserHost);
            emitSlice(m.capturedStart(3), m.capturedLength(3), base);
            emitSlice(m.capturedStart(4), m.capturedLength(4), f.promptPath);
            emitSlice(m.capturedStart(5), m.capturedLength(5), f.muted);
            const bool isRoot = text.mid(m.capturedStart(6), m.capturedLength(6)) == QStringLiteral("#");
            emitSlice(m.capturedStart(6), m.capturedLength(6), isRoot ? f.promptHash : f.promptDollar);
            pos = m.capturedEnd(6);
            highlightCommandTokens(text, pos, f, base, emitSlice);
            return;
        }
    }

    const int len = text.size();
    while (pos < len) {
        if (text.at(pos).isSpace()) {
            int end = pos + 1;
            while (end < len && text.at(end).isSpace())
                ++end;
            emitSlice(pos, end - pos, base);
            pos = end;
            continue;
        }
        const QChar ch = text.at(pos);
        if ((ch == QLatin1Char('"') || ch == QLatin1Char('\'')) && isQuoteOpenerBoundary(text, pos)) {
            const int close = findClosingQuote(text, pos, ch);
            if (close > pos) {
                emitSlice(pos, close + 1 - pos, f.stringLit);
                pos = close + 1;
                continue;
            }
        }
        if (ch == QLatin1Char('[') && (pos == 0 || text.at(pos - 1).isSpace())) {
            const int close = text.indexOf(QLatin1Char(']'), pos + 1);
            if (close > pos + 1 && close - pos <= 64) {
                const QString inner = text.mid(pos + 1, close - pos - 1);
                if (inWordSet(inner, {QStringLiteral("error"), QStringLiteral("err"), QStringLiteral("fail"), QStringLiteral("failed")}))
                    emitSlice(pos, close + 1 - pos, f.error);
                else if (inWordSet(inner, {QStringLiteral("warn"), QStringLiteral("warning")}))
                    emitSlice(pos, close + 1 - pos, f.warning);
                else if (inWordSet(inner, {QStringLiteral("ok"), QStringLiteral("active"), QStringLiteral("pass")}))
                    emitSlice(pos, close + 1 - pos, f.statusOk);
                else
                    emitSlice(pos, close + 1 - pos, f.muted);
                pos = close + 1;
                continue;
            }
        }
        int end = pos;
        while (end < len && !text.at(end).isSpace())
            ++end;
        const QString tok = text.mid(pos, end - pos);
        emitSlice(pos, end - pos, classifyOutputToken(tok, f, base));
        pos = end;
    }
}

VTermModifier modifiers(Qt::KeyboardModifiers keys) {
#ifdef Q_OS_MAC
    const bool control = keys.testFlag(Qt::MetaModifier);
#else
    const bool control = keys.testFlag(Qt::ControlModifier);
#endif
    return VTermModifier((control ? VTERM_MOD_CTRL : 0) |
        (keys.testFlag(Qt::ShiftModifier) ? VTERM_MOD_SHIFT : 0) |
        (keys.testFlag(Qt::AltModifier) ? VTERM_MOD_ALT : 0));
}

VTermKey terminalKey(int key) {
    if (Qt::Key_F1 <= key && key <= Qt::Key_F35) return VTermKey(VTERM_KEY_FUNCTION(key - Qt::Key_F1 + 1));
    switch (key) {
    case Qt::Key_Return: case Qt::Key_Enter: return VTERM_KEY_ENTER;
    case Qt::Key_Tab: case Qt::Key_Backtab: return VTERM_KEY_TAB;
    case Qt::Key_Backspace: return VTERM_KEY_BACKSPACE;
    case Qt::Key_Escape: return VTERM_KEY_ESCAPE;
    case Qt::Key_Up: return VTERM_KEY_UP;
    case Qt::Key_Down: return VTERM_KEY_DOWN;
    case Qt::Key_Left: return VTERM_KEY_LEFT;
    case Qt::Key_Right: return VTERM_KEY_RIGHT;
    case Qt::Key_Insert: return VTERM_KEY_INS;
    case Qt::Key_Delete: return VTERM_KEY_DEL;
    case Qt::Key_Home: return VTERM_KEY_HOME;
    case Qt::Key_End: return VTERM_KEY_END;
    case Qt::Key_PageUp: return VTERM_KEY_PAGEUP;
    case Qt::Key_PageDown: return VTERM_KEY_PAGEDOWN;
    default: return VTERM_KEY_NONE;
    }
}

void appendCodepoint(QString &text, uint32_t value) {
    if (value <= 0xffff) text.append(QChar(ushort(value)));
    else if (value <= 0x10ffff) {
        text.append(QChar(QChar::highSurrogate(value)));
        text.append(QChar(QChar::lowSurrogate(value)));
    }
}
}

class SshTerminal::Emulator {
public:
    struct Run { QString text; QTextCharFormat format; bool plainDefault = false; };
    using Line = QVector<Run>;
    struct Buffer { QTextDocument *document; int rows = 0; };

    explicit Emulator(SshTerminal *terminal)
        : normal{makeDocument(terminal)}, alternate{makeDocument(terminal)}, terminal_(terminal) {
        reset(terminal->cells());
    }
    ~Emulator() { vterm_free(term); }

    void applyThemePalette() {
        if (!state)
            return;
        const auto &spec = quesail::activeThemeSpec();
        const auto &c = spec.colors;
        const auto &e = spec.editor;
        const auto bright = [&spec](const QColor &base) {
            return spec.isDark ? base.lighter(122) : base.darker(115);
        };
        const QColor normalColors[8] = {
            QColor(spec.isDark ? c.bgCanvas : c.textPrimary),
            QColor(c.danger),
            QColor(c.success),
            QColor(c.warning),
            QColor(c.accent),
            QColor(e.quotedIdentifier),
            QColor(e.functionName),
            QColor(spec.isDark ? c.textSecondary : c.border)
        };
        for (int index = 0; index < 8; ++index) {
            const QColor &nc = normalColors[index];
            VTermColor value;
            vterm_color_rgb(&value, uint8_t(nc.red()), uint8_t(nc.green()), uint8_t(nc.blue()));
            vterm_state_set_palette_color(state, index, &value);

            const QColor bc = (index == 0) ? QColor(c.textMuted)
                            : (index == 7) ? QColor(spec.isDark ? c.textPrimary : c.bgSurface)
                                           : bright(nc);
            VTermColor brightValue;
            vterm_color_rgb(&brightValue, uint8_t(bc.red()), uint8_t(bc.green()), uint8_t(bc.blue()));
            vterm_state_set_palette_color(state, index + 8, &brightValue);
        }
    }

    void reset(const QSize &size) {
        if (term) vterm_free(term);
        term = vterm_new(size.height(), size.width());
        vterm_set_utf8(term, 1);
        state = vterm_obtain_state(term);
        screen = vterm_obtain_screen(term);
        cursorVisible = cursorBlink = true;
        alternateActive = false;
        mouseMode = VTERM_PROP_MOUSE_NONE;
        cursorShape = VTERM_PROP_CURSORSHAPE_BAR_LEFT;
        normal.document->clear();
        alternate.document->clear();
        normal.rows = alternate.rows = 0;
        pending.clear();
        directoryReport_.clear();
        receivingDirectory_ = false;
        clearHistory = false;
        dirtyRow = 0;
        vterm_output_set_callback(term, [](const char *bytes, size_t size, void *context) {
            auto *self = static_cast<Emulator *>(context);
            if (auto &send = self->terminal_->send_) send(QByteArray(bytes, int(size)));
        }, this);
        static const VTermScreenCallbacks callbacks = {
            [](VTermRect rect, void *context) {
                auto *self = static_cast<Emulator *>(context);
                self->dirtyRow = qMin(self->dirtyRow, rect.start_row);
                return 1;
            }, nullptr, nullptr,
            [](VTermProp prop, VTermValue *value, void *context) {
                auto *self = static_cast<Emulator *>(context);
                switch (prop) {
                case VTERM_PROP_CURSORVISIBLE: self->cursorVisible = value->boolean; break;
                case VTERM_PROP_CURSORBLINK: self->cursorBlink = value->boolean; break;
                case VTERM_PROP_CURSORSHAPE: self->cursorShape = value->number; break;
                case VTERM_PROP_ALTSCREEN: self->alternateActive = value->boolean; self->dirtyRow = 0; break;
                case VTERM_PROP_MOUSE: self->mouseMode = value->number; break;
                default: break;
                }
                return 1;
            }, nullptr, nullptr,
            [](int cols, const VTermScreenCell *cells, void *context) {
                auto *self = static_cast<Emulator *>(context);
                if (self->pending.size() >= 6000) self->pending.pop_front();
                self->pending.push_back(self->formatLine(cells, cols, 0));
                self->dirtyRow = 0;
                return 1;
            }, nullptr,
            [](void *context) {
                auto *self = static_cast<Emulator *>(context);
                self->pending.clear();
                self->clearHistory = true;
                self->dirtyRow = 0;
                return 1;
            }
        };
        vterm_screen_set_callbacks(screen, &callbacks, this);
        static const VTermStateFallbacks fallbacks = {
            nullptr, nullptr,
            [](int command, VTermStringFragment fragment, void *context) {
                if (command != 7) return 0;
                static_cast<Emulator *>(context)->reportDirectory(fragment);
                return 1;
            },
            nullptr, nullptr, nullptr, nullptr
        };
        vterm_screen_set_unrecognised_fallbacks(screen, &fallbacks, this);
        vterm_screen_enable_altscreen(screen, 1);
        vterm_screen_set_damage_merge(screen, VTERM_DAMAGE_ROW);
        vterm_screen_reset(screen, 1);
        applyThemePalette();
        applyPaletteFromTerminalTheme();
    }

    void applyPaletteFromTerminalTheme() {
        if (!state)
            return;
        if (terminal_->terminalTheme_.id == QLatin1String("quesail-dark") ||
            terminal_->terminalTheme_.id == QLatin1String("quesail-light")) {
            applyThemePalette();
            return;
        }
        const auto &pal = terminal_->terminalTheme_.ansiPalette;
        if (pal.size() < 16)
            return;
        for (int index = 0; index < 16; ++index) {
            const QColor c(pal.at(index));
            if (!c.isValid())
                continue;
            VTermColor value;
            vterm_color_rgb(&value, c.red(), c.green(), c.blue());
            vterm_state_set_palette_color(state, index, &value);
        }
    }

    void reportDirectory(VTermStringFragment fragment) {
        if (fragment.initial) {
            directoryReport_.clear();
            receivingDirectory_ = true;
        }
        if (!receivingDirectory_) return;
        if (fragment.len > size_t(8192 - directoryReport_.size())) {
            receivingDirectory_ = false;
            return;
        }
        directoryReport_.append(fragment.str, int(fragment.len));
        if (!fragment.final) return;
        receivingDirectory_ = false;
        const auto url = QUrl::fromEncoded(directoryReport_, QUrl::StrictMode);
        const auto path = url.path(QUrl::FullyDecoded);
        if (!url.isValid() || url.scheme() != "file" || url.hasFragment() || url.hasQuery() ||
            !url.userInfo().isEmpty() || url.port() != -1 || !path.startsWith('/') ||
            path.startsWith("//")) return;
        for (auto character : path)
            if (character.category() == QChar::Other_Control) return;
        if (auto &callback = terminal_->directoryReported) callback(url.host(), QDir::cleanPath(path));
    }

    Line formatLine(const VTermScreenCell *cells, int columns, int minimum, bool applySyntax = true) const {
        while (columns > minimum) {
            const auto &cell = cells[columns - 1];
            if (cell.chars[0] || !VTERM_COLOR_IS_DEFAULT_BG(&cell.bg) || cell.attrs.reverse) break;
            --columns;
        }
        Line line;
        for (int col = 0; col < columns; ++col) {
            const auto &cell = cells[col];
            if (cell.chars[0] == std::numeric_limits<uint32_t>::max()) continue;
            QTextCharFormat format;
            const auto color = [this](VTermColor value) {
                vterm_screen_convert_color_to_rgb(screen, &value);
                return QColor(value.rgb.red, value.rgb.green, value.rgb.blue);
            };
            const bool defaultFg = VTERM_COLOR_IS_DEFAULT_FG(&cell.fg);
            const bool defaultBg = VTERM_COLOR_IS_DEFAULT_BG(&cell.bg);
            const bool plainDefault = !cell.attrs.reverse && defaultFg && defaultBg &&
                                      !cell.attrs.bold && !cell.attrs.italic &&
                                      !cell.attrs.underline && !cell.attrs.strike;
            if (cell.attrs.reverse) {
                format.setForeground(defaultBg ? terminal_->palette().base() : QBrush(color(cell.bg)));
                format.setBackground(defaultFg ? terminal_->palette().text() : QBrush(color(cell.fg)));
            } else {
                if (!defaultFg) format.setForeground(color(cell.fg));
                if (!defaultBg) format.setBackground(color(cell.bg));
            }
            if (cell.attrs.bold) format.setFontWeight(QFont::Bold);
            if (cell.attrs.italic) format.setFontItalic(true);
            if (cell.attrs.underline) format.setFontUnderline(true);
            if (cell.attrs.strike) format.setFontStrikeOut(true);
            if (line.isEmpty() || line.last().format != format || line.last().plainDefault != plainDefault)
                line.append({{}, format, plainDefault});
            auto &text = line.last().text;
            if (cell.attrs.conceal || !cell.chars[0]) text += cell.width > 1 ? QString(cell.width, ' ') : QStringLiteral(" ");
            else for (const auto value : cell.chars) {
                if (!value) break;
                appendCodepoint(text, value);
            }
        }
        if (applySyntax && !alternateActive && !line.isEmpty())
            return highlightPlainRuns(line);
        return line;
    }

    Line highlightPlainRuns(const Line &raw) const {
        Line out;
        out.reserve(raw.size());
        bool atLineStart = true;
        auto pushSlice = [&out](const QString &slice, const QTextCharFormat &fmt) {
            if (slice.isEmpty())
                return;
            if (!out.isEmpty() && out.last().format == fmt)
                out.last().text += slice;
            else
                out.append({slice, fmt, false});
        };
        for (const auto &run : raw) {
            if (!run.plainDefault || run.text.size() > maxSyntaxLineLength) {
                pushSlice(run.text, run.format);
                atLineStart = false;
                continue;
            }
            highlightPlainSegment(run.text, run.format, atLineStart,
                                  [&run, &pushSlice](int start, int len, const QTextCharFormat &fmt) {
                                      pushSlice(run.text.mid(start, len), fmt);
                                  });
            atLineStart = false;
        }
        return out;
    }

    Buffer normal, alternate;
    VTerm *term = nullptr;
    VTermState *state = nullptr;
    VTermScreen *screen = nullptr;
    std::deque<Line> pending;
    bool alternateActive = false, clearHistory = false, cursorVisible = true, cursorBlink = true;
    int dirtyRow = 0, mouseMode = 0, cursorShape = 0;
private:
    static QTextDocument *makeDocument(SshTerminal *parent) {
        auto *document = new QTextDocument(parent);
        document->setDocumentLayout(new QPlainTextDocumentLayout(document));
        document->setDefaultFont(resolvedTerminalFont());
        document->setDocumentMargin(2.0);
        document->setUndoRedoEnabled(false);
        return document;
    }
    SshTerminal *terminal_;
    QByteArray directoryReport_;
    bool receivingDirectory_ = false;
};

SshTerminal::SshTerminal(QWidget* parent)
    : QPlainTextEdit(parent), blink_(this), highlightTimer_(this), semanticTimer_(this) {
    setObjectName("sshTerminal");
    setAccessibleName("SSH 终端");
    setReadOnly(true);
    setTabChangesFocus(false);
    setLineWrapMode(QPlainTextEdit::NoWrap);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setMouseTracking(true);
    setCursorWidth(0);
    blink_.setObjectName("sshCursorBlink");
    connect(&blink_, &QTimer::timeout, this, [this] {
        cursorOn_ = !cursorOn_;
        viewport()->update(cursorRect(position_).adjusted(0, 0, 12, 0));
    });
    highlightTimer_.setSingleShot(true);
    highlightTimer_.setInterval(130);
    connect(&highlightTimer_, &QTimer::timeout, this, [this] { updateHighlights(); });

    semanticTimer_.setSingleShot(true);
    semanticTimer_.setInterval(quesail::ui::kSshSemanticDebounceMs);
    connect(&semanticTimer_, &QTimer::timeout, this, [this] { updateSemanticHighlights(); });
    connect(verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int) {
        if (!compiledSemanticRules_.isEmpty())
            scheduleSemanticHighlights(quesail::ui::kSshSemanticDebounceMs);
    });

    terminalTheme_ = quesail::ui::sshTerminalThemeById(
        quesail::activeThemeSpec().isDark ? QStringLiteral("quesail-dark")
                                          : QStringLiteral("quesail-light"));
    emulator_ = std::make_unique<Emulator>(this);
    applyTerminalAppearance();
    applyTerminalTheme();
    quesail::ui::bindThemeRefresh(this, [this] {
        if (terminalTheme_.id == QLatin1String("quesail-dark") ||
            terminalTheme_.id == QLatin1String("quesail-light")) {
            terminalTheme_ = quesail::ui::sshTerminalThemeById(
                quesail::activeThemeSpec().isDark ? QStringLiteral("quesail-dark")
                                                  : QStringLiteral("quesail-light"));
        }
        applyTerminalAppearance();
        applyTerminalTheme();
    });
    render();
}

SshTerminal::~SshTerminal() = default;

void SshTerminal::applyTerminalAppearance() {
    const QFont mono = resolvedTerminalFont();
    setFont(mono);
    setStyleSheet(QStringLiteral("QPlainTextEdit#sshTerminal { font-family: \"%1\"; font-size: %2px; padding: 3px 5px; }")
                      .arg(QFontInfo(mono).family())
                      .arg(mono.pixelSize()));
    if (!emulator_)
        return;
    for (auto *doc : {emulator_->normal.document, emulator_->alternate.document}) {
        if (doc) {
            doc->setDefaultFont(mono);
            doc->setDocumentMargin(2.0);
        }
    }
    emulator_->applyThemePalette();
    emulator_->dirtyRow = 0;
    syncTerminalSize();
    render();
}

QSize SshTerminal::cells() const {
    const QFont activeFont = document() ? document()->defaultFont() : font();
    const QFontMetricsF metrics(activeFont);
    const qreal charWidth = qMax<qreal>(1.0, metrics.horizontalAdvance(QLatin1Char('M')));
    const qreal lineHeight = qMax<qreal>(1.0, metrics.lineSpacing());
    const qreal margin = (document() ? document()->documentMargin() : 2.0) * 2.0;
    const qreal availWidth = qMax<qreal>(0.0, viewport()->width() - margin - 4.0);
    const qreal availHeight = qMax<qreal>(0.0, viewport()->height() - margin - 2.0);
    return {qBound(1, int(std::floor(availWidth / charWidth)), maxColumns),
            qBound(1, int(std::floor(availHeight / lineHeight)), maxRows)};
}

void SshTerminal::setSender(std::function<void(QByteArray)> send) {
    send_ = std::move(send);
    setAttribute(Qt::WA_InputMethodEnabled, bool(send_));
    if (!send_) preedit_.clear();
    if (hasFocus()) QGuiApplication::inputMethod()->update(Qt::ImEnabled | Qt::ImCursorRectangle);
    restartBlink();
}

void SshTerminal::setCursorAppearance(SshCursorStyle style, bool blinking) {
    cursorStyle_ = style;
    blinkEnabled_ = blinking;
    restartBlink();
}

QVariant SshTerminal::inputMethodQuery(Qt::InputMethodQuery query) const {
    switch (query) {
    case Qt::ImEnabled: return bool(send_);
    case Qt::ImCursorRectangle: {
        auto rect = cursorRect(position_);
        rect.setWidth(qMax(2, rect.width()));
        rect.translate(viewport()->mapTo(this, QPoint{}));
        const QFontMetricsF metrics(document() ? document()->defaultFont() : font());
        rect.translate(int(std::round(metrics.horizontalAdvance(preedit_.left(preeditCursor_)))), 0);
        return rect;
    }
    case Qt::ImSurroundingText: case Qt::ImCurrentSelection: return QString{};
    case Qt::ImCursorPosition: case Qt::ImAnchorPosition: case Qt::ImAbsolutePosition: return 0;
    default: return QPlainTextEdit::inputMethodQuery(query);
    }
}

void SshTerminal::restartBlink() {
    cursorOn_ = true;
    const int period = QApplication::cursorFlashTime();
    if (send_ && hasFocus() && emulator_->cursorVisible && blinkEnabled_ && emulator_->cursorBlink && period > 0)
        blink_.start(qMax(120, period / 2));
    else
        blink_.stop();
    viewport()->update();
}

void SshTerminal::render() {
    auto &engine = *emulator_;
    auto &buffer = engine.alternateActive ? engine.alternate : engine.normal;
    const bool changedScreen = document() != buffer.document;
    if (changedScreen) setDocument(buffer.document);
    auto *doc = buffer.document;
    const auto vertical = verticalScrollBar()->value();
    const bool follow = changedScreen || (!textCursor().hasSelection() && vertical == verticalScrollBar()->maximum());
    int rows = 0, cols = 0;
    vterm_get_size(engine.term, &rows, &cols);
    VTermPos caret;
    vterm_state_get_cursorpos(engine.state, &caret);
    const bool appendHistory = !engine.alternateActive && (!engine.pending.empty() || engine.clearHistory);
    VTermScreenCell cells[maxColumns]{};
    auto readRow = [&](int row) {
        for (int col = 0; col < cols; ++col)
            vterm_screen_get_cell(engine.screen, {row,col}, &cells[col]);
    };
    int visibleRows = rows;
    // Shell scrollback excludes unused trailing rows. Alternate screens keep their full grid.
    if (!engine.alternateActive) while (visibleRows > caret.row + 1) {
        readRow(visibleRows - 1);
        const auto line = engine.formatLine(cells, cols, 0, false);
        if (!line.isEmpty()) break;
        --visibleRows;
    }
    const int historyRows = buffer.rows ? doc->blockCount() - buffer.rows : 0;
    const int first = changedScreen || appendHistory || !buffer.rows ? 0 :
        qMin(engine.dirtyRow, qMin(visibleRows, buffer.rows) - 1);
    QTextCursor edit(doc);
    edit.beginEditBlock();
    if (engine.clearHistory && !engine.alternateActive) {
        edit.select(QTextCursor::Document);
        edit.removeSelectedText();
        engine.clearHistory = false;
    } else if (auto block = doc->findBlockByNumber(historyRows + first); block.isValid()) {
        edit.setPosition(block.position());
        edit.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
        edit.removeSelectedText();
    }
    const auto appendLine = [&edit](const Emulator::Line &line) {
        for (const auto &run : line) edit.insertText(run.text, run.format);
    };
    if (!engine.alternateActive) {
        for (const auto &line : engine.pending) {
            appendLine(line);
            edit.insertBlock();
        }
        engine.pending.clear();
    }
    for (int row = first; row < visibleRows; ++row) {
        if (row != first) edit.insertBlock();
        readRow(row);
        appendLine(engine.formatLine(cells, cols, row == caret.row ? caret.col : 0));
    }
    buffer.rows = visibleRows;
    const int excess = doc->characterCount() - maxHistoryCharacters;
    if (excess > 0) {
        QTextCursor trim(doc);
        trim.setPosition(doc->findBlock(excess).position());
        trim.movePosition(QTextCursor::Start, QTextCursor::KeepAnchor);
        trim.removeSelectedText();
    }
    engine.dirtyRow = rows;
    edit.endEditBlock();
    const int screenStart = doc->blockCount() - buffer.rows;
    const auto cursorBlock = doc->findBlockByNumber(screenStart + qBound(0, caret.row, visibleRows - 1));
    readRow(caret.row);
    int offset = 0;
    const auto prefix = engine.formatLine(cells, qBound(0, caret.col, cols), qBound(0, caret.col, cols), false);
    for (const auto &run : prefix) offset += run.text.size();
    position_ = QTextCursor(cursorBlock);
    position_.setPosition(cursorBlock.position() + qMin(offset, cursorBlock.length() - 1));
    if (follow) {
        setTextCursor(position_);
        ensureCursorVisible();
    } else verticalScrollBar()->setValue(vertical);
    if (!searchText_.isEmpty() && !highlightTimer_.isActive()) highlightTimer_.start();
    if (!compiledSemanticRules_.isEmpty()) {
        const bool highThroughput = burstTimer_.isValid() && burstTimer_.elapsed() < 200 && burstBytes_ > 128 * 1024;
        scheduleSemanticHighlights(highThroughput ? 150 : quesail::ui::kSshSemanticDebounceMs);
    }
    if (send_ && hasFocus()) QGuiApplication::inputMethod()->update(Qt::ImCursorRectangle);
    restartBlink();
}

void SshTerminal::setZmodemActive(bool active) {
    zmodemActive_ = active;
    if (active)
        zmodemDetectTail_.clear();
}

void SshTerminal::output(const QByteArray &bytes) {
    if (zmodemActive_) {
        if (zmodemDataReceived)
            zmodemDataReceived(bytes);
        return;
    }
    if (zmodemTriggered && !bytes.isEmpty()) {
        QByteArray probe = zmodemDetectTail_ + bytes;
        const auto trigger = quesail::detectZmodemTrigger(probe);
        if (trigger == quesail::ZmodemTrigger::ReceiveFromRemote ||
            trigger == quesail::ZmodemTrigger::SendToRemote) {
            const int headerPos = probe.indexOf(QByteArrayLiteral("**\x18" "B"));
            const QByteArray startSlice = headerPos >= 0 ? probe.mid(headerPos) : bytes;
            zmodemDetectTail_.clear();
            zmodemTriggered(trigger, startSlice);
            if (zmodemActive_)
                return;
        } else {
            zmodemDetectTail_ = probe.right(16);
        }
    }
    if (!burstTimer_.isValid() || burstTimer_.elapsed() > 250) {
        burstTimer_.restart();
        burstBytes_ = bytes.size();
    } else {
        burstBytes_ += bytes.size();
    }
    vterm_input_write(emulator_->term, bytes.constData(), size_t(bytes.size()));
    vterm_screen_flush_damage(emulator_->screen);
    render();
}

void SshTerminal::reset() {
    emulator_->reset(cells());
    pendingInputLine_.clear();
    usedHistoryOrTab_ = false;
    zmodemActive_ = false;
    zmodemDetectTail_.clear();
    render();
}

void SshTerminal::setSearch(QString text, bool regularExpression, bool caseSensitive) {
    searchText_ = std::move(text);
    searchRegex_ = regularExpression;
    searchCase_ = caseSensitive;
    updateHighlights();
}

void SshTerminal::updateHighlights() {
    matches_.clear();
    if (!searchText_.isEmpty()) {
        const auto pattern = searchRegex_ ? "(*LIMIT_MATCH=10000)(*LIMIT_DEPTH=1000)" + searchText_
                                         : QRegularExpression::escape(searchText_);
        const QRegularExpression regex(pattern, searchCase_ ? QRegularExpression::NoPatternOption :
                                       QRegularExpression::CaseInsensitiveOption);
        if (regex.isValid()) {
            QTextCursor current(document());
            QColor tint = palette().highlight().color();
            tint.setAlpha(90);
            while (matches_.size() < maxMatches) {
                auto match = document()->find(regex, current);
                if (match.isNull()) break;
                if (!match.hasSelection()) {
                    current = match;
                    if (!current.movePosition(QTextCursor::NextCharacter)) break;
                    continue;
                }
                QTextEdit::ExtraSelection selection;
                selection.cursor = match;
                selection.format.setBackground(tint);
                matches_.append(selection);
                current = match;
            }
        }
    }
    applyCombinedExtraSelections();
}

void SshTerminal::applyCombinedExtraSelections() {
    QList<QTextEdit::ExtraSelection> combined;
    combined.reserve(semanticSelections_.size() + matches_.size());
    combined.append(semanticSelections_);
    combined.append(matches_);
    setExtraSelections(combined);
}

void SshTerminal::scheduleSemanticHighlights(int delayMs) {
    semanticTimer_.start(qMax(1, delayMs));
}

void SshTerminal::updateSemanticHighlights() {
    semanticSelections_.clear();
    if (compiledSemanticRules_.isEmpty() || (emulator_ && emulator_->alternateActive)) {
        applyCombinedExtraSelections();
        return;
    }

    QVector<QTextBlock> visibleBlocks;
    QTextBlock block = firstVisibleBlock();
    const int viewportBottom = viewport()->height();
    int overscanRemaining = 4;
    while (block.isValid()) {
        if (!block.isVisible()) {
            block = block.next();
            continue;
        }
        const QRectF geom = blockBoundingGeometry(block).translated(contentOffset());
        if (geom.top() > viewportBottom) {
            if (overscanRemaining <= 0)
                break;
            --overscanRemaining;
        }
        visibleBlocks.push_back(block);
        block = block.next();
    }

    semanticSelections_ = quesail::ui::computeVisibleSemanticHighlights(
        visibleBlocks, terminalTheme_, compiledSemanticRules_);
    applyCombinedExtraSelections();
}

void SshTerminal::setTerminalTheme(const QString &themeId) {
    terminalTheme_ = quesail::ui::sshTerminalThemeById(themeId);
    applyTerminalTheme();
}

void SshTerminal::setSemanticHighlightPreset(const QString &presetId) {
    semanticPresetId_ = presetId.trimmed().toLower();
    compiledSemanticRules_ = quesail::ui::compileSshSemanticRules(
        semanticPresetId_, customSemanticRules_);
    if (compiledSemanticRules_.isEmpty()) {
        semanticTimer_.stop();
        semanticSelections_.clear();
        applyCombinedExtraSelections();
    } else {
        updateSemanticHighlights();
    }
}

void SshTerminal::setCustomSemanticRules(const QVector<quesail::ui::SshSemanticHighlightRule> &rules) {
    customSemanticRules_ = rules;
    compiledSemanticRules_ = quesail::ui::compileSshSemanticRules(
        semanticPresetId_, customSemanticRules_);
    if (compiledSemanticRules_.isEmpty()) {
        semanticTimer_.stop();
        semanticSelections_.clear();
        applyCombinedExtraSelections();
    } else {
        updateSemanticHighlights();
    }
}

void SshTerminal::applyTerminalTheme() {
    const auto fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    const auto activeSpec = quesail::activeThemeSpec();
    const QString bg = terminalTheme_.background.isEmpty() ? activeSpec.editor.background : terminalTheme_.background;
    const QString fg = terminalTheme_.foreground.isEmpty() ? activeSpec.editor.foreground : terminalTheme_.foreground;
    const QString selBg = terminalTheme_.selectionBg.isEmpty() ? activeSpec.editor.selectionBg : terminalTheme_.selectionBg;
    const QString selFg = terminalTheme_.selectionFg.isEmpty() ? activeSpec.editor.selectionFg : terminalTheme_.selectionFg;

    QPalette pal = palette();
    pal.setColor(QPalette::Base, QColor(bg));
    pal.setColor(QPalette::Text, QColor(fg));
    pal.setColor(QPalette::Highlight, QColor(selBg));
    pal.setColor(QPalette::HighlightedText, QColor(selFg));
    setPalette(pal);

    setStyleSheet(QStringLiteral(
        "QPlainTextEdit#sshTerminal { font-family: \"%1\"; background: %2; color: %3; "
        "selection-background-color: %4; selection-color: %5; }")
        .arg(QFontInfo(fixed).family(), bg, fg, selBg, selFg));

    if (emulator_)
        emulator_->applyPaletteFromTerminalTheme();
    if (!compiledSemanticRules_.isEmpty())
        updateSemanticHighlights();
    viewport()->update();
}

void SshTerminal::setCommandGuard(std::shared_ptr<quesail::ui::SshCommandGuard> guard) {
    commandGuard_ = std::move(guard);
}

void SshTerminal::setSshEnvironment(quesail::SshEnvironment env) {
    sshEnvironment_ = env;
}

bool SshTerminal::isAlternateScreenActive() const {
    return emulator_ && emulator_->alternateActive;
}

bool SshTerminal::checkCommandAllowed(const QString &command) {
    if (!commandGuard_)
        return true;
    const bool altScreen = emulator_ && emulator_->alternateActive;
    const auto eval = commandGuard_->evaluateInput(command, sshEnvironment_, altScreen);
    if (eval.action == quesail::ui::SshGuardAction::Allow)
        return true;
    if (eval.action == quesail::ui::SshGuardAction::Warn) {
        if (commandGuardNoticed)
            commandGuardNoticed(eval, command);
        return true;
    }
    if (confirmGuardedCommand)
        return confirmGuardedCommand(eval, command);
    if (eval.action == quesail::ui::SshGuardAction::Block) {
        if (commandGuardNoticed)
            commandGuardNoticed(eval, command);
        return false;
    }
    QMessageBox prompt(QMessageBox::Warning,
                       quesail::trText(QStringLiteral("确认执行高危 SSH 命令")),
                       quesail::trText(QStringLiteral("%1\n\n%2"))
                           .arg(eval.summary, command.left(512)),
                       QMessageBox::Yes | QMessageBox::Cancel,
                       this);
    prompt.setTextFormat(Qt::PlainText);
    prompt.setDefaultButton(QMessageBox::Cancel);
    return prompt.exec() == QMessageBox::Yes;
}

int SshTerminal::findNext(bool backwards) {
    updateHighlights();
    if (matches_.isEmpty()) return 0;
    const int position = backwards ? textCursor().selectionStart() : textCursor().selectionEnd();
    auto cursor = backwards ? matches_.last().cursor : matches_.first().cursor;
    if (backwards) {
        for (auto entry = matches_.crbegin(); entry != matches_.crend(); ++entry)
            if (entry->cursor.selectionEnd() <= position) { cursor = entry->cursor; break; }
    } else {
        for (const auto &entry : std::as_const(matches_))
            if (entry.cursor.selectionStart() >= position) { cursor = entry.cursor; break; }
    }
    setTextCursor(cursor);
    ensureCursorVisible();
    return matches_.size();
}

bool SshTerminal::event(QEvent* event) {
    if (event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent*>(event);
        if (key->matches(QKeySequence::Find) && searchRequested) { searchRequested(); return true; }
        if (send_ && (key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab)) {
            keyPressEvent(key);
            return true;
        }
    } else if (event->type() == QEvent::ShortcutOverride) {
        auto *key = static_cast<QKeyEvent*>(event);
        if (key->modifiers() == (Qt::ControlModifier | Qt::ShiftModifier) &&
            (key->key() == Qt::Key_K || key->key() == Qt::Key_L)) return QPlainTextEdit::event(event);
        if ((searchRequested && key->matches(QKeySequence::Find)) || (send_ &&
            (terminalKey(key->key()) != VTERM_KEY_NONE || (modifiers(key->modifiers()) & VTERM_MOD_CTRL) ||
             key->matches(QKeySequence::Copy) || key->matches(QKeySequence::Paste)))) {
            event->accept();
            return true;
        }
    }
    return QPlainTextEdit::event(event);
}

void SshTerminal::paintEvent(QPaintEvent* event) {
    QPlainTextEdit::paintEvent(event);
    if (!send_ || !hasFocus()) return;
    auto caret = cursorRect(position_);
    caret.setWidth(2);
    if (!viewport()->rect().intersects(caret)) return;
    QPainter painter(viewport());
    const QFontMetricsF metrics(document() ? document()->defaultFont() : font());
    if (!preedit_.isEmpty()) {
        auto area = caret;
        area.setWidth(int(std::ceil(metrics.horizontalAdvance(preedit_))) + 2);
        painter.fillRect(area, palette().base());
        auto composingFont = document() ? document()->defaultFont() : font();
        composingFont.setUnderline(true);
        painter.setFont(composingFont);
        painter.setPen(palette().text().color());
        painter.drawText(area, Qt::AlignLeft | Qt::AlignVCenter, preedit_);
        area.setLeft(caret.x() + int(std::round(metrics.horizontalAdvance(preedit_.left(preeditCursor_)))));
        area.setWidth(2);
        painter.fillRect(area, palette().text());
        return;
    }
    if (!cursorOn_ || !emulator_->cursorVisible || textCursor().hasSelection()) return;
    const int width = qMax(1, int(std::round(metrics.horizontalAdvance(QLatin1Char('M')))));
    int shape = emulator_->cursorShape;
    switch (cursorStyle_) {
    case SshCursorStyle::Remote: break;
    case SshCursorStyle::Block: shape = VTERM_PROP_CURSORSHAPE_BLOCK; break;
    case SshCursorStyle::Bar: shape = VTERM_PROP_CURSORSHAPE_BAR_LEFT; break;
    case SshCursorStyle::Underline: shape = VTERM_PROP_CURSORSHAPE_UNDERLINE; break;
    }
    switch (shape) {
    case VTERM_PROP_CURSORSHAPE_BLOCK:
        caret.setWidth(width);
        painter.fillRect(caret, QColor(palette().text().color().red(), palette().text().color().green(), palette().text().color().blue(), 100));
        break;
    case VTERM_PROP_CURSORSHAPE_UNDERLINE:
        painter.fillRect(QRect(caret.x(), caret.bottom() - 1, width, 2), palette().text());
        break;
    default: painter.fillRect(QRect(caret.x(), caret.y(), 2, caret.height()), palette().text()); break;
    }
}

void SshTerminal::syncTerminalSize() {
    if (!emulator_) return;
    const auto size = cells();
    int rows = 0, cols = 0;
    vterm_get_size(emulator_->term, &rows, &cols);
    if (rows == size.height() && cols == size.width()) return;
    vterm_set_size(emulator_->term, size.height(), size.width());
    vterm_screen_flush_damage(emulator_->screen);
    if (resized) resized(size.width(), size.height());
    render();
    if (!compiledSemanticRules_.isEmpty())
        scheduleSemanticHighlights(quesail::ui::kSshSemanticDebounceMs);
}

void SshTerminal::resizeEvent(QResizeEvent* event) {
    QPlainTextEdit::resizeEvent(event);
    syncTerminalSize();
}

void SshTerminal::showEvent(QShowEvent* event) {
    QPlainTextEdit::showEvent(event);
    syncTerminalSize();
}

void SshTerminal::focusInEvent(QFocusEvent* event) {
    QPlainTextEdit::focusInEvent(event);
    if (emulator_) {
        vterm_state_focus_in(emulator_->state);
        restartBlink();
    }
}

void SshTerminal::focusOutEvent(QFocusEvent* event) {
    QPlainTextEdit::focusOutEvent(event);
    if (emulator_) vterm_state_focus_out(emulator_->state);
    blink_.stop();
    preedit_.clear();
    viewport()->update();
}

void SshTerminal::keyPressEvent(QKeyEvent* event) {
    if (!send_) { QPlainTextEdit::keyPressEvent(event); return; }
    if (event->matches(QKeySequence::Copy) && textCursor().hasSelection()) { copy(); return; }
    if (event->matches(QKeySequence::Paste)) { pasteText(); return; }
#ifdef Q_OS_MAC
    if (event->matches(QKeySequence::SelectAll)) { selectAll(); return; }
    if (event->modifiers().testFlag(Qt::ControlModifier)) { event->ignore(); return; }
#endif
    const auto mod = modifiers(event->modifiers());
    const auto key = terminalKey(event->key());
    const bool altActive = emulator_ && emulator_->alternateActive;
    if (altActive) {
        pendingInputLine_.clear();
        usedHistoryOrTab_ = false;
    } else if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
        const QString screenLine = position_.block().isValid() ? position_.block().text() : QString();
        const QString screenCmd = quesail::ui::SshCommandGuard::extractCommandFromPromptLine(screenLine);
        const QString candidate = (usedHistoryOrTab_ || pendingInputLine_.trimmed().isEmpty())
            ? screenCmd
            : pendingInputLine_;
        if (!checkCommandAllowed(candidate)) {
            event->accept();
            return;
        }
        pendingInputLine_.clear();
        usedHistoryOrTab_ = false;
    } else if ((mod & VTERM_MOD_CTRL) &&
               (event->key() == Qt::Key_C || event->key() == Qt::Key_U || event->key() == Qt::Key_D)) {
        pendingInputLine_.clear();
        usedHistoryOrTab_ = false;
    } else if (event->key() == Qt::Key_Backspace) {
        if (!pendingInputLine_.isEmpty())
            pendingInputLine_.chop(1);
    } else if (event->key() == Qt::Key_Up || event->key() == Qt::Key_Down ||
               event->key() == Qt::Key_Tab || event->key() == Qt::Key_Backtab) {
        usedHistoryOrTab_ = true;
    } else if (!(mod & VTERM_MOD_CTRL) && !event->text().isEmpty()) {
        const QString t = event->text();
        for (const QChar ch : t) {
            if (!ch.isNull() && ch.category() != QChar::Other_Control && pendingInputLine_.size() < 4096)
                pendingInputLine_.append(ch);
        }
    }

    if (key != VTERM_KEY_NONE) vterm_keyboard_key(emulator_->term, key, mod);
    else if ((mod & VTERM_MOD_CTRL) && event->key() >= Qt::Key_A && event->key() <= Qt::Key_Z)
        vterm_keyboard_unichar(emulator_->term, uint32_t('a' + event->key() - Qt::Key_A), mod);
    else for (const auto codepoint : event->text().toUcs4())
        vterm_keyboard_unichar(emulator_->term, codepoint, mod);
    setTextCursor(position_);
    ensureCursorVisible();
    restartBlink();
    event->accept();
}

void SshTerminal::inputMethodEvent(QInputMethodEvent* event) {
    if (!send_) { event->ignore(); return; }
    preedit_ = event->preeditString();
    preeditCursor_ = preedit_.size();
    for (const auto &attribute : event->attributes())
        if (attribute.type == QInputMethodEvent::Cursor)
            preeditCursor_ = qBound(0, attribute.start, int(preedit_.size()));
    if (!event->commitString().isEmpty()) {
        if (!(emulator_ && emulator_->alternateActive) && pendingInputLine_.size() < 4096)
            pendingInputLine_.append(event->commitString().left(4096 - pendingInputLine_.size()));
        send_(event->commitString().toUtf8());
    }
    QGuiApplication::inputMethod()->update(Qt::ImCursorRectangle);
    event->accept();
    restartBlink();
}

void SshTerminal::contextMenuEvent(QContextMenuEvent* event) {
    QMenu menu(this);
    auto *copyAction = menu.addAction("复制");
    copyAction->setEnabled(textCursor().hasSelection());
    connect(copyAction, &QAction::triggered, this, &QPlainTextEdit::copy);
    auto *pasteAction = menu.addAction("粘贴到终端");
    pasteAction->setEnabled(bool(send_));
    connect(pasteAction, &QAction::triggered, this, [this] { pasteText(); });
    auto *findAction = menu.addAction("查找");
    connect(findAction, &QAction::triggered, this, [this] { if (searchRequested) searchRequested(); });
    menu.exec(event->globalPos());
}

void SshTerminal::pasteText() {
    if (!send_) return;
    auto text = QApplication::clipboard()->text();
    const QString bounded = text.left(128 * 1024);
    if (!checkCommandAllowed(bounded))
        return;
    text = bounded;
    text.replace("\r\n", "\n");
    text.replace('\n', '\r');
    text.remove(QChar(27));
    pasteBytes(text.toUtf8());
}

bool SshTerminal::insertCommand(const QString &command, bool execute) {
    if (!send_ || command.trimmed().isEmpty() || command.size() > 4096) return false;
    for (const auto character : command)
        if (character.category() == QChar::Other_Control || character == QChar::LineSeparator ||
            character == QChar::ParagraphSeparator) return false;
    if (!checkCommandAllowed(command))
        return false;
    pasteBytes(command.toUtf8());
    if (execute) send_(QByteArray(1, '\r'));
    return true;
}

void SshTerminal::pasteBytes(const QByteArray &bytes) {
    vterm_keyboard_start_paste(emulator_->term);
    send_(bytes);
    vterm_keyboard_end_paste(emulator_->term);
    restartBlink();
}

bool SshTerminal::sendMouse(QMouseEvent* event, bool pressed) {
    if (!send_ || !emulator_->mouseMode || event->modifiers().testFlag(Qt::ShiftModifier)) return false;
    const auto point = event->pos();
    const auto mod = modifiers(event->modifiers());
    const auto line = cursorForPosition(point).block().blockNumber();
    const int row = line - (document()->blockCount() - (emulator_->alternateActive ? emulator_->alternate.rows : emulator_->normal.rows));
    if (row < 0) return false;
    const QFontMetricsF metrics(document() ? document()->defaultFont() : font());
    const int col = qBound(0, int((point.x() - document()->documentMargin() + horizontalScrollBar()->value()) /
                           qMax<qreal>(1.0, metrics.horizontalAdvance(QLatin1Char('M')))), cells().width() - 1);
    vterm_mouse_move(emulator_->term, row, col, mod);
    const int button = event->button() == Qt::LeftButton ? 1 : event->button() == Qt::MiddleButton ? 2 :
                       event->button() == Qt::RightButton ? 3 : 0;
    if (button) vterm_mouse_button(emulator_->term, button, pressed, mod);
    event->accept();
    return true;
}

void SshTerminal::mousePressEvent(QMouseEvent* event) {
    if (!sendMouse(event, true)) QPlainTextEdit::mousePressEvent(event);
}
void SshTerminal::mouseReleaseEvent(QMouseEvent* event) {
    if (!sendMouse(event, false)) QPlainTextEdit::mouseReleaseEvent(event);
}
void SshTerminal::mouseMoveEvent(QMouseEvent* event) {
    if (!sendMouse(event, false)) QPlainTextEdit::mouseMoveEvent(event);
}
void SshTerminal::wheelEvent(QWheelEvent* event) {
    if (!send_ || !emulator_->mouseMode || event->modifiers().testFlag(Qt::ShiftModifier)) {
        QPlainTextEdit::wheelEvent(event);
        return;
    }
    const int direction = event->angleDelta().y();
    const int count = qBound(1, qAbs(direction) / 120, 12);
    const auto mod = modifiers(event->modifiers());
    for (int i = 0; direction && i < count; ++i)
        vterm_mouse_button(emulator_->term, direction > 0 ? 4 : 5, true, mod);
    event->accept();
}
