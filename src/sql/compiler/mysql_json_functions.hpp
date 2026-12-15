#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include <limits>

namespace quesail::sql::compiler {

// A call stays an ordinary scalar expression in the AST and IR. Roles depend
// on both the source profile and the ordinal (not just the function spelling).
enum class MySqlJsonArgument { Value, Document, Key, Mode, Path, SinglePath, RemovePath, InsertPath };
enum class MySqlJsonResult { Document, Text, Integer };
struct MySqlJsonFunction {
  enum class Form {
    Unary, Text, Array, Object, Contains, ContainsPath, Overlaps, Search,
    Extract, Keys, Length, Modify, ArrayInsert, Remove
  };
  std::string_view name;
  std::size_t minimum, maximum;
  MySqlJsonResult result;
  Form form;

  bool available(Dialect dialect, const LanguageOptions &options) const {
    if (dialect == Dialect::MariaDB)
      return form == Form::Overlaps ? options.mariaDbAtLeast(10, 9) : options.mariaDbAtLeast(10, 2);
    if (form == Form::Overlaps) return options.mySqlAtLeast(8, 0, 17);
    if (name == "JSON_ARRAY_APPEND") return options.mySqlAtLeast(5, 7, 9);
    return options.mySqlAtLeast(5, 7, 8);
  }
  bool incompletePair(std::size_t count) const {
    if (form == Form::Object) return count % 2 != 0;
    return (form == Form::Modify || form == Form::ArrayInsert) && count % 2 == 0;
  }
  MySqlJsonArgument argument(std::size_t index) const {
    using Role = MySqlJsonArgument;
    if (form == Form::Object) return index % 2 ? Role::Value : Role::Key;
    if (form == Form::Array || form == Form::Text) return Role::Value;
    if (!index) return Role::Document;
    switch (form) {
    case Form::Overlaps: return Role::Document;
    case Form::Contains: return index == 1 ? Role::Document : Role::SinglePath;
    case Form::ContainsPath: return index == 1 ? Role::Mode : Role::Path;
    case Form::Search: return index == 1 ? Role::Mode : index >= 4 ? Role::Path : Role::Value;
    case Form::Extract: return Role::Path;
    case Form::Length: return Role::Path;
    case Form::Keys: return Role::SinglePath;
    case Form::Remove: return Role::RemovePath;
    case Form::Modify: return index % 2 ? Role::SinglePath : Role::Value;
    case Form::ArrayInsert: return index % 2 ? Role::InsertPath : Role::Value;
    default: return Role::Value;
    }
  }
};

inline constexpr auto mySqlJsonVariadic = std::numeric_limits<std::size_t>::max();
inline constexpr MySqlJsonFunction mySqlJsonFunctions[] = {
    {"JSON_ARRAY", 0, mySqlJsonVariadic, MySqlJsonResult::Document, MySqlJsonFunction::Form::Array},
    {"JSON_OBJECT", 0, mySqlJsonVariadic, MySqlJsonResult::Document, MySqlJsonFunction::Form::Object},
    {"JSON_EXTRACT", 2, mySqlJsonVariadic, MySqlJsonResult::Document, MySqlJsonFunction::Form::Extract},
    {"JSON_CONTAINS", 2, 3, MySqlJsonResult::Integer, MySqlJsonFunction::Form::Contains},
    {"JSON_CONTAINS_PATH", 3, mySqlJsonVariadic, MySqlJsonResult::Integer, MySqlJsonFunction::Form::ContainsPath},
    {"JSON_OVERLAPS", 2, 2, MySqlJsonResult::Integer, MySqlJsonFunction::Form::Overlaps},
    {"JSON_SEARCH", 3, mySqlJsonVariadic, MySqlJsonResult::Document, MySqlJsonFunction::Form::Search},
    {"JSON_KEYS", 1, 2, MySqlJsonResult::Document, MySqlJsonFunction::Form::Keys},
    {"JSON_LENGTH", 1, 2, MySqlJsonResult::Integer, MySqlJsonFunction::Form::Length},
    {"JSON_DEPTH", 1, 1, MySqlJsonResult::Integer, MySqlJsonFunction::Form::Unary},
    {"JSON_TYPE", 1, 1, MySqlJsonResult::Text, MySqlJsonFunction::Form::Unary},
    {"JSON_VALID", 1, 1, MySqlJsonResult::Integer, MySqlJsonFunction::Form::Text},
    {"JSON_QUOTE", 1, 1, MySqlJsonResult::Text, MySqlJsonFunction::Form::Text},
    {"JSON_UNQUOTE", 1, 1, MySqlJsonResult::Text, MySqlJsonFunction::Form::Text},
    {"JSON_REMOVE", 2, mySqlJsonVariadic, MySqlJsonResult::Document, MySqlJsonFunction::Form::Remove},
    {"JSON_SET", 3, mySqlJsonVariadic, MySqlJsonResult::Document, MySqlJsonFunction::Form::Modify},
    {"JSON_REPLACE", 3, mySqlJsonVariadic, MySqlJsonResult::Document, MySqlJsonFunction::Form::Modify},
    {"JSON_INSERT", 3, mySqlJsonVariadic, MySqlJsonResult::Document, MySqlJsonFunction::Form::Modify},
    {"JSON_ARRAY_APPEND", 3, mySqlJsonVariadic, MySqlJsonResult::Document, MySqlJsonFunction::Form::Modify},
    {"JSON_ARRAY_INSERT", 3, mySqlJsonVariadic, MySqlJsonResult::Document, MySqlJsonFunction::Form::ArrayInsert},
};

inline const MySqlJsonFunction *mySqlJsonFunction(DialectProfile profile, std::string_view name) {
  if ((profile.dialect != Dialect::MySQL && profile.dialect != Dialect::MariaDB) ||
      profile.extension != SqlExtension::None || name.substr(0, 5) != "JSON_") return nullptr;
  for (const auto &fn : mySqlJsonFunctions)
    if (fn.name == name) return &fn;
  return nullptr;
}

inline bool mySqlJsonAggregate(DialectProfile profile, std::string_view name) {
  return profile.extension == SqlExtension::None &&
         (profile.dialect == Dialect::MariaDB || profile.dialect == Dialect::MySQL) &&
         (name == "JSON_ARRAYAGG" || name == "JSON_OBJECTAGG");
}

inline bool mySqlJsonAggregateAvailable(Dialect dialect, const LanguageOptions &options) {
  return dialect == Dialect::MariaDB ? options.mariaDbAtLeast(10, 5) : options.mySqlAtLeast(5, 7, 22);
}

std::string mySqlJsonPathProblem(std::string_view path, MySqlJsonArgument role, const LanguageOptions &options);
} // namespace quesail::sql::compiler
