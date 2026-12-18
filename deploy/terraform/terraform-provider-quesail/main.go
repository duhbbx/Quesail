package main

import (
	"context"
	"flag"
	"fmt"
	"os"
	"path/filepath"
)

func main() {
	endpoint := flag.String("endpoint", os.Getenv("QUESAIL_ENDPOINT"), "Quesail API base URL (e.g. http://127.0.0.1:8080/api/v1)")
	token := flag.String("token", os.Getenv("QUESAIL_TOKEN"), "Quesail Bearer token")
	exportDir := flag.String("export-hcl", "", "Directory to write main.tf & variables.tf exported from Quesail")
	flag.Parse()

	if *exportDir != "" {
		if *endpoint == "" || *token == "" {
			fmt.Fprintln(os.Stderr, "QUESAIL_ENDPOINT and QUESAIL_TOKEN are required")
			os.Exit(2)
		}
		cli := NewClient(*endpoint, *token)
		mainTF, varsTF, err := cli.ExportHCL(context.Background())
		if err != nil {
			fmt.Fprintf(os.Stderr, "export HCL failed: %v\n", err)
			os.Exit(1)
		}
		_ = os.MkdirAll(*exportDir, 0o755)
		_ = os.WriteFile(filepath.Join(*exportDir, "main.tf"), []byte(mainTF), 0o600)
		_ = os.WriteFile(filepath.Join(*exportDir, "variables.tf"), []byte(varsTF), 0o600)
		fmt.Printf("Exported Terraform HCL to %s\n", *exportDir)
		return
	}
	fmt.Println("Quesail Terraform Provider CLI: pass -export-hcl <dir> or import client.go into Terraform Plugin Framework.")
}
