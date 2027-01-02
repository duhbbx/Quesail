// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace quesail::sql::compiler {

enum class CompilePhase {
  Lex,
  Parse,
  CstBuild,
  LowerAndAnalyze,
  TypedDialectValidation,
  Total
};

inline const char *compilePhaseName(CompilePhase phase) noexcept {
  switch (phase) {
  case CompilePhase::Lex:
    return "lex";
  case CompilePhase::Parse:
    return "parse";
  case CompilePhase::CstBuild:
    return "cst_build";
  case CompilePhase::LowerAndAnalyze:
    return "lower_and_analyze";
  case CompilePhase::TypedDialectValidation:
    return "typed_dialect_validation";
  case CompilePhase::Total:
    return "total";
  }
  return "unknown";
}

struct CompilePhaseEntry {
  CompilePhase phase = CompilePhase::Total;
  std::uint64_t durationUs = 0;
  std::uint64_t itemCount = 0;
};

struct CompilePhaseTrace {
  bool enabled = false;
  std::uint64_t sourceBytes = 0;
  std::uint64_t tokenCount = 0;
  std::uint64_t diagnosticCount = 0;
  std::uint64_t totalUs = 0;
  std::vector<CompilePhaseEntry> phases;

  std::uint64_t durationUs(CompilePhase target) const noexcept {
    for (std::size_t i = 0; i < phases.size(); ++i) {
      if (phases[i].phase == target)
        return phases[i].durationUs;
    }
    return 0;
  }

  void record(CompilePhase phase, std::uint64_t micros, std::uint64_t items = 0) {
    phases.push_back(CompilePhaseEntry{phase, micros, items});
  }

  std::string formatSummary() const {
    if (!enabled)
      return {};
    std::ostringstream oss;
    oss << "total=" << totalUs << "us (bytes=" << sourceBytes
        << ", tokens=" << tokenCount
        << ", diags=" << diagnosticCount << ")";
    for (std::size_t i = 0; i < phases.size(); ++i) {
      if (phases[i].phase == CompilePhase::Total)
        continue;
      oss << " | " << compilePhaseName(phases[i].phase) << "="
          << phases[i].durationUs << "us";
      if (phases[i].itemCount > 0)
        oss << "[" << phases[i].itemCount << "]";
    }
    return oss.str();
  }

  std::string toJson() const {
    std::ostringstream oss;
    oss << "{\"enabled\":" << (enabled ? "true" : "false")
        << ",\"sourceBytes\":" << sourceBytes
        << ",\"tokenCount\":" << tokenCount
        << ",\"diagnosticCount\":" << diagnosticCount
        << ",\"totalUs\":" << totalUs
        << ",\"phases\":[";
    for (std::size_t i = 0; i < phases.size(); ++i) {
      if (i > 0)
        oss << ',';
      oss << "{\"phase\":\"" << compilePhaseName(phases[i].phase)
          << "\",\"durationUs\":" << phases[i].durationUs
          << ",\"itemCount\":" << phases[i].itemCount << '}';
    }
    oss << "]}";
    return oss.str();
  }
};

} // namespace quesail::sql::compiler
