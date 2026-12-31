#!/usr/bin/env python3
"""Static check for Qt 6-only, Qt 5.15-ambiguous, or C++20-only constructs that break QUESAIL_WIN7 (Qt 5.15 / C++17)."""

from __future__ import annotations

import argparse
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
CHECK_ROOTS = ("apps", "src", "include", "tests")
HEADER_ROOTS = ("include", "src", "apps")
ALLOWED_EXTS = {".cpp", ".hpp", ".h", ".mm"}
HEADER_EXTS = {".hpp", ".h"}
ALLOW_MARKER_RE = re.compile(r"(?://|/\*)\s*qt5-compat-allow\s*:")

QT6_GE_RE = re.compile(
    r"^\s*#\s*(?:if|elif)\b.*?(?:"
    r"QT_VERSION\s*>=\s*QT_VERSION_CHECK\(\s*[6-9]\s*|"
    r"QT_VERSION\s*>=\s*0x0[6-9]"
    r")"
)
QT6_LT_RE = re.compile(
    r"^\s*#\s*(?:if|elif)\b.*?(?:"
    r"QT_VERSION\s*<\s*QT_VERSION_CHECK\(\s*[6-9]\s*|"
    r"QT_VERSION\s*<\s*0x0[6-9]"
    r")"
)
NOT_WIN7_RE = re.compile(
    r"^\s*#\s*ifndef\s+QUESAIL_WIN7\b|"
    r"^\s*#\s*(?:if|elif)\s+!\s*defined\s*\(\s*QUESAIL_WIN7\s*\)|"
    r"^\s*#\s*(?:if|elif)\s+!\s*QUESAIL_WIN7\b"
)
IS_WIN7_RE = re.compile(
    r"^\s*#\s*ifdef\s+QUESAIL_WIN7\b|"
    r"^\s*#\s*(?:if|elif)\s+defined\s*\(\s*QUESAIL_WIN7\s*\)"
)
GCC_LT9_RE = re.compile(
    r"^\s*#\s*(?:if|elif)\b.*(?:__GNUC__\s*<\s*9\b|QUESAIL_SQL_NO_STD_FILESYSTEM\b)|"
    r"^\s*#\s*ifdef\s+QUESAIL_SQL_NO_STD_FILESYSTEM\b"
)
NOT_GCC_LT9_RE = re.compile(
    r"^\s*#\s*ifndef\s+QUESAIL_SQL_NO_STD_FILESYSTEM\b|"
    r"^\s*#\s*(?:if|elif)\s+!\s*defined\s*\(\s*QUESAIL_SQL_NO_STD_FILESYSTEM\s*\)"
)
PP_IF_RE = re.compile(r"^\s*#\s*(?:if|ifdef|ifndef)\b")
PP_ELSE_RE = re.compile(r"^\s*#\s*else\b")
PP_ELIF_RE = re.compile(r"^\s*#\s*elif\b")
PP_ENDIF_RE = re.compile(r"^\s*#\s*endif\b")
HUNK_RE = re.compile(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,\d+)? @@")

WHEEL_EVENT_RE = re.compile(r"\bwheelEvent\s*\(")
GENERIC_EVENT_POS_RE = re.compile(r"\b(?:event|ev|e)\s*->\s*position\s*\(\)")
FS_INCLUDE_OR_USE_RE = re.compile(r"#\s*include\s*<filesystem>|\bstd::filesystem::")

