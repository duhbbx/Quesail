terraform {
  required_providers {
    quesail = {
      source  = "quesail/quesail"
      version = ">= 0.1.0"
    }
  }
}

provider "quesail" {
  endpoint = var.quesail_endpoint
  token    = var.quesail_api_token
}

resource "quesail_env_policy" "prod" {
  env_tier         = "prod"
  watermark_on     = true
  require_ticket   = true
  allow_direct_ddl = false
  export_row_cap   = 2000
}
