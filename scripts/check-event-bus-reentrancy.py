#!/usr/bin/env python3
"""Prevent synchronous event-bus re-entrancy loops around ScopeCatalogService::profileAuthenticated."""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DESKTOP_DIR = ROOT / "apps" / "desktop"
SCOPE_SVC_CPP = DESKTOP_DIR / "scope_catalog_service.cpp"
CONN_CTRL_CPP = DESKTOP_DIR / "connection_controller.cpp"

FORBIDDEN_SYNC_CALLS = (
    "authenticatedProfile(",
    "databaseToolProfile(",
    "promptPassword(",
    "notifyProfileAuthenticated(",
)

DEFER_MARKERS = (
    "QTimer::singleShot(",
    "scheduleAutoLoad",
    "Qt::QueuedConnection",
)

GUARD_MARKERS = (
    "needsAuth",
    "NeedsAuth",
    "needsCredentials",
    "retryNamespaceChoices",
    "resolving_",
    "metaBusy_",
    "running_",
    "requestSchemas",
)


def strip_comments_and_strings(text: str) -> str:
    out: list[str] = []
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if ch == "/" and nxt == "/":
            while i < n and text[i] != "\n":
                out.append(" ")
                i += 1
            continue
        if ch == "/" and nxt == "*":
            out.append("  ")
            i += 2
            while i < n:
                if text[i] == "*" and i + 1 < n and text[i + 1] == "/":
                    out.append("  ")
                    i += 2
                    break
                out.append("\n" if text[i] == "\n" else " ")
                i += 1
            continue
        if ch == '"':
            out.append(" ")
            i += 1
            while i < n:
                if text[i] == "\\" and i + 1 < n:
                    out.append("  ")
                    i += 2
                    continue
                if text[i] == '"':
                    out.append(" ")
                    i += 1
                    break
                out.append("\n" if text[i] == "\n" else " ")
                i += 1
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def find_matching_paren(text: str, open_pos: int) -> int:
    depth = 0
    for i in range(open_pos, len(text)):
        if text[i] == "(":
            depth += 1
        elif text[i] == ")":
            depth -= 1
            if depth == 0:
                return i
    return -1