FIELD_ASSIGN_BRACE_RE = re.compile(
    r"(?:->|\.)([a-zA-Z_]\w*)\s*=\s*\{(?=\s*[^}])([^}]*)"
)
LOCAL_ASSIGN_BRACE_RE = re.compile(
    r"(?<![\w.>:])([a-zA-Z_]\w*)\s*=\s*\{(?=\s*[^}])"
)
LOCAL_QSL_DECL_RE = re.compile(
    r"\bQStringList\s+([a-zA-Z_]\w*(?:\s*,\s*[a-zA-Z_]\w*)*)\b"
)
HEADER_QSL_FIELD_RE = re.compile(
    r"\bQStringList\s+([a-zA-Z_]\w*(?:\s*,\s*[a-zA-Z_]\w*)*)\s*(?:=|;|\{)"
)
HEADER_NON_QSL_FIELD_RE = re.compile(
    r"\b(?!(?:QStringList|return|using|typedef|const|static|mutable|extern|friend|inline|constexpr)\b)"
    r"(?:std::)?[A-Za-z_]\w*(?:<[^>]*>)?\s*[*&]?\s+"
    r"([a-zA-Z_]\w*)\s*(?:=|;|\{)"
)
QSL_HINT_RE = re.compile(r"\b(?:QStringLiteral|QString|trText)\s*\(|\.(?:trimmed|toString)\s*\(")
PURE_STRING_LIST_RE = re.compile(r'^\s*"(?:\s*,\s*")*\s*$')
SSL_SOCKET_ERRORS_RE = re.compile(r"&\s*QSslSocket::sslErrors\b")
SSL_OVERLOAD_GUARD_RE = re.compile(r"(?:QOverload|qOverload|static_cast)\s*<.*>\s*(?:::\s*of\s*\(|\()\s*&\s*QSslSocket::sslErrors\b")
QSCREEN_CALL_RE = re.compile(
    r"\b(?:QGuiApplication|QApplication|qApp)?\s*(?:::|->)\s*(?:primaryScreen|screenAt)\s*\([^)]*\)\s*->|"
    r"\bwindowHandle\s*\(\)\s*->\s*screen\s*\(\)\s*->"
)
QSCREEN_INCLUDE_RE = re.compile(r"#\s*include\s*[<\"](?:QtGui/)?(?:QScreen|QtGui)[>\"]")
GENERIC_LAMBDA_HEADER_RE = re.compile(r"\[[^\]]*\]\s*\([^)]*\bauto\b[^)]*\)(?:\s*mutable)?(?:\s*->\s*[^{]+)?\s*\{")
TEMPLATE_DECL_RE = re.compile(r"\btemplate\s*<")
QSTRING_LITERAL_RE = re.compile(r"\bQStringLiteral\s*\(")

