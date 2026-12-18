package main

import (
	"fmt"
	"os"
)

func main() {
	os.Exit(runCLI(os.Args[1:], os.Stdout, os.Stderr))
}

func printUsage(out *os.File) {
	_, _ = fmt.Fprintln(out, `quesail-cli - Quesail 无头 CI/CD 数据库质量与迁移评估工具

用法:
  quesail-cli assess  --source <dialect> --target <dialect> [--file <sql>] [--min-score 80] [--server URL] [--token TOKEN] [--format table|json]
  quesail-cli diff    --model <file.qmodel> [--baseline <file2.qmodel> | --target-asset <id>] [--fail-on-diff] [--server URL] [--token TOKEN]
  quesail-cli lint    --file <sql> [--dialect mysql|postgresql|...] [--offline] [--fail-on error|warning] [--format table|json|sarif]
  quesail-cli export  --job-id <id> [--out file.sql] [--server URL] [--token TOKEN]`)
}
