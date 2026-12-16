#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/i18n.hpp"
#include "quesail/database_sql.hpp"
#include "editor.hpp"
#include "application_settings.hpp"
#include "editor_completion_popup.hpp"
#include "editor_offsets.hpp"
#include "json_code_view.hpp"
#include "components.hpp"
#include <QApplication>
#include <QClipboard>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QStyle>
#include "quesail/sql.hpp"
#include "quesail/sql/clickhouse_lexical.hpp"
#include "quesail/sql_folding.hpp"
#include "quesail/sql_editor_helpers.hpp"
#include "quesail/search_index.hpp"
#include "quesail/vector_service.hpp"
#include "quesail/operation_timing.hpp"
#include <QAbstractItemView>
#include <QFontDatabase>
#include <QHeaderView>
#include <QHelpEvent>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <cmath>
#include <QScrollBar>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QTextEdit>
#include <QTextLayout>
#include <QToolTip>
#include <QTreeView>
#include <type_traits>
#include <unordered_set>
#include <utility>

namespace {
quesail::sql::Dialect displayDialect(
    quesail::sql::compiler::Dialect dialect,
    quesail::sql::compiler::SqlExtension extension = quesail::sql::compiler::SqlExtension::None) {
  namespace sc = quesail::sql::compiler;
  using View = quesail::sql::Dialect;
  if (extension == sc::SqlExtension::ClickHouse) return View::ClickHouse;
  switch (dialect) {
  case sc::Dialect::MySQL:
  case sc::Dialect::MariaDB:
  case sc::Dialect::TiDB:
  case sc::Dialect::OceanBase: return View::MySQL;
  case sc::Dialect::Oracle:
  case sc::Dialect::Db2: return View::Oracle;
  case sc::Dialect::SQLServer: return View::SQLServer;
  case sc::Dialect::SQLite: return View::SQLite;
  case sc::Dialect::Access: return View::Access;
  case sc::Dialect::Cache:
  case sc::Dialect::Iris: return View::InterSystems;
  case sc::Dialect::SparkSql: return View::SparkSql;
  case sc::Dialect::GoogleSql: return View::GoogleSql;
  case sc::Dialect::Snowflake: return View::Snowflake;
  case sc::Dialect::Impala: return View::Impala;
  case sc::Dialect::Dremio: return View::Dremio;
  case sc::Dialect::Databend: return View::Databend;
  case sc::Dialect::Kylin: return View::Kylin;
  case sc::Dialect::SapHana: return View::SapHana;
  case sc::Dialect::Phoenix: return View::Phoenix;
  case sc::Dialect::Informix: return View::Informix;
  case sc::Dialect::Vertica: return View::Vertica;
  case sc::Dialect::Teradata: return View::Teradata;
  case sc::Dialect::Exasol: return View::Exasol;
  case sc::Dialect::QuestDb: return View::QuestDb;
  case sc::Dialect::InfluxDb3: return View::InfluxDb3;
  case sc::Dialect::CnosDb: return View::CnosDb;
  case sc::Dialect::Tdengine: return View::Tdengine;
  case sc::Dialect::IoTDbTable: return View::IoTDbTable;
  case sc::Dialect::IoTDbTree: return View::IoTDbTree;
  case sc::Dialect::H2: return View::H2;
  case sc::Dialect::PostgreSQL: return View::PostgreSQL;
  }
  return View::PostgreSQL;
}
quesail::sql::compiler::Dialect displayDialect(quesail::DatabaseKind kind) {
  return quesail::compilerDialectFor(kind).value_or(quesail::sql::compiler::Dialect::PostgreSQL);
}
quesail::sql::Dialect displayScriptDialect(quesail::DatabaseKind kind) {
  if (const auto profile = quesail::compilerProfileFor(kind))
    return displayDialect(profile->dialect, profile->extension);
  return quesail::sql::Dialect::PostgreSQL;
}

QPair<int, int> findJsonMatchingBracket(const QString &text, int cursorPos) {
  constexpr int kMaxBracketScanChars = 256 * 1024;
  const int n = text.size();
  if (n == 0 || n > kMaxBracketScanChars)
    return {-1, -1};
  auto scanAt = [&](int pos) -> QPair<int, int> {
    if (pos < 0 || pos >= n)
      return {-1, -1};
    const QChar ch = text.at(pos);
    if (ch != QLatin1Char('{') && ch != QLatin1Char('[') &&
        ch != QLatin1Char('}') && ch != QLatin1Char(']'))
      return {-1, -1};
    struct Frame { int pos; QChar ch; };
    std::vector<Frame> stack;
    bool inString = false;
    bool escaped = false;
    for (int i = 0; i < n; ++i) {
      const QChar cur = text.at(i);
      if (inString) {
        if (escaped) escaped = false;
        else if (cur == QLatin1Char('\\')) escaped = true;
        else if (cur == QLatin1Char('"')) inString = false;
        if (i == pos) return {-1, -1};
        continue;
      }
      if (cur == QLatin1Char('"')) {
        inString = true;
        if (i == pos) return {-1, -1};
        continue;
      }
      if (cur == QLatin1Char('{') || cur == QLatin1Char('[')) {
        stack.push_back({i, cur});
      } else if (cur == QLatin1Char('}') || cur == QLatin1Char(']')) {
        const QChar want = (cur == QLatin1Char('}')) ? QLatin1Char('{') : QLatin1Char('[');
        if (stack.empty() || stack.back().ch != want) {
          if (i == pos) return {-1, -1};
          continue;
        }
        const Frame open = stack.back();
        stack.pop_back();
        if (open.pos == pos || i == pos)
          return {open.pos, i};
      }
    }
    return {-1, -1};
  };
  QPair<int, int> match = scanAt(cursorPos);
  if (match.first < 0 && cursorPos > 0)
    match = scanAt(cursorPos - 1);
  return match;
}
constexpr auto sqlScopeFont = "quesailSqlScopeFont";
constexpr auto sqlScopeIndent = "quesailSqlScopeIndent";
constexpr auto sqlLocalFont = "quesailSqlLocalFont";
constexpr auto sqlLocalIndent = "quesailSqlLocalIndent";
constexpr auto sqlAppearanceWatch = "quesailSqlAppearanceWatch";

void refreshSqlTextAppearance(QWidget &widget) {
  QFont font = widget.property(sqlLocalFont).value<QFont>();
  int indent = qMax(1, widget.property(sqlLocalIndent).toInt());
  for (auto *owner = &widget; owner; owner = owner->parentWidget()) {
    const auto scopedFont = owner->property(sqlScopeFont);
    if (!scopedFont.isValid())
      continue;
    font = scopedFont.value<QFont>();
    indent = owner->property(sqlScopeIndent).toInt();
    break;
  }
  // Set an explicit local rule so the application's general UI font cannot
  // override a SQL font. Quote the family as a stylesheet string.
  auto name = font.family();
  name.replace('\\', "\\\\").replace('"', "\\\"");
  const auto rule = QString("%1 { font-family: \"%2\"; font-size: %3pt; }")
      .arg(qobject_cast<QPlainTextEdit *>(&widget) ? "QPlainTextEdit" :
           qobject_cast<QTextEdit *>(&widget) ? "QTextEdit" : "QLineEdit",
           name, QString::number(font.pointSize()));
  if (widget.styleSheet() != rule) {
    widget.setFont(font);
    widget.setStyleSheet(rule);
  }
  if (auto *edit = qobject_cast<QPlainTextEdit *>(&widget))
    edit->setTabStopDistance(edit->fontMetrics().horizontalAdvance(' ') * indent);
  else if (auto *richEdit = qobject_cast<QTextEdit *>(&widget))
    richEdit->setTabStopDistance(richEdit->fontMetrics().horizontalAdvance(' ') * indent);
}

class SqlAppearanceWatcher final : public QObject {
public:
  explicit SqlAppearanceWatcher(QWidget &widget) : QObject(&widget) { widget.installEventFilter(this); }
private:
  bool eventFilter(QObject *object, QEvent *event) override {
    if (event->type() == QEvent::Show || event->type() == QEvent::ParentChange)
      refreshSqlTextAppearance(*static_cast<QWidget *>(object));
    return false;
  }
};

void setSqlTextStyle(QPlainTextEdit *view) {
  installSqlTextAppearance(*view);
  view->setLineWrapMode(QPlainTextEdit::NoWrap);
}

bool isManualCompletionShortcut(const QKeyEvent *event) {
  const auto key = event->key();
  const auto modifiers = event->modifiers() &
      (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier | Qt::ShiftModifier);
  if (key == Qt::Key_F6 && modifiers == Qt::NoModifier)
    return true;
  const auto spaceShortcuts = Qt::ControlModifier
#ifdef Q_OS_MACOS
      | Qt::MetaModifier
#endif
      ;
  if (key == Qt::Key_Space && (modifiers & spaceShortcuts) &&
      !(modifiers & ~spaceShortcuts))
    return true;
#ifdef Q_OS_MACOS
  if (key == Qt::Key_Space && modifiers == Qt::AltModifier)
    return true;
#endif
  if ((key == Qt::Key_Slash || key == Qt::Key_division) && modifiers == Qt::AltModifier)
    return true;
  if (key == Qt::Key_Escape && modifiers == Qt::AltModifier)
    return true;
  return false;
}
} // namespace

QFont sqlTextFont(const QString &family, int size) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
  const auto families = QFontDatabase::families();
#else
  const auto families = QFontDatabase().families();
#endif
  auto font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
  for (const auto &candidate : {family, QString("Menlo"), QString("Consolas")})
    if (!candidate.isEmpty() && families.contains(candidate, Qt::CaseInsensitive)) {
      font.setFamily(candidate);
      break;
    }
  font.setStyleHint(QFont::Monospace);
  font.setPointSize(qBound(8, size, 24));
  return font;
}

void installSqlTextAppearance(QWidget &widget) {
  if (widget.property(sqlAppearanceWatch).toBool())
    return;
  widget.setProperty(sqlAppearanceWatch, true);
  widget.setProperty("sqlTextViewport", true);
  static const auto defaultFont = sqlTextFont();
  widget.setProperty(sqlLocalFont, defaultFont);
  widget.setProperty(sqlLocalIndent, 4);
  if (auto *edit = qobject_cast<QPlainTextEdit *>(&widget))
    edit->document()->setDocumentMargin(0);
  else if (auto *richEdit = qobject_cast<QTextEdit *>(&widget))
    richEdit->document()->setDocumentMargin(0);
  new SqlAppearanceWatcher(widget);
  refreshSqlTextAppearance(widget);
}

void setSqlTextAppearance(QWidget &owner, const QString &family, int size, int indent) {
  owner.setProperty(sqlScopeFont, sqlTextFont(family, size));
  owner.setProperty(sqlScopeIndent, qBound(1, indent, 8));
  refreshSqlTextAppearances(owner);
}

void refreshSqlTextAppearances(QWidget &owner) {
  if (owner.property(sqlAppearanceWatch).toBool())
    refreshSqlTextAppearance(owner);
  for (auto *widget : owner.findChildren<QWidget *>())
    if (widget->property(sqlAppearanceWatch).toBool())
      refreshSqlTextAppearance(*widget);
}

namespace {
int utf16UnitsInUtf8(const char *data, std::size_t len) {
  int units = 0;
  for (std::size_t i = 0; i < len; ++i) {
    const unsigned char c = static_cast<unsigned char>(data[i]);
    if ((c & 0xC0u) != 0x80u)
      units += (c & 0xF8u) == 0xF0u ? 2 : 1;
  }
  return units;
}

template <typename Apply>
SqlHighlightState highlightSqlBlock(const QString &text, quesail::sql::Dialect dialect,
                                    SqlHighlightState state, Apply apply) {
    int start = 0;
    const auto ed = quesail::activeThemeSpec().editor;
    const bool clickHouse = dialect == quesail::sql::Dialect::ClickHouse;
    if (clickHouse && (state.commentDepth || !state.opener.isEmpty())) {
      const auto line = text.toUtf8();
      const std::string_view input(line.constData(), std::size_t(line.size()));
      std::size_t end = input.size();
      bool closed = false;
      QColor color(ed.comment);
      if (state.commentDepth) {
        const auto region = quesail::sql::detail::clickHouseBlockComment(input, 0, state.commentDepth);
        end = region.end;
        closed = region.closed;
        state.commentDepth = region.commentDepth;
      } else if (state.opener.startsWith('$')) {
        // Heredoc tags can be long. Never prepend a tag to every line.
        const auto pos = line.indexOf(state.opener);
        closed = pos >= 0;
        if (closed) end = std::size_t(pos + state.opener.size());
        color = QColor(ed.stringLiteral);
      } else {
        const auto resumed = state.opener + line;
        const auto region = quesail::sql::detail::clickHouseRegion(
            std::string_view(resumed.constData(), std::size_t(resumed.size())), 0);
        if (region) {
          closed = region->closed;
          end = region->end - state.opener.size();
          color = QColor(region->kind == quesail::sql::detail::ClickHouseRegionKind::Identifier
                         ? ed.quotedIdentifier : ed.stringLiteral);
        }
      }
      start = utf16UnitsInUtf8(input.data(), end);
      if (start) apply(0, start, color);
      if (!closed) return state;
    } else if (state.commentDepth) {
      auto end = text.indexOf("*/");
      if (end < 0) {
        apply(0, text.size(), QColor(ed.comment));
        return state;
      }
      start = end + 2;
      apply(0, start, QColor(ed.comment));
    }
    const auto bytes = text.mid(start).toUtf8();
    const auto tokens =
        quesail::sql::lex(std::string_view(bytes.constData(), bytes.size()),
                         dialect);
    static const std::unordered_set<std::string> words = {
        "SELECT", "FROM",   "WHERE",   "JOIN",   "ON",    "AS",     "LEFT",
        "RIGHT",  "INNER",  "OUTER",   "FULL",   "CROSS", "GROUP",  "BY",
        "HAVING", "ORDER",  "DESC",    "ASC",    "LIMIT", "OFFSET", "AND",
        "OR",     "NOT",    "NULL",    "IS",     "IN",    "EXISTS", "BETWEEN",
        "LIKE",   "WITH",   "UNION",   "ALL",    "DISTINCT", "TOP",
        "INSERT", "INTO",   "VALUES",  "UPDATE", "SET",   "DELETE", "MERGE",
        "USING",  "MATCHED", "CREATE", "TABLE",  "DROP",  "ALTER",  "TRUNCATE",
        "CASE",   "WHEN",   "THEN",    "ELSE",   "ELSIF", "ELSEIF", "END",
        "COUNT",  "SUM",    "ROUND",   "AVG",    "MIN",   "MAX",    "COALESCE",
        "ISNULL", "CAST",   "CONVERT", "BEGIN",  "COMMIT", "ROLLBACK",
        "DATABASE", "SCHEMA", "USER",  "INDEX",  "VIEW",  "MATERIALIZED",
        "TRIGGER", "FUNCTION", "PROCEDURE", "PROC", "PACKAGE", "BODY",
        "SEQUENCE", "TYPE", "SYNONYM", "PUBLIC", "OBJECT", "VARRAY", "RECORD",
        "DECLARE", "RETURN", "RETURNS", "LANGUAGE", "EXECUTE", "EXEC", "CALL",
        "IF",     "PRIMARY", "FOREIGN", "KEY",   "REFERENCES", "DEFAULT",
        "CHECK",  "CONSTRAINT", "UNIQUE", "COLLATE", "OWNER", "CHARACTER",
        "CHARSET", "ENGINE", "TABLESPACE", "ADD", "COLUMN", "RENAME",
        "CASCADE", "RESTRICT", "FORCE", "OVER",  "PARTITION", "WINDOW",
        "RETURNING", "OUTPUT", "FETCH", "NEXT",  "ONLY",  "CONFLICT", "REPLACE",
        "GRANT",  "REVOKE", "START",   "INCREMENT", "MINVALUE", "MAXVALUE",
        "NOMINVALUE", "NOMAXVALUE", "CYCLE", "NOCYCLE", "CACHE", "NOCACHE",
        "NO",     "NOORDER", "RESTART", "IDENTITY", "GENERATED", "ALWAYS",
        "AFTER",  "BEFORE", "INSTEAD", "OF",    "EACH",  "ROW",    "FOR",
        "LOOP",   "WHILE",  "EXCEPTION", "NOCOUNT", "GO", "USE",   "OUT",
        "INOUT",  "CURSOR", "OPEN",    "CLOSE", "DEALLOCATE", "COMMENT",
        "ENABLE", "DISABLE", "TRUE",   "FALSE", "CLUSTERED", "NONCLUSTERED",
        "DEFINER", "INVOKER", "DETERMINISTIC", "OFF", "EXIT", "CONTINUE",
        "RAISE",  "THROW",  "TRY",     "CATCH", "READONLY", "NEXT VALUE"
    };
    static const std::unordered_set<std::string> dataTypes = {
        "INTEGER", "INT", "BIGINT", "SMALLINT", "TINYINT", "MEDIUMINT",
        "DECIMAL", "NUMERIC", "NUMBER", "FLOAT", "DOUBLE", "REAL", "PRECISION",
        "MONEY", "SMALLMONEY", "BIT", "BOOLEAN", "BOOL",
        "VARCHAR", "VARCHAR2", "NVARCHAR", "NVARCHAR2", "CHAR", "NCHAR",
        "TEXT", "TINYTEXT", "MEDIUMTEXT", "LONGTEXT", "CLOB", "NCLOB",
        "BLOB", "TINYBLOB", "MEDIUMBLOB", "LONGBLOB", "BINARY", "VARBINARY",
        "BYTEA", "RAW", "IMAGE", "XML", "JSON", "JSONB", "SYSNAME",
        "DATE", "TIME", "DATETIME", "DATETIME2", "DATETIMEOFFSET", "SMALLDATETIME",
        "TIMESTAMP", "TIMESTAMPTZ", "UNIQUEIDENTIFIER", "UUID",
        "SERIAL", "BIGSERIAL", "SMALLSERIAL"
    };
    static const std::unordered_set<std::string> clickHouseKeywords = {
        "SETTINGS", "FORMAT", "PREWHERE", "FINAL", "SAMPLE", "GLOBAL", "ANY",
        "ASOF", "ANTI", "SEMI", "FILL", "INTERPOLATE", "TOTALS", "ROLLUP", "CUBE",
        "ARRAY", "QUALIFY", "CLUSTER", "TTL", "DICTIONARY", "OPTIMIZE", "MUTATION"
    };
    static const std::unordered_set<std::string> clickHouseTypes = {
        "UINT8", "UINT16", "UINT32", "UINT64", "UINT128", "UINT256",
        "INT8", "INT16", "INT32", "INT64", "INT128", "INT256",
        "FLOAT32", "FLOAT64", "DECIMAL32", "DECIMAL64", "DECIMAL128", "DECIMAL256",
        "STRING", "FIXEDSTRING", "DATE32", "DATETIME64", "ENUM8", "ENUM16",
        "IPV4", "IPV6", "NULLABLE", "LOWCARDINALITY", "TUPLE", "MAP", "NESTED",
        "SIMPLEAGGREGATEFUNCTION", "AGGREGATEFUNCTION"
    };
    struct LexedTokenInfo {
      quesail::sql::TokenKind kind;
      int position = 0;
      int length = 0;
      QString symbolSpelling;
      std::string upper;
      bool prevAt = false;
      bool isKeyword = false;
      bool isDataType = false;
      bool isWordIdent = false;
    };
    std::vector<LexedTokenInfo> parsed;
    parsed.reserve(tokens.tokens.size());
    std::vector<int> sigIndices;
    sigIndices.reserve(tokens.tokens.size());

    std::size_t previousEnd = 0;
    int position = start;
    bool prevAt = false;
    for (auto token : tokens.tokens) {
      if (token.begin > previousEnd)
        prevAt = false;
      position += utf16UnitsInUtf8(bytes.constData() + previousEnd, token.begin - previousEnd);
      const std::size_t tokByteLen = token.end - token.begin;
      const int tokLen16 = utf16UnitsInUtf8(bytes.constData() + token.begin, tokByteLen);
      LexedTokenInfo info;
      info.kind = token.kind;
      info.position = position;
      info.length = tokLen16;
      info.prevAt = prevAt;
      if (token.kind == quesail::sql::TokenKind::Symbol && tokByteLen == 1) {
        info.symbolSpelling = QString::fromLatin1(bytes.constData() + token.begin, 1);
      } else if (token.kind == quesail::sql::TokenKind::Symbol && tokByteLen <= 4) {
        info.symbolSpelling = QString::fromUtf8(bytes.constData() + token.begin, int(tokByteLen));
      }
      if (token.kind == quesail::sql::TokenKind::Symbol && tokByteLen == 1 && bytes[int(token.begin)] == '@') {
        prevAt = true;
      } else {
        if (token.kind == quesail::sql::TokenKind::Word) {
          info.upper.resize(tokByteLen);
          bool allAscii = true;
          for (std::size_t k = 0; k < tokByteLen; ++k) {
            const unsigned char c = static_cast<unsigned char>(bytes[int(token.begin + k)]);
            if (c >= 0x80u) {
              allAscii = false;
              break;
            }
            info.upper[k] = (c >= 'a' && c <= 'z') ? char(c - 'a' + 'A') : char(c);
          }
          if (!allAscii)
            info.upper = QString::fromUtf8(bytes.constData() + token.begin, int(tokByteLen)).toUpper().toStdString();
          if (!info.prevAt) {
            info.isKeyword = words.count(info.upper) ||
                (clickHouse && clickHouseKeywords.count(info.upper)) ||
                (dialect == quesail::sql::Dialect::InterSystems &&
                 (info.upper == "%NOLOCK" || info.upper == "%STARTSWITH")) ||
                (dialect == quesail::sql::Dialect::MySQL &&
                 (info.upper == "DIV" || info.upper == "MOD" || info.upper == "FOR" ||
                  info.upper == "LOCK" || info.upper == "NOWAIT" || info.upper == "LOCKED"));
            info.isDataType = !info.isKeyword && (dataTypes.count(info.upper) ||
                (clickHouse && clickHouseTypes.count(info.upper)));
            info.isWordIdent = !info.isKeyword && !info.isDataType;
          }
        } else if (token.kind == quesail::sql::TokenKind::Identifier) {
          info.isWordIdent = true;
        }
        prevAt = false;
      }
      if (token.kind != quesail::sql::TokenKind::Comment)
        sigIndices.push_back(static_cast<int>(parsed.size()));
      parsed.push_back(std::move(info));
      position += tokLen16;
      previousEnd = token.end;
    }

    static const std::unordered_set<std::string> tableIntroKeywords = {
        "FROM", "JOIN", "INTO", "UPDATE", "TABLE", "VIEW", "TRUNCATE",
        "DESC", "DESCRIBE", "CALL", "EXEC", "EXECUTE", "REFERENCES"
    };
    static const std::unordered_set<std::string> fromResetKeywords = {
        "WHERE", "GROUP", "ORDER", "HAVING", "LIMIT", "OFFSET", "UNION",
        "INTERSECT", "EXCEPT", "SET", "VALUES", "RETURNING", "ON", "USING"
    };
    const auto isDot = [&](int sigPos) -> bool {
      if (sigPos < 0 || sigPos >= static_cast<int>(sigIndices.size()))
        return false;
      const auto &t = parsed[sigIndices[sigPos]];
      return t.kind == quesail::sql::TokenKind::Symbol && t.symbolSpelling == QLatin1String(".");
    };
    const auto isComma = [&](int sigPos) -> bool {
      if (sigPos < 0 || sigPos >= static_cast<int>(sigIndices.size()))
        return false;
      const auto &t = parsed[sigIndices[sigPos]];
      return t.kind == quesail::sql::TokenKind::Symbol && t.symbolSpelling == QLatin1String(",");
    };
    const auto isAnyIdent = [&](int sigPos) -> bool {
      if (sigPos < 0 || sigPos >= static_cast<int>(sigIndices.size()))
        return false;
      const auto &t = parsed[sigIndices[sigPos]];
      return (t.kind == quesail::sql::TokenKind::Word && !t.prevAt) ||
             t.kind == quesail::sql::TokenKind::Identifier;
    };
    const auto chainStartBefore = [&](int sigPos, int &dots) -> int {
      dots = 0;
      int cur = sigPos;
      while (cur >= 2 && isDot(cur - 1) && isAnyIdent(cur - 2)) {
        ++dots;
        cur -= 2;
      }
      return cur - 1;
    };

    const QColor schemaColor(ed.identifierSchema);
    const QColor aliasColor(ed.identifierAlias);
    std::vector<QColor> colors(parsed.size());
    bool inFromClause = false;
    for (int s = 0; s < static_cast<int>(sigIndices.size()); ++s) {
      const int idx = sigIndices[s];
      const auto &tok = parsed[idx];
      if (isAnyIdent(s) && s + 2 < static_cast<int>(sigIndices.size()) && isDot(s + 1) &&
          (isAnyIdent(s + 2) ||
           (parsed[sigIndices[s + 2]].kind == quesail::sql::TokenKind::Symbol &&
            parsed[sigIndices[s + 2]].symbolSpelling == QLatin1String("*")))) {
        int backDots = 0;
        const int beforeChain = chainStartBefore(s, backDots);
        bool isTableChain = false;
        if (beforeChain >= 0) {
          const auto &prevTok = parsed[sigIndices[beforeChain]];
          if (prevTok.isKeyword && tableIntroKeywords.count(prevTok.upper))
            isTableChain = true;
          else if (inFromClause && isComma(beforeChain))
            isTableChain = true;
        }
        int forwardDots = 0;
        int fwd = s;
        while (fwd + 2 < static_cast<int>(sigIndices.size()) && isDot(fwd + 1) && isAnyIdent(fwd + 2)) {
          ++forwardDots;
          fwd += 2;
        }
        colors[idx] = (isTableChain || backDots + forwardDots >= 2) ? schemaColor : aliasColor;
        continue;
      }
      if (tok.isKeyword) {
        if (tok.upper == "FROM" || tok.upper == "JOIN")
          inFromClause = true;
        else if (fromResetKeywords.count(tok.upper))
          inFromClause = false;
        continue;
      }
      if (tok.kind == quesail::sql::TokenKind::Symbol &&
          (tok.symbolSpelling == QLatin1String(";") || tok.symbolSpelling == QLatin1String(")"))) {
        inFromClause = false;
        continue;
      }
      if (!tok.isWordIdent)
        continue;

      if (inFromClause) {
        int tableEndSig = -1;
        if (s >= 2 && parsed[sigIndices[s - 1]].isKeyword &&
            parsed[sigIndices[s - 1]].upper == "AS" &&
            parsed[sigIndices[s - 2]].isWordIdent) {
          tableEndSig = s - 2;
        } else if (s >= 1 && parsed[sigIndices[s - 1]].isWordIdent &&
                   (s < 2 || !isDot(s - 1))) {
          // Verify previous token is the tail of a table chain after FROM / JOIN / ,.
          tableEndSig = s - 1;
        }
        if (tableEndSig >= 0) {
          int dummyDots = 0;
          const int beforeTable = chainStartBefore(tableEndSig, dummyDots);
          if (beforeTable >= 0) {
            const auto &intro = parsed[sigIndices[beforeTable]];
            if ((intro.isKeyword && (intro.upper == "FROM" || intro.upper == "JOIN")) ||
                isComma(beforeTable)) {
              colors[idx] = aliasColor;
            }
          }
        }
      }
    }

    for (std::size_t i = 0; i < parsed.size(); ++i) {
      const auto &tok = parsed[i];
      QColor color = colors[i];
      if (!color.isValid()) {
        if (tok.kind == quesail::sql::TokenKind::Symbol && tok.symbolSpelling == QLatin1String("@"))
          color = QColor(ed.quotedIdentifier);
        else if (tok.kind == quesail::sql::TokenKind::Comment)
          color = QColor(ed.comment);
        else if (tok.kind == quesail::sql::TokenKind::String)
          color = QColor(ed.stringLiteral);
        else if (clickHouse && tok.kind == quesail::sql::TokenKind::Identifier)
          color = QColor(ed.quotedIdentifier);
        else if (tok.kind == quesail::sql::TokenKind::Number)
          color = QColor(ed.number);
        else if (tok.kind == quesail::sql::TokenKind::Word) {
          if (tok.prevAt)
            color = QColor(ed.quotedIdentifier);
          else if (tok.isKeyword)
            color = QColor(ed.keyword);
          else if (tok.isDataType)
            color = QColor(ed.functionName);
        }
      }
      if (color.isValid() && tok.length > 0)
        apply(tok.position, tok.length, color);
    }
    if (tokens.diagnostics.empty()) return {};
    if (clickHouse) {
      // Only an unfinished final region can extend across this line break.
      const auto pos = tokens.diagnostics.back().offset;
      const auto region = quesail::sql::detail::clickHouseRegion(
          std::string_view(bytes.constData(), std::size_t(bytes.size())), pos);
      if (region && !region->closed) {
        if (region->commentDepth) return {region->commentDepth, {}};
        return {0, bytes.mid(int(pos), int(region->delimiter))};
      }
      return {};
    }
    for (const auto &diagnostic : tokens.diagnostics)
      if (diagnostic.message.find("注释") != std::string::npos) return {1, {}};
    return {};
}
}

