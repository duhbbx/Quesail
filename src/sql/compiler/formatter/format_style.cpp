#include "quesail/sql/compiler/formatter.hpp"
#include <sstream>
#include <stdexcept>
namespace quesail::sql::compiler {
namespace {
std::string boolean(bool value) { return value ? "true" : "false"; }
std::string list(ListLayout value) {
  return value == ListLayout::Inline     ? "Inline"
         : value == ListLayout::Vertical ? "Vertical"
                                         : "Fit";
}
std::string kwCaseStr(KeywordCase value) {
  switch (value) {
  case KeywordCase::Upper:
    return "Upper";
  case KeywordCase::Lower:
    return "Lower";
  case KeywordCase::Capitalize:
    return "Capitalize";
  case KeywordCase::Preserve:
  default:
    return "Preserve";
  }
}
} // namespace
const std::vector<FormatPresetInfo> &formatPresets() {
  static const std::vector<FormatPresetInfo> presets = {
      {"Readable", "易读", "默认平衡风格，关键字大写、2 空格缩进、列表按行宽自动换行"},
      {"Compact", "紧凑", "较宽行限，减少子句换行与空行，适合短查询浏览"},
      {"Expanded", "展开", "4 空格缩进、列表逐项换行，对齐别名与行尾注释"},
      {"River", "河流对齐", "经典右对齐子句中轴线风格，ON 换行并对齐 DDL 列定义"},
      {"Navicat", "Navicat", "贴近 Navicat 默认排版，关键字/函数/类型大写、4 空格缩进"},
      {"DataGrip", "DataGrip", "贴近 DataGrip，关键字大写、函数/类型小写、JOIN 缩进与 DDL 对齐"},
      {"PgFormatter", "pgFormatter", "PostgreSQL 社区风格，4 空格缩进、函数/类型小写、列对齐"},
      {"OneLine", "单行压缩", "将无行注释语句压缩为单行，适合日志、脚本与命令行粘贴"},
  };
  return presets;
}
FormatStyle formatPreset(std::string_view name) {
  FormatStyle style;
  if (name == "Readable" || name == "Default")
    return style;
  if (name == "Compact") {
    style.columnLimit = 120;
    style.breakBeforeClauses = false;
    style.breakBeforeJoin = false;
    style.breakBeforeBooleanOperators = false;
    style.selectList = style.insertColumns = style.updateAssignments =
        style.functionArguments = style.routineParameters = ListLayout::Fit;
    style.valuesRows = ListLayout::Inline;
    style.assignmentAlignment = AssignmentAlignment::None;
    style.blankLinesBetweenStatements = 0;
    return style;
  }
  if (name == "Expanded") {
    style.indentWidth = 4;
    style.continuationIndentWidth = 4;
    style.selectList = style.insertColumns = style.updateAssignments =
        style.ddlColumns = style.ddlOptions = style.routineParameters = ListLayout::Vertical;
    style.alignAliases = true;
    style.alignTrailingComments = true;
    return style;
  }
  if (name == "River") {
    style.clauseAlignment = ClauseAlignment::RiverRight;
    style.indentWidth = 2;
    style.continuationIndentWidth = 2;
    style.selectList = ListLayout::Vertical;
    style.ddlColumns = ListLayout::Vertical;
    style.alignDdlColumns = true;
    style.breakBeforeJoinOn = true;
    return style;
  }
  if (name == "Navicat") {
    style.indentWidth = 4;
    style.continuationIndentWidth = 4;
    style.keywordCase = KeywordCase::Upper;
    style.functionCase = KeywordCase::Upper;
    style.dataTypeCase = KeywordCase::Upper;
    style.selectList = ListLayout::Vertical;
    style.ddlColumns = ListLayout::Vertical;
    style.breakBeforeJoin = true;
    style.breakBeforeBooleanOperators = true;
    return style;
  }
  if (name == "DataGrip") {
    style.indentWidth = 4;
    style.continuationIndentWidth = 4;
    style.columnLimit = 120;
    style.keywordCase = KeywordCase::Upper;
    style.functionCase = KeywordCase::Lower;
    style.dataTypeCase = KeywordCase::Lower;
    style.selectList = ListLayout::Fit;
    style.indentJoin = true;
    style.breakBeforeJoinOn = true;
    style.alignDdlColumns = true;
    return style;
  }
  if (name == "PgFormatter") {
    style.indentWidth = 4;
    style.continuationIndentWidth = 4;
    style.keywordCase = KeywordCase::Upper;
    style.functionCase = KeywordCase::Lower;
    style.dataTypeCase = KeywordCase::Lower;
    style.selectList = ListLayout::Vertical;
    style.ddlColumns = ListLayout::Vertical;
    style.alignDdlColumns = true;
    style.blankLinesBetweenStatements = 1;
    return style;
  }
  if (name == "OneLine") {
    style.columnLimit = 0;
    style.breakBeforeClauses = false;
    style.breakBeforeJoin = false;
    style.breakBeforeBooleanOperators = false;
    style.breakBeforeSetOperator = false;
    style.indentSubqueries = false;
    style.indentCaseBranches = false;
    style.selectList = style.insertColumns = style.valuesRows =
        style.updateAssignments = style.ddlColumns = style.ddlOptions =
        style.routineParameters = style.functionArguments = ListLayout::Inline;
    style.assignmentAlignment = AssignmentAlignment::None;
    style.blankLinesBetweenStatements = 0;
    return style;
  }
  throw std::invalid_argument("unknown SQL format preset: " +
                              std::string(name));
}
FormatStyle parseFormatStyle(std::string_view config, FormatStyle style) {
  return parseFormatStyleConfig(config, style, /*strict=*/true).style;
}
std::string dumpFormatStyle(const FormatStyle &s) {
  std::ostringstream out;
  out << "# Quesail SQL format style; flat Key: Value "
         "configuration\nBasedOnStyle: Readable\n";
#define WRITE(name, field) out << name << ": " << s.field << '\n';
  WRITE("IndentWidth", indentWidth)
  WRITE("ContinuationIndentWidth", continuationIndentWidth)
  WRITE("TabWidth", tabWidth)
  WRITE("ColumnLimit", columnLimit)
  WRITE("BlankLinesBetweenStatements", blankLinesBetweenStatements)
  WRITE("MaxEmptyLines", maxEmptyLines)
  WRITE("RoutineMaxEmptyLines", routineMaxEmptyLines)
  WRITE("RiverWidth", riverWidth)
  WRITE("BlankLinesAroundSetOperator", blankLinesAroundSetOperator)
  WRITE("ShortStatementSingleLineLimit", shortStatementSingleLineLimit)
  WRITE("InListItemsPerLine", inListItemsPerLine)
#undef WRITE
#define WRITE(name, field) out << name << ": " << boolean(s.field) << '\n';
  WRITE("UseTabs", useTabs)
  WRITE("BreakBeforeClauses", breakBeforeClauses)
  WRITE("BreakBeforeJoin", breakBeforeJoin)
  WRITE("BreakBeforeJoinOn", breakBeforeJoinOn)
  WRITE("IndentJoin", indentJoin)
  WRITE("BreakBeforeBooleanOperators", breakBeforeBooleanOperators)
  WRITE("BreakBeforeSetOperator", breakBeforeSetOperator)
  WRITE("IndentSubqueries", indentSubqueries)
  WRITE("IndentCaseBranches", indentCaseBranches)
  WRITE("SpacesAroundOperators", spacesAroundOperators)
  WRITE("SpaceAfterComma", spaceAfterComma)
  WRITE("SpacesInParentheses", spacesInParentheses)
  WRITE("SpaceBeforeFunctionParen", spaceBeforeFunctionParen)
  WRITE("BreakAfterOpeningParen", breakAfterOpeningParen)
  WRITE("BreakBeforeClosingParen", breakBeforeClosingParen)
  WRITE("AlignAliases", alignAliases)
  WRITE("AlignDdlColumns", alignDdlColumns)
  WRITE("AlignCaseWhen", alignCaseWhen)
  WRITE("AlignDeclareVariables", alignDeclareVariables)
  WRITE("BreakWindowClauses", breakWindowClauses)
  WRITE("BreakBooleanGroups", breakBooleanGroups)
  WRITE("AlignTrailingComments", alignTrailingComments)
  WRITE("FormatRoutineBodies", formatRoutineBodies)
  WRITE("RespectFormatDirectives", respectFormatDirectives)
  WRITE("FinalNewline", finalNewline)
  WRITE("BreakBeforeSemicolon", breakBeforeSemicolon)
#undef WRITE
#define WRITE(name, field) out << name << ": " << list(s.field) << '\n';
  WRITE("SelectList", selectList)
  WRITE("InsertColumns", insertColumns)
  WRITE("ValuesRows", valuesRows)
  WRITE("UpdateAssignments", updateAssignments)
  WRITE("DdlColumns", ddlColumns)
  WRITE("DdlOptions", ddlOptions)
  WRITE("RoutineParameters", routineParameters)
  WRITE("FunctionArguments", functionArguments)
#undef WRITE
  out << "AssignmentAlignment: "
      << (s.assignmentAlignment == AssignmentAlignment::None
              ? "None"
              : s.assignmentAlignment == AssignmentAlignment::Equals
                    ? "Equals"
                    : "EqualsAndValues")
      << '\n';
  out << "KeywordCase: " << kwCaseStr(s.keywordCase) << '\n'
      << "FunctionCase: " << kwCaseStr(s.functionCase) << '\n'
      << "DataTypeCase: " << kwCaseStr(s.dataTypeCase) << '\n'
      << "IdentifierCase: " << kwCaseStr(s.identifierCase) << '\n'
      << "ClauseAlignment: "
      << (s.clauseAlignment == ClauseAlignment::RiverRight ? "RiverRight" : "Left")
      << '\n'
      << "ClauseBodyStyle: "
      << (s.clauseBodyStyle == ClauseBodyStyle::NewLineIndented
              ? "NewLineIndented"
              : "SameLine")
      << '\n'
      << "BooleanOperatorPosition: "
      << (s.booleanOperatorPosition == BooleanOperatorPosition::Trailing
              ? "Trailing"
              : "Leading")
      << "\nCaseWhenIndent: "
      << (s.caseWhenIndent == CaseWhenIndent::SameColumn ? "SameColumn" : "Indented")
      << "\nCaseThenStyle: "
      << (s.caseThenStyle == CaseThenStyle::SameLine          ? "SameLine"
          : s.caseThenStyle == CaseThenStyle::NewLine         ? "NewLine"
          : s.caseThenStyle == CaseThenStyle::NewLineIndented ? "NewLineIndented"
                                                              : "Auto")
      << "\nCommaPosition: "
      << (s.commaPosition == CommaPosition::Leading ? "Leading" : "Trailing")
      << "\nLineEnding: "
      << (s.lineEnding == LineEnding::LF     ? "LF"
          : s.lineEnding == LineEnding::CRLF ? "CRLF"
                                             : "Preserve")
      << '\n';
  return out.str();
}
} // namespace quesail::sql::compiler
