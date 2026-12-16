# Markdown 数据字典导出插件样例 (`markdown-dictionary-export`)

基于 `include/quesail/plugin_sdk.hpp` 实现的独立进程 `exportFormat` 插件样例，通过换行分隔的 **JSON-RPC 2.0 / stdio** 协议与宿主进程 `PluginProcessHost` 通信。

## 目录结构

- `manifest.json` — 插件清单（包含 `apiVersion: 1`、`extensionPoints: ["exportFormat"]` 与可执行文件 `packageSha256`）
- `bin/markdown-dictionary-export` — 独立进程执行脚本（支持 `--stdio` 与 `--describe`）

## 支持的 JSON-RPC 方法

| 方法 | 说明 |
| --- | --- |
| `plugin.handshake` | 返回插件元数据、API 版本与扩展点能力 |
| `export.describe` | 返回导出格式标识 `markdown-dictionary`、扩展名 `.md` 与 MIME 类型 |
| `export.render` | 将 `params.tables` 渲染为带目录、列定义与索引信息的 Markdown 数据字典 |

## 快速本地测试

```bash
chmod +x bin/markdown-dictionary-export
printf '{"jsonrpc":"2.0","id":1,"method":"plugin.handshake","params":{}}\n' | ./bin/markdown-dictionary-export --stdio
```
