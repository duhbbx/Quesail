package main

import (
	"fmt"
	"os"
)

func main() {
	os.Exit(runCLI(os.Args[1:], os.Stdout, os.Stderr))
}

func printUsage(out *os.File) {
	_, _ = fmt.Fprintln(out, `quesail-cli - Quesail 无头 CI/CD 数据库质量、内核分析与迁移评估工具

用法:
  quesail-cli assess             --source <dialect> --target <dialect> --file <sql> [--mode portable|best_effort|strict] [--min-score 80] [--server URL] [--token TOKEN] [--format table|json]
  quesail-cli diff               --model <file.qmodel> [--baseline <file2.qmodel> | --target-asset <id>] [--fail-on-diff] [--server URL] [--token TOKEN]
  quesail-cli lint               --file <sql> [--dialect mysql|postgresql|...] [--env prod|test|dev] [--rule-pack <path>] [--rules-file <path>] [--offline] [--fail-on error|warning|none] [--format table|json|sarif]
  quesail-cli export             --job-id <id> [--out file.sql] [--server URL] [--token TOKEN]
  quesail-cli convert            --file <sql> [--source|--dialect <dialect>] --target <dialect> [--mode strict|portable|best_effort] [--portable] [--report] [--format json|table|sql] [--server URL] [--token TOKEN]
  quesail-cli explain-calibrate  [--file <sql>] (--explain <file> | --asset-id <id>) [--dialect <dialect>] [--analyze] [--format table|json] [--server URL] [--token TOKEN]
  quesail-cli refactor           --file <sql> [--dialect <dialect>] [--action discover|plan] [--kind <kind>] [--object <name>] [--column <col>] [--new-name <name>] [--format table|json] [--server URL] [--token TOKEN]
  quesail-cli format             --file <sql> [--dialect <dialect>] [--preset Readable]
  quesail-cli parse-cst          --file <sql> [--dialect <dialect>]
  quesail-cli optimize           --file <sql> [--dialect <dialect>]`)
}
