#include "printer_internal.hpp"
#include "quesail/sql/compiler/dialect_printer_traits.hpp"
namespace quesail::sql::compiler::printer_detail {

void Printer::arrayIndexExpression(const ModelStatement &q, const IndexElement &key) {
    if (!nativeMySqlKey() || !hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlMultiValuedIndex))
      fail("多值索引只能按原生 MySQL 方言生成");
    const auto &cast = expression(q, key.expression);
    const bool encoding = cast.kind == ExprKind::Convert && cast.value == "CAST CHARACTER SET";
    if (!key.mysqlExpressionKey || (!encoding && cast.kind != ExprKind::Cast) ||
        !cast.castType || cast.operands.size() != 1 || cast.extraOrEmpty().window || cast.distinct ||
        expression(q, cast.operands.front()).kind == ExprKind::Star ||
        cast.castType->name.size() != 1 || (!cast.castType->nameQuoted.empty() && cast.castType->nameQuoted.front()))
      fail("多值键需要一个有效的 CAST 表达式", DiagnosticCode::InvalidQueryShape);
    std::string charset;
    if (encoding) {
      if (cast.name.size() != 1 || (charset = mySqlLiteralCharacterSet("_" + cast.name.front())).empty())
        fail("多值键的字符集无效", DiagnosticCode::InvalidQueryShape);
    }
    const auto &element = *cast.castType;
    if (const auto *error = mysql_array_index::elementError(asciiUpper(element.name.front()), element,
                                                            charset, key.mysqlArray->explicitInteger))
      fail(error, DiagnosticCode::InvalidQueryShape);
    put("CAST(");
    expr(q, cast.operands.front(), ExpressionRoot::Delimited);
    put(" AS ");
    type(element);
    if (key.mysqlArray->explicitInteger) put(" INTEGER");
    if (encoding) {
      put(" CHARACTER SET ");
      put(charset);
    }
    put(" ARRAY)");
  }

void Printer::indexExpression(const ModelStatement &q, const IndexElement &key, bool parenthesized) {
    if (key.mysqlExpressionKey) {
      if (program.sourceDialect != dialect ||
          !hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlExpressionIndex))
        fail("expression indexes require an explicit mapping to the target engine");
      if (key.prefixLength)
        fail("functional index keys do not accept prefix lengths", DiagnosticCode::InvalidQueryShape);
    }
    const bool wrapped = parenthesized || key.mysqlExpressionKey;
    if (wrapped) put("(");
    if (key.mysqlArray) arrayIndexExpression(q, key);
    else expr(q, key.expression, key.mysqlExpressionKey ? ExpressionRoot::MySqlIndexKey : ExpressionRoot::Default);
    if (wrapped) put(")");
  }

void Printer::tiDbIndexPredicate(const ModelStatement &q, ExprId predicate) {
    if (!dialectPrinterTraits(dialect).isTiDbEngine || !dialectPrinterTraits(program.sourceDialect).isTiDbEngine ||
        !hasFeatureGrammar(program.sourceProfile(), SqlFeature::TiDbPartialIndex))
      fail("TiDB partial indexes require an explicit target index mapping");
    if (!tiDbIndexPredicateParts(predicate, [&](ExprId id) -> const ModelExpression & { return expression(q, id); }))
      fail("invalid TiDB partial index predicate", DiagnosticCode::InvalidQueryShape);
    const auto &value = expression(q, predicate);
    put(" WHERE ");
    expr(q, value.operands.front());
    put(" ");
    put(value.value);
    if (value.kind == ExprKind::Binary) {
      put(" ");
      expr(q, value.operands.back());
    }
  }

void Printer::mysqlDdlDirectives(const ModelDdl &d) {
    if (d.mysqlAlterDirectives.empty()) return;
    const bool index = d.object == ObjectKind::Index;
    if (program.sourceDialect != dialect || !hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlOnlineDdl) ||
        (index && !nativeMySqlKey()))
      fail("在线 DDL 选项需要原数据库方言");
    if (const auto error = mysqlAlterDirectiveError(dialect, {}, d.mysqlAlterDirectives))
      fail(error->message, error->code);
    bool algorithmSeen = false, lockSeen = false;
    for (const auto &directive : d.mysqlAlterDirectives) {
      put(index || (!algorithmSeen && !lockSeen && d.actions.empty() && !d.tableComment) ? " " : ", ");
      if (const auto *algorithm = std::get_if<MySqlAlterAlgorithm>(&directive.value)) {
        const auto value = mysqlAlterAlgorithmName(*algorithm);
        if (value.empty() || (index && (algorithmSeen || *algorithm == MySqlAlterAlgorithm::Instant)))
          fail("无效或重复的 ALGORITHM 选项", DiagnosticCode::InvalidQueryShape);
        algorithmSeen = true;
        put("ALGORITHM = ");
        put(value);
      } else {
        const auto value = mysqlAlterLockName(std::get<MySqlAlterLock>(directive.value));
        if (value.empty() || (index && lockSeen))
          fail("无效或重复的 LOCK 选项", DiagnosticCode::InvalidQueryShape);
        lockSeen = true;
        put("LOCK = ");
        put(value);
      }
    }
  }

void Printer::dorisIndexOptions(const DorisIndexOptions &index) {
    if (!isDorisGrammar(targetExtension) || program.sourceExtension != targetExtension ||
        dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || dialect != program.sourceDialect)
      fail("Doris / SelectDB 索引需要原始数据库方言");
    if (index.type != DorisIndexType::Implicit) {
      const auto method = dorisIndexTypeName(index.type);
      if (!*method) fail("无效的 Doris 索引类型");
      put(" USING ");
      put(method);
    }
    dorisProperties(index.properties, true);
    if (index.comment) {
      put(" COMMENT ");
      literal(*index.comment);
    }
  }

void Printer::starRocksIndexOptions(const StarRocksIndexOptions &index) {
    if (targetExtension != SqlExtension::StarRocks || program.sourceExtension != targetExtension ||
        dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || dialect != program.sourceDialect)
      fail("StarRocks indexes require the original target profile");
    if (index.type != StarRocksIndexType::Implicit) {
      const auto type = starRocksIndexTypeName(index.type);
      if (!*type) fail("invalid StarRocks index type");
      put(" USING ");
      put(type);
      dorisProperties(index.properties, false);
    } else if (!index.properties.empty()) fail("index properties require an explicit USING type");
    if (index.comment) {
      put(" COMMENT ");
      literal(*index.comment);
    }
  }

void Printer::tableIndex(const ModelStatement &q, const BasicTableIndex<std::string> &definition, bool guard) {
    if (definition.mysqlConstraint) {
      if (!nativeMySqlKey() || !definition.unique || guard || definition.mysqlSpecialIndex ||
          (definition.mysqlNameFromConstraint && (!definition.mysqlConstraintName ||
           definition.name != definition.mysqlConstraintName)))
        fail("无法保留 MySQL 唯一约束与索引名称");
      put("CONSTRAINT ");
      if (definition.mysqlConstraintName) {
        identifier(*definition.mysqlConstraintName);
        put(" ");
      }
    }
    if (definition.starRocks || definition.doris) {
      if ((definition.starRocks && (guard || definition.doris)) || definition.unique || !definition.name || definition.keys.size() != 1 ||
          definition.mysqlSpecialIndex || definition.visibility || definition.method != TableIndexMethod::Default ||
          definition.predicate || definition.comment)
        fail("invalid OLAP inline index");
      if (definition.doris) guard = guard || definition.doris->ifNotExists;
      put("INDEX");
    } else {
      if (definition.mysqlSpecialIndex) mysqlSpecialIndexPrefix(*definition.mysqlSpecialIndex);
      put(definition.unique?"UNIQUE KEY":"KEY");
    }
    if (guard) put(" IF NOT EXISTS");
    if (definition.name && !definition.mysqlNameFromConstraint) {
      put(" ");
      identifier(*definition.name);
    }
    put(" (");
    if (definition.keys.empty()) fail("table index has no keys",DiagnosticCode::InvalidQueryShape);
    if (const auto error = mysql_array_index::shapeError(definition.keys)) fail(error->message, error->code);
    separated(definition.keys,[&](const auto &part) {
      indexExpression(q, part);
      if (part.prefixLength) {
        put("(");
        expr(q,part.prefixLength);
        put(")");
      }
      if (part.descending) put(" DESC");
      else if (part.mysqlExplicitAsc) put(" ASC");
    });
    put(")");
    if (definition.doris) dorisIndexOptions(*definition.doris);
    if (definition.starRocks) starRocksIndexOptions(*definition.starRocks);
    if (definition.method!=TableIndexMethod::Default)
      put(definition.method==TableIndexMethod::Btree?" USING BTREE":" USING HASH");
    if (definition.mysqlSpecialIndex) mysqlIndexParser(*definition.mysqlSpecialIndex);
    if (definition.comment) mysqlIndexComment(*definition.comment);
    if (definition.predicate) tiDbIndexPredicate(q, definition.predicate);
    if (definition.visibility) mysqlIndexVisibility(*definition.visibility);
  }

auto Printer::quotedIdentifier(const std::string &name) const -> std::string {
    if (name.empty() || name.find('\0') != std::string::npos)
      fail("invalid empty/NUL identifier", DiagnosticCode::InvalidQueryShape);
    if (name.size() > options.maxBytes)
      fail("identifier exceeds output budget", DiagnosticCode::ResourceLimit);
    const char open = mysql() ? '`' : mssql() ? '[' : '"';
    const char close = mssql() ? ']' : open;
    std::string out(1, open);
    for (char ch : name) {
      if (ch == close)
        out.push_back(close);
      out.push_back(ch);
    }
    out.push_back(close);
    return out;
  }

void Printer::parameter(std::string_view value, bool userVariable) {
    if (userVariable && isCanonicalMySqlUserVariable(value)) {
      put(value);
      return;
    }
    if (value.empty() || std::string_view("?@:$").find(value.front())==std::string_view::npos)
      fail("invalid parameter prefix",DiagnosticCode::InvalidQueryShape);
    for (std::size_t i=1;i<value.size();++i) {
      const auto ch=static_cast<unsigned char>(value[i]);
      if (!((ch>='a' && ch<='z') || (ch>='A' && ch<='Z') ||
            (ch>='0' && ch<='9') || ch=='_' || ch=='$' || ch>=128 ||
            (mssql() && value.front() == '@' && (ch == '#' || ch == '@')) ||
            (userVariable && ((i==1 && ch=='@') || (value[1]=='@' && ch=='.')))))
        fail("invalid parameter spelling",DiagnosticCode::InvalidQueryShape);
    }
    put(value);
  }

void Printer::sqlServerAssignmentHead(const ModelSqlServerScalarAssignment &assignment) {
    if (!mssql() || dialect != program.sourceDialect)
      fail("scalar assignments require Transact-SQL batch semantics");
    const auto operation = sqlServerScalarOperatorName(assignment.operation);
    if (operation.empty()) fail("unrecognized Transact-SQL assignment operator");
    if (const auto local = assignment.localSymbol) {
      if (local >= options.localNames.size() || options.localNames[local].name.empty())
        fail("unresolved SQL Server routine assignment target");
      parameter("@" + options.localNames[local].name);
    } else {
      parameter(assignment.variable.name);
    }
    if (assignment.operation == SqlServerScalarOperator::XmlModify) put(".modify(");
    else put(" " + std::string(operation) + " ");
  }