# Rules skipped when guarded by Qt 6 / !QUESAIL_WIN7.
RULES: list[tuple[re.Pattern[str], str]] = [
    # Qt 6-only string/view types
    (
        re.compile(r"\bQByteArrayView\b"),
        "QByteArrayView requires Qt 6 (use QByteArray or guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))",
    ),
    (
        re.compile(r"\bQAnyStringView\b"),
        "QAnyStringView requires Qt 6 (use QString / QStringView or guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))",
    ),
    (
        re.compile(r"\bQUtf8StringView\b"),
        "QUtf8StringView requires Qt 6 (use QByteArray / QStringView or guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))",
    ),
    (
        re.compile(r"\bQLatin1StringView\b"),
        "QLatin1StringView requires Qt 6.4+ (use QLatin1String for Qt 5.15 / Qt 6 compatibility)",
    ),
    # Qt 6-only events & input types
    (
        re.compile(r"\bQEnterEvent\b"),
        "QEnterEvent in enterEvent() requires Qt 6 (guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))",
    ),
    (
        re.compile(r"\b(?:QSinglePointEvent|QPointerEvent)\b"),
        "QSinglePointEvent/QPointerEvent requires Qt 6 (guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))",
    ),
    (
        re.compile(r"\bQKeyCombination\b"),
        "QKeyCombination requires Qt 6 (use int / Qt::KeyboardModifiers or guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))",
    ),
    (
        re.compile(r"(?:->|\.)(?:globalPosition|scenePosition)\s*\(\)"),
        "globalPosition()/scenePosition() requires Qt 6 (use globalPos()/screenPos() on Qt 5.15 or guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))",
    ),
    (
        re.compile(r"\b(?:mouse|mouseEvent|hoverEvent|dropEvent|moveEvent|me|he|de)\s*->\s*position\s*\(\)"),
        "QMouseEvent/QDropEvent::position() requires Qt 6 (use pos() on Qt 5.15 or guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))",
    ),
    # Qt 6-only widget/core APIs
    (
        re.compile(r"\bcheckStateChanged\b"),
        "QCheckBox::checkStateChanged requires Qt 6.7+ (use stateChanged or guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0))",
    ),
    (
        re.compile(r"\bQFontDatabase::(?:families|styles|pointSizes|isFixedPitch|isScalable|weight|bold|italic)\s*\("),
        "Static QFontDatabase::*() requires Qt 6 (construct QFontDatabase() on Qt 5.15 or guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))",
    ),
    (
        re.compile(r"\bQRegularExpression::AnchoredMatchOption\b"),
        "QRegularExpression::AnchoredMatchOption requires Qt 6 (guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))",
    ),
    (
        re.compile(r"\bQRegularExpression::fromWildcard\s*\("),
        "QRegularExpression::fromWildcard() requires Qt 6 (guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))",
    ),
    (
        re.compile(r"\bQColor::fromString\s*\("),
        "QColor::fromString() requires Qt 6.4+ (use QColor(str) or guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 4, 0))",
    ),
    (
        re.compile(r"(?:->|\.)get(?:Hsl|Rgb|Hsv|Cmyk)F\s*\("),
        "QColor::get{Hsl,Rgb,Hsv,Cmyk}F() takes qreal* in Qt 5 and float* in Qt 6 (use .hslHueF()/.redF() getters or guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))",
    ),
    (
        re.compile(r"(?:->|\.)typeId\s*\(|\bQVariant::typeId\b"),
        "QVariant::typeId() requires Qt 6 (use userType() for Qt 5.15 / Qt 6 compatibility)",
    ),
    (
        re.compile(r"\bQMetaType::fromType\b|(?:->|\.)metaType\s*\(\)|\bQVariant::fromMetaType\b"),
        "QMetaType::fromType()/QVariant::metaType() requires Qt 6 (use userType()/QMetaType::Type on Qt 5.15)",
    ),
    (
        re.compile(r"\bQTimeZone::(?:utc\s*\(|UTC\b|LocalTime\b|fromSecondsAheadOfUtc\s*\()"),
        "QTimeZone::utc()/UTC/LocalTime/fromSecondsAheadOfUtc() requires Qt 6.5+ (guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0))",
    ),
    (
        re.compile(r"(?:->|\.)toInteger\s*\("),
        "QJsonValue::toInteger() requires Qt 6 (use quesail::jsonInteger() from quesail/json_integer.hpp)",
    ),
    (
        re.compile(r"\bQMutexLocker\s*<"),
        "QMutexLocker<T> template class requires Qt 6 (use non-template QMutexLocker locker(&m) for Qt 5.15 / Qt 6 compatibility)",
    ),
    (
        re.compile(r"\bQPalette::Accent\b"),
        "QPalette::Accent requires Qt 6.6+ (guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0))",
    ),
    (
        re.compile(r"\bQStyle::PM_LineEditIconMargin\b"),
        "QStyle::PM_LineEditIconMargin requires Qt 6.2+ (guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 2, 0))",
    ),
    (
        re.compile(r"(?:->|\.)startCommand\s*\("),
        "QProcess::startCommand() requires Qt 6 (use start(program, args) for Qt 5.15 / Qt 6 compatibility)",
    ),
    (
        re.compile(r"(?:->|\.)(?:sliced|emplaceBack|removeIf)\s*\("),
        "sliced()/emplaceBack()/removeIf() requires Qt 6 (use mid()/emplace_back()/erase+remove_if)",
    ),
    # Qt 5.15 overload ambiguity traps (exact Win7/Win8 build breakers)
    (
        re.compile(r"(?:\[|\.at\()\s*qsizetype\s*\("),
        "Indexing Qt containers with qsizetype is ambiguous on Qt 5.15 (cast to int(...) instead)",
    ),
    (
        re.compile(r"\.rows\.(?:append|push_back)\(\s*QVariantList\b|\.rows\s*<<\s*QVariantList\b"),
        "QueryResult::rows uses QVector<QVariant> on Qt 5.15; appending QVariantList fails to compile (use QVector<QVariant>{...})",
    ),
    # C++20 / MinGW 8.1 C++17 traps
    (
        re.compile(r"\bstd::erase_if\s*\("),
        "std::erase_if requires C++20 (Win7 MinGW targets C++17; use std::remove_if + erase)",
    ),
    (
        re.compile(r"\bstd::(?:erase|span|ranges|views|bit_cast|to_array|format|source_location|jthread|stop_token|midpoint|lerp)\b|#\s*include\s*<format>"),
        "C++20 standard library feature breaks Win7 MinGW C++17 build (use C++17 equivalent)",
    ),
    (
        re.compile(r"\b(?:consteval|constinit)\b|\busing\s+enum\b|\[\[\s*(?:un)?likely\s*\]\]"),
        "C++20 keyword/attribute breaks Win7 MinGW C++17 build",
    ),
    (
        re.compile(r"(?:->|\.)(?:starts_with|ends_with)\s*\("),
        "std::string/string_view::starts_with()/ends_with() requires C++20 (use find()/rfind()/compare() or QString)",
    ),
    (
        re.compile(r"\{\s*\.[a-zA-Z_]\w*\s*="),
        "C++20 designated initializer (Type{.field = val}) breaks Win7 MinGW C++17 build",
    ),
    (
        re.compile(r"\[\s*=\s*,\s*this\b"),
        "C++20 lambda capture [=, this] breaks C++17 / warns on GCC 10 (use explicit captures [this, ...])",
    ),
]

