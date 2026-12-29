#pragma once
#include "quesail/sql/compiler/compiler.hpp"
#include <functional>
#include <iomanip>
#include <optional>
#include <ostream>
#include <string>
#include <vector>

namespace quesail::sql::compiler::dump_detail {

void dumpDdlObjects(
    std::ostream &, const Compilation &, const ModelDdl &,
    const std::function<void(const BasicColumnSpec<std::string, std::vector<std::string>> &)> &,
    const std::function<void(const std::vector<ConflictTarget<std::vector<std::string>>::Option> &)> &,
    const std::function<void(const MppColumnEncoding &)> &,
    const std::function<void(const std::vector<CqlOptionEntry> &)> &,
    const std::function<void()> &, const std::function<void()> &,
    const std::function<void()> &, const std::function<void()> &);

class DdlJson {
  std::ostream &out;
  const Compilation &c;

public:
  DdlJson(std::ostream &stream, const Compilation &compilation)
      : out(stream), c(compilation) {}

  void range(SourceRange origin) {
    out << '[' << origin.begin << ',' << origin.end << ']';
  }
  void key(const char *name) {
    out << ',';
    value(std::string(name));
    out << ':';
  }
  void value(const std::string &text) {
    out << '"';
    for (unsigned char ch : text) {
      if (ch == '"' || ch == '\\')
        out << '\\' << char(ch);
      else if (ch < 32)
        out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << int(ch)
            << std::dec;
      else
        out << char(ch);
    }
    out << '"';
  }
  void value(bool b) { out << (b ? "true" : "false"); }
  void value(const Db2iPhysicalName &name);
  void value(const BasicCrateColumnPath<std::string> &path);
  void value(const BasicCrateFullText<std::string> &index);
  void value(const CrateTableSetting &setting);
  void value(const HologresPropertyColumn &column);
  void value(const HologresProperty &property);
  template <class T> void value(const std::optional<T> &opt) {
    if (opt)
      value(*opt);
    else
      out << "null";
  }
  template <class T> void list(const std::vector<T> &values) {
    out << '[';
    bool comma = false;
    for (const auto &v : values) {
      if (comma)
        out << ',';
      comma = true;
      value(v);
    }
    out << ']';
  }

  template <class Options>
  void olapIndexFields(const Options &index, const char *method) {
    key("nameRange"); range(index.nameRange);
    key("columnRange"); range(index.columnRange);
    if (*method) {
      key("using"); value(std::string(method));
      key("typeRange"); range(index.typeRange);
    }
    if (!index.properties.empty()) {
      key("properties"); out << '{';
      bool comma = false;
      for (const auto &[name, property] : index.properties) {
        if (comma) out << ',';
        comma = true;
        value(name); out << ':'; value(property);
      }
      out << '}';
    }
    if (index.comment) {
      key("comment"); value(*index.comment);
      key("commentRange"); range(index.commentRange);
    }
  }

  void mysqlSpecialIndex(const BasicMySqlSpecialIndex<std::string> &index);
  void mysqlIndexVisibility(const MySqlIndexVisibility &visibility);
  void starRocksIndexFields(const StarRocksIndexOptions &index);
  void dorisIndex(const DorisIndexOptions &index);
  void starRocksIndex(const StarRocksIndexOptions &index);
  void mysqlKeyLocation(const IndexElement &part);
  void tableIndex(const BasicTableIndex<std::string> &index);
  void oraclePartitionQuantity(const OraclePartitionQuantity<std::string> &quantity);
  void oraclePartitionDescriptor(const OraclePartitionDescriptor<std::string> &part);
  void oraclePartitionTuple(const std::vector<OraclePartitionBound> &tuple);
  void oraclePartitionBounds(const std::vector<std::vector<OraclePartitionBound>> &bounds);
  void oraclePartitionOperation(
      const BasicOraclePartitionOperation<std::string, std::vector<std::string>> &operation);
  void oraclePartition(const BasicOraclePartitionSpec<std::string> &partition);
  void partitionDefinitions(const std::vector<PartitionDefinition<std::string>> &definitions);
  void mysqlPartition(const BasicTablePartition<std::string> &partition);
  void drdsLayout(const BasicDrdsLayout<std::string> &layout);
  void polarDbXIndex(const BasicPolarDbXIndex<std::string> &index);
  void type(const BasicTypeSpec<std::vector<std::string>> &t);
  void constraint(const BasicConstraint<std::string, std::vector<std::string>> &k);
  void postgresForeignOptions(const std::vector<PgForeignOption> &options);
  void mppEncoding(const MppColumnEncoding &encoding);
  void sequenceOptions(const SequenceOptions &options);
  void auroraDsqlSequence(const BasicAuroraDsqlSequence<std::vector<std::string>> &seq,
                          const char *field);
  void auroraDsqlStorage(const AuroraDsqlColumnStorage &storage);
  void column(const BasicColumnSpec<std::string, std::vector<std::string>> &col);
  void indexOptions(const std::vector<ConflictTarget<std::vector<std::string>>::Option> &options);
  void cqlOptions(const std::vector<CqlOptionEntry> &options);
  void db2zTable(const Db2zTableOptions &table);

  void ddlAlterAndIndexes(const ModelDdl &d);
  void ddl(const ModelDdl &d);
};

} // namespace quesail::sql::compiler::dump_detail