auto Printer::collationName(const std::vector<std::string> &parts) const -> std::string {
    if (parts.empty() || parts.size() > ((pg() || oracle()) ? 2u : 1u))
      fail("invalid collation name", DiagnosticCode::InvalidQueryShape);
    if (mssql()) {
      const auto &n = parts.front();
      if (n.empty() || (n.front() >= '0' && n.front() <= '9') ||
          n.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_") != std::string::npos)
        fail("SQL Server COLLATE requires an unquoted collation name");
      return n;
    }
    std::string result;
    for (const auto &part : parts) {
      if (!result.empty()) result += '.';
      result += quotedIdentifier(part);
    }
    return result;
  }

auto Printer::numeric(std::string_view value) const -> bool {
    std::size_t i = mssql() && !value.empty() && value.front() == '-' ? 1 : 0, digits = 0;
    while (i < value.size() && value[i] >= '0' && value[i] <= '9') {
      ++i;
      ++digits;
    }
    if (i < value.size() && value[i] == '.') {
      ++i;
      while (i < value.size() && value[i] >= '0' && value[i] <= '9') {
        ++i;
        ++digits;
      }
    }
    if (!digits)
      return false;
    if (i < value.size() && (value[i] == 'e' || value[i] == 'E')) {
      ++i;
      if (i < value.size() && (value[i] == '+' || value[i] == '-'))
        ++i;
      std::size_t start = i;
      while (i < value.size() && value[i] >= '0' && value[i] <= '9')
        ++i;
      if (i == start)
        return false;
    }
    return i == value.size();
  }

void Printer::literal(const std::string &value, bool unicode) {
    const bool postgresEscapeString = pg() && value.find('\\') != std::string::npos;
    if (unicode) {
      if ((!mssql() && !oracle()) || dialect != program.sourceDialect)
        fail("national character literal requires its source dialect");
      put("N");
    } else if (postgresEscapeString) put("E");
    put("'");
    for (char ch : value) {
      if (ch == '\0') {
        if (!mysql() || program.mysqlNoBackslashEscapes)
          fail("NUL literal needs a dialect-specific encoder");
        put("\\0");
      } else if (ch == '\\' && (postgresEscapeString || (mysql() && !program.mysqlNoBackslashEscapes)))
        put("\\\\");
      else {
        if (ch == '\'')
          put("'");
        put(std::string(1, ch));
      }
    }
    put("'");
  }

auto Printer::operatorAllowed(const std::string &op) const -> bool {
    static const std::unordered_set<std::string> operators = {
        "+", "-",  "*",  "/",   "%",  "=",    "<>",   "<",
        ">", "<=", ">=", "AND", "OR", "LIKE", "ILIKE"};
    if (op == "DIV") return mysql();
    if (op == "//") return targetExtension == SqlExtension::DuckDb && program.sourceExtension == targetExtension;
    if (op == "XOR") return mysql();
    if (op == "REGEXP" || op == "NOT REGEXP")
      return mysql() && program.sourceDialect==dialect;
    if (op == "GLOB" || op == "NOT GLOB")
      return sqlite() && program.sourceDialect==dialect;
    if (op == "NOT ILIKE") return pg();
    if (postgresRegexMatchOperator(op) || postgresSimilarMatchOperator(op))
      return pg() && usesCoreSqlGrammar(program.sourceProfile().extension) &&
             program.sourceDialect == dialect;
    if (op == "IS DISTINCT FROM" || op == "IS NOT DISTINCT FROM") return pg() || sqlite() || mssql() || firebird() || trino() || h2(); if (firebird() && (op == "STARTING WITH" || op == "NOT STARTING WITH" || op == "CONTAINING" || op == "NOT CONTAINING" || op == "SIMILAR TO" || op == "NOT SIMILAR TO")) return true;
    return operators.count(op);
  }

auto Printer::sourceWindowMatches(const ModelStatement &q,const WindowSpec &resolved,
                           const std::vector<ExprId> &keys,const WindowSource &source,
                           std::size_t definitionLimit) -> bool {
    if(source.keys>keys.size() || source.specification.partitions>source.keys ||
       source.specification.ordering.size()>source.keys-source.specification.partitions) return false;
    std::size_t slots=source.specification.partitions+source.specification.ordering.size();
    const auto offset=[](WindowBound b){return b==WindowBound::Preceding || b==WindowBound::Following;};
    if(!source.specification.frameUnit.empty()) {
      if(offset(source.specification.start)) ++slots;
      if(source.specification.between && offset(source.specification.end)) ++slots;
    }
    if(slots!=source.keys) return false;
    if(source.reference.empty()) return !source.bare && source.keys==keys.size() && sameWindow(source.specification,resolved);
    const auto last=q.namedWindows.begin()+std::min(definitionLimit,q.namedWindows.size());
    const auto found=std::find_if(q.namedWindows.begin(),last,[&](const auto &w){return w.name==source.reference;});
    if(found==last) return false;
    if(source.bare)
      return !source.keys && sameWindow(found->specification,resolved) && found->keys==keys;
    if(source.specification.partitions || !found->specification.frameUnit.empty() ||
       (!source.specification.ordering.empty() && !found->specification.ordering.empty()) ||
       found->keys.size()!=keys.size()-source.keys || !std::equal(found->keys.begin(),found->keys.end(),keys.begin())) return false;
    auto merged=found->specification;
    if(!source.specification.ordering.empty()) merged.ordering=source.specification.ordering;
    merged.frameUnit=source.specification.frameUnit;merged.between=source.specification.between;
    merged.start=source.specification.start;merged.end=source.specification.end;merged.exclusion=source.specification.exclusion;
    return sameWindow(merged,resolved);
  }

auto Printer::windowSequence(const WindowSpec &spec,
                    const std::vector<ExprId> &keys,const std::string &reference) -> std::vector<ExpressionAction> {
        if (spec.frameUnit == "GROUPS" &&
            (mysql() || mssql() || db2() || dialect == referenceEngineDialect(CoreReferenceEngine::Oracle)))
          fail("GROUPS window frames unavailable in target dialect");
        std::vector<ExpressionAction> sequence;
        if(!reference.empty()) sequence.push_back({0,quotedIdentifier(reference)+" "});
        std::size_t index = 0;
        auto expressionItem = [&] {
          tick();
          if (index >= keys.size())
            fail("missing window operand", DiagnosticCode::InvalidQueryShape);
          sequence.push_back({keys[index++], {}});
        };
        if (spec.partitions) {
          sequence.push_back({0, "PARTITION BY "});
          for (std::size_t i = 0; i < spec.partitions; ++i) {
            if (i)
              sequence.push_back({0, ", "});
            expressionItem();
          }
        }
        if (!spec.ordering.empty()) {
          sequence.push_back({0, spec.partitions ? " ORDER BY " : "ORDER BY "});
          for (std::size_t i = 0; i < spec.ordering.size(); ++i) {
            if (i)
              sequence.push_back({0, ", "});
            expressionItem();
            const auto &order = spec.ordering[i];
            if (order.descending)
              sequence.push_back({0, " DESC"});
            if (!order.descending && order.explicitAscending && (pg() || db2()) && program.sourceDialect == dialect)
              sequence.push_back({0, " ASC"});
            if (!order.nulls.empty()) {
              if ((mysql() || mssql()) ||
                  (order.nulls != "FIRST" && order.nulls != "LAST"))
                fail("invalid window null ordering");
              sequence.push_back({0, " NULLS " + order.nulls});
            }
          }
        }
        auto bound = [&](WindowBound kind) {
          switch (kind) {
          case WindowBound::UnboundedPreceding:
            sequence.push_back({0, "UNBOUNDED PRECEDING"});
            break;
          case WindowBound::CurrentRow:
            sequence.push_back({0, "CURRENT ROW"});
            break;
          case WindowBound::UnboundedFollowing:
            sequence.push_back({0, "UNBOUNDED FOLLOWING"});
            break;
          case WindowBound::Preceding:
          case WindowBound::Following:
            expressionItem();
            sequence.push_back({0, kind == WindowBound::Preceding
                                       ? " PRECEDING"
                                       : " FOLLOWING"});
            break;
          default:
            fail("invalid window frame bound",
                 DiagnosticCode::InvalidQueryShape);
          }
        };
        if (!spec.frameUnit.empty()) {
          if (spec.frameUnit != "ROWS" && spec.frameUnit != "RANGE" &&
              spec.frameUnit != "GROUPS")
            fail("invalid window frame unit",
                 DiagnosticCode::InvalidQueryShape);
          sequence.push_back(
              {0, (spec.partitions || !spec.ordering.empty() ? " " : "") +
                      spec.frameUnit + " "});
          if (spec.between)
            sequence.push_back({0, "BETWEEN "});
          bound(spec.start);
          if (spec.between) {
            sequence.push_back({0, " AND "});
            bound(spec.end);
          }
        }
        if(static_cast<unsigned>(spec.exclusion)>static_cast<unsigned>(WindowExclusion::Ties))
          fail("invalid window exclusion",DiagnosticCode::InvalidQueryShape);
        if(spec.exclusion!=WindowExclusion::None) {
          if(spec.frameUnit.empty())fail("window exclusion requires a frame",DiagnosticCode::InvalidQueryShape);
          if(dialect!=referenceEngineDialect(CoreReferenceEngine::Postgres) && !dialectPrinterTraits(dialect).isSqliteEngine)fail("window EXCLUDE is unavailable in target dialect");
          sequence.push_back({0,std::string(" EXCLUDE ")+windowExclusionName(spec.exclusion)});
        }
        if (index != keys.size())
          fail("unexpected window operand", DiagnosticCode::InvalidQueryShape);
        return sequence;
  }

void Printer::namedWindowClause(const ModelStatement &q) {
    if(!pg() || program.sourceDialect!=referenceEngineDialect(CoreReferenceEngine::Postgres) || q.namedWindows.empty()) return;
    put(" WINDOW ");
    for(std::size_t i=0;i<q.namedWindows.size();++i) {
      tick();if(i) put(", ");const auto &w=q.namedWindows[i];
      identifier(w.name);put(" AS (");
      auto spec=w.specification;auto keys=w.keys;std::string reference;
      if(w.source && !w.source->bare && sourceWindowMatches(q,w.specification,w.keys,*w.source,i)) {
        spec=w.source->specification;reference=w.source->reference;
        keys.erase(keys.begin(),keys.end()-w.source->keys);
      }
      for(const auto &action:windowSequence(spec,keys,reference)) {
        if(action.id) expr(q,action.id);else put(action.text);
      }
      put(")");
    }
  }

void Printer::statement(QueryId id, std::size_t outerLocks, const ModelDdl *into) {
    tick();
    if (active.size() >= options.maxNesting ||
        std::find(active.begin(), active.end(), id) != active.end())
      fail("cyclic or excessive query nesting", DiagnosticCode::ResourceLimit);
    const auto &q = query(id);
    if (into && (q.kind != StatementKind::Select || q.distinctSelection || q.valuesQuery ||
                 q.tableQuery != TableQuerySyntax::None || q.ext().mySqlQueryGroup || q.ext().h2TableCall ||
                 (!q.setOperation && q.projections.empty())))
      fail("expected a SELECT projection for INTO", DiagnosticCode::InvalidQueryShape);
    const auto oldOrigin = origin;
    origin = q.origin;
    if (targetExtension == SqlExtension::PrestoSql && (q.kind == StatementKind::Update ||
        q.kind == StatementKind::Merge || q.kind == StatementKind::Truncate))
      fail("this statement is unavailable in PrestoSQL 350", DiagnosticCode::UnsupportedVersion);
    if (active.empty() && !usesCoreSqlGrammar(targetExtension)) {
      const DialectProfile target{dialect, targetExtension};
      const bool tableGroup = q.ddl && q.ddl->object == ObjectKind::TableGroup &&
          hasFeatureGrammar(target, SqlFeature::OceanBaseTableGroup) &&
          (q.kind == StatementKind::Create || q.kind == StatementKind::Alter || q.kind == StatementKind::Drop);
      // Keep the general OceanBase query emitter gated. Only the plain
      // sequence projection over DUAL has a same-profile round trip here.
      const bool oceanBaseSequenceRead = targetExtension == SqlExtension::OceanBaseOracle &&
          q.kind == StatementKind::Select && !q.selectInto && !q.setOperation && !q.where && !q.hierarchy &&
          q.ctes.empty() && q.tables.size() == 1 && q.tables.front().name == std::vector<std::string>{"DUAL"} &&
          !q.tables.front().query && !q.projections.empty() &&
          std::all_of(q.projections.begin(), q.projections.end(), [&](const auto &field) {
            return expression(q, field.expression).kind == ExprKind::OracleSequenceValue;
          });
      const bool synonymDdl = q.kind == StatementKind::OracleSynonym &&
          hasFeatureGrammar(target, SqlFeature::OracleSynonym);
      const bool oceanBaseOracleDdl = targetExtension == SqlExtension::OceanBaseOracle && q.ddl &&
          (q.ddl->object == ObjectKind::Table || q.ddl->object == ObjectKind::Sequence) &&
          (q.kind == StatementKind::Create || q.kind == StatementKind::Alter || q.kind == StatementKind::Drop);
      const bool macro = q.ddl && q.ddl->duckDbMacro && hasFeatureGrammar(target, SqlFeature::DuckDbMacros) &&
          (q.kind == StatementKind::Create || q.kind == StatementKind::Drop);
      const bool duckDbInspection = targetExtension == SqlExtension::DuckDb &&
          q.kind == StatementKind::Inspect && q.inspection &&
          (q.inspection->kind == InspectionKind::DuckDbSummarize ||
           q.inspection->kind == InspectionKind::Describe);
      const bool duckDbTimeZoneSelect = targetExtension == SqlExtension::DuckDb && q.kind == StatementKind::Select &&
          q.tables.empty() && q.ctes.empty() && !q.selectInto && !q.where && !q.having && !q.qualify &&
          !q.setOperation && !q.valuesQuery && !q.projections.empty() &&
          std::all_of(q.projections.begin(), q.projections.end(), [&](const auto &field) {
            return expression(q, field.expression).kind == ExprKind::AtTimeZone;
          }) && std::none_of(q.expressions.begin(), q.expressions.end(), [](const auto &value) { return value.query; });
      const bool openGaussQuery = targetExtension == SqlExtension::OpenGauss &&
          (q.kind == StatementKind::Select || q.kind == StatementKind::Insert);
      const bool openGaussDatabase = targetExtension == SqlExtension::OpenGauss &&
          q.ddl && q.ddl->object == ObjectKind::Database &&
          (q.kind == StatementKind::Create || q.kind == StatementKind::Alter || q.kind == StatementKind::Drop);
      const bool cockroachStatement = targetExtension == SqlExtension::CockroachDb &&
          (q.kind == StatementKind::Select || q.kind == StatementKind::Transaction ||
           ((q.kind == StatementKind::Insert || q.kind == StatementKind::Update || q.kind == StatementKind::Delete) &&
            ((q.targetReference && q.targetReference->cockroachHints) ||
             std::any_of(q.tables.begin(), q.tables.end(), [](const auto &table) { return bool(table.cockroachHints); }))) ||
           q.ext().cockroachUpsert || q.ext().cockroachReturningNothing || q.ext().cockroachExplain ||
           (q.ddl && q.ddl->object == ObjectKind::Index &&
            (q.kind == StatementKind::Create || (q.ddl->cockroachIndex &&
             (q.kind == StatementKind::Drop || q.kind == StatementKind::Alter || q.kind == StatementKind::Comment)))));
      const bool yugabyteStatement = targetExtension == SqlExtension::YugabyteDb &&
          (q.ext().postgresExplain || q.kind == StatementKind::Select || q.kind == StatementKind::Transaction ||
           (q.ddl && q.ddl->object == ObjectKind::Type));
      const bool damengStatement = dameng() &&
          (q.kind == StatementKind::Select || q.kind == StatementKind::Insert ||
           q.kind == StatementKind::Update || q.kind == StatementKind::Delete || q.kind == StatementKind::LockTable ||
           q.kind == StatementKind::Transaction || q.kind == StatementKind::Call || q.ext().damengIdentityInsert ||
           (q.ext().oracleRoutineAlter && q.ext().oracleRoutineAlter->object == OracleRoutineObject::Trigger) ||
           (q.ddl && (q.ddl->object == ObjectKind::Table || q.ddl->object == ObjectKind::View ||
                      q.ddl->object == ObjectKind::MaterializedView || q.ddl->object == ObjectKind::Index || q.ddl->object == ObjectKind::Sequence)));
      const bool dorisIndex = isDorisGrammar(targetExtension) && q.ddl && !q.source &&
          q.ddl->object == ObjectKind::Index && !q.ddl->indexedTable.empty() &&
          ((q.kind == StatementKind::Create && q.ddl->dorisIndex && q.ddl->keys.size() == 1 && !q.ddl->unique) ||
           (q.kind == StatementKind::Drop && q.ddl->names.size() == 1));
      const bool dorisColumns = isDorisGrammar(targetExtension) && q.ddl && q.ddl->object == ObjectKind::Table &&
          !q.source && !q.ddl->partition && !q.ddl->partitionOperation &&
          ((q.kind == StatementKind::Create && !q.ddl->definitions.empty() &&
            (q.ddl->engine.empty() || asciiUpper(q.ddl->engine) == "OLAP")) ||
           (q.kind == StatementKind::Alter && !q.ddl->actions.empty() &&
            std::all_of(q.ddl->actions.begin(), q.ddl->actions.end(), [](const auto &action) {
              return action.kind == AlterKind::AddColumn || action.kind == AlterKind::ModifyColumn ||
                     action.kind == AlterKind::DropColumn || action.kind == AlterKind::DorisColumnOrder ||
                     (action.kind == AlterKind::AddIndex && action.index && action.index->doris) ||
                     action.kind == AlterKind::DropIndex;
            })));
      const bool starRocksDdl = targetExtension == SqlExtension::StarRocks &&
          program.sourceExtension == targetExtension && q.ddl && !q.source &&
          ((q.ddl->object == ObjectKind::Index &&
            ((q.kind == StatementKind::Create && q.ddl->starRocksIndex && q.ddl->keys.size() == 1) ||
             (q.kind == StatementKind::Drop && !q.ddl->indexedTable.empty()))) ||
           (q.ddl->object == ObjectKind::Table && !q.ddl->partition && !q.ddl->partitionOperation &&
            ((q.kind == StatementKind::Create && !q.ddl->definitions.empty() &&
              (q.ddl->engine.empty() || asciiUpper(q.ddl->engine) == "OLAP") &&
              (!q.ddl->tableIndexes.empty() ||
               std::any_of(q.ddl->definitions.begin(), q.ddl->definitions.end(), [](const auto &column) {
                 return column.type.arrayDimensions || column.type.structured;
               })) && q.ddl->constraints.empty() &&
              q.ddl->mysqlStorageOptions.empty() && q.ddl->collation.empty() &&
              std::all_of(q.ddl->tableIndexes.begin(), q.ddl->tableIndexes.end(),
                          [](const auto &index) { return bool(index.starRocks); })) ||
             (q.kind == StatementKind::Alter && !q.ddl->actions.empty() &&
              std::all_of(q.ddl->actions.begin(), q.ddl->actions.end(), [](const auto &action) {
                return (action.kind == AlterKind::AddIndex && action.index && action.index->starRocks) ||
                       action.kind == AlterKind::DropIndex;
              })))));
      const bool olapInspection = isOlapExtension(targetExtension) && q.kind == StatementKind::Inspect &&
          q.inspection && (olapShowListing(q.inspection->kind, targetExtension) ||
           q.inspection->kind == InspectionKind::Describe ||
           (q.inspection->kind == InspectionKind::CreateDefinition &&
            (q.inspection->object == InspectionObject::Table || q.inspection->object == InspectionObject::View ||
             q.inspection->object == InspectionObject::Database || q.inspection->object == InspectionObject::Catalog ||
             (isDorisGrammar(targetExtension) &&
              (q.inspection->dorisFunction || q.inspection->object == InspectionObject::Procedure)))));
      const bool olapViewDefinition = isOlapExtension(targetExtension) &&
          ((q.kind == StatementKind::Inspect && q.inspection &&
            q.inspection->object == InspectionObject::MaterializedView &&
            (q.inspection->kind == InspectionKind::CreateDefinition ||
             (targetExtension == SqlExtension::StarRocks &&
              (q.inspection->kind == InspectionKind::StarRocksMaterializedViews ||
               q.inspection->kind == InspectionKind::StarRocksMaterializedViewJobs)))) ||
           (q.kind == StatementKind::Drop && q.ddl && q.ddl->object == ObjectKind::MaterializedView) ||
           (targetExtension == SqlExtension::StarRocks && q.ddl && q.ddl->object == ObjectKind::MaterializedView &&
            q.ddl->olap && q.ddl->olap->view && (q.kind == StatementKind::Create ||
            q.kind == StatementKind::Alter || q.kind == StatementKind::RefreshMaterializedView)));
      const bool prestoStatement = targetExtension == SqlExtension::PrestoSql && program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Trino) &&
          (q.kind == StatementKind::Select || q.kind == StatementKind::Insert || q.kind == StatementKind::Delete ||
           q.kind == StatementKind::Call || q.kind == StatementKind::Transaction || q.ext().trinoSession ||
           q.inspection || q.ext().trinoExplain || q.prepared || (q.ddl &&
               (q.ddl->object == ObjectKind::Table || q.ddl->object == ObjectKind::View ||
                q.ddl->object == ObjectKind::Schema || q.ddl->object == ObjectKind::MaterializedView)));
      if (!prestoStatement && (program.sourceDialect != dialect || program.sourceExtension != targetExtension ||
          (!q.ext().oceanBaseExplain && !q.ext().damengExplain && !damengStatement && !tableGroup && !synonymDdl && !oceanBaseOracleDdl && !oceanBaseSequenceRead &&
           !macro && !duckDbInspection && !duckDbTimeZoneSelect && !openGaussQuery && !openGaussDatabase &&
           !cockroachStatement && !yugabyteStatement && !olapViewDefinition && !olapInspection &&
           !dorisColumns && !dorisIndex && !starRocksDdl && !dorisCastProjection(q) &&
           !(q.kind == StatementKind::Explain && q.ext().mysqlExplain && q.ext().mysqlExplain->olap && isOlapExtension(targetExtension)) &&
           !(q.ext().dorisIndexPolicy && q.ext().dorisIndexPolicy->validFor(q.kind, targetExtension)) &&
           !(q.ext().dorisIndexBuild && q.ext().dorisIndexBuild->validFor(q.kind, targetExtension)) &&
           !(q.kind == StatementKind::OlapMetadataRefresh && q.ext().olapRefresh && isOlapExtension(targetExtension)) &&
           !(q.kind == StatementKind::UseSchema && q.ext().olapNamespace && isOlapExtension(targetExtension)))))
        fail("the target compatibility profile has no verified emitter for this statement");
    }
    if (!q.ext().clickHouseScalars.empty() || q.prewhere || (q.qualify && (!h2() || program.sourceDialect != dialect)) ||
        q.limitBy || (q.groupByAll && (!oracle() || program.sourceDialect != dialect)) ||
        q.ext().clickHouseInterpolation || q.ext().clickHouseSettings || q.ext().clickHouseOutput ||
        std::any_of(q.relations.begin(), q.relations.end(), [](const auto &r) { return bool(r.clickHouseJoin); }) ||
        std::any_of(q.orderBy.begin(), q.orderBy.end(), [](const auto &item) {
          return bool(item.clickHouseFill);
        }) ||
        std::any_of(q.tables.begin(), q.tables.end(), [](const auto &table) { return table.finalRead || table.clickHouseSampling; }))
      fail("target has no proven mapping for the source query modifier");
    if (q.ext().db2Read && (!db2() || program.sourceDialect != dialect || q.kind != StatementKind::Select))
      fail("Db2 isolation, cursor and optimization clauses have no proven target mapping");
    if (q.ext().db2WriteIsolation &&
        (!db2() || program.sourceDialect != dialect || !q.ext().db2WriteIsolation->level ||
         (q.kind != StatementKind::Insert && q.kind != StatementKind::Update &&
          q.kind != StatementKind::Delete && q.kind != StatementKind::Merge)))
      fail("Db2 write isolation requires a native INSERT, UPDATE, DELETE or MERGE");
    if (db2() && q.kind == StatementKind::Select && !q.from && !q.setOperation && !q.valuesQuery)
      fail("Db2 SELECT requires a FROM relation; a FROM-less query needs an explicit rewrite");
    if (db2() && (q.insertSource == InsertSource::DefaultValues ||
                  ((q.kind == StatementKind::Update || q.kind == StatementKind::Delete) && q.sourceFrom)))
      fail("target Db2 requires an explicit rewrite of this write statement");
    if (!q.rowLocks.empty() &&
        (dialect != program.sourceDialect || program.sourceExtension != targetExtension ||
         (!mysql() && !pg() && !oracle() && !h2()) || (q.setOperation && !h2() && (!mysql() || dialect == referenceEngineDialect(CoreReferenceEngine::MySql))) ||
         (q.valuesQuery && dialect != referenceEngineDialect(CoreReferenceEngine::MySql)) || q.kind != StatementKind::Select))
      fail("cannot generate row locking for the target dialect or statement");
    const auto emittedLocks = q.setOperation || q.ext().mySqlQueryGroup ? mySqlRowLockSuffixCount(q) : q.rowLocks.size();
    if (!q.distinctOn.empty() && (!q.distinct || q.kind != StatementKind::Select ||
                                 q.setOperation || q.valuesQuery))
      fail("invalid DISTINCT ON query shape", DiagnosticCode::InvalidQueryShape);
    if (q.ext().sqlServerOutput && (q.kind != StatementKind::Select || q.valuesQuery))
      fail("FOR output requires a SELECT query", DiagnosticCode::InvalidQueryShape);
    if (q.ext().mysqlFileOutput) {
      const auto &output = *q.ext().mysqlFileOutput;
      if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect)
        fail("SELECT INTO file output requires native MySQL file semantics");
      if (q.kind != StatementKind::Select || q.selectInto ||
          (!q.setOperation && output.placement == MySqlFileOutputPlacement::Projection &&
           (q.valuesQuery || q.tableQuery != TableQuerySyntax::None)) ||
          (output.placement == MySqlFileOutputPlacement::BeforeLock && !emittedLocks) ||
          (output.dumpFile && (!output.format.delimiters.empty() || output.format.characterSet)))
        fail("invalid MySQL file output shape", DiagnosticCode::InvalidQueryShape);
    }
    if (q.ext().mysqlSelectInto) {
      const auto &into = *q.ext().mysqlSelectInto;
      if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect)
        fail("SELECT INTO variables require native MySQL assignment semantics");
      if (q.kind != StatementKind::Select || q.selectInto || q.ext().mysqlFileOutput || into.targets.empty() ||
          (!q.setOperation && into.placement == MySqlIntoPlacement::Projection &&
           (q.valuesQuery || q.tableQuery != TableQuerySyntax::None)) ||
          (into.placement == MySqlIntoPlacement::BeforeLock && !emittedLocks))
        fail("invalid MySQL SELECT INTO variable destination", DiagnosticCode::InvalidQueryShape);
    }
    if (q.hierarchy && (!oracle() || program.sourceDialect != dialect || !q.hierarchy->connectBy ||
                        q.kind != StatementKind::Select || q.setOperation || !q.from))
      fail("Oracle hierarchical clauses require a native SELECT query block", DiagnosticCode::InvalidQueryShape);
    active.push_back(id);
    const bool mariaDbRecordFieldWidth = q.selectInto && q.selectInto->mariaDbRecordFieldWidth &&
        dialect == referenceEngineDialect(CoreReferenceEngine::MariaDb) && program.sourceDialect == dialect &&
        q.selectInto->fields.size() == 1 && q.selectInto->fields.front().target == 0;
    if (q.selectInto && (q.kind != StatementKind::Select || q.setOperation || q.valuesQuery ||
        q.tableQuery != TableQuerySyntax::None || q.selectInto->targets.empty() ||
        (q.selectInto->recordTarget || mariaDbRecordFieldWidth ? q.selectInto->targets.size() != 1
                                                               : q.selectInto->targets.size() != q.projections.size()) ||
        (pg() && q.selectInto->mode == SelectIntoMode::SingleRowOrUnchanged) ||
        (oracle() && q.selectInto->mode != SelectIntoMode::ExactlyOne) ||
        ((mysql() || firebird()) && q.selectInto->mode != SelectIntoMode::SingleRowOrUnchanged) ||
        (firebird() && !q.context.firebirdPsql) ||
        (!pg() && !oracle() && !mysql() && !firebird())))
      fail("invalid SELECT INTO assignment for target dialect", DiagnosticCode::InvalidQueryShape);
    if (q.limitUnit == RowLimitUnit::Percent) {
      const bool oraclePercentage = oracle() && program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Oracle) &&
          q.kind == StatementKind::Select && (q.limitSyntax == LimitSyntax::Fetch ||
          (dameng() && q.limitSyntax == LimitSyntax::Top));
      const bool sqlServerPercentage = mssql() && targetExtension == SqlExtension::None &&
          dialectPrinterTraits(program.sourceProfile()).isExactSqlServerProfile && q.limitSyntax == LimitSyntax::Top &&
          !q.offset;
      if (!q.limit || (!oraclePercentage && !sqlServerPercentage))
        fail("percentage pagination requires native row-limit semantics");
    }
    if (q.limitWithTies && (q.kind != StatementKind::Select || !q.limit ||
        (q.orderBy.empty() && !oracle()) || (!pg() && !oracle() && !h2() && !trino() &&
         (!mssql() || q.offset || q.setOperation))))
      fail("target cannot express this WITH TIES row limit");
    if (!q.ctes.empty()) {
      put(q.recursiveWith ? "WITH RECURSIVE " : "WITH ");
      separated(q.ctes, [&](const auto &cte) {
        if (query(cte.query).kind!=StatementKind::Select &&
            (!pg() || program.sourceDialect!=referenceEngineDialect(CoreReferenceEngine::Postgres)))
          fail("target cannot represent a PostgreSQL data-modifying CTE");
        identifier(cte.name);
        if (!cte.columns.empty()) {
          put(" (");
          separated(cte.columns, [&](const auto &n) { identifier(n); });
          put(")");
        }
        put(" AS ");
        if (cte.materialization != CteMaterialization::Default) {
          if (program.sourceDialect != dialect || (!pg() && !dialectPrinterTraits(dialect).isSqliteEngine))
            fail("target cannot preserve this CTE materialization directive");
          switch (cte.materialization) {
          case CteMaterialization::Materialized: put("MATERIALIZED "); break;
          case CteMaterialization::NotMaterialized: put("NOT MATERIALIZED "); break;
          default: fail("invalid CTE materialization directive", DiagnosticCode::InvalidQueryShape);
          }
        }
        put("(");
        statement(cte.query);
        put(")");
        if ((cte.search || cte.cycle) && (!pg() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || !q.recursiveWith))
          fail("CTE SEARCH and CYCLE require native PostgreSQL recursive traversal semantics");
        if (cte.search) {
          const auto &search = *cte.search;
          put(search.order == CteSearchOrder::DepthFirst ? " SEARCH DEPTH FIRST BY " : " SEARCH BREADTH FIRST BY ");
          separated(search.keys, [&](const auto &key) { identifier(key); });
          put(" SET ");
          identifier(search.sequenceColumn);
        }
        if (cte.cycle) {
          const auto &cycle = *cte.cycle;
          put(" CYCLE ");
          separated(cycle.keys, [&](const auto &key) { identifier(key); });
          put(" SET ");
          identifier(cycle.markColumn);
          if (cycle.markValue && cycle.defaultValue) {
            put(" TO ");
            expr(q, cycle.markValue);
            put(" DEFAULT ");
            expr(q, cycle.defaultValue);
          }
          put(" USING ");
          identifier(cycle.pathColumn);
        }
      });
      put(" ");
    }
    switch (q.kind) {
    case StatementKind::TiDbRecovery: {
      if (!dialectPrinterTraits(dialect).isTiDbEngine || program.sourceDialect != dialect || !q.ext().tiDbRecovery)
        fail("recovery requires the original TiDB DDL history semantics");
      using Action = TiDbRecoveryAction;
      const auto &command = *q.ext().tiDbRecovery;
      const bool byJob = command.action == Action::RecoverJob;
      const bool recover = byJob || command.action == Action::RecoverTable;
      if ((byJob && (!command.job || !command.historicalName.empty())) ||
          (!recover && command.job) || (recover && command.newName) ||
          (command.job && *command.job > static_cast<std::uint64_t>(INT64_MAX)))
        fail("invalid TiDB recovery command arguments", DiagnosticCode::InvalidQueryShape);
      put(tiDbRecoveryName(command.action));
      if (command.action != Action::RecoverJob) {
        if (command.historicalName.empty() || command.historicalName.size() >
            (command.action == Action::FlashbackDatabase ? 1u : 2u))
          fail("invalid historical recovery name", DiagnosticCode::InvalidQueryShape);
        put(" ");
        name(command.historicalName);
      }
      if (command.job) put(" " + std::to_string(*command.job));
      if (command.newName) {
        put(" TO ");
        identifier(*command.newName);
      }
      break;
    }
    case StatementKind::TiDbIndexAdvisor: {
      if (!dialectPrinterTraits(dialect).isTiDbEngine || program.sourceDialect != dialect || !q.ext().tiDbIndexAdvisor)
        fail("the index advisor requires native TiDB workload and settings semantics");
      const auto &command = *q.ext().tiDbIndexAdvisor;
      const auto action = tiDbAdvisorActionName(command.action);
      if (action.empty() || (command.action != TiDbAdvisorAction::Run && command.queryText) ||
          (command.action == TiDbAdvisorAction::Show && !command.options.empty()) ||
          (command.action == TiDbAdvisorAction::Set && command.options.empty()))
        fail("invalid TiDB index advisor action or arguments", DiagnosticCode::InvalidQueryShape);
      put("RECOMMEND INDEX ");
      put(action);
      if (command.queryText) {
        const auto &text = expression(q, command.queryText);
        if (text.kind != ExprKind::String)
          fail("TiDB index advisor FOR expects quoted SQL text", DiagnosticCode::InvalidQueryShape);
        put(" FOR ");
        literal(text.value);
      }
      if (!command.options.empty()) put(command.action == TiDbAdvisorAction::Run ? " WITH " : " ");
      bool comma = false;
      for (const auto &option : command.options) {
        const auto name = tiDbAdvisorOptionName(option.kind);
        if (name.empty() || (option.kind == TiDbAdvisorOptionKind::Timeout) != std::holds_alternative<std::string>(option.value))
          fail("invalid TiDB index advisor option", DiagnosticCode::InvalidQueryShape);
        if (comma) put(", ");
        comma = true;
        put(name);
        put(" = ");
        if (const auto *duration = std::get_if<std::string>(&option.value))
          literal(*duration);
        else
          put(std::to_string(std::get<std::uint64_t>(option.value)));
      }
      break;
    }
    case StatementKind::Explain: {
      if (q.ext().db2Explain) {
        const auto &explain = *q.ext().db2Explain;
        if (!db2() || program.sourceDialect != dialect || !q.source || !db2ExplainStatementKind(query(q.source).kind))
          fail("Db2 EXPLAIN requires its native planner and a supported SQL statement");
        put("EXPLAIN ");
        switch (explain.plan) {
        case Db2ExplainPlan::Selection: put("PLAN SELECTION"); break;
        case Db2ExplainPlan::All: put("ALL"); break;
        case Db2ExplainPlan::Plan: put("PLAN"); break;
        }
        switch (explain.snapshot) {
        case Db2ExplainSnapshot::None: break;
        case Db2ExplainSnapshot::Include: put(" WITH SNAPSHOT"); break;
        case Db2ExplainSnapshot::Only: put(" FOR SNAPSHOT"); break;
        }
        if (explain.reoptOnce) put(" WITH REOPT ONCE");
        if (explain.queryNumber) {
          if (!*explain.queryNumber || *explain.queryNumber > 2147483647u)
            fail("invalid Db2 EXPLAIN query number", DiagnosticCode::InvalidQueryShape);
          put(" SET QUERYNO = " + std::to_string(*explain.queryNumber));
        }
        if (explain.queryTag) {
          if (explain.queryTag->size() > 20 || explain.queryTag->find('\0') != std::string::npos)
            fail("invalid Db2 EXPLAIN query tag", DiagnosticCode::InvalidQueryShape);
          put(" SET QUERYTAG = ");
          literal(*explain.queryTag);
        }
        put(" FOR ");
        statement(q.source);
        break;
      }
      if (q.ext().trinoExplain) {
        if (!trino() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Trino) || !q.source)
          fail("Trino EXPLAIN requires the native planner and a source statement");
        const auto &explain = *q.ext().trinoExplain;
        if (const auto error = trinoExplainError(explain, targetExtension); !error.empty())
          fail(std::string(error), DiagnosticCode::InvalidQueryShape);
        put(explain.analyze ? "EXPLAIN ANALYZE " : "EXPLAIN ");
        if (explain.verbose) put("VERBOSE ");
        if (!explain.options.empty()) {
          put("(");
          separated(explain.options, [&](const TrinoExplainOption &option) {
            const auto name = trinoExplainOptionName(option.value);
            if (name.empty()) fail("invalid Trino EXPLAIN option", DiagnosticCode::InvalidQueryShape);
            put(std::holds_alternative<TrinoExplainType>(option.value) ? "TYPE " : "FORMAT ");
            put(name);
          });
          put(") ");
        }
        statement(q.source);
        break;
      }
      if (q.ext().damengExplain) {
        const auto &command = *q.ext().damengExplain;
        if (targetExtension != SqlExtension::Dameng || program.sourceExtension != targetExtension || !q.source ||
            (command.planName && !command.structured) ||
            (command.structured && query(q.source).kind == StatementKind::Merge))
          fail("Dameng EXPLAIN requires its native execution-plan form");
        put("EXPLAIN ");
        if (command.planName) {
          put("AS ");
          identifier(*command.planName);
          put(" ");
        }
        if (command.structured) put("FOR ");
        statement(q.source);
        break;
      }
      if (q.ext().oceanBaseExplain) {
        if (program.sourceDialect != dialect || program.sourceExtension != targetExtension ||
            !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::OceanBaseExplainNative) || !q.source)
          fail("OceanBase EXPLAIN requires the source tenant mode");
        const auto &command = *q.ext().oceanBaseExplain;
        put("EXPLAIN ");
        if (!command.into.empty()) {
          if (command.into.size() > 2) fail("invalid OceanBase EXPLAIN destination");
          put("INTO ");
          name(command.into);
          put(" ");
        }
        if (command.statementId) {
          put("SET STATEMENT_ID = ");
          literal(*command.statementId);
          put(" ");
        }
        const auto mode = oceanBaseExplainModeName(command.mode);
        if (!mode.empty()) { put(mode); put(" "); }
        const auto pretty = oceanBaseExplainPrettyName(command.pretty);
        if (!pretty.empty()) { put(pretty); put(" "); }
        statement(q.source);
        break;
      }
      if (q.ext().cockroachExplain) {
        if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::CockroachExplain) ||
            program.sourceExtension != targetExtension || !q.source)
          fail("CockroachDB EXPLAIN requires the original product profile and a source statement");
        const auto &explain = *q.ext().cockroachExplain;
        if (const auto error = cockroachExplainError(explain); !error.empty())
          fail(std::string(error), DiagnosticCode::InvalidQueryShape);
        put(explain.analyze ? "EXPLAIN ANALYZE " : "EXPLAIN ");
        auto options = cockroachExplainFlagNames(explain);
        if (const auto mode = cockroachExplainModeName(explain.mode); !mode.empty())
          options.insert(options.begin(), mode);
        if (!options.empty()) {
          put("(");
          separated(options, [&](std::string_view option) { put(option); });
          put(") ");
        }
        if (explain.mode == CockroachExplainMode::Fingerprint) {
          if (!explain.fingerprintSource || explain.fingerprintSource->empty())
            fail("EXPLAIN (FINGERPRINT) requires the original statement text", DiagnosticCode::InvalidQueryShape);
          put(*explain.fingerprintSource);
        } else {
          statement(q.source);
        }
        break;
      }
      if (q.ext().mysqlExplain && q.ext().mysqlExplain->olap) {
        const auto &command = *q.ext().mysqlExplain;
        const auto &plan = *command.olap;
        const auto *option = detail::olapExplainOption(plan.mode);
        if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect ||
            !isOlapExtension(targetExtension) || program.sourceExtension != targetExtension)
          fail("执行计划必须使用源数据库的方言");
        if (command.format || command.intoVariable || command.schema || command.connection ||
            command.analyze != (plan.mode == OlapExplainMode::Analyze) ||
            (plan.mode != OlapExplainMode::Default && (!option || !option->available(targetExtension))) ||
            (plan.process && (!option || !option->acceptsProcess(targetExtension))) || !q.source ||
            query(q.source).replaceExisting || !detail::olapExplainSource(plan.mode, query(q.source).kind))
          fail("无效的执行计划模式或目标语句", DiagnosticCode::InvalidQueryShape);
        put("EXPLAIN ");
        if (option) {
          put(option->word);
          put(" ");
          if (option->requiresPlan(targetExtension)) put("PLAN ");
          if (plan.process) put("PROCESS ");
        }
        statement(q.source);
        break;
      }
      if (q.ext().mysqlExplain) {
        if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect ||
            program.sourceExtension != SqlExtension::None)
          fail("MySQL EXPLAIN requires the source MySQL plan semantics");
        const auto &explain = *q.ext().mysqlExplain;
        const auto kind = q.source ? query(q.source).kind : StatementKind::Explain;
        if ((explain.connection && (q.source || explain.analyze || explain.schema || explain.intoVariable)) ||
            (!explain.connection && kind != StatementKind::Select && kind != StatementKind::Insert &&
             kind != StatementKind::Update && kind != StatementKind::Delete) ||
            (explain.analyze && explain.format == MySqlExplainFormat::Traditional) ||
            (explain.intoVariable && (explain.analyze || explain.format != MySqlExplainFormat::Json ||
             explain.intoVariable->size() < 2 || explain.intoVariable->front() != '@' || (*explain.intoVariable)[1] == '@')))
          fail("invalid MySQL EXPLAIN statement", DiagnosticCode::InvalidQueryShape);
        put(explain.analyze ? "EXPLAIN ANALYZE " : "EXPLAIN ");
        if (explain.format) {
          const auto format = mySqlExplainFormatName(*explain.format);
          if (format.empty()) fail("invalid MySQL EXPLAIN format", DiagnosticCode::InvalidQueryShape);
          put("FORMAT = ");
          put(format);
          put(" ");
        }
        if (explain.intoVariable) {
          put("INTO ");
          parameter(*explain.intoVariable, true);
          put(" ");
        }
        if (explain.schema) {
          put("FOR SCHEMA ");
          identifier(*explain.schema);
          put(" ");
        }
        if (explain.connection)
          put("FOR CONNECTION " + std::to_string(*explain.connection));
        else
          statement(q.source);
        break;
      }
      if (q.ext().tiDbExplain) {
        if (!dialectPrinterTraits(dialect).isTiDbEngine || program.sourceDialect != dialect)
          fail("TiDB EXPLAIN requires the native plan semantics");
        const auto &explain = *q.ext().tiDbExplain;
        put(explain.analyze ? "EXPLAIN ANALYZE " : "EXPLAIN ");
        if (explain.format) {
          const auto format = tiDbExplainFormatName(*explain.format);
          if (format.empty()) fail("invalid TiDB EXPLAIN format", DiagnosticCode::InvalidQueryShape);
          put("FORMAT = ");
          literal(std::string(format));
          put(" ");
        }
        if (explain.connection) {
          if (explain.analyze || q.source)
            fail("invalid TiDB EXPLAIN FOR CONNECTION shape", DiagnosticCode::InvalidQueryShape);
          put("FOR CONNECTION " + std::to_string(*explain.connection));
        } else {
          if (!q.source) fail("TiDB EXPLAIN requires a query", DiagnosticCode::InvalidQueryShape);
          statement(q.source);
        }
        break;
      }
      if (q.ext().h2Explain) {
        if (dialect != referenceEngineDialect(CoreReferenceEngine::H2) || program.sourceDialect != dialect || !q.source)
          fail("H2 EXPLAIN requires the original dialect and explained statement");
        using Kind = StatementKind;
        const auto kind = query(q.source).kind;
        if (kind != Kind::Select && kind != Kind::Insert && kind != Kind::Update &&
            kind != Kind::Delete && kind != Kind::Merge)
          fail("invalid H2 EXPLAIN statement", DiagnosticCode::InvalidQueryShape);
        put("EXPLAIN ");
        if (*q.ext().h2Explain == H2ExplainMode::PlanFor) put("PLAN FOR ");
        if (*q.ext().h2Explain == H2ExplainMode::Analyze) put("ANALYZE ");
        statement(q.source);
        break;
      }
      if (!pg() || program.sourceDialect != dialect || program.sourceExtension != targetExtension ||
          !q.ext().postgresExplain || !q.source || query(q.source).kind == StatementKind::Explain)
        fail("EXPLAIN requires the source product's query and option semantics");
      put("EXPLAIN ");
      if (!q.ext().postgresExplain->options.empty()) {
        put("(");
        separated(q.ext().postgresExplain->options, [&](const auto &option) {
          using Kind = PgExplainOptionKind;
          const auto key = pgExplainOptionName(option.kind);
          if (key.empty()) fail("invalid EXPLAIN option");
          put(std::string(key) + " ");
          if (const auto *value = std::get_if<PgExplainFormat>(&option.value);
              value && option.kind == Kind::Format && !pgExplainFormatName(*value).empty()) {
            put(std::string(pgExplainFormatName(*value)));
          } else if (const auto *serialization = std::get_if<PgExplainSerialize>(&option.value);
                     serialization && option.kind == Kind::Serialize &&
                     !pgExplainSerializeName(*serialization).empty()) {
            put(std::string(pgExplainSerializeName(*serialization)));
          } else if (const auto *enabled = std::get_if<bool>(&option.value);
                     enabled && option.kind != Kind::Serialize && option.kind != Kind::Format) {
            put(*enabled ? "ON" : "OFF");
          } else {
            fail("EXPLAIN option value does not match its declared type", DiagnosticCode::InvalidQueryShape);
          }
        });
        put(") ");
      }
      if (q.ext().postgresExplain->sourceForIdentifiers)
        put(*q.ext().postgresExplain->sourceForIdentifiers);
      else
        statement(q.source);
      break;
    }
    case StatementKind::Cursor: {
      if (q.ext().sqlServerCursor) {
        sqlServerCursor(q);
        break;
      }
      if (!pg() || program.sourceDialect != dialect || !q.ext().postgresCursor)
        fail("cursor controls require the source PostgreSQL session semantics");
      const auto &cursor = *q.ext().postgresCursor;
      switch (cursor.action) {
      case PgCursorAction::Declare:
        if (!q.source || query(q.source).kind != StatementKind::Select || cursor.name.empty())
          fail("DECLARE CURSOR requires a name and query");
        put("DECLARE ");
        identifier(cursor.name);
        if (cursor.binary) put(" BINARY");
        if (cursor.sensitivity != PgCursorSensitivity::Default)
          put(cursor.sensitivity == PgCursorSensitivity::Asensitive ? " ASENSITIVE" : " INSENSITIVE");
        if (cursor.scroll != PgCursorScroll::Default)
          put(cursor.scroll == PgCursorScroll::Yes ? " SCROLL" : " NO SCROLL");
        put(" CURSOR");
        if (cursor.hold) put(*cursor.hold ? " WITH HOLD" : " WITHOUT HOLD");
        put(" FOR ");
        statement(q.source);
        break;
      case PgCursorAction::Fetch:
      case PgCursorAction::Move: {
        const auto *direction = pgCursorDirectionName(cursor.direction);
        if (cursor.name.empty() || !direction)
          fail("FETCH or MOVE requires a cursor and a valid direction");
        put(cursor.action == PgCursorAction::Fetch ? "FETCH " : "MOVE ");
        put(direction);
        if (cursor.count) put(" " + std::to_string(*cursor.count));
        if (cursor.all) put(" ALL");
        put(" FROM ");
        identifier(cursor.name);
        break;
      }
      case PgCursorAction::Close:
        put("CLOSE ");
        if (cursor.all) put("ALL");
        else identifier(cursor.name);
        break;
      }
      break;
    }
    case StatementKind::MultiInsert: {
      if (!oracle() || program.sourceDialect != dialect || !q.ext().oracleMultiInsert ||
          q.ext().oracleMultiInsert->branches.empty() || !q.source ||
          query(q.source).kind != StatementKind::Select)
        fail("multi-table INSERT requires Oracle row routing semantics");
      const auto &insert = *q.ext().oracleMultiInsert;
      put(insert.first ? "INSERT FIRST" : "INSERT ALL");
      for (const auto &branch : insert.branches) {
        if (branch.condition) {
          put(" WHEN ");
          expr(q, branch.condition);
          put(" THEN");
        } else if (branch.fallback) {
          put(" ELSE");
        }
        for (const auto &destination : branch.targets) {
          put(" INTO ");
          name(destination.table);
          if (!destination.columns.empty()) {
            put(" (");
            separated(destination.columns, [&](const auto &column) { identifier(column); });
            put(")");
          }
          if (!destination.values.empty()) {
            put(" VALUES (");
            separated(destination.values, [&](auto value) { expr(q, value, ExpressionRoot::Delimited); });
            put(")");
          }
        }
      }
      put(" ");
      statement(q.source);
      break;
    }
    case StatementKind::Db2SetIsolation: {
      if (!db2() || program.sourceDialect != dialect || !q.ext().db2SetIsolation)
        fail("Db2 SET CURRENT ISOLATION requires the native session semantics");
      const auto level = q.ext().db2SetIsolation->level;
      const auto value = level ? db2IsolationName(*level) : std::string_view("RESET");
      if (value.empty()) fail("invalid Db2 session isolation level", DiagnosticCode::InvalidQueryShape);
      put("SET CURRENT ISOLATION = ");
      put(value);
      break;
    }
    case StatementKind::Db2SetLockTimeout: {
      if (!db2() || program.sourceDialect != dialect || !q.ext().db2SetLockTimeout)
        fail("Db2 SET CURRENT LOCK TIMEOUT requires native session semantics");
      const auto &setting = *q.ext().db2SetLockTimeout;
      put("SET CURRENT LOCK TIMEOUT = ");
      if (!setting.hostVariable.empty()) {
        if (setting.seconds || !db2SchemaHostVariable(setting.hostVariable))
          fail("invalid Db2 timeout host variable", DiagnosticCode::InvalidQueryShape);
        put(setting.hostVariable);
      } else if (!setting.seconds) {
        put("NULL");
      } else if (*setting.seconds == -1) {
        put("WAIT");
      } else if (*setting.seconds == 0) {
        put("NOT WAIT");
      } else {
        if (*setting.seconds < 1 || *setting.seconds > 32767)
          fail("invalid Db2 lock timeout", DiagnosticCode::InvalidQueryShape);
        put("WAIT " + std::to_string(*setting.seconds));
      }
      break;
    }
    case StatementKind::FirebirdSession: {
      if (!firebird() || program.sourceDialect != dialect || !q.ext().firebirdSession)
        fail("Firebird session management requires native session semantics");
      const auto &action = q.ext().firebirdSession->action;
      if (const auto *rounding = std::get_if<FirebirdDecFloatRounding>(&action)) {
        const auto mode = firebirdDecFloatRoundingName(*rounding);
        if (mode.empty()) fail("invalid Firebird DECFLOAT rounding mode", DiagnosticCode::InvalidQueryShape);
        put("SET DECFLOAT ROUND ");
        put(mode);
      } else if (const auto *traps = std::get_if<FirebirdDecFloatTraps>(&action)) {
        if (traps->mask & ~allFirebirdDecFloatTraps)
          fail("invalid Firebird DECFLOAT trap mask", DiagnosticCode::InvalidQueryShape);
        put("SET DECFLOAT TRAPS TO");
        const char *separator = " ";
        for (std::size_t i = 0; i < firebirdDecFloatTrapNames.size(); ++i) {
          if (!(traps->mask & firebirdDecFloatTrapBit(i))) continue;
          put(separator);
          put(firebirdDecFloatTrapNames[i]);
          separator = ", ";
        }
      } else if (const auto *zone = std::get_if<FirebirdTimeZoneSetting>(&action)) {
        put("SET TIME ZONE ");
        if (zone->zone) {
          if (!firebirdTimeZoneError(*zone->zone).empty())
            fail("invalid Firebird session time zone", DiagnosticCode::InvalidQueryShape);
          firebirdLiteralPrefix(zone->charset);
          if (zone->binary) {
            put("X'");
            put(encodeHexOctets(*zone->zone));
            put("'");
          } else {
            literal(*zone->zone);
          }
        } else {
          put("LOCAL");
        }
      } else {
        put("ALTER SESSION RESET");
      }
      break;
    }
    case StatementKind::Db2SetPath: {
      if (!db2() || program.sourceDialect != dialect || !q.ext().db2SetPath || q.ext().db2SetPath->terms.empty())
        fail("Db2 SET PATH requires the native routine search path");
      put("SET PATH = ");
      separated(q.ext().db2SetPath->terms, [&](const auto &term) {
        switch (term.kind) {
        case Db2PathTermKind::Identifier: identifier(term.value); break;
        case Db2PathTermKind::String: literal(term.value); break;
        case Db2PathTermKind::HostVariable:
          if (!db2SchemaHostVariable(term.value)) fail("invalid Db2 path host variable");
          put(term.value);
          break;
        case Db2PathTermKind::SystemPath: put("SYSTEM PATH"); break;
        case Db2PathTermKind::CurrentPath: put("CURRENT PATH"); break;
        case Db2PathTermKind::PackagePath: put("CURRENT PACKAGE PATH"); break;
        case Db2PathTermKind::User: put("USER"); break;
        }
      });
      break;
    }
    case StatementKind::H2SetMode: {
      if (dialect != referenceEngineDialect(CoreReferenceEngine::H2) || !q.ext().h2SetMode || h2ModeName(q.ext().h2SetMode->extension).empty())
        fail("H2 SET MODE requires a supported native compatibility mode");
      put("SET MODE ");
      put(h2ModeName(q.ext().h2SetMode->extension));
      break;
    }
    case StatementKind::InformixDatabaseSession:
      fail("Informix database session commands require native database selection");
    case StatementKind::DorisCreateIndexPolicy:
    case StatementKind::DorisDropIndexPolicy: {
      if (!q.ext().dorisIndexPolicy || dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || dialect != program.sourceDialect ||
          targetExtension != program.sourceExtension || q.ext().dorisIndexPolicy->name.empty() ||
          !q.ext().dorisIndexPolicy->validFor(q.kind, targetExtension))
        fail("倒排索引组件需要保留原数据库方言和操作");
      const auto &policy = *q.ext().dorisIndexPolicy;
      const bool drop = q.kind == StatementKind::DorisDropIndexPolicy;
      put(drop ? "DROP " : "CREATE ");
      for (const auto &entry : detail::dorisIndexPolicies)
        if (entry.listing == policy.listing) put(entry.show);
      if (policy.guarded) put(drop ? " IF EXISTS" : " IF NOT EXISTS");
      put(" ");
      identifier(policy.name);
      if (!drop) dorisProperties(policy.properties, true);
      break;
    }
    case StatementKind::DorisBuildIndex:
    case StatementKind::DorisCancelBuildIndex: {
      if (!q.ext().dorisIndexBuild || dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || dialect != program.sourceDialect ||
          targetExtension != program.sourceExtension || !q.ext().dorisIndexBuild->validFor(q.kind, targetExtension))
        fail("索引构建任务需要保留原方言和操作范围");
      const auto &build = *q.ext().dorisIndexBuild;
      if (q.kind == StatementKind::DorisCancelBuildIndex) put("CANCEL ");
      put("BUILD INDEX ");
      if (build.index) {
        identifier(*build.index);
        put(" ");
      }
      put("ON ");
      name(build.table);
      if (!build.partitions.empty()) {
        put(build.temporary ? " TEMPORARY PARTITION (" : " PARTITION (");
        separated(build.partitions, [&](const auto &partition) { identifier(partition.value); });
        put(")");
      }
      if (!build.jobs.empty()) {
        put(" (");
        separated(build.jobs, [&](const auto &job) { put(std::to_string(job.id)); });
        put(")");
      }
      break;
    }
    case StatementKind::OlapMetadataRefresh: {
      if (!q.ext().olapRefresh || dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || dialect != program.sourceDialect ||
          !isOlapExtension(targetExtension) || targetExtension != program.sourceExtension)
        fail("外部元数据刷新要求相同的源和目标方言");
      const auto &refresh = *q.ext().olapRefresh;
      if (!refresh.validFor(targetExtension))
        fail("刷新目标或选项与数据库方言不匹配", DiagnosticCode::InvalidQueryShape);
      put(targetExtension == SqlExtension::StarRocks ? "REFRESH EXTERNAL " : "REFRESH ");
      put(olapRefreshObjectName(refresh.kind));
      put(" ");
      name(refresh.target);
      if (!refresh.partitions.empty()) {
        put(" PARTITION (");
        separated(refresh.partitions, [&](const auto &partition) { literal(partition.value); });
        put(")");
      }
      if (refresh.invalidCache)
        put(*refresh.invalidCache ? " PROPERTIES ('invalid_cache' = 'true')" :
                                    " PROPERTIES ('invalid_cache' = 'false')");
      break;
    }
    case StatementKind::UseSchema:
      if (q.ext().olapNamespace) {
        const auto &change = *q.ext().olapNamespace;
        if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || dialect != program.sourceDialect ||
            !isOlapExtension(targetExtension) || targetExtension != program.sourceExtension)
          fail("目录切换要求相同的数据库方言");
        if (change.kind == OlapNamespaceKind::UseDatabase) {
          if (!q.useSchema) fail("USE 缺少数据库名");
          put("USE ");
          if (change.catalog) {
            identifier(*change.catalog);
            put(".");
          }
          identifier(*q.useSchema);
        } else {
          if (!change.catalog || q.useSchema ||
              (change.kind == OlapNamespaceKind::SwitchCatalog) != isDorisGrammar(targetExtension))
            fail("无效的目录切换语句");
          if (change.kind == OlapNamespaceKind::UseCatalog) {
            put("USE ");
            literal("CATALOG " + *change.catalog);
          } else {
            put(change.kind == OlapNamespaceKind::SetCatalog ? "SET CATALOG " : "SWITCH ");
            if (change.catalogLiteral) literal(*change.catalog);
            else identifier(*change.catalog);
          }
        }
        break;
      }
      if (program.sourceDialect != dialect || !q.useSchema ||
          (!dialectPrinterTraits(dialect).isMonetDbEngine && ((dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && dialect != referenceEngineDialect(CoreReferenceEngine::SqlServer)) ||
           program.sourceExtension != SqlExtension::None || targetExtension != SqlExtension::None)))
        fail("schema selection requires native session semantics");
      put(dialectPrinterTraits(dialect).isMonetDbEngine ? "SET SCHEMA " : "USE ");
      identifier(*q.useSchema);
      break;
    case StatementKind::MySqlDo:
      if (program.sourceDialect != dialect || program.sourceExtension != targetExtension ||
          !hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlDo))
        fail("DO requires native expression execution without a result set");
      put("DO ");
      projections(q, q.projections);
      break;
    case StatementKind::MySqlSignal: {
      if ((dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && dialect != referenceEngineDialect(CoreReferenceEngine::MariaDb)) || program.sourceDialect != dialect ||
          !q.ext().mysqlSignal || q.ext().mysqlSignal->resignal || q.ext().mysqlSignal->conditionName ||
          !validMySqlSignalState(q.ext().mysqlSignal->sqlState) || q.ext().mysqlSignal->assignments.size() != q.arguments.size())
        fail("standalone SIGNAL requires a native MySQL-compatible diagnostic context");
      put("SIGNAL SQLSTATE ");
      literal(q.ext().mysqlSignal->sqlState);
      if (!q.arguments.empty()) put(" SET ");
      for (std::size_t i = 0; i < q.arguments.size(); ++i) {
        const auto *field = mysqlDiagnosticInfo(q.ext().mysqlSignal->assignments[i].field);
        if (!field || field->use != MySqlDiagnosticUse::SignalAndCondition)
          fail("invalid MySQL SIGNAL condition information field", DiagnosticCode::InvalidQueryShape);
        if (i) put(", ");
        put(field->spelling);
        put(" = ");
        expr(q, q.arguments[i], ExpressionRoot::Delimited);
      }
      break;
    }
    case StatementKind::MySqlSetVariables: {
      if (!mysql() || program.sourceDialect != dialect || !q.ext().mysqlSetTargets ||
          q.ext().mysqlSetTargets->empty() || q.ext().mysqlSetTargets->size() != q.arguments.size())
        fail("MySQL SET requires the native session and server variable semantics");
      put("SET ");
      for (std::size_t i = 0; i < q.ext().mysqlSetTargets->size(); ++i) {
        if (i) put(", ");
        const auto &target = q.ext().mysqlSetTargets->at(i);
        const auto scope = mySqlSetScopeName(target.scope);
        const auto value = q.arguments[i];
        if (target.kind == MySqlSetTargetKind::UserVariable) {
          if (target.name.size() != 1 || !scope.empty() || !isCanonicalMySqlUserVariable(target.name.front()) || !value)
            fail("invalid user variable assignment", DiagnosticCode::InvalidQueryShape);
          put(target.name.front());
        } else {
          if (target.name.empty() || target.name.size() > 2)
            fail("invalid system variable assignment name", DiagnosticCode::InvalidQueryShape);
          if (target.kind == MySqlSetTargetKind::DoubleAtSystemVariable) {
            if (target.scope == MySqlSetScope::Persist || target.scope == MySqlSetScope::PersistOnly)
              fail("invalid qualified system variable scope", DiagnosticCode::InvalidQueryShape);
            put("@@");
            if (!scope.empty()) {
              put(scope);
              put(".");
            }
            for (std::size_t part = 0; part < target.name.size(); ++part) {
              const auto &spelling = target.name[part];
              if (spelling.empty() || std::any_of(spelling.begin(), spelling.end(), [](const unsigned char ch) {
                    return ch == '.' || !mySqlVariableWordCharacter(ch);
                  }))
                fail("invalid qualified system variable name", DiagnosticCode::InvalidQueryShape);
              if (part) put(".");
              put(spelling);
            }
          } else {
            if (!scope.empty()) {
              put(scope);
              put(" ");
            }
            name(target.name);
          }
        }
        put(" = ");
        if (value) expr(q, value, ExpressionRoot::Delimited);
        else put("DEFAULT");
      }
      break;
    }
    case StatementKind::PostgresSearchPath: {
      if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.ext().postgresSearchPath)
        fail("search_path requires PostgreSQL session and namespace semantics");
      postgresSearchPathSetting(*q.ext().postgresSearchPath);
      break;
    }
    case StatementKind::PostgresRole:
      postgresRole(q);
      break;
    case StatementKind::MySqlAccount:
      mySqlAccountManagement(q);
      break;
    case StatementKind::MySqlReplication:
      mySqlReplicationControl(q);
      break;
    case StatementKind::OracleStorage:
      oracleStorageCommand(q);
      break;
    case StatementKind::PostgresEventTrigger:
      postgresEventTrigger(q);
      return;
    case StatementKind::PostgresForeignData:
      postgresForeignData(q);
      return;
    case StatementKind::OracleDatabaseLink: {
      if (!oracle() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None ||
          !q.ext().oracleDatabaseLink) fail("database links require Oracle remote connection semantics");
      using Action = OracleDatabaseLinkAction;
      using Mode = OracleDatabaseLinkMode;
      const auto &link = *q.ext().oracleDatabaseLink;
      const bool create = link.action == Action::Create;
      put(create ? "CREATE " : link.action == Action::Alter ? "ALTER " : "DROP ");
      if (link.shared) put("SHARED ");
      if (link.publicLink) put("PUBLIC ");
      put("DATABASE LINK ");
      if (link.guarded) put(create ? "IF NOT EXISTS " : "IF EXISTS ");
      identifier(link.name);
      const auto identity = [&](const auto &value, const char *keyword, const char *fixedKeyword) {
        put(keyword);
        if (!value.credential.empty()) {
          put(" WITH ");
          name(value.credential);
        } else if (value.password) {
          put(fixedKeyword);
          identifier(value.user);
          put(" IDENTIFIED BY ");
          const auto &password = *value.password;
          if (password.quoted) identifier(password.value);
          else {
            if (password.value.empty() ||
                password.value.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_$#") != std::string::npos)
              fail("invalid unquoted database link password", DiagnosticCode::InvalidQueryShape);
            put(password.value);
          }
        } else {
          fail("database link identity requires a credential or password", DiagnosticCode::InvalidQueryShape);
        }
      };
      if (link.mode == Mode::CurrentUser) put(" CONNECT TO CURRENT_USER");
      if (link.connection) identity(*link.connection, " CONNECT", " TO ");
      if (link.authentication) identity(*link.authentication, " AUTHENTICATED", " BY ");
      if (link.service) {
        put(" USING ");
        literal(*link.service);
      }
      return;
    }
    case StatementKind::OracleSynonym: {
      if (!hasFeatureGrammar(program.sourceProfile(), SqlFeature::OracleSynonym) ||
          program.sourceProfile() != DialectProfile{dialect, targetExtension} || !q.ext().oracleSynonym)
        fail("Oracle synonyms require the native namespace, database link and editioning semantics");
      using Action = OracleSynonymAction;
      const auto &synonym = *q.ext().oracleSynonym;
      const bool create = synonym.action == Action::Create;
      const bool drop = synonym.action == Action::Drop;
      if (targetExtension == SqlExtension::OceanBaseOracle &&
          ((!create && !drop) || synonym.editionable || synonym.force || synonym.guarded ||
           synonym.sharing != OracleSynonymSharing::Default))
        fail("synonym options require native Oracle deployment semantics");
      put(create ? "CREATE " : drop ? "DROP " : "ALTER ");
      if (create && synonym.replace) put("OR REPLACE ");
      if (create && synonym.editionable) put(*synonym.editionable ? "EDITIONABLE " : "NONEDITIONABLE ");
      if (synonym.publicSynonym) put("PUBLIC ");
      put("SYNONYM ");
      if (synonym.guarded) put(create ? "IF NOT EXISTS " : "IF EXISTS ");
      name(synonym.name);
      if (create) {
        if (synonym.sharing != OracleSynonymSharing::Default)
          put(synonym.sharing == OracleSynonymSharing::Metadata ? " SHARING = METADATA" : " SHARING = NONE");
        put(" FOR ");
        name(synonym.target);
        if (!synonym.databaseLink.empty()) {
          put("@");
          name(synonym.databaseLink);
        }
      } else if (drop) {
        if (synonym.force) put(" FORCE");
      } else if (synonym.action == Action::Compile) {
        put(" COMPILE");
      } else {
        if (!synonym.editionable) fail("Oracle synonym editioning mode is missing", DiagnosticCode::InvalidQueryShape);
        put(*synonym.editionable ? " EDITIONABLE" : " NONEDITIONABLE");
      }
      break;
    }
    case StatementKind::Grant:
    case StatementKind::Revoke:
    case StatementKind::Deny:
      if (q.ext().sqlServerPermission) sqlServerPermission(q);
      else if (q.ext().oraclePrivilege) oraclePrivilege(q);
      else if (q.ext().mySqlPrivilege) mySqlPrivilege(q);
      else postgresPrivilege(q);
      break;
    case StatementKind::PostgresReindex:
      postgresReindex(q);
      break;
    case StatementKind::PostgresCluster: {
      if (!dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile ||
          dialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || targetExtension != SqlExtension::None || !q.ext().postgresCluster)
        fail("CLUSTER requires PostgreSQL physical maintenance semantics");
      const auto &cluster = *q.ext().postgresCluster;
      put("CLUSTER");
      if (cluster.parenthesizedOptions)
        put(cluster.verbose.value_or(true) ? " (VERBOSE TRUE)" : " (VERBOSE FALSE)");
      else if (cluster.verbose.value_or(false)) put(" VERBOSE");
      if (!cluster.table.empty()) {
        put(" ");
        name(cluster.table);
      }
      if (cluster.index) {
        put(" USING ");
        identifier(*cluster.index);
      }
      break;
    }
    case StatementKind::PostgresPublication:
      postgresPublication(q);
      break;
    case StatementKind::PostgresSubscription:
      postgresSubscription(q);
      break;
    case StatementKind::PostgresRepack:
      postgresRepack(q);
      break;
    case StatementKind::PostgresWalWait:
      postgresWalWait(q);
      break;
    case StatementKind::SqlServerSet: {
      if (dialect != referenceEngineDialect(CoreReferenceEngine::SqlServer) || program.sourceDialect != dialect ||
          !q.ext().sqlServerSet || q.ext().sqlServerSet->options.empty())
        fail("the SET statement requires native SQL Server session semantics");
      const auto &setting = *q.ext().sqlServerSet;
      const auto *first = sqlServerSetSpelling(setting.options.front());
      if (!first) fail("unknown SQL Server SET option", DiagnosticCode::InvalidQueryShape);
      put(first->statistics ? "SET STATISTICS " : "SET ");
      separated(setting.options, [&](SqlServerSetOption option) {
        const auto *spelling = sqlServerSetSpelling(option);
        if (!spelling || spelling->statistics != first->statistics)
          fail("incompatible SQL Server SET options", DiagnosticCode::InvalidQueryShape);
        put(spelling->name);
      });
      put(setting.enabled ? " ON" : " OFF");
      break;
    }
    case StatementKind::PostgresListen:
    case StatementKind::PostgresNotify:
    case StatementKind::PostgresUnlisten: {
      if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) ||
          !q.ext().postgresNotification)
        fail("the notification statement requires native PostgreSQL session semantics");
      const auto &notification = *q.ext().postgresNotification;
      put(statementKindName(q.kind));
      put(" ");
      if (notification.channel) identifier(*notification.channel);
      else if (q.kind == StatementKind::PostgresUnlisten) put("*");
      else fail("missing PostgreSQL notification channel", DiagnosticCode::InvalidQueryShape);
      if (notification.payload) {
        if (q.kind != StatementKind::PostgresNotify)
          fail("unexpected PostgreSQL notification payload", DiagnosticCode::InvalidQueryShape);
        put(", ");
        literal(*notification.payload);
      }
      break;
    }
    case StatementKind::PostgresRuntimeSetting: {
      if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) || !q.ext().postgresRuntimeSetting)
        fail("the run-time setting requires native PostgreSQL session semantics");
      if (q.ext().postgresRuntimeSetting->polarPartitionValidation &&
          !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::PolarDbSkipPartitionConstraintValidation))
        fail("this partition validation parameter requires a compatible PolarDB target");
      postgresParameterSetting(*q.ext().postgresRuntimeSetting);
      break;
    }
    case StatementKind::Db2SetSchema: {
      if (!db2() || program.sourceDialect != dialect || !q.ext().db2Schema)
        fail("Db2 SET SCHEMA requires the native session namespace");
      const auto &setting = *q.ext().db2Schema;
      put("SET SCHEMA = ");
      if (setting.kind != Db2SchemaValueKind::HostVariable && !db2SchemaValueFits(setting.value))
        fail("invalid Db2 schema setting", DiagnosticCode::InvalidQueryShape);
      switch (setting.kind) {
      case Db2SchemaValueKind::Identifier:
        identifier(setting.value);
        break;
      case Db2SchemaValueKind::String:
        literal(setting.value);
        break;
      case Db2SchemaValueKind::HostVariable:
        if (!db2SchemaHostVariable(setting.value)) fail("invalid Db2 schema host variable");
        put(setting.value);
        break;
      case Db2SchemaValueKind::Authorization:
        if (!db2SchemaAuthorization(setting.value)) fail("invalid Db2 schema authorization register");
        put(setting.value);
        break;
      case Db2SchemaValueKind::Default:
        fail("Db2 for i default schema changes have their own session semantics");
      }
      break;
    }
    case StatementKind::DamengIdentityInsert: {
      if (!dameng() || program.sourceExtension != SqlExtension::Dameng || !q.ext().damengIdentityInsert)
        fail("SET IDENTITY_INSERT requires Dameng session semantics");
      const auto &command = *q.ext().damengIdentityInsert;
      put("SET IDENTITY_INSERT ");
      name(command.table);
      put(command.enabled ? " ON" : " OFF");
      if (command.replaceNull) put(" WITH REPLACE NULL");
      break;
    }
    case StatementKind::TrinoSession: {
      if (!trino() || program.sourceDialect != dialect || !q.ext().trinoSession)
        fail("Trino session statements require the native catalog and session semantics");
      const auto &command = *q.ext().trinoSession;
      using Action = TrinoSessionAction;
      put(trinoSessionActionName(command.action));
      put(" ");
      switch (command.action) {
      case Action::Use:
      case Action::ResetProperty:
        name(command.name);
        break;
      case Action::SetProperty:
        name(command.name);
        put(" = ");
        expr(q, command.value);
        break;
      case Action::SetPath:
        if (command.path.empty()) fail("SET PATH requires at least one entry", DiagnosticCode::InvalidQueryShape);
        separated(command.path, [&](const auto &entry) { name(entry); });
        break;
      case Action::SetRole:
        if (program.sourceExtension != targetExtension)
          fail("Trino and legacy PrestoSQL use different implicit role scopes");
        if (command.role == TrinoRoleSelection::All) put("ALL");
        else if (command.role == TrinoRoleSelection::None) put("NONE");
        else name(command.name);
        if (!command.roleCatalog.empty()) {
          put(" IN ");
          name(command.roleCatalog);
        }
        break;
      case Action::SetTimeZone:
        if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::TrinoSetTimeZone))
          fail("SET TIME ZONE requires Trino 359 or newer", DiagnosticCode::UnsupportedVersion);
        if (command.value) expr(q, command.value);
        else put("LOCAL");
        break;
      }
      break;
    }
    case StatementKind::OracleSession: {
      if (q.ext().oracleCloseLink) {
        if (!oracle() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None ||
            targetExtension != SqlExtension::None || q.ext().oracleSession || q.ext().oracleCloseLink->name.empty())
          fail("closing a database link requires a native Oracle session");
        put("ALTER SESSION CLOSE DATABASE LINK ");
        identifier(q.ext().oracleCloseLink->name);
        break;
      }
      if (!oracle() || program.sourceDialect != dialect || !q.ext().oracleSession || q.ext().oracleSession->empty())
        fail("ALTER SESSION SET requires Oracle session settings");
      put("ALTER SESSION SET");
      for (const auto &setting : *q.ext().oracleSession) {
        if (const auto issue = validateOracleSessionSetting(setting))
          fail(*issue, DiagnosticCode::InvalidQueryShape);
        put(" ");
        put(setting.parameter);
        put(" = ");
        switch (setting.kind) {
        case OracleSessionValueKind::Identifier: identifier(setting.value); break;
        case OracleSessionValueKind::String: literal(setting.value); break;
        case OracleSessionValueKind::Keyword:
        case OracleSessionValueKind::Number: put(setting.value); break;
        }
      }
      break;
    }
    case StatementKind::Transaction:
      transaction(q);
      break;
    case StatementKind::Prepared:
      prepared(q);
      break;
    case StatementKind::Role:
      role(q);
      break;
    case StatementKind::MySqlLoadData:
      mySqlLoadData(q);
      break;
    case StatementKind::Copy: {
      if (q.ext().sqlServerBulkInsert)
        fail("BULK INSERT SQL generation requires the original source location");
      if (!pg() || program.sourceDialect != dialect || !q.copy)
        fail("COPY requires PostgreSQL client stream semantics");
      const auto &copy = *q.copy;
      const bool from = copy.direction == CopyDirection::From;
      if ((copy.direction != CopyDirection::From && copy.direction != CopyDirection::To) ||
          bool(q.source) == bool(q.target) || (q.source && (from || !copy.columns.empty())) ||
          (!from && q.where) || (copy.forceQuoteAll && !copy.forceQuote.empty()))
        fail("invalid PostgreSQL COPY transfer shape", DiagnosticCode::InvalidQueryShape);
      if ((copy.format == CopyFormat::Json || copy.forceArray) &&
          !hasFeatureGrammar(program.sourceProfile(), SqlFeature::PostgresCopyJson))
        fail("COPY JSON options require the native PostgreSQL profile");
      if (const auto error = copyOptionError(copy)) fail(error->message, error->code);
      const auto names = [&](const auto &columns) {
        put("(");
        separated(columns, [&](const auto &column) { identifier(column); });
        put(")");
      };
      put("COPY ");
      if (q.source) {
        put("(");
        statement(q.source);
        put(")");
      } else {
        name(q.target->name);
        if (!copy.columns.empty()) { put(" "); names(copy.columns); }
      }
      put(from ? " FROM STDIN" : " TO STDOUT");
      bool first = true;
      const auto option = [&](std::string_view label) {
        put(first ? " WITH (" : ", ");
        first = false;
        put(label);
        put(" ");
      };
      if (copy.format) {
        if (!*copyFormatName(*copy.format)) fail("invalid COPY format", DiagnosticCode::InvalidQueryShape);
        option("FORMAT"); put(copyFormatName(*copy.format));
      }
      if (copy.header) {
        if (!*copyHeaderName(*copy.header)) fail("invalid COPY header mode", DiagnosticCode::InvalidQueryShape);
        option("HEADER"); put(copyHeaderName(*copy.header));
      }
      if (copy.freeze) { option("FREEZE"); put(*copy.freeze ? "TRUE" : "FALSE"); }
      if (copy.forceArray) { option("FORCE_ARRAY"); put(*copy.forceArray ? "TRUE" : "FALSE"); }
      const auto stringOption = [&](std::string_view label, const std::optional<std::string> &value) {
        if (value) { option(label); literal(*value); }
      };
      stringOption("DELIMITER", copy.delimiter);
      stringOption("NULL", copy.nullMarker);
      stringOption("QUOTE", copy.quote);
      stringOption("ESCAPE", copy.escape);
      stringOption("ENCODING", copy.encoding);
      if (copy.forceQuoteAll) { option("FORCE_QUOTE"); put("*"); }
      else if (!copy.forceQuote.empty()) { option("FORCE_QUOTE"); names(copy.forceQuote); }
      if (!copy.forceNotNull.empty()) { option("FORCE_NOT_NULL"); names(copy.forceNotNull); }
      if (!copy.forceNull.empty()) { option("FORCE_NULL"); names(copy.forceNull); }
      if (!first) put(")");
      if (q.where) { put(" WHERE "); expr(q, q.where); }
      break;
    }
    case StatementKind::Trigger: {
      if (program.sourceDialect != dialect || !q.trigger)
        fail("trigger generation requires its original dialect");
      const auto &trigger = *q.trigger;
      if (const auto &native = trigger.derby) {
        if (!dialectPrinterTraits(dialect).isDerbyEngine || trigger.name.empty())
          fail("invalid Derby trigger declaration", DiagnosticCode::InvalidQueryShape);
        put(trigger.drop ? "DROP TRIGGER " : "CREATE TRIGGER ");
        name(trigger.name);
        if (!trigger.drop) {
          if (trigger.target.empty() || trigger.body.size() != 1 ||
              (trigger.timing != TriggerTiming::Before && trigger.timing != TriggerTiming::After))
            fail("incomplete Derby trigger declaration", DiagnosticCode::InvalidQueryShape);
          put(trigger.timing == TriggerTiming::Before ? " NO CASCADE BEFORE " : " AFTER ");
          put(triggerEventName(trigger.event));
          if (!trigger.updateColumns.empty()) {
            put(" OF ");
            separated(trigger.updateColumns, [&](const auto &column) { identifier(column); });
          }
          put(" ON ");
          name(trigger.target);
          if (!native->transitions.empty()) {
            put(" REFERENCING");
            for (const auto &transition : native->transitions) {
              put(transition.oldValue ? " OLD" : " NEW");
              if (transition.table) put("_TABLE");
              put(" AS ");
              identifier(transition.name);
            }
          }
          if (trigger.explicitRow) put(" FOR EACH ROW");
          else if (native->explicitStatement) put(" FOR EACH STATEMENT");
          if (native->db2SqlMode) put(" MODE DB2SQL");
          if (trigger.when) {
            put(" WHEN (");
            expr(q, trigger.when);
            put(")");
          }
          put(" ");
          statement(trigger.body.front());
        }
        break;
      }
      if (trigger.postgres) {
        if (!pg() || trigger.name.size() != 1 || trigger.target.empty())
          fail("invalid PostgreSQL trigger declaration", DiagnosticCode::InvalidQueryShape);
        const auto &native = *trigger.postgres;
        if (trigger.drop) {
          put("DROP TRIGGER ");
          if (trigger.ifGuard) put("IF EXISTS ");
          name(trigger.name);
          put(" ON ");
          name(trigger.target);
          if (native.cascade) put(*native.cascade ? " CASCADE" : " RESTRICT");
        } else {
          if (native.events.empty() || native.function.empty())
            fail("missing PostgreSQL trigger event or handler", DiagnosticCode::InvalidQueryShape);
          put(native.replace ? "CREATE OR REPLACE " : "CREATE ");
          if (native.constraint) put("CONSTRAINT ");
          put("TRIGGER ");
          name(trigger.name);
          put(" ");
          put(triggerTimingName(trigger.timing));
          put(" ");
          for (std::size_t i = 0; i < native.events.size(); ++i) {
            if (i) put(" OR ");
            put(triggerEventName(native.events[i]));
            if (native.events[i] == TriggerEvent::Update && !trigger.updateColumns.empty()) {
              put(" OF ");
              separated(trigger.updateColumns, [&](const auto &column) { identifier(column); });
            }
          }
          put(" ON ");
          name(trigger.target);
          if (!native.referencedTable.empty()) {
            put(" FROM ");
            name(native.referencedTable);
          }
          if (native.deferrable) put(*native.deferrable ? " DEFERRABLE" : " NOT DEFERRABLE");
          if (native.initiallyDeferred)
            put(*native.initiallyDeferred ? " INITIALLY DEFERRED" : " INITIALLY IMMEDIATE");
          if (!native.transitionTables.empty()) {
            put(" REFERENCING");
            for (const auto &entry : native.transitionTables) {
              put(entry.oldRow ? " OLD TABLE AS " : " NEW TABLE AS ");
              identifier(entry.name);
            }
          }
          put(trigger.explicitRow ? " FOR EACH ROW" : " FOR EACH STATEMENT");
          if (trigger.when) { put(" WHEN ("); expr(q, trigger.when); put(")"); }
          put(native.useProcedureKeyword ? " EXECUTE PROCEDURE " : " EXECUTE FUNCTION ");
          name(native.function);
          put("(");
          separated(native.arguments, [&](const auto &argument) { literal(argument); });
          put(")");
        }
        break;
      }
      if (!sqlite() && !mysql()) fail("trigger model requires MySQL-family or SQLite syntax");
      if (trigger.name.empty() || trigger.name.size() > 2)
        fail("invalid trigger name", DiagnosticCode::InvalidQueryShape);
      if (trigger.drop) {
        put("DROP TRIGGER ");
        if (trigger.ifGuard) put("IF EXISTS ");
        name(trigger.name);
        break;
      }
      const auto *timing = triggerTimingName(trigger.timing);
      const auto *event = triggerEventName(trigger.event);
      if (!*event || (!*timing && trigger.timing != TriggerTiming::Default) || trigger.target.empty() ||
          trigger.target.size() > 2 || trigger.body.empty() ||
          (!trigger.updateColumns.empty() && trigger.event != TriggerEvent::Update) ||
          (sqlite() && (!trigger.compound || trigger.definer || trigger.relativeTrigger)) ||
          (mysql() && (!trigger.explicitRow || trigger.temporary || trigger.when ||
             !trigger.updateColumns.empty() || (trigger.timing!=TriggerTiming::Before &&
             trigger.timing!=TriggerTiming::After))) ||
          (trigger.order!=TriggerOrder::None)!=trigger.relativeTrigger.has_value() ||
          (!trigger.compound && trigger.body.size()!=1))
        fail("invalid trigger header or empty body", DiagnosticCode::InvalidQueryShape);
      put(trigger.temporary ? "CREATE TEMP " : "CREATE ");
      if(trigger.definer) {
        put("DEFINER = ");
        if(trigger.definer->currentUser)put("CURRENT_USER");
        else {literal(trigger.definer->user);put("@");literal(trigger.definer->host);}
        put(" ");
      }
      put("TRIGGER ");
      if (trigger.ifGuard) put("IF NOT EXISTS ");
      name(trigger.name);
      if (*timing) { put(" "); put(timing); }
      put(" ");
      put(event);
      if (!trigger.updateColumns.empty()) {
        put(" OF ");
        separated(trigger.updateColumns, [&](const auto &column) { identifier(column); });
      }
      put(" ON ");
      name(trigger.target);
      if (trigger.explicitRow) put(" FOR EACH ROW");
      if(trigger.relativeTrigger) {
        if(trigger.order==TriggerOrder::Follows)put(" FOLLOWS ");
        else if(trigger.order==TriggerOrder::Precedes)put(" PRECEDES ");
        else fail("invalid trigger ordering",DiagnosticCode::InvalidQueryShape);
        identifier(*trigger.relativeTrigger);
      }
      if (trigger.when) { put(" WHEN "); expr(q, trigger.when); }
      put(trigger.compound?" BEGIN ":" ");
      for (const auto step : trigger.body) {
        tick();
        if (!step || step > program.queries.size())
          fail("invalid trigger step reference", DiagnosticCode::InvalidQueryShape);
        const auto &body = program.queries.at(step - 1);
        const bool modification = body.kind == StatementKind::Insert || body.kind == StatementKind::Update ||
                                  body.kind == StatementKind::Delete;
        if (!modification && body.kind != (sqlite()?StatementKind::Select:StatementKind::TriggerSet) &&
            !(mysql() && body.kind == StatementKind::MySqlDo))
          fail("invalid trigger step kind",DiagnosticCode::InvalidQueryShape);
        if(sqlite() && (!body.ctes.empty() || !body.returning.empty() ||
           body.insertSource == InsertSource::DefaultValues ||
           (modification && (!body.target || body.target->name.size()!=1 || !body.orderBy.empty() ||
                             body.limit || body.offset))))
          fail("invalid SQLite trigger body shape",DiagnosticCode::InvalidQueryShape);
        statement(step);
        if(trigger.compound)put("; ");
      }
      if(trigger.compound)put("END");
      break;
    }
    case StatementKind::TriggerSet: {
      if(!mysql() || !q.scope.parent || !query(*q.scope.parent).trigger)
        fail("trigger SET requires a MySQL-family trigger scope",DiagnosticCode::InvalidQueryShape);
      put("SET ");
      assignments(q,q.assignments);
      break;
    }
    case StatementKind::Package: {
      using Kind=PackageDeclarationKind;
      if(!oracle() || program.sourceDialect!=dialect || !q.package)
        fail("Oracle packages require the original dialect");
      const auto &package=*q.package;
      if(package.name.empty() || package.name.size()>2)
        fail("invalid package name",DiagnosticCode::InvalidQueryShape);
      if(package.drop) {
        put(package.bodyOnly ? "DROP PACKAGE BODY " : "DROP PACKAGE ");
        name(package.name);
        break;
      }
      put(package.replace?"CREATE OR REPLACE ":"CREATE ");
      if(package.edition==PackageEdition::Editionable)put("EDITIONABLE ");
      if(package.edition==PackageEdition::NonEditionable)put("NONEDITIONABLE ");
      put("PACKAGE ");name(package.name);
      if(package.auth==PackageAuth::CurrentUser)put(" AUTHID CURRENT_USER");
      if(package.auth==PackageAuth::Definer)put(" AUTHID DEFINER");
      put(" AS ");
      for(const auto &member:package.declarations) {
        tick();
        const bool routine=member.kind==Kind::Procedure || member.kind==Kind::Function;
        if(member.kind==Kind::Procedure)put("PROCEDURE ");
        if(member.kind==Kind::Function)put("FUNCTION ");
        identifier(member.name);
        if(routine) {
          if(!member.parameters.empty()) {
            put("(");
            separated(member.parameters,[&](const auto &parameter) {
              identifier(parameter.name);
              if(parameter.mode==ParameterMode::In)put(" IN ");
              if(parameter.mode==ParameterMode::InOut)put(" IN OUT ");
              if(parameter.mode==ParameterMode::Out)put(" OUT ");
              if(parameter.noCopy)put("NOCOPY ");
              type(parameter.type);
              if(parameter.defaultValue) {put(" DEFAULT ");expr(q,parameter.defaultValue);}
            });
            put(")");
          }
          if(member.kind==Kind::Function) {
            put(" RETURN ");type(member.type);
            if(member.deterministic)put(" DETERMINISTIC");
            if(member.oracleSqlMacro) {
              put(" ");
              put(oracleMacroSpelling(*member.oracleSqlMacro));
            }
          }
        } else if(member.kind==Kind::Exception) {
          put(" EXCEPTION");
        } else {
          put(member.kind==Kind::Constant?" CONSTANT ":" ");
          type(member.type);
          if(member.initializer) {put(" := ");expr(q,member.initializer);}
        }
        put("; ");
      }
      put("END");
      if(package.endName) {put(" ");identifier(*package.endName);}
      break;
    }
    case StatementKind::PostgresExtension: {
      if (!pg() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || !usesCoreSqlGrammar(program.sourceExtension) ||
          !q.ext().postgresExtension || q.ext().postgresExtension->names.empty())
        fail("extension deployment requires native PostgreSQL extension semantics");
      using Action = PgExtensionAction;
      using Kind = PgExtensionMemberKind;
      const auto &edit = *q.ext().postgresExtension;
      if (edit.action != Action::Drop && edit.names.size() != 1)
        fail("this PostgreSQL extension action requires a single name", DiagnosticCode::InvalidQueryShape);
      if (edit.action == Action::Create) {
        put("CREATE EXTENSION ");
        if (edit.hasExistenceGuard) put("IF NOT EXISTS ");
        identifier(edit.names.front());
        if (edit.schema) {
          put(" SCHEMA ");
          identifier(*edit.schema);
        }
        if (edit.version) {
          put(" VERSION ");
          literal(*edit.version);
        }
        if (edit.cascade) put(" CASCADE");
      } else if (edit.action == Action::Drop) {
        put("DROP EXTENSION ");
        if (edit.hasExistenceGuard) put("IF EXISTS ");
        separated(edit.names, [&](const auto &item) { identifier(item); });
        if (edit.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
        else if (edit.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
      } else {
        put("ALTER EXTENSION ");
        identifier(edit.names.front());
        if (edit.action == Action::Update) {
          put(" UPDATE");
          if (edit.version) {
            put(" TO ");
            literal(*edit.version);
          }
        } else if (edit.action == Action::SetSchema) {
          if (!edit.schema) fail("missing target schema for extension relocation", DiagnosticCode::InvalidQueryShape);
          put(" SET SCHEMA ");
          identifier(*edit.schema);
        } else {
          if (!edit.member) fail("missing PostgreSQL extension member", DiagnosticCode::InvalidQueryShape);
          const auto &member = *edit.member;
          put(edit.action == Action::AddMember ? " ADD " : " DROP ");
          put(postgresExtensionMemberName(member.kind));
          if (member.kind == Kind::Cast) {
            if (!member.sourceType || !member.targetType)
              fail("extension cast membership requires both cast types", DiagnosticCode::InvalidQueryShape);
            put(" (");
            type(*member.sourceType);
            put(" AS ");
            type(*member.targetType);
            put(")");
          } else if (member.kind == Kind::Transform) {
            if (!member.sourceType || !member.language)
              fail("extension transform membership requires a type and language", DiagnosticCode::InvalidQueryShape);
            put(" FOR ");
            type(*member.sourceType);
            put(" LANGUAGE ");
            identifier(*member.language);
          } else {
            put(" ");
            name(member.name);
            if (member.signature) postgresRoutineIdentity(*member.signature);
            if (member.accessMethod) {
              put(" USING ");
              identifier(*member.accessMethod);
            }
          }
        }
      }
      break;
    }
    case StatementKind::RowPolicy: {
      if (!pg() || program.sourceDialect != dialect || !q.rowPolicy || !q.targetReference)
        fail("row policies require the original PostgreSQL security semantics");
      const auto &policy = *q.rowPolicy;
      const bool create = policy.action == RowPolicyAction::Create;
      const bool drop = policy.action == RowPolicyAction::Drop;
      put(create ? "CREATE POLICY " : drop ? "DROP POLICY " : "ALTER POLICY ");
      if (policy.ifExists) put("IF EXISTS ");
      identifier(policy.name);
      put(" ON ");
      name(q.targetReference->name);
      if (drop) {
        if (policy.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
        else if (policy.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
        break;
      }
      if (policy.action == RowPolicyAction::Rename) {
        if (!policy.newName) fail("policy rename requires a new name", DiagnosticCode::InvalidQueryShape);
        put(" RENAME TO ");
        identifier(*policy.newName);
        break;
      }
      if (policy.behavior) put(*policy.behavior == RowPolicyBehavior::Permissive
          ? " AS PERMISSIVE" : " AS RESTRICTIVE");
      if (policy.command) {
        put(" FOR ");
        put(rowPolicyCommandName(*policy.command));
      }
      if (!policy.roles.empty()) {
        put(" TO ");
        separated(policy.roles, [&](const auto &role) {
          if (role.kind == RowPolicyRoleKind::Named) {
            if (!role.name) fail("policy role name is missing", DiagnosticCode::InvalidQueryShape);
            identifier(*role.name);
          } else put(rowPolicyRoleName(role.kind));
        });
      }
      if (q.where) {
        put(" USING (");
        expr(q, q.where);
        put(")");
      }
      if (policy.check) {
        put(" WITH CHECK (");
        expr(q, policy.check);
        put(")");
      }
      break;
    }
    case StatementKind::MySqlHandler: {
      if ((dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && dialect != referenceEngineDialect(CoreReferenceEngine::MariaDb)) ||
          program.sourceDialect != dialect || !q.ext().mysqlHandler)
        fail("HANDLER requires its original MySQL or MariaDB session");
      const auto &handler = *q.ext().mysqlHandler;
      put("HANDLER ");
      name(handler.name);
      switch (handler.action) {
      case MySqlHandlerAction::Open:
        put(" OPEN");
        if (handler.alias) { put(" AS "); identifier(*handler.alias); }
        break;
      case MySqlHandlerAction::Read:
        put(" READ ");
        if (handler.index) { identifier(*handler.index); put(" "); }
        put(mysqlHandlerAccess(handler.access));
        if (!q.arguments.empty()) {
          put(" (");
          separated(q.arguments, [&](auto value) { expr(q, value); });
          put(")");
        }
        where(q);
        pagination(q);
        break;
      case MySqlHandlerAction::Close:
        put(" CLOSE");
        break;
      }
      break;
    }
    case StatementKind::UnlockTables:
      if (program.sourceDialect != dialect || (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && dialect != referenceEngineDialect(CoreReferenceEngine::MariaDb)))
        fail("UNLOCK TABLES requires the original MySQL or MariaDB session semantics");
      put("UNLOCK TABLES");
      break;
    case StatementKind::LockTable: {
      if (program.sourceDialect != dialect || !q.tableLock)
        fail("LOCK TABLE requires the original dialect's lock semantics");
      const auto &lock = *q.tableLock;
      if (dialect == referenceEngineDialect(CoreReferenceEngine::MySql) || dialect == referenceEngineDialect(CoreReferenceEngine::MariaDb)) {
        const bool maria = dialect == referenceEngineDialect(CoreReferenceEngine::MariaDb);
        if (lock.targets.empty() || lock.mode || lock.waitSeconds ||
            (!maria && (lock.nowait || lock.decimalWaitSeconds)) ||
            (lock.nowait && lock.decimalWaitSeconds))
          fail("invalid MySQL-family table lock model", DiagnosticCode::InvalidQueryShape);
        put("LOCK TABLES ");
        separated(lock.targets, [&](const auto &entry) {
          using Mode = TableLockMode;
          if (entry.name.empty() || entry.name.size() > 2 || !entry.sessionMode || entry.partition ||
              entry.inheritance != TableInheritance::Default)
            fail("invalid MySQL-family lock target", DiagnosticCode::InvalidQueryShape);
          const auto mode = *entry.sessionMode;
          if (mode != Mode::Read && mode != Mode::ReadLocal && mode != Mode::Write &&
              mode != Mode::LowPriorityWrite && !(maria && mode == Mode::WriteConcurrent))
            fail("invalid MySQL-family lock mode", DiagnosticCode::InvalidQueryShape);
          name(entry.name);
          if (entry.alias) {
            put(" AS ");
            identifier(*entry.alias);
          }
          put(" ");
          put(tableLockModeName(mode));
        });
        if (lock.nowait) put(" NOWAIT");
        if (lock.decimalWaitSeconds) {
          if (!numeric(*lock.decimalWaitSeconds))
            fail("invalid MariaDB WAIT value", DiagnosticCode::InvalidQueryShape);
          put(" WAIT ");
          put(*lock.decimalWaitSeconds);
        }
        break;
      }
      if (!pg() && !oracle() && !db2()) fail("LOCK TABLE requires a supported native dialect");
      if (db2() && (lock.targets.size() != 1 ||
          (lock.mode != TableLockMode::Share && lock.mode != TableLockMode::Exclusive) ||
          lock.nowait || lock.waitSeconds || lock.targets.front().partition ||
          lock.targets.front().inheritance != TableInheritance::Default))
        fail("invalid Db2 LUW LOCK TABLE model", DiagnosticCode::InvalidQueryShape);
      if (lock.targets.empty() || (oracle() && !lock.mode) ||
          lock.decimalWaitSeconds || (lock.waitSeconds && (pg() || lock.nowait)) ||
          std::any_of(lock.targets.begin(), lock.targets.end(),
              [](const auto &entry) { return bool(entry.sessionMode) || bool(entry.alias); }))
        fail("invalid LOCK TABLE model", DiagnosticCode::InvalidQueryShape);
      put("LOCK TABLE ");
      separated(lock.targets, [&](const auto &target) {
        if (target.inheritance == TableInheritance::Only) put("ONLY ");
        name(target.name);
        if (target.inheritance == TableInheritance::IncludeDescendants) put(" *");
        if (target.partition) {
          put(target.subpartition ? " SUBPARTITION (" : " PARTITION (");
          identifier(*target.partition);
          put(")");
        }
      });
      if (lock.mode) {
        put(" IN ");
        put(tableLockModeName(*lock.mode));
        put(" MODE");
      }
      if (lock.nowait) put(" NOWAIT");
      if (lock.waitSeconds) {
        put(" WAIT ");
        put(std::to_string(*lock.waitSeconds));
      }
      break;
    }
    case StatementKind::DialectAdminDdl: case StatementKind::DialectGrant: case StatementKind::DialectMaintenance: case StatementKind::DialectSession: case StatementKind::DialectDataTransfer: case StatementKind::DialectDml: case StatementKind::DialectDynamicExec: case StatementKind::DialectExplain: case StatementKind::RoutineBlock: printDialectAstStatement(q); break;
    case StatementKind::PostgresCheckpoint:
      if (!dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile ||
          dialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || targetExtension != SqlExtension::None)
        fail("CHECKPOINT requires native PostgreSQL server semantics");
      put("CHECKPOINT"); break;
    case StatementKind::PostgresAnalyze:
    case StatementKind::Vacuum: {
      const bool analyze = q.kind == StatementKind::PostgresAnalyze;
      if (!pg() || program.sourceDialect != dialect || !q.vacuum ||
          (analyze && (targetExtension != SqlExtension::None || program.sourceExtension != SqlExtension::None)))
        fail("maintenance statement requires the original PostgreSQL dialect");
      put(analyze ? "ANALYZE" : "VACUUM");
      if (analyze && q.vacuum->legacyAnalyzeOptions) put(" VERBOSE");
      else if (!q.vacuum->options.empty()) {
        put(" (");
        separated(q.vacuum->options, [&](const auto &option) {
          const auto *spelling = vacuumOptionName(option.kind);
          if (!*spelling) fail("invalid VACUUM option", DiagnosticCode::InvalidQueryShape);
          put(spelling);
          if (option.kind == VacuumOptionKind::BufferUsageLimit) {
            const auto size = std::get_if<std::string>(&option.argument);
            if (!analyze || !size)
              fail("invalid ANALYZE buffer size", DiagnosticCode::InvalidQueryShape);
            put(" ");
            literal(*size);
          } else if (option.kind == VacuumOptionKind::Parallel) {
            const auto workers = std::get_if<int>(&option.argument);
            if (!workers || *workers < 0 || *workers > 1024)
              fail("invalid VACUUM PARALLEL value", DiagnosticCode::InvalidQueryShape);
            put(" " + std::to_string(*workers));
          } else if (!std::holds_alternative<std::monostate>(option.argument)) {
            if (option.kind == VacuumOptionKind::IndexCleanup) {
              const auto cleanup = std::get_if<VacuumIndexCleanup>(&option.argument);
              if (!cleanup || !*vacuumIndexCleanupName(*cleanup))
                fail("invalid VACUUM INDEX_CLEANUP value", DiagnosticCode::InvalidQueryShape);
              put(" ");
              put(vacuumIndexCleanupName(*cleanup));
            } else {
              const auto enabled = std::get_if<bool>(&option.argument);
              if (!enabled) fail("invalid VACUUM boolean value", DiagnosticCode::InvalidQueryShape);
              put(*enabled ? " TRUE" : " FALSE");
            }
          }
        });
        put(")");
      }
      if (!q.vacuum->targets.empty()) {
        put(" ");
        separated(q.vacuum->targets, [&](const auto &target) {
          if (target.name.empty() || target.name.size() > 3)
            fail("invalid PostgreSQL maintenance relation name", DiagnosticCode::InvalidQueryShape);
          if (target.only) put("ONLY ");
          name(target.name);
          if (target.descendants) put(" *");
          if (!target.columns.empty()) {
            put(" (");
            separated(target.columns, [&](const auto &column) { identifier(column); });
            put(")");
          }
        });
      }
      break;
    }
    case StatementKind::SqlServerUpdateStatistics: {
      if (!mssql() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::SqlServer) || !q.ext().sqlServerUpdateStatistics)
        fail("UPDATE STATISTICS requires native SQL Server statistics");
      const auto &statistics = *q.ext().sqlServerUpdateStatistics;
      if (statistics.table.empty() || statistics.table.size() > 3)
        fail("UPDATE STATISTICS requires a valid target", DiagnosticCode::InvalidQueryShape);
      put("UPDATE STATISTICS ");
      name(statistics.table, true);
      if (!statistics.statistics.empty()) {
        const bool list = statistics.parenthesized || statistics.statistics.size() > 1;
        put(list ? " (" : " ");
        separated(statistics.statistics, [&](const auto &statistic) { identifier(statistic); });
        if (list) put(")");
      }
      sqlServerStatisticsOptions(statistics.options);
      break;
    }
    case StatementKind::SqlServerCreateStatistics: {
      if (!mssql() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::SqlServer) || !q.ext().sqlServerCreateStatistics)
        fail("CREATE STATISTICS requires native SQL Server statistics");
      const auto &statistics = *q.ext().sqlServerCreateStatistics;
      if (statistics.table.empty() || statistics.table.size() > 3 || statistics.columns.empty())
        fail("CREATE STATISTICS requires a table and columns", DiagnosticCode::InvalidQueryShape);
      put("CREATE STATISTICS ");
      identifier(statistics.name);
      put(" ON ");
      name(statistics.table, true);
      put(" (");
      separated(statistics.columns, [&](const auto &column) { identifier(column); });
      put(")");
      if (statistics.filter) {
        if (!validSqlServerIndexFilter(statistics.filter, [&](ExprId id) -> const ModelExpression & {
            return expression(q, id);
          }))
          fail("invalid SQL Server statistics filter", DiagnosticCode::InvalidQueryShape);
        put(" WHERE ");
        expr(q, statistics.filter);
      }
      sqlServerStatisticsOptions(statistics.options);
      break;
    }
    case StatementKind::SqlServerDropStatistics: {
      if (!mssql() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::SqlServer) || q.ext().sqlServerDropStatistics.empty())
        fail("DROP STATISTICS requires native SQL Server statistics");
      put("DROP STATISTICS ");
      separated(q.ext().sqlServerDropStatistics, [&](const auto &statistic) {
        if (statistic.table.empty() || statistic.table.size() > 3)
          fail("DROP STATISTICS requires a table and name", DiagnosticCode::InvalidQueryShape);
        name(statistic.table, true);
        put(".");
        identifier(statistic.name);
      });
      break;
    }
    case StatementKind::PostgresStatistics: {
      if (!pg() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || !q.ext().postgresStatistics)
        fail("extended statistics require PostgreSQL");
      const auto &statistics = *q.ext().postgresStatistics;
      using Action = PostgresStatisticsAction;
      if (statistics.action == Action::Create) {
        if (q.tables.empty() || statistics.elements.empty())
          fail("statistics are missing a relation or dimension", DiagnosticCode::InvalidQueryShape);
        put("CREATE STATISTICS");
        if (statistics.ifNotExists) put(" IF NOT EXISTS");
        if (!statistics.names.empty()) { put(" "); name(statistics.names.front()); }
        if (!statistics.kinds.empty()) {
          put(" (");
          separated(statistics.kinds, [&](const auto kind) { put(postgresStatisticsKindName(kind)); });
          put(")");
        }
        put(" ON ");
        separated(statistics.elements, [&](const auto &element) {
          if (element.parenthesized) put("(");
          expr(q, element.expression);
          if (element.parenthesized) put(")");
        });
        const auto &table = q.tables.front();
        put(" FROM ");
        if (table.inheritance == TableInheritance::Only) put("ONLY ");
        name(table.name);
        if (table.inheritance == TableInheritance::IncludeDescendants) put("*");
        if (statistics.relationAlias) { put(" AS "); identifier(*statistics.relationAlias); }
        break;
      }
      if (statistics.names.empty())
        fail("expected a statistics object name", DiagnosticCode::InvalidQueryShape);
      if (statistics.action == Action::Drop) {
        put("DROP STATISTICS ");
        if (statistics.ifExists) put("IF EXISTS ");
        separated(statistics.names, [&](const auto &entry) { name(entry); });
        if (statistics.dropBehavior == DropBehavior::Cascade) put(" CASCADE");
        else if (statistics.dropBehavior == DropBehavior::Restrict) put(" RESTRICT");
        break;
      }
      put("ALTER STATISTICS ");
      if (statistics.ifExists) put("IF EXISTS ");
      name(statistics.names.front());
      if (statistics.action == Action::Target) {
        put(" SET STATISTICS ");
        put(statistics.target ? std::to_string(*statistics.target) : "DEFAULT");
      } else if (statistics.action == Action::Owner) {
        put(" OWNER TO ");
        if (statistics.owner.name) identifier(*statistics.owner.name);
        else put(rowPolicyRoleName(statistics.owner.kind));
      } else {
        if (!statistics.newName)
          fail("statistics are missing an alteration target", DiagnosticCode::InvalidQueryShape);
        put(statistics.action == Action::Rename ? " RENAME TO " : " SET SCHEMA ");
        identifier(*statistics.newName);
      }
      break;
    }
    case StatementKind::SqliteMaintenance: {
      if (!sqlite() || program.sourceDialect != dialect || !q.ext().sqliteMaintenance)
        fail("SQLite maintenance requires the original storage engine and file semantics");
      const auto &operation = *q.ext().sqliteMaintenance;
      const bool vacuum = operation.action == SqliteMaintenanceAction::Vacuum;
      if (operation.target.size() > (vacuum ? 1u : 2u) || (!vacuum && operation.filename))
        fail("invalid SQLite maintenance argument shape", DiagnosticCode::InvalidQueryShape);
      const auto action = sqliteMaintenanceName(operation.action);
      if (!*action) fail("unknown SQLite maintenance action", DiagnosticCode::InvalidQueryShape);
      put(action);
      if (!operation.target.empty()) {
        put(" ");
        name(operation.target);
      }
      if (operation.filename) {
        put(" INTO ");
        expr(q, operation.filename);
      }
      break;
    }
    case StatementKind::Pragma: {
      if (!sqlite() || program.sourceDialect != dialect || !q.pragma)
        fail("PRAGMA requires the original SQLite dialect");
      const auto &pragma = *q.pragma;
      if (pragma.name.empty() || pragma.name.size() > 2 ||
          static_cast<unsigned>(pragma.style) > static_cast<unsigned>(PragmaArgumentStyle::Parenthesized) ||
          bool(pragma.argument) != (pragma.style != PragmaArgumentStyle::None))
        fail("invalid PRAGMA argument shape", DiagnosticCode::InvalidQueryShape);
      put("PRAGMA ");
      name(pragma.name);
      if (pragma.argument) {
        const bool parens = pragma.style == PragmaArgumentStyle::Parenthesized;
        put(parens ? "(" : " = ");
        auto value = pragma.argument;
        const auto &argument = q.expressions.at(value);
        if (argument.kind == ExprKind::Unary && argument.operands.size() == 1 &&
            (argument.value == "-" || argument.value == "+") &&
            argument.operands.front() &&
            q.expressions.at(argument.operands.front()).kind == ExprKind::Number) {
          // PRAGMA's signed-number production accepts a sign directly before
          // the number. General SQL unary expressions add parentheses.
          put(argument.value);
          value = argument.operands.front();
        } else if (argument.kind != ExprKind::Number && argument.kind != ExprKind::String) {
          fail("PRAGMA argument must be a name or signed number", DiagnosticCode::InvalidQueryShape);
        }
        expr(q, value);
        if (parens) put(")");
      }
      break;
    }
    case StatementKind::Inspect: {
      if (targetExtension == SqlExtension::DuckDb && program.sourceExtension == targetExtension &&
          dialect == referenceEngineDialect(CoreReferenceEngine::Postgres) && program.sourceDialect == dialect && q.inspection) {
        const auto &inspection = *q.inspection;
        if ((inspection.kind != InspectionKind::DuckDbSummarize && inspection.kind != InspectionKind::Describe) ||
            inspection.object != InspectionObject::Table || inspection.full || inspection.extended ||
            inspection.column || inspection.database || inspection.catalog || inspection.pattern || q.where ||
            inspection.target.size() > 3 || (bool(q.source) != inspection.target.empty()) ||
            (q.source && (query(q.source).kind != StatementKind::Select || query(q.source).selectInto)))
          fail("invalid DuckDB inspection source", DiagnosticCode::InvalidQueryShape);
        put(inspectionKindName(inspection.kind));
        put(" ");
        if (q.source) statement(q.source);
        else name(inspection.target);
        break;
      }
      const bool cnosDb = dialectPrinterTraits(dialect).isCnosDbEngine;
      if ((!mysql() && !trino() && !cnosDb) || program.sourceDialect != dialect || !q.inspection)
        fail("inspection statements require the source database's metadata semantics");
      const auto &inspection = *q.inspection;
      if (inspection.object == InspectionObject::Procedure && isDorisGrammar(program.sourceExtension) &&
          (targetExtension != program.sourceExtension || inspection.kind != InspectionKind::CreateDefinition ||
           inspection.target.empty() || inspection.target.size() > 3))
        fail("存储过程定义查询要求保留原数据库方言与完整对象名");
      if (inspection.dorisFunction) {
        const auto &signature = *inspection.dorisFunction;
        if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || !isDorisGrammar(targetExtension) ||
            targetExtension != program.sourceExtension || inspection.kind != InspectionKind::CreateDefinition ||
            inspection.object != InspectionObject::Function || inspection.target.empty() || inspection.target.size() > 2 ||
            signature.owner.size() > 2 || inspection.full || inspection.extended || inspection.dorisBrief ||
            inspection.scope != InspectionScope::Default || inspection.database || inspection.catalog ||
            !inspection.dorisBaseTable.empty() || (inspection.target.size() == 2 && !signature.owner.empty() &&
            inspection.target.front() != signature.owner.back()))
          fail("函数签名需要保留 Doris 方言及原始数据库限定名", DiagnosticCode::InvalidQueryShape);
        put("SHOW CREATE ");
        if (signature.scope != DorisFunctionScope::Default) {
          put(dorisFunctionScopeName(signature.scope));
          put(" ");
        }
        put("FUNCTION ");
        name(inspection.target);
        put("(");
        separated(signature.arguments, [&](const auto &argument) {
          tick();
          const auto typeName = argument.name.empty() ? std::string{} : asciiUpper(argument.name.front());
          if (!argument.structured && !argument.arrayDimensions &&
              !detail::validDorisSignatureType(typeName, argument))
            fail("无效的函数签名参数类型", DiagnosticCode::InvalidQueryShape);
          type(argument);
        });
        put(")");
        if (!signature.owner.empty()) {
          put(" FROM ");
          name(signature.owner);
        }
        break;
      }
      if (inspection.dorisBrief || !inspection.dorisBaseTable.empty()) {
        if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || !isDorisGrammar(targetExtension) ||
            program.sourceExtension != targetExtension || inspection.kind != InspectionKind::CreateDefinition ||
            inspection.scope != InspectionScope::Default || inspection.extended || inspection.full ||
            inspection.ifNotExists || inspection.database || inspection.catalog || inspection.pattern ||
            inspection.target.empty() || inspection.target.size() > 3 ||
            (inspection.dorisBrief && inspection.object != InspectionObject::Table) ||
            (!inspection.dorisBaseTable.empty() && (inspection.object != InspectionObject::MaterializedView ||
                inspection.target.size() != 1 || inspection.dorisBaseTable.size() > 3)))
          fail("简略建表定义和同步物化视图查询需要保留 Doris 方言及原始对象类型", DiagnosticCode::InvalidQueryShape);
      }
      if (inspection.describeAll || inspection.object == InspectionObject::Catalog || inspection.catalog ||
          inspection.catalogLiteral || olapTableJobs(inspection.kind) || olapPartitionListing(inspection.kind)) {
        if (!mysql() || !isOlapExtension(targetExtension) || program.sourceExtension != targetExtension)
          fail("目录和索引查询必须保留源方言");
        if ((inspection.describeAll && (inspection.kind != InspectionKind::Describe ||
              inspection.column || inspection.pattern || inspection.target.empty())) ||
            (inspection.object == InspectionObject::Catalog &&
             ((inspection.kind != InspectionKind::CreateDefinition && inspection.kind != InspectionKind::DorisCatalog) ||
              inspection.target.size() != 1)) ||
            (inspection.catalogLiteral && (inspection.object != InspectionObject::Catalog ||
              targetExtension != SqlExtension::StarRocks)) ||
            (inspection.catalog && (!inspection.database || inspection.target.empty() ||
              inspection.target.size() > 2 ||
              (inspection.kind != InspectionKind::Columns && inspection.kind != InspectionKind::Indexes))) ||
            (inspection.kind == InspectionKind::DorisIndexBuildJobs && !inspection.target.empty()) ||
            (olapTableJobs(inspection.kind) && (!olapShowListing(inspection.kind, targetExtension) ||
              inspection.pattern || inspection.target.size() > 2 || (inspection.database && !inspection.target.empty()))) ||
            (olapPartitionListing(inspection.kind) && (inspection.pattern || inspection.database ||
              inspection.target.empty() || inspection.target.size() > 3)))
          fail("目录或索引检查语句的结构不正确", DiagnosticCode::InvalidQueryShape);
      }
      if (dorisIndexPolicyListing(inspection.kind)) {
        if (!isDorisGrammar(targetExtension) || program.sourceExtension != targetExtension ||
            !inspection.target.empty() || inspection.database || inspection.catalog || inspection.pattern ||
            q.where || !q.orderBy.empty() || q.limit || q.offset || inspection.full || inspection.extended)
          fail("查询倒排索引分析组件需要保留原方言且不接受额外子句");
        put("SHOW ");
        put(inspectionKindName(inspection.kind));
        break;
      }
      if (inspection.kind == InspectionKind::DorisCatalog) {
        if (!isDorisGrammar(targetExtension) || program.sourceExtension != targetExtension ||
            inspection.object != InspectionObject::Catalog || inspection.target.size() != 1)
          fail("SHOW CATALOG 需要 Doris 兼容方言及一个目录名");
        put("SHOW CATALOG ");
        identifier(inspection.target.front());
        break;
      }
      const bool starRocksListing = inspection.kind == InspectionKind::StarRocksMaterializedViews ||
                                    inspection.kind == InspectionKind::StarRocksMaterializedViewJobs;
      if (starRocksListing && (!mysql() || targetExtension != SqlExtension::StarRocks ||
                               program.sourceExtension != targetExtension ||
                               inspection.object != InspectionObject::MaterializedView ||
                               (inspection.database && !inspection.target.empty()) ||
                               (inspection.pattern && inspection.kind == InspectionKind::StarRocksMaterializedViewJobs)))
        fail("invalid StarRocks materialized view inspection or target profile");
      if (mysql() && inspection.object == InspectionObject::MaterializedView &&
          (!isOlapExtension(targetExtension) || targetExtension != program.sourceExtension))
        fail("SHOW CREATE MATERIALIZED VIEW requires the original analytical MySQL profile");
      if (cnosDb) {
        if (inspection.kind == InspectionKind::Describe) {
          put("DESCRIBE "); put(inspectionObjectName(inspection.object));
          put(" "); name(inspection.target);
        } else {
          put("SHOW "); put(inspectionKindName(inspection.kind));
        }
        break;
      }
      if (trino()) {
        if (targetExtension == SqlExtension::PrestoSql &&
            ((inspection.kind == InspectionKind::Functions && !inspection.target.empty()) ||
             (inspection.kind == InspectionKind::CreateDefinition && inspection.object == InspectionObject::Function) ||
             (inspection.kind == InspectionKind::Grants && inspection.object == InspectionObject::Schema)))
          fail("PrestoSQL 350 lacks this form of metadata inspection", DiagnosticCode::UnsupportedVersion);
        if (inspection.kind == InspectionKind::Describe) {
          put("DESCRIBE "); name(inspection.target);
          break;
        }
        put("SHOW ");
        put(inspectionKindName(inspection.kind));
        if (inspection.kind == InspectionKind::CreateDefinition) {
          put(" "); put(inspectionObjectName(inspection.object));
          put(" "); name(inspection.target);
        } else if (inspection.kind == InspectionKind::TableStatistics) {
          put(" FOR ");
          if (q.source) { put("("); statement(q.source); put(")"); }
          else name(inspection.target);
        } else if (inspection.kind == InspectionKind::Grants && !inspection.target.empty()) {
          put(" ON "); put(inspectionObjectName(inspection.object));
          put(" "); name(inspection.target);
        } else if (!inspection.target.empty()) {
          put(" FROM "); name(inspection.target);
        }
        if (inspection.pattern) { put(" LIKE "); expr(q, inspection.pattern); }
        if (inspection.escape) { put(" ESCAPE "); expr(q, inspection.escape); }
        break;
      }
      if (inspection.kind == InspectionKind::DdlStatus ||
          inspection.kind == InspectionKind::DdlJobs) {
        if (!dialectPrinterTraits(dialect).isTiDbEngine) fail("ADMIN SHOW DDL requires TiDB");
        put(inspectionKindName(inspection.kind));
        if (inspection.jobCount) put(" " + std::to_string(*inspection.jobCount));
        if (q.where) { put(" WHERE "); expr(q, q.where); }
        break;
      }
      if (inspection.kind == InspectionKind::Warnings || inspection.kind == InspectionKind::Errors) {
        if (!inspection.diagnosticOptions || (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && dialect != referenceEngineDialect(CoreReferenceEngine::MariaDb)))
          fail("diagnostic inspection requires native MySQL or MariaDB diagnostics");
        const auto &options = *inspection.diagnosticOptions;
        if ((options.countOnly && options.count) || (options.offset && !options.count))
          fail("invalid diagnostic inspection limit", DiagnosticCode::InvalidQueryShape);
        put(options.countOnly ? "SHOW COUNT(*) " : "SHOW ");
        put(inspectionKindName(inspection.kind));
        if (options.count) {
          put(" LIMIT ");
          if (options.offset) {
            put(std::to_string(*options.offset));
            put(", ");
          }
          put(std::to_string(*options.count));
        }
        break;
      }
      if (inspection.kind == InspectionKind::Describe) {
        put("DESCRIBE "); name(inspection.target);
        if (inspection.describeAll) put(" ALL");
        if (inspection.column) { put(" "); identifier(*inspection.column); }
        if (inspection.pattern) { put(" "); expr(q, inspection.pattern); }
        break;
      }
      if (const auto replication = mysqlReplicationInspectionName(inspection.kind, inspection.legacyReplicationTerminology)) {
        if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceExtension != SqlExtension::None)
          fail("replication inspection requires native MySQL");
        put("SHOW ");
        put(replication);
        if (inspection.replicationChannel) {
          if (inspection.kind != InspectionKind::ReplicaStatus)
            fail("FOR CHANNEL requires replica status", DiagnosticCode::InvalidQueryShape);
          put(" FOR CHANNEL ");
          literal(*inspection.replicationChannel);
        }
        break;
      }
      put("SHOW ");
      if (inspection.dorisBrief) put("BRIEF ");
      if (inspection.extended) put("EXTENDED ");
      if (inspection.full) put("FULL ");
      if (inspection.scope == InspectionScope::Global) put("GLOBAL ");
      if (inspection.scope == InspectionScope::Session) put("SESSION ");
      put(inspectionKindName(inspection.kind));
      if (inspection.kind == InspectionKind::CreateDefinition) {
        put(" "); put(inspectionObjectName(inspection.object));
        if (inspection.ifNotExists) put(" IF NOT EXISTS");
        put(" ");
        if (inspection.catalogLiteral) literal(inspection.target.front());
        else name(inspection.target);
        if (!inspection.dorisBaseTable.empty()) {
          put(" ON ");
          name(inspection.dorisBaseTable);
        }
      } else if (!inspection.target.empty()) { put(" FROM "); name(inspection.target); }
      if (inspection.database) {
        put(" FROM ");
        if (inspection.catalog) { identifier(*inspection.catalog); put("."); }
        identifier(*inspection.database);
      }
      if (inspection.pattern) { put(" LIKE "); expr(q, inspection.pattern); }
      if (q.where) { put(" WHERE "); expr(q, q.where); }
      if (starRocksListing || olapTableJobs(inspection.kind) || olapPartitionListing(inspection.kind) ||
          (targetExtension == SqlExtension::StarRocks && olapShowListing(inspection.kind, targetExtension))) {
        order(q);
        if (q.offset && !q.limit) fail("SHOW 语句中的 OFFSET 需要 LIMIT");
        pagination(q);
      }
      break;
    }
    case StatementKind::Merge:
      merge(q);
      break;
    case StatementKind::Call:
      if (const auto &call = q.ext().oracleCollectionProcedure) {
        const auto &method = nativeOracleCollectionMethod(call->method, true);
        if (!call->receiver || call->receiver >= options.localNames.size() ||
            options.localNames[call->receiver].name.empty())
          fail("unbound collection receiver in target backend", DiagnosticCode::InvalidQueryShape);
        const auto &receiver = options.localNames[call->receiver];
        put("CALL ");
        if (!receiver.scope.empty()) {
          identifier(receiver.scope);
          put(".");
        }
        identifier(receiver.name);
        put(".");
        put(method.name);
        put("(");
        separated(q.arguments, [&](auto argument) { expr(q, argument); });
        put(")");
        break;
      }
      if (dialectPrinterTraits(program.sourceDialect).isFirebirdEngine || firebird()) {
        if (!firebird() || !dialectPrinterTraits(program.sourceDialect).isFirebirdEngine)
          fail("Firebird EXECUTE PROCEDURE requires a matching output parameter policy");
        if (q.routine.empty() || q.routine.size() > 2)
          fail("invalid Firebird procedure name", DiagnosticCode::InvalidQueryShape);
        put("EXECUTE PROCEDURE ");
        name(q.routine);
        if (!q.arguments.empty()) {
          put("(");
          separated(q.arguments, [&](auto id) { expr(q, id); });
          put(")");
        }
      } else if (q.ext().sqlServerExecute) {
        if (!mssql() || program.sourceDialect != dialect)
          fail("EXECUTE requires SQL Server module and return-value semantics");
        const auto &execute = *q.ext().sqlServerExecute;
        put("EXEC ");
        if (execute.returnStatus) {
          expr(q, execute.returnStatus);
          put(" = ");
        }
        if (execute.dynamic) {
          const auto &dynamic = *execute.dynamic;
          put("(");
          for (std::size_t i = 0; i < dynamic.command.size(); ++i) {
            if (i) put(" + ");
            expr(q, dynamic.command[i]);
          }
          if (!q.arguments.empty()) {
            put(", ");
            separated(q.arguments, [&](auto id) { expr(q, id); });
          }
          put(")");
          if (dynamic.principalKind != SqlServerExecutionPrincipal::None) {
            put(dynamic.principalKind == SqlServerExecutionPrincipal::User ? " AS USER = " : " AS LOGIN = ");
            expr(q, dynamic.principal);
          }
          if (dynamic.linkedServer) {
            put(" AT ");
            identifier(*dynamic.linkedServer);
          }
        } else if (execute.moduleVariable) {
          expr(q, execute.moduleVariable);
        } else {
          if (q.routine.empty() || q.routine.front().empty() || q.routine.back().empty())
            fail("missing EXECUTE module name", DiagnosticCode::InvalidQueryShape);
          for (std::size_t i = 0; i < q.routine.size(); ++i) {
            if (i) put(".");
            if (!q.routine[i].empty()) identifier(q.routine[i]);
          }
        }
        if (!execute.dynamic && !q.arguments.empty()) {
          put(" ");
          separated(q.arguments, [&](auto id) { expr(q, id); });
        }
        if (execute.recompile) put(" WITH RECOMPILE");
        if (execute.resultSets != SqlServerResultSets::Default) {
          put(execute.recompile ? ", RESULT SETS " : " WITH RESULT SETS ");
          if (execute.resultSets == SqlServerResultSets::None) put("NONE");
          else if (execute.resultSets == SqlServerResultSets::Undefined) put("UNDEFINED");
          else {
            if (!execute.resultDefinitions || execute.resultDefinitions->empty())
              fail("EXECUTE result definitions are missing", DiagnosticCode::InvalidQueryShape);
            put("(");
            separated(*execute.resultDefinitions, [&](const auto &definition) {
              if (const auto *columns = std::get_if<std::vector<SqlServerResultColumn>>(&definition.shape)) {
                if (columns->empty()) fail("an EXECUTE result set requires at least one column", DiagnosticCode::InvalidQueryShape);
                put("(");
                separated(*columns, [&](const SqlServerResultColumn &column) {
                  identifier(column.name);
                  put(" ");
                  type(column.type);
                  if (column.collation) { put(" COLLATE "); put(collationName({*column.collation})); }
                  if (column.nullable) put(*column.nullable ? " NULL" : " NOT NULL");
                });
                put(")");
              } else if (const auto *reference = std::get_if<SqlServerResultReference>(&definition.shape)) {
                put(reference->kind == SqlServerResultReference::Kind::Object ? "AS OBJECT " : "AS TYPE ");
                const auto &name = reference->name;
                if (name.empty() || name.front().empty() || name.back().empty())
                  fail("missing EXECUTE result reference name", DiagnosticCode::InvalidQueryShape);
                for (std::size_t i = 0; i < name.size(); ++i) {
                  if (i) put(".");
                  if (!name[i].empty()) identifier(name[i]);
                }
              } else {
                put("AS FOR XML");
              }
            });
            put(")");
          }
        }
      } else {
        if (q.ext().damengCall) {
          if (!oracle() || !dameng() || program.sourceDialect != dialect || program.sourceExtension != targetExtension)
            fail("Dameng module calls require matching native invocation semantics");
          if (q.routine.empty() || q.routine.size() > 3 || (!q.ext().damengCall->parenthesized &&
              (!q.arguments.empty() || (!q.ext().damengCall->explicitCall && q.routine.size() == 1 && !q.ext().oracleRoutineLink))))
            fail("invalid Dameng module invocation", DiagnosticCode::InvalidQueryShape);
        }
        if (!q.ext().damengCall || q.ext().damengCall->explicitCall) put("CALL ");
        name(q.routine);
        if (q.ext().oracleRoutineLink) {
          if (!oracle() || (targetExtension != SqlExtension::None && !dameng()) || program.sourceDialect != dialect ||
              program.sourceExtension != targetExtension || q.routine.empty() || q.routine.size() > 3 ||
              q.ext().oracleRoutineLink->name.empty())
            fail("remote procedures require matching native database link semantics");
          put("@");
          identifier(q.ext().oracleRoutineLink->name);
        }
        if (q.ext().damengCall && !q.ext().damengCall->parenthesized) break;
        put("(");
        separated(q.arguments, [&](auto id) { expr(q, id); });
        put(")");
      }
      break;
    case StatementKind::Select:
      select(q, outerLocks, into);
      break;
    case StatementKind::Insert:
      insert(q);
      oracleErrorLogging(q);
      writeIsolation(q);
      break;
    case StatementKind::Update:
      update(q);
      oracleErrorLogging(q);
      writeIsolation(q);
      break;
    case StatementKind::Delete:
      deleteStatement(q);
      oracleErrorLogging(q);
      writeIsolation(q);
      break;
    case StatementKind::RefreshMaterializedView: {
      if (q.ddl && q.ddl->olap && q.ddl->olap->view) {
        starRocksView(q, *q.ddl);
        break;
      }
      if (trino() && program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Trino) && q.ddl && !q.ddl->postgresRefresh &&
          q.ddl->object == ObjectKind::MaterializedView) {
        put("REFRESH MATERIALIZED VIEW ");
        name(q.ddl->name);
        break;
      }
      if (!pg() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || !usesCoreSqlGrammar(program.sourceExtension) ||
          !q.ddl || !q.ddl->postgresRefresh || q.ddl->object != ObjectKind::MaterializedView)
        fail("REFRESH MATERIALIZED VIEW requires native PostgreSQL materialization semantics");
      const auto &refresh = *q.ddl->postgresRefresh;
      if (refresh.concurrently && refresh.withData == false)
        fail("CONCURRENTLY cannot be combined with WITH NO DATA", DiagnosticCode::InvalidQueryShape);
      put("REFRESH MATERIALIZED VIEW ");
      if (refresh.concurrently) put("CONCURRENTLY ");
      name(q.ddl->name);
      if (refresh.withData) put(*refresh.withData ? " WITH DATA" : " WITH NO DATA");
      break;
    }
    case StatementKind::SqlServerDeclareScalar: {
      if (!mssql() || dialect != program.sourceDialect || !q.ext().sqlServerScalarDeclarations ||
          q.ext().sqlServerScalarDeclarations->size() != q.arguments.size() || q.arguments.empty())
        fail("scalar declarations require Transact-SQL batch semantics");
      put("DECLARE ");
      for (std::size_t i = 0; i < q.arguments.size(); ++i) {
        if (i) put(", ");
        const auto &declaration = (*q.ext().sqlServerScalarDeclarations)[i];
        parameter(declaration.binding.variable.name);
        put(" ");
        type(declaration.type);
        if (q.arguments[i]) {
          put(" = ");
          expr(q, q.arguments[i]);
        }
      }
      break;
    }
    case StatementKind::SqlServerAssignScalar: {
      if (!q.ext().sqlServerScalarAssignment || q.arguments.size() != 1 || !q.arguments.front())
        fail("scalar assignments require Transact-SQL batch semantics");
      put("SET ");
      sqlServerAssignmentHead(*q.ext().sqlServerScalarAssignment);
      expr(q, q.arguments.front());
      if (q.ext().sqlServerScalarAssignment->operation == SqlServerScalarOperator::XmlModify) put(")");
      break;
    }
    case StatementKind::DeclareTableVariable: {
      if (!mssql() || dialect != program.sourceDialect || !q.ddl || q.ddl->name.size() != 1 ||
          q.ddl->definitions.empty())
        fail("a table variable declaration requires Transact-SQL batch semantics");
      put("DECLARE ");
      parameter(q.ddl->name.front());
      put(" TABLE ");
      sqlServerLocalTableDefinition(q, *q.ddl);
      break;
    }
    default:
      ddl(q);
    }
    if (!q.ext().sqlServerQueryHints.empty()) {
      if (!mssql() || targetExtension != SqlExtension::None || program.sourceDialect != dialect)
        fail("OPTION requires native SQL Server query hint semantics");
      put(" OPTION (");
      separated(q.ext().sqlServerQueryHints, [&](const SqlServerQueryHint &hint) {
        const auto *spec = sqlServerHintSpec(hint.kind);
        if (!spec || spec->number != hint.argument.has_value())
          fail("invalid query hint model", DiagnosticCode::InvalidQueryShape);
        if ((hint.kind == SqlServerQueryHintKind::UseHint) != !hint.names.empty())
          fail("invalid USE HINT model", DiagnosticCode::InvalidQueryShape);
        put(spec->spelling);
        if (!hint.names.empty()) {
          put("(");
          separated(hint.names, [&](const auto &name) { literal(name); });
          put(")");
        }
        if (hint.argument) { put(" "); put(std::to_string(*hint.argument)); }
      });
      put(")");
    }
    active.pop_back();
    origin = oldOrigin;
  }

