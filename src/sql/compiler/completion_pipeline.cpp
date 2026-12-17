#include "completion_pipeline.hpp"

namespace quesail::sql::compiler::completion_detail {

void CompletionPipeline::add(const char *id, const char *stage, std::function<bool(Completer &)> run) {
  providers_.push_back({id, stage, std::move(run)});
}

bool CompletionPipeline::execute(Completer &completer,
                                 std::vector<CompletionProviderTrace> *trace) const {
  for (const auto &entry : providers_) {
    const bool claimed = entry.run && entry.run(completer);
    if (trace) {
      trace->push_back({entry.id, entry.stage, claimed});
    }
    if (claimed) return true;
  }
  return false;
}

} // namespace quesail::sql::compiler::completion_detail
