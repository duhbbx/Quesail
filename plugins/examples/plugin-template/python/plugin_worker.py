#!/usr/bin/env python3
"""Minimal Quesail out-of-process JSON-RPC 2.0 plugin template (Python 3)."""

from __future__ import annotations

import argparse
import json
import signal
import sys
from typing import Any


def _handle_signal(_signum: int, _frame: Any) -> None:
    sys.exit(0)


def handle_request(req: dict[str, Any]) -> dict[str, Any]:
    req_id = req.get("id", 0)
    method = req.get("method")
    params = req.get("params") or {}
    if req.get("jsonrpc") != "2.0" or not isinstance(method, str):
        return {"jsonrpc": "2.0", "id": req_id, "error": {"code": -32600, "message": "Invalid Request"}}

    if method == "plugin.handshake":
        return {
            "jsonrpc": "2.0",
            "id": req_id,
            "result": {
                "id": "com.example.quesail-plugin",
                "version": "0.1.0",
                "apiVersion": 1,
                "capabilities": ["workspaceTool"],
                "methods": ["plugin.handshake", "tool.execute"],
            },
        }
    if method == "tool.execute":
        return {"jsonrpc": "2.0", "id": req_id, "result": {"ok": True, "params": params}}

    return {"jsonrpc": "2.0", "id": req_id, "error": {"code": -32601, "message": f"Method not found: {method}"}}


def main() -> int:
    signal.signal(signal.SIGTERM, _handle_signal)
    signal.signal(signal.SIGINT, _handle_signal)
    parser = argparse.ArgumentParser(description="Quesail Plugin Template Worker")
    parser.add_argument("--stdio", action="store_true", help="Serve JSON-RPC 2.0 frames over stdin/stdout")
    parser.parse_args()

    for raw_line in sys.stdin:
        line = raw_line.strip()
        if not line:
            continue
        try:
            req = json.loads(line)
        except json.JSONDecodeError as exc:
            resp = {"jsonrpc": "2.0", "id": 0, "error": {"code": -32700, "message": f"Parse error: {exc}"}}
        else:
            resp = handle_request(req if isinstance(req, dict) else {})
        sys.stdout.write(json.dumps(resp, ensure_ascii=False, separators=(",", ":")) + "\n")
        sys.stdout.flush()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
