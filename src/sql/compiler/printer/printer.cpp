#include "printer_internal.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include "quesail/sql/compiler/dialect_printer_traits.hpp"
#include "quesail/sql/compiler/dialect_render_spec.hpp"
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
    return dialectRenderSpec(dialect).quoteIdent(name);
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
    static constexpr std::array<std::string_view, 15> operators{{"%","*","+","-","/","<","<=","<>","=",">",">=","AND","ILIKE","LIKE","OR"}};
    static_assert(quesail::sql::compiler::isSortedWords(operators));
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
    return quesail::sql::compiler::containsSortedWord(operators, op);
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
    if (const auto r = printStatementControl(q, id, outerLocks, into); r != StmtDispatch::Unhandled) {
      if (r == StmtDispatch::ReturnEarly) return;
    } else if (const auto r2 = printStatementExtended(q, id, outerLocks, into); r2 != StmtDispatch::Unhandled) {
      if (r2 == StmtDispatch::ReturnEarly) return;
    } else {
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
