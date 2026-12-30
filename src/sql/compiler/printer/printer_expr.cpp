#include "printer_internal.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include "quesail/sql/compiler/dialect_printer_traits.hpp"
#include "quesail/sql/compiler/number_parse.hpp"
namespace quesail::sql::compiler::printer_detail {

void Printer::expr(const ModelStatement &q, ExprId root, ExpressionRoot position) {
    using Action=ExpressionAction;
    const bool mysqlListBound = position == ExpressionRoot::MySqlListBound;
    const bool indexKey = position == ExpressionRoot::MySqlIndexKey;
    std::vector<Action> work{{root, {}, 0, 0,
        mysqlListBound || indexKey || (options.compactExpressions && position == ExpressionRoot::Delimited)}};
    auto text = [&](std::string value) {
      work.push_back({0, std::move(value)});
    };
    auto child = [&](ExprId id) { work.push_back({id, {}}); };
    auto operands = [&](const ModelExpression &e) {
      for (std::size_t i = e.operands.size(); i > 0; --i) {
        child(e.operands[i - 1]);
        if (i > 1)
          text(", ");
      }
    };
    while (!work.empty()) {
      tick();
      auto action = std::move(work.back());
      work.pop_back();
      if (action.query) {
        expressionQuery(action.query);
        continue;
      }
      if (action.cast) {
        const auto &e = expression(q, action.cast);
        if(e.castType) {
          const auto resolved = resolveDeclaredType(*e.castType, DialectProfile{dialect, targetExtension}, TypeUse::Cast);
          if(!resolved.error.empty())fail(resolved.error,DiagnosticCode::InvalidQueryShape);
          type(*e.castType);continue;
        }
        BasicTypeSpec<std::vector<std::string>> t;
        t.name = e.name;
        t.nameQuoted = e.nameQuoted;
        if (!e.value.empty()) {
          if (e.value.front() != '(' || e.value.back() != ')' ||
              e.value.find_first_not_of("0123456789,()") != std::string::npos)
            fail("unsupported cast type arguments");
          auto args = e.value.substr(1, e.value.size() - 2);
          std::size_t start = 0;
          while (start < args.size()) {
            auto comma = args.find(',', start);
            auto part = args.substr(
                start, comma == std::string::npos ? comma : comma - start);
            if (!numeric(part))
              fail("invalid cast type argument");
            t.arguments.push_back({TokenKind::Number, part});
            if (comma == std::string::npos)
              break;
            start = comma + 1;
          }
        }
        const auto resolved = resolveDeclaredType(t, DialectProfile{dialect, targetExtension}, TypeUse::Cast);
        if(!resolved.error.empty())fail(resolved.error,DiagnosticCode::InvalidQueryShape);
        type(t);
        continue;
      }
      if (!action.id) {
        put(action.text);
        continue;
      }
      const auto &e = expression(q, action.id);
      if (e.hasDialectPayload()) {
        if (const auto *dl = e.dialectExt(); dl && dl->informixLocation)
          fail("Informix distributed column reference requires native name resolution");
        if (const auto *ch = e.clickHouse();
            ch && ch->tupleColumnParts && (columns || targetExtension != SqlExtension::ClickHouse))
          fail("ClickHouse tuple paths require their original column scope");
      }
      if (columns && (e.kind == ExprKind::Name || e.outputColumn)) {
        const auto resolved = columns(q.id, action.id);
        if (!resolved)
          fail("expression column has no unique relational slot", DiagnosticCode::InvalidQueryShape);
        name(*resolved);
        continue;
      }
      if (e.localSymbol && e.kind != ExprKind::OracleCursorAttribute &&
          e.kind != ExprKind::OracleRecordField && e.kind != ExprKind::OracleNestedCollectionElement) {
        if (duckDbMacroParameterCount && e.kind == ExprKind::Name &&
            e.localSymbol <= duckDbMacroParameterCount && e.name.size() == 1) {
          identifier(e.name.front());
          continue;
        }
        if(q.package && oracle()) {
          if(e.localSymbol>q.package->declarations.size())
            fail("unbound package state symbol",DiagnosticCode::InvalidQueryShape);
          identifier(q.package->declarations[e.localSymbol-1].name);
          continue;
        }
        if (e.localSymbol >= options.localNames.size())
          fail("unbound procedural symbol in target backend", DiagnosticCode::InvalidQueryShape);
        if (e.oracleOrEmpty().collectionSubscript && (!oracle() || targetExtension != SqlExtension::None ||
                                           e.operands.size() != 1))
          fail("collection subscripts require native Oracle PL/SQL");
        const auto &local = options.localNames[e.localSymbol];
        if (local.positional && pg()) {
          put("$" + std::to_string(local.positional));
          continue;
        }
        if (local.name.empty())
          fail("unbound procedural symbol in target backend", DiagnosticCode::InvalidQueryShape);
        if (mssql()) {
          if (local.name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHI"
                                           "JKLMNOPQRSTUVWXYZ0123456789_") !=
              std::string::npos)
            fail("invalid local variable name");
          put("@");
          put(local.name);
        } else {
          if (firebird() && q.context.firebirdPsql && e.kind == ExprKind::Parameter) put(":");
          const bool damengRow = q.context.dialect == referenceEngineDialect(CoreReferenceEngine::Oracle) &&
              q.context.damengTrigger != DamengTriggerContext::None && local.name.front() == ':';
          if (damengRow) {
            if (!e.extraOrEmpty().localRecordMember || !damengTriggerAliasToken(std::string_view(local.name).substr(1)))
              fail("invalid Dameng trigger row field", DiagnosticCode::InvalidQueryShape);
            put(local.name);
          } else {
            if (!local.scope.empty()) {
              identifier(local.scope);
              put(".");
            }
            identifier(local.name);
          }
          if (e.extraOrEmpty().localRecordMember) {
            const auto count = std::max<std::size_t>(1, e.extraOrEmpty().localRecordMembers);
            if (count > e.name.size()) fail("invalid procedural record path", DiagnosticCode::InvalidQueryShape);
            for (std::size_t i = e.name.size() - count; i < e.name.size(); ++i) {
              put(".");
              if (e.kind == ExprKind::Star && i + 1 == e.name.size()) put("*");
              else identifier(e.name[i]);
            }
          }
        }
        if (e.oracleOrEmpty().collectionMethod) {
          const auto &method = nativeOracleCollectionMethod(*e.oracleOrEmpty().collectionMethod, false);
          put(".");
          put(method.name);
          if (e.kind == ExprKind::Call) {
            put("(");
            text(")");
            operands(e);
          }
        } else if (e.oracleOrEmpty().collectionSubscript) {
          put("(");
          text(")");
          child(e.operands.front());
        }
        continue;
      }
      if (e.oracleOrEmpty().macroExpansion && (!oracle() || program.sourceExtension != targetExtension))
        fail("Oracle SQL macro expansion requires its native dialect");
      if ((e.oracleOrEmpty().associativeConstructor || e.kind == ExprKind::OracleAssociativeChoice ||
           e.oracleOrEmpty().associativeIteration || e.kind == ExprKind::OracleIteratorQuery ||
           e.kind == ExprKind::OracleIteratorDynamicQuery || e.oracleOrEmpty().iteratorCursor || e.oracleOrEmpty().iteratorSymbol) &&
          (!oracle() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Oracle) ||
           program.sourceExtension != SqlExtension::None || targetExtension != SqlExtension::None))
        fail("associative-array qualified expressions require native Oracle PL/SQL");
      switch (e.kind) {
      case ExprKind::Db2OrderOf:
        if (!db2() || program.sourceDialect != dialect || program.sourceExtension != targetExtension ||
            e.name.empty() || e.name.size() > 3 || !e.operands.empty() || e.query)
          fail("Db2 ORDER OF requires its original query and platform");
        put("ORDER OF ");
        name(e.name);
        break;
      case ExprKind::Db2SpecialRegister: {
        const auto *reg = db2SpecialRegister(e.value);
        if (!db2() || program.sourceDialect != dialect || !reg)
          fail("Db2 special registers require the source session semantics");
        put(reg->name);
        if (!e.operands.empty()) {
          const auto &precision = q.expressions.at(e.operands.front());
          if (reg->type != TypeFamily::Timestamp || e.operands.size() != 1 ||
              precision.kind != ExprKind::Number || precision.value.empty() || precision.value.size() > 2 ||
              precision.value.find_first_not_of("0123456789") != std::string::npos ||
              parseStrictInt(precision.value).value_or(13) > 12)
            fail("invalid Db2 CURRENT TIMESTAMP precision", DiagnosticCode::InvalidQueryShape);
          put("(");
          put(precision.value);
          put(")");
        }
        break;
      }
      case ExprKind::DatePart:
        if (!e.operands.empty() || !e.name.empty() ||
            !((dameng() && program.sourceExtension == SqlExtension::Dameng && !damengDatePart(e.value).empty()) ||
              (dialect == referenceEngineDialect(CoreReferenceEngine::MySql) && targetExtension == SqlExtension::None &&
               dialectPrinterTraits(program.sourceProfile()).isExactMySqlProfile && !mySqlDatePart(e.value).empty()) ||
              (mssql() && targetExtension == SqlExtension::None &&
               dialectPrinterTraits(program.sourceProfile()).isExactSqlServerProfile && !sqlServerDatePart(e.value).empty())))
          fail("invalid or unmapped date part", DiagnosticCode::InvalidQueryShape);
        put(e.value);
        break;
      case ExprKind::SqlServerPartitionValue:
        if (!mssql() || targetExtension != SqlExtension::None ||
            !dialectPrinterTraits(program.sourceProfile()).isExactSqlServerProfile ||
            e.name.empty() || e.name.size() > 2 || e.operands.size() != 1)
          fail("$PARTITION requires native SQL Server partition semantics");
        if (e.name.size() == 2) {
          identifier(e.name.front());
          put(".");
        }
        put("$PARTITION.");
        identifier(e.name.back());
        put("(");
        expr(q, e.operands.front());
        put(")");
        break;
      case ExprKind::MergeAction:
        if (pg() && program.sourceDialect == dialect && e.value == "MERGE_ACTION")
          put("MERGE_ACTION()");
        else if (mssql() && q.kind == StatementKind::Merge && e.value.empty())
          put("$action");
        else fail("MERGE action expression requires its native output clause", DiagnosticCode::InvalidQueryShape);
        break;
      case ExprKind::Name:
        if (e.value == "ORACLE_ROWID" || e.value == "ORACLE_ROWNUM") {
          if (!oracle() || program.sourceDialect != dialect || e.name.empty())
            fail("Oracle pseudocolumn requires native row semantics");
          if (e.name.size() > 1) {
            name(std::vector<std::string>(e.name.begin(), e.name.end() - 1));
            put(".");
          }
          put(e.value == "ORACLE_ROWID" ? "ROWID" : "ROWNUM");
          break;
        }
        if (e.dialectOrEmpty().exasolLocalAlias) {
          if (!dialectPrinterTraits(dialect).isExasolEngine || program.sourceDialect != dialect || e.name.size() != 1)
            fail("Exasol LOCAL alias references require their query scope");
          put("LOCAL.");
          identifier(e.name.front());
          break;
        }
        if (e.dialectOrEmpty().trinoRowColumnParts && (!trino() || program.sourceDialect != dialect))
          fail("Trino ROW field access requires a compatible row type");
        if (e.dialectOrEmpty().redshiftSuperColumnParts && targetExtension != SqlExtension::Redshift)
          fail("Redshift SUPER attribute navigation requires the source dialect");
        if (e.dialectOrEmpty().redshiftSuperColumnParts && q.context.redshiftSuperSettings &&
            q.context.redshiftSuperSettings->caseSensitiveAttributes)
          fail("case-sensitive Redshift SUPER paths require the original attribute spelling");
        if (e.duckDbOrEmpty().lambdaSymbol && (!pg() || program.sourceDialect != dialect))
          fail("DuckDB lambda bindings require the native lexical scope");
        if (!oracle() && program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Oracle) && e.name.size() == 3) {
          const std::vector<std::string> qualifier{e.name[0], e.name[1]};
          const auto &scope = e.binding ? query(e.binding->scope) : q;
          const auto target = std::find_if(scope.tables.begin(), scope.tables.end(), [&](const auto &table) {
            return !table.alias.empty() && oracleSchemaQualifiedRelation(table, qualifier);
          });
          if (target != scope.tables.end()) {
            name({target->alias, e.name.back()});
            break;
          }
        }
        name(e.name);
        break;
      case ExprKind::DuckDbLambda:
        if (!pg() || program.sourceDialect != dialect || !e.duckDbOrEmpty().lambda || e.duckDbOrEmpty().lambda->empty() ||
            e.operands.size() != 1)
          fail("DuckDB lambdas require the native higher-order expression grammar");
        put("LAMBDA ");
        separated(*e.duckDbOrEmpty().lambda, [&](const auto &parameter) { identifier(parameter.name); });
        put(": ");
        child(e.operands.front());
        break;
      case ExprKind::PostgresMultiUnnest:
        if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) ||
            e.operands.size() < 2 || e.operands.size() > 64)
          fail("multiple-array UNNEST requires PostgreSQL row zip semantics");
        put("UNNEST(");
        text(")");
        operands(e);
        break;
      case ExprKind::PostgresSubstring: {
        const bool range = e.value == "FROM FOR" || e.value == "SIMILAR";
        if (!pg() || program.sourceDialect != dialect || !usesCoreSqlGrammar(program.sourceExtension) ||
            (!range && e.value != "FROM" && e.value != "FOR") || e.operands.size() != (range ? 3 : 2))
          fail("keyword SUBSTRING requires PostgreSQL substring overloads");
        put("SUBSTRING(");
        text(")");
        if (range) {
          child(e.operands[2]);
          text(e.value == "SIMILAR" ? " ESCAPE " : " FOR ");
        }
        child(e.operands[1]);
        text(e.value == "FOR" ? " FOR " : e.value == "SIMILAR" ? " SIMILAR " : " FROM ");
        child(e.operands[0]);
        break;
      }
      case ExprKind::SqlTrim:
        if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::StandardTrim) ||
            program.sourceExtension != targetExtension ||
            e.operands.empty() || e.operands.size() > 2 ||
            (e.value != "BOTH" && e.value != "LEADING" && e.value != "TRAILING"))
          fail("TRIM requires an emitter for the selected dialect and trim semantics");
        put("TRIM(");
        text(")");
        child(e.operands.front());
        if (e.operands.size() == 2) {
          if (!mssql() || e.value != "BOTH") put(e.value + " ");
          text(" FROM ");
          child(e.operands.back());
        } else if (e.value != "BOTH") {
          put(e.value + (mssql() ? " ' ' FROM " : " FROM "));
        }
        break;
      case ExprKind::Star:
        if (!e.name.empty()) {
          if (e.name.back() != "*")
            fail("invalid wildcard name", DiagnosticCode::InvalidQueryShape);
          if (e.name.size() > 1) {
            name({e.name.begin(), e.name.end() - 1});
            put(".");
          }
        }
        put("*");
        break;
      case ExprKind::Number:
        if (!numeric(e.value) && !(firebird() && firebirdHexInteger(e.value)))
          fail("invalid numeric literal", DiagnosticCode::InvalidQueryShape);
        put(e.value);
        break;
      case ExprKind::BinaryLiteral:
        if (program.sourceExtension == SqlExtension::CockroachDb) {
          if (!pg() || targetExtension != SqlExtension::CockroachDb)
            fail("CockroachDB 位串和字节串需要保留原方言");
          if (e.value.compare(0, 2, "B'") == 0 && postgresBitLiteralWidth(e.value)) {
            put(e.value);
          } else {
            if (e.value.size() % 2 || e.value.find_first_not_of("0123456789ABCDEFabcdef") != std::string::npos)
              fail("CockroachDB 字节串编码无效", DiagnosticCode::InvalidQueryShape);
            put("X'");
            put(e.value);
            put("'");
          }
          break;
        }
        if (dialectPrinterTraits(program.sourceProfile()).isExactPostgresProfile) {
          if (!pg() || targetExtension != SqlExtension::None || !postgresBitLiteralWidth(e.value))
            fail("PostgreSQL bit string requires a valid native binary or hexadecimal literal");
          put(e.value);
          break;
        }
        if (mysql() && program.sourceDialect == dialect && mySqlBinaryLiteral(e.value)) {
          mySqlLiteralPrefix(e.mysqlOrEmpty().literalIntroducer, true);
          put(e.value);
          break;
        }
        if ((sqlite() || trino() || firebird()) && program.sourceDialect == dialect && e.value.size() % 2 == 0 &&
            e.value.find_first_not_of("0123456789ABCDEFabcdef") == std::string::npos) {
          firebirdLiteralPrefix(e.dialectOrEmpty().firebirdLiteralCharset);
          put("X'");
          put(e.value);
          put("'");
          break;
        }
        if (!mssql() || program.sourceDialect != dialect ||
            e.value.find_first_not_of("0123456789ABCDEFabcdef") != std::string::npos)
          fail("binary literal requires its source encoding and dialect");
        put("0x");
        put(e.value);
        break;
      case ExprKind::Interval: {
        if (!e.interval || ((program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Trino) || trino()) && program.sourceDialect != dialect) ||
            (!mysql() && !oracle() && !h2() && !trino() && dialect != referenceEngineDialect(CoreReferenceEngine::Postgres) && !dialectPrinterTraits(dialect).isHsqlDbEngine))
          fail("invalid interval expression",DiagnosticCode::InvalidQueryShape);
        const auto &s=*e.interval;
        if (const auto error = dameng() ? validateDamengInterval(s) : validateIntervalSpec(s, dialect); !error.empty()) fail(error, DiagnosticCode::InvalidQueryShape);
        if ((dialectPrinterTraits(program.sourceDialect).isHsqlDbEngine || dialectPrinterTraits(dialect).isHsqlDbEngine) &&
            program.sourceDialect != dialect) fail("HyperSQL interval arithmetic uses native semantics");
        const bool hsql = dialectPrinterTraits(dialect).isHsqlDbEngine;
        if (trino() && (s.leadingPrecision || s.fractionalPrecision) &&
            !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::TrinoIntervalPrecision))
          fail("Trino interval precision requires release 484 or newer", DiagnosticCode::UnsupportedVersion);
        put("INTERVAL ");
        if(mysql()) {
          if(e.operands.size()!=1 || s.mysqlUnit==IntervalUnit::None || !*intervalUnitName(s.mysqlUnit))fail("invalid MySQL interval shape");
          text(std::string(" ")+intervalUnitName(s.mysqlUnit));child(e.operands[0]);
        } else {
          if(!e.operands.empty() || s.mysqlUnit!=IntervalUnit::None)fail("invalid interval literal shape");
          if(s.prefixPrecision) {if(oracle() || h2() || !s.fractionalPrecision)fail("invalid interval prefix precision");put("("+std::to_string(*s.fractionalPrecision)+") ");}
          literal(e.value,false);
          if(s.leading!=IntervalField::None) {
            put(std::string(" ")+intervalFieldName(s.leading));
            if((oracle() || h2() || trino() || hsql) && s.leadingPrecision) {
              put("("+std::to_string(*s.leadingPrecision));
              if(s.leading==IntervalField::Second && s.fractionalPrecision)put(","+std::to_string(*s.fractionalPrecision));
              put(")");
            }
            if(s.trailing!=IntervalField::None)put(std::string(" TO ")+intervalFieldName(s.trailing));
            if(s.fractionalPrecision && !s.prefixPrecision && (!(oracle() || h2() || trino() || hsql) || s.leading!=IntervalField::Second))
              put("("+std::to_string(*s.fractionalPrecision)+")");
          }
        }
        break;
      }
      case ExprKind::Extract:
        if(e.operands.size()!=1 || mssql() || sqlite())fail("invalid EXTRACT target shape");
        // Parser supplied a dialect-validated field; reject malformed external IR.
        if (!(dameng() ? damengExtractField(e.value) : validExtractField(e.value, dialect)))
          fail("invalid EXTRACT field");
        put("EXTRACT("+e.value+" FROM ");text(")");child(e.operands[0]);
        break;
      case ExprKind::TypedLiteral:
        if(!e.castType || mssql() || dialectPrinterTraits(dialect).isSqliteEngine)
          fail("typed literal has no valid target type",DiagnosticCode::InvalidQueryShape);
        type(*e.castType);put(" ");literal(e.value,false);
        break;
      case ExprKind::String:
        mySqlLiteralPrefix(e.mysqlOrEmpty().literalIntroducer, false);
        firebirdLiteralPrefix(e.dialectOrEmpty().firebirdLiteralCharset);
        literal(e.value, e.extraOrEmpty().unicodeString);
        break;
      case ExprKind::Null:
        put("NULL");
        break;
      case ExprKind::Default:
        put("DEFAULT");
        break;
      case ExprKind::Boolean:
        if ((oracle() && q.context.environment == SemanticEnvironment::Sql) ||
            mssql() || (e.value != "TRUE" && e.value != "FALSE"))
          fail("boolean literal needs target version/type support");
        put(e.value);
        break;
      case ExprKind::Variable:
        if (mssql() && program.sourceDialect == dialect && e.value.rfind("@@", 0) == 0 &&
            e.value.size() > 2 && e.value.find_first_not_of(
                "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_$", 2) == std::string::npos) {
          put(e.value);
          break;
        }
        if (!mysql() || e.value.empty() || e.value[0] != '@')
          fail("unsupported user variable");
        [[fallthrough]];
      case ExprKind::Parameter:
        if (e.clickHouseOrEmpty().substitution) fail("ClickHouse typed substitutions require native parameter semantics");
        parameter(e.value,e.kind==ExprKind::Variable);
        break;
      case ExprKind::MySqlUserVariableAssignment: {
        if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect || targetExtension != SqlExtension::None ||
            e.operands.size() != 1 || !isCanonicalMySqlUserVariable(e.value))
          fail("user variable assignments require native MySQL expression semantics");
        const bool wrapped = action.id != root;
        if (wrapped) put("(");
        put(e.value);
        put(" := ");
        if (wrapped) text(")");
        child(e.operands.front());
        break;
      }
      case ExprKind::OracleCursorAttribute: {
        const bool bulk = oracleBulkCursorAttribute(e.value);
        const bool indexed = bulk && e.value != "BULK_EXCEPTIONS.COUNT";
        if (!oracle() || program.sourceDialect != dialect ||
            q.context.environment == SemanticEnvironment::Sql ||
            e.name.size() != 1 || e.operands.size() != (indexed ? 1u : 0u) ||
            (bulk ? e.name.front() != "SQL" || targetExtension != SqlExtension::None
                  : !isOracleCursorAttribute(e.value)))
          fail("cursor attributes require the source Oracle PL/SQL context");
        if (e.localSymbol) {
          if (e.localSymbol >= options.localNames.size())
            fail("Oracle cursor variable is missing its local binding");
          const auto &local = options.localNames[e.localSymbol];
          identifier(local.name);
        } else if (e.name.front() == "SQL") put("SQL");
        else name(e.name);
        if (indexed) {
          const auto dot = e.value.find('.');
          put("%" + e.value.substr(0, dot) + "(");
          text(dot == std::string::npos ? ")" : ")" + e.value.substr(dot));
          child(e.operands.front());
        } else {
          put("%" + e.value);
        }
        break;
      }
      case ExprKind::OracleReturningColumn:
        if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::OracleReturningRowVersion) ||
            program.sourceDialect != dialect || program.sourceExtension != targetExtension)
          fail("explicit Oracle OLD and NEW values require the native RETURNING clause");
        if (e.operands.size() != 1 || expression(q, e.operands.front()).kind != ExprKind::Name ||
            (e.value != "OLD" && e.value != "NEW"))
          fail("invalid Oracle RETURNING row version", DiagnosticCode::InvalidQueryShape);
        put(e.value + " ");
        child(e.operands.front());
        break;
      case ExprKind::OracleRecordField:
      case ExprKind::OracleNestedCollectionElement:
        if (!oracle() || program.sourceDialect != dialect || program.sourceExtension != SqlExtension::None ||
            targetExtension != SqlExtension::None || (!e.localSymbol && !e.oracleOrEmpty().subscriptReceiver && !e.extraOrEmpty().localRecord))
          fail("collection and record access requires native Oracle PL/SQL");
        if (e.kind == ExprKind::OracleRecordField) {
          if (e.name.size() != 1 || e.operands.size() != 1) fail("invalid PL/SQL record field");
          text("." + quotedIdentifier(e.name.front()));
        } else {
          if (!e.oracleOrEmpty().collectionSubscript || e.operands.size() != 2) fail("invalid PL/SQL collection index");
          text(")");
          child(e.operands.back());
          text("(");
        }
        child(e.operands.front());
        break;
      case ExprKind::MariaDbTriggerPredicate: {
        bool matched = false;
        if (dialect == referenceEngineDialect(CoreReferenceEngine::MariaDb) && program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::MariaDb) &&
            q.context.mySqlTriggerRows && e.operands.empty()) {
          const auto events = q.context.mySqlTriggerRows->events;
          for (const auto event : {TriggerEvent::Insert, TriggerEvent::Update, TriggerEvent::Delete})
            matched |= (events & triggerEventBit(event)) && e.value == mariaDbTriggerPredicateName(event);
        }
        if (!matched) fail("trigger event predicates require their native MariaDB trigger context");
        put(e.value);
        break;
      }
      case ExprKind::OracleExceptionStatus:
        if (!oracle() || program.sourceDialect != dialect || targetExtension != SqlExtension::None ||
            q.context.environment == SemanticEnvironment::Sql ||
            oracleExceptionStatusName(e.name) != e.value || e.value.empty() ||
            e.operands.size() > (e.value == "SQLCODE" ? 0u : 1u))
          fail("exception status access requires native Oracle PL/SQL");
        for (std::size_t i = 0; i < e.name.size(); ++i) {
          if (i) put(".");
          put(e.name[i]);
        }
        if (!e.operands.empty()) {
          put("(");
          text(")");
          child(e.operands.front());
        }
        break;
      case ExprKind::HierarchyValue:
        if (!oracle() || program.sourceDialect != dialect || !q.hierarchy ||
            !q.hierarchy->connectBy || !e.operands.empty() ||
            (e.value != "LEVEL" && e.value != "CONNECT_BY_ISLEAF" &&
             (e.value != "CONNECT_BY_ISCYCLE" || !q.hierarchy->noCycle)))
          fail("invalid Oracle hierarchical pseudocolumn", DiagnosticCode::InvalidQueryShape);
        put(e.value);
        break;
      case ExprKind::OracleRemoteCall:
        if (!oracle() || (targetExtension != SqlExtension::None && !dameng()) || program.sourceDialect != dialect ||
            program.sourceExtension != targetExtension || !e.oracleOrEmpty().routineLink || e.oracleOrEmpty().routineLink->name.empty() ||
            e.name.empty() || e.name.size() > 3 || e.extraOrEmpty().window || e.distinct)
          fail("remote functions require matching native database link semantics");
        name(e.name);
        put("@");
        identifier(e.oracleOrEmpty().routineLink->name);
        put("(");
        text(")");
        operands(e);
        break;
      case ExprKind::OracleSequenceValue:
        if (!detail::oracleSequenceProfile(program.sourceProfile()) ||
            program.sourceProfile() != DialectProfile{dialect, targetExtension} ||
            (e.oracleOrEmpty().sequenceDatabaseLink && targetExtension != SqlExtension::None) ||
            e.name.empty() || e.name.size() > 2 || !isOracleSequenceMember(e.value) || !e.operands.empty())
          fail("Oracle sequence values require the native sequence and session semantics");
        name(e.name);
        put("." + e.value);
        if (e.oracleOrEmpty().sequenceDatabaseLink) {
          put("@");
          name(*e.oracleOrEmpty().sequenceDatabaseLink);
        }
        break;
      case ExprKind::SequenceValue: {
        if ((mssql() || firebird()) && program.sourceDialect == dialect && program.sourceExtension == SqlExtension::None) {
          if (e.value != "NEXT VALUE FOR" || e.name.empty() || e.name.size() > 3 ||
              !e.operands.empty() || e.extraOrEmpty().window)
            fail("invalid SQL Server sequence value", DiagnosticCode::InvalidQueryShape);
          put("NEXT VALUE FOR ");
          name(e.name);
          break;
        }
        if (dialect != referenceEngineDialect(CoreReferenceEngine::MariaDb) || program.sourceDialect != dialect || e.name.empty() || e.name.size() > 2)
          fail("sequence evaluation requires native MariaDB statement and session semantics");
        const bool keyword = e.value == "NEXT VALUE FOR" || e.value == "PREVIOUS VALUE FOR";
        if (e.value == "SETVAL" ? e.operands.empty() || e.operands.size() > 2 :
            (!keyword && e.value != "NEXTVAL" && e.value != "LASTVAL") || !e.operands.empty())
          fail("invalid MariaDB sequence operation", DiagnosticCode::InvalidQueryShape);
        put(e.value + (keyword ? " " : "("));
        name(e.name);
        if (!keyword) {
          for (std::size_t i = 0; i < e.operands.size(); ++i) {
            put(", ");
            const auto *argument = &expression(q, e.operands[i]);
            if (i == 0 && argument->kind == ExprKind::Unary && argument->operands.size() == 1 &&
                (argument->value == "+" || argument->value == "-")) {
              put(argument->value);
              argument = &expression(q, argument->operands.front());
            }
            if ((argument->kind == ExprKind::Number && !argument->value.empty() &&
                 argument->value.find_first_not_of("0123456789") == std::string::npos) ||
                (i == 1 && argument->kind == ExprKind::Boolean &&
                 (argument->value == "TRUE" || argument->value == "FALSE")))
              put(argument->value);
            else
              fail("SETVAL requires native integer or flag literals", DiagnosticCode::InvalidQueryShape);
          }
          put(")");
        }
        break;
      }
      case ExprKind::Unary:
        if (e.operands.size() != 1 ||
            (e.value != "+" && e.value != "-" && e.value != "NOT" &&
             !(oracle() && program.sourceDialect == dialect && q.hierarchy &&
               q.hierarchy->connectBy && (e.value == "PRIOR" || e.value == "CONNECT_BY_ROOT"))))
          fail("invalid unary expression", DiagnosticCode::InvalidQueryShape);
        if ((!mysqlListBound && !indexKey) || !action.noOuter) {
          put("(");
          text(")");
        }
        put(e.value);
        put(" ");
        child(e.operands[0]);
        break;
      case ExprKind::LikeEscape: {
        const bool similar = postgresSimilarMatchOperator(e.value);
        if (e.operands.size()!=3 ||
            (!similar && e.value!="LIKE" && e.value!="NOT LIKE" && e.value!="ILIKE" && e.value!="NOT ILIKE"))
          fail("invalid pattern ESCAPE model",DiagnosticCode::InvalidQueryShape);
        if (similar && !operatorAllowed(e.value))
          fail("SIMILAR TO ESCAPE requires native PostgreSQL pattern semantics");
        if (program.sourceDialect!=dialect)
          fail("LIKE/ILIKE ESCAPE requires an explicit target escape and collation policy");
        if ((e.value=="ILIKE" || e.value=="NOT ILIKE") && !pg())
          fail("ILIKE ESCAPE requires PostgreSQL semantics");
        if (const auto &escape=expression(q,e.operands[2]);
            escape.kind==ExprKind::String && escape.value.empty() && !pg() && !oracle() && !mysql())
          fail("target does not support an empty ESCAPE character");
        put("(");
        text(")");
        child(e.operands[2]);
        text(" ESCAPE ");
        child(e.operands[1]);
        text(" " + e.value + " ");
        child(e.operands[0]);
        break;
      }
      case ExprKind::Binary: {
        if (e.operands.size() != 2)
          fail("invalid binary arity", DiagnosticCode::InvalidQueryShape);
        const bool postgresOperators = hasFeatureGrammar(program.sourceProfile(), SqlFeature::PostgresJsonOperators);
        const bool postgresRangeOperator = program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Postgres) &&
            usesCoreSqlGrammar(program.sourceExtension) && postgresOverlapOrRangeOperator(e.value);
        const bool distance = postgresDistanceOperator(program.sourceProfile(), e.value) != PostgresDistance::None;
        if (distance && (!pg() || targetExtension != program.sourceExtension))
          fail("distance operators require the original PostgreSQL overloads");
        const bool postgresNativeOperator = (postgresOperators && bool(postgresJsonOperator(e.value))) ||
            postgresRangeOperator || distance;
        const auto &left = expression(q, e.operands[0]);
        const auto &right = expression(q, e.operands[1]);
        if (!pg() && (postgresNativeOperator || (postgresOperators && e.value == "-" &&
                     postgresNativeType(program.types.get(left.sqlType), "jsonb"))))
          fail("operator " + e.value + " needs explicit PostgreSQL operand and result semantics for conversion");
        if (mysql() && (e.value == "->" || e.value == "->>")) {
          const auto &document = expression(q, e.operands[0]);
          const auto &path = expression(q, e.operands[1]);
          if ((dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && !dialectPrinterTraits(dialect).isTiDbEngine) || program.sourceDialect != dialect ||
              document.kind != ExprKind::Name || path.kind != ExprKind::String || !path.mysqlOrEmpty().literalIntroducer.empty())
            fail("JSON column-path syntax requires its native dialect and operand types");
          if (!action.noOuter) { put("("); text(")"); }
          child(e.operands[1]);
          text(" " + e.value + " ");
          child(e.operands[0]);
          break;
        }
        if (dialectPrinterTraits(program.sourceDialect).isMySqlFamilyEngine && (e.value == "->" || e.value == "->>"))
          fail("MySQL JSON column-path operators cannot be mapped to the target JSON path semantics");
        if (e.value == "MEMBER OF") {
          if (!jsonMembershipDialect(dialect) || program.sourceDialect != dialect)
            fail("JSON membership requires its native operand conversion semantics");
          put("(");
          text("))");
          child(e.operands[1]);
          text(" MEMBER OF (");
          child(e.operands[0]);
          break;
        }
        auto op = e.value;
        if (op == "CONCAT") {
          if (dialect != program.sourceDialect && (db2() || dialectPrinterTraits(program.sourceDialect).isDb2Engine))
            fail("Db2 concatenation requires explicit mapping of implicit casts and string units");
          if (mysql() && !program.mysqlPipesAsConcat)
            fail("MySQL concat operator requires PIPES_AS_CONCAT");
          op = "||";
        } else if (op == "NULL_SAFE_EQUAL") {
          if (!mysql())
            fail("null-safe equality is MySQL-specific");
          op = "<=>";
        } else if (op == "NOT LIKE") {
        } else if (!postgresNativeOperator && !operatorAllowed(op))
          fail("unsupported operator: " + op);
        if (sqlite()) {
          if (op == "IS DISTINCT FROM") op = "IS NOT";
          else if (op == "IS NOT DISTINCT FROM") op = "IS";
        }
        if (!action.noOuter) {
          put("(");
          text(")");
        }
        const auto binaryPriority = [&](std::string_view value) {
          if (pg() && (postgresOperators || program.sourceExtension == SqlExtension::AlloyDb)) {
            if (postgresDistanceOperator(program.sourceProfile(), value) != PostgresDistance::None) return 4;
            if (value == "CONCAT" || postgresJsonOperator(value) || postgresRegexMatchOperator(value) ||
                postgresOverlapOrRangeOperator(value)) return 4;
            const auto portable = portableBinaryPriority(value);
            return portable >= 4 ? portable + 1 : portable;
          }
          if (firebird() && value == "CONCAT") return 6;
          if (mysqlListBound && (value == "DIV" || value == "MOD"))
            return portableBinaryPriority("*");
          return portableBinaryPriority(value);
        };
        const auto priority = options.compactExpressions || mysqlListBound ? binaryPriority(e.value) : 0;
        const bool compactRight = priority && right.kind == ExprKind::Binary &&
                                  binaryPriority(right.value) > priority;
        const bool compactLeft = priority && left.kind == ExprKind::Binary &&
                                 (binaryPriority(left.value) > priority ||
                                  (priority != 3 && binaryPriority(left.value) == priority));
        const bool signedLeft = mysqlListBound && left.kind == ExprKind::Unary &&
                                (left.value == "-" || left.value == "+");
        work.push_back({e.operands[1], {}, 0, 0, compactRight});
        text(" " + op + " ");
        work.push_back(
            {e.operands[0],
             {},
             0,
             0,
             compactLeft || signedLeft || (left.kind == ExprKind::Binary && left.value == e.value &&
                 (e.value == "+" || e.value == "-" || e.value == "*" ||
                  e.value == "/" || e.value == "%" || e.value == "AND" ||
                  e.value == "OR" || e.value == "CONCAT"))});
        break;
      }
      case ExprKind::AggregateFilter: {
        if (!pg() && !sqlite() && !h2())
          fail("FILTER is unavailable in target dialect");
        if (e.operands.size() != 2 ||
            expression(q, e.operands[0]).kind != ExprKind::Call)
          fail("invalid aggregate FILTER model",
               DiagnosticCode::InvalidQueryShape);
        text(")");
        child(e.operands[1]);
        text(" FILTER (WHERE ");
        child(e.operands[0]);
        break;
      }
      case ExprKind::Window: {
        if (!e.extraOrEmpty().window || e.operands.empty())
          fail("invalid window model", DiagnosticCode::InvalidQueryShape);
        if (expression(q, e.operands[0]).kind != ExprKind::Call &&
            expression(q, e.operands[0]).kind != ExprKind::AggregateFilter)
          fail("window requires a function", DiagnosticCode::InvalidQueryShape);
        auto spec=*e.extraOrEmpty().window;
        std::vector<ExprId> keys(e.operands.begin()+1,e.operands.end());
        std::string reference;bool bare=false;
        if(allowNamedWindowReferences && pg() && program.sourceDialect==referenceEngineDialect(CoreReferenceEngine::Postgres) && e.extraOrEmpty().windowSource &&
           sourceWindowMatches(q,spec,keys,*e.extraOrEmpty().windowSource,q.namedWindows.size())) {
          spec=e.extraOrEmpty().windowSource->specification;reference=e.extraOrEmpty().windowSource->reference;bare=e.extraOrEmpty().windowSource->bare;
          keys.erase(keys.begin(),keys.end()-e.extraOrEmpty().windowSource->keys);
        }
        std::vector<Action> sequence{{e.operands.front(),{}}};
        if (e.extraOrEmpty().windowValuePosition) {
          if (program.sourceDialect != dialect ||
              !hasFeatureGrammar(program.sourceProfile(), SqlFeature::WindowValuePosition) ||
              (e.extraOrEmpty().windowValuePosition->direction == WindowValuePosition::Last && !windowSupportsLastPosition(dialect)))
            fail("target does not have verified NTH_VALUE position semantics");
          const auto position = windowValuePositionName(e.extraOrEmpty().windowValuePosition->direction);
          if (position.empty()) fail("invalid NTH_VALUE position", DiagnosticCode::InvalidQueryShape);
          sequence.push_back({0, " " + std::string(position)});
        }
        if (e.extraOrEmpty().windowNullTreatment) {
          if (program.sourceDialect != dialect ||
              !hasFeatureGrammar(program.sourceProfile(), SqlFeature::WindowNullTreatment) ||
              (e.extraOrEmpty().windowNullTreatment->mode == WindowNullTreatment::Ignore && !windowSupportsIgnoringNulls(dialect)))
            fail("target does not have verified window NULL treatment semantics");
          const auto treatment = windowNullTreatmentName(e.extraOrEmpty().windowNullTreatment->mode);
          if (treatment.empty()) fail("invalid window NULL treatment", DiagnosticCode::InvalidQueryShape);
          if (e.extraOrEmpty().windowNullTreatment->db2StringArgument) {
            const auto &call = expression(q, e.operands.front());
            const auto native = call.name.size() == 1 ? asciiUpper(call.name.front()) : std::string{};
            if (!db2() || e.extraOrEmpty().windowValuePosition || call.kind != ExprKind::Call || call.distinct ||
                (!call.nameQuoted.empty() && call.nameQuoted.front()) || call.extraOrEmpty().aggregateInputOrder ||
                call.extraOrEmpty().withinGroup || !db2WindowNullArgument(native, call.operands.size()))
              fail("invalid Db2 OLAP null treatment argument", DiagnosticCode::InvalidQueryShape);
            sequence = {{0, native + "("}};
            for (const auto argument : call.operands) {
              if (sequence.size() > 1) sequence.push_back({0, ", "});
              sequence.push_back({argument, {}});
            }
            sequence.push_back({0, ", '" + std::string(treatment) + "')"});
          } else {
            if (db2() && !isDb2ForI(targetExtension)) {
              const auto &call = expression(q, e.operands.front());
              if (call.name.size() != 1 || asciiUpper(call.name.front()) != "NTH_VALUE")
                fail("target Db2 platform does not support this NULL treatment suffix");
            }
            sequence.push_back({0, " " + std::string(treatment)});
          }
        }
        if(bare) sequence.push_back({0," OVER "+quotedIdentifier(reference)});
        else {
          sequence.push_back({0," OVER ("});
          auto body=windowSequence(spec,keys,reference);
          sequence.insert(sequence.end(),body.begin(),body.end());
          sequence.push_back({0,")"});
        }
        for(auto it=sequence.rbegin();it!=sequence.rend();++it) work.push_back(std::move(*it));
        break;
      }
      case ExprKind::NamedArgument:
        if (program.sourceDialect != dialect || e.name.size() != 1 || e.operands.size() != 1)
          fail("invalid or non-native named argument", DiagnosticCode::InvalidQueryShape);
        if (mssql() && q.ext().sqlServerExecute && e.value == "=") {
          parameter("@" + e.name.front());
        } else if ((pg() || oracle()) && (e.value == "=>" || (pg() && e.value == ":="))) {
          if (oracle() && e.oracleOrEmpty().recordOthers) put("OTHERS");
          else name(e.name);
        } else {
          fail("invalid or non-native parameter association", DiagnosticCode::InvalidQueryShape);
        }
        put(" ");
        put(e.value);
        put(" ");
        child(e.operands.front());
        break;
      case ExprKind::OracleAssociativeIterator: {
        if (!e.oracleOrEmpty().associativeIteration || e.operands.empty() || e.oracleOrEmpty().associativeIteration->controls.empty())
          fail("invalid Oracle associative-array iterator", DiagnosticCode::InvalidQueryShape);
        const auto &iteration = *e.oracleOrEmpty().associativeIteration;
        const auto iterand = [&](const auto &binding) {
          identifier(binding.name);
          if (binding.writable) put(*binding.writable ? " MUTABLE" : " IMMUTABLE");
          if (binding.declaredType) {
            put(" ");
            const auto &declared = *binding.declaredType;
            if (declared.anchor == TypeAnchor::RowType) {
              const auto cursors = q.context.oracleIteratorCursors;
              const auto cursor = cursors ? std::find_if(cursors->begin(), cursors->end(), [&](const auto &entry) {
                return entry.variable && entry.name == declared.name;
              }) : std::vector<OracleIteratorCursorBinding>::const_iterator{};
              if (cursors && cursor != cursors->end() && cursor->variable < options.localNames.size() &&
                  !options.localNames[cursor->variable].name.empty()) {
                const auto &local = options.localNames[cursor->variable];
                if (!local.scope.empty()) {
                  identifier(local.scope);
                  put(".");
                }
                identifier(local.name);
              } else {
                name(declared.name);
              }
              put("%ROWTYPE");
            } else {
              type(declared);
            }
          }
        };
        put("FOR ");
        iterand(iteration.iterand);
        if (iteration.valueIterand) {
          put(", ");
          iterand(*iteration.valueIterand);
        }
        put(" IN ");
        child(e.operands.back());
        text(" => ");
        if (iteration.index) {
          child(e.operands.at(*iteration.index));
          text(" INDEX ");
        } else if (iteration.association == OracleIteratorAssociation::Sequence) {
          text(" SEQUENCE");
        }
        for (std::size_t i = iteration.controls.size(); i > 0; --i) {
          const auto &control = iteration.controls[i - 1];
          if (control.filter) {
            child(e.operands.at(*control.filter));
            text(" WHEN ");
          }
          if (control.stoppingPredicate) {
            child(e.operands.at(*control.stoppingPredicate));
            text(" WHILE ");
          }
          if (control.step) {
            child(e.operands.at(*control.step));
            text(" BY ");
          }
          if (control.upper) {
            child(e.operands.at(*control.upper));
            text(" .. ");
          }
          child(e.operands.at(control.first));
          switch (control.source) {
          case OracleIteratorSource::Scalar: break;
          case OracleIteratorSource::Values: text("VALUES OF "); break;
          case OracleIteratorSource::Indices: text("INDICES OF "); break;
          case OracleIteratorSource::Pairs: text("PAIRS OF "); break;
          }
          if (control.repeat) text("REPEAT ");
          if (control.reverse) text("REVERSE ");
          if (i > 1) text(", ");
        }
        break;
      }
      case ExprKind::OracleAssociativeChoice:
        if (e.operands.size() != 2)
          fail("invalid Oracle associative array choice", DiagnosticCode::InvalidQueryShape);
        child(e.operands.at(1));
        text(" => ");
        child(e.operands.front());
        break;
      case ExprKind::OutputArgument:
        if (!mssql() || !q.ext().sqlServerExecute || e.operands.size() != 1 ||
            expression(q, e.operands.front()).kind != ExprKind::Parameter)
          fail("invalid EXECUTE OUTPUT argument", DiagnosticCode::InvalidQueryShape);
        text(" OUTPUT");
        child(e.operands.front());
        break;
      case ExprKind::SqlServerTypeMethod: {
        const bool scoped = e.value == "::";
        if (!mssql() || program.sourceDialect != dialect ||
            (scoped ? e.name.size() < 2 : e.name.size() != 1 || e.operands.empty()))
          fail("CLR type methods require native SQL Server emission");
        const auto first = scoped ? 0u : 1u;
        text(")");
        for (auto i = e.operands.size(); i > first; --i) {
          child(e.operands[i - 1]);
          if (i - 1 > first) text(", ");
        }
        if (scoped) {
          name(std::vector<std::string>(e.name.begin(), std::prev(e.name.end())));
          put("::" + quotedIdentifier(e.name.back()) + "(");
        } else if (e.value == "column") {
          text("." + quotedIdentifier(e.name.back()) + "(");
          child(e.operands.front());
        } else {
          put("(");
          text(")." + quotedIdentifier(e.name.back()) + "(");
          child(e.operands.front());
        }
        break;
      }
      case ExprKind::Call: {
        if (e.name.empty())
          fail("call has no name", DiagnosticCode::InvalidQueryShape);
        if (e.sqlServerOrEmpty().triggerTest) {
          if (!mssql() || program.sourceDialect != dialect || e.extraOrEmpty().window || e.extraOrEmpty().withinGroup ||
              e.distinct || !e.operands.empty())
            fail("trigger column tests require native SQL Server DML trigger semantics");
          if (const auto &column = e.sqlServerOrEmpty().triggerTest->column) {
            put("UPDATE(");
            name({*column});
            put(")");
          } else put("COLUMNS_UPDATED()");
          break;
        }
        if (program.sourceExtension != SqlExtension::None && program.sourceExtension != targetExtension &&
            (!e.routineResolved || e.extraOrEmpty().routineSchema == "pg_catalog")) {
          const auto builtin = builtinOperator(program.sourceProfile(), e.name, e.nameQuoted, e.argumentCount());
          if (builtin && builtin->nativeProfile != SqlExtension::None)
            fail(builtin->name + " requires the source product or an explicit function mapping");
        }
        if (dameng() && program.sourceExtension == SqlExtension::Dameng && e.name.size() == 1 &&
            (e.nameQuoted.empty() || !e.nameQuoted.front()) && !e.routineResolved &&
            asciiUpper(e.name.front()) == "DATE_PART" && e.operands.size() == 2 &&
            expression(q, e.operands.back()).kind == ExprKind::DatePart) {
          const auto &part = expression(q, e.operands.back());
          if (damengDatePart(part.value).empty() || !part.operands.empty() || !part.name.empty() ||
              e.distinct || e.extraOrEmpty().window || e.extraOrEmpty().withinGroup || e.extraOrEmpty().aggregateInputOrder)
            fail("invalid DM8 DATE_PART arguments", DiagnosticCode::InvalidQueryShape);
          put("DATE_PART(");
          text(", '" + part.value + "')");
          child(e.operands.front());
          break;
        }
        if (e.oracleOrEmpty().macroOperand && e.oracleOrEmpty().macroOperand->kind == OracleMacroOperandKind::ColumnNames) {
          if (!oracle() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Oracle) || program.sourceExtension != targetExtension ||
              e.operands.empty())
            fail("COLUMNS requires native Oracle SQL macro operand semantics");
          put("COLUMNS(");
          text(")");
          operands(e);
          break;
        }
        if (e.postgresOrEmpty().openGaussIncomingValue) {
          if (targetExtension != SqlExtension::OpenGauss || program.sourceExtension != targetExtension ||
              e.operands.size() != 1 || expression(q, e.operands.front()).kind != ExprKind::Name)
            fail("invalid openGauss incoming VALUES column", DiagnosticCode::InvalidQueryShape);
          put("VALUES(");
          text(")");
          // Native VALUES takes an unqualified name even when binding resolved its target relation.
          identifier(expression(q, e.operands.front()).name.back());
          break;
        }
        if (!pg() && program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Postgres) &&
            usesCoreSqlGrammar(program.sourceExtension) && (!e.routineResolved || e.extraOrEmpty().routineSchema == "pg_catalog")) {
          const auto op = builtinOperator(program.sourceDialect, e.name, e.nameQuoted, e.argumentCount());
          if (op && (op->name == "RANDOM_NORMAL" || (op->name == "RANDOM" && e.argumentCount() == 2)))
            fail("target cannot preserve PostgreSQL RANDOM distribution and bound types");
        }
        if (e.mysqlOrEmpty().fullText) {
          if (program.sourceDialect != dialect || !hasFeatureGrammar(program.sourceProfile(), SqlFeature::MySqlFullTextSearch))
            fail("MATCH AGAINST requires native full-text index and parser semantics");
          if (e.name.size() != 1 || asciiUpper(e.name.front()) != "MATCH" ||
              e.operands.size() < 2 || e.distinct || e.extraOrEmpty().withinGroup || e.extraOrEmpty().window)
            fail("invalid MATCH AGAINST expression", DiagnosticCode::InvalidQueryShape);
          put("MATCH(");
          text(")");
          const auto mode = mySqlFullTextModeName(*e.mysqlOrEmpty().fullText);
          if (!mode.empty()) text(" " + std::string(mode));
          child(e.operands.back());
          text(") AGAINST(");
          for (std::size_t i = e.operands.size() - 1; i > 0; --i) {
            if (expression(q, e.operands[i - 1]).kind != ExprKind::Name)
              fail("MATCH requires column references", DiagnosticCode::InvalidQueryShape);
            child(e.operands[i - 1]);
            if (i > 1) text(", ");
          }
          break;
        }
        if (e.mysqlOrEmpty().jsonValue) {
          using Response = JsonValueResponse;
          const auto &syntax = *e.mysqlOrEmpty().jsonValue;
          const auto expected = 2u + unsigned(syntax.onEmpty == Response::Default) +
                                unsigned(syntax.onError == Response::Default);
          if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect || e.name.size() != 1 ||
              asciiUpper(e.name.front()) != "JSON_VALUE" || e.operands.size() != expected ||
              expression(q, e.operands[1]).kind != ExprKind::String || e.distinct || e.extraOrEmpty().withinGroup)
            fail("JSON_VALUE needs native MySQL path and fallback semantics");
          if (!syntax.characterSet.empty() &&
              (!e.castType || e.castType->name.size() != 1 || asciiUpper(e.castType->name.front()) != "CHAR"))
            fail("unexpected JSON_VALUE character set", DiagnosticCode::InvalidQueryShape);
          if (!syntax.pathIntroducer.empty() && asciiUpper(syntax.pathIntroducer) != "N" &&
              (syntax.pathIntroducer.front() != '_' || syntax.pathIntroducer.size() == 1 ||
               syntax.pathIntroducer.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_") != std::string::npos))
            fail("invalid JSON_VALUE string introducer", DiagnosticCode::InvalidQueryShape);
          put("JSON_VALUE(");
          text(")");
          std::size_t argument = e.operands.size();
          const auto response = [&](Response mode, std::string event) {
            if (mode == Response::Unspecified) return;
            if (mode == Response::Null) text(" NULL ON " + event);
            else if (mode == Response::Error) text(" ERROR ON " + event);
            else if (mode == Response::Default) {
              const auto id = e.operands[--argument];
              const auto &value = expression(q, id);
              text(" ON " + event);
              if (value.kind == ExprKind::Unary) {
                if ((value.value != "+" && value.value != "-") || value.operands.size() != 1 ||
                    expression(q, value.operands.front()).kind != ExprKind::Number)
                  fail("invalid JSON_VALUE signed default", DiagnosticCode::InvalidQueryShape);
                child(value.operands.front());
                text(value.value);
              } else {
                if (value.kind != ExprKind::String && value.kind != ExprKind::Number &&
                    value.kind != ExprKind::Boolean && value.kind != ExprKind::BinaryLiteral &&
                    value.kind != ExprKind::TypedLiteral)
                  fail("JSON_VALUE default must be a literal", DiagnosticCode::InvalidQueryShape);
                child(id);
              }
              text(" DEFAULT ");
            }
          };
          response(syntax.onError, "ERROR");
          response(syntax.onEmpty, "EMPTY");
          if (e.castType) {
            if (!syntax.characterSet.empty()) text(" CHARACTER SET " + quotedIdentifier(syntax.characterSet));
            work.push_back({0, {}, 0, action.id});
            text(" RETURNING ");
          }
          child(e.operands[1]);
          if (!syntax.pathIntroducer.empty()) text(syntax.pathIntroducer);
          text(", ");
          child(e.operands[0]);
          break;
        }
        if (e.postgresOrEmpty().json) {
          using Function = PostgresJsonFunction;
          using Format = PostgresJsonFormat;
          using Wrapper = PostgresJsonWrapper;
          using Quotes = PostgresJsonQuotes;
          using Response = PostgresJsonResponse;
          const auto &syntax = *e.postgresOrEmpty().json;
          const auto format = [](Format value) {
            return value == Format::Default ? "" :
                   value == Format::Json ? " FORMAT JSON" : " FORMAT JSON ENCODING UTF8";
          };
          const bool emptyDefault = syntax.onEmpty == Response::Default;
          const bool errorDefault = syntax.onError == Response::Default;
          const auto count = 2 + syntax.passing.size();
          const auto *function = syntax.function == Function::Exists ? "JSON_EXISTS" :
                                 syntax.function == Function::Value ? "JSON_VALUE" : "JSON_QUERY";
          if (!pg() || program.sourceDialect != dialect || columns)
            fail("PostgreSQL SQL/JSON requires native JSON path and response semantics");
          if (e.name.size() != 1 || asciiUpper(e.name.front()) != function ||
              e.operands.size() != count + emptyDefault + errorDefault)
            fail("invalid PostgreSQL SQL/JSON expression", DiagnosticCode::InvalidQueryShape);
          put(std::string(function) + "(");
          text(")");
          const auto respond = [&](Response response, const char *event, std::size_t operand) {
            if (response == Response::Unspecified) return;
            text(event);
            switch (response) {
            case Response::Null: text(" NULL"); break;
            case Response::Error: text(" ERROR"); break;
            case Response::Default: child(e.operands[operand]); text(" DEFAULT "); break;
            case Response::True: text(" TRUE"); break;
            case Response::False: text(" FALSE"); break;
            case Response::Unknown: text(" UNKNOWN"); break;
            case Response::EmptyArray: text(" EMPTY ARRAY"); break;
            case Response::EmptyObject: text(" EMPTY OBJECT"); break;
            case Response::Unspecified: break;
            }
          };
          respond(syntax.onError, " ON ERROR", count + emptyDefault);
          respond(syntax.onEmpty, " ON EMPTY", count);
          if (syntax.quotes == Quotes::Keep) text(" KEEP QUOTES");
          if (syntax.quotes == Quotes::Omit) text(" OMIT QUOTES");
          switch (syntax.wrapper) {
          case Wrapper::Default: break;
          case Wrapper::Without: text(" WITHOUT WRAPPER"); break;
          case Wrapper::Conditional: text(" WITH CONDITIONAL WRAPPER"); break;
          case Wrapper::Unconditional: text(" WITH UNCONDITIONAL WRAPPER"); break;
          }
          if (e.castType) {
            if (syntax.outputFormat != Format::Default) text(format(syntax.outputFormat));
            work.push_back({0, {}, 0, action.id});
            text(" RETURNING ");
          }
          for (std::size_t i = syntax.passing.size(); i > 0; --i) {
            const auto &argument = syntax.passing[i - 1];
            text(" AS " + quotedIdentifier(argument.name));
            if (argument.format != Format::Default) text(format(argument.format));
            child(e.operands[i + 1]);
            text(i == 1 ? " PASSING " : ", ");
          }
          child(e.operands[1]);
          text(", ");
          if (syntax.inputFormat != Format::Default) text(format(syntax.inputFormat));
          child(e.operands[0]);
          break;
        }
        if (e.sqlServerOrEmpty().fullText) {
          using Target = SqlServerFullTextTarget;
          const auto function = asciiUpper(e.name.front());
          const auto &syntax = *e.sqlServerOrEmpty().fullText;
          const bool property = syntax.target == Target::Property;
          if (!mssql() || program.sourceDialect != dialect || columns || e.name.size() != 1 ||
              (function != "CONTAINS" && function != "FREETEXT") || e.distinct || e.extraOrEmpty().withinGroup ||
              e.operands.size() < 2 || e.operands.size() > 3 || property != syntax.property.has_value())
            fail("full-text predicate requires its native SQL Server syntax");
          const auto &target = expression(q, e.operands[0]);
          const auto &search = expression(q, e.operands[1]);
          const auto variable = [](const ModelExpression &argument) {
            return (argument.kind == ExprKind::Parameter || argument.kind == ExprKind::Variable) &&
                   argument.value.size() > 1 && argument.value.front() == '@';
          };
          if (search.kind != ExprKind::String && !variable(search))
            fail("invalid full-text search argument", DiagnosticCode::InvalidQueryShape);
          if ((syntax.target == Target::AllColumns && target.kind != ExprKind::Star) ||
              (syntax.target == Target::Columns && (target.kind != ExprKind::Row || target.operands.empty())) ||
              ((syntax.target == Target::Column || property) && target.kind != ExprKind::Name) ||
              (property && target.name.size() != 1))
            fail("invalid full-text column selection", DiagnosticCode::InvalidQueryShape);
          put(function + "(");
          text(")");
          if (e.operands.size() == 3) {
            const auto &language = expression(q, e.operands[2]);
            if (language.kind != ExprKind::String && !variable(language) &&
                language.kind != ExprKind::BinaryLiteral &&
                (language.kind != ExprKind::Number ||
                 language.value.find_first_not_of("0123456789") != std::string::npos))
              fail("invalid full-text LANGUAGE argument", DiagnosticCode::InvalidQueryShape);
            child(e.operands[2]);
            text(", LANGUAGE ");
          }
          child(e.operands[1]);
          if (property) {
            put("PROPERTY(");
            name(target.name);
            put(", ");
            literal(syntax.property->name, syntax.property->unicodeString);
            put("), ");
          } else {
            text(", ");
            child(e.operands[0]);
          }
          break;
        }
        if (e.duckDbOrEmpty().columns)
          fail("DuckDB COLUMNS needs native column expansion; no equivalent target SQL is guaranteed");
        if ((program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::MariaDb)) &&
            e.name.size() == 1 && !e.routineResolved && (e.nameQuoted.empty() || !e.nameQuoted.front())) {
          const auto spelling = asciiUpper(e.name.front());
          const auto *json = mySqlJsonFunction(program.sourceProfile(), spelling);
          if ((json || mySqlJsonAggregate(program.sourceProfile(), spelling)) &&
              (program.sourceDialect != dialect || targetExtension != SqlExtension::None))
            fail("JSON calls require the original document and path semantics");
          if (json && (e.operands.size() < json->minimum || e.operands.size() > json->maximum ||
                       json->incompletePair(e.operands.size()) || e.distinct || e.extraOrEmpty().window || e.extraOrEmpty().withinGroup ||
                       e.extraOrEmpty().aggregateInputOrder || e.mysqlOrEmpty().groupConcat))
            fail("invalid native JSON scalar call", DiagnosticCode::InvalidQueryShape);
        }
        if (dialectPrinterTraits(program.sourceProfile()).isExactSqlServerProfile && e.name.size() == 1 &&
            !e.routineResolved && (e.nameQuoted.empty() || !e.nameQuoted.front())) {
          if (const auto *json = sqlServerJsonScalar(asciiUpper(e.name.front()))) {
            if (!mssql() || targetExtension != SqlExtension::None)
              fail("SQL Server JSON scalar functions require native path and error semantics");
            if (e.operands.size() < json->minimum || e.operands.size() > json->maximum ||
                e.distinct || e.extraOrEmpty().window || e.extraOrEmpty().withinGroup || e.extraOrEmpty().aggregateInputOrder ||
                (e.sqlServerOrEmpty().jsonClause && !e.sqlServerOrEmpty().jsonClause->appliesTo(json->name)) ||
                (bool(e.castType) != (e.sqlServerOrEmpty().jsonClause &&
                     e.sqlServerOrEmpty().jsonClause->kind == SqlServerJsonClause::Kind::Returning)))
              fail("invalid SQL Server JSON scalar call", DiagnosticCode::InvalidQueryShape);
            put(std::string(json->name) + "(");
            text(")");
            if (e.sqlServerOrEmpty().jsonClause) {
              if (e.castType) {
                const auto problem = sqlServerJsonReturnTypeError(*e.castType);
                if (!problem.empty()) fail(problem, DiagnosticCode::InvalidQueryShape);
                work.push_back({0, {}, 0, action.id});
                text(" RETURNING ");
              } else {
                const auto separator = e.sqlServerOrEmpty().jsonClause->requiresJsonInput() ? " " : ", ";
                text(std::string(separator) + e.sqlServerOrEmpty().jsonClause->keyword());
              }
            }
            for (auto i = e.operands.size(); i > 0; --i) {
              child(e.operands[i - 1]);
              if (i > 1) text(", ");
            }
            break;
          }
        }
        if (e.sqlServerOrEmpty().jsonClause)
          fail("SQL Server JSON clause lost its native function", DiagnosticCode::InvalidQueryShape);
        if (e.extraOrEmpty().jsonConstructor) {
          const auto function = asciiUpper(e.name.back());
          const auto &syntax = *e.extraOrEmpty().jsonConstructor;
          const auto form = sqlServerJsonSyntax(function);
          const bool object = form && form->object;
          const auto count = e.argumentCount();
          if (!mssql() || e.name.size() != 1 || (!e.nameQuoted.empty() && e.nameQuoted[0]) ||
              !form || syntax.aggregate != (form->feature == SqlFeature::SqlServerJsonAggregate) ||
              e.distinct || e.extraOrEmpty().withinGroup || (object && count % 2) ||
              (syntax.aggregate && count != (object ? 2u : 1u)) ||
              (syntax.ordering && (object || !syntax.aggregate || !count || syntax.ordering->empty())))
            fail("invalid SQL Server JSON argument or ordering shape", DiagnosticCode::InvalidQueryShape);
          if (syntax.returningJson && !count && syntax.nullPolicy == JsonNullPolicy::Default)
            fail("empty JSON constructor with RETURNING requires an explicit null policy");
          std::string suffix;
          switch (syntax.nullPolicy) {
          case JsonNullPolicy::Default: break;
          case JsonNullPolicy::NullOnNull: suffix = "NULL ON NULL"; break;
          case JsonNullPolicy::AbsentOnNull: suffix = "ABSENT ON NULL"; break;
          default: fail("invalid JSON constructor null policy", DiagnosticCode::InvalidQueryShape);
          }
          if (syntax.returningJson) {
            if (!suffix.empty()) suffix += " ";
            suffix += "RETURNING JSON";
          }
          put(function + "(");
          text(suffix + ")");
          if (!suffix.empty() && count) text(" ");
          if (syntax.ordering) {
            for (auto index = syntax.ordering->size(); index > 0; --index) {
              const auto &key = syntax.ordering->at(index - 1);
              if (!key.nulls.empty()) fail("SQL Server JSON array ordering has no NULLS FIRST/LAST clause");
              if (key.descending) text(" DESC");
              else if (key.explicitAscending) text(" ASC");
              child(e.operands[count + index - 1]);
              if (index > 1) text(", ");
            }
            text(" ORDER BY ");
          }
          for (std::size_t i = count; i > 0; --i) {
            if (expression(q, e.operands[i - 1]).kind == ExprKind::Star)
              fail("JSON expressions cannot emit wildcard arguments", DiagnosticCode::InvalidQueryShape);
            child(e.operands[i - 1]);
            if (i > 1) text(object && i % 2 == 0 ? ": " : ", ");
          }
          break;
        }
        if (e.value == "KEYWORD") {
          static constexpr std::array<std::string_view, 17> keywords{{"CURRENT_CATALOG","CURRENT_DATE","CURRENT_PATH","CURRENT_ROLE","CURRENT_SCHEMA","CURRENT_TIME","CURRENT_TIMESTAMP","CURRENT_USER","DBTIMEZONE","LOCALTIME","LOCALTIMESTAMP","SESSIONTIMEZONE","SESSION_USER","SYSDATE","SYSTEM_USER","SYSTIMESTAMP","USER"}};
          static_assert(quesail::sql::compiler::isSortedWords(keywords));
          auto keyword = e.name[0];
          for (auto &ch : keyword)
            if (ch >= 'a' && ch <= 'z')
              ch -= 32;
          if (dialectPrinterTraits(program.sourceDialect).isFirebirdEngine && keyword == "RDB$ERROR") {
            if (!firebird() || !q.context.firebirdPsql || e.name.size() != 2 ||
                !firebirdErrorField(e.name.back()) || !e.operands.empty())
              fail("RDB$ERROR requires a valid Firebird PSQL context field");
            put("RDB$ERROR(" + e.name.back() + ")");
            break;
          }
          if (dialectPrinterTraits(program.sourceDialect).isFirebirdEngine)
            if (const auto *value = firebirdContextVariable(keyword)) {
              if (e.name.size() != 1 || !e.operands.empty() || (value->psqlOnly && !q.context.firebirdPsql) ||
                  (value->relationTriggerOnly && !q.context.firebirdDmlTrigger) ||
                  (!firebird() && keyword != "CURRENT_DATE"))
                fail("Firebird context variable requires its native session or procedural semantics");
              if (firebird()) {
                put(keyword);
                break;
              }
            }
          if (e.name.size() != 1 || !e.operands.empty() ||
              !quesail::sql::compiler::containsSortedWord(keywords, keyword))
            fail("invalid SQL value keyword",
                 DiagnosticCode::InvalidQueryShape);
          const bool namespaceKeyword = keyword == "CURRENT_CATALOG" || keyword == "CURRENT_SCHEMA";
          if ((program.sourceDialect == referenceEngineDialect(CoreReferenceEngine::Trino) && (namespaceKeyword || keyword == "CURRENT_PATH")) ||
              (trino() && namespaceKeyword)) {
            if (!trino() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Trino))
              fail("Trino session namespace values require their native SQL representation");
            if (namespaceKeyword && !hasFeatureGrammar({dialect, targetExtension}, SqlFeature::TrinoCurrentNamespace))
              fail("current catalog and schema values require Trino 357 or newer", DiagnosticCode::UnsupportedVersion);
          } else if (keyword == "CURRENT_SCHEMA" && dialectPrinterTraits(program.sourceDialect).isMonetDbEngine) {
            if (!dialectPrinterTraits(dialect).isMonetDbEngine)
              fail("MonetDB CURRENT_SCHEMA requires its native session semantics");
          } else if (!pg() && (namespaceKeyword || keyword == "CURRENT_ROLE" || (keyword == "USER" && !mssql())))
            fail("PostgreSQL session value keyword requires an explicit target mapping");
          if ((keyword == "SESSIONTIMEZONE" || keyword == "DBTIMEZONE") && !oracle())
            fail("Oracle time-zone value keyword requires an explicit target mapping");
          put(keyword);
          break;
        }
        for (std::size_t i = 0; i < e.name.size(); ++i) {
          if (i)
            put(".");
          if (i < e.nameQuoted.size() && e.nameQuoted[i])
            identifier(e.name[i]);
          else {
            for (unsigned char ch : e.name[i])
              if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                    (ch >= '0' && ch <= '9') || ch == '_' || ch == '$' ||
                    ch >= 128))
                fail("invalid unquoted function identifier",
                     DiagnosticCode::InvalidQueryShape);
            put(e.name[i]);
          }
        }
        if (e.mysqlOrEmpty().groupConcat) {
          const auto &aggregate = *e.mysqlOrEmpty().groupConcat;
          const auto separator = aggregate.arguments + aggregate.ordering.size();
          const auto limit = separator + std::size_t(aggregate.separator == GroupConcatSeparator::Text);
          const auto limitArguments = aggregate.limitOperandCount();
          if (!mysql() || program.sourceDialect != dialect || e.name.size() != 1 ||
              asciiUpper(e.name.front()) != (aggregate.jsonArray ? "JSON_ARRAYAGG" : "GROUP_CONCAT") ||
              (aggregate.jsonArray && (dialect != referenceEngineDialect(CoreReferenceEngine::MariaDb) || aggregate.arguments != 1 ||
                                       aggregate.separator != GroupConcatSeparator::Default)) ||
              !aggregate.arguments || e.operands.size() != limit + limitArguments ||
              (limitArguments && dialect != referenceEngineDialect(CoreReferenceEngine::MariaDb)))
            fail(aggregate.jsonArray ? "invalid or non-native JSON_ARRAYAGG shape"
                                     : "invalid or non-native GROUP_CONCAT shape", DiagnosticCode::InvalidQueryShape);
          put(e.distinct ? "(DISTINCT " : "(");
          text(")");
          if (limitArguments == 2) {
            child(e.operands[limit + 1]);
            text(aggregate.limit == GroupConcatLimit::CountOffset ? " OFFSET " : ", ");
          }
          if (limitArguments) {
            child(e.operands[limit]);
            text(" LIMIT ");
          }
          if (aggregate.separator == GroupConcatSeparator::Text) {
            if (expression(q, e.operands[separator]).kind != ExprKind::String)
              fail("GROUP_CONCAT separator must be a string literal", DiagnosticCode::InvalidQueryShape);
            child(e.operands[separator]);
            text(" SEPARATOR ");
          } else if (aggregate.separator == GroupConcatSeparator::Hexadecimal) {
            const auto &hex = aggregate.hexSeparator;
            if ((dialect != referenceEngineDialect(CoreReferenceEngine::MySql) && dialect != referenceEngineDialect(CoreReferenceEngine::MariaDb)) || hex.size() % 2 ||
                hex.find_first_not_of("0123456789ABCDEFabcdef") != std::string::npos)
              fail("invalid hexadecimal GROUP_CONCAT separator", DiagnosticCode::InvalidQueryShape);
            text(" SEPARATOR X'" + hex + "'");
          }
          for (std::size_t i = aggregate.ordering.size(); i > 0; --i) {
            const auto &order = aggregate.ordering[i - 1];
            if (order.descending) text(" DESC");
            else if (order.explicitAscending) text(" ASC");
            if (order.parenthesizedLiteral) text(")");
            child(e.operands[aggregate.arguments + i - 1]);
            if (order.parenthesizedLiteral) text("(");
            if (i > 1) text(", ");
          }
          if (!aggregate.ordering.empty()) text(" ORDER BY ");
          for (std::size_t i = aggregate.arguments; i > 0; --i) {
            child(e.operands[i - 1]);
            if (i > 1) text(", ");
          }
          break;
        }
        if (e.oracleOrEmpty().listAgg) {
          const auto &list = *e.oracleOrEmpty().listAgg;
          const auto keys = list.arguments + std::size_t(list.indicator);
          if (!oracle() || program.sourceDialect != referenceEngineDialect(CoreReferenceEngine::Oracle) || e.name.size() != 1 ||
              asciiUpper(e.name.front()) != "LISTAGG" || list.arguments < 1 || list.arguments > 2 ||
              e.operands.size() != keys + list.ordering.size() ||
              (list.overflow != ListAggOverflow::Truncate &&
               (list.indicator || list.count != ListAggOverflowCount::Default)))
            fail("invalid or non-native Oracle LISTAGG shape", DiagnosticCode::InvalidQueryShape);
          put(e.distinct ? "(DISTINCT " : "(");
          text(")");
          for (std::size_t i = list.ordering.size(); i > 0; --i) {
            const auto &order = list.ordering[i - 1];
            std::string suffix = order.descending ? " DESC" : order.explicitAscending ? " ASC" : "";
            if (!order.nulls.empty()) {
              if (order.nulls != "FIRST" && order.nulls != "LAST")
                fail("invalid LISTAGG null ordering", DiagnosticCode::InvalidQueryShape);
              suffix += " NULLS " + order.nulls;
            }
            text(std::move(suffix));
            child(e.operands[keys + i - 1]);
            if (i > 1) text(", ");
          }
          if (!list.ordering.empty()) text(") WITHIN GROUP (ORDER BY ");
          if (list.overflow == ListAggOverflow::Error) text(" ON OVERFLOW ERROR");
          if (list.overflow == ListAggOverflow::Truncate) {
            if (list.count == ListAggOverflowCount::WithCount) text(" WITH COUNT");
            if (list.count == ListAggOverflowCount::WithoutCount) text(" WITHOUT COUNT");
            if (list.indicator) { child(e.operands[list.arguments]); text(" "); }
            text(" ON OVERFLOW TRUNCATE");
          }
          for (std::size_t i = list.arguments; i > 0; --i) {
            child(e.operands[i - 1]);
            if (i > 1) text(", ");
          }
          break;
        }
        if (e.extraOrEmpty().aggregateInputOrder) {
          const auto &aggregate = *e.extraOrEmpty().aggregateInputOrder;
          const bool withinGroup = aggregate.placement == AggregateOrderPlacement::WithinGroup;
          if (program.sourceDialect != dialect || (withinGroup ? !mssql() : !pg()))
            fail("aggregate ORDER BY requires its native input ordering semantics");
          const auto count = aggregate.arguments;
          if (withinGroup && (e.name.size() != 1 || asciiUpper(e.name.front()) != "STRING_AGG" ||
                              count != 2 || e.distinct))
            fail("invalid ordered SQL Server STRING_AGG shape", DiagnosticCode::InvalidQueryShape);
          if (!count || count > e.operands.size() || aggregate.ordering.empty() ||
              aggregate.ordering.size() != e.operands.size() - count || e.extraOrEmpty().withinGroup)
            fail("invalid aggregate ORDER BY shape", DiagnosticCode::InvalidQueryShape);
          put(e.distinct ? "(DISTINCT " : "(");
          text(")");
          for (std::size_t i = aggregate.ordering.size(); i > 0; --i) {
            const auto &order = aggregate.ordering[i - 1];
            std::string direction = order.descending ? " DESC" : order.explicitAscending ? " ASC" : "";
            if (!order.nulls.empty()) {
              if (withinGroup || (order.nulls != "FIRST" && order.nulls != "LAST"))
                fail("invalid aggregate NULL ordering", DiagnosticCode::InvalidQueryShape);
              direction += " NULLS " + order.nulls;
            }
            if (!direction.empty()) text(std::move(direction));
            child(e.operands[count + i - 1]);
            if (i > 1) text(", ");
          }
          text(withinGroup ? ") WITHIN GROUP (ORDER BY " : " ORDER BY ");
          for (std::size_t i = count; i > 0; --i) {
            child(e.operands[i - 1]);
            if (i > 1) text(", ");
          }
          break;
        }
        if (e.extraOrEmpty().withinGroup) {
          const auto op=builtinOperator(dialect,e.name,e.nameQuoted,e.operands.size());
          const bool sqlServer = mssql() && program.sourceDialect == dialect && op &&
              (sqlServerApproxPercentile(op->name) || sqlServerExactPercentile(op->name));
          if (!pg() && !sqlServer) fail("target cannot preserve this ordered-set aggregate");
          if (e.distinct || !op || !op->requiresWithinGroup || e.operands.size()!=op->minArguments)
            fail("invalid ordered-set arguments",DiagnosticCode::InvalidQueryShape);
          const auto &order=*e.extraOrEmpty().withinGroup;
          if (!order.nulls.empty() && (sqlServer || (order.nulls!="FIRST" && order.nulls!="LAST")))
            fail("invalid ordered-set NULL ordering",DiagnosticCode::InvalidQueryShape);
          put("(");
          std::string suffix=order.descending?" DESC":"";
          if (!order.nulls.empty()) suffix+=" NULLS "+order.nulls;
          text(suffix+")");
          child(e.operands.back());
          text(") WITHIN GROUP (ORDER BY ");
          if (e.operands.size()==2) child(e.operands.front());
          break;
        }
        if (mysql() && e.name.size()==1 && (e.nameQuoted.empty() || !e.nameQuoted[0]) &&
            e.distinct && !builtinAcceptsDistinct(dialect,e.name[0]))
          fail("target aggregate does not accept DISTINCT");
        put("(");
        if (e.distinct)
          put("DISTINCT ");
        text(")");
        operands(e);
        break;
      }
      case ExprKind::Collate: {
        if (program.sourceDialect != dialect || (!pg() && !sqlite() && !mysql() && !mssql()))
          fail("COLLATE requires the source dialect and collation rules");
        if (e.operands.size() != 1)
          fail("invalid COLLATE expression", DiagnosticCode::InvalidQueryShape);
        put("(");
        text(" COLLATE " + collationName(e.name) + ")");
        child(e.operands.front());
        break;
      }
      case ExprKind::AtTimeZone: {
        const bool local = e.value == "AT LOCAL";
        const auto feature = e.castType ? SqlFeature::MySqlUtcCast : local ? SqlFeature::AtLocalTimeZone : SqlFeature::AtTimeZone;
        if (program.sourceDialect != dialect || program.sourceExtension != targetExtension ||
            !hasFeatureGrammar({dialect, targetExtension}, feature))
          fail("time zone conversion requires the source dialect and session semantics");
        if (e.castType) {
          const bool interval = e.value == "AT TIME ZONE INTERVAL";
          if (e.operands.size() != 2 || (!interval && e.value != "AT TIME ZONE") ||
              e.castType->name.size() != 1 || asciiUpper(e.castType->name.front()) != "DATETIME" ||
              (!e.castType->nameQuoted.empty() && e.castType->nameQuoted.front()) ||
              e.castType->arrayDimensions || !e.castType->modifiers.empty())
            fail("invalid MySQL UTC CAST shape", DiagnosticCode::InvalidQueryShape);
          const auto &zone = expression(q, e.operands.back());
          if (zone.kind != ExprKind::String || (zone.value != "+00:00" && (interval || zone.value != "UTC")))
            fail("invalid MySQL UTC CAST zone", DiagnosticCode::InvalidQueryShape);
          put("CAST(");
          text(")");
          work.push_back({0, {}, 0, action.id});
          text(" AS ");
          child(e.operands.back());
          text(interval ? " AT TIME ZONE INTERVAL " : " AT TIME ZONE ");
          child(e.operands.front());
          break;
        }
        if (e.operands.size() != (local ? 1u : 2u) || (!local && e.value != "AT TIME ZONE"))
          fail("invalid time zone conversion shape", DiagnosticCode::InvalidQueryShape);
        put("(");
        text(")");
        if (!local) child(e.operands.back());
        text(local ? " AT LOCAL" : " AT TIME ZONE ");
        child(e.operands.front());
        break;
      }
      case ExprKind::TypeAnnotation:
        if (dialect != referenceEngineDialect(CoreReferenceEngine::Postgres) || targetExtension != SqlExtension::CockroachDb ||
            program.sourceProfile() != referenceEngineProfile(CoreReferenceEngine::Postgres, SqlExtension::CockroachDb) ||
            !e.castType || e.operands.size() != 1 || e.distinct || e.extraOrEmpty().window)
          fail("CockroachDB 类型标注需要一个表达式和目标类型", DiagnosticCode::InvalidQueryShape);
        put("ANNOTATE_TYPE(");
        text(")");
        work.push_back({0, {}, 0, action.id});
        text(", ");
        child(e.operands.front());
        break;
      case ExprKind::Cast:
        if (e.operands.size() != 1)
          fail("invalid cast", DiagnosticCode::InvalidQueryShape);
        put("CAST(");
        text(")");
        work.push_back({0, {}, 0, action.id});
        text(" AS ");
        child(e.operands[0]);
        break;
      case ExprKind::Convert: {
        if (e.value == "CONVERT USING" || e.value == "CAST CHARACTER SET") {
          if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect || !e.castType ||
              e.name.size() != 1 || mySqlLiteralCharacterSet("_" + e.name.front()).empty() ||
              e.operands.size() != 1 || e.distinct || e.extraOrEmpty().window ||
              expression(q, e.operands.front()).kind == ExprKind::Star)
            fail("invalid MySQL character conversion", DiagnosticCode::InvalidQueryShape);
          const bool usingCharset = e.value == "CONVERT USING";
          const bool binary = usingCharset && asciiUpper(e.name.front()) == "BINARY";
          if (e.castType->name.size() != 1 || asciiUpper(e.castType->name.front()) != (binary ? "BINARY" : "CHAR") ||
              e.castType->arrayDimensions || !e.castType->modifiers.empty() ||
              (usingCharset && !e.castType->arguments.empty()))
            fail("invalid MySQL conversion target", DiagnosticCode::InvalidQueryShape);
          put(usingCharset ? "CONVERT(" : "CAST(");
          text((usingCharset ? " USING " : " CHARACTER SET ") + e.name.front() + ")");
          if (!usingCharset) {
            work.push_back({0, {}, 0, action.id});
            text(" AS ");
          }
          child(e.operands.front());
          break;
        }
        if (e.value == "TRY_CAST" && isDorisGrammar(program.sourceExtension)) {
          if (dialect != referenceEngineDialect(CoreReferenceEngine::MySql) || program.sourceDialect != dialect ||
              program.sourceExtension != targetExtension || !e.castType ||
              e.operands.size() != 1 || e.distinct || e.extraOrEmpty().window ||
              expression(q, e.operands.front()).kind == ExprKind::Star)
            fail("Doris TRY_CAST 需要同一方言和一个标量表达式", DiagnosticCode::InvalidQueryShape);
          const auto &target = *e.castType;
          if (!target.structured && (target.name.size() != 1 ||
              (!target.nameQuoted.empty() && target.nameQuoted.front()) ||
              !detail::dorisSignatureType(asciiUpper(target.name.front()))))
            fail("暂不支持此 Doris TRY_CAST 目标类型");
          put("TRY_CAST(");
          text(")");
          work.push_back({0, {}, 0, action.id});
          text(" AS ");
          child(e.operands.front());
          break;
        }
        const bool cast=e.value=="TRY_CAST";
        if (!mssql() || !e.castType || (e.value!="CONVERT" && e.value!="TRY_CONVERT" && !cast) ||
            e.operands.empty() || e.operands.size()>(cast?1u:2u) || e.distinct || e.extraOrEmpty().window)
          fail("invalid SQL Server conversion shape or target",DiagnosticCode::InvalidQueryShape);
        for (const auto id:e.operands)
          if (expression(q,id).kind==ExprKind::Star)
            fail("SQL Server conversion cannot emit wildcard arguments",DiagnosticCode::InvalidQueryShape);
        put(e.value+"(");
        text(")");
        if (cast) {
          work.push_back({0,{},0,action.id});
          text(" AS ");
          child(e.operands.front());
        } else {
          if (e.operands.size()==2) {
            child(e.operands.back());
            text(", ");
          }
          child(e.operands.front());
          text(", ");
          work.push_back({0,{},0,action.id});
        }
        break;
      }
      case ExprKind::HsqlDbPeriodPredicate:
        fail("HyperSQL temporal predicates require the original statement");
      case ExprKind::HsqlDbRowOverlaps:
        if (!pg() || e.operands.size() != 4)
          fail("OVERLAPS predicate requires PostgreSQL target with four operands");
        put("(("); text("))"); child(e.operands[3]); text(", "); child(e.operands[2]);
        text(") OVERLAPS ("); child(e.operands[1]); text(", "); child(e.operands[0]);
        break;
      case ExprKind::Between:
        if (e.operands.size() != 3 || (e.value != "BETWEEN" && e.value != "NOT BETWEEN" &&
             (!pg() || (e.value != "BETWEEN SYMMETRIC" && e.value != "NOT BETWEEN SYMMETRIC"))))
          fail("invalid BETWEEN", DiagnosticCode::InvalidQueryShape);
        put("("); text(")"); child(e.operands[2]); text(" AND "); child(e.operands[1]);
        text(" " + e.value + " "); child(e.operands[0]);
        break;
      case ExprKind::IsNull:
        if (e.operands.size() != 1 || (e.value != "IS NULL" && e.value != "IS NOT NULL"))
          fail("invalid IS NULL", DiagnosticCode::InvalidQueryShape);
        put("("); text(" " + e.value + ")"); child(e.operands[0]);
        break;
      case ExprKind::PostgresJsonPredicate: {
        if (!pg() || program.sourceDialect != dialect || !e.postgresOrEmpty().jsonPredicate || e.operands.size() != 1)
          fail("IS JSON requires the native PostgreSQL JSON predicate semantics");
        const auto &predicate = *e.postgresOrEmpty().jsonPredicate;
        std::string suffix = predicate.negated ? " IS NOT JSON" : " IS JSON";
        const auto kind = postgresJsonPredicateKindName(predicate.kind);
        if (!kind.empty()) suffix += " " + std::string(kind);
        if (predicate.keys == PostgresJsonKeys::WithUnique) suffix += " WITH UNIQUE KEYS";
        else if (predicate.keys == PostgresJsonKeys::WithoutUnique) suffix += " WITHOUT UNIQUE KEYS";
        put("(");
        text(suffix + ")");
        child(e.operands.front());
        break;
      }
      case ExprKind::TruthTest:
        if ((dialectPrinterTraits(program.sourceDialect).isHsqlDbEngine || dialectPrinterTraits(dialect).isHsqlDbEngine) &&
            program.sourceDialect != dialect)
          fail("HyperSQL truth tests have distinct null and type semantics");
        if ((!pg() && !mysql() && !h2() && !dialectPrinterTraits(dialect).isHsqlDbEngine) || e.operands.size() != 1 ||
            (e.value != "IS TRUE" && e.value != "IS FALSE" && e.value != "IS UNKNOWN" &&
             e.value != "IS NOT TRUE" && e.value != "IS NOT FALSE" && e.value != "IS NOT UNKNOWN"))
          fail("invalid truth test for target dialect", DiagnosticCode::InvalidQueryShape);
        put("(");
        text(" " + e.value + ")");
        child(e.operands[0]);
        break;
      case ExprKind::In:
        if (e.operands.empty() || (e.value != "IN" && e.value != "NOT IN"))
          fail("invalid IN", DiagnosticCode::InvalidQueryShape);
        put("(");
        text("))");
        if (e.query)
          work.push_back({0, {}, e.query});
        else {
          if (e.operands.size() < 2 && !sqlite())
            fail("empty IN list", DiagnosticCode::InvalidQueryShape);
          for (std::size_t i = e.operands.size(); i > 1; --i) {
            child(e.operands[i - 1]);
            if (i > 2)
              text(", ");
          }
        }
        text(" " + e.value + " (");
        child(e.operands[0]);
        break;
      case ExprKind::Exists:
      case ExprKind::Subquery:
      case ExprKind::OracleIteratorQuery:
        if (e.kind == ExprKind::Exists)
          put("EXISTS ");
        put("(");
        expressionQuery(e.query);
        put(")");
        break;
      case ExprKind::OracleIteratorDynamicQuery:
        if (e.operands.empty()) fail("missing Oracle iterator SQL text", DiagnosticCode::InvalidQueryShape);
        put("(EXECUTE IMMEDIATE ");
        text(")");
        for (std::size_t i = e.operands.size(); i > 1; --i) {
          child(e.operands[i - 1]);
          text(i == 2 ? " USING IN " : ", IN ");
        }
        child(e.operands.front());
        break;
      case ExprKind::OracleIteratorCursor:
        if (!e.oracleOrEmpty().iteratorCursor) fail("unbound Oracle iterator cursor", DiagnosticCode::InvalidQueryShape);
        if (e.oracleOrEmpty().iteratorCursor->variable) {
          if (e.operands.size() != 1) fail("invalid Oracle REF CURSOR iterator", DiagnosticCode::InvalidQueryShape);
          child(e.operands.front());
        } else {
          name(e.name);
          if (!e.operands.empty()) {
            put("(");
            text(")");
            operands(e);
          }
        }
        break;
      case ExprKind::Quantified: {
        if (sqlite() || (e.query?e.operands.size()!=1:!pg() || e.operands.size()!=2))
          fail("unsupported quantified comparison");
        const auto space = e.value.find(' ');
        if (space == std::string::npos ||
            !operatorAllowed(e.value.substr(0, space)))
          fail("invalid quantified comparison",
               DiagnosticCode::InvalidQueryShape);
        const auto quantifier = e.value.substr(space + 1);
        if (quantifier != "ANY" && quantifier != "ALL" && quantifier != "SOME")
          fail("invalid quantifier");
        put("(");
        text("))");
        if (e.query) work.push_back({0, {}, e.query});
        else child(e.operands[1]);
        text(" " + e.value + " (");
        child(e.operands[0]);
        break;
      }
      case ExprKind::ClickHouseMap:
        if (program.sourceExtension != SqlExtension::ClickHouse || targetExtension != SqlExtension::ClickHouse ||
            e.operands.size() % 2)
          fail("ClickHouse map construction requires native key/value pairs");
        put("map(");
        text(")");
        operands(e);
        break;
      case ExprKind::ClickHouseMapFromArrays:
        if (program.sourceExtension != SqlExtension::ClickHouse || targetExtension != SqlExtension::ClickHouse ||
            e.operands.size() != 2 || (e.value != "mapFromArrays" && e.value != "MAP_FROM_ARRAYS"))
          fail("ClickHouse map construction requires two native collections");
        put(e.value);
        put("(");
        text(")");
        operands(e);
        break;
      case ExprKind::ClickHouseArrayElementOrNull:
      case ExprKind::ClickHouseMapProjection: {
        const bool projection = e.kind == ExprKind::ClickHouseMapProjection;
        if (program.sourceExtension != SqlExtension::ClickHouse || targetExtension != SqlExtension::ClickHouse ||
            (projection ? (e.operands.size() != 1 || (e.value != "mapKeys" && e.value != "mapValues"))
                        : e.operands.size() != 2))
          fail("ClickHouse collection operation requires native semantics");
        put(projection ? e.value : "arrayElementOrNull");
        put("(");
        text(")");
        operands(e);
        break;
      }
      case ExprKind::ClickHouseTupleElement:
        if (program.sourceExtension != SqlExtension::ClickHouse || targetExtension != SqlExtension::ClickHouse ||
            e.operands.size() < 2 || e.operands.size() > 3)
          fail("ClickHouse tuple field selection requires native semantics");
        put("tupleElement(");
        text(")");
        operands(e);
        break;
      case ExprKind::Error:
        fail("recovered syntax error expression cannot be emitted as valid SQL");
        break;
      case ExprKind::Row:
        if (e.value == "tuple") {
          if (targetExtension != SqlExtension::ClickHouse || program.sourceExtension != SqlExtension::ClickHouse)
            fail("ClickHouse tuple construction requires a native tuple type");
          put("tuple");
        }
        if (e.value=="ROW") {
          const bool nativeRow = (dialect == referenceEngineDialect(CoreReferenceEngine::H2) || dialect == referenceEngineDialect(CoreReferenceEngine::MariaDb) || trino()) &&
                                 program.sourceDialect == dialect;
          if (!pg() && !nativeRow)
            fail("explicit row constructor requires compatible target row semantics");
          put("ROW");
        }
        put("(");
        text(")");
        operands(e);
        break;
      case ExprKind::TrinoRowField:
        if (!trino() || program.sourceDialect != dialect || e.name.size() != 1 || e.operands.size() != 1)
          fail("Trino ROW field access requires native semantics");
        put("(");
        text(")." + quotedIdentifier(e.name.front()));
        child(e.operands.front());
        break;
      case ExprKind::PostgresCompositeField:
      case ExprKind::PostgresCompositeWildcard: {
        const bool wildcard = e.kind == ExprKind::PostgresCompositeWildcard;
        if (!hasFeatureGrammar({dialect, targetExtension}, SqlFeature::PostgresCompositeFields) ||
            program.sourceDialect != dialect || program.sourceExtension != targetExtension ||
            e.name.size() != (wildcard ? 0 : 1) || e.operands.size() != 1)
          fail("composite field selection requires a source-compatible target");
        put("(");
        text(wildcard ? ").*" : ")." + quotedIdentifier(e.name.front()));
        child(e.operands.front());
        break;
      }
      case ExprKind::CubridCollection:
        if (!dialectPrinterTraits(dialect).isCubridEngine || program.sourceDialect != dialect)
          fail("CUBRID collection constructors require native emission");
        if (e.value != "" && e.value != "SET" && e.value != "MULTISET" &&
            e.value != "LIST" && e.value != "SEQUENCE")
          fail("invalid CUBRID collection kind", DiagnosticCode::InvalidQueryShape);
        put(e.value);
        if (e.query) {
          put("(");
          expressionQuery(e.query);
          put(")");
        } else {
          put("{");
          text("}");
          operands(e);
        }
        break;
      case ExprKind::CubridCollectionPredicate:
        if (!dialectPrinterTraits(dialect).isCubridEngine || program.sourceDialect != dialect)
          fail("CUBRID collection predicates require native emission");
        if (e.operands.size() != 2)
          fail("invalid CUBRID collection predicate", DiagnosticCode::InvalidQueryShape);
        put("(");
        text(")");
        child(e.operands.back());
        text(" " + e.value + " ");
        child(e.operands.front());
        break;
      case ExprKind::CrateObject:
        if (targetExtension != SqlExtension::CrateDb || program.sourceExtension != targetExtension)
          fail("CrateDB object literals require native emission");
        if (e.name.size() != e.operands.size())
          fail("invalid CrateDB object literal", DiagnosticCode::InvalidQueryShape);
        put("{");
        text("}");
        for (std::size_t index = e.name.size(); index > 0; --index) {
          child(e.operands[index - 1]);
          text(" = ");
          text(quotedIdentifier(e.name[index - 1]));
          if (index > 1) text(", ");
        }
        break;
      case ExprKind::ArrayConstructor:
        if (isDorisGrammar(program.sourceExtension)) {
          if (!mysql() || program.sourceExtension != targetExtension || e.query || e.value != "[]")
            fail("Doris 数组字面量需要保留原方言和方括号语法");
          put("[");
          text("]");
          operands(e);
          break;
        }
        if (program.sourceExtension == SqlExtension::ClickHouse) {
          if (targetExtension != SqlExtension::ClickHouse || e.query || (e.value != "[]" && e.value != "array"))
            fail("ClickHouse array construction requires a native array type");
          put(e.value == "array" ? "array(" : "[");
          text(e.value == "array" ? ")" : "]");
          operands(e);
          break;
        }
        if (!pg() && ((dialect != referenceEngineDialect(CoreReferenceEngine::H2) && !trino()) || program.sourceDialect != dialect))
          fail("array constructors require a target array-type mapping");
        if (e.query) {
          put("ARRAY(");
          expressionQuery(e.query);
          put(")");
        } else {
          put(e.value=="[]"?"[":"ARRAY[");
          text("]");
          operands(e);
        }
        break;
      case ExprKind::Subscript: {
        if (program.sourceExtension == SqlExtension::Redshift && e.value == ".")
          fail("Redshift SUPER paths require the original attribute spelling");
        const bool firebird = dialectPrinterTraits(dialect).isFirebirdEngine;
        if ((firebird || dialectPrinterTraits(program.sourceDialect).isFirebirdEngine) && program.sourceDialect != dialect)
          fail("Firebird subscripting requires the source array bounds and dimensionality");
        const bool clickHouse = program.sourceExtension == SqlExtension::ClickHouse;
        if (clickHouse && targetExtension != SqlExtension::ClickHouse)
          fail("ClickHouse subscripts require native array and map semantics");
        const bool doris = isDorisGrammar(program.sourceExtension);
        if (doris && e.value == ".") {
          if (!mysql() || targetExtension != program.sourceExtension || e.operands.size() != 2)
            fail("Doris STRUCT 字段访问需要原方言和两个操作数");
          const auto &receiver = expression(q, e.operands.front());
          const auto &key = expression(q, e.operands.back());
          if ((receiver.kind != ExprKind::Name &&
               !(receiver.kind == ExprKind::Subscript && receiver.value == ".")) ||
              key.kind != ExprKind::String || key.value.empty())
            fail("Doris 点号路径只能从列名开始并使用字段名", DiagnosticCode::InvalidQueryShape);
          text("." + quotedIdentifier(key.value));
          child(e.operands.front());
          break;
        }
        if (doris && (!mysql() || targetExtension != program.sourceExtension ||
                      e.value != std::string(1, static_cast<char>(SubscriptKind::Index)) || e.operands.size() != 2))
          fail("Doris 下标需要保留原方言和单个索引");
        if (!doris && !clickHouse && !pg() && !firebird && ((dialect != referenceEngineDialect(CoreReferenceEngine::H2) && !trino()) || program.sourceDialect != dialect))
          fail("subscripting requires a target array or document mapping");
        if (e.operands.empty() || e.value.empty())
          fail("invalid subscript expression",DiagnosticCode::InvalidQueryShape);
        std::vector<Action> sequence;
        const auto base=q.expressions.at(e.operands.front()).kind;
        const bool wrap=base!=ExprKind::Name && base!=ExprKind::Parameter && base!=ExprKind::Subquery;
        if (wrap) put("(");
        sequence.push_back({e.operands.front(),{}});
        if (wrap) sequence.push_back({0,")"});
        std::size_t part=1;
        const auto bound=[&] {
          if (part==e.operands.size())
            fail("missing subscript bound",DiagnosticCode::InvalidQueryShape);
          sequence.push_back({e.operands[part++],{}});
        };
        if (firebird) sequence.push_back({0, "["});
        for (const auto syntax:e.value) {
          if (!firebird) sequence.push_back({0, "["});
          if (firebird && part > 1) sequence.push_back({0, ", "});
          if (firebird && syntax != static_cast<char>(SubscriptKind::Index))
            fail("Firebird subscripts address individual elements");

          switch (static_cast<SubscriptKind>(syntax)) {
          case SubscriptKind::Index: bound(); break;
          case SubscriptKind::Range: bound(); sequence.push_back({0,":"}); bound(); break;
          case SubscriptKind::Lower: bound(); sequence.push_back({0,":"}); break;
          case SubscriptKind::Upper: sequence.push_back({0,":"}); bound(); break;
          case SubscriptKind::Full: sequence.push_back({0,":"}); break;
          default: fail("invalid subscript dimension",DiagnosticCode::InvalidQueryShape);
          }
          if (!firebird) sequence.push_back({0, "]"});
        }
        if (firebird) sequence.push_back({0, "]"});
        if (part!=e.operands.size())
          fail("extra subscript bound",DiagnosticCode::InvalidQueryShape);
        work.insert(work.end(),sequence.rbegin(),sequence.rend());
        break;
      }
      case ExprKind::Case: {
        const bool simple = e.value == "simple";
        const auto start = simple ? 1u : 0u;
        if ((!simple && e.value != "searched") ||
            e.operands.size() < start + 3 ||
            (e.operands.size() - start) % 2 != 1)
          fail("invalid CASE shape", DiagnosticCode::InvalidQueryShape);
        put("CASE ");
        std::vector<Action> sequence;
        if (simple) {
          sequence.push_back({e.operands[0], {}});
          sequence.push_back({0, " "});
        }
        for (std::size_t i = start; i + 1 < e.operands.size() - 1; i += 2) {
          sequence.push_back({0, "WHEN "});
          sequence.push_back({e.operands[i], {}});
          sequence.push_back({0, " THEN "});
          sequence.push_back({e.operands[i + 1], {}});
          sequence.push_back({0, " "});
        }
        if (!(pg() && program.sourceDialect==referenceEngineDialect(CoreReferenceEngine::Postgres) && e.extraOrEmpty().implicitCaseElse &&
              expression(q,e.operands.back()).kind==ExprKind::Null)) {
          sequence.push_back({0, "ELSE "});
          sequence.push_back({e.operands.back(), {}});
        }
        sequence.push_back({0, " END"});
        for (auto i = sequence.rbegin(); i != sequence.rend(); ++i)
          work.push_back(*i);
        break;
      }
      case ExprKind::CouchbaseMissing: case ExprKind::CouchbaseObject: case ExprKind::CouchbaseField: case ExprKind::CouchbaseSlice: case ExprKind::CouchbasePresenceTest:
      case ExprKind::VitessOffset: case ExprKind::VitessSequenceValue: case ExprKind::Db2iRelativeRecordNumber: case ExprKind::TrinoRowWildcard: case ExprKind::TrinoRelationOrRowWildcard: break;
      }
    }
  }

