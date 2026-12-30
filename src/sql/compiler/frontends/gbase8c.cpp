#include "frontends_mysql.hpp"
#include "frontends_other.hpp"
#include "frontends_postgres.hpp"

namespace quesail::sql::compiler {

void GBase8cParser::distribution(BasicMppTableLayout<std::string> &layout) {
  if (layout.placement) fail("duplicate GBase 8c distribution policy");
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  expect("DISTRIBUTE");
  expect("BY");
  if (eat("REPLICATION")) {
    layout.placement = MppPlacement::Replicated;
    layout.replicated = true;
    return;
  }
  if (eat("MODULO")) layout.placement = MppPlacement::Modulo;
  else {
    eat("HASH");
    layout.placement = MppPlacement::Hash;
  }
  expect("(");
  do {
    if (layout.distributionColumns.size() >= context_.options.limits.columnsPerQuery)
      fail("GBase 8c distribution key count exceeds the limit", DiagnosticCode::ResourceLimit);
    const auto part = namePart();
    layout.distributionColumns.push_back(canon(part));
    layout.distributionOrigins.push_back(part.range);
  } while (eat(","));
  expect(")");
}

void GBase8cParser::distributionTarget(BasicMppTableLayout<std::string> &layout) {
  if (layout.targetGroup || !layout.targetNodes.empty()) fail("duplicate GBase 8c distribution target");
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  expect("TO");
  if (eat("GROUP")) layout.targetGroup = canon(namePart());
  else {
    expect("NODE");
    expect("(");
    do {
      if (layout.targetNodes.size() >= context_.options.limits.columnsPerQuery)
        fail("GBase 8c distribution target count exceeds the limit", DiagnosticCode::ResourceLimit);
      layout.targetNodes.push_back(canon(namePart()));
    } while (eat(","));
    expect(")");
  }
}

bool GBase8cParser::storageOption(ModelDdl &ddl) {
  const bool with = at("WITH") && at("(", 1) &&
      (at("ORIENTATION", 2) || at("FILLFACTOR", 2));
  if (!with && !at("COMPRESS") && !at("NOCOMPRESS")) return false;
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::StorageClause, current().range.begin);
  if (!ddl.hasExt<GBase8cStorage>()) ddl.emplaceExt<GBase8cStorage>().origin.begin = current().range.begin;
  auto &storage = ddl.ensureExt<GBase8cStorage>();
  if (with) {
    expect("WITH");
    expect("(");
    do {
      if (eat("ORIENTATION")) {
        if (storage.orientation) fail("duplicate GBase 8c orientation");
        expect("=");
        if (eat("ROW")) storage.orientation = GBase8cOrientation::Row;
        else {
          expect("COLUMN");
          storage.orientation = GBase8cOrientation::Column;
        }
      } else {
        expect("FILLFACTOR");
        if (storage.fillFactor) fail("duplicate GBase 8c fill factor");
        expect("=");
        storage.fillFactor = ddlUnsignedInteger();
      }
    } while (eat(","));
    expect(")");
  } else {
    if (storage.compressed) fail("duplicate GBase 8c compression");
    storage.compressed = eat("COMPRESS");
    if (!*storage.compressed) expect("NOCOMPRESS");
  }
  storage.origin.end = previous().range.end;
  return true;
}

bool GBase8cParser::customTableOption(ModelDdl &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (storageOption(ddl)) return true;
  const bool policy = at("DISTRIBUTE") && at("BY", 1);
  const bool target = at("TO") && (at("GROUP", 1) || at("NODE", 1));
  if (!policy && !target) return false;
  if (!ddl.mppLayout) {
    ddl.mppLayout.emplace();
    ddl.mppLayout->origin.begin = current().range.begin;
  }
  auto &layout = *ddl.mppLayout;
  if (policy) distribution(layout);
  else distributionTarget(layout);
  layout.origin.end = previous().range.end;
  return true;
}

bool GBase8cParser::alterDialectDdl(ModelStatement &, ModelDdl &ddl) {
  if (!at("DISTRIBUTE") || !at("BY", 1) || !customTableOption(ddl)) return false;
  while (at("TO") && customTableOption(ddl)) {}
  return true;
}
} // namespace quesail::sql::compiler
