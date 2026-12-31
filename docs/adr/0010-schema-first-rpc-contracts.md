# ADR 0010: Schema-First RPC Contracts & Legacy Monolith Ratchet

- **Status**: Accepted
- **Date**: 2026-12-31

## Context

Quesail spans three runtimes that exchange structured JSON-RPC / HTTP payloads:
- C++ core & execution worker (`src/core/worker_protocol.cpp`, 7,058 lines)
- Go `web-api` gateway (`services/web-api/internal/worker/types.go`, 997 lines)
- TypeScript web frontend (`apps/web/src/types/api.ts`, 4,676 lines)

Previously, adding or modifying an endpoint required three separate manual edits, which caused field drift, inconsistent optional/omitempty semantics, and ever-growing protocol monoliths.

## Decision

1. **Single Source of Truth (`schemas/rpc/*.json`)**:
   New RPC contracts are declared once in lightweight JSON schemas (`schemaVersion: 1`, `types[]`, `methods[]`) using a minimal strict type grammar (`string`, `int32`, `int64`, `float64`, `bool`, `string[]`, `<Type>`, `<Type>[]`).
2. **Zero-Dependency Code Generator (`scripts/gen-rpc-contracts.py`)**:
   Uses only the Python standard library to generate:
   - `include/quesail/rpc_contracts_generated.hpp` (C++17 / Qt 5.15 compatible DTOs + `toJson()` / `fromJson()` + method lane helpers)
   - `services/web-api/internal/worker/rpc_contracts_generated.go` (`gofmt`-clean Go DTOs + typed `*UDSClient` methods)
   - `apps/web/src/types/generated.ts` (TypeScript interfaces)
   - `apps/web/src/api/generatedRpcClient.ts` (strict typed fetch client)
3. **Domain Adapters Separate from Wire DTOs**:
   C++ core conversions live in `include/quesail/rpc_contract_adapters.hpp` and `src/core/rpc_contract_adapters.cpp`, keeping generated headers pure and free of Qt Widgets or heavy domain includes.
4. **Drift & Ratchet Gate (`scripts/check-rpc-contracts.py`)**:
   Wired into `scripts/check-ui-standards.sh` (`[24/24]`), failing if any generated file drifts from `schemas/rpc/*.json` or if any legacy hand-written monolith grows beyond `scripts/rpc-contracts-baseline.json`.

## Pilot Modules

- `schemas/rpc/database_storage_usage.json` (`worker.database_storage_snapshot`)
- `schemas/rpc/change_plan.json` (`worker.verify_change_plan`)

## Consequences

- Protocol changes converge to editing 1 JSON schema and re-running `python3 scripts/gen-rpc-contracts.py --generate`.
- No heavy build dependencies (no `protoc`, no Buf, no Node required for C++ builds).
- Legacy endpoints remain untouched until migrated incrementally; new endpoints cannot expand the legacy monoliths.