auto Printer::runExpression(QueryId queryId, ExprId value) -> GeneratedSql {
    // The caller owns the surrounding SELECT and its declarations. Standalone
    // expressions must carry their resolved window instead of a source name.
    allowNamedWindowReferences=false;
    GeneratedSql result;
    try {
      poll();
      checkSourceHints();
      origin = query(queryId).origin;
      const auto &statement = query(queryId);
      expr(statement, value, firebird() && statement.context.firebirdPsql
          ? ExpressionRoot::Delimited : ExpressionRoot::Default);
      result.sql = std::move(sql);
    } catch (const PrintFailure &e) {
      result.diagnostics.push_back({e.code, origin, e.message});
    } catch (const std::exception &) {
      result.diagnostics.push_back(
          {DiagnosticCode::InvalidQueryShape, origin, "invalid expression IR"});
    }
    return result;
  }

auto Printer::run() -> GeneratedSql {
    GeneratedSql result;
    try {
      poll();
      checkSourceHints();
      if (program.roots.empty())
        fail("IR has no top-level statements",
             DiagnosticCode::InvalidQueryShape);
      if (dialect != program.sourceDialect)
        fail("cross-dialect generation requires semantic capability checks; "
             "this backend currently emits the source dialect only");
      if (mssql() && program.roots.size()>1)
        for (const auto id:program.roots) {
          const auto &root=query(id);
          if (root.ddl && sqlServerDefinitionRequiresBatch(root.kind,root.ddl->object))
            fail("SQL Server schema/view definitions require explicit separate batch boundaries");
        }
      for (std::size_t i = 0; i < program.roots.size(); ++i) {
        if (i)
          put("\n");
        statement(program.roots[i]);
        put(";");
      }
      result.sql = std::move(sql);
    } catch (const PrintFailure &e) {
      result.diagnostics.push_back({e.code, origin, e.message});
    } catch (const std::exception &) {
      result.diagnostics.push_back(
          {DiagnosticCode::InvalidQueryShape, origin, "invalid canonical IR"});
    }
    return result;
  }

} // namespace quesail::sql::compiler::printer_detail