_QSL_FIELDS_CACHE: tuple[frozenset[str], frozenset[str]] | None = None


def strip_comments_and_strings(text: str) -> list[str]:
    """Return lines with comments and string literals blanked out for reliable scanning."""
    out: list[str] = []
    cur: list[str] = []
    i = 0
    n = len(text)
    in_line_comment = False
    in_block_comment = False
    in_string = False
    in_char = False
    escape = False

    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if ch == "\n":
            in_line_comment = False
            in_string = False
            in_char = False
            escape = False
            out.append("".join(cur))
            cur.clear()
            i += 1
            continue
        if in_line_comment:
            i += 1
            continue
        if in_block_comment:
            if ch == "*" and nxt == "/":
                in_block_comment = False
                i += 2
            else:
                i += 1
            continue
        if in_string:
            if escape:
                escape = False
            elif ch == "\\":
                escape = True
            elif ch == '"':
                in_string = False
            i += 1
            continue
        if in_char:
            if escape:
                escape = False
            elif ch == "\\":
                escape = True
            elif ch == "'":
                in_char = False
            i += 1
            continue
        if ch == "/" and nxt == "/":
            in_line_comment = True
            i += 2
            continue
        if ch == "/" and nxt == "*":
            in_block_comment = True
            i += 2
            continue
        if ch == '"':
            in_string = True
            cur.append('"')
            i += 1
            continue
        if ch == "'":
            in_char = True
            cur.append("'")
            i += 1
            continue
        cur.append(ch)
        i += 1
    out.append("".join(cur))
    return out


def load_qstringlist_fields() -> tuple[frozenset[str], frozenset[str]]:
    """Return (qstringlist_only_fields, qstringlist_any_fields) from repo headers."""
    global _QSL_FIELDS_CACHE
    if _QSL_FIELDS_CACHE is not None:
        return _QSL_FIELDS_CACHE

    qsl_fields: set[str] = set()
    non_qsl_fields: set[str] = set()
    for base in HEADER_ROOTS:
        base_dir = ROOT / base
        if not base_dir.is_dir():
            continue
        for path in base_dir.rglob("*"):
            if path.suffix not in HEADER_EXTS or not path.is_file():
                continue
            text = path.read_text(encoding="utf-8", errors="replace")
            for line in strip_comments_and_strings(text):
                if "QStringList" in line:
                    for m in HEADER_QSL_FIELD_RE.finditer(line):
                        for raw_name in m.group(1).split(","):
                            name = raw_name.strip()
                            if name:
                                qsl_fields.add(name)
                for m in HEADER_NON_QSL_FIELD_RE.finditer(line):
                    if "QStringList" in m.group(0):
                        continue
                    name = m.group(1).strip()
                    if name:
                        non_qsl_fields.add(name)
    _QSL_FIELDS_CACHE = (
        frozenset(qsl_fields - non_qsl_fields),
        frozenset(qsl_fields),
    )
    return _QSL_FIELDS_CACHE


def is_checked_relpath(rel: str) -> bool:
    p = pathlib.PurePosixPath(rel)
    return bool(p.parts) and p.parts[0] in CHECK_ROOTS and p.suffix in ALLOWED_EXTS


