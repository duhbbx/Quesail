-- SPDX-License-Identifier: Apache-2.0
-- Copyright (c) 2026 Quesail Contributors
-- Initialize dual-mode databases for openGauss live golden tests:
--   test     : default compatibility mode
--   test_ora : Oracle-compatible (DBCOMPATIBILITY 'A') mode
CREATE DATABASE test;
CREATE DATABASE test_ora DBCOMPATIBILITY 'A';