void Printer::cockroachTableHints(const BasicCockroachTableHints<std::string> &hints) {
    if (!pg() || program.sourceDialect != dialect || targetExtension != SqlExtension::CockroachDb ||
        program.sourceExtension != targetExtension)
      fail("目标方言不能保留 CockroachDB 索引提示");
    if (hints.items.empty() || (hints.shorthand &&
        (hints.items.size() != 1 || hints.items.front().kind != CockroachHintKind::ForceIndex)))
      fail("无效的 CockroachDB 索引提示", DiagnosticCode::InvalidQueryShape);
    CockroachHintState state;
    put(hints.shorthand ? "@" : "@{");
    separated(hints.items, [&](const auto &item) {
      const bool withIndex = !std::holds_alternative<std::monostate>(item.index);
      if (!state.accept(item.kind, withIndex))
        fail("索引提示参数不一致", DiagnosticCode::InvalidQueryShape);
      if (!hints.shorthand) {
        put(cockroachHintName(item.kind));
        if (withIndex) put("=");
      }
      if (const auto *value = std::get_if<std::string>(&item.index)) {
        identifier(*value);
      } else if (const auto *id = std::get_if<std::uint32_t>(&item.index)) {
        if (!*id) fail("索引编号必须为正整数", DiagnosticCode::InvalidQueryShape);
        put("[" + std::to_string(*id) + "]");
      }
    });
    if (!state.complete()) fail("索引方向缺少 FORCE_INDEX", DiagnosticCode::InvalidQueryShape);
    if (!hints.shorthand) put("}");
  }

} // namespace quesail::sql::compiler::printer_detail