def _classify_if_branch(raw_line: str) -> tuple[bool, bool, str]:
    """Return (qt6_guarded, fs_guarded, kind) for a #if/#ifdef/#ifndef/#elif directive."""
    if QT6_GE_RE.match(raw_line):
        return True, True, "qt6"
    if QT6_LT_RE.match(raw_line):
        return False, False, "qt5"
    if NOT_WIN7_RE.match(raw_line):
        return True, True, "not_win7"
    if IS_WIN7_RE.match(raw_line):
        return False, False, "win7"
    if GCC_LT9_RE.match(raw_line):
        return False, False, "gcc_lt9"
    if NOT_GCC_LT9_RE.match(raw_line):
        return False, True, "not_gcc_lt9"
    return False, False, "other"


def check_text(
    rel: str,
    content: str,
    target_lines: set[int] | None = None,
    qsl_fields: tuple[frozenset[str], frozenset[str]] | None = None,
) -> list[tuple[str, int, str]]:
    if qsl_fields is None:
        qsl_fields = load_qstringlist_fields()
    qsl_only, qsl_any = qsl_fields

    raw_lines = content.splitlines()
    code_lines = strip_comments_and_strings(content)

    # Preprocessor stack: [qt6_guarded, fs_guarded, kind]
    stack: list[list[object]] = []
    findings: list[tuple[str, int, str]] = []

    local_qsl_vars: set[str] = set()
    has_qscreen_include = any(
        QSCREEN_INCLUDE_RE.search(line) for line in raw_lines
    )
    brace_depth = 0
    wheel_event_pending = False
    wheel_event_brace_depth: int | None = None
    template_seen = False
    template_brace_depth: int | None = None
    generic_lambda_depths: list[int] = []

    for lineno, raw_line in enumerate(raw_lines, start=1):
        code_line = code_lines[lineno - 1] if lineno - 1 < len(code_lines) else ""
        if PP_IF_RE.match(raw_line):
            qt6_g, fs_g, kind = _classify_if_branch(raw_line)
            stack.append([qt6_g, fs_g, kind])
            continue
        if PP_ELIF_RE.match(raw_line):
            if stack:
                qt6_g, fs_g, kind = _classify_if_branch(raw_line)
                stack[-1] = [qt6_g, fs_g, kind]
            continue
        if PP_ELSE_RE.match(raw_line):
            if stack:
                kind = str(stack[-1][2])
                if kind == "qt5" or kind == "win7":
                    stack[-1][0] = True
                    stack[-1][1] = True
                elif kind == "gcc_lt9":
                    stack[-1][0] = False
                    stack[-1][1] = True
                elif kind == "not_gcc_lt9":
                    stack[-1][0] = False
                    stack[-1][1] = False
                elif kind in ("qt6", "not_win7"):
                    stack[-1][0] = False
                    stack[-1][1] = False
                else:
                    stack[-1][0] = False
                    stack[-1][1] = False
            continue
        if PP_ENDIF_RE.match(raw_line):
            if stack:
                stack.pop()
            continue

        # Track wheelEvent(...) scope so QWheelEvent::position() (Qt 5.14+) is allowed.
        if WHEEL_EVENT_RE.search(code_line) and not code_line.strip().endswith(";"):
            wheel_event_pending = True
        open_braces = code_line.count("{")
        close_braces = code_line.count("}")
        if wheel_event_pending and open_braces > 0:
            wheel_event_brace_depth = brace_depth + 1
            wheel_event_pending = False
        in_wheel_event = wheel_event_brace_depth is not None

        # Track template + generic lambda scope to catch GCC 10 + Qt 5.15 ICE:
        # `QStringLiteral(...)` inside a generic lambda inside a template triggers
        # `internal compiler error: in tsubst_copy, at cp/pt.c:16448`.
        if TEMPLATE_DECL_RE.search(code_line) and not code_line.strip().endswith(";"):
            template_seen = True
        if template_seen and template_brace_depth is None and open_braces > 0:
            template_brace_depth = brace_depth + 1
        if template_brace_depth is not None and GENERIC_LAMBDA_HEADER_RE.search(code_line):
            generic_lambda_depths.append(brace_depth + 1)
        in_template_generic_lambda = template_brace_depth is not None and bool(generic_lambda_depths)

        # Track local QStringList variable declarations across the file.
        if "QStringList" in code_line and not code_line.strip().startswith("return "):
            for dm in LOCAL_QSL_DECL_RE.finditer(code_line):
                prefix = code_line[: dm.start()]
                # Skip function parameter lists? Still safe for simple declarations.
                if "(" in prefix and ")" not in prefix:
                    continue
                for raw_var in dm.group(1).split(","):
                    var = raw_var.strip()
                    if var:
                        local_qsl_vars.add(var)

        qt6_guarded = any(bool(frame[0]) for frame in stack)
        fs_guarded = any(bool(frame[1]) for frame in stack)
        allowed = bool(ALLOW_MARKER_RE.search(raw_line))
        should_report = (target_lines is None or lineno in target_lines) and not allowed

        if should_report and not qt6_guarded:
            for pattern, message in RULES:
                if pattern.search(code_line):
                    findings.append((rel, lineno, message))

            if SSL_SOCKET_ERRORS_RE.search(code_line) and not SSL_OVERLOAD_GUARD_RE.search(code_line):
                findings.append(
                    (
                        rel,
                        lineno,
                        "&QSslSocket::sslErrors is overloaded on Qt 5.15 (disambiguate with QOverload<const QList<QSslError> &>::of(&QSslSocket::sslErrors))",
                    )
                )

            if not has_qscreen_include and QSCREEN_CALL_RE.search(code_line):
                findings.append(
                    (
                        rel,
                        lineno,
                        "Dereferencing QScreen* requires explicit #include <QScreen> (Qt 5.15 does not transitively include it)",
                    )
                )

            if in_template_generic_lambda and QSTRING_LITERAL_RE.search(code_line):
                findings.append(
                    (
                        rel,
                        lineno,
                        "QStringLiteral() inside a generic lambda inside a template triggers GCC 10 ICE on Qt 5.15 (tsubst_copy, cp/pt.c:16448); extract a non-template helper function",
                    )
                )

            if not in_wheel_event and GENERIC_EVENT_POS_RE.search(code_line):
                findings.append(
                    (
                        rel,
                        lineno,
                        "event->position() requires Qt 6 on mouse/drop/hover events (use pos() on Qt 5.15 or guard with #if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0))",
                    )
                )

            # Type-aware QStringList brace-assignment check (ambiguous operator= on Qt 5.15 MinGW).
            # src/sql/ and include/quesail/sql/ are Qt-free (no QStringList).
            is_qt_free_sql = rel.startswith(("src/sql/", "include/quesail/sql/"))
            qsl_reported = False
            if not is_qt_free_sql:
                for fm in FIELD_ASSIGN_BRACE_RE.finditer(code_line):
                    field = fm.group(1)
                    rhs = fm.group(2)
                    if field in qsl_only or (
                        field in qsl_any
                        and (QSL_HINT_RE.search(rhs) or PURE_STRING_LIST_RE.match(rhs))
                    ):
                        findings.append(
                            (
                                rel,
                                lineno,
                                f"Assigning brace-init list to QStringList field '{field}' is ambiguous on Qt 5.15 (write {field} = QStringList{{...}})",
                            )
                        )
                        qsl_reported = True
                        break

            if not qsl_reported and local_qsl_vars:
                lm = LOCAL_ASSIGN_BRACE_RE.search(code_line)
                if lm:
                    var = lm.group(1)
                    decl_before = re.search(
                        rf"(?:[A-Za-z_]\w*(?:<[^>]*>)?|::[A-Za-z_]\w*)\s+[*&]?\s*{re.escape(var)}\s*=",
                        code_line,
                    )
                    if var in local_qsl_vars and not decl_before:
                        findings.append(
                            (
                                rel,
                                lineno,
                                f"Assigning brace-init list to QStringList variable '{var}' is ambiguous on Qt 5.15 (write {var} = QStringList{{...}})",
                            )
                        )

        if should_report and not fs_guarded and FS_INCLUDE_OR_USE_RE.search(code_line):
            findings.append(
                (
                    rel,
                    lineno,
                    "<filesystem> / std::filesystem fails on Win7 MinGW GCC 8.1 (guard with #if defined(__MINGW32__) && defined(__GNUC__) && __GNUC__ < 9 ... #else ...)",
                )
            )

        brace_depth = max(0, brace_depth + open_braces - close_braces)
        if wheel_event_brace_depth is not None and brace_depth < wheel_event_brace_depth:
            wheel_event_brace_depth = None
        while generic_lambda_depths and brace_depth < generic_lambda_depths[-1]:
            generic_lambda_depths.pop()
        if template_brace_depth is not None and brace_depth < template_brace_depth:
            template_brace_depth = None
            template_seen = False

    return findings