namespace quesail::sql::compiler {
using printer_detail::Printer;
GeneratedSql generateSql(const ModelProgram &model, Dialect target,
                         GenerationOptions options) {
  return generateSql(model, DialectProfile{target}, std::move(options));
}
GeneratedSql generateSql(const ModelProgram &model, DialectProfile target,
                         GenerationOptions options) {
  const bool nativeDialect = (target.extension == SqlExtension::None && dialectPrinterTraits(target.dialect).isDerbyEngine) || (target.extension == SqlExtension::None && dialectPrinterTraits(target.dialect).isExasolEngine) ||
      (target.extension == SqlExtension::None && dialectPrinterTraits(target.dialect).isHsqlDbEngine);
  const bool verifiedNative = nativeDialect && model.sourceProfile() == target && !model.roots.empty() &&
      std::all_of(model.roots.begin(), model.roots.end(), [&](QueryId id) {
        if (!id || id > model.queries.size()) return false;
        const auto &root = model.queries[id - 1];
        if (dialectPrinterTraits(target.dialect).isDerbyEngine) return bool(root.trigger && root.trigger->derby);
        if (dialectPrinterTraits(target.dialect).isExasolEngine) return bool(root.ext().exasolSkyline);
        return root.kind == StatementKind::Select &&
            std::any_of(root.tables.begin(), root.tables.end(), [](const auto &table) { return bool(table.hsqlDbHistory); });
      });
  if (!verifiedNative && (analysisOnlyProfile(model.sourceProfile()) || analysisOnlyProfile(target))) {
    GeneratedSql result;
    result.diagnostics.push_back({DiagnosticCode::UnsupportedSyntax, {},
                                  "this SQL frontend supports syntax and IR analysis"});
    return result;
  }
  const bool openGaussSource = model.sourceExtension == SqlExtension::OpenGauss;
  const bool openGaussTarget = target.extension == SqlExtension::OpenGauss;
  if (openGaussSource != openGaussTarget) {
    GeneratedSql result;
    result.diagnostics.push_back({DiagnosticCode::UnsupportedSyntax, {},
                                  "openGauss SQL emission requires the native database profile"});
    return result;
  }
  return Printer(model, target, std::move(options)).run();
}
GeneratedSql generateExpression(const ModelProgram &model,QueryId query,ExprId expression,Dialect target,
                                GenerationOptions options,ExpressionColumnResolver columns,
                                ExpressionQueryResolver subqueries) {
  return generateExpression(model, query, expression, DialectProfile{target}, std::move(options),
                            std::move(columns), std::move(subqueries));
}
GeneratedSql generateExpression(const ModelProgram &model,QueryId query,ExprId expression,DialectProfile target,
                                GenerationOptions options,ExpressionColumnResolver columns,
                                ExpressionQueryResolver subqueries) {
  return Printer(model,target,std::move(options),std::move(columns),std::move(subqueries))
      .runExpression(query,expression);
}
GeneratedSql
generateTypeSql(const BasicTypeSpec<std::vector<std::string>> &spec,
                Dialect target) {
  ModelProgram p;
  p.sourceDialect = target;
  return Printer(p, target, {}).runType(spec);
}
} // namespace quesail::sql::compiler