def find_matching_brace(text: str, open_pos: int) -> int:
    depth = 0
    for i in range(open_pos, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return i
    return -1


def extract_function_body(text: str, name_regex: str) -> str | None:
    m = re.search(name_regex, text)
    if not m:
        return None
    paren_open = text.find("(", m.end() - 1)
    if paren_open < 0:
        return None
    paren_close = find_matching_paren(text, paren_open)
    if paren_close < 0:
        return None
    open_pos = text.find("{", paren_close + 1)
    if open_pos < 0:
        return None
    close_pos = find_matching_brace(text, open_pos)
    if close_pos < 0:
        return None
    return text[open_pos : close_pos + 1]


def check_emitter() -> list[str]:
    errors: list[str] = []
    raw = SCOPE_SVC_CPP.read_text(encoding="utf-8")
    clean = strip_comments_and_strings(raw)

    notify_body = extract_function_body(
        clean, r"void\s+ScopeCatalogService::notifyProfileAuthenticated\s*\("
    )
    if notify_body is None:
        errors.append("Missing ScopeCatalogService::notifyProfileAuthenticated definition")
    else:
        if "activeAuthNotifications_.contains(" not in notify_body:
            errors.append(
                "apps/desktop/scope_catalog_service.cpp: notifyProfileAuthenticated must guard "
                "re-entrancy with activeAuthNotifications_.contains(...)"
            )
        if "qScopeGuard(" not in notify_body:
            errors.append(
                "apps/desktop/scope_catalog_service.cpp: notifyProfileAuthenticated must release "
                "activeAuthNotifications_ via qScopeGuard(...)"
            )

    sync_body = extract_function_body(
        clean, r"void\s+ScopeCatalogService::syncConnectedProfiles\s*\("
    )
    if sync_body is None:
        errors.append("Missing ScopeCatalogService::syncConnectedProfiles definition")
    else:
        if re.search(r"\bemit\s+profileAuthenticated\s*\(", sync_body):
            errors.append(
                "apps/desktop/scope_catalog_service.cpp: syncConnectedProfiles must not directly "
                "emit profileAuthenticated; update lastConnectedProfiles_ first and call "
                "notifyProfileAuthenticated(...)"
            )
        assign_pos = sync_body.find("lastConnectedProfiles_ =")
        notify_pos = sync_body.find("notifyProfileAuthenticated(")
        if assign_pos < 0 or notify_pos < 0 or notify_pos < assign_pos:
            errors.append(
                "apps/desktop/scope_catalog_service.cpp: syncConnectedProfiles must assign "
                "lastConnectedProfiles_ before calling notifyProfileAuthenticated(...)"
            )

    return errors


def check_controller() -> list[str]:
    errors: list[str] = []
    raw = CONN_CTRL_CPP.read_text(encoding="utf-8")
    clean = strip_comments_and_strings(raw)

    body = extract_function_body(
        clean,
        r"ConnectionController::authenticatedProfile\s*\(",
    )
    if body is None:
        errors.append("Missing ConnectionController::authenticatedProfile definition")
        return errors

    calls = list(re.finditer(r"notifyProfileAuthenticated\s*\(", body))
    if not calls:
        return errors

    for match in calls:
        prefix = body[max(0, match.start() - 160) : match.start()]
        if not re.search(r"if\s*\(\s*credentialsChanged\s*\)", prefix):
            errors.append(
                "apps/desktop/connection_controller.cpp: notifyProfileAuthenticated(...) inside "
                "authenticatedProfile must be guarded by 'if (credentialsChanged)'"
            )
    return errors


def check_listeners() -> tuple[int, list[str]]:
    errors: list[str] = []
    count = 0
    connect_pat = re.compile(r"\bconnect\s*\(")

    for path in sorted(DESKTOP_DIR.rglob("*")):
        if path.suffix not in (".cpp", ".hpp"):
            continue
        raw = path.read_text(encoding="utf-8", errors="replace")
        if "profileAuthenticated" not in raw:
            continue
        clean = strip_comments_and_strings(raw)
        rel = path.relative_to(ROOT).as_posix()

        for m in connect_pat.finditer(clean):
            open_pos = m.end() - 1
            close_pos = find_matching_paren(clean, open_pos)
            if close_pos < 0:
                continue
            stmt = clean[m.start() : close_pos + 1]
            if "profileAuthenticated" not in stmt:
                continue
            count += 1
            line_no = clean.count("\n", 0, m.start()) + 1

            if "Qt::QueuedConnection" in stmt:
                continue

            # Check for forbidden direct synchronous auth/emit calls outside QTimer::singleShot.
            stmt_no_singleshot = stmt
            for ss in reversed(list(re.finditer(r"QTimer::singleShot\s*\(", stmt_no_singleshot))):
                ss_open = ss.end() - 1
                ss_close = find_matching_paren(stmt_no_singleshot, ss_open)
                if ss_close >= 0:
                    stmt_no_singleshot = stmt_no_singleshot[: ss.start()] + stmt_no_singleshot[ss_close + 1 :]

            for bad in FORBIDDEN_SYNC_CALLS:
                if bad in stmt_no_singleshot:
                    errors.append(
                        f"{rel}:{line_no}: synchronous profileAuthenticated listener calls "
                        f"'{bad}' directly; defer via Qt::QueuedConnection or QTimer::singleShot"
                    )

            has_defer = any(marker in stmt for marker in DEFER_MARKERS)
            has_guard = any(marker in stmt for marker in GUARD_MARKERS)
            if not (has_defer or has_guard):
                errors.append(
                    f"{rel}:{line_no}: profileAuthenticated listener lacks Qt::QueuedConnection, "
                    "QTimer::singleShot deferral, or an explicit pending-auth/busy guard"
                )

    return count, errors


def main() -> int:
    errors: list[str] = []
    errors.extend(check_emitter())
    errors.extend(check_controller())
    listener_count, listener_errors = check_listeners()
    errors.extend(listener_errors)

    if errors:
        for err in errors:
            print(f"ERROR: {err}", file=sys.stderr)
        return 1

    print(
        f"Event-bus re-entrancy hygiene check passed "
        f"({listener_count} listener(s), emitter & controller guards verified, 0 violations)."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