SqlHighlightState applySqlBlockColors(const QString &text, quesail::DatabaseKind kind, SqlHighlightState state,
                                      const std::function<void(int, int, const QColor &)> &apply) {
  return highlightSqlBlock(text, displayScriptDialect(kind), std::move(state), apply);
}

bool applySqlBlockColors(const QString &text, quesail::DatabaseKind kind, bool inComment,
                         const std::function<void(int, int, const QColor &)> &apply) {
  return applySqlBlockColors(text, kind, SqlHighlightState{std::size_t(inComment), {}}, apply).commentDepth != 0;
}

namespace {
struct SqlLexicalBlock : QTextBlockUserData {
  SqlHighlightState continuation;
};
struct SqlLogBlock final : SqlLexicalBlock {
  SqlLogBlock(quesail::DatabaseKind kind, int prefixLength, bool first,
              const QColor &color, const std::shared_ptr<const QString> &copyText, bool queryFailure)
      : kind(kind), prefixLength(prefixLength), first(first), color(color), copyText(copyText),
        queryFailure(queryFailure) {}
  quesail::DatabaseKind kind;
  int prefixLength;
  bool first;
  QColor color;
  std::weak_ptr<const QString> copyText;
  bool queryFailure;
};
}

class SqlHighlighter final : public QSyntaxHighlighter {
public:
  explicit SqlHighlighter(QTextDocument *document, bool log = false)
      : QSyntaxHighlighter(document), log_(log) {}
  bool isLog() const { return log_; }
  quesail::sql::Dialect scriptDialect() const { return dialect_; }
  void setDialect(quesail::sql::compiler::Dialect dialect,
                  quesail::sql::compiler::SqlExtension extension = quesail::sql::compiler::SqlExtension::None) {
    const auto next = displayDialect(dialect, extension);
    if (next == dialect_)
      return;
    dialect_ = next;
    if (document())
      rehighlight();
  }

