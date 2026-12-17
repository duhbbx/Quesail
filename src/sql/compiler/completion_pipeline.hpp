#pragma once

#include "quesail/sql/compiler/completion.hpp"
#include <functional>
#include <vector>

namespace quesail::sql::compiler::completion_detail {

struct Completer;

struct CompletionProviderEntry {
  const char *id = "";
  const char *stage = "";
  std::function<bool(Completer &)> run;
};

class CompletionPipeline {
public:
  void add(const char *id, const char *stage, std::function<bool(Completer &)> run);
  bool execute(Completer &completer, std::vector<CompletionProviderTrace> *trace) const;

private:
  std::vector<CompletionProviderEntry> providers_;
};

} // namespace quesail::sql::compiler::completion_detail
