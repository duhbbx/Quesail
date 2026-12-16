# Quesail 独立进程插件开发脚手架 (`plugin-template`)

本目录提供构建 **Quesail 进程外插件**（基于 `include/quesail/plugin_sdk.hpp`）的标准模板与签名工具。

## 目录结构

- `manifest.json.tmpl` — 插件清单模板（含 `apiVersion`、`executableRelPath`、`extensionPoints`、`packageSha256`、`ed25519SignatureHex`）
- `cpp/` — 零第三方依赖 C++17 JSON-RPC 2.0 / stdio 插件模板（`CMakeLists.txt` + `main.cpp`）
- `python/plugin_worker.py` — Python 3 JSON-RPC 2.0 / stdio 插件模板
- `tools/generate_manifest.py` — SHA-256 计算与 Ed25519 密钥生成/签名/验签工具（与 `src/core/plugin_sdk.cpp` 签名载荷 `<id>:<version>:<packageSha256>` 完全一致）

## 快速上手

1. **生成发布者 Ed25519 密钥对**（仅用于本地测试，切勿提交私钥进版本库）：

   ```bash
   python3 tools/generate_manifest.py keygen
   ```

2. **编译 C++ 插件或准备 Python 可执行脚本**：

   ```bash
   cmake -S cpp -B build-plugin && cmake --build build-plugin
   ```

3. **计算 `packageSha256` 并生成签名后的 `manifest.json`**：

   ```bash
   python3 tools/generate_manifest.py sign \
     --plugin-dir /path/to/my-plugin \
     --manifest manifest.json.tmpl \
     --out /path/to/my-plugin/manifest.json \
     --private-key-hex "<64位私钥十六进制>"
   ```

4. **校验插件完整性与签名**：

   ```bash
   python3 tools/generate_manifest.py verify \
     --plugin-dir /path/to/my-plugin \
     --public-key-hex "<64位公钥十六进制>"
   ```

## 安全契约要点

- `executableRelPath` 必须指向插件包目录内部文件，禁止绝对路径、`.`/`..` 目录穿越与越界符号链接。
- 宿主 `PluginProcessHost::invokeRpc` 会自动剥离 `PGPASSWORD`、`MYSQL_PWD`、`QUESAIL_*`、`*SECRET*`、`*TOKEN*`、`*KEY*` 等敏感环境变量。
- 单条 JSON-RPC 响应必须以 `\n` 结尾且不超过 `maxResponseBytes`（默认 1 MiB）。