  void setCommandMode(quesail::DatabaseKind kind) {
    if (commandKind_ == kind) return;
    commandKind_ = kind;
    rehighlight();
  }

protected:
  void highlightBlock(const QString &line) override {
    auto kind = commandKind_;
    auto dialect = dialect_;
    int prefix = 0;
    const auto previous = previousBlockState();
    SqlHighlightState state;
    if (previous == 1) state.commentDepth = 1;
    else if (previous == 2 || previous == 3) {
      if (const auto *last = dynamic_cast<const SqlLexicalBlock *>(currentBlock().previous().userData()))
        state = last->continuation;
    }
    const auto ed = quesail::activeThemeSpec().editor;
    if (log_) {
      const auto *info = dynamic_cast<const SqlLogBlock *>(currentBlockUserData());
      if (!info) {
        setCurrentBlockState(0);
        return;
      }
      if (info->queryFailure) {
        const QColor red(ed.errorText);
        const QString translatedHeading = quesail::trText(QStringLiteral("执行失败："));
        const QString sourceHeading = QStringLiteral("执行失败：");
        const QString serverPrefix = QStringLiteral("ERROR:");
        const auto text = QStringView(line);
        int marker = info->prefixLength;
        if (info->first) {
          if (!translatedHeading.isEmpty() && text.mid(marker).startsWith(translatedHeading))
            marker += translatedHeading.size();
          else if (text.mid(marker).startsWith(sourceHeading))
            marker += sourceHeading.size();
          if (marker > info->prefixLength)
            setFormat(info->prefixLength, marker - info->prefixLength, red);
        }
        while (marker < text.size() && text.at(marker).isSpace()) ++marker;
        if (text.mid(marker).startsWith(serverPrefix, Qt::CaseInsensitive))
          setFormat(marker, serverPrefix.size(), red);
        setCurrentBlockState(0);
        return;
      }
      if (info->color.isValid()) {
        setFormat(0, line.size(), info->color);
        setCurrentBlockState(0);
        return;
      }
      kind = info->kind;
      dialect = displayScriptDialect(kind);
      prefix = info->prefixLength;
      if (prefix) setFormat(0, prefix, QColor(ed.prefixColumn));
      if (info->first) state = {};
    }
    const auto text = prefix ? line.mid(prefix) : line;
    if (quesail::isGraphDatabase(kind)) {
      static const QRegularExpression parts(
          R"re((//.*)|('(?:[^'\\]|\\.)*'|"(?:[^"\\]|\\.)*"|`(?:[^`]|``)*`)|(\$[\p{L}\p{N}_]+)|(\b(?:MATCH|OPTIONAL|WHERE|RETURN|UNWIND|WITH|CALL|YIELD|CREATE|MERGE|SET|REMOVE|DETACH|DELETE|ORDER\s+BY|LIMIT|SKIP|USE|GO|FETCH|LOOKUP|INSERT|UPSERT|TAG|EDGE|SPACE|DESCRIBE|ASC|DESC|UNION|AS|DISTINCT|SHOW|ON|NOT|AND|OR|IN|IS|NULL|TRUE|FALSE)\b))re",
          QRegularExpression::CaseInsensitiveOption);
      auto matches = parts.globalMatch(text);
      while (matches.hasNext()) {
        const auto part = matches.next();
        const auto color = part.capturedStart(1) >= 0 ? ed.comment
                           : part.capturedStart(2) >= 0 ? ed.stringLiteral
                           : part.capturedStart(3) >= 0 ? ed.quotedIdentifier
                                                        : ed.keyword;
        setFormat(prefix+part.capturedStart(),part.capturedLength(),QColor(color));
      }
      setCurrentBlockState(0);
      return;
    }
    const auto jsonCommandDatabase = [](quesail::DatabaseKind k) {
      using K = quesail::DatabaseKind;
      return quesail::isMongoFamily(k) || quesail::supportsSearchIndexManagement(k) ||
             quesail::isEtcd(k) || quesail::supportsVectorService(k) ||
             k == K::DynamoDb || k == K::ZooKeeper || k == K::Kafka ||
             k == K::Pulsar || k == K::RocketMq || k == K::RabbitMq ||
             k == K::Nacos || k == K::Consul ||
             (quesail::isHttpMetadataService(k) && !quesail::usesRemoteSqliteDialect(k) &&
              k != K::InfluxDb && k != K::InfluxDb3 &&
              k != K::VictoriaMetrics && k != K::Salesforce);
    };
    if (jsonCommandDatabase(kind)) {
      static const QRegularExpression punctuation(R"re([\{\}\[\]:,])re");
      for (auto it = punctuation.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        setFormat(prefix + m.capturedStart(), m.capturedLength(), QColor(ed.operatorSymbol));
      }
      static const QRegularExpression numbers(R"re(-?\b\d+(?:\.\d+)?(?:[eE][+-]?\d+)?\b)re");
      for (auto it = numbers.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        setFormat(prefix + m.capturedStart(), m.capturedLength(), QColor(ed.variableName));
      }
      static const QRegularExpression literals(R"re(\b(?:true|false|null)\b)re");
      for (auto it = literals.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        setFormat(prefix + m.capturedStart(), m.capturedLength(), QColor(ed.identifierSchema));
      }
      static const QRegularExpression strings(R"re("(?:[^"\\]|\\.)*")re");
      auto matches = strings.globalMatch(text);
      while (matches.hasNext()) {
        const auto match = matches.next();
        const bool key = text.mid(match.capturedEnd()).trimmed().startsWith(':');
        setFormat(prefix + match.capturedStart(), match.capturedLength(),
                  QColor(key ? ed.keyword : ed.stringLiteral));
      }
      setCurrentBlockState(0);
      return;
    }
    if (quesail::isRedisFamily(kind)) {
      int first = 0;
      while (first < text.size() && text.at(first).isSpace()) ++first;
      int end = first;
      while (end < text.size() && !text.at(end).isSpace()) ++end;
      if (first < end) {
        if (text.at(first) == '#') setFormat(prefix + first, text.size() - first, QColor(ed.comment));
        else setFormat(prefix + first, end - first, QColor(ed.keyword));
      }
      setCurrentBlockState(0);
      return;
    }
    const auto next = highlightSqlBlock(text, dialect, state,
        [this, prefix](int start, int length, const QColor &color) { setFormat(prefix + start, length, color); });
    auto *data = dynamic_cast<SqlLexicalBlock *>(currentBlockUserData());
    if (next.commentDepth <= 1 && next.opener.isEmpty()) {
      if (data) data->continuation = {};
      setCurrentBlockState(int(next.commentDepth));
      return;
    }
    if (!data && !currentBlockUserData()) {
      data = new SqlLexicalBlock;
      setCurrentBlockUserData(data);
    }
    if (!data) {
      setCurrentBlockState(next.commentDepth ? 1 : 0);
      return;
    }
    // Qt only propagates rehighlighting when the integer state changes.
    // Alternate the marker on a changed tag/depth without interning tags.
    int marker = currentBlockState();
    if (marker != 2 && marker != 3) marker = 2;
    else if (!(next == data->continuation)) marker = marker == 2 ? 3 : 2;
    data->continuation = next;
    setCurrentBlockState(marker);
  }

private:
  bool log_;
  quesail::sql::Dialect dialect_ = quesail::sql::Dialect::PostgreSQL;
  quesail::DatabaseKind commandKind_ = quesail::DatabaseKind::Unknown;
};
void appendPlainLogText(QTextEdit &view, const QString &text) {
  auto *vertical = view.verticalScrollBar();
  const bool follow = vertical->value() == vertical->maximum();
  QTextCursor cursor(view.document());
  cursor.movePosition(QTextCursor::End);
  cursor.beginEditBlock();
  if (!view.document()->isEmpty()) cursor.insertBlock(QTextBlockFormat{}, QTextCharFormat{});
  cursor.insertText(text);
  cursor.endEditBlock();
  if (follow) vertical->setValue(vertical->maximum());
}

namespace {
template <typename View>
void appendHighlightedLog(View &view, QString text,
                          quesail::DatabaseKind kind, int prefixLength, const QColor &color,
                          const std::shared_ptr<const QString> &copyText, bool queryFailure = false) {
  auto *document = view.document();
  SqlHighlighter *highlighter = nullptr;
  for (auto *child : document->children())
    if (auto *sqlHighlighter = dynamic_cast<SqlHighlighter *>(child);
        sqlHighlighter && sqlHighlighter->isLog()) {
      highlighter = sqlHighlighter;
      break;
    }
  if (!highlighter)
    highlighter = new SqlHighlighter(document, true);
  text.replace("\r\n", "\n").replace('\r', '\n').replace(QChar::ParagraphSeparator, '\n');
  if constexpr (std::is_same_v<View, QTextEdit>)
    appendPlainLogText(view, text);
  else
    view.appendPlainText(text);
  const int firstLine = document->blockCount() - int(text.count('\n') + 1);
  auto block = document->findBlockByNumber(qMax(0, firstLine));
  for (; block.isValid(); block = block.next()) {
    const bool first = block.blockNumber() == firstLine;
    block.setUserData(new SqlLogBlock(kind, first ? prefixLength : 0, first, color, copyText, queryFailure));
    highlighter->rehighlightBlock(block);
  }
}
}

void appendSqlToLog(QPlainTextEdit &view, const QString &sql,
                    quesail::DatabaseKind kind, const QString &prefix,
                    const std::shared_ptr<const QString> &copyText) {
  appendHighlightedLog(view, prefix + sql, kind, int(prefix.size()), {}, copyText);
}

void appendQueryFailureToLog(QPlainTextEdit &view, const QString &timestamp, const QString &summary) {
  appendHighlightedLog(view, timestamp + summary, quesail::DatabaseKind::Unknown, int(timestamp.size()), {}, {}, true);
}

void appendColoredLogText(QPlainTextEdit &view, const QString &text, const QColor &color,
                          const std::shared_ptr<const QString> &copyText) {
  appendHighlightedLog(view, text, quesail::DatabaseKind::Unknown, 0, color, copyText);
}

void appendSqlToLog(QTextEdit &view, const QString &sql, quesail::DatabaseKind kind,
                    const std::shared_ptr<const QString> &copyText) {
  appendHighlightedLog(view, sql, kind, 0, {}, copyText);
}

void appendColoredLogText(QTextEdit &view, const QString &text, const QColor &color,
                          const std::shared_ptr<const QString> &copyText) {
  appendHighlightedLog(view, text, quesail::DatabaseKind::Unknown, 0, color, copyText);
}

QString logCopyTextAt(const QTextBlock &block) {
  const auto *info = dynamic_cast<const SqlLogBlock *>(block.userData());
  const auto text = info ? info->copyText.lock() : nullptr;
  return text ? *text : QString{};
}

SqlReadOnlyView::SqlReadOnlyView(QWidget* parent)
    : SqlTextView(parent), highlighter_(new SqlHighlighter(document())),
      displayMode_(defaultDisplayMode()),
      autoFormatOnSource_(displayMode_ == DdlDisplayMode::Formatted) {
  setSqlTextStyle(this);
  setReadOnly(true);
}

void SqlReadOnlyView::refreshTheme() {
  if (highlighter_ && highlighter_->document())
    highlighter_->rehighlight();
  refreshGutterTheme();
}
void SqlReadOnlyView::setDialect(quesail::sql::compiler::Dialect dialect) {
  setFoldDialect(dialect, displayDialect(dialect), quesail::sql::compiler::SqlExtension::None);
  if (dialect_ == dialect && extension_ == quesail::sql::compiler::SqlExtension::None)
    return;
  extension_ = quesail::sql::compiler::SqlExtension::None;
  dialect_ = dialect;
  formattedSql_.clear();
  hasFormattedSql_ = false;
  formatting_ = false;
  ++formatContext_;
  highlighter_->setDialect(dialect);
  emit formatAvailabilityChanged();
  if (autoFormatOnSource_ && !sourceSql_.isEmpty() && canFormat())
    formatSql();
}
void SqlReadOnlyView::setDatabaseKind(quesail::DatabaseKind kind) {
  const auto extension = quesail::compilerExtensionFor(kind);
  setFoldDialect(displayDialect(kind), displayScriptDialect(kind), extension,
                 !quesail::isCommandDatabase(kind));
  if (dialect_ == displayDialect(kind) && extension_ == extension) return;
  dialect_ = displayDialect(kind);
  extension_ = extension;
  formattedSql_.clear();
  hasFormattedSql_ = false;
  formatting_ = false;
  highlighter_->setDialect(dialect_, extension_);
  ++formatContext_;
  emit formatAvailabilityChanged();
  if (autoFormatOnSource_ && !sourceSql_.isEmpty() && canFormat())
    formatSql();
}
void SqlReadOnlyView::setSourceSql(const QString &sql) {
  if (sourceSql_ == sql)
    return;
  sourceSql_ = sql;
  formattedSql_.clear();
  hasFormattedSql_ = false;
  formatting_ = false;
  ++formatContext_;
  const auto nextMode = autoFormatOnSource_ ? DdlDisplayMode::Formatted : DdlDisplayMode::Raw;
  const bool modeChanged = (displayMode_ != nextMode);
  displayMode_ = nextMode;
  setPlainText(sourceSql_);
  emit formatAvailabilityChanged();
  if (modeChanged)
    emit displayModeChanged(displayMode_);
  if (autoFormatOnSource_ && canFormat())
    formatSql();
}
SqlEditor::SqlEditor(QWidget *parent, QWidget *completionHost)
    : SqlTextView(parent), highlighter_(new SqlHighlighter(document())),
      completionList_(new SqlCompletionPopup(completionHost ? completionHost : this)) {
  highlighter_->setParent(this);
  setObjectName("sqlEditor");
  setSqlTextStyle(this);
  viewport()->setMouseTracking(true);
  viewport()->installEventFilter(this);
  if (sqlGutter())
    sqlGutter()->installEventFilter(this);
  jsonFoldTimer_.setSingleShot(true);
  connect(&jsonFoldTimer_, &QTimer::timeout, this, &SqlEditor::recomputeJsonFolds);
  connect(this, &QPlainTextEdit::cursorPositionChanged, this, [this] {
    if (isJsonContext() && !updatingJsonVisibility_)
      revealJsonLine(textCursor().block());
  });
  connect(this, &QPlainTextEdit::cursorPositionChanged, this,
          &SqlEditor::scheduleEditorSelections);
  diagnosticCard_ = new quesail::ui::DiagnosticCard(this);
  diagnosticController_ = new SqlDiagnosticController(
      [this] {
        return textSnapshot();
      },
      this);
  connect(diagnosticController_, &SqlDiagnosticController::updated, this,
          [this](const SqlCheckResult &result) {
            unreferencedOutputs_ = result.unreferencedOutputs;
            navigation_ = result.navigation;
            aliasReferences_ = result.aliases;
            localDiagnostics_ = result.diagnostics;
            diagnosticStatus_ = result.status;
            const auto sync = property("metadataSyncState").toString();
            if (!largeDocument_ && !sync.isEmpty())
              diagnosticStatus_ += QStringLiteral(" · ") + quesail::trText(sync);
            refreshDiagnostics();
          });
  connect(this, &QPlainTextEdit::textChanged, this, [this] { setLiveSafetyMarks({}); });
  completionController_ = new SqlCompletionController(
      [this] {
        return std::pair<QString, int>{document()->characterCount() > sqlSelectionLimit + 1
                                           ? QString{} : textSnapshot(),
                                       textCursor().position()};
      },
      this);
  connect(this, &QPlainTextEdit::cursorPositionChanged, this, [this] {
    if (!largeDocument_)
      completionController_->invalidate();
  });
  // A selection can change just the anchor, leaving both the document
  // revision and the caret unchanged. Tab now belongs to the selection.
  connect(this, &QPlainTextEdit::selectionChanged, this, [this] {
    if (!aliasReferences_.isEmpty()) scheduleEditorSelections();
    if (textCursor().hasSelection())
      dismissCompletion();
  });
  connect(completionController_, &SqlCompletionController::metadataWaitingChanged,
          this, &SqlEditor::setCompletionWaiting);
  connect(completionController_, &SqlCompletionController::cleared, this, [this] {
    completionRevision_ = -1;
    if (completionList_) completionList_->hide();
  });

  // The list is a child of the editor or its container. It can receive clicks without
  // opening a Qt::Popup, which grabs mouse events for the entire window.
  auto *popup = static_cast<SqlCompletionPopup *>(completionList_.data());
  popup->setSqlFont(font());
  auto *model = qobject_cast<QStandardItemModel *>(popup->model());
  popup->hide();
  installEventFilter(this);
  connect(
      completionController_, &SqlCompletionController::ready, this,
      [this, popup, model](const EditorCompletionResult &result) {
        if (!completionList_ || isReadOnly() || !isVisible() || !hasFocus() || textCursor().hasSelection())
          return;
        const QString translatedStatus = quesail::trText(result.status);
        setProperty("sqlCompletionStatus", translatedStatus);
        popup->setStatusText(translatedStatus);
        popup->setSqlFont(font());
        if (result.items.isEmpty()) {
          popup->hide();
          return;
        }
        model->setRowCount(result.items.size());
        const QString docText = textSnapshot();
        const int caretPos = textCursor().position();
        int row = 0;
        for (const auto &item : result.items) {
          auto *name = new QStandardItem(item.label);
          name->setData(item.insertText, CompletionInsertRole);
          name->setData(item.expandSnippet, CompletionExpandSnippetRole);
          name->setData(item.begin, CompletionBeginRole);
          name->setData(item.end, CompletionEndRole);
          name->setData(item.cursor, CompletionCursorRole);
          name->setData(item.selection, CompletionSelectionRole);
          name->setData(item.kind, CompletionKindRole);
          const QString kindLabel = quesail::trText(completionKindDisplayName(item.kind));
          name->setData(kindLabel, CompletionKindLabelRole);
          const QString detailText = quesail::trText(item.detail);
          name->setData(detailText, CompletionDetailRole);
          name->setData(item.comment, CompletionCommentRole);
          QString matchPrefix;
          if (item.begin >= 0 && caretPos > item.begin && caretPos <= docText.size())
            matchPrefix = docText.mid(item.begin, caretPos - item.begin);
          name->setData(matchPrefix, CompletionMatchPrefixRole);

          auto description = kindLabel;
          auto summary = description;
          if (!item.comment.isEmpty()) summary += " · " + item.comment.simplified();
          if (!detailText.isEmpty()) summary += " · " + detailText;
          if (!detailText.isEmpty()) description += " · " + detailText;
          QString tooltip = item.label;
          if (!description.isEmpty()) tooltip += "\n" + description;
          if (!item.comment.isEmpty()) tooltip += "\n" + item.comment;
          auto *detail = new QStandardItem(summary);
          const auto tooltipHtml = "<p style=\"white-space:pre-wrap\">" + tooltip.toHtmlEscaped() + "</p>";
          name->setToolTip(tooltipHtml);
          detail->setToolTip(tooltipHtml);
          detail->setForeground(QColor("#778995"));
          model->setItem(row, 0, name);
          model->setItem(row++, 1, detail);
        }
        completionRevision_ = document()->revision();
        popup->setCurrentIndex(model->index(0, 0));
        popup->scrollToTop();
        diagnosticCard_->hide();
        showCompletionList();
      });
  connect(popup, &QTreeView::clicked, this, [this](const QModelIndex &index) {
    if (!acceptCompletion(index)) dismissCompletion();
  });
  // Typing can scroll the caret into view after the edit event. Hide any
  // previous list while scrolling, but keep the request for the current text.
  connect(verticalScrollBar(), &QScrollBar::valueChanged, popup, &QWidget::hide);
  connect(horizontalScrollBar(), &QScrollBar::valueChanged, popup, &QWidget::hide);
  observeDocument();
  updateMargins();
}
SqlEditor::~SqlEditor() {
  delete completionList_.data();
}

bool SqlEditor::acceptCompletion(const QModelIndex &selected) {
  if (!selected.isValid() || isReadOnly() || textCursor().hasSelection() ||
      document()->revision() != completionRevision_)
    return false;
  // The second column only displays details. Both click and keyboard
  // activation must use replacement data from the first column.
  const auto index = selected.sibling(selected.row(), 0);
  const auto insert = index.data(CompletionInsertRole).toString();
  const auto begin = index.data(CompletionBeginRole).toInt(),
             end = index.data(CompletionEndRole).toInt(),
             offset = index.data(CompletionCursorRole).toInt(),
             selection = index.data(CompletionSelectionRole).toInt();
  if (insert.isEmpty() || begin < 0 || end < begin ||
      end > document()->characterCount() - 1 || offset < 0 ||
      offset > insert.size() || selection < 0 || selection > insert.size() - offset)
    return false;
  auto cursor = textCursor();
  if (index.data(CompletionExpandSnippetRole).toBool()) {
    const int caret = cursor.position();
    const bool includeTerminator = end == caret + 1 && document()->characterAt(caret) == QLatin1Char(';');
    if (begin >= caret || (end != caret && !includeTerminator)) return false;
    cursor.setPosition(begin, QTextCursor::KeepAnchor);
    if (cursor.selectedText() != index.data(Qt::DisplayRole).toString()) return false;
    if (includeTerminator) {
      cursor.setPosition(begin);
      cursor.setPosition(end, QTextCursor::KeepAnchor);
    }
    dismissCompletion();
    setTextCursor(cursor);
    // The return value indicates whether tab stops were installed. A plain
    // snippet has still replaced the selection successfully.
    insertSnippetWithPlaceholders(insert);
    return true;
  }
  cursor.beginEditBlock();
  cursor.setPosition(begin);
  cursor.setPosition(end, QTextCursor::KeepAnchor);
  cursor.insertText(insert);
  cursor.endEditBlock();
  cursor.setPosition(begin + offset);
  cursor.setPosition(begin + offset + selection, QTextCursor::KeepAnchor);
  setTextCursor(cursor);
  dismissCompletion();
  return true;
}

void SqlEditor::dismissCompletion() {
  completionController_->invalidate();
  if (completionList_) completionList_->hide();
}

void SqlEditor::setCompletionWaiting(bool waiting) {
  if (completionLoading_) completionLoading_->hide();
  auto *popup = static_cast<SqlCompletionPopup *>(completionList_.data());
  if (!popup) return;
  const auto message = waiting ? quesail::trText(QStringLiteral("正在加载当前库的对象")) : QString{};
  popup->setLoadingText(message);
  if (!waiting || popup->isVisible() || largeDocument_ || isReadOnly() ||
      !hasFocus() || !isVisible() || textCursor().hasSelection()) return;

  // No candidates yet: never put a fake row in the selectable list. This
  // viewport child cannot steal focus, consume clicks or intercept Tab.
  const auto caret = cursorRect();
  const auto bounds = viewport()->rect().adjusted(2, 2, -2, -2);
  if (!viewport()->rect().intersects(caret) || bounds.width() < 48) return;
  if (!completionLoading_) {
    completionLoading_ = new QLabel(viewport());
    completionLoading_->setObjectName(QStringLiteral("sqlCompletionLoading"));
    completionLoading_->setAttribute(Qt::WA_TransparentForMouseEvents);
    completionLoading_->setFocusPolicy(Qt::NoFocus);
    completionLoading_->setTextFormat(Qt::PlainText);
    connect(verticalScrollBar(), &QScrollBar::valueChanged, completionLoading_, &QWidget::hide);
    connect(horizontalScrollBar(), &QScrollBar::valueChanged, completionLoading_, &QWidget::hide);
  }
  const auto &colors = quesail::activeThemeSpec().colors;
  completionLoading_->setStyleSheet(QStringLiteral(
      "QLabel#sqlCompletionLoading { padding: 4px 8px; border: 1px solid %1; border-radius: 5px;"
      " background: %2; color: %3; font-size: 12px; }")
      .arg(colors.borderSubtle, colors.bgPanelHeader, colors.textSecondary));
  completionLoading_->setText(completionLoading_->fontMetrics().elidedText(message, Qt::ElideRight,
                                                                          bounds.width() - 20));
  const auto size = completionLoading_->sizeHint();
  const int width = qMin(size.width(), bounds.width());
  const int x = qBound(bounds.left(), caret.left(), bounds.right() - width + 1);
  int y = caret.bottom() + 9;
  if (y + size.height() > bounds.bottom() + 1) y = caret.top() - size.height() - 8;
  if (y < bounds.top()) return;
  completionLoading_->setGeometry(x, y, width, size.height());
  completionLoading_->show();
  completionLoading_->raise();
}

void SqlEditor::showCompletionList() {
  auto *popup = static_cast<SqlCompletionPopup *>(completionList_.data());
  if (!popup)
    return;
  auto *host = popup->parentWidget();
  const bool overlay = host != this;
  const QRect viewportBounds(viewport()->mapTo(host, QPoint{}), viewport()->size());
  auto area = viewportBounds;
  if (overlay) {
    area.setTop(host->rect().top());
    area.setBottom(host->rect().bottom());
  }
  area.adjust(1, 1, -1, -1);
  const auto caret = cursorRect().translated(viewportBounds.topLeft());
  const int gap = overlay ? 4 : qMax(24, fontMetrics().height() + 12);
  const int below = qMax(0, area.bottom() - caret.bottom() - gap);
  const int above = qMax(0, caret.top() - gap - area.top());
  const int fullDesired = popup->preferredHeight(10000);
  const bool showBelow = below >= fullDesired || below >= above;
  bool useFooter = true;
  const int height = popup->preferredHeight(showBelow ? below : above, &useFooter);
  // With zero document margin Qt can place the scrolled caret just beyond
  // the horizontal viewport edge. Anchor the popup inside the viewport.
  const auto caretBounds = viewportBounds.adjusted(-2, 0, 2, 0);
  const int minHeight = qMax(28, popup->sizeHintForRow(0)) + 10;
  // An overlay can outlive the usable editor area when a splitter is
  // collapsed. Do not cover sibling panes with an orphaned suggestion list.
  if (viewportBounds.height() < caret.height() || viewportBounds.width() <= 0 ||
      !caretBounds.intersects(caret) || height < minHeight) {
    popup->hide();
    return;
  }
  popup->setShowFooter(useFooter);
  const int width = popup->preferredWidth(area.width());
  const int x = qBound(area.left(), caret.left(), area.right() - width + 1);
  const int y = showBelow ? caret.bottom() + gap + 1 : caret.top() - gap - height;
  popup->setGeometry(x, y, width, height);
  popup->show();
  popup->raise();
}

void SqlEditor::resizeEvent(QResizeEvent *event) {
  SqlTextView::resizeEvent(event);
  if (completionList_ && completionList_->isVisible()) showCompletionList();
  if (completionLoading_ && completionLoading_->isVisible()) setCompletionWaiting(true);
}

QColor SqlEditor::paintLineMarker(QPainter &painter, const QTextBlock &block, int top) {
  const auto ed = quesail::activeThemeSpec().editor;
  bool problem = false, note = false, safety = false;
  for (const auto &mark : diagnostics_)
    if (mark.end > block.position() && mark.begin < block.position() + block.length()) {
      problem |= mark.error || mark.metadata;
      note |= !mark.error && !mark.metadata;
      safety |= mark.safety;
    }
  const auto center = top + fontMetrics().height() / 2.0;
  if (problem || note) {
    const QColor color(problem ? ed.gutterErrorMarker : ed.gutterWarningMarker);
    painter.setPen(color);
    painter.setBrush(color);
    if (safety && !problem) {
      const QPointF triangle[] = {{6, center - 4}, {2, center + 3}, {10, center + 3}};
      painter.drawConvexPolygon(triangle, 3);
    } else {
      painter.drawEllipse(QPointF(6, center), 2.5, 2.5);
    }
  }
  if (debugGutter_) {
    const auto marker = debugBreakpoints_.constFind(block.blockNumber() + 1);
    if (marker != debugBreakpoints_.cend()) {
      painter.setPen(QPen(QColor(ed.gutterBreakpoint), 1.8));
      painter.setBrush(marker.value().first ? QBrush(QColor(ed.gutterBreakpoint)) : QBrush(Qt::NoBrush));
      painter.drawEllipse(QPointF(17, center), 5, 5);
    }
    if (block.blockNumber() + 1 == debugLine_) {
      painter.setBrush(QColor(ed.gutterBookmark));
      painter.setPen(Qt::NoPen);
      const QPointF arrow[]{{25, double(top + 3)}, {31, center},
                           {25, double(top + fontMetrics().height() - 3)}};
      painter.drawPolygon(arrow, 3);
    }
    return QColor(ed.gutterMarker);
  }
  if (isJsonContext() && sqlGutter()) {
    const int line = block.blockNumber();
    if (jsonCollapsedEnds_.contains(line) || jsonFolds_.contains(line)) {
      const int foldColW = 15;
      const qreal trim = sqlGutter()->width() - foldColW;
      const qreal x = trim + foldColW / 2.0;
      const qreal y = top + fontMetrics().height() / 2.0;
      const QPointF collapsed[]{{x - 2, y - 4}, {x - 2, y + 4}, {x + 3, y}};
      const QPointF expanded[]{{x - 4, y - 2}, {x + 4, y - 2}, {x, y + 3}};
      painter.save();
      painter.setPen(Qt::NoPen);
      painter.setBrush(QColor(ed.foldBadgeFg));
      painter.drawPolygon(jsonCollapsedEnds_.contains(line) ? collapsed : expanded, 3);
      painter.restore();
    }
  }
  return QColor(problem ? ed.gutterErrorMarker : note ? ed.warningUnderline : ed.gutterMarker);
}

void SqlEditor::markerClicked(const QTextBlock &block, Qt::KeyboardModifiers modifiers) {
  if (debugGutter_)
    emit debugBreakpointRequested(block.blockNumber() + 1, modifiers.testFlag(Qt::ShiftModifier));
}

QString SqlEditor::markerTooltip(const QTextBlock &block) const {
  const auto marker = debugBreakpoints_.constFind(block.blockNumber() + 1);
  if (marker == debugBreakpoints_.cend())
    return {};
  const QString state = marker.value().first ? quesail::trText(QStringLiteral("已启用断点"))
                                             : quesail::trText(QStringLiteral("已禁用断点"));
  return marker.value().second.isEmpty() ? state : QStringLiteral("%1\n%2").arg(state, marker.value().second);
}

void SqlEditor::paintEvent(QPaintEvent *event) {
  if (largeDocument_)
    highlightVisibleSql();
  SqlTextView::paintEvent(event);
  const auto ed = quesail::activeThemeSpec().editor;
  if(debugLine_>0 && !debugError_.isEmpty()){
    auto block=document()->findBlockByNumber(debugLine_-1);
    if(block.isValid()){QPainter hint(viewport());const auto rect=blockBoundingGeometry(block).translated(contentOffset());hint.fillRect(QRectF(0,rect.bottom(),viewport()->width(),fontMetrics().height()+4),QColor(ed.errorBg));hint.setPen(QColor(ed.errorText));hint.drawText(QPointF(8,rect.bottom()+fontMetrics().ascent()+2),debugError_.left(150));}
  }
  if (!multiCursors_.isEmpty()) {
    QPainter caretPainter(viewport());
    caretPainter.setPen(QPen(QColor(ed.foreground), 1.8));
    for (const QTextCursor &mc : multiCursors_) {
      const QRect cr = cursorRect(mc);
      if (cr.bottom() >= 0 && cr.top() <= viewport()->height())
        caretPainter.drawLine(cr.left(), cr.top() + 1, cr.left(), cr.bottom() - 1);
    }
  }
  if (diagnostics_.isEmpty())
    return;
  QPainter painter(viewport());
  painter.setClipRect(event->rect());
  painter.setRenderHint(QPainter::Antialiasing);
  for (auto block = firstVisibleBlock(); block.isValid();
       block = nextVisibleBlock(block)) {
    const auto geometry =
        blockBoundingGeometry(block).translated(contentOffset());
    if (geometry.top() > viewport()->height())
      break;
    if (!block.isVisible() || geometry.bottom() < 0 || !block.layout())
      continue;
    for (const auto &mark : diagnostics_) {
      if (mark.end <= block.position() ||
          mark.begin >= block.position() + block.length())
        continue;
      const bool severe = mark.error || mark.metadata;
      const bool thinWave = severe || mark.warning;
      QPen underline(QColor(severe ? ed.errorUnderline : ed.warningUnderline),
                     thinWave ? 1.3 : 2.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
      if (!severe)
        underline.setDashPattern({2.0, 0.8});
      painter.setPen(underline);
      for (int i = 0; i < block.layout()->lineCount(); ++i) {
        const auto line = block.layout()->lineAt(i);
        const int begin = qMax(mark.begin - block.position(), line.textStart());
        const int end = qMin(mark.end - block.position(),
                             line.textStart() + line.textLength());
        if (end <= begin)
          continue;
        const auto a = geometry.left() + line.cursorToX(begin),
                   b = geometry.left() + line.cursorToX(end);
        const auto left = qMax<qreal>(-3, qMin(a, b)),
                   right = qMin<qreal>(viewport()->width() + 3, qMax(a, b));
        if (right <= left)
          continue;
        const auto offset = thinWave ? qMin(line.height() - 1.7, line.ascent() + 3.4)
                                     : qMin(line.height() - 2.3, line.ascent() + 2.3);
        const auto y = geometry.top() + line.y() + offset;
        QPainterPath wave;
        wave.moveTo(left, y);
        int direction = 1;
        for (qreal x = left; x < right; x += 4) {
          const auto next = qMin(x + 4, right);
          wave.quadTo((x + next) / 2, y + direction * (thinWave ? 2.0 : 3.0), next, y);
          direction = -direction;
        }
        painter.drawPath(wave);
      }
    }
  }
}
void SqlEditor::setEmacsKeybindingsEnabled(bool enabled) {
  emacsKeybindings_ = enabled;
}

bool SqlEditor::emacsKeybindingsEnabled() const {
  return emacsKeybindings_;
}

// The completion worker may still be busy when Space arrives. Check the
// current token synchronously, without accepting or waiting for a candidate.
static bool uppercaseKeywordAndInsertSpace(QTextCursor cursor, quesail::sql::Dialect dialect) {
  if (cursor.hasSelection() || cursor.position() > 65536 || cursor.block().length() > 65536 ||
      cursor.positionInBlock() < 2 || !cursor.block().layout()->preeditAreaText().isEmpty())
    return false;
  const auto identifierPart = [](QChar c) {
    return c.isLetterOrNumber() || c.isMark() || c.isSurrogate() || c == '_' || c == '$' || c == '#';
  };
  const auto line = cursor.block().text();
  const int end = cursor.positionInBlock();
  if (end < line.size() && identifierPart(line.at(end))) return false;
  int start = end;
  while (start && end - start < 16 && line.at(start - 1).unicode() < 128 && line.at(start - 1).isLetter()) --start;
  if (end - start < 2 || (start && identifierPart(line.at(start - 1)))) return false;
  const auto original = line.mid(start, end - start);
  const auto upper = original.toUpper();
  // Avoid built-in functions and type names, which can also be identifiers.
  static const QSet<QString> keywords{
      "SELECT","DISTINCT","FROM","WHERE","GROUP","BY","HAVING","ORDER","ASC","DESC",
      "JOIN","INNER","LEFT","RIGHT","OUTER","FULL","CROSS","ON","AS","UNION","ALL","WITH",
      "IS","NOT","NULL","AND","OR","IN","LIKE","BETWEEN","EXISTS","CASE","WHEN","THEN","ELSE","END",
      "INSERT","INTO","VALUES","UPDATE","SET","DELETE","CREATE","ALTER","DROP","TABLE","VIEW",
      "PRIMARY","KEY","FOREIGN","REFERENCES","DEFAULT","CONSTRAINT","UNIQUE","CHECK","INDEX"};
  if (original == upper || !keywords.contains(upper)) return false;

  // A line alone cannot distinguish a keyword from a multiline literal.
  auto prefix = cursor;
  prefix.setPosition(0, QTextCursor::KeepAnchor);
  const auto bytes = prefix.selectedText().replace(QChar::ParagraphSeparator, '\n').toUtf8();
  const std::string_view sql(bytes.constData(), std::size_t(bytes.size()));
  const auto lexed = quesail::sql::lex(sql, dialect);
  if (!lexed.diagnostics.empty() || lexed.tokens.empty()) return false;
  const auto &word = lexed.tokens.back();
  if (word.kind != quesail::sql::TokenKind::Word || word.end != sql.size() ||
      word.end - word.begin != std::size_t(original.size())) return false;
  for (auto it = lexed.tokens.rbegin() + 1; it != lexed.tokens.rend(); ++it) {
    if (it->kind == quesail::sql::TokenKind::Comment) continue;
    const auto previous = sql.substr(it->begin, it->end - it->begin);
    if (previous == "." || previous == ":" || previous == "@" || previous == "#" ||
        (previous.size() == 2 && QString::fromLatin1(previous.data(), 2).compare("AS", Qt::CaseInsensitive) == 0))
      return false;
    break;
  }
  cursor.beginEditBlock();
  cursor.setPosition(cursor.position() - original.size(), QTextCursor::KeepAnchor);
  cursor.insertText(upper + ' ');
  cursor.endEditBlock();
  return true;
}

void SqlEditor::keyPressEvent(QKeyEvent *event) {
  if (emacsKeybindings_) {
    if (handleCompletionKey(event))
      return;
    if (handleEmacsKey(event))
      return;
  }
  if (event->matches(QKeySequence::Find)) {
    showFind();
    return;
  }
  if (event->matches(QKeySequence::Replace)) {
    showFind(true);
    return;
  }
  if (event->matches(QKeySequence::FindNext)) {
    findNext();
    return;
  }
  if (event->matches(QKeySequence::FindPrevious)) {
    findNext(true);
    return;
  }
  if (event->key() == Qt::Key_F12 && event->modifiers() == Qt::NoModifier) {
    if (triggerDefinitionJump()) {
      event->accept();
      return;
    }
  }
  if (event->key() == Qt::Key_0 &&
      event->modifiers().testFlag(Qt::ControlModifier) &&
      !event->modifiers().testFlag(Qt::AltModifier)) {
    resetFontZoom();
    event->accept();
    return;
  }
  if (!event->modifiers().testFlag(Qt::ControlModifier) &&
      !event->modifiers().testFlag(Qt::MetaModifier) &&
      !event->modifiers().testFlag(Qt::AltModifier)) {
    if (event->key() == Qt::Key_Home) {
      moveCursorSmartHome(event->modifiers().testFlag(Qt::ShiftModifier));
      event->accept();
      return;
    }
    if (event->key() == Qt::Key_End) {
      auto cursor = textCursor();
      cursor.movePosition(QTextCursor::EndOfBlock,
                          event->modifiers().testFlag(Qt::ShiftModifier)
                              ? QTextCursor::KeepAnchor
                              : QTextCursor::MoveAnchor);
      setTextCursor(cursor);
      event->accept();
      return;
    }
  }
  if (isReadOnly()) {
    QPlainTextEdit::keyPressEvent(event);
    return;
  }
  if (!emacsKeybindings_ &&
      event->key() == Qt::Key_D &&
      event->modifiers() == Qt::ControlModifier) {
    if (selectNextOccurrence()) {
      event->accept();
      return;
    }
  }
  if (event->key() == Qt::Key_F6 && event->modifiers() == Qt::ShiftModifier) {
    if (renameSqlAliasAtCursor()) {
      event->accept();
      return;
    }
  }
  if (isManualCompletionShortcut(event)) {
    showCompletion();
    event->accept();
    return;
  }
  if (event->key() == Qt::Key_Escape) {
    if (!multiCursors_.isEmpty())
      clearMultiCursors();
    clearSnippetStops();
    dismissCompletion();
    event->accept();
    return;
  }
  if (!multiCursors_.isEmpty() && handleMultiCursorKey(event))
    return;
  if (handleCompletionKey(event))
    return;
  if (event->key() == Qt::Key_Backtab ||
      (event->key() == Qt::Key_Tab &&
       event->modifiers().testFlag(Qt::ShiftModifier))) {
    indentLines(true);
    return;
  }
  if (event->key() == Qt::Key_Tab) {
    if (advanceSnippetTabStop())
      return;
    if (textCursor().hasSelection())
      indentLines();
    else
      insertPlainText("    ");
    return;
  }
  if (uppercaseKeywordsOnSpace_ && event->key() == Qt::Key_Space && event->text() == " " &&
      event->modifiers() == Qt::NoModifier && !largeDocument_ && !overwriteMode() &&
      !quesail::isCommandDatabase(diagnosticKind_) &&
      uppercaseKeywordAndInsertSpace(textCursor(), displayDialect(highlightDialect_, extension_))) {
    event->accept();
    requestCompletionForText(event->text());
    return;
  }
  const bool completionWasVisible = completionVisible();
  QPlainTextEdit::keyPressEvent(event);
  if (event->key() == Qt::Key_Backspace &&
      !(event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
    if (completionWasVisible && textCursor().positionInBlock() > 0)
      requestCompletionForText(QString(document()->characterAt(textCursor().position() - 1)));
    return;
  }
  if (!(event->modifiers() &
        (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)))
    requestCompletionForText(event->text());
}

bool SqlEditor::completionVisible() const {
  return completionList_ && completionList_->isVisible();
}

bool SqlEditor::handleCompletionKey(QKeyEvent *event) {
  const auto modifiers = Qt::ControlModifier | Qt::AltModifier |
                         Qt::MetaModifier | Qt::ShiftModifier;
  const auto maskedModifiers = event->modifiers() & modifiers;
  const bool emacsPopupNav = emacsKeybindings_ &&
      ((maskedModifiers == Qt::ControlModifier)
#ifdef Q_OS_MACOS
       || (maskedModifiers == Qt::MetaModifier)
#endif
      ) &&
      (event->key() == Qt::Key_N || event->key() == Qt::Key_P);
  if (isReadOnly() || !completionVisible() ||
      (maskedModifiers && !emacsPopupNav))
    return false;
  const auto key = event->key();
  if (key == Qt::Key_Space) {
    dismissCompletion();
    return false;
  }
  if (shouldAcceptCompletionOnKey(key, maskedModifiers, completionAcceptOnEnter_)) {
    if (!acceptCompletion(completionList_->currentIndex())) {
      dismissCompletion();
      return false; // Let the editor handle Tab or Enter normally.
    }
  } else if (key == Qt::Key_Down || key == Qt::Key_Up ||
             key == Qt::Key_PageDown || key == Qt::Key_PageUp ||
             emacsPopupNav) {
    const int step = key == Qt::Key_PageDown || key == Qt::Key_PageUp ? 7 : 1;
    const int direction = (key == Qt::Key_Down || key == Qt::Key_PageDown ||
                           (emacsPopupNav && key == Qt::Key_N)) ? 1 : -1;
    const auto *model = completionList_->model();
    const int row = qBound(0, completionList_->currentIndex().row() + direction * step,
                           model->rowCount() - 1);
    const auto selected = model->index(row, 0);
    completionList_->setCurrentIndex(selected);
    completionList_->scrollTo(selected);
  } else {
    return false;
  }
  event->accept();
  return true;
}

bool SqlEditor::shouldAcceptCompletionOnKey(int key, Qt::KeyboardModifiers modifiers,
                                            bool acceptOnEnter) {
  const auto masked = modifiers & (Qt::ControlModifier | Qt::AltModifier |
                                   Qt::MetaModifier | Qt::ShiftModifier);
  if (masked != Qt::NoModifier)
    return false;
  if (key == Qt::Key_Tab)
    return true;
  if (acceptOnEnter && (key == Qt::Key_Return || key == Qt::Key_Enter))
    return true;
  return false;
}

bool SqlEditor::handleEmacsKey(QKeyEvent *event) {
  if (!emacsKeybindings_)
    return false;
  const auto modifiers = event->modifiers() &
      (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier | Qt::ShiftModifier);
  const bool emacsCtrl = (modifiers == Qt::ControlModifier)
#ifdef Q_OS_MACOS
      || (modifiers == Qt::MetaModifier)
#endif
      ;
  if (!emacsCtrl)
    return false;

  switch (event->key()) {
  case Qt::Key_A:
    moveCursor(QTextCursor::StartOfLine);
    break;
  case Qt::Key_E:
    moveCursor(QTextCursor::EndOfLine);
    break;
  case Qt::Key_B:
    moveCursor(QTextCursor::Left);
    break;
  case Qt::Key_F:
    moveCursor(QTextCursor::Right);
    break;
  case Qt::Key_P:
    moveCursor(QTextCursor::Up);
    break;
  case Qt::Key_N:
    moveCursor(QTextCursor::Down);
    break;
  case Qt::Key_D:
    if (!isReadOnly()) {
      auto cursor = textCursor();
      cursor.deleteChar();
      setTextCursor(cursor);
    }
    break;
  case Qt::Key_K:
    if (!isReadOnly()) {
      auto cursor = textCursor();
      if (cursor.hasSelection())
        cursor.clearSelection();
      if (cursor.atBlockEnd()) {
        if (!cursor.atEnd())
          cursor.deleteChar();
      } else {
        cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        cursor.removeSelectedText();
      }
      setTextCursor(cursor);
    }
    break;
  default:
    return false;
  }
  event->accept();
  return true;
}

void SqlEditor::inputMethodEvent(QInputMethodEvent *event) {
  const auto committed = event->commitString();
  QPlainTextEdit::inputMethodEvent(event);
  requestCompletionForText(committed);
}

bool SqlEditor::shouldAutoTriggerCompletionOnSpace(const QString &inserted,
                                                   const QString &blockText,
                                                   int columnInBlock) {
  if (inserted != QLatin1String(" ") || columnInBlock < 2 || columnInBlock > blockText.size())
    return false;
  const int end = columnInBlock - 1;
  if (blockText.at(end - 1).isSpace())
    return false;
  int start = end;
  while (start > 0) {
    const QChar ch = blockText.at(start - 1);
    if (ch.isLetterOrNumber() || ch == QLatin1Char('_'))
      --start;
    else
      break;
  }
  const int tokenLen = end - start;
  if (tokenLen == 1 && blockText.at(start).isLetter())
    return false;
  return true;
}

void SqlEditor::requestCompletionForText(const QString &inserted) {
  if (largeDocument_ || !completionEnabled_ || isReadOnly() || inserted.isEmpty() ||
      document()->characterCount() > sqlSelectionLimit + 1)
    return;
  const auto caret = textCursor();
  const auto offset = caret.positionInBlock();
  if (!completionPrefixOnly_) {
    // Offer just the field expansion on alias.*. Keep bare stars,
    // multiplication and COUNT(*) out of the automatic popup.
    if (inserted == "*" && offset >= 2 &&
        document()->characterAt(caret.position() - 2) == QLatin1Char('.')) {
      completionController_->request(SqlCompletionController::Activation::ProjectionStar);
      return;
    }
    const bool namedArgument = inserted == ">" && offset >= 2 &&
        document()->characterAt(caret.position() - 2) == QLatin1Char('=');
    if (inserted == "(" || inserted == "," || namedArgument) {
      completionController_->request(SqlCompletionController::Activation::ColumnList);
      return;
    }
    if (quesail::supportsSearchIndexManagement(diagnosticKind_) || quesail::isMongoFamily(diagnosticKind_)) {
      if (inserted == "\"" || (completionList_ && completionList_->isVisible())) {
        completionController_->request();
        return;
      }
      if (!inserted.isEmpty() && inserted.back().isLetterOrNumber()) {
        const auto pos = caret.position();
        if (pos >= 2 && document()->characterAt(pos - 2) == QLatin1Char('"')) {
          completionController_->request();
          return;
        }
      }
    }
    if (inserted == "." || inserted == "%" || inserted == "{" || inserted == ":" ||
        (inserted == " " && shouldAutoTriggerCompletionOnSpace(inserted, caret.block().text(), offset))) {
      completionController_->request();
      return;
    }
  }
  // Only count code points already to the left of the caret. WordUnderCursor
  // includes a prefilled suffix and may scan the entire line for a short prefix.
  int pos = caret.position();
  const int begin = pos - offset;
  for (int count = 0; count < completionPrefix_; ++count) {
    if (pos <= begin) return;
    const auto ch = document()->characterAt(--pos);
    if (ch.isLowSurrogate() && pos > begin) {
      const auto high = document()->characterAt(--pos);
      if (!high.isHighSurrogate() || !QChar::isLetterOrNumber(QChar::surrogateToUcs4(high, ch))) return;
    } else if (!ch.isLetterOrNumber() && ch != QLatin1Char('_') &&
               (completionPrefixOnly_ || (ch != '@' && ch != '$' && ch != '#'))) {
      return;
    }
  }
  completionController_->request();
}

bool SqlEditor::eventFilter(QObject *watched, QEvent *event) {
  if (event->type() == QEvent::ShortcutOverride && !isReadOnly() && !largeDocument_) {
    const auto *keyEvent = static_cast<QKeyEvent *>(event);
    if (isManualCompletionShortcut(keyEvent) ||
        (!emacsKeybindings_ && keyEvent->key() == Qt::Key_D &&
         keyEvent->modifiers() == Qt::ControlModifier)) {
      event->accept();
      return true;
    }
  }
  if (watched == viewport() && event->type() == QEvent::MouseButtonPress) {
    const auto *mouseEvent = static_cast<QMouseEvent *>(event);
    if (mouseEvent->button() == Qt::LeftButton && !multiCursors_.isEmpty())
      clearMultiCursors();
  }
  if (watched == sqlGutter() && isJsonContext()) {
    if (event->type() == QEvent::MouseButtonPress) {
      const auto *mouseEvent = static_cast<QMouseEvent *>(event);
      if (mouseEvent->button() == Qt::LeftButton &&
          mouseEvent->pos().x() >= sqlGutter()->width() - 15) {
        const int line = lineAtViewportY(mouseEvent->pos().y()) - 1;
        if (line >= 0 && toggleJsonFoldAtLine(line))
          return true;
      }
    } else if (event->type() == QEvent::ToolTip) {
      const auto *helpEvent = static_cast<QHelpEvent *>(event);
      if (helpEvent->pos().x() >= sqlGutter()->width() - 15) {
        const int line = lineAtViewportY(helpEvent->pos().y()) - 1;
        QString tip;
        const int last = jsonCollapsedEnds_.value(line, -1);
        if (last >= 0)
          tip = quesail::trText(QStringLiteral("展开代码块（已隐藏 %1 行）")).arg(last - line);
        else if (jsonFolds_.contains(line))
          tip = quesail::trText(QStringLiteral("折叠代码块"));
        if (!tip.isEmpty()) {
          QToolTip::showText(helpEvent->globalPos(), tip, sqlGutter());
          return true;
        }
      }
    }
  }
  if (event->type() == QEvent::KeyPress || event->type() == QEvent::Hide ||
      (event->type() == QEvent::FocusOut && !diagnosticCard_->underMouse()))
    diagnosticCard_->hide();
  // QAbstractScrollArea also filters its scrollbars. Their transient
  // Hide events during relayout must not cancel a fresh manual request.
  if (event->type() == QEvent::FocusOut || event->type() == QEvent::WindowDeactivate ||
      (watched == this && (event->type() == QEvent::Hide || event->type() == QEvent::ReadOnlyChange)))
    dismissCompletion();
  return QPlainTextEdit::eventFilter(watched, event);
}

void SqlEditor::contextMenuEvent(QContextMenuEvent *event) {
  dismissCompletion();
  quesail::ui::ContextMenu menu(this);
  menu.setObjectName("sqlEditorContextMenu");
  std::unique_ptr<QMenu> standard(createStandardContextMenu());
  quesail::ui::setTextMenuIcons(*standard);
  menu.addActions(standard->actions());
  addFoldActions(menu, *event);
  if (isJsonContext()) {
    if (!jsonFolds_.isEmpty() || !jsonCollapsed_.isEmpty()) {
      menu.addSeparator();
      const QTextBlock blk = event->reason() == QContextMenuEvent::Mouse
          ? document()->findBlockByNumber(qMax(0, lineAtViewportY(event->pos().y()) - 1))
          : textCursor().block();
      const int foldLine = blk.isValid() ? jsonFoldAtLine(blk.blockNumber()) : -1;
      const bool collapsed = jsonCollapsedEnds_.contains(foldLine);
      quesail::ui::addIconAction(menu,
          collapsed ? quesail::ui::QuickActionIcon::Unfold : quesail::ui::QuickActionIcon::Fold,
          collapsed ? QStringLiteral("展开当前代码块") : QStringLiteral("折叠当前代码块"),
          this, [this, foldLine] {
            if (foldLine >= 0) toggleJsonFoldAtLine(foldLine);
          })->setEnabled(foldLine >= 0);
      quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Fold,
          QStringLiteral("折叠全部代码块"), this, &SqlEditor::foldAllJsonBlocks)
          ->setEnabled(!jsonFolds_.isEmpty());
      quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Unfold,
          QStringLiteral("展开全部代码块"), this, &SqlEditor::unfoldAllJsonBlocks)
          ->setEnabled(!jsonCollapsed_.isEmpty());
    }
    if (!isReadOnly()) {
      menu.addSeparator();
      auto *fmtJsonAct = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Format,
          QStringLiteral("格式化 JSON"), this, [this] { formatJsonSelectionOrDocument(); });
      fmtJsonAct->setObjectName(QStringLiteral("editorFormatJson"));
      auto *minJsonAct = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Edit,
          QStringLiteral("压缩 JSON"), this, [this] { minifyJsonSelectionOrDocument(); });
      minJsonAct->setObjectName(QStringLiteral("editorMinifyJson"));
    }
  }
  const int navPosition = event->reason() == QContextMenuEvent::Mouse
      ? cursorForPosition(event->pos()).position()
      : textCursor().position();
  QString navSchema, navObject, navKind;
  if (!largeDocument_ && resolveNavigationTarget(navPosition, navSchema, navObject, &navKind)) {
    const bool view = navKind == "view" || navKind == "materializedView";
    menu.addSeparator();
    auto *browseData = quesail::ui::addIconAction(
        menu, view ? quesail::ui::QuickActionIcon::Views : quesail::ui::QuickActionIcon::Tables,
        view ? "浏览视图数据" : "浏览表数据", this,
        [this, navSchema, navObject, navKind] {
          emit objectNavigationRequested(navSchema, navObject, false, navKind);
        });
    browseData->setObjectName("editorBrowseTableData");
    auto *inspectStructure = quesail::ui::addIconAction(
        menu, view ? quesail::ui::QuickActionIcon::Views : quesail::ui::QuickActionIcon::EditTable,
        view ? "查看视图定义" : "查看表结构", this,
        [this, navSchema, navObject, navKind] {
          emit objectNavigationRequested(navSchema, navObject, true, navKind);
        });
    inspectStructure->setObjectName("editorInspectTableStructure");
    inspectStructure->setShortcut(QKeySequence(Qt::Key_F12));
    inspectStructure->setShortcutVisibleInContextMenu(true);
    // A jump through a column, alias or synonym is read-only. Import
    // should require the user to name the destination table directly.
    const auto *reference = navigationReference(navPosition);
    if (!view && !navObject.isEmpty() && (!reference || !reference->indirect)) {
      auto *importData = quesail::ui::addIconAction(
          menu, quesail::ui::QuickActionIcon::Import, "导入数据", this,
          [this, navSchema, navObject] {
            emit objectImportRequested(navSchema, navObject);
          });
      importData->setObjectName("editorImportTableData");
    }
  }
  if (!isReadOnly() && !largeDocument_) {
    menu.addSeparator();
    auto *complete = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Outline, "补全 SQL",
                                                this, [this] {
      QTimer::singleShot(0, this, [this] { showCompletion(); });
    });
    complete->setObjectName("editorCompleteSql");
    complete->setShortcut(QKeySequence("Alt+/"));
    complete->setShortcutVisibleInContextMenu(true);
    if (textCursor().hasSelection()) {
      auto *inListMenu = quesail::ui::addIconMenu(menu, quesail::ui::QuickActionIcon::Edit, "转换为 IN 列表");
      auto *inQuoted = quesail::ui::addIconAction(*inListMenu, quesail::ui::QuickActionIcon::Edit,
                                                  "带引号字符串列表", this, [this] {
        convertSelectionToInList(true);
      });
      inQuoted->setObjectName("editorConvertToInListQuoted");
      auto *inAuto = quesail::ui::addIconAction(*inListMenu, quesail::ui::QuickActionIcon::Edit,
                                                "自动识别数值列表", this, [this] {
        convertSelectionToInList(false);
      });
      inAuto->setObjectName("editorConvertToInListAuto");
    }
    const auto aliasProbe = quesail::renameSqlAliasInStatement(
        toPlainText(), textCursor().position(), QStringLiteral("__quesail_alias_probe"),
        displayDialect(highlightDialect_, extension_));
    if (aliasProbe.valid) {
      auto *renameAlias = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Edit,
                                                     "重命名表别名", this, [this] {
        renameSqlAliasAtCursor();
      });
      renameAlias->setObjectName("editorRenameSqlAlias");
      renameAlias->setShortcut(QKeySequence(Qt::SHIFT | Qt::Key_F6));
      renameAlias->setShortcutVisibleInContextMenu(true);
    }
  }
  const bool hasCode = !document()->isEmpty() && !selectedSqlOrAll().trimmed().isEmpty();
  menu.addSeparator();
  auto *copyShot = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Copy, "复制代码截图",
                                              this, &SqlEditor::copyCodeScreenshot);
  copyShot->setObjectName("editorCopyCodeScreenshot");
  copyShot->setEnabled(hasCode);
  auto *saveShot = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Save, "保存代码截图",
                                              this, &SqlEditor::saveCodeScreenshot);
  saveShot->setObjectName("editorSaveCodeScreenshot");
  saveShot->setEnabled(hasCode);
  if (property("aiSelectionAction").toBool() && textCursor().hasSelection()) {
    menu.addSeparator();
    auto *send = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Message, "发送 SQL 选区给 AI",
                                           this, &SqlEditor::aiSelectionRequested);
    send->setObjectName("sendSelectionToAi");
  }
  if (property("querySnippetActions").toBool() && quesail::isMySqlFamily(diagnosticKind_) && !isReadOnly()) {
    menu.addSeparator();
    auto *save = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Save, "将选中 SQL 另存为片段",this,&SqlEditor::saveSnippetRequested);
    save->setObjectName("saveSelectionAsSnippet");
    save->setEnabled(textCursor().hasSelection() && hasBoundedSqlSelection());
    quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Link, "插入片段引用",this,&SqlEditor::insertSnippetRequested)->setObjectName("insertSnippetReference");
  }
  if (conversionEnabled_ || optimizationEnabled_) menu.addSeparator();
  if (conversionEnabled_) {
    auto *action=quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Compare, "SQL 转换");
    action->setObjectName("editorConvertSql");
    connect(action,&QAction::triggered,this,[this]{
      QTimer::singleShot(0,this,[this]{emit conversionRequested();});
    });
  }
  if (optimizationEnabled_) {
    auto *action=quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Settings, "SQL 本地分析 / 优化");
    action->setObjectName("editorOptimizeSql");
    connect(action,&QAction::triggered,this,[this]{
      QTimer::singleShot(0,this,[this]{emit optimizationRequested();});
    });
  }
  if (debugGutter_) {
    menu.addSeparator();
    if (!property("debugWatchUnavailable").toBool())
      quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Add, "添加监视", this, &SqlEditor::debugWatchRequested);
    auto* breakpoint = quesail::ui::addIconAction(menu, quesail::ui::QuickActionIcon::Debug, "切换当前行断点");
    connect(breakpoint, &QAction::triggered, this, [this] {
      emit debugBreakpointRequested(textCursor().blockNumber()+1, false);
    });
  }
  if (debugAssistance_) {
    using Icon = quesail::ui::QuickActionIcon;
    const QStringList labels{"插入调试 SELECT / 输出", "创建调试日志表", "插入日志写入", "分段执行选区"};
    const Icon icons[]{Icon::Debug, Icon::NewTable, Icon::Edit, Icon::Run};
    menu.addSeparator();
    if (splTraceAssistance_ || jdbcTraceAssistance_) {
      quesail::ui::addIconAction(menu, Icon::Debug, splTraceAssistance_ ? "插入 SPL 变量追踪" : "插入变量输出", this,
                                [this] { emit debugAssistRequested(0); });
    } else {
      for (int action = 0; action < labels.size(); ++action)
        quesail::ui::addIconAction(menu, icons[action], labels[action], this,
                                  [this, action] { emit debugAssistRequested(action); });
    }
  }
  menu.execAt(event->globalPos(),this);
  event->accept();
}

void SqlEditor::setHighlightDialect(quesail::sql::compiler::Dialect dialect) {
  if (!largeDocument_)
    setFoldDialect(dialect, displayDialect(dialect, extension_), extension_,
                   !quesail::isCommandDatabase(diagnosticKind_) && !isJsonContext());
  // Switching between extensions of one compiler dialect can change
  // statement, quote and comment boundaries even when the base is stable.
  if (highlightDialect_ == dialect && highlighter_->scriptDialect() == displayDialect(dialect, extension_))
    return;
  highlightDialect_ = dialect;
  highlighter_->setDialect(dialect, extension_);
  highlightInvalidated_ = true;
  if (largeDocument_)
    viewport()->update();
  emit highlightDialectChanged();
}
void SqlEditor::setDatabaseContext(const quesail::ConnectionProfile &profile,
                                   const QString &database, const QString &schema) {
  setDiagnosticContext(profile.driver, quesail::metadataDatabase(profile, database), schema, false,
                       quesail::compilerServerVersions(profile));
}

void SqlEditor::setDiagnosticContext(quesail::DatabaseKind kind,
                                     const QString &database,
                                     const QString &schema,
                                     bool calciteExtensions, quesail::sql::compiler::ServerVersionOptions versions) {
  const auto contextChanged = diagnosticKind_ != kind || diagnosticDatabase_ != database ||
                              diagnosticSchema_ != schema ||
                              serverVersions_.iotdbTable != versions.iotdbTable ||
                              serverVersions_.queryEngine != versions.queryEngine;
  diagnosticKind_ = kind;
  const auto profile = quesail::compilerProfileFor(kind, versions);
  extension_ = profile ? profile->extension : quesail::sql::compiler::SqlExtension::None;
  setHighlightDialect(profile ? profile->dialect : displayDialect(kind));
  highlighter_->setCommandMode(quesail::isCommandDatabase(kind) ? kind : quesail::DatabaseKind::Unknown);
  if (contextChanged) {
    compilerMetadata_.reset();
    navigation_.clear();
    aliasReferences_.clear();
  }
  diagnosticDatabase_ = database;
  diagnosticSchema_ = schema;
  serverVersions_ = versions;
  diagnosticController_->setContext(kind, database, schema, calciteExtensions, versions);
  completionController_->setContext(kind, database, schema, calciteExtensions, versions);
  if (isJsonContext()) {
    setFoldDialect(highlightDialect_, displayDialect(highlightDialect_, extension_), extension_, false);
    scheduleJsonFolds(0);
  } else {
    expandAllJsonFolds();
    jsonFolds_.clear();
    if (sqlGutter())
      sqlGutter()->update();
  }
}
void SqlEditor::setQuerySafetyPolicy(const quesail::QuerySafetyPolicy& policy) {
  setLiveSafetyMarks({});
  diagnosticController_->setQuerySafetyPolicy(policy);
}
void SqlEditor::setLiveSafetyMarks(QVector<SqlEditorDiagnostic> marks) {
  if (liveSafetyMarks_.isEmpty() && marks.isEmpty()) return;
  liveSafetyMarks_ = std::move(marks);
  refreshDiagnostics();
}
void SqlEditor::refreshDiagnostics() {
  bool templates = false;
  if (quesail::isMySqlFamily(diagnosticKind_) && !largeDocument_ &&
      (!localDiagnostics_.isEmpty() || !liveSafetyMarks_.isEmpty() || !unreferencedOutputs_.isEmpty() ||
       !navigation_.isEmpty() || !aliasReferences_.isEmpty())) {
    for (QTextBlock b = document()->begin(); b.isValid(); b = b.next()) {
      if (b.text().contains(QLatin1String("{{"))) {
        templates = true;
        break;
      }
    }
  }
  if (templates || largeDocument_) {
    unreferencedOutputs_.clear();
    navigation_.clear();
    aliasReferences_.clear();
  }
  diagnostics_ = templates ? QVector<SqlEditorDiagnostic>{} : localDiagnostics_;
  for (const auto& mark : liveSafetyMarks_) {
    auto duplicate = std::find_if(diagnostics_.begin(), diagnostics_.end(), [&](const auto& old) {
      return old.safety && old.begin == mark.begin && old.end == mark.end;
    });
    if (duplicate == diagnostics_.end()) diagnostics_.push_back(mark);
    else *duplicate = mark;
  }
  const auto status = templates ? quesail::trText(QStringLiteral("查询片段与模板参数将在执行前展开并检查")) : liveSafetyMarks_.isEmpty() ? diagnosticStatus_ :
      diagnosticStatus_ + QStringLiteral(" · ") + quesail::trText(QStringLiteral("%1 处影响范围较大")).arg(liveSafetyMarks_.size());
  if (diagnosticCard_->isVisible()) {
    QToolTip::hideText();
    diagnosticCard_->hide();
  }
  scheduleEditorSelections();
  sqlGutter()->update();
  emit diagnosticsChanged();
  if (status != lastEmittedDiagnosticStatus_) {
    lastEmittedDiagnosticStatus_ = status;
    setAccessibleDescription(quesail::trText(QStringLiteral("SQL 本地检查：%1")).arg(status));
    emit diagnosticStatusChanged(status);
  }
}
void SqlEditor::scheduleEditorSelections() {
  if (selectionUpdatePending_)
    return;
  selectionUpdatePending_ = true;
  const int delayMs = (largeDocument_ || document()->characterCount() > 65536) ? 40 : 0;
  QTimer::singleShot(delayMs, this, [this] {
    selectionUpdatePending_ = false;
    updateEditorSelections();
  });
}
void SqlEditor::setDiffLineHighlights(QVector<QPair<int, QColor>> highlights) {
  diffLineHighlights_ = std::move(highlights);
  updateEditorSelections();
}

void SqlEditor::refreshTheme() {
  highlightInvalidated_ = true;
  highlightedBlocks_.clear();
  if (!largeDocument_ && highlighter_ && highlighter_->document())
    highlighter_->rehighlight();
  updateEditorSelections();
  refreshGutterTheme();
}
// Only scan a small document when the caret actually touches a block
// keyword. Quoted text, transaction openers and comments are filtered by
// the same token matcher as the fold gutter.
static void highlightSqlBlockPair(const QString &source, QTextCursor caret, quesail::sql::Dialect dialect,
                                  QList<QTextEdit::ExtraSelection> &selections) {
  if (caret.hasSelection()) return;
  auto word = caret;
  word.select(QTextCursor::WordUnderCursor);
  if (word.selectionEnd() - word.selectionStart() > 8) return;
  const auto key = word.selectedText().toUpper();
  if (key != "BEGIN" && key != "END" && key != "IF" && key != "WHILE" && key != "LOOP" &&
      key != "CASE" && key != "REPEAT" && key != "TRY" && key != "CATCH") return;
  const auto bytes = source.toUtf8();
  const std::string_view text(bytes.constData(), std::size_t(bytes.size()));
  const auto at = std::size_t(source.left(caret.position()).toUtf8().size());
  const auto lexed = quesail::sql::lex(text, dialect);
  for (const auto &pair : quesail::sqlBlockPairs(text, dialect, lexed.tokens)) {
    if (!(pair.opening.begin <= at && at <= pair.opening.end) &&
        !(pair.closing.begin <= at && at <= pair.closing.end)) continue;
    for (const auto &token : {pair.opening, pair.closing}) {
      // Paired tokens only contain ASCII keywords and horizontal spaces.
      const int start = quesail::ui::editorLength(text.substr(0, token.begin));
      QTextEdit::ExtraSelection mark;
      mark.cursor = caret;
      mark.cursor.setPosition(start);
      mark.cursor.setPosition(start + int(token.end - token.begin), QTextCursor::KeepAnchor);
      mark.format.setBackground(QColor(quesail::activeThemeSpec().editor.diffHighlightBg));
      selections << mark;
    }
    break;
  }
}

static void highlightAliasReferences(const QVector<SqlAliasReference> &references, QTextCursor caret,
                                     int maximum, const QColor &color,
                                     QList<QTextEdit::ExtraSelection> &selections) {
  if (references.isEmpty()) return;
  const auto start = caret.selectionStart(), end = caret.selectionEnd();
  const auto covers = [=](int left, int right) { return left <= start && end <= right; };
  int declaration = -1, declarationEnd = -1;
  for (const auto &ref : references) {
    if (!covers(ref.declaration, ref.declarationEnd) &&
        !(ref.activate && covers(ref.begin, ref.end))) continue;
    if (declaration >= 0 && declaration != ref.declaration) return;
    declaration = ref.declaration;
    declarationEnd = ref.declarationEnd;
  }
  if (declaration < 0) return;
  const auto mark = [&](int first, int last) {
    if (first < 0 || first >= last || last > maximum) return;
    QTextEdit::ExtraSelection highlight;
    highlight.cursor = caret;
    highlight.cursor.setPosition(first);
    highlight.cursor.setPosition(last, QTextCursor::KeepAnchor);
    highlight.format.setBackground(color);
    selections << highlight;
  };
  mark(declaration, declarationEnd);
  int remaining = 128;
  for (const auto &ref : references) {
    if (ref.declaration != declaration) continue;
    mark(ref.begin, ref.end);
    if (--remaining == 0) break;
  }
}

void SqlEditor::updateEditorSelections() {
  const auto ed = quesail::activeThemeSpec().editor;
  QList<QTextEdit::ExtraSelection> selections;
  QTextEdit::ExtraSelection line;
  line.format.setBackground(QColor(ed.currentLineBg));
  line.format.setProperty(QTextFormat::FullWidthSelection, true);
  line.cursor = textCursor();
  line.cursor.clearSelection();
  selections << line;
  for (const auto &[blockNumber, color] : diffLineHighlights_) {
    const auto block = document()->findBlockByNumber(blockNumber);
    if (!block.isValid() || !color.isValid())
      continue;
    QTextEdit::ExtraSelection diffMark;
    diffMark.cursor = QTextCursor(block);
    diffMark.format.setProperty(QTextFormat::FullWidthSelection, true);
    diffMark.format.setBackground(color);
    selections << diffMark;
  }
  const int maxDocPos = qMax(0, document()->characterCount() - 1);
  // Keep the syntax highlighter's formats intact. A new edit invalidates
  // these ephemeral selections together with the local analysis snapshot.
  if (!largeDocument_) {
    for (const auto &range : unreferencedOutputs_) {
      if (range.begin < 0 || range.end <= range.begin || range.end > maxDocPos) continue;
      QTextEdit::ExtraSelection unused;
      unused.cursor = QTextCursor(document());
      unused.cursor.setPosition(range.begin);
      unused.cursor.setPosition(range.end, QTextCursor::KeepAnchor);
      unused.format.setForeground(QColor(ed.comment));
      selections << unused;
    }
  }
  if (!largeDocument_ && document()->characterCount() <= 65536) {
    if (isJsonContext()) {
      const QPair<int, int> jsonPair = findJsonMatchingBracket(textSnapshot(), textCursor().position());
      if (jsonPair.first >= 0 && jsonPair.second > jsonPair.first &&
          jsonPair.second < document()->characterCount()) {
        const QColor pairBg(ed.pairBg);
        for (const int pos : {jsonPair.first, jsonPair.second}) {
          QTextEdit::ExtraSelection bracket;
          bracket.cursor = QTextCursor(document());
          bracket.cursor.setPosition(pos);
          bracket.cursor.setPosition(pos + 1, QTextCursor::KeepAnchor);
          bracket.format.setBackground(pairBg);
          selections << bracket;
        }
      }
    } else {
      highlightSqlBlockPair(textSnapshot(), textCursor(), displayDialect(highlightDialect_, extension_), selections);
      highlightAliasReferences(aliasReferences_, textCursor(), maxDocPos, QColor(ed.diffHighlightBg), selections);
    }
  }
  for (const auto &diagnostic : diagnostics_) {
    const int b = qBound(0, diagnostic.begin, maxDocPos);
    const int e = qBound(0, diagnostic.end, maxDocPos);
    if (e <= b)
      continue;
    QTextEdit::ExtraSelection mark;
    mark.cursor = QTextCursor(document());
    mark.cursor.setPosition(b);
    mark.cursor.setPosition(e, QTextCursor::KeepAnchor);
    // paintEvent owns these waves so Qt does not draw a second underline.
    if (!diagnostic.error && !diagnostic.metadata && !diagnostic.warning) {
      mark.format.setUnderlineStyle(diagnostic.safety ? QTextCharFormat::WaveUnderline
                                                      : QTextCharFormat::DotLine);
      mark.format.setUnderlineColor(QColor(ed.warningUnderline));
    }
    mark.format.setBackground(QColor(diagnostic.error || diagnostic.metadata ? ed.errorBg : ed.warningBg));
    selections << mark;
  }
  if(debugLine_>0){auto block=document()->findBlockByNumber(debugLine_-1);if(block.isValid()){QTextEdit::ExtraSelection execution;execution.cursor=QTextCursor(block);execution.format.setProperty(QTextFormat::FullWidthSelection,true);execution.format.setBackground(QColor(ed.debugLineBg));selections<<execution;}}
  QString insertHint;
  if (!largeDocument_ && document()->characterCount() <= 65536) {
    if (insertKeywordScanDirty_) {
      bool foundInsert = false;
      for (QTextBlock b = document()->begin(); b.isValid(); b = b.next()) {
        if (b.text().contains(QLatin1String("insert"), Qt::CaseInsensitive)) {
          foundInsert = true;
          break;
        }
      }
      docHasInsertKeyword_ = foundInsert;
      insertKeywordScanDirty_ = false;
    }
    if (docHasInsertKeyword_) {
      const auto match = quesail::findInsertColumnValuePair(
          textSnapshot(), textCursor().position(), displayDialect(highlightDialect_, extension_));
      if (match.valid) {
        const QColor pairBg(ed.pairBg);
        const int docLen = document()->characterCount();
        auto addPairHighlight = [&](int start, int length) {
          if (length <= 0 || start < 0 || start + length >= docLen)
            return;
          QTextEdit::ExtraSelection sel;
          sel.cursor = QTextCursor(document());
          sel.cursor.setPosition(start);
          sel.cursor.setPosition(start + length, QTextCursor::KeepAnchor);
          sel.format.setBackground(pairBg);
          selections << sel;
        };
        addPairHighlight(match.colStart, match.colLength);
        addPairHighlight(match.valStart, match.valLength);
        insertHint = quesail::trText(QString("INSERT 第 %1/%2 列：%3"))
            .arg(match.columnIndex + 1).arg(match.columnCount).arg(match.columnName);
      }
    }
  }
  for (const QTextCursor &mc : multiCursors_) {
    if (!mc.hasSelection())
      continue;
    QTextEdit::ExtraSelection multiSel;
    multiSel.cursor = mc;
    multiSel.format.setBackground(QColor(ed.selectionBg));
    if (QColor(ed.selectionFg).isValid())
      multiSel.format.setForeground(QColor(ed.selectionFg));
    selections << multiSel;
  }
  setExtraSelections(selections);
  if (lastInsertPairHint_ != insertHint) {
    lastInsertPairHint_ = insertHint;
    emit insertPairHintChanged(insertHint);
  }
}

const SqlNavigationReference *SqlEditor::navigationReference(int position) const {
  if (navigation_.isEmpty() || largeDocument_ || !compilerMetadata_ ||
      compilerMetadata_->database != diagnosticDatabase_ || compilerMetadata_->schema != diagnosticSchema_ ||
      !compilerMetadata_->usable()) return nullptr;
  auto it = std::upper_bound(navigation_.cbegin(), navigation_.cend(), position,
                             [](int pos, const auto &link) { return pos < link.begin; });
  if (it == navigation_.cbegin()) return nullptr;
  --it;
  // F12 also works with the insertion point just after the identifier.
  return position <= it->end ? &*it : nullptr;
}

std::optional<quesail::MetadataObject> SqlEditor::metadataObjectAt(
    int position, quesail::ObjectIdentifierAtCursor *unbound) const {
  if (unbound) *unbound = {};
  if (const auto *ref = navigationReference(position)) {
    if (ref->row < 0 || ref->row >= compilerMetadata_->objects.size()) return std::nullopt;
    return compilerMetadata_->objects.at(ref->row);
  }
  // Only the lexical fallback needs the full text and its size limit.
  if (largeDocument_ || document()->characterCount() > 65536) return std::nullopt;
  const bool hana = diagnosticKind_ == quesail::DatabaseKind::SapHana;
  const bool oracle = quesail::usesOracleSql(diagnosticKind_) &&
      highlightDialect_ == quesail::sql::compiler::Dialect::Oracle;
  const bool postgres = quesail::usesPostgresCompatibleSql(diagnosticKind_);
  const bool haveCatalog = compilerMetadata_ && !compilerMetadata_->invalidated;
  if (!haveCatalog && (!unbound || hana)) return std::nullopt;
  auto ident = quesail::findObjectIdentifierAtCursor(
      textSnapshot(), position, displayDialect(highlightDialect_, extension_));
  if (!ident.valid || ident.object.isEmpty()) return std::nullopt;
  // The cursor helper strips delimiters. Fold each component independently
  // just as the binder does, including during the debounce before links arrive.
  const bool exact = hana || oracle || (postgres && highlightDialect_ == quesail::sql::compiler::Dialect::PostgreSQL &&
                              (!haveCatalog || compilerMetadata_->caseSensitive));
  if (exact) {
    const auto canonical = [this](const QString &name, bool quoted) {
      return QString::fromStdString(quesail::sql::compiler::canonicalIdentifier(
          highlightDialect_, name.toStdString(), quoted));
    };
    ident.schema = canonical(ident.schema, ident.schemaQuoted);
    ident.object = canonical(ident.object, ident.objectQuoted);
  }
  // Unknown HANA objects must not be routed to the table designer. Only a
  // unique catalog hit or a bound reference can distinguish a view from a table.
  if (unbound && !hana) *unbound = ident;
  if (!haveCatalog) return std::nullopt;
  if (exact) {
    QStringList owners = compilerMetadata_->searchPath;
    if (!ident.schema.isEmpty()) owners = QStringList{ident.schema};
    else if (hana || oracle) {
      const auto current = diagnosticSchema_.isEmpty() ? owners.value(0) : diagnosticSchema_;
      if (current.isEmpty()) return std::nullopt;
      owners = QStringList{current};
    }
    return quesail::MetadataCatalog::exactCachedRelation(*compilerMetadata_, owners, ident.object);
  }
  std::optional<quesail::MetadataObject> fallback;
  auto bestOwner = compilerMetadata_->searchPath.size();
  for (const auto &obj : compilerMetadata_->objects) {
    if (obj.kind != QLatin1String("table") && obj.kind != QLatin1String("view") &&
        obj.kind != QLatin1String("materializedView"))
      continue;
    if (obj.name.compare(ident.object, Qt::CaseInsensitive) != 0)
      continue;
    if (!ident.schema.isEmpty()) {
      if (obj.schema.compare(ident.schema, Qt::CaseInsensitive) == 0)
        return obj;
      continue;
    }
    if (postgres) {
      // Before the binder publishes links, do not jump to the first
      // homonym in an unrelated namespace just because it was cached.
      const auto owner = compilerMetadata_->searchPath.indexOf(obj.schema);
      if (owner < 0 || owner > bestOwner) continue;
      if (owner == bestOwner && fallback && (fallback->name == ident.object || obj.name != ident.object))
        continue;
      bestOwner = owner;
      fallback = obj;
      continue;
    }
    if (!diagnosticSchema_.isEmpty() &&
        obj.schema.compare(diagnosticSchema_, Qt::CaseInsensitive) == 0)
      return obj;
    if (!fallback)
      fallback = obj;
  }
  return fallback;
}

void SqlEditor::clearSnippetStops() {
  snippetTabStops_.clear();
  snippetExtent_ = QTextCursor();
}

bool SqlEditor::insertSnippetWithPlaceholders(const QString &rawSnippet) {
  if (isReadOnly()) return false;
  // QTextCursor inserts CRLF as a single paragraph separator. Compute all
  // placeholder offsets in the same UTF-16 coordinate system as the document.
  QString normalized = rawSnippet;
  normalized.replace("\r\n", "\n").replace('\r', '\n');
  const auto expansion = quesail::expandSnippetPlaceholders(normalized);
  clearSnippetStops();
  if (expansion.tabStops.isEmpty()) {
    insertPlainText(expansion.text);
    return false;
  }
  auto cursor = textCursor();
  const int basePos = cursor.selectionStart();
  cursor.insertText(expansion.text);
  if (cursor.position() > basePos) {
    snippetExtent_ = cursor;
    snippetExtent_.setPosition(basePos, QTextCursor::KeepAnchor);
    const auto &first = expansion.tabStops.front();
    // A template like ${1:table}$0 consists entirely of its first stop.
    // Replacing the default must still leave the final stop reachable.
    if (first.start == 0 && first.length == expansion.text.size())
      snippetExtent_.setKeepPositionOnInsert(true);
  }
  for (const auto &stop : expansion.tabStops) {
    QTextCursor stopCursor(document());
    stopCursor.setPosition(qBound(0, basePos + stop.start, document()->characterCount() - 1));
    stopCursor.setPosition(qBound(0, basePos + stop.start + stop.length, document()->characterCount() - 1),
                           QTextCursor::KeepAnchor);
    snippetTabStops_.push_back(stopCursor);
  }
  return advanceSnippetTabStop();
}

bool SqlEditor::advanceSnippetTabStop() {
  if (snippetTabStops_.isEmpty())
    return false;
  const QTextCursor next = snippetTabStops_.takeFirst();
  if (snippetTabStops_.isEmpty()) clearSnippetStops();
  setTextCursor(next);
  return true;
}

bool SqlEditor::resolveNavigationTarget(int position, QString &schemaOut, QString &objectOut,
                                        QString *kindOut) const {
  if (kindOut) *kindOut = QStringLiteral("table");
  quesail::ObjectIdentifierAtCursor ident;
  if (const auto obj = metadataObjectAt(position, &ident)) {
    schemaOut = obj->schema.isEmpty() ? diagnosticSchema_ : obj->schema;
    objectOut = obj->name;
    if (kindOut) *kindOut = obj->kind;
    return !objectOut.isEmpty();
  }
  if (!ident.valid || ident.object.isEmpty())
    return false;
  if (ident.schema.isEmpty() && diagnosticSchema_.isEmpty())
    return false;
  schemaOut = ident.schema.isEmpty() ? diagnosticSchema_ : ident.schema;
  objectOut = ident.object;
  return true;
}

bool SqlEditor::triggerDefinitionJump() {
  if (largeDocument_)
    return false;
  QString navSchema, navObject, navKind;
  const auto cursor = textCursor();
  if (cursor.hasSelection()) {
    int start = cursor.selectionStart();
    while (start < cursor.selectionEnd() && document()->characterAt(start).isSpace()) ++start;
    if (start == cursor.selectionEnd()) return false;
    if (!resolveNavigationTarget(start, navSchema, navObject, &navKind)) {
      // A selection can end just before @link. Never retry a rejected
      // Oracle path by treating the selected slice as a local table.
      if (diagnosticKind_ == quesail::DatabaseKind::SapHana || quesail::usesOracleSql(diagnosticKind_) ||
          navigationReference(start)) return false;
      QString raw = cursor.selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n')).trimmed();
      if (!raw.isEmpty() && raw.size() <= 256) {
        const auto stripQuotes = [](QString part) {
          part = part.trimmed();
          if (part.size() >= 2) {
            const QChar f = part.front();
            const QChar b = part.back();
            if ((f == QLatin1Char('"') && b == QLatin1Char('"')) ||
                (f == QLatin1Char('`') && b == QLatin1Char('`')) ||
                (f == QLatin1Char('[') && b == QLatin1Char(']'))) {
              part = part.mid(1, part.size() - 2).trimmed();
            }
          }
          return part;
        };
        const QStringList parts = raw.split(QLatin1Char('.'));
        if (parts.size() == 1 || parts.size() == 2) {
          const QString candSchema = parts.size() == 2 ? stripQuotes(parts.at(0)) : QString{};
          const QString candObject = stripQuotes(parts.back());
          const auto isValidName = [](const QString &s) {
            return !s.isEmpty() && s.size() <= 128 &&
                   std::none_of(s.cbegin(), s.cend(), [](QChar ch) { return ch.isSpace() || ch == QLatin1Char(';'); });
          };
          if ((candSchema.isEmpty() || isValidName(candSchema)) && isValidName(candObject)) {
            navSchema = candSchema.isEmpty() ? diagnosticSchema_ : candSchema;
            navObject = candObject;
          }
        }
      }
    }
  } else {
    resolveNavigationTarget(cursor.position(), navSchema, navObject, &navKind);
  }
  if (navObject.isEmpty())
    return false;
  diagnosticCard_->hide();
  QToolTip::hideText();
  emit objectNavigationRequested(navSchema, navObject, true, navKind);
  return true;
}
QString SqlEditor::diagnosticAtPosition(int position) const {
  QStringList messages;
  for (const auto &mark : diagnostics_)
    if (mark.begin <= position && position < mark.end &&
        !messages.contains(mark.message)) {
      messages << (mark.error      ? quesail::trText(QStringLiteral("SQL 错误：%1"))
                   : mark.metadata ? quesail::trText(QStringLiteral("元数据提示：%1"))
                   : mark.safety   ? quesail::trText(QStringLiteral("写入风险：%1"))
                   : mark.warning  ? quesail::trText(QStringLiteral("SQL 警告：%1"))
                                   : quesail::trText(QStringLiteral("SQL 检查说明：%1")))
                      .arg(mark.message);
      if (messages.size() == 3)
        break;
    }
  return messages.join("\n\n");
}
bool SqlEditor::viewportEvent(QEvent *event) {
  if (event->type() == QEvent::MouseMove) {
    const auto *mouse = static_cast<QMouseEvent *>(event);
    bool wantHand = false;
    if (mouse->modifiers().testFlag(Qt::ControlModifier) && !largeDocument_) {
      auto cursor = cursorForPosition(mouse->pos());
      QString s, o;
      wantHand = resolveNavigationTarget(cursor.position(), s, o);
    }
    if (handCursorActive_ != wantHand) {
      handCursorActive_ = wantHand;
      viewport()->setCursor(wantHand ? Qt::PointingHandCursor : Qt::IBeamCursor);
    }
  }
  if (event->type() == QEvent::MouseButtonPress) {
    const auto *mouse = static_cast<QMouseEvent *>(event);
    if (mouse->button() == Qt::LeftButton &&
        mouse->modifiers().testFlag(Qt::ControlModifier) && !largeDocument_) {
      const auto cursor = cursorForPosition(mouse->pos());
      QString navSchema, navObject, navKind;
      if (resolveNavigationTarget(cursor.position(), navSchema, navObject, &navKind)) {
        diagnosticCard_->hide();
        QToolTip::hideText();
        const bool showDefinition = navKind == "view" || navKind == "materializedView" ||
                                    mouse->modifiers().testFlag(Qt::ShiftModifier);
        emit objectNavigationRequested(navSchema, navObject, showDefinition, navKind);
        event->accept();
        return true;
      }
    }
  }
  if (event->type() == QEvent::ToolTip && (!diagnostics_.isEmpty() || hoverDdlPreviewEnabled_)) {
    const auto *help = static_cast<QHelpEvent *>(event);
    auto cursor = cursorForPosition(help->pos());
    const auto rect = cursorRect(cursor);
    int pos = cursor.position();
    if (help->pos().x() < rect.left() && pos > 0)
      --pos;
    const auto block = cursor.block();
    QTextCursor end(block);
    end.movePosition(QTextCursor::EndOfBlock);
    const auto endRect = cursorRect(end);
    const bool inLineBounds = help->pos().y() >= rect.top() &&
                              help->pos().y() <= rect.bottom() &&
                              help->pos().x() <= endRect.right() + 2;
    const auto text = inLineBounds ? diagnosticAtPosition(pos) : QString{};
    QToolTip::hideText();
    if (!text.isEmpty() && !completionList_->isVisible()) {
      QStringList messages;bool error=false,metadata=false,safety=false,warning=false;
      for(const auto &mark:diagnostics_)if(mark.begin<=pos && pos<mark.end) {
        error|=mark.error;metadata|=mark.metadata;safety|=mark.safety;warning|=mark.warning;
        if(!messages.contains(mark.message))messages<<mark.message;
        if(messages.size()==3)break;
      }
      const auto title=metadata?quesail::trText(QStringLiteral("对象与元数据检查")):error?quesail::trText(QStringLiteral("SQL 语法与语义错误")):safety?quesail::trText(QStringLiteral("写入风险")):warning?quesail::trText(QStringLiteral("SQL 警告")):quesail::trText(QStringLiteral("SQL 检查说明"));
      const auto footer=quesail::trText(QString("第 %1 行 · 第 %2 列%3")).arg(cursor.blockNumber()+1).arg(cursor.positionInBlock()+1)
        .arg(metadata ? quesail::trText(QStringLiteral(" · 依据本地目录快照")) : error || safety ? quesail::trText(QStringLiteral(" · 执行前检查"))
                      : warning ? quesail::trText(QStringLiteral(" · 依据当前脚本")) : quesail::trText(QStringLiteral(" · 此语法可能尚未覆盖")));
      diagnosticCard_->present(title,messages.join("\n\n"),footer,error,
        QRect(viewport()->mapToGlobal(rect.topLeft()),rect.size()));
    } else if (hoverDdlPreviewEnabled_ && inLineBounds && !completionList_->isVisible()) {
      if (const auto obj = metadataObjectAt(pos)) {
        QStringList lines;
        const int previewLimit = qMin<int>(obj->columns.size(), 10);
        for (int i = 0; i < previewLimit; ++i) {
          const auto &col = obj->columns[i];
          lines << (col.type.isEmpty() ? col.name : col.name + QStringLiteral("  ") + col.type);
        }
        if (obj->columns.size() > previewLimit)
          lines << quesail::trText(QString("… 另有 %1 个字段")).arg(obj->columns.size() - previewLimit);
        if (!obj->comments.trimmed().isEmpty())
          lines << obj->comments.trimmed().left(120);
        if (lines.isEmpty() || obj->kind == "view" || obj->kind == "materializedView") {
          QString snippet = obj->definition.left(240).section(QLatin1Char('\n'), 0, 3);
          if (!snippet.isEmpty() && snippet.at(snippet.size() - 1).isHighSurrogate()) snippet.chop(1);
          const bool truncated = snippet.size() < obj->definition.size();
          snippet = snippet.trimmed();
          if (!snippet.isEmpty()) lines << (truncated ? snippet + QChar(0x2026) : snippet);
        }
        const QString heading = (obj->schema.isEmpty() ? obj->name : obj->schema + QLatin1Char('.') + obj->name) +
            QString(" (%1)").arg(obj->kind == QLatin1String("view") ? quesail::trText(QStringLiteral("视图"))
                : obj->kind == QLatin1String("materializedView") ? quesail::trText(QStringLiteral("物化视图"))
                : quesail::trText(QStringLiteral("表")));
        diagnosticCard_->present(heading, lines.isEmpty() ? quesail::trText(QStringLiteral("暂无缓存字段详情")) : lines.join('\n'),
                                 obj->kind == "table"
                                     ? quesail::trText(QStringLiteral("Ctrl/Cmd+点击 打开数据 · Shift 打开设计"))
                                     : quesail::trText(QStringLiteral("Ctrl/Cmd+点击 查看视图定义")), false,
                                 QRect(viewport()->mapToGlobal(rect.topLeft()), rect.size()));
      } else {
        diagnosticCard_->hide();
      }
    } else diagnosticCard_->hide();
    event->accept();
    return true;
  }
  if (event->type()==QEvent::Leave || event->type()==QEvent::Wheel || event->type()==QEvent::MouseButtonPress) {
    QToolTip::hideText();
    if (event->type() == QEvent::Leave) {
      diagnosticCard_->leaveEditor();
      if (handCursorActive_) {
        handCursorActive_ = false;
        viewport()->setCursor(Qt::IBeamCursor);
      }
    } else {
      diagnosticCard_->hide();
      dismissCompletion();
    }
  }
  return QPlainTextEdit::viewportEvent(event);
}

void SqlEditor::applyPreferences(const ApplicationSettings &settings, int fontSizeOverride) {
  completionAcceptOnEnter_ = settings.completionAcceptOnEnter;
  uppercaseKeywordsOnSpace_ = settings.uppercaseKeywordsOnSpace;
  completionPrefixOnly_ = settings.completionPrefixOnly;
  completionController_->setQualifyColumnsWithAlias(settings.completionQualifyWithAlias);
  completionController_->setSuggestSequenceNames(settings.completionSequenceNames);
  completionController_->setKeywordCase(settings.formatting.keywordCase);
  applyPreferences(fontSizeOverride > 0 ? fontSizeOverride : settings.editorFontSize,
                   settings.editorIndentWidth, settings.editorWordWrap, settings.editorCompletion,
                   settings.completionMinPrefix, settings.completionTriggerDelayMs, settings.editorLineSpacing);
}

void SqlEditor::applyPreferences(int size, int indent, bool wrap,
                                 bool completion, int prefix,
                                 int completionDelayMs, double lineSpacing) {
  completionEnabled_ = completion;
  completionPrefix_ = qBound(1, prefix, 4);
  completionController_->setAutoTriggerDelayMs(completionDelayMs);
  completionController_->invalidate();
  indentWidth_ = qBound(1, indent, 8);
  baseFontSize_ = qBound(8, size, 24);
  currentFontSize_ = baseFontSize_;
  applyFontPointSize(currentFontSize_);
  setLineSpacingFactor(lineSpacing);
  setLineWrapMode(wrap && !largeDocument_ ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
}

void SqlEditor::applyFontPointSize(int pt) {
  const int bounded = qBound(8, pt, 32);
  currentFontSize_ = bounded;
  auto fallback = property(sqlLocalFont).value<QFont>();
  fallback.setPointSize(bounded);
  setProperty(sqlLocalFont, fallback);
  setProperty(sqlLocalIndent, indentWidth_);
  refreshSqlTextAppearance(*this);
  if (auto *popup = static_cast<SqlCompletionPopup *>(completionList_.data()))
    popup->setSqlFont(font());
  updateMargins();
  viewport()->update();
}

int SqlEditor::zoomFontBySteps(int steps) {
  if (steps == 0)
    return currentFontSize_;
  applyFontPointSize(currentFontSize_ + steps);
  return currentFontSize_;
}

void SqlEditor::resetFontZoom() {
  applyFontPointSize(baseFontSize_);
}

void SqlEditor::wheelEvent(QWheelEvent *event) {
  if (event->modifiers().testFlag(Qt::ControlModifier)) {
    const int delta = event->angleDelta().y();
    if (delta != 0) {
      zoomFontBySteps(delta > 0 ? 1 : -1);
      event->accept();
      return;
    }
  }
  SqlTextView::wheelEvent(event);
}

void SqlEditor::setCompletionTriggerDelayMs(int ms) {
  if (completionController_)
    completionController_->setAutoTriggerDelayMs(ms);
}

int SqlEditor::completionTriggerDelayMs() const {
  return completionController_ ? completionController_->autoTriggerDelayMs() : 150;
}

void SqlEditor::setLineSpacingFactor(double factor) {
  const double clamped = std::isfinite(factor) ? qBound(1.0, factor, 2.5) : 1.0;
  QTextDocument *doc = document();
  if (!doc)
    return;
  const int heightPercent = qRound(clamped * 100.0);
  if (qFuzzyCompare(lineSpacingFactor_, clamped) && qFuzzyCompare(clamped, 1.0)) {
    const QTextBlock firstBlock = doc->begin();
    const QTextBlockFormat fmt = firstBlock.blockFormat();
    if (!firstBlock.isValid() ||
        fmt.lineHeightType() == QTextBlockFormat::SingleHeight ||
        (fmt.lineHeightType() == QTextBlockFormat::ProportionalHeight &&
         qRound(fmt.lineHeight()) == heightPercent)) {
      return;
    }
  }
  lineSpacingFactor_ = clamped;
  const bool wasModified = doc->isModified();
  const QSignalBlocker docSignals(doc);
  const QSignalBlocker editSignals(this);
  QTextCursor cursor(doc);
  cursor.beginEditBlock();
  for (QTextBlock block = doc->begin(); block.isValid(); block = block.next()) {
    QTextBlockFormat fmt = block.blockFormat();
    if (fmt.lineHeightType() != QTextBlockFormat::ProportionalHeight ||
        qRound(fmt.lineHeight()) != heightPercent) {
      fmt.setLineHeight(heightPercent, QTextBlockFormat::ProportionalHeight);
      cursor.setPosition(block.position());
      cursor.setBlockFormat(fmt);
    }
  }
  cursor.endEditBlock();
  doc->setModified(wasModified);
  viewport()->update();
}

void SqlEditor::setMetadataSyncState(const QString &state) {
  if (property("metadataSyncState").toString() == state)
    return;
  setProperty("metadataSyncState", state);
  if (!largeDocument_)
    diagnosticController_->invalidate();
}

quesail::sql::compiler::ServerVersionOptions SqlEditor::serverVersions() const {
  return quesail::compilerVersionsWithMetadata(serverVersions_, diagnosticKind_, diagnosticDatabase_, compilerMetadata_);
}

void SqlEditor::setRedisKeys(QVector<QByteArray> keys) {
  completionController_->setRedisKeys(std::move(keys));
}

void SqlEditor::setSearchCompletionContext(SearchCompletionContext context) {
  completionController_->setSearchCompletionContext(std::move(context));
}

void SqlEditor::setMetadataSnapshot(quesail::MetadataSnapshotPtr snapshot,
                                    QVector<quesail::MetadataSnapshotPtr> related) {
  // A late result from another schema must not supply completion, hover
  // and navigation while diagnostics are waiting for the selected scope.
  if (snapshot && (quesail::usesPostgresCompatibleSql(diagnosticKind_) ||
                   diagnosticKind_ == quesail::DatabaseKind::SapHana) &&
      (snapshot->database != diagnosticDatabase_ || snapshot->schema != diagnosticSchema_))
    return;
  if (compilerMetadata_ != snapshot) {
    navigation_.clear();
    aliasReferences_.clear();
  }
  compilerMetadata_ = snapshot;
  diagnosticController_->setMetadataSnapshot(snapshot, related);
  completionController_->setMetadataSnapshot(std::move(snapshot), std::move(related));
}

void SqlEditor::checkDocumentSize(int position) {
  if (!largeDocument_ && (document()->characterCount() > largeTextThreshold + 1 ||
      blockCount() > largeLineCount || document()->findBlock(position).length() > 512 * 1024 + 1))
    enableLargeDocument();
}

bool SqlEditor::hasBoundedSqlSelection() const {
  const auto cursor = textCursor();
  return cursor.selectionEnd() - cursor.selectionStart() > 0 &&
         cursor.selectionEnd() - cursor.selectionStart() <= sqlSelectionLimit;
}

void SqlEditor::enableLargeDocument() {
  if (largeDocument_)
    return;
  largeDocument_ = true;
  disableFolding();
  snapshotDocument_ = nullptr;
  snapshotText_.clear();
  diagnosticController_->setSuspended(true);
  completionController_->invalidate();
  // Defer detaching after a live edit because Qt may still be notifying the
  // regular highlighter. Script loading detaches before inserting any text.
  QTimer::singleShot(0, this, [this] {
    if (highlighter_->document()) {
      highlighter_->setDocument(nullptr);
      viewport()->update();
    }
  });
  QTimer::singleShot(0, this, [this] { setLineWrapMode(QPlainTextEdit::NoWrap); });
  emit largeDocumentChanged(true);
}

namespace {
bool requiresLargeEditor(const QString &text) {
  if (text.size() > SqlEditor::largeTextThreshold)
    return true;
  int lines = 1;
  int start = 0;
  for (int i = 0; i < text.size(); ++i) {
    if (text.at(i) == '\n' || text.at(i) == QChar::ParagraphSeparator) {
      if (++lines > SqlEditor::largeLineCount)
        return true;
      start = i + 1;
    } else if (i - start >= 512 * 1024) {
      return true;
    }
  }
  return false;
}
}

QString SqlEditor::textSnapshot() const {
  const auto *source = document();
  if (snapshotDocument_ != source || snapshotRevision_ != source->revision()) {
    snapshotDocument_ = source;
    snapshotRevision_ = source->revision();
    snapshotText_ = toPlainText();
  }
  return snapshotText_;
}

void SqlEditor::setPlainText(const QString &text) {
  clearMultiCursors();
  expandAllJsonFolds();
  clearSnippetStops();
  if (!largeDocument_ && requiresLargeEditor(text)) {
    enableLargeDocument();
    highlighter_->setDocument(nullptr);
  }
  SqlTextView::setPlainText(text);
  if (isJsonContext())
    scheduleJsonFolds(0);
}

void SqlEditor::observeDocument() {
  observeSqlDocument();
  insertKeywordScanDirty_ = true;
  connect(document(), &QTextDocument::contentsChange, this,
          [this](int position, int removed, int added) {
            if (!removed && !added)
              return;
            insertKeywordScanDirty_ = true;
            // Undo or replacing the whole snippet collapses its tracked range.
            // Ordinary edits and accepted completions move the remaining stops.
            if (removed && !snippetExtent_.isNull() && !snippetExtent_.hasSelection())
              clearSnippetStops();
            completionController_->noteEdit(position, removed, added);
            checkDocumentSize(position);
            if (largeDocument_) {
              highlightInvalidated_ = true;
              viewport()->update();
            }
            if (isJsonContext() && !updatingJsonVisibility_)
              scheduleJsonFolds();
          });
  connect(document(), &QTextDocument::contentsChanged, this, [this] {
    if (!largeDocument_) {
      diagnosticController_->invalidate();
      completionController_->invalidate();
    }
  });
}

void SqlEditor::installLargeDocument(QTextDocument *source) {
  clearMultiCursors();
  expandAllJsonFolds();
  jsonFolds_.clear();
  clearSnippetStops();
  insertKeywordScanDirty_ = true;
  snapshotDocument_ = nullptr;
  snapshotText_.clear();
  const quesail::OperationTimer elapsed(quesail::TimedOperation::DisplaySqlFile);
  const int top = verticalScrollBar()->value();
  const int left = horizontalScrollBar()->value();
  const auto previousCursor = textCursor();
  const int anchor = previousCursor.anchor();
  const int position = previousCursor.position();
  enableLargeDocument();
  highlighter_->setDocument(nullptr);
  setLineWrapMode(QPlainTextEdit::NoWrap);
  highlightedBlocks_.clear();
  highlightInvalidated_ = true;
  source->setParent(this);
  if (source->defaultFont() != font())
    source->setDefaultFont(font());
  // Qt invalidates cursors from the old document during setDocument().
  setExtraSelections({});
  {
    const QSignalBlocker blockEditorSignals(this);
    setGutterBlockCountHint(source->blockCount());
    // Reserve horizontal space before attaching to avoid relayout when the
    // new line numbers and vertical scrollbar first become visible.
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    updateMargins();
    QPlainTextEdit::setDocument(source);
    setGutterBlockCountHint(0);
  }
  observeDocument();
  setUndoRedoEnabled(true);
  QTextCursor cursor(source);
  cursor.setPosition(qMin(anchor, source->characterCount() - 1));
  cursor.setPosition(qMin(position, source->characterCount() - 1), QTextCursor::KeepAnchor);
  setTextCursor(cursor);
  verticalScrollBar()->setValue(top);
  horizontalScrollBar()->setValue(left);
  updateEditorSelections();
  updateMargins();
  emit sourceDocumentReplaced();
}

void SqlEditor::highlightVisibleSql() {
  if (highlighter_->document())
    return;
  const auto first = firstVisibleBlock();
  auto last = first;
  if (!first.isValid())
    return;
  while (last.next().isValid() &&
         blockBoundingGeometry(last.next()).translated(contentOffset()).top() < viewport()->height())
    last = last.next();
  const int from = first.blockNumber(), through = last.blockNumber();
  if (!highlightInvalidated_ && highlightedBlocks_.size() == through - from + 1 &&
      highlightedBlocks_.contains(from) && highlightedBlocks_.contains(through))
    return;

  const bool wasInvalidated = std::exchange(highlightInvalidated_, false);
  QHash<int, HighlightedBlock> nowVisible;
  nowVisible.reserve(through - from + 1);
  auto start = first;
  SqlHighlightState lexicalState;
  if (!wasInvalidated && highlightedBlocks_.contains(from)) {
    lexicalState = highlightedBlocks_.value(from).before;
  } else if (!wasInvalidated && highlightedBlocks_.contains(from - 1)) {
    lexicalState = highlightedBlocks_.value(from - 1).after;
  } else {
    for (int i = 0; i < 16 && start.previous().isValid(); ++i)
      start = start.previous();
  }
  const auto dialect = displayDialect(highlightDialect_, extension_);
  for (auto block = start; block.isValid() && block.blockNumber() <= through; block = block.next()) {
    const int line = block.blockNumber();
    const auto cached = highlightedBlocks_.constFind(line);
    if (!wasInvalidated && cached != highlightedBlocks_.cend() && cached->before == lexicalState) {
      nowVisible.insert(line, *cached);
      lexicalState = cached->after;
      continue;
    }
    QTextCursor prefix(block);
    prefix.setPosition(block.position() + qMin(highlightedLinePrefix, block.length() - 1),
                       QTextCursor::KeepAnchor);
    QVector<QTextLayout::FormatRange> formats;
    const bool visible = block.blockNumber() >= from && block.layout();
    const auto stateBefore = lexicalState;
    lexicalState = highlightSqlBlock(prefix.selectedText(), dialect, lexicalState,
        [&formats, visible](int start, int length, const QColor &color) {
          if (visible) {
            QTextCharFormat format;
            format.setForeground(color);
            formats.append({start, length, format});
          }
        });
    if (visible) {
      block.layout()->setFormats(formats);
      nowVisible.insert(line, {block, stateBefore, lexicalState});
    }
  }
  for (const auto &entry : highlightedBlocks_)
    if (entry.block.isValid() && entry.block.layout() && !nowVisible.contains(entry.block.blockNumber()))
      entry.block.layout()->clearFormats();
  highlightedBlocks_ = std::move(nowVisible);
}

void SqlEditor::setDebugGutterEnabled(bool enabled){debugGutter_=enabled;updateMargins();sqlGutter()->update();}
void SqlEditor::setDebugBreakpoints(const QMap<int, QPair<bool, QString>> &markers) {
  debugBreakpoints_ = markers;
  sqlGutter()->update();
}
void SqlEditor::setDebugExecutionLine(int line,const QString& error){debugLine_=qMax(0,line);if(debugLine_)revealSqlLine(document()->findBlockByNumber(debugLine_-1));debugError_=error;updateEditorSelections();sqlGutter()->update();viewport()->update();}
int SqlEditor::debugLineAt(int y) const { return lineAtViewportY(y); }

int SqlEditor::computeSmartHomeColumn(const QString &lineText, int currentColumn) {
  int firstNonSpace = 0;
  while (firstNonSpace < lineText.size() && lineText.at(firstNonSpace).isSpace())
    ++firstNonSpace;
  if (firstNonSpace >= lineText.size())
    return 0;
  return currentColumn == firstNonSpace ? 0 : firstNonSpace;
}

void SqlEditor::moveCursorSmartHome(bool select) {
  auto cursor = textCursor();
  const auto block = cursor.block();
  const int targetCol = computeSmartHomeColumn(block.text(), cursor.positionInBlock());
  cursor.setPosition(block.position() + targetCol,
                     select ? QTextCursor::KeepAnchor : QTextCursor::MoveAnchor);
  setTextCursor(cursor);
}

QString SqlEditor::transformSelectedLines(const QString &text, LineTransformMode mode) {
  QString normalized = text;
  normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
  normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
  QStringList lines = normalized.split(QLatin1Char('\n'));

  switch (mode) {
  case LineTransformMode::QuoteSingle:
    for (QString &line : lines) {
      if (line.trimmed().isEmpty()) {
        line.clear();
        continue;
      }
      QString escaped = line;
      escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
      line = QLatin1Char('\'') + escaped + QLatin1Char('\'');
    }
    break;
  case LineTransformMode::QuoteDouble:
    for (QString &line : lines) {
      if (line.trimmed().isEmpty()) {
        line.clear();
        continue;
      }
      QString escaped = line;
      escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
      line = QLatin1Char('"') + escaped + QLatin1Char('"');
    }
    break;
  case LineTransformMode::WrapParens:
    for (QString &line : lines) {
      const QString trimmed = line.trimmed();
      if (!trimmed.isEmpty())
        line = QLatin1Char('(') + trimmed + QLatin1Char(')');
    }
    break;
  case LineTransformMode::TrimLines:
    for (QString &line : lines)
      line = line.trimmed();
    break;
  case LineTransformMode::SortAscending:
    std::sort(lines.begin(), lines.end(), [](const QString &a, const QString &b) {
      const int cmp = QString::compare(a, b, Qt::CaseInsensitive);
      return cmp != 0 ? cmp < 0 : a < b;
    });
    break;
  case LineTransformMode::DeduplicateLines: {
    QSet<QString> seen;
    QStringList deduped;
    deduped.reserve(lines.size());
    for (const QString &line : lines) {
      if (!seen.contains(line)) {
        seen.insert(line);
        deduped.append(line);
      }
    }
    lines = std::move(deduped);
    break;
  }
  case LineTransformMode::RemoveEmptyLines: {
    QStringList kept;
    kept.reserve(lines.size());
    for (const QString &line : lines) {
      if (!line.trimmed().isEmpty())
        kept.append(line);
    }
    lines = std::move(kept);
    break;
  }
  }
  return lines.join(QLatin1Char('\n'));
}

QVector<CommentFoldRegion> extractCommentFoldRegions(const QString& text) {
  QVector<CommentFoldRegion> regions;
  const auto utf8 = text.toUtf8();
  const std::string_view source(utf8.constData(), std::size_t(utf8.size()));
  const auto lexed = quesail::sql::lex(source, quesail::sql::Dialect::PostgreSQL);
  std::vector<std::size_t> lines{0};
  for (std::size_t i = 0; i < source.size(); ++i)
    if (source[i] == '\n')
      lines.push_back(i + 1);
  const auto line = [&](std::size_t at) {
    return int(std::upper_bound(lines.begin(), lines.end(), at) - lines.begin());
  };
  for (const auto& span : quesail::sqlNamedFolds(source, lexed.tokens))
    regions.push_back({span.label, line(span.begin), line(span.end - 1), span.depth});
  return regions;
}

QString computeNextLineIndentation(const QString& previousLineText,
                                   bool autoIndentEnabled,
                                   bool indentAfterBlankLine) {
  if (!autoIndentEnabled)
    return {};
  if (!indentAfterBlankLine && previousLineText.trimmed().isEmpty())
    return {};
  int len = 0;
  while (len < previousLineText.size()) {
    const QChar ch = previousLineText.at(len);
    if (ch != QLatin1Char(' ') && ch != QLatin1Char('\t'))
      break;
    ++len;
  }
  return previousLineText.left(len);
}

namespace {
class StatusLanguageRefreshFilter final : public QObject {
public:
  StatusLanguageRefreshFilter(QObject *parent, std::function<void()> onLanguageChange)
      : QObject(parent), onLanguageChange_(std::move(onLanguageChange)) {}
  bool eventFilter(QObject *watched, QEvent *event) override {
    if (event && event->type() == QEvent::LanguageChange && onLanguageChange_)
      onLanguageChange_();
    return QObject::eventFilter(watched, event);
  }
private:
  std::function<void()> onLanguageChange_;
};
} // namespace

void bindLiveSqlDiagnosticStatus(SqlEditor *editor, QLabel *statusLabel, bool includeInsertHint) {
  if (!editor || !statusLabel)
    return;
  // INSERT hints and background diagnostics arrive independently. Render both
  // from one state so the newest diagnostic survives a cursor move.
  struct Status {
    QString diagnostic, hint, detail;
  };
  auto state = std::make_shared<Status>();
  state->diagnostic = editor->diagnosticStatus().isEmpty() ? statusLabel->text() : editor->diagnosticStatus();
  statusLabel->setProperty("i18nSkip", true);
  statusLabel->setTextFormat(Qt::PlainText);
  auto updateStatus = [statusLabel, state] {
    const QString baseTooltip = quesail::trText(QStringLiteral("在本地检查 SQL。红色波浪线表示语法或对象错误，琥珀色表示警告。悬停可查看详情。元数据不完整时无法判断对象是否存在。"));
    const auto status = quesail::trText(state->diagnostic);
    const auto full = state->hint.isEmpty() ? status : quesail::trText(state->hint);
    statusLabel->setProperty("_fullStatusText", full);
    statusLabel->setText(statusLabel->fontMetrics().elidedText(full, Qt::ElideRight, statusLabel->maximumWidth()));
    QStringList lines;
    if (!state->hint.isEmpty()) lines << full.toHtmlEscaped() << status.toHtmlEscaped();
    if (!state->detail.isEmpty()) lines << quesail::trText(state->detail).toHtmlEscaped().replace('\n', "<br/>");
    statusLabel->setToolTip(lines.isEmpty() ? baseTooltip :
        QStringLiteral("<qt>%1<br/><br/>%2</qt>").arg(lines.join("<br/>"), baseTooltip.toHtmlEscaped()));
  };
  auto updateDetail = [editor, statusLabel, state, updateStatus] {
    const auto &diags = editor->diagnostics();
    // The status may already be localized. Derive severity from diagnostics.
    const bool hasError = std::any_of(diags.cbegin(), diags.cend(), [](const auto &d) {
      return d.error && !d.metadata && !d.safety;
    });
    const auto severity = hasError ? QStringLiteral("error") :
        diags.isEmpty() ? QString() : QStringLiteral("warning");
    if (statusLabel->property("sqlSeverity").toString() != severity) {
      statusLabel->setProperty("sqlSeverity", severity);
      statusLabel->style()->unpolish(statusLabel);
      statusLabel->style()->polish(statusLabel);
      statusLabel->update();
    }
    const auto detail = diags.isEmpty() ? QString() : diags.first().message;
    if (state->detail != detail || statusLabel->toolTip().isEmpty()) {
      state->detail = detail;
      updateStatus();
    }
  };
  QObject::connect(editor, &SqlEditor::diagnosticsChanged, statusLabel, updateDetail);
  QObject::connect(editor, &SqlEditor::diagnosticStatusChanged, statusLabel,
                   [state, updateStatus](const QString &status) {
                     state->diagnostic = status;
                     updateStatus();
                   });
  statusLabel->installEventFilter(new StatusLanguageRefreshFilter(statusLabel, updateStatus));
  if (includeInsertHint) {
    QObject::connect(editor, &SqlEditor::insertPairHintChanged, statusLabel,
                     [state, updateStatus](const QString &hint) {
                       state->hint = hint;
                       updateStatus();
                     });
  }
  if (editor->diagnostics().isEmpty()) updateStatus();
  else updateDetail();
}

// ---------------------------------------------------------------------------
// Multi-cursor editing & NoSQL JSON alignment
// ---------------------------------------------------------------------------

QVector<QTextCursor> SqlEditor::allCursors() const {
  QVector<QTextCursor> all;
  all.reserve(1 + multiCursors_.size());
  all.append(textCursor());
  for (const QTextCursor &mc : multiCursors_)
    all.append(mc);
  return all;
}

void SqlEditor::clearMultiCursors() {
  if (multiCursors_.isEmpty())
    return;
  multiCursors_.clear();
  updateEditorSelections();
  viewport()->update();
}

void SqlEditor::normalizeMultiCursors() {
  if (multiCursors_.isEmpty())
    return;
  const int pStart = textCursor().selectionStart();
  const int pEnd = textCursor().selectionEnd();
  multiCursors_.erase(std::remove_if(multiCursors_.begin(), multiCursors_.end(),
                                     [pStart, pEnd](const QTextCursor &c) {
                                       if (c.isNull())
                                         return true;
                                       const int s = c.selectionStart();
                                       const int e = c.selectionEnd();
                                       if (pStart == pEnd && s == e)
                                         return s == pStart;
                                       return s < pEnd && pStart < e;
                                     }),
                      multiCursors_.end());
  std::sort(multiCursors_.begin(), multiCursors_.end(),
            [](const QTextCursor &a, const QTextCursor &b) {
              return a.selectionStart() < b.selectionStart();
            });
  QVector<QTextCursor> deduped;
  deduped.reserve(multiCursors_.size());
  for (const QTextCursor &c : multiCursors_) {
    if (!deduped.isEmpty()) {
      const QTextCursor &prev = deduped.constLast();
      const bool sameZero = !c.hasSelection() && !prev.hasSelection() && c.position() == prev.position();
      const bool overlap = c.selectionStart() < prev.selectionEnd() && prev.selectionStart() < c.selectionEnd();
      if (sameZero || overlap)
        continue;
    }
    deduped.append(c);
  }
  multiCursors_ = std::move(deduped);
}

bool SqlEditor::selectNextOccurrence() {
  if (largeDocument_ || document()->characterCount() > sqlSelectionLimit + 1)
    return false;
  constexpr int kMaxMultiCursors = 200;
  if (multiCursors_.size() >= kMaxMultiCursors)
    return false;

  QTextCursor primary = textCursor();
  if (multiCursors_.isEmpty() && !primary.hasSelection()) {
    QTextCursor word = primary;
    word.select(QTextCursor::WordUnderCursor);
    if (!word.hasSelection() || word.selectedText().trimmed().isEmpty())
      return false;
    setTextCursor(word);
    updateEditorSelections();
    viewport()->update();
    return true;
  }

  const QString needle = primary.selectedText();
  if (needle.isEmpty())
    return false;

  auto occupied = [&](int start, int end) {
    auto overlaps = [&](const QTextCursor &c) {
      return start < c.selectionEnd() && c.selectionStart() < end;
    };
    if (overlaps(primary))
      return true;
    for (const QTextCursor &mc : multiCursors_) {
      if (overlaps(mc))
        return true;
    }
    return false;
  };

  int searchPos = multiCursors_.isEmpty()
      ? primary.selectionEnd()
      : multiCursors_.constLast().selectionEnd();

  const auto findNonOverlapping = [&](int fromPos, int limitPos) -> QTextCursor {
    int pos = fromPos;
    while (pos >= 0 && pos < limitPos) {
      QTextCursor found = document()->find(needle, pos, QTextDocument::FindCaseSensitively);
      if (found.isNull() || found.selectionStart() >= limitPos)
        return {};
      if (!occupied(found.selectionStart(), found.selectionEnd()))
        return found;
      pos = qMax(pos + 1, found.selectionEnd());
    }
    return {};
  };

  const int docEnd = qMax(0, document()->characterCount() - 1);
  QTextCursor match = findNonOverlapping(searchPos, docEnd);
  if (match.isNull() && searchPos > 0)
    match = findNonOverlapping(0, searchPos);
  if (match.isNull())
    return false;

  multiCursors_.append(match);
  updateEditorSelections();
  viewport()->update();
  return true;
}

void SqlEditor::applyMultiCursorEdit(const std::function<void(QTextCursor &)> &fn) {
  if (multiCursors_.isEmpty() || !fn)
    return;

  struct IndexedCursor {
    QTextCursor cursor;
    bool isPrimary = false;
  };
  QVector<IndexedCursor> all;
  all.reserve(1 + multiCursors_.size());
  all.append({textCursor(), true});
  for (const QTextCursor &mc : multiCursors_)
    all.append({mc, false});

  std::sort(all.begin(), all.end(), [](const IndexedCursor &a, const IndexedCursor &b) {
    return a.cursor.selectionStart() > b.cursor.selectionStart();
  });

  QTextCursor editBlock = textCursor();
  editBlock.beginEditBlock();
  for (IndexedCursor &item : all)
    fn(item.cursor);
  editBlock.endEditBlock();

  QVector<QTextCursor> nextSecondary;
  nextSecondary.reserve(multiCursors_.size());
  for (const IndexedCursor &item : all) {
    if (item.isPrimary)
      setTextCursor(item.cursor);
    else
      nextSecondary.append(item.cursor);
  }
  multiCursors_ = std::move(nextSecondary);
  normalizeMultiCursors();
  updateEditorSelections();
  viewport()->update();
}

bool SqlEditor::handleMultiCursorKey(QKeyEvent *event) {
  if (multiCursors_.isEmpty() || isReadOnly())
    return false;

  const int key = event->key();
  const auto mods = event->modifiers();

  if (event->matches(QKeySequence::Paste)) {
    const QClipboard *cb = QApplication::clipboard();
    const QString clip = cb ? cb->text() : QString();
    QVector<QTextCursor> ordered = allCursors();
    std::sort(ordered.begin(), ordered.end(), [](const QTextCursor &a, const QTextCursor &b) {
      return a.selectionStart() < b.selectionStart();
    });
    QVector<EditorCursorRange> ranges;
    ranges.reserve(ordered.size());
    for (const QTextCursor &c : ordered)
      ranges.append({c.selectionStart(), c.selectionEnd()});
    const auto edits = planMultiCursorPaste(ranges, clip);
    if (edits.size() == ordered.size()) {
      QTextCursor editBlock = textCursor();
      editBlock.beginEditBlock();
      for (int i = edits.size() - 1; i >= 0; --i) {
        ordered[i].insertText(edits.at(i).text);
      }
      editBlock.endEditBlock();
      setTextCursor(ordered.first());
      multiCursors_.clear();
      for (int i = 1; i < ordered.size(); ++i)
        multiCursors_.append(ordered.at(i));
      normalizeMultiCursors();
      updateEditorSelections();
      viewport()->update();
    }
    event->accept();
    return true;
  }

  if (key == Qt::Key_Backspace && !(mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
    applyMultiCursorEdit([](QTextCursor &c) {
      if (c.hasSelection())
        c.removeSelectedText();
      else
        c.deletePreviousChar();
    });
    event->accept();
    return true;
  }

  if (key == Qt::Key_Delete && !(mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
    applyMultiCursorEdit([](QTextCursor &c) {
      if (c.hasSelection())
        c.removeSelectedText();
      else
        c.deleteChar();
    });
    event->accept();
    return true;
  }

  if ((key == Qt::Key_Return || key == Qt::Key_Enter) &&
      !(mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
    applyMultiCursorEdit([](QTextCursor &c) { c.insertText(QStringLiteral("\n")); });
    event->accept();
    return true;
  }

  if (key == Qt::Key_Tab && mods == Qt::NoModifier) {
    applyMultiCursorEdit([](QTextCursor &c) { c.insertText(QStringLiteral("    ")); });
    event->accept();
    return true;
  }

  if ((key == Qt::Key_Left || key == Qt::Key_Right || key == Qt::Key_Home || key == Qt::Key_End) &&
      !(mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
    const QTextCursor::MoveMode mode = mods.testFlag(Qt::ShiftModifier)
        ? QTextCursor::KeepAnchor
        : QTextCursor::MoveAnchor;
    const QTextCursor::MoveOperation op = (key == Qt::Key_Left) ? QTextCursor::Left
        : (key == Qt::Key_Right) ? QTextCursor::Right
        : (key == Qt::Key_Home) ? QTextCursor::StartOfBlock
                                : QTextCursor::EndOfBlock;
    auto moveOne = [op, mode](QTextCursor &c) { c.movePosition(op, mode); };
    QTextCursor p = textCursor();
    moveOne(p);
    setTextCursor(p);
    for (QTextCursor &mc : multiCursors_)
      moveOne(mc);
    normalizeMultiCursors();
    updateEditorSelections();
    viewport()->update();
    event->accept();
    return true;
  }

  const QString text = event->text();
  if (!text.isEmpty() && !(mods & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))) {
    const QChar first = text.at(0);
    if (first.isPrint() || text == QLatin1String(" ")) {
      applyMultiCursorEdit([&text](QTextCursor &c) { c.insertText(text); });
      event->accept();
      return true;
    }
  }

  if (key == Qt::Key_Up || key == Qt::Key_Down) {
    clearMultiCursors();
    return false;
  }

  return false;
}

bool SqlEditor::isJsonContext() const {
  return quesail::isMongoFamily(diagnosticKind_) ||
         quesail::supportsSearchIndexManagement(diagnosticKind_);
}

bool SqlEditor::transformJsonSelectionOrDocument(bool compact, QString *error) {
  if (isReadOnly()) {
    if (error)
      *error = quesail::trText(QStringLiteral("编辑器处于只读状态"));
    return false;
  }
  QTextCursor cursor = textCursor();
  const bool useSelection = cursor.hasSelection();
  const QString source = useSelection ? cursor.selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n'))
                                      : toPlainText();
  if (source.trimmed().isEmpty()) {
    if (error)
      *error = quesail::trText(QStringLiteral("JSON 内容为空"));
    return false;
  }
  constexpr int kMaxFormatJsonBytes = 4 * 1024 * 1024;
  const QByteArray utf8 = source.toUtf8();
  if (utf8.size() > kMaxFormatJsonBytes) {
    if (error)
      *error = quesail::trText(QStringLiteral("JSON 内容超过 4 MB 上限"));
    return false;
  }
  QJsonParseError parseErr{};
  const QJsonDocument doc = QJsonDocument::fromJson(utf8, &parseErr);
  if (parseErr.error != QJsonParseError::NoError || doc.isNull()) {
    if (error) {
      *error = quesail::trText(QStringLiteral("JSON 语法错误（偏移 %1）：%2"))
                   .arg(parseErr.offset)
                   .arg(parseErr.errorString());
    }
    return false;
  }
  QString formatted = QString::fromUtf8(
      doc.toJson(compact ? QJsonDocument::Compact : QJsonDocument::Indented));
  if (!compact && formatted.endsWith(QLatin1Char('\n')))
    formatted.chop(1);

  clearMultiCursors();
  expandAllJsonFolds();
  QTextCursor editCursor = useSelection ? cursor : QTextCursor(document());
  if (!useSelection)
    editCursor.select(QTextCursor::Document);
  editCursor.beginEditBlock();
  editCursor.insertText(formatted);
  editCursor.endEditBlock();
  if (!useSelection) {
    QTextCursor top(document());
    top.setPosition(0);
    setTextCursor(top);
  }
  if (isJsonContext())
    recomputeJsonFolds();
  return true;
}

bool SqlEditor::formatJsonSelectionOrDocument(QString *error) {
  return transformJsonSelectionOrDocument(false, error);
}

bool SqlEditor::minifyJsonSelectionOrDocument(QString *error) {
  return transformJsonSelectionOrDocument(true, error);
}

void SqlEditor::scheduleJsonFolds(int delayMs) {
  jsonFoldTimer_.stop();
  if (!isJsonContext() || largeDocument_ || blockCount() <= 1 || blockCount() > 50000 ||
      document()->characterCount() > 1024 * 1024 + 1) {
    if (!jsonFolds_.isEmpty()) {
      jsonFolds_.clear();
      if (sqlGutter())
        sqlGutter()->update();
    }
    return;
  }
  jsonFoldTimer_.start(qMax(0, delayMs));
}

void SqlEditor::recomputeJsonFolds() {
  if (!isJsonContext() || largeDocument_)
    return;
  jsonFolds_ = quesail::ui::computeJsonFoldRanges(textSnapshot());
  jsonCollapsed_.erase(std::remove_if(jsonCollapsed_.begin(), jsonCollapsed_.end(),
                                      [this](const JsonCollapsedRange &fold) {
                                        return !fold.first.isValid() || !fold.last.isValid() ||
                                               jsonFolds_.value(fold.first.blockNumber(), -1) !=
                                                   fold.last.blockNumber();
                                      }),
                       jsonCollapsed_.end());
  applyJsonFolds();
}

void SqlEditor::applyJsonFolds() {
  const QScopedValueRollback<bool> guard(updatingJsonVisibility_, true);
  jsonCollapsedEnds_.clear();
  for (const JsonCollapsedRange &fold : jsonCollapsed_) {
    if (fold.first.isValid() && fold.last.isValid() &&
        fold.first.blockNumber() < fold.last.blockNumber()) {
      jsonCollapsedEnds_.insert(fold.first.blockNumber(), fold.last.blockNumber());
    }
  }
  if (!jsonHidden_.isEmpty() || !jsonCollapsedEnds_.isEmpty()) {
    for (QTextBlock &block : jsonHidden_) {
      if (block.isValid()) {
        block.setVisible(true);
        block.setLineCount(block.layout() ? qMax(1, block.layout()->lineCount()) : 1);
      }
    }
    jsonHidden_.clear();
    int hiddenThrough = -1;
    for (auto it = jsonCollapsedEnds_.cbegin(); it != jsonCollapsedEnds_.cend(); ++it) {
      const int first = qMax(it.key(), hiddenThrough) + 1;
      for (QTextBlock b = document()->findBlockByNumber(first);
           b.isValid() && b.blockNumber() <= it.value(); b = b.next()) {
        b.setVisible(false);
        b.setLineCount(0);
        jsonHidden_.append(b);
      }
      hiddenThrough = qMax(hiddenThrough, it.value());
    }
    const QTextCursor caret = textCursor();
    if (!caret.hasSelection() && !caret.block().isVisible()) {
      QTextBlock visible = caret.block();
      while (visible.isValid() && !visible.isVisible())
        visible = visible.previous();
      if (visible.isValid())
        setTextCursor(QTextCursor(visible));
    }
    document()->markContentsDirty(0, document()->characterCount());
    if (auto *layout = qobject_cast<QPlainTextDocumentLayout *>(document()->documentLayout())) {
      layout->requestUpdate();
      emit layout->documentSizeChanged(layout->documentSize());
    }
    viewport()->update();
  }
  if (sqlGutter())
    sqlGutter()->update();
}

void SqlEditor::expandAllJsonFolds() {
  if (jsonCollapsed_.isEmpty() && jsonHidden_.isEmpty())
    return;
  jsonCollapsed_.clear();
  applyJsonFolds();
}

void SqlEditor::revealJsonLine(const QTextBlock &block) {
  if (!block.isValid() || block.isVisible() || updatingJsonVisibility_)
    return;
  const int line = block.blockNumber();
  jsonCollapsed_.erase(std::remove_if(jsonCollapsed_.begin(), jsonCollapsed_.end(),
                                      [line](const JsonCollapsedRange &fold) {
                                        return fold.first.blockNumber() < line &&
                                               fold.last.blockNumber() >= line;
                                      }),
                       jsonCollapsed_.end());
  applyJsonFolds();
}

int SqlEditor::jsonFoldAtLine(int line) const {
  if (jsonCollapsedEnds_.contains(line))
    return line;
  auto it = jsonFolds_.upperBound(line);
  while (it != jsonFolds_.cbegin()) {
    --it;
    if (it.value() >= line)
      return it.key();
  }
  return -1;
}

bool SqlEditor::toggleJsonFoldAtLine(int line) {
  if (!isJsonContext())
    return false;
  if (jsonFoldTimer_.isActive()) {
    jsonFoldTimer_.stop();
    recomputeJsonFolds();
  }
  auto active = std::find_if(jsonCollapsed_.begin(), jsonCollapsed_.end(),
                             [line](const JsonCollapsedRange &fold) {
                               return fold.first.blockNumber() == line;
                             });
  if (active != jsonCollapsed_.end()) {
    jsonCollapsed_.erase(active);
  } else {
    const int last = jsonFolds_.value(line, -1);
    if (last <= line)
      return false;
    jsonCollapsed_.append({document()->findBlockByNumber(line),
                           document()->findBlockByNumber(last)});
  }
  applyJsonFolds();
  return true;
}

void SqlEditor::foldAllJsonBlocks() {
  if (!isJsonContext())
    return;
  if (jsonFoldTimer_.isActive()) {
    jsonFoldTimer_.stop();
    recomputeJsonFolds();
  }
  jsonCollapsed_.clear();
  for (auto it = jsonFolds_.cbegin(); it != jsonFolds_.cend(); ++it) {
    jsonCollapsed_.append({document()->findBlockByNumber(it.key()),
                           document()->findBlockByNumber(it.value())});
  }
  applyJsonFolds();
}

void SqlEditor::unfoldAllJsonBlocks() {
  expandAllJsonFolds();
}