def check_file(
    rel: str,
    target_lines: set[int] | None,
    use_index: bool = False,
    qsl_fields: tuple[frozenset[str], frozenset[str]] | None = None,
) -> list[tuple[str, int, str]]:
    if use_index:
        raw_bytes = subprocess.check_output(["git", "-C", str(ROOT), "show", f":{rel}"])
        content = raw_bytes.decode("utf-8", errors="replace")
    else:
        path = ROOT / rel
        if not path.is_file():
            return []
        content = path.read_text(encoding="utf-8", errors="replace")
    return check_text(rel, content, target_lines=target_lines, qsl_fields=qsl_fields)


def added_lines_from_diff(diff_args: list[str], staged: bool) -> dict[str, set[int]]:
    cmd = ["git", "-C", str(ROOT), "diff", "--no-color", "-U0", *diff_args, "--", *CHECK_ROOTS]
    raw = subprocess.check_output(cmd).decode("utf-8", errors="replace")
    added: dict[str, set[int]] = {}
    current_file: str | None = None
    cur_line = 0

    for line in raw.splitlines():
        if line.startswith("+++ b/"):
            rel = line[6:].strip()
            current_file = rel if is_checked_relpath(rel) else None
            continue
        if line.startswith("+++ "):
            current_file = None
            continue
        m = HUNK_RE.match(line)
        if m:
            cur_line = int(m.group(1))
            continue
        if current_file is None:
            continue
        if line.startswith("+") and not line.startswith("+++"):
            added.setdefault(current_file, set()).add(cur_line)
            cur_line += 1
        elif line.startswith("-") and not line.startswith("---"):
            continue
        elif line.startswith(" "):
            cur_line += 1

    if not staged:
        untracked = subprocess.check_output(
            ["git", "-C", str(ROOT), "ls-files", "--others", "--exclude-standard", "--", *CHECK_ROOTS]
        ).decode("utf-8", errors="replace").splitlines()
        for rel in untracked:
            rel = rel.strip()
            if is_checked_relpath(rel):
                added[rel] = set()
    return added


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--staged", action="store_true", help="Check staged C++/ObjC++ additions")
    group.add_argument("--diff", nargs="?", const="HEAD", default=None, help="Check diff additions against ref (default: HEAD)")
    group.add_argument("--all", action="store_true", help="Check all source files under apps/, src/, include/, tests/")
    args = parser.parse_args()

    findings: list[tuple[str, int, str]] = []
    checked_count = 0
    qsl_fields = load_qstringlist_fields()

    if args.all:
        for base in CHECK_ROOTS:
            base_dir = ROOT / base
            if not base_dir.is_dir():
                continue
            for path in sorted(base_dir.rglob("*")):
                if path.suffix in ALLOWED_EXTS and path.is_file():
                    rel = path.relative_to(ROOT).as_posix()
                    checked_count += 1
                    findings.extend(check_file(rel, None, use_index=False, qsl_fields=qsl_fields))
    else:
        staged = bool(args.staged)
        diff_args = ["--cached"] if staged else [args.diff or "HEAD"]
        changed = added_lines_from_diff(diff_args, staged=staged)
        for rel, line_set in sorted(changed.items()):
            checked_count += 1
            findings.extend(check_file(rel, line_set or None, use_index=staged, qsl_fields=qsl_fields))

    if findings:
        print(f"Found {len(findings)} Qt 5.15 / C++17 compatibility issue(s):")
        for rel, lineno, msg in findings:
            print(f"  - {rel}:{lineno}: {msg}")
        return 1

    print(f"Qt 5.15 / C++17 compatibility check passed ({checked_count} file(s) inspected, 0 issues).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
