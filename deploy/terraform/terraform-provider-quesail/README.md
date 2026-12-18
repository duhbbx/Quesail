# Quesail Terraform Provider & HCL IaC Toolkit

Export existing Quesail Projects, Environment Policies, Custom RBAC Roles, Data/Bastion Assets (with secret variables cleanly externalized), and PAM Rotation Policies into reproducible Terraform HCL (`GET /api/v1/iac/terraform/export`), or automate provisioning via the Go SDK (`client.go`).

## Quick Export
```bash
go run . -endpoint http://127.0.0.1:8080/api/v1 -token "$QUESAIL_TOKEN" -export-hcl ./out
```
