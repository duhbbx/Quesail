# 自定义敏感数据脱敏工具插件样例 (`custom-masking-tool`)

基于 `include/quesail/plugin_sdk.hpp` 实现的独立进程 `workspaceTool` + `aiTool` 插件样例，用于对查询结果集或发往 AI 助手的 SQL/文本进行离线规则脱敏。

## 目录结构

- `manifest.json` — 插件清单（`extensionPoints: ["workspaceTool", "aiTool"]`）
- `bin/custom-masking-tool` — 独立进程执行脚本（支持 `--stdio` 与 `--describe`）

## 支持的 JSON-RPC 方法

| 方法 | 说明 |
| --- | --- |
| `plugin.handshake` | 返回插件能力与方法列表 |
| `tool.describe` | 返回工作区工具与 AI 工具描述信息 |
| `mask.rows` | 对二维结果集（`columns` + `rows` + 可选 `rules`）按列名或值正则脱敏（手机号、邮箱、身份证、银行卡、密钥） |
| `mask.text` | 对 SQL / 提示词文本中的连接串密码、Bearer Token、手机号、邮箱进行脱敏 |

## 快速本地测试

```bash
chmod +x bin/custom-masking-tool
printf '{"jsonrpc":"2.0","id":1,"method":"mask.text","params":{"text":"Contact alice@example.com with Bearer demo-token-xyz"}}\n' | ./bin/custom-masking-tool --stdio
```
