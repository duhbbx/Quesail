// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
// Shared IR schema umbrella: excludes legacy Parser Statement/Expr/TableSource/ASTContext.
#include "ast_stmt_core.hpp"
#include "ast_stmt_dml.hpp"
#include "ast_stmt_ddl_common.hpp"
#include "ast_stmt_ddl_pg_oracle.hpp"
#include "ast_stmt_ddl_dialects_a.hpp"
#include "ast_stmt_ddl_dialects_b.hpp"
#include "ir_statement_types.hpp"
