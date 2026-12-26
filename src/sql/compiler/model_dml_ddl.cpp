#include "model_internal.hpp"
#include "quesail/sql/compiler/dialect_semantic_traits.hpp"
#include "quesail/sql/cst/pure_cst_views.hpp"

namespace quesail::sql::compiler::model_detail {

auto Lowering::queryOutput(QueryId id) -> std::shared_ptr<const TableDefinition> {
    const auto &statement = c.model.queries.at(id - 1);
    if (statement.ddl && statement.ddl->auroraDsqlAsync) {
      auto definition = std::make_shared<TableDefinition>();
      definition->columns.push_back({"job_id", ValueType::String});
      return definition;
    }
    if (statement.sqlServerAssignsFromSelect() || statement.mysqlSelectInto || statement.mysqlFileOutput)
      return {};
    if (statement.postgresSearchPath && statement.postgresSearchPath->action == PgSearchPathAction::Show) {
      auto definition = std::make_shared<TableDefinition>();
      definition->columns.push_back({"search_path", ValueType::String});
      return definition;
    }
    if (statement.postgresWalWait) {
      auto definition = std::make_shared<TableDefinition>();
      definition->columns.push_back({"status", ValueType::String});
      return definition;
    }
    if (statement.postgresRuntimeSetting && statement.postgresRuntimeSetting->action == PgSettingAction::Show) {
      const auto &setting = *statement.postgresRuntimeSetting;
      auto definition = std::make_shared<TableDefinition>();
      if (setting.form == PgSettingForm::All) {
        definition->columns = {{"name", ValueType::String}, {"setting", ValueType::String}, {"description", ValueType::String}};
      } else {
        std::string columnName;
        for (const auto &part : setting.parameter) {
          if (!columnName.empty()) columnName += '.';
          columnName += part;
        }
        const auto upper = asciiUpper(columnName);
        if (upper == "TIMEZONE") columnName = "TimeZone";
        if (upper == "DATESTYLE") columnName = "DateStyle";
        if (upper == "INTERVALSTYLE") columnName = "IntervalStyle";
        definition->columns.push_back({std::move(columnName), ValueType::String});
      }
      return definition;
    }
    if (statement.mysqlHandler && statement.mysqlHandler->action == MySqlHandlerAction::Read)
      return statement.tables.empty() ? nullptr : statement.tables.front().definition;
    if (!statement.h2Explain && !statement.postgresExplain && !statement.cockroachExplain &&
        (statement.kind == StatementKind::Select ? bool(statement.target) : statement.returning.empty()))
      return {};
    return std::make_shared<const TableDefinition>(output(statement));
  }

auto Lowering::sqlServerBatchResults() -> std::shared_ptr<const SqlServerBatchAnalysis> {
    auto batch = std::make_shared<SqlServerBatchAnalysis>();
    batch->resultCountKnown = true;
    for (const auto root : c.model.roots) {
      checkStop(c);
      const auto &query = c.model.at(root - 1);
      const auto noResult = [&] {
        if (query.sqlServerSet) {
          const auto &options = query.sqlServerSet->options;
          return std::none_of(options.begin(), options.end(), [](const auto option) {
            return option == SqlServerSetOption::FmtOnly || option == SqlServerSetOption::StatisticsXml ||
                   option == SqlServerSetOption::StatisticsProfile || option == SqlServerSetOption::BabelfishShowplanAll ||
                   option == SqlServerSetOption::BabelfishStatisticsProfile;
          });
        }
        return query.sqlServerAssignsFromSelect() || query.kind == StatementKind::SqlServerDeclareScalar ||
               query.kind == StatementKind::SqlServerAssignScalar || query.kind == StatementKind::DeclareTableVariable ||
               (query.target && query.target->sqlServerTableVariable && query.returning.empty() &&
                (query.kind == StatementKind::Insert || query.kind == StatementKind::Update ||
                 query.kind == StatementKind::Delete || query.kind == StatementKind::Merge));
      };
      if (noResult()) continue;
      if ((query.kind != StatementKind::Select && query.returning.empty()) ||
          (query.kind == StatementKind::Select && query.target)) {
        batch->resultCountKnown = false;
        break;
      }
      if (auto columns = queryOutput(root)) batch->resultSets.push_back(std::move(columns));
    }
    return batch;
  }

void Lowering::resolveTrinoProjection(ModelSelect &query, ModelProjection &projection, const Visible &visible) {
    auto &expression = query.expressions.at(projection.expression);
    if (expression.kind != ExprKind::TrinoRelationOrRowWildcard) return;
    const auto &operand = query.expressions.at(expression.operands.front());
    const auto parts = operand.name.size();
    std::vector<std::size_t> relations;
    if (parts <= 3) {
      for (const auto index : visible) {
        checkStop(c);
        if (matchesTable(query, index, operand.name)) relations.push_back(index);
      }
    }
    if (relations.empty() && parts != 1) {
      expression.kind = ExprKind::TrinoRowWildcard;
      return;
    }
    if (relations.empty()) {
      c.report(DiagnosticCode::UnknownTable, operand.origin,
               "Trino wildcard requires a visible relation or a qualified ROW field");
    } else if (parts >= 2) {
      const std::vector<std::string> prefix{operand.name.front()};
      for (const auto index : visible) {
        checkStop(c);
        const auto &table = query.tables.at(index).definition;
        if (!table || !matchesTable(query, index, prefix)) continue;
        const auto hasRow = std::any_of(table->columns.begin(), table->columns.end(), [&](const auto &field) {
          const auto &type = field.sqlType;
          return type && type->structured && type->structured->kind == StructuredTypeKind::Row &&
                 !type->arrayDimensions && columnEquals(field.name, operand.name[1]);
        });
        if (hasRow) {
          c.report(DiagnosticCode::AmbiguousColumn, operand.origin,
                   "Trino wildcard matches both a relation name and a ROW field");
          break;
        }
      }
    }
    if (!projection.trinoWildcardAliases.empty())
      projection.trinoWildcardRelations = std::move(relations);
    expression.kind = ExprKind::Star;
    expression.name = operand.name;
    expression.name.push_back("*");
    expression.nameQuoted = operand.nameQuoted;
    expression.nameQuoted.push_back(false);
    expression.operands.clear();
  }

void Lowering::bindCompositeProjection(ModelSelect &query, ModelProjection &projection) {
    auto &whole = query.expressions.at(projection.expression);
    const bool trino = whole.kind == ExprKind::TrinoRowWildcard;
    const bool relationAliases = whole.kind == ExprKind::Star && !projection.trinoWildcardAliases.empty();
    if (!trino && !relationAliases && whole.kind != ExprKind::PostgresCompositeWildcard) return;
    whole.extraMut().expandsComposite = true;
    query.hasCompositeExpansion = true;
    auto fields = std::make_shared<TableDefinition>();
    const auto &aliases = projection.trinoWildcardAliases;
    if (relationAliases) {
      const auto &relations = projection.trinoWildcardRelations;
      const auto known = !relations.empty() && std::all_of(relations.begin(), relations.end(), [&](auto index) {
        const auto &definition = query.tables.at(index).definition;
        return definition && definition->arityKnown;
      });
      if (known) {
        for (const auto table : relations) {
          const auto &definition = *query.tables.at(table).definition;
          for (std::size_t i = 0; i < definition.columns.size(); ++i) {
            checkStop(c);
            const auto &field = definition.columns[i];
            if (field.hidden) continue;
            if (fields->columns.size() >= c.options.limits.columnsPerQuery)
              limit("Trino relation expansion exceeds the column limit");
            fields->columns.push_back(field);
            projection.trinoWildcardColumns.push_back({table, i, query.id});
          }
        }
        chargeColumns(fields->columns.size());
        if (aliases.size() != fields->columns.size())
          c.report(DiagnosticCode::InvalidQueryShape, whole.origin,
                   "Trino wildcard output alias count must match the relation column count");
        for (std::size_t i = 0; i < std::min(aliases.size(), fields->columns.size()); ++i)
          fields->columns[i].name = aliases[i];
      } else {
        chargeColumns(aliases.size());
        for (const auto &name : aliases) fields->columns.push_back({name});
      }
      projection.compositeFields = std::move(fields);
      return;
    }
    const auto &input = query.expressions.at(whole.operands.front());
    if (trino) {
      const auto type = earlyRowSourceType(query, whole.operands.front());
      if (type.structured && type.structured->kind == StructuredTypeKind::Row && !type.arrayDimensions) {
        const auto &shape = *type.structured;
        if (!aliases.empty() && aliases.size() != shape.fields.size())
          c.report(DiagnosticCode::InvalidQueryShape, whole.origin,
                   "Trino row wildcard output alias count must match the ROW field count");
        if (shape.fields.size() > c.options.limits.columnsPerQuery) limit("Trino row expansion exceeds the column limit");
        chargeColumns(shape.fields.size());
        for (std::size_t i = 0; i < shape.fields.size(); ++i) {
          const auto &field = shape.fields[i];
          const auto name = i < aliases.size() ? aliases[i] :
              i < shape.names.size() ? shape.names[i] : std::string{};
          fields->columns.push_back({name, valueCategory(field), std::make_shared<const SqlType>(field)});
        }
      } else if (type.family != TypeFamily::Unknown || type.arrayDimensions || type.structured || !type.opaqueName.empty()) {
        c.report(DiagnosticCode::InvalidQueryShape, whole.origin, "Trino expression wildcard requires a ROW value");
        fields->complete = fields->arityKnown = false;
      } else if (!aliases.empty()) {
        chargeColumns(aliases.size());
        for (const auto &name : aliases) fields->columns.push_back({name});
      } else {
        fields->complete = fields->arityKnown = false;
      }
    } else if (input.kind == ExprKind::Row) {
      if (input.operands.size() > c.options.limits.columnsPerQuery)
        limit("composite output column limit exceeded");
      chargeColumns(input.operands.size());
      for (std::size_t i = 0; i < input.operands.size(); ++i)
        fields->columns.push_back({"f" + std::to_string(i + 1), query.expressions.at(input.operands[i]).type});
    } else if (const auto *record = postgresCompositeDefinition(c.model, input, c.options, &query)) {
      chargeColumns(record->columns.size());
      fields->complete = record->complete;
      fields->arityKnown = record->arityKnown;
      for (const auto &column : record->columns)
        if (!column.hidden) fields->columns.push_back(column);
    } else {
      fields->complete = fields->arityKnown = false;
    }
    projection.compositeFields = std::move(fields);
  }

auto Lowering::lowerSqlServerAssignment(const SqlServerScalarAssignment &syntax) -> std::shared_ptr<const ModelSqlServerScalarAssignment> {
    const auto &variable = syntax.variable;
    const auto local = std::find_if(c.names.localSymbols().begin(), c.names.localSymbols().end(), [&](const auto &symbol) {
      if (symbol.name.size() != 1) return false;
      return names.sqlServerScalarCaseSensitive == true ? symbol.name.front() == variable.name
          : asciiUpper(symbol.name.front()) == asciiUpper(variable.name);
    });
    const auto scalar = local == c.names.localSymbols().end() ? resolveSqlServerScalar(variable.name, variable.origin) : std::nullopt;
    if (syntax.operation == SqlServerScalarOperator::XmlModify) {
      if (local != c.names.localSymbols().end()) validateSqlServerXmlModify(local->sqlType.get(), local->type, variable.origin);
      else validateSqlServerXmlModify(scalar ? names.sqlServerScalars->at(*scalar).type.get() : nullptr,
                                      ValueType::Unknown, variable.origin);
    }
    return std::make_shared<const ModelSqlServerScalarAssignment>(
        ModelSqlServerScalarAssignment{syntax, local == c.names.localSymbols().end() ? 0u : local->symbol});
  }

auto Lowering::resolveSqlServerScalar(std::string_view name, SourceRange origin,
                                                    bool requireKnown) -> std::optional<std::size_t> {
    if (scalarDeclarationNames.count(scalarNameKey(name))) {
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "SQL Server variables cannot be referenced in their own DECLARE statement: " + std::string(name));
      return {};
    }
    const auto scalar = sqlServerScalarIndex(names, name);
    if (scalar || (!requireKnown && !names.sqlServerScalarsComplete)) return scalar;
    // The server's identifier collation may permit a differently cased name.
    if (!names.sqlServerScalarCaseSensitive.has_value() && names.sqlServerScalars) {
      auto folded = names;
      folded.sqlServerScalarCaseSensitive = false;
      if (sqlServerScalarIndex(folded, name)) return {};
    }
    c.report(DiagnosticCode::InvalidQueryShape, origin, "undeclared SQL Server scalar variable: " + std::string(name));
    return {};
  }

void Lowering::validateSqlServerSequenceDefaults(const ModelStatement &query) {
    if (std::none_of(query.expressions.begin(), query.expressions.end(), [](const auto &value) {
          return value.kind == ExprKind::SequenceValue;
        })) return;

    // Standalone defaults have a different allocation scope from projections,
    // variable assignments and other statement expressions.
    std::set<ExprId> defaults;
    if (query.ddl && query.ddl->object == ObjectKind::Table) {
      for (const auto &column : query.ddl->definitions)
        defaults.insert(column.defaultValue);
      for (const auto &action : query.ddl->actions)
        if (action.column) defaults.insert(action.column->defaultValue);
    }
    for (ExprId id = 1; id < query.expressions.size(); ++id) {
      checkStop(c);
      const auto &value = query.expressions[id];
      if (value.kind != ExprKind::SequenceValue) continue;
      if (!defaults.count(id))
        c.report(DiagnosticCode::UnsupportedSyntax, value.origin,
                 "this SQL Server sequence expression requires a statement-level allocation model");
      else if (value.name.size() == 3 && !names.database.empty() &&
               !columnEquals(value.name.front(), names.database))
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "a column default must reference a SQL Server sequence in the same database");
    }
  }

void Lowering::lowerPackage(ModelStatement &statement,const PackageSyntax &syntax,
                    const std::unordered_map<ExprId,ExprId> &ids) {
    using Kind=PackageDeclarationKind;
    auto package=std::make_shared<ModelPackage>();
    package->name=qualified(c,syntax.name);
    package->edition=syntax.edition;
    package->auth=syntax.auth;
    package->drop=syntax.drop;
    package->replace=syntax.replace;
    package->bodyOnly=syntax.bodyOnly;
    const bool edb = c.options.extension == SqlExtension::EdbAdvancedServer;
    statement.transactionEffect = edb ? TransactionEffect::TransactionalDdl : TransactionEffect::ImplicitCommit;
    for (const auto &pragma : syntax.edbRestrictions)
      package->edbRestrictions.push_back({identifier(c, pragma.routine), pragma.flags, pragma.origin});
    if(syntax.endName) {
      package->endName=identifier(c,*syntax.endName);
      if(*package->endName!=package->name.back())
        c.report(DiagnosticCode::InvalidQueryShape,syntax.endName->range,
                 "package END name does not match its declaration");
    }
    statement.context.environment=SemanticEnvironment::ProceduralScalar;
    statement.context.clearLocalSymbols();
    std::map<std::string,ExternalSymbol> values;
    std::set<std::string> nonRoutines,routineNames;
    std::set<std::vector<std::string>> signatures;
    const auto bindInitializer=[&](ExprId root) {
      if(!root)return;
      std::vector<ExprId> work{root};
      std::set<ExprId> visited;
      while(!work.empty()) {
        const auto id=work.back();work.pop_back();
        if(!visited.insert(id).second)continue;
        checkStop(c);
        auto &expression=statement.expressions.at(id);
        if(expression.kind==ExprKind::Name) {
          const bool packageName=expression.name.size()==2 && expression.name.front()==package->name.back();
          if(expression.name.size()!=1 && !packageName) {
            c.report(DiagnosticCode::UnsupportedSyntax,expression.origin,
                     "package initializer external references require catalog-backed package binding");
            continue;
          }
          const auto found=values.find(expression.name.back());
          if(found==values.end()) {
            c.report(DiagnosticCode::UnknownColumn,expression.origin,
                     "package state is referenced before its declaration: "+expression.name.back());
            continue;
          }
          expression.localSymbol=found->second.symbol;
          expression.type=found->second.type;
        } else if(expression.kind!=ExprKind::Null && expression.kind!=ExprKind::Number &&
                  expression.kind!=ExprKind::String && expression.kind!=ExprKind::Boolean &&
                  expression.kind!=ExprKind::Unary && expression.kind!=ExprKind::Binary &&
                  expression.kind!=ExprKind::Case && expression.kind!=ExprKind::Cast) {
          c.report(DiagnosticCode::UnsupportedSyntax,expression.origin,
                   "package initializer needs a scalar literal or earlier package state");
          continue;
        }
        work.insert(work.end(),expression.operands.begin(),expression.operands.end());
      }
    };
    const auto lowerType=[&](const auto &input,TypeUse use) {
      auto type=lowerTypeSpec(c,input);
      auto resolved=resolveDeclaredType(type,activeProfile(),use);
      if(!resolved.error.empty())
        c.report(DiagnosticCode::InvalidQueryShape,type.origin,resolved.error);
      if(!edb && use==TypeUse::Signature && (!type.arguments.empty() || type.lengthSemantics))
        c.report(DiagnosticCode::InvalidQueryShape,type.origin,
                 "Oracle formal parameter and result types cannot contain inline size constraints");
      return std::make_pair(std::move(type),std::move(resolved.type));
    };
    for(const auto &member:syntax.declarations) {
      checkStop(c);
      BasicPackageDeclaration<std::string,std::vector<std::string>> declaration;
      declaration.name=identifier(c,member.name);
      declaration.kind=member.kind;
      declaration.deterministic=member.deterministic;
      declaration.oracleSqlMacro=member.oracleSqlMacro;
      declaration.initializer=ids.at(member.initializer);
      declaration.origin=member.origin;
      const bool routine=member.kind==Kind::Procedure || member.kind==Kind::Function;
      if(routine) {
        if(nonRoutines.count(declaration.name))
          c.report(DiagnosticCode::InvalidQueryShape,member.name.range,"package name collides with a state declaration");
        routineNames.insert(declaration.name);
        std::set<std::string> parameters;
        std::vector<std::string> signature{declaration.name};
        for(const auto &parameter:member.parameters) {
          checkStop(c);
          BasicPackageParameter<std::string,std::vector<std::string>> bound;
          bound.name=identifier(c,parameter.name);
          bound.mode=parameter.mode;
          bound.noCopy=parameter.noCopy;
          bound.origin=parameter.origin;
          bound.defaultValue=ids.at(parameter.defaultValue);
          auto [type,resolved]=lowerType(parameter.type,TypeUse::Signature);
          bound.type=std::move(type);
          if (declaration.oracleSqlMacro && declaration.oracleSqlMacro->kind == OracleSqlMacroKind::Scalar &&
              oracleMacroOperandKind(bound.type.name) == OracleMacroOperandKind::Relation)
            c.report(DiagnosticCode::InvalidQueryShape, bound.type.origin,
                     "a scalar SQL macro cannot take DBMS_TF.TABLE_T");
          if(!parameters.insert(bound.name).second)
            c.report(DiagnosticCode::InvalidQueryShape,parameter.name.range,"duplicate package formal parameter");
          if((bound.noCopy && bound.mode==ParameterMode::In) ||
             (bound.defaultValue && bound.mode!=ParameterMode::In))
            c.report(DiagnosticCode::InvalidQueryShape,parameter.origin,
                     "NOCOPY requires OUT or IN OUT, and only IN parameters may have defaults");
          if (!edb) signature.push_back(bound.name);
          // Exact spellings, and the built-in NUMBER family, cannot overload on mode alone.
          std::string typeKey;
          if(resolved.family==TypeFamily::Decimal && resolved.opaqueName.empty())typeKey="NUMBER";
          else for(const auto &part:bound.type.name)typeKey+=std::to_string(part.size())+":"+part;
          signature.push_back(std::move(typeKey));
          bindInitializer(bound.defaultValue);
          declaration.parameters.push_back(std::move(bound));
        }
        if(!signatures.insert(std::move(signature)).second)
          c.report(DiagnosticCode::InvalidQueryShape,member.origin,"duplicate package routine signature");
        if(member.kind==Kind::Function) {
          auto [type,resolved]=lowerType(member.type,TypeUse::Signature);
          if (declaration.oracleSqlMacro && !oracleMacroResultTypeAllowed(type,resolved))
            c.report(DiagnosticCode::InvalidQueryShape, type.origin, "SQL_MACRO must return a character type");
          declaration.type=std::move(type);
        }
      } else {
        const bool inserted=nonRoutines.insert(declaration.name).second;
        if(!inserted || routineNames.count(declaration.name))
          c.report(DiagnosticCode::InvalidQueryShape,member.name.range,"duplicate package declaration");
        if(member.kind==Kind::Constant && !declaration.initializer)
          c.report(DiagnosticCode::InvalidQueryShape,member.origin,"package constant requires an initializer");
        bindInitializer(declaration.initializer);
        if (member.kind == Kind::RecordType) {
          std::set<std::string> fields;
          for (const auto &field : member.recordFields) {
            checkStop(c);
            auto &out = declaration.recordFields.emplace_back();
            out.name = identifier(c, field.name);
            out.origin = field.origin;
            out.type = lowerType(field.type, TypeUse::Declaration).first;
            out.initializer = ids.at(field.initializer);
            out.notNull = field.notNull;
            if (!fields.insert(out.name).second)
              c.report(DiagnosticCode::DuplicateAlias, field.name.range, "duplicate EDB package record field: " + out.name);
            if (field.notNull && (!out.initializer || statement.expressions.at(out.initializer).kind == ExprKind::Null))
              c.report(DiagnosticCode::InvalidQueryShape, field.origin, "NOT NULL record fields require a non-null initializer");
            bindInitializer(out.initializer);
          }
        } else if (member.kind == Kind::RefCursorType) {
          if (member.cursorResult) {
            auto [type, resolved] = lowerType(*member.cursorResult, TypeUse::Declaration);
            if (type.anchor == TypeAnchor::None && (resolved.family != TypeFamily::Unknown || !type.arguments.empty()))
              c.report(DiagnosticCode::InvalidQueryShape, type.origin, "EDB REF CURSOR RETURN requires a record type");
            declaration.cursorResult = std::move(type);
          }
        } else if(member.kind!=Kind::Exception) {
          auto [type,resolved]=lowerType(member.type,TypeUse::Declaration);
          declaration.type=std::move(type);
          ExternalSymbol symbol;
          symbol.name={declaration.name};
          symbol.symbol=static_cast<std::uint32_t>(package->declarations.size()+1);
          symbol.type=typeCategory(declaration.type.name,c.dialect);
          symbol.sqlType=std::make_shared<const SqlType>(std::move(resolved));
          values.emplace(declaration.name,symbol);
          statement.context.locals.push_back(std::move(symbol));
        }
      }
      package->declarations.push_back(std::move(declaration));
    }
    statement.package=std::move(package);
  }

auto Lowering::cteDependencyOrder(const SelectStatement &owner) -> std::vector<std::size_t> {
    std::vector<std::size_t> order; order.reserve(owner.ctes.size());
    if (!owner.recursiveWith || !dialectSemanticTraits(c.dialect).isPostgres || owner.ctes.size() < 2) {
      for (std::size_t i = 0; i < owner.ctes.size(); ++i) order.push_back(i);
      return order;
    }
    if (owner.ctes.size() > c.options.limits.queries) limit("CTE dependency count exceeded");
    std::unordered_map<std::string, std::size_t> siblings;
    for (std::size_t i = 0; i < owner.ctes.size(); ++i) {
      const auto &cte = owner.ctes[i]; const auto name = identifier(c, cte.name);
      if (!siblings.emplace(cteKey(name), i).second) {
        c.report(DiagnosticCode::DuplicateAlias, cte.range, "duplicate CTE name: " + name);
        throw CompilationAborted{};
      }
    }
    std::vector<cst::CteRef> cstCtes;
    if (const auto s = findCstStatementByRange(c, owner.range))
      if (const auto w = s.withClause()) for (const auto d : w->ctes()) cstCtes.push_back(d);
    if (cstCtes.size() != owner.ctes.size()) {
      for (std::size_t i = 0; i < owner.ctes.size(); ++i) order.push_back(i);
      return order;
    }
    const auto cteNameKey = [&](cst::SyntaxRef def) {
      bool q = false; return cteKey(canonicalIdentifier(c.dialect, cst::extractUnquotedIdentifier(def, &q), q));
    };
    const auto cteBody = [](cst::SyntaxRef def) -> cst::SyntaxRef {
      bool seenAs = false; cst::SyntaxRef sub{};
      for (const auto ch : def.children()) {
        if (ch.isToken() && ch.greenToken()->tokenKind == TokenKind::Word && asciiUpper(ch.text()) == "AS") seenAs = true;
        else if (seenAs && (ch.kind() == cst::SyntaxKind::SubqueryExpression || ch.kind() == cst::SyntaxKind::ParenthesizedGroup)) return ch;
        else if (!sub && ch.kind() == cst::SyntaxKind::SubqueryExpression) sub = ch;
      }
      return sub;
    };
    std::vector<std::vector<std::size_t>> consumers(owner.ctes.size());
    std::vector<std::size_t> remaining(owner.ctes.size());
    const auto checkVisit = [&] {
      if (++cteDependencyVisits > c.options.limits.nodes * 4 + c.options.limits.queries) limit("CTE dependency traversal limit exceeded");
      if ((cteDependencyVisits & 255u) == 0) checkStop(c);
    };
    for (std::size_t index = 0; index < owner.ctes.size(); ++index) {
      std::set<std::size_t> deps; std::unordered_map<std::string, std::size_t> shadowed;
      const auto inspect = [&](const auto &self, cst::SyntaxRef node, std::size_t depth, bool inFunc) -> void {
        if (!node || !node.isNode()) return; checkVisit();
        if (depth >= c.options.limits.nesting) limit("CTE dependency nesting exceeded");
        const auto kind = node.kind();
        if (kind == cst::SyntaxKind::Statement || kind == cst::SyntaxKind::SubqueryExpression) {
          std::vector<std::string> added;
          if (const auto w = node.firstChildOfKind(cst::SyntaxKind::WithClause)) {
            const bool rec = static_cast<bool>(w.firstWordToken("RECURSIVE"));
            if (rec) for (const auto n : w.childrenAs<cst::CteRef>()) { auto k = cteNameKey(n); ++shadowed[k]; added.push_back(std::move(k)); }
            for (const auto n : w.childrenAs<cst::CteRef>()) { self(self, cteBody(n), depth + 1, false); if (!rec) { auto k = cteNameKey(n); ++shadowed[k]; added.push_back(std::move(k)); } }
          }
          for (const auto ch : node.children()) if (ch.kind() != cst::SyntaxKind::WithClause) self(self, ch, depth + 1, false);
          for (const auto &k : added) if (--shadowed.at(k) == 0) shadowed.erase(k);
          return;
        }
        const bool isFunc = kind == cst::SyntaxKind::PostgresTableFunctionClause || kind == cst::SyntaxKind::PostgresJsonTableClause || kind == cst::SyntaxKind::JsonTableClause;
        if (kind == cst::SyntaxKind::TableSourceNode && !inFunc) {
          bool skip = false; cst::SyntaxRef qn{};
          for (const auto ch : node.children()) {
            const auto ck = ch.kind();
            if (ck == cst::SyntaxKind::SubqueryExpression || ck == cst::SyntaxKind::PostgresTableFunctionClause || ck == cst::SyntaxKind::PostgresJsonTableClause || ck == cst::SyntaxKind::JsonTableClause || ck == cst::SyntaxKind::FunctionCall || (ck == cst::SyntaxKind::ParenthesizedGroup && ch.firstChildOfKind(cst::SyntaxKind::SelectClause))) skip = true;
            else if (!qn && (ck == cst::SyntaxKind::QualifiedName || ck == cst::SyntaxKind::NameExpr)) qn = ck == cst::SyntaxKind::QualifiedName ? ch : ch.firstChildOfKind(cst::SyntaxKind::QualifiedName);
          }
          if (!skip && !qn) for (const auto ch : node.children()) if (ch.isToken() && ch.greenToken() && (ch.greenToken()->tokenKind == TokenKind::Word || ch.greenToken()->tokenKind == TokenKind::Identifier) && !(ch.greenToken()->tokenKind == TokenKind::Word && asciiUpper(ch.text()) == "ONLY")) { qn = ch; break; }
          if (!skip && qn) {
            const auto parts = cst::extractQualifiedNameParts(qn);
            if (parts.size() == 1) {
              const auto nm = cteKey(canonicalIdentifier(c.dialect, parts.front().text, parts.front().quoted));
              if (const auto cand = siblings.find(nm); cand != siblings.end() && cand->second != index && !shadowed.count(nm)) deps.insert(cand->second);
            }
          }
        }
        for (const auto ch : node.children()) self(self, ch, depth, inFunc || isFunc);
      };
      if (const auto body = cteBody(cstCtes[index])) inspect(inspect, body, 0, false);
      remaining[index] = deps.size(); for (auto d : deps) consumers[d].push_back(index);
    }
    std::set<std::size_t> ready; for (std::size_t i = 0; i < remaining.size(); ++i) if (!remaining[i]) ready.insert(i);
    while (!ready.empty()) {
      checkStop(c); const auto next = *ready.begin(); ready.erase(ready.begin()); order.push_back(next);
      for (auto dep : consumers[next]) if (--remaining[dep] == 0) ready.insert(dep);
    }
    if (order.size() != owner.ctes.size()) {
      const auto first = std::find_if(remaining.begin(), remaining.end(), [](auto n) { return n != 0; });
      c.report(DiagnosticCode::UnsupportedSyntax, owner.ctes[first - remaining.begin()].range, "mutual recursion between PostgreSQL WITH items is not supported");
      throw CompilationAborted{};
    }
    return order;
  }

void Lowering::bindCteTraversal(const CommonTableExpression &syntax, const ModelSelect &owner, ModelSelect::CTE &cte,
                        TableDefinition &definition, const std::unordered_map<ExprId, ExprId> &ids) {
    const auto &query = c.model.queries.at(cte.query - 1);
    const auto range = syntax.search ? syntax.search->origin : syntax.cycle->origin;
    if (!dialectSemanticTraits(c.dialect).isOracle) {
      if (!query.setOperation || !query.setOperation->recursive)
        c.report(DiagnosticCode::InvalidQueryShape, range, "SEARCH and CYCLE require a recursive UNION CTE");
      else if (c.model.queries.at(query.setOperation->left - 1).setOperation || c.model.queries.at(query.setOperation->right - 1).setOperation)
        c.report(DiagnosticCode::InvalidQueryShape, range, "SEARCH and CYCLE require two SELECT operands without nested set operations");
    }
    std::set<std::string> original, generated;
    for (const auto &column : definition.columns) original.insert(column.name);
    const auto keys = [&](const std::vector<NamePart> &written) {
      std::set<std::string> seen;
      auto names = qualified(c, written);
      for (std::size_t i = 0; i < names.size(); ++i) {
        if (!seen.insert(names[i]).second)
          c.report(DiagnosticCode::DuplicateAlias, written[i].range, "recursive traversal key is specified more than once");
        if (definition.complete && !original.count(names[i]))
          c.report(DiagnosticCode::UnknownColumn, written[i].range, "traversal key is not an output column of the recursive CTE");
      }
      return names;
    };
    const auto add = [&](const NamePart &written, SqlType type) {
      auto name = identifier(c, written);
      if (original.count(name) || !generated.insert(name).second)
        c.report(DiagnosticCode::DuplicateAlias, written.range, "generated traversal column conflicts with another CTE output column");
      else if (definition.arityKnown) {
        chargeColumns(1);
        definition.columns.push_back({name, valueCategory(type), std::make_shared<const SqlType>(std::move(type))});
      }
      return name;
    };
    const auto record = [](bool array) {
      SqlType type;
      type.opaqueName = {"pg_catalog", "record"};
      type.arrayDimensions = array ? 1 : 0;
      type.nullability = Nullability::NotNull;
      return type;
    };
    if (syntax.search) {
      const auto &entry = *syntax.search;
      cte.search = BasicCteSearch<std::string>{entry.order, keys(entry.keys),
          add(entry.sequenceColumn, record(entry.order == CteSearchOrder::DepthFirst)), entry.origin};
    }
    if (syntax.cycle) {
      const auto &entry = *syntax.cycle;
      const auto marked = ids.at(entry.markValue), normal = ids.at(entry.defaultValue);
      auto type = marked && normal ? postgresCycleMarkType(c, owner.expressions.at(marked), owner.expressions.at(normal)) :
          categoryType(ValueType::Boolean, Nullability::NotNull);
      cte.cycle = BasicCteCycle<std::string>{keys(entry.keys), add(entry.markColumn, std::move(type)), !entry.pathColumn.text.empty() ? add(entry.pathColumn, record(true)) : std::string{}, marked, normal, entry.origin};
    }
  }

auto Lowering::expressionInputs(const SelectStatement &s) -> std::vector<ExprId> {
    std::vector<ExprId> work = s.distinctOn;
    if (s.vitessRows) work.push_back(s.vitessRows);
    if (s.sqlServerPartitionDdl)
      work.insert(work.end(), s.sqlServerPartitionDdl->boundaries.begin(), s.sqlServerPartitionDdl->boundaries.end());
    if (s.sqlServerCreateStatistics)
      work.push_back(s.sqlServerCreateStatistics->filter);
    if (s.postgresStatistics)
      for (const auto &element : s.postgresStatistics->elements) work.push_back(element.expression);
    for (const auto &item : s.clickHouseScalars) work.push_back(item.expression);
    for (const auto &cte : s.ctes)
      if (cte.cycle) {
        work.push_back(cte.cycle->markValue);
        work.push_back(cte.cycle->defaultValue);
      }
    if (s.hierarchy) {
      work.push_back(s.hierarchy->startWith);
      work.push_back(s.hierarchy->connectBy);
    }
    if (s.sqlServerOutput) {
      work.push_back(s.sqlServerOutput->rowName);
      work.push_back(s.sqlServerOutput->rootName);
      work.push_back(s.sqlServerOutput->schemaNamespace);
    }
    for (const auto &window : s.namedWindows)
      work.insert(work.end(), window.keys.begin(), window.keys.end());
    for (auto argument : s.arguments)
      work.push_back(argument);
    if (s.transaction) {
      if (s.transaction->tiDbSnapshot) work.push_back(s.transaction->tiDbSnapshot->timestamp);
      work.push_back(s.transaction->cockroachTimestamp);
    }
    if (s.sqlServerExecute) {
      work.push_back(s.sqlServerExecute->returnStatus);
      work.push_back(s.sqlServerExecute->moduleVariable);
      if (const auto &dynamic = s.sqlServerExecute->dynamic) {
        work.insert(work.end(), dynamic->command.begin(), dynamic->command.end());
        work.push_back(dynamic->principal);
      }
    }
    if (s.tiDbIndexAdvisor)
      work.push_back(s.tiDbIndexAdvisor->queryText);
    if (s.prepared) {
      work.push_back(s.prepared->source);
      work.insert(work.end(), s.prepared->arguments.begin(), s.prepared->arguments.end());
    }
    for (const auto &binding : s.couchbaseBindings) work.push_back(binding.value);
    if (s.couchbaseInsert) {
      work.push_back(s.couchbaseInsert->key);
      work.push_back(s.couchbaseInsert->value);
      work.push_back(s.couchbaseInsert->options);
    }
    if (s.target && s.target->couchbaseSource)
      work.push_back(s.target->couchbaseSource->keys);
    for (const auto &term : s.couchbaseUpdates) {
      work.push_back(term.target);
      work.push_back(term.value);
      work.push_back(term.when);
    }
    for (const auto &p : s.projections) {
      work.push_back(p.expression);
      for (const auto &replacement : p.replacements) work.push_back(replacement.expression);
    }
    for (const auto &t : s.tables) {
      if (!t.lateralLeft || t.jsonTable || t.postgresTableFunction || t.postgresJsonTable || t.oracleRowSource ||
          t.trinoUnnest || t.googleSqlUnnest || t.sparkGenerator || t.firebirdProcedure || t.redshiftSuperSource)
        work.push_back(t.condition);
      if (t.jsonTable) work.push_back(t.jsonTable->document);
      if (t.postgresJsonTable) {
        work.push_back(t.postgresJsonTable->document);
        work.push_back(t.postgresJsonTable->onError.fallback);
        for (const auto &argument : t.postgresJsonTable->passing) work.push_back(argument.value);
        const auto collectDefaults = [&](const auto &walk, const auto &columns) -> void {
          for (const auto &column : columns) {
            work.push_back(column.onEmpty.fallback);
            work.push_back(column.onError.fallback);
            if (!column.children.empty()) walk(walk, column.children);
          }
        };
        collectDefaults(collectDefaults, t.postgresJsonTable->columns);
      }
      if (t.sqliteJsonWalk)
        work.insert(work.end(), t.sqliteJsonWalk->arguments.begin(), t.sqliteJsonWalk->arguments.end());
      if (t.trinoUnnest)
        work.insert(work.end(), t.trinoUnnest->arguments.begin(), t.trinoUnnest->arguments.end());
      if (t.snowflakeFlatten) {
        work.push_back(t.snowflakeFlatten->input);
        work.push_back(t.snowflakeFlatten->path);
      }
      if (t.googleSqlUnnest) work.push_back(t.googleSqlUnnest->expression);
      if (t.redshiftSuperSource) work.push_back(t.redshiftSuperSource->input);
      if (t.couchbaseSource) {
        work.push_back(t.couchbaseSource->expression);
        work.push_back(t.couchbaseSource->keys);
      }
      if (t.sparkGenerator)
        work.insert(work.end(), t.sparkGenerator->arguments.begin(), t.sparkGenerator->arguments.end());
      if (t.firebirdProcedure)
        work.insert(work.end(), t.firebirdProcedure->arguments.begin(), t.firebirdProcedure->arguments.end());
      if (t.clickHouseMerge) {
        work.push_back(t.clickHouseMerge->database);
        work.push_back(t.clickHouseMerge->tablePattern);
      }
      work.push_back(t.derbyTableFunction);
      if (t.tiDbSnapshot) work.push_back(t.tiDbSnapshot->timestamp);
      if (t.snowflakeTimeTravel) work.push_back(t.snowflakeTimeTravel->value);
      if (t.hsqlDbHistory) {
        work.push_back(t.hsqlDbHistory->lower);
        work.push_back(t.hsqlDbHistory->upper);
      }
      if (t.netezzaTimeTravel) {
        work.push_back(t.netezzaTimeTravel->lower);
        work.push_back(t.netezzaTimeTravel->upper);
      }
      if (t.doltRevision) work.push_back(t.doltRevision->expression);
      if (t.oracleFlashback) {
        if (t.oracleFlashback->asOf) work.push_back(t.oracleFlashback->asOf->value);
        if (t.oracleFlashback->versions) {
          work.push_back(t.oracleFlashback->versions->lower);
          work.push_back(t.oracleFlashback->versions->upper);
        }
      }
      if (t.h2RowFunction)
        for (const auto argument : t.h2RowFunction->arguments) work.push_back(argument);
      if (t.oracleRowSource) work.push_back(t.oracleRowSource->value);
      if (t.spannerChangeRead)
        for (const auto &argument : t.spannerChangeRead->arguments)
          work.push_back(argument.expression);
      if (t.postgresTableFunction)
        for (const auto &member : t.postgresTableFunction->members)
          work.push_back(member.call);
      if (t.sqlServerFunction) {
        work.push_back(t.sqlServerFunction->xmlReceiver);
        work.insert(work.end(), t.sqlServerFunction->arguments.begin(), t.sqlServerFunction->arguments.end());
        for (const auto &column : t.sqlServerFunction->columns) work.push_back(column.path);
      }
      if (t.pivot)
        for (const auto &bucket:t.pivot->buckets)
          work.insert(work.end(),bucket.values.begin(),bucket.values.end());
      if (t.unpivot) for (const auto &input:t.unpivot->inputs)
        work.insert(work.end(),input.labels.begin(),input.labels.end());
    }
    if (s.manticoreOptions)
      for (const auto &option : *s.manticoreOptions) work.push_back(option.value);
    if (s.inspection) {
      work.push_back(s.inspection->pattern);
      work.push_back(s.inspection->escape);
      if (s.inspection->doltRevision) work.push_back(s.inspection->doltRevision->expression);
    }
    if (s.vitessShow) {
      work.push_back(s.vitessShow->pattern);
      work.push_back(s.vitessShow->filter);
    }
    if (s.trinoSession) work.push_back(s.trinoSession->value);
    if (const auto *unload = s.ext<BasicAthenaUnload<NamePart>>())
      for (const auto &property : unload->properties) work.push_back(property.value);
    if (s.pragma) work.push_back(s.pragma->argument);
    if (s.sqliteMaintenance) work.push_back(s.sqliteMaintenance->filename);
    if (s.trigger) work.push_back(s.trigger->when);
    if(s.package)for(const auto &declaration:s.package->declarations) {
      work.push_back(declaration.initializer);
      for(const auto &parameter:declaration.parameters)work.push_back(parameter.defaultValue);
      for (const auto &field : declaration.recordFields) work.push_back(field.initializer);
    }
    work.push_back(s.prewhere);
    work.push_back(s.qualify);
    if (s.teradataSample)
      for (const auto &group : s.teradataSample->groups) work.push_back(group.predicate);
    if (s.exasolSkyline) {
      for (const auto &term : s.exasolSkyline->terms) work.push_back(term.expression);
      work.insert(work.end(), s.exasolSkyline->partitionBy.begin(), s.exasolSkyline->partitionBy.end());
    }
    if (s.tdengineWindow) {
      work.insert(work.end(), s.tdengineWindow->keys.begin(), s.tdengineWindow->keys.end());
      work.insert(work.end(), s.tdengineWindow->fillValues.begin(), s.tdengineWindow->fillValues.end());
    }
    if (s.questDbLatest) {
      work.push_back(s.questDbLatest->timestamp);
      work.insert(work.end(), s.questDbLatest->keys.begin(), s.questDbLatest->keys.end());
    }
    if (s.questDbSample)
      for (const auto &fill : s.questDbSample->fill) work.push_back(fill.value);
    work.push_back(s.systemTime);
    if (s.druidIngestion) {
      work.push_back(s.druidIngestion->overwriteWhere);
      for (const auto &key : s.druidIngestion->clusteredBy) work.push_back(key.expression);
    }
    if (s.cqlRead) work.push_back(s.cqlRead->perPartitionLimit);
    if (s.cqlWrite) {
      work.push_back(s.cqlWrite->ttl);
      work.push_back(s.cqlWrite->timestamp);
    }
    work.push_back(s.verticaProjectionSegmentation);
    if (s.limitBy) {
      work.push_back(s.limitBy->count);
      work.push_back(s.limitBy->offset);
      work.insert(work.end(), s.limitBy->keys.begin(), s.limitBy->keys.end());
      for (const auto &item : s.limitBy->order) work.push_back(item.expression);
    }
    work.push_back(s.where);
    if (s.rowPolicy) work.push_back(s.rowPolicy->check);
    work.push_back(s.having);
    work.push_back(s.limit.count);
    work.push_back(s.limit.offset);
    work.push_back(s.sqlAnywhereStartAt);
    if (s.ksqlQuery && s.ksqlQuery->partition) {
      const auto &keys = s.ksqlQuery->partition->keys;
      work.insert(work.end(), keys.begin(), keys.end());
    }
    work.push_back(s.cubridOrderFilter);
    if (s.cubridIndexHints)
      for (const auto &index : s.cubridIndexHints->indexes)
        work.insert(work.end(), {index.keyLimit.count, index.keyLimit.offset});
    if (s.limit.rowNumberRange)
      work.insert(work.end(), {s.limit.rowNumberRange->first, s.limit.rowNumberRange->last});
    for (auto id : s.groupBy)
      work.push_back(id);
    for (const auto &o : s.orderBy) {
      work.push_back(o.expression);
      if (const auto &fill = o.clickHouseFill)
        work.insert(work.end(), {fill->from, fill->to, fill->step, fill->staleness});
    }
    if (s.sparkPartitioning) {
      work.insert(work.end(), s.sparkPartitioning->keys.begin(), s.sparkPartitioning->keys.end());
      for (const auto &key : s.sparkPartitioning->localOrder) work.push_back(key.expression);
    }
    if (s.clickHouseInterpolation)
      for (const auto &item : s.clickHouseInterpolation->items)
        work.insert(work.end(), {item.target, item.expression});
    for (const auto &row : s.rows)
      for (auto e : row)
        work.push_back(e);
    auto assignmentWork = [&](const std::vector<Assignment> &assignments) {
      for (const auto &a : assignments) {
        work.push_back(a.value);
        work.push_back(a.sqlServerVariable);
        for (auto t : a.targets)
          work.push_back(t);
      }
    };
    assignmentWork(s.assignments);
    if (const auto *copy = s.ext<BasicFabricCopy<NamePart>>())
      for (const auto &column : copy->columns) work.push_back(column.defaultValue);
    for (const auto &arm : s.conflicts) {
      assignmentWork(arm.assignments);
      for (const auto &target : arm.targets) work.push_back(target.expression);
      work.push_back(arm.targetWhere);
      work.push_back(arm.where);
    }
    if (s.oracleMultiInsert)
      for (const auto &branch : s.oracleMultiInsert->branches) {
        work.push_back(branch.condition);
        for (const auto &target : branch.targets)
          work.insert(work.end(), target.values.begin(), target.values.end());
      }
    const auto collectPortion = [&](const auto &portion) {
      if (!portion) return;
      work.push_back(portion->from);
      work.push_back(portion->to);
    };
    collectPortion(s.db2BusinessPortion);
    if (s.oracleErrorLogging) work.push_back(s.oracleErrorLogging->tag);
    work.push_back(s.mergeOn);
    for (const auto &clause : s.mergeClauses) {
      collectPortion(clause.db2BusinessPortion);
      work.push_back(clause.condition);
      work.push_back(clause.deleteWhere);
      if (clause.db2Signal) work.push_back(clause.db2Signal->message);
      work.insert(work.end(), clause.values.begin(), clause.values.end());
      assignmentWork(clause.assignments);
    }
    for (const auto &p : s.returning)
      work.push_back(p.expression);
    if (s.outputInto)
      for (const auto &p:s.outputInto->projections) work.push_back(p.expression);
    for (auto e : s.returningInto)
      work.push_back(e);
    work.insert(work.end(), s.oracleBulkSelectInto.begin(), s.oracleBulkSelectInto.end());
    for (const auto &r : s.relations)
      if (!lowerLateralAsApply(s, r)) work.push_back(r.condition);
    if (s.ddl)
      collectDdlExpressions(*s.ddl, work);
    return work;
  }

void Lowering::lowerPostgresTrigger(const TriggerSyntax &syntax, ModelTrigger &trigger, SourceRange origin) {
    const auto &in = *syntax.postgres;
    auto native = std::make_shared<BasicPostgresTrigger<std::string, std::vector<std::string>>>();
    native->events = in.events;
    native->function = qualified(c, in.function);
    native->referencedTable = qualified(c, in.referencedTable);
    native->functionOrigin = in.functionOrigin;
    native->referencedTableOrigin = in.referencedTableOrigin;
    native->arguments = in.arguments;
    native->replace = in.replace;
    native->constraint = in.constraint;
    native->useProcedureKeyword = in.useProcedureKeyword;
    native->deferrable = in.deferrable;
    native->initiallyDeferred = in.initiallyDeferred;
    native->cascade = in.cascade;
    for (const auto &table : in.transitionTables)
      native->transitionTables.push_back({table.oldRow, identifier(c, table.name)});
    if (!native->referencedTable.empty() && catalog &&
        !catalog->findTable(names, native->referencedTable) &&
        catalog->tableLookupComplete(names, native->referencedTable))
      c.report(DiagnosticCode::UnknownTable, native->referencedTableOrigin,
               "constraint trigger reference table not found in supplied catalog");
    if (!native->function.empty()) {
      auto candidates = catalog ? catalog->findRoutines(names, native->function, false)
                                : std::vector<RoutineDefinition>{};
      for (const auto &routine : names.routines) {
        const auto &path = native->function;
        if (!routine.procedure && routine.packageName.empty() &&
            routine.database == (path.size() == 3 ? path[0] : names.database) &&
            routine.schema == (path.size() > 1 ? path[path.size() - 2] : names.schema) &&
            routine.name == path.back())
          candidates.push_back(routine);
      }
      const auto usable = [](const auto &routine) {
        return routine.maxArguments == 0 &&
            (routine.kind == RoutineKind::TriggerFunction || routine.kind == RoutineKind::Unknown);
      };
      if (!candidates.empty() && std::none_of(candidates.begin(), candidates.end(), usable))
        c.report(DiagnosticCode::InvalidQueryShape, native->functionOrigin,
                 "trigger target must be a zero-argument function returning trigger");
      const auto builtin = builtinOperator(c.dialect, native->function, {}, 0);
      if (candidates.empty() && (!builtin || builtin->kind != RoutineKind::TriggerFunction) &&
          catalog && catalog->routineLookupComplete(names, native->function, false))
        c.report(DiagnosticCode::UnknownRoutine, native->functionOrigin,
                 "PostgreSQL trigger function not found in supplied catalog");
    }
    if (trigger.drop && trigger.target.empty())
      c.report(DiagnosticCode::InvalidQueryShape, origin, "DROP TRIGGER requires its owning relation");
    trigger.postgres = std::move(native);
  }

auto Lowering::lateralInputs(const Statement &s, RelationId root, std::size_t built) -> Visible {
    Visible inputs;
    std::vector<RelationId> work{root};
    while (!work.empty()) {
      checkStop(c);
      const auto id = work.back();
      work.pop_back();
      const auto &relation = s.relations.at(id - 1);
      if (relation.left) {
        work.push_back(relation.right);
        work.push_back(relation.left);
      } else {
        if (relation.table >= built) limit("lateral scope references an unbound input");
        inputs.push_back(relation.table);
      }
    }
    return inputs;
  }

void Lowering::validateRowSourceArgument(const ModelStatement &query, ExprId root,
                                 const std::unordered_set<std::size_t> &forbiddenTables,
                                 std::string_view operation) {
    const auto refersToLeft = [&](const auto &binding) {
      return binding && binding->scope == query.id && forbiddenTables.count(binding->table);
    };
    const auto checkCorrelation = [&](const ModelExpression &value) {
      if (refersToLeft(value.binding) || refersToLeft(value.extraOrEmpty().rowBinding) ||
          std::any_of(value.extraOrEmpty().coalescedBindings.begin(), value.extraOrEmpty().coalescedBindings.end(),
                      [&](const auto &binding) { return binding.scope == query.id && forbiddenTables.count(binding.table); }))
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "RIGHT or FULL JOIN cannot correlate UNNEST with its left input");
    };
    std::vector<QueryId> nested;
    std::vector<ExprId> work{root};
    while (!work.empty()) {
      checkStop(c);
      const auto &value = query.expressions.at(work.back());
      work.pop_back();
      checkCorrelation(value);
      if (!forbiddenTables.empty() && value.query) nested.push_back(value.query);
      const auto kind = callKind(value, c.dialect);
      if (value.kind == ExprKind::Window || kind == RoutineKind::Aggregate || kind == RoutineKind::Window)
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 std::string(operation) + " arguments cannot contain aggregate or window functions");
      work.insert(work.end(), value.operands.begin(), value.operands.end());
    }
    std::unordered_set<QueryId> seen;
    while (!nested.empty()) {
      checkStop(c);
      const auto id = nested.back();
      nested.pop_back();
      if (!id || id > c.model.queries.size() || id == query.id || !seen.insert(id).second) continue;
      const auto &scope = c.model.queries.at(id - 1);
      for (const auto &value : scope.expressions) {
        checkStop(c);
        checkCorrelation(value);
        if (value.query) nested.push_back(value.query);
      }
      for (const auto &table : scope.tables) {
        checkStop(c);
        if (table.query) nested.push_back(table.query);
      }
      if (scope.setOperation) {
        nested.push_back(scope.setOperation->left);
        nested.push_back(scope.setOperation->right);
      }
    }
  }

auto Lowering::earlyRowSourceType(const ModelStatement &query, ExprId id, std::size_t depth) -> SqlType {
    if (depth >= 32) return {};
    checkStop(c);
    const auto &value = query.expressions.at(id);
    if (value.sqlType) return c.model.types.get(value.sqlType);
    if (value.kind == ExprKind::NamedArgument) return earlyRowSourceType(query, value.operands.front(), depth + 1);
    const bool google = dialectSemanticTraits(c.dialect).isGoogleSql;
    const bool spark = dialectSemanticTraits(c.dialect).isSparkSql;
    const bool redshift = c.options.extension == SqlExtension::Redshift;
    if (google && value.query && c.model.queries.at(value.query - 1).googleSqlValueTable &&
        (value.kind == ExprKind::Subquery || value.kind == ExprKind::ArrayConstructor)) {
      auto type = googleSqlEarlyValueType(c.model.queries.at(value.query - 1), depth + 1);
      if (value.kind == ExprKind::ArrayConstructor && !type.arrayDimensions) ++type.arrayDimensions;
      return type;
    }
    if (value.castType) {
      const auto type = resolveDeclaredType(*value.castType,
          (google || spark || redshift || c.options.extension == SqlExtension::SapAse ||
           c.options.extension == SqlExtension::Yellowbrick) ?
              activeProfile() : referenceEngineProfile(CoreReferenceEngine::Trino), TypeUse::Cast);
      if (type.error.empty()) return type.type;
      return {};
    }
    if (redshift && value.kind == ExprKind::Call && !value.routineResolved) {
      const auto op = builtinOperator(activeProfile(), value.name, value.nameQuoted, value.argumentCount());
      if (op && op->nativeProfile == SqlExtension::Redshift && op->nativeResult) return *op->nativeResult;
    }
    if (redshift && value.kind == ExprKind::Subscript && !value.operands.empty()) {
      auto type = earlyRowSourceType(query, value.operands.front(), depth + 1);
      if (type.flavor != "redshift-super") return {};
      type.nullability = Nullability::Nullable;
      return type;
    }
    const auto trinoField = [&](SqlType type, const std::string &name) -> SqlType {
      if (type.arrayDimensions || !type.structured || type.structured->kind != StructuredTypeKind::Row) return {};
      const auto &shape = *type.structured;
      const auto sameName = [&](const auto &actual) { return asciiUpper(actual) == asciiUpper(name); };
      const auto field = std::find_if(shape.names.begin(), shape.names.end(), sameName);
      if (field == shape.names.end() || std::any_of(std::next(field), shape.names.end(), sameName)) return {};
      return shape.fields.at(static_cast<std::size_t>(field - shape.names.begin()));
    };
    if (value.kind == ExprKind::TrinoRowField)
      return trinoField(earlyRowSourceType(query, value.operands.front(), depth + 1), value.name.front());
    if (dialectSemanticTraits(c.dialect).isTrino && value.kind == ExprKind::Subscript) {
      auto type = earlyRowSourceType(query, value.operands.front(), depth + 1);
      if (type.arrayDimensions) {
        --type.arrayDimensions;
        return type;
      }
      if (!type.structured) return {};
      const auto &shape = *type.structured;
      if (shape.kind == StructuredTypeKind::Map) return shape.fields.at(1);
      const auto &index = query.expressions.at(value.operands.at(1));
      if (index.kind != ExprKind::Number) return {};
      std::size_t position = 0;
      const auto *end = index.value.data() + index.value.size();
      const auto parsed = std::from_chars(index.value.data(), end, position);
      if (parsed.ec != std::errc{} || parsed.ptr != end || !position || position > shape.fields.size()) return {};
      return shape.fields[position - 1];
    }
    if (value.binding && value.binding->scope == query.id) {
      const auto &binding = *value.binding;
      const auto &definition = query.tables.at(binding.table).definition;
      if (definition && binding.column < definition->columns.size()) {
        const auto &column = definition->columns[binding.column];
        auto type = column.sqlType ? *column.sqlType : categoryType(column.type);
        if (value.dialectOrEmpty().redshiftSuperColumnParts) type.nullability = Nullability::Nullable;
        if (value.dialectOrEmpty().trinoRowColumnParts)
          for (std::size_t i = value.dialectOrEmpty().trinoRowColumnParts; i < value.name.size(); ++i)
            type = trinoField(std::move(type), value.name[i]);
        return type;
      }
    }
    if (value.kind == ExprKind::Row) {
      auto shape = std::make_shared<StructuredSqlType>();
      shape->kind = StructuredTypeKind::Row;
      if (google || spark) shape->names = value.name;
      shape->names.resize(value.operands.size());
      for (const auto field : value.operands) shape->fields.push_back(earlyRowSourceType(query, field, depth + 1));
      SqlType row;
      row.structured = std::move(shape);
      return row;
    }
    if (spark && value.kind == ExprKind::Call && value.name.size() == 1 &&
        (asciiUpper(value.name.front()) == "MAP" || asciiUpper(value.name.front()) == "NAMED_STRUCT")) {
      std::vector<SqlType> arguments;
      for (const auto item : value.operands) arguments.push_back(earlyRowSourceType(query, item, depth + 1));
      return sparkConstructedType(query, value, arguments).value_or(SqlType{});
    }
    if (!google && !spark && trinoMapConstructor(value)) {
      if (!value.operands.empty() && value.operands.size() != 2) return {};
      auto shape = std::make_shared<StructuredSqlType>();
      shape->kind = StructuredTypeKind::Map;
      for (const auto operand : value.operands) {
        auto field = earlyRowSourceType(query, operand, depth + 1);
        if (field.arrayDimensions) --field.arrayDimensions;
        else field = {};
        shape->fields.push_back(std::move(field));
      }
      shape->fields.resize(2);
      SqlType map;
      map.structured = std::move(shape);
      return map;
    }
    if (dialectSemanticTraits(c.dialect).isTrino && (value.kind == ExprKind::Case ||
        (value.kind == ExprKind::Call && value.name.size() == 1 && asciiUpper(value.name.front()) == "COALESCE"))) {
      std::vector<ExprId> branches;
      if (value.kind == ExprKind::Case && !value.operands.empty()) {
        for (std::size_t i = value.value == "simple" ? 2 : 1; i + 1 < value.operands.size(); i += 2)
          branches.push_back(value.operands[i]);
        branches.push_back(value.operands.back());
      } else branches = value.operands;
      std::shared_ptr<StructuredSqlType> shape;
      for (const auto branch : branches) {
        auto type = earlyRowSourceType(query, branch, depth + 1);
        if (type.family == TypeFamily::Null && !type.arrayDimensions) continue;
        if (!type.structured || type.structured->kind != StructuredTypeKind::Row || type.arrayDimensions) return {};
        if (!shape) {
          shape = std::make_shared<StructuredSqlType>(*type.structured);
          continue;
        }
        const auto &other = *type.structured;
        if (shape->fields.size() != other.fields.size()) return {};
        for (std::size_t i = 0; i < shape->fields.size(); ++i) {
          if (i < shape->names.size() && (i >= other.names.size() ||
              asciiUpper(shape->names[i]) != asciiUpper(other.names[i]))) shape->names[i].clear();
          auto &field = shape->fields[i];
          if (field != other.fields[i] && !trinoWidenIntegers(field, other.fields[i])) field = {};
        }
      }
      SqlType result;
      result.structured = std::move(shape);
      return result;
    }
    if (value.kind == ExprKind::ArrayConstructor && !value.query) {
      std::optional<SqlType> element;
      for (const auto item : value.operands) {
        auto type = earlyRowSourceType(query, item, depth + 1);
        if (type.family == TypeFamily::Null && !type.arrayDimensions) continue;
        if (!type.structured && !type.arrayDimensions && type.family == TypeFamily::Unknown && type.opaqueName.empty())
          return {};
        if (!element) element = std::move(type);
        else if (trinoWidenIntegers(*element, type)) continue;
        else if (element->arrayDimensions != type.arrayDimensions ||
                 bool(element->structured) != bool(type.structured) ||
                 (element->structured && (element->structured->kind != type.structured->kind ||
                                          element->structured->names != type.structured->names)))
          return {};
      }
      auto array = element.value_or(categoryType(google ? ValueType::Integer : ValueType::Null));
      if (!element && google) array.bits = 64;
      ++array.arrayDimensions;
      return array;
    }
    switch (value.kind) {
    case ExprKind::Number:
      if (spark) return sparkNumericType(value.value, c.options.extension == SqlExtension::Hive).type;
      if (google) {
        SqlType type;
        type.family = googleSqlIntegerToken(value.value) ? TypeFamily::Integer : TypeFamily::Floating;
        type.bits = 64;
        return type;
      }
      return value.value.find_first_not_of("0123456789") == std::string::npos
          ? trinoIntegerLiteralType(value.value) : categoryType(ValueType::Decimal);
    case ExprKind::Unary:
      if ((value.value == "-" || value.value == "+") && value.operands.size() == 1) {
        const auto &operand = query.expressions.at(value.operands.front());
        if (google || spark) return earlyRowSourceType(query, value.operands.front(), depth + 1);
        if (operand.kind == ExprKind::Number &&
            operand.value.find_first_not_of("0123456789") == std::string::npos)
          return trinoIntegerLiteralType(operand.value, value.value == "-");
      }
      return categoryType(value.type);
    case ExprKind::String: return categoryType(ValueType::String);
    case ExprKind::Boolean: return categoryType(ValueType::Boolean);
    case ExprKind::BinaryLiteral: return categoryType(ValueType::Binary);
    case ExprKind::Null: return categoryType(ValueType::Null);
    default: return categoryType(value.type);
    }
  }

auto Lowering::googleSqlValueFields(
      const ModelStatement &query, GoogleSqlValueTableSyntax syntax, const Visible &visible, const Shape &shape) -> std::shared_ptr<const ModelGoogleSqlValueTable> {
    auto result = std::make_shared<ModelGoogleSqlValueTable>();
    result->syntax = syntax;
    const auto append = [&](ModelGoogleSqlValueTable::Field field) {
      if (result->fields.size() >= c.options.limits.columnsPerQuery)
        limit("GoogleSQL value table field limit exceeded");
      chargeColumns(1);
      result->fields.push_back(std::move(field));
    };
    for (const auto &projection : query.projections) {
      checkStop(c);
      const auto &expression = query.expressions.at(projection.expression);
      if (expression.kind != ExprKind::Star) {
        auto name = projection.alias;
        if (name.empty() && expression.kind == ExprKind::Name && !expression.name.empty()) name = expression.name.back();
        append({std::move(name), projection.expression, {}});
        continue;
      }
      if (expression.name.empty()) {
        result->arityKnown &= shape.arityKnown;
        for (const auto &column : shape.columns)
          if (!column.hidden) append({column.name, 0, column.bindings});
      } else {
        const std::vector<std::string> qualifier(expression.name.begin(), expression.name.end() - 1);
        bool found = false;
        for (const auto index : visible) {
          checkStop(c);
          if (!matchesTable(query, index, qualifier)) continue;
          const auto &table = query.tables[index];
          found = true;
          result->arityKnown &= table.definition && table.definition->arityKnown;
          if (!table.definition) continue;
          for (std::size_t i = 0; i < table.definition->columns.size(); ++i) {
            const auto &column = table.definition->columns[i];
            if (column.hidden || (table.googleSqlUnnest && table.googleSqlUnnest->offsetColumn == i)) continue;
            append({column.name, 0, {{index, i, query.id}}});
          }
        }
        result->arityKnown &= found;
      }
    }
    if (syntax.mode == GoogleSqlSelectAs::Value && result->arityKnown && result->fields.size() != 1)
      c.report(DiagnosticCode::InvalidQueryShape, syntax.origin, "GoogleSQL SELECT AS VALUE requires exactly one output column");
    return result;
  }

auto Lowering::googleSqlEarlyValueType(const ModelStatement &query, std::size_t depth) -> SqlType {
    if (!query.googleSqlValueTable || depth >= 32) return {};
    checkStop(c);
    if (query.setOperation)
      return googleSqlEarlyValueType(c.model.queries.at(query.setOperation->left - 1), depth + 1);
    const auto &table = *query.googleSqlValueTable;
    if (!table.arityKnown) return {};
    const auto earlyType = [&](const ModelGoogleSqlValueTable::Field &field) {
      if (field.expression) return earlyRowSourceType(query, field.expression, depth + 1);
      if (field.bindings.empty()) return SqlType{};
      const auto &binding = field.bindings.front();
      const auto &definition = query.tables.at(binding.table).definition;
      if (!definition || binding.column >= definition->columns.size()) return SqlType{};
      const auto &column = definition->columns[binding.column];
      return column.sqlType ? *column.sqlType : categoryType(column.type);
    };
    if (table.syntax.mode == GoogleSqlSelectAs::Value)
      return table.fields.size() == 1 ? earlyType(table.fields.front()) : SqlType{};
    auto row = std::make_shared<StructuredSqlType>();
    row->kind = StructuredTypeKind::Row;
    for (const auto &field : table.fields) {
      row->names.push_back(field.name);
      row->fields.push_back(earlyType(field));
    }
    SqlType type;
    type.structured = std::move(row);
    return type;
  }

void Lowering::bindSparkGenerator(ModelStatement &query, const Statement &statement, const TableSource &table,
                            ModelTable &output, const std::unordered_map<ExprId, ExprId> &ids, std::size_t tableOffset,
                            const Ctes &ctes, const Frames &outer, PendingExpressions &pendingQueries) {
    const auto &source = *table.sparkGenerator;
    const auto site = source.site == SparkGeneratorSite::LateralView ? "LATERAL VIEW" : "table-valued function";
    auto view = std::make_shared<ModelSparkGenerator>();
    view->syntax = {qualified(c, source.function), source.kind, source.site, source.arguments, source.outer,
                    source.outerFunction, source.origin};
    view->argumentTables = lateralTableInputs(statement, table, query.tables.size() - tableOffset);
    for (auto &index : view->argumentTables) index += tableOffset;
    const auto shape = shapeForTables(query, view->argumentTables);
    for (auto &argument : view->syntax.arguments) {
      argument = ids.at(argument);
      bind(query, argument, view->argumentTables, false, ctes, outer, pendingQueries, shape);
      validateRowSourceArgument(query, argument, {}, site);
    }
    TableDefinition definition;
    definition.name = output.alias;
    definition.complete = definition.arityKnown = false;
    if (view->syntax.kind != SparkGeneratorKind::Custom) {
      std::vector<SqlType> arguments;
      arguments.reserve(view->syntax.arguments.size());
      for (const auto argument : view->syntax.arguments) arguments.push_back(earlyRowSourceType(query, argument));
      if (auto columns = sparkGeneratorColumns(query, view->syntax, arguments, c.options.extension)) {
        if (columns->size() > c.options.limits.columnsPerQuery) limit("row generator output column limit exceeded");
        definition.columns = std::move(*columns);
        definition.complete = definition.arityKnown = true;
      }
    } else {
      const auto &name = view->syntax.function;
      const auto &arguments = view->syntax.arguments;
      const auto named = namedActuals(query, arguments);
      const auto builtin = builtinOperator(c.dialect, name, {}, arguments.size());
      const auto candidates = catalog ? catalog->findRoutines(names, name, false) : std::vector<RoutineDefinition>{};
      const RoutineDefinition *selected = nullptr;
      std::size_t matches = 0;
      bool knownTableFunction = false, matchingArity = false, uncertain = false;
      for (const auto &routine : candidates) {
        checkStop(c);
        uncertain |= routine.kind == RoutineKind::Unknown;
        if (routine.kind != RoutineKind::TableFunction) continue;
        knownTableFunction = true;
        if (arguments.size() < routine.minArguments || (!routine.variadic && arguments.size() > routine.maxArguments))
          continue;
        matchingArity = true;
        if (!namedActualsMatch(routine, named)) continue;
        ++matches;
        selected = &routine;
      }
      if (matches == 1 && selected->tableResult) {
        definition = *selected->tableResult;
        definition.name = output.alias;
      } else if (!matches && !uncertain) {
        if (knownTableFunction)
          c.report(matchingArity ? DiagnosticCode::RoutineArgumentName : DiagnosticCode::RoutineArgumentCount,
                   source.origin, "row generator arguments do not match the table function");
        else if ((builtin && builtin->kind != RoutineKind::TableFunction) || !candidates.empty())
          c.report(DiagnosticCode::InvalidQueryShape, source.origin, "row source requires a table-valued function");
        else if (catalog && catalog->routineLookupComplete(names, name, false))
          c.report(DiagnosticCode::UnknownRoutine, source.origin, "row generator is absent from the catalog");
      }
    }
    output.columnAliases = qualified(c, table.columnAliases);
    if (!output.columnAliases.empty()) {
      if (definition.arityKnown && definition.columns.size() != output.columnAliases.size()) {
        if (view->syntax.kind == SparkGeneratorKind::Custom)
          c.report(DiagnosticCode::InvalidQueryShape, source.origin, "row generator output alias count does not match its function");
        definition.columns.clear();
        definition.complete = definition.arityKnown = false;
      }
      if (!definition.arityKnown) {
        definition.columns.resize(output.columnAliases.size());
        definition.complete = definition.arityKnown = true;
      }
      for (std::size_t column = 0; column < output.columnAliases.size(); ++column)
        definition.columns[column].name = output.columnAliases[column];
    }
    chargeColumns(definition.columns.size());
    output.definition = std::make_shared<const TableDefinition>(std::move(definition));
    output.sparkGenerator = std::move(view);
  }

void Lowering::bindRedshiftSuperSource(ModelStatement &query, const Statement &statement, const TableSource &table,
                               ModelTable &output, ExprId input, std::size_t tableOffset,
                               const Ctes &ctes, const Frames &outer, PendingExpressions &pendingQueries) {
    const auto &source = *table.redshiftSuperSource;
    auto row = std::make_shared<ModelRedshiftSuperSource>();
    auto &syntax = row->syntax;
    syntax.kind = source.kind;
    syntax.input = input;
    syntax.withOffset = source.withOffset;
    syntax.origin = output.sourceNameOrigin = source.origin;
    syntax.valueName = identifier(c, *source.valueName);
    if (source.keyName) syntax.keyName = identifier(c, *source.keyName);
    else if (source.withOffset) syntax.keyName = "offset_col";
    const bool object = source.kind == RedshiftSuperSourceKind::ObjectUnpivot;
    row->argumentTables = lateralTableInputs(statement, table, query.tables.size() - tableOffset);
    for (auto &index : row->argumentTables) index += tableOffset;
    bind(query, input, row->argumentTables, false, ctes, outer, pendingQueries,
         shapeForTables(query, row->argumentTables));
    validateRowSourceArgument(query, input, {}, "Redshift SUPER row source");
    const auto &argument = query.expressions.at(input);
    const auto argumentType = earlyRowSourceType(query, input);
    if (argument.kind == ExprKind::Star || argumentType.arrayDimensions ||
        (argumentType.flavor != "redshift-super" && argumentType.family != TypeFamily::Null &&
         (argumentType.family != TypeFamily::Unknown || !argumentType.opaqueName.empty())))
      c.report(DiagnosticCode::InvalidQueryShape, argument.origin, "Redshift SUPER row source requires a SUPER expression");

    std::vector<ExprId> work{input};
    std::unordered_set<ExprId> seen;
    while (!work.empty()) {
      checkStop(c);
      const auto id = work.back();
      work.pop_back();
      if (!seen.insert(id).second) continue;
      const auto &value = query.expressions.at(id);
      work.insert(work.end(), value.operands.begin(), value.operands.end());
      if (!value.binding) continue;
      const auto &binding = *value.binding;
      const ModelStatement *owner = binding.scope == query.id ? &query : nullptr;
      if (!owner)
        for (auto frame = outer.rbegin(); frame != outer.rend(); ++frame)
          if (frame->query->id == binding.scope) {
            owner = frame->query;
            break;
          }
      if (!owner || binding.table >= owner->tables.size()) continue;
      const auto &reference = owner->tables[binding.table];
      const auto *set = reference.query && reference.query <= c.model.queries.size()
          ? &c.model.at(reference.query - 1).setOperation : nullptr;
      if (reference.workingTableOf || (set && *set && (*set)->recursive))
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "Redshift cannot expand SUPER values produced by a recursive CTE");
      if (object && owner != &query && reference.redshiftSuperSource &&
          reference.redshiftSuperSource->syntax.kind == RedshiftSuperSourceKind::ObjectUnpivot)
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "Redshift object unpivot cannot reference an object-unpivot value from an outer query");
    }

    TableDefinition definition;
    definition.name = output.alias;
    const auto addColumn = [&](const std::string &name, SqlType type) {
      definition.columns.push_back({name, valueCategory(type), std::make_shared<const SqlType>(std::move(type))});
    };
    auto superType = catalogTypeFromText(activeProfile(), "SUPER").value_or(SqlType{});
    superType.nullability = Nullability::Nullable;
    addColumn(*syntax.valueName, std::move(superType));
    if (syntax.keyName) {
      if (columnEquals(*syntax.keyName, *syntax.valueName))
        c.report(DiagnosticCode::DuplicateAlias, source.keyName ? source.keyName->range : source.origin,
                 "Redshift SUPER element and position names must differ");
      addColumn(*syntax.keyName, categoryType(object ? ValueType::String : ValueType::Integer, Nullability::NotNull));
    }
    chargeColumns(definition.columns.size());
    output.definition = std::make_shared<const TableDefinition>(std::move(definition));
    output.redshiftSuperSource = std::move(row);
  }

void Lowering::bindGoogleSqlUnnest(ModelStatement &query, const Statement &statement, const TableSource &table,
                           ModelTable &output, ExprId argument, std::size_t tableOffset,
                           const Ctes &ctes, const Frames &outer, PendingExpressions &pendingQueries) {
    const auto &source = *table.googleSqlUnnest;
    auto unnest = std::make_shared<ModelGoogleSqlUnnest>();
    auto &syntax = unnest->syntax;
    syntax.expression = argument;
    syntax.withOffset = source.withOffset;
    syntax.implicit = source.implicit;
    syntax.origin = source.origin;
    if (source.offsetAlias) syntax.offsetAlias = identifier(c, *source.offsetAlias);
    unnest->argumentTables = lateralTableInputs(statement, table, query.tables.size() - tableOffset);
    for (auto &index : unnest->argumentTables) index += tableOffset;
    bind(query, argument, unnest->argumentTables, false, ctes, outer, pendingQueries,
         shapeForTables(query, unnest->argumentTables));
    std::unordered_set<std::size_t> forbidden;
    if (table.lateralLeft && (table.join == JoinKind::Right || table.join == JoinKind::Full))
      for (const auto left : lateralInputs(statement, table.lateralLeft, query.tables.size() - tableOffset))
        forbidden.insert(left + tableOffset);
    validateRowSourceArgument(query, argument, forbidden);
    auto input = earlyRowSourceType(query, argument);
    TableDefinition definition;
    definition.name = output.alias;
    definition.complete = definition.arityKnown = input.arrayDimensions == 1 &&
        (input.family != TypeFamily::Unknown || input.structured || !input.opaqueName.empty());
    const auto addColumn = [&](std::string name, SqlType type, bool notNull = false) {
      if (definition.columns.size() >= c.options.limits.columnsPerQuery) limit("GoogleSQL UNNEST output column limit exceeded");
      definition.columns.push_back({std::move(name), valueCategory(type),
          std::make_shared<const SqlType>(std::move(type)), notNull});
    };
    if (input.arrayDimensions == 1) --input.arrayDimensions;
    else input = {};
    if (input.structured && input.structured->kind == StructuredTypeKind::Row) {
      unnest->structElement = true;
      for (std::size_t i = 0; i < input.structured->fields.size(); ++i)
        addColumn(input.structured->names[i], input.structured->fields[i]);
    } else {
      addColumn(output.alias, std::move(input));
    }
    if (syntax.withOffset) {
      const auto offset = syntax.offsetAlias.value_or("offset");
      if (!output.alias.empty() && columnEquals(offset, output.alias))
        c.report(DiagnosticCode::DuplicateAlias, source.offsetAlias ? source.offsetAlias->range : source.origin,
                 "UNNEST element and offset aliases must differ");
      unnest->offsetColumn = definition.columns.size();
      auto offsetType = categoryType(ValueType::Integer, Nullability::NotNull);
      offsetType.bits = 64;
      offsetType.unsignedInteger = false;
      addColumn(offset, std::move(offsetType), true);
    }
    chargeColumns(definition.columns.size());
    output.definition = std::make_shared<const TableDefinition>(std::move(definition));
    output.googleSqlUnnest = std::move(unnest);
  }

auto Lowering::derbyTableFunctionOutput(ModelExpression &call) -> TableDefinition {
    TableDefinition result;
    result.name = call.name.back();
    call.routineKind = RoutineKind::TableFunction;
    if (call.name.size() == 2 && call.name.front() == "SYSCS_DIAG" && call.name.back() == "SPACE_TABLE") {
      static constexpr std::pair<const char *, const char *> columns[] = {
          {"CONGLOMERATENAME", "VARCHAR(128)"}, {"ISINDEX", "SMALLINT"}, {"NUMALLOCATEDPAGES", "BIGINT"},
          {"NUMFREEPAGES", "BIGINT"}, {"NUMUNFILLEDPAGES", "BIGINT"}, {"PAGESIZE", "INTEGER"},
          {"ESTIMSPACESAVING", "BIGINT"}, {"TABLEID", "CHAR(36)"},
      };
      if (call.operands.size() > 2)
        c.report(DiagnosticCode::RoutineArgumentCount, call.origin, "Derby SPACE_TABLE expects zero to two arguments");
      for (const auto &[column, spelling] : columns) {
        auto type = catalogTypeFromText(derbySemanticDialect(), spelling).value_or(SqlType{});
        const auto notNull = std::string_view(column) != "CONGLOMERATENAME";
        type.nullability = notNull ? Nullability::NotNull : Nullability::Nullable;
        result.columns.push_back({column, valueCategory(type), std::make_shared<const SqlType>(std::move(type)), notNull});
      }
      return result;
    }
    if (catalog) {
      const auto signatures = catalog->findRoutines(names, call.name, false);
      const RoutineDefinition *match = nullptr;
      for (const auto &routine : signatures) {
        checkStop(c);
        if (routine.minArguments > call.operands.size() ||
            (!routine.variadic && call.operands.size() > routine.maxArguments)) continue;
        if (match) {
          match = nullptr;
          break;
        }
        match = &routine;
      }
      if (match && match->tableResult) return *match->tableResult;
      if (match && match->kind == RoutineKind::Scalar)
        c.report(DiagnosticCode::InvalidQueryShape, call.origin, "Derby TABLE requires a table-valued function");
      else if (signatures.empty() && catalog->routineLookupComplete(names, call.name, false))
        c.report(DiagnosticCode::UnknownRoutine, call.origin, "Derby table function was not found in the current catalog");
    }
    result.complete = result.arityKnown = false;
    return result;
  }

auto Lowering::firebirdProcedureOutput(const std::vector<std::string> &name,
                                                         std::size_t arguments, SourceRange origin, bool explicitCall) -> std::optional<TableDefinition> {
    if (name.empty() || name.size() > 2) return {};
    const auto package = name.size() == 2 ? name.front() : std::string{};
    const auto declared = std::find_if(names.routines.rbegin(), names.routines.rend(), [&](const auto &routine) {
      return routine.procedure && routine.name == name.back() && routine.packageName == package;
    });
    const auto available = declared != names.routines.rend() || !catalog
        ? std::vector<RoutineDefinition>{} : catalog->findRoutines(names, name, true);
    const auto *signature = declared != names.routines.rend() ? &*declared :
        available.size() == 1 ? &available.front() : nullptr;
    if (!signature && !explicitCall) return {};
    if (signature) {
      if (signature->kind == RoutineKind::Procedure)
        c.report(DiagnosticCode::InvalidQueryShape, origin,
                 "Firebird FROM requires a selectable stored procedure with SUSPEND");
      else if (arguments < signature->minArguments || arguments > signature->maxArguments)
        c.report(DiagnosticCode::RoutineArgumentCount, origin, "argument count does not match the Firebird procedure signature");
      if (signature->tableResult) return *signature->tableResult;
    } else if (catalog && catalog->routineLookupComplete(names, name, true)) {
      c.report(DiagnosticCode::UnknownRoutine, origin, "Firebird procedure not found in the current catalog");
    }
    TableDefinition shape;
    shape.name = name.back();
    shape.complete = shape.arityKnown = false;
    return shape;
  }

auto Lowering::postgresFunctionOutput(const ModelSelect &query, const ModelTable &table,
                                         ModelPostgresTableFunction &function) -> TableDefinition {
    TableDefinition result;
    result.name = table.alias;
    for (const auto &member : function.members) {
      checkStop(c);
      const auto &call = query.expressions.at(member.call);
      if (call.kind == ExprKind::PostgresMultiUnnest) {
        for (const auto argument : call.operands) {
          const auto &array = query.expressions.at(argument);
          const auto simpleArray = [&] {
            if (array.castType) {
              const auto type = resolveDeclaredType(*array.castType, c.dialect).type;
              return type.arrayDimensions && type.opaqueName.empty() && type.family != TypeFamily::Unknown;
            }
            if (array.binding && array.binding->scope == query.id) {
              const auto &bound = query.tables.at(array.binding->table).definition;
              const auto type = bound ? bound->columns.at(array.binding->column).sqlType : nullptr;
              return type && type->arrayDimensions && type->opaqueName.empty() && type->family != TypeFamily::Unknown;
            }
            return array.kind == ExprKind::ArrayConstructor && !array.query &&
                std::all_of(array.operands.begin(), array.operands.end(), [&](ExprId item) {
                  const auto kind = query.expressions.at(item).kind;
                  return kind == ExprKind::Number || kind == ExprKind::String || kind == ExprKind::Boolean || kind == ExprKind::Null;
                });
          };
          // Composite arrays can expose more than one output field. Leave
          // arity unverified when the element domain is unavailable.
          if (!simpleArray()) result.complete = result.arityKnown = false;
          if (result.columns.size() >= c.options.limits.columnsPerQuery)
            limit("multiple-array UNNEST output column limit exceeded");
          function.arrayOutputArguments.emplace_back(result.columns.size(), argument);
          result.columns.push_back({"unnest", ValueType::Unknown});
        }
        continue;
      }
      const auto kind = callKind(call, c.dialect);
      if (kind == RoutineKind::Aggregate || kind == RoutineKind::Window ||
          kind == RoutineKind::Procedure)
        c.report(DiagnosticCode::InvalidQueryShape, call.origin,
                 "an aggregate, window function or procedure cannot be used as a FROM function");
      const auto count = call.operands.size();
      const auto named = namedActuals(query, call.operands);
      std::vector<RoutineDefinition> candidates;
      const auto *script = c.options.extension == SqlExtension::DuckDb
          ? dynamic_cast<const ScriptContext *>(catalog) : nullptr;
      const auto macro = script ? script->duckDbMacro(names, call.name, true) : nullptr;
      if (catalog)
        for (auto &candidate : catalog->findRoutines(names, call.name, false)) {
          checkStop(c);
          if (count >= candidate.minArguments && (candidate.variadic || count <= candidate.maxArguments) &&
              namedActualsMatch(candidate, named))
            candidates.push_back(std::move(candidate));
        }
      auto *shape = macro ? macro->tableResult.get() :
          candidates.size() == 1 ? candidates.front().tableResult.get() : nullptr;
      const auto builtin = call.routineResolved && call.extraOrEmpty().routineSchema != "pg_catalog"
          ? std::optional<OperatorInfo>{}
          : builtinOperator(activeProfile(), call.name, call.nameQuoted, count);
      if (!shape && builtin && builtin->nativeTableResult &&
          call.routineResolved && call.extraOrEmpty().routineSchema == "pg_catalog")
        shape = builtin->nativeTableResult(c.options);
      const bool knownScalar = !shape && ((builtin && builtin->kind == RoutineKind::Scalar) ||
          ((call.extraOrEmpty().routineType || kind == RoutineKind::Scalar) &&
           (call.type != ValueType::Unknown || (call.extraOrEmpty().routineType && call.extraOrEmpty().routineType->family != TypeFamily::Unknown))));
      if (!member.columns.empty()) {
        if (shape || knownScalar)
          c.report(DiagnosticCode::InvalidQueryShape, member.columns.front().origin,
                   "a column definition list applies to a function returning anonymous record");
        std::set<std::string> fields;
        for (const auto &column : member.columns) {
          checkStop(c);
          if (!fields.insert(column.name).second)
            c.report(DiagnosticCode::DuplicateAlias, column.origin,
                     "duplicate function output column: " + column.name);
          auto type = resolveDeclaredType(column.type, c.dialect);
          if (!type.error.empty())
            c.report(DiagnosticCode::InvalidQueryShape, column.type.origin, type.error);
          result.columns.push_back({column.name, valueCategory(type.type),
                                     std::make_shared<const SqlType>(std::move(type.type))});
        }
      } else if (shape) {
        result.columns.insert(result.columns.end(), shape->columns.begin(), shape->columns.end());
        result.complete &= shape->complete;
        result.arityKnown &= shape->arityKnown;
      } else if (knownScalar || (builtin && builtin->kind == RoutineKind::TableFunction)) {
        const auto field = function.rowsFrom ? call.name.back() : table.alias;
        const auto type = call.type != ValueType::Unknown || !builtin ? call.type : builtin->fixedResult;
        result.columns.push_back({field, type, call.extraOrEmpty().routineType});
      } else {
        result.complete = false;
        result.arityKnown = false;
      }
      if (result.columns.size() > c.options.limits.columnsPerQuery)
        limit("function output column limit exceeded");
    }
    if (function.withOrdinality) {
      auto type = categoryType(ValueType::Integer);
      type.bits = 64;
      type.nullability = Nullability::NotNull;
      result.columns.push_back({"ordinality", ValueType::Integer,
                                std::make_shared<const SqlType>(std::move(type)), true});
    }
    return result;
  }

auto Lowering::sqlServerFunctionOutput(const ModelSelect &m, const ModelTable &table,
                                          const ModelSqlServerTableFunction &function, SourceRange origin) -> TableDefinition {
    TableDefinition output;
    output.name = table.alias.empty() ? table.name.back() : table.alias;
    using Kind = SqlServerRowFunction;
    const auto count = function.arguments.size();
    if (function.kind == Kind::XmlNodes) {
      if (count != 1)
        c.report(DiagnosticCode::RoutineArgumentCount, origin, "the XML nodes method requires one XQuery argument");
      else {
        const auto &argument = m.expressions.at(function.arguments.front());
        if (argument.kind != ExprKind::String)
          c.report(DiagnosticCode::InvalidQueryShape, argument.origin,
                   "the XML nodes method's XQuery argument must be a string literal");
      }
      if (!m.context.sqlServerQuotedIdentifier.value_or(c.options.tsqlQuotedIdentifier()))
        c.report(DiagnosticCode::InvalidQueryShape, origin, "the XML nodes method requires SET QUOTED_IDENTIFIER ON");
      const auto &receiver = m.expressions.at(function.xmlReceiver);
      auto type = c.model.types.get(receiver.sqlType);
      if (receiver.sqlServerOrEmpty().scalar && m.context.sqlServerScalars &&
          *receiver.sqlServerOrEmpty().scalar < m.context.sqlServerScalars->size()) {
        if (const auto &declared = m.context.sqlServerScalars->at(*receiver.sqlServerOrEmpty().scalar).type) type = *declared;
      }
      if (receiver.localSymbol) {
        const auto local = std::find_if(m.context.localSymbols().begin(), m.context.localSymbols().end(),
            [&](const auto &symbol) { return symbol.symbol == receiver.localSymbol; });
        if (local != m.context.localSymbols().end() && local->sqlType) type = *local->sqlType;
      }
      const auto owner = sqlServerMethodOwner(type.opaqueName);
      if (owner != SqlServerMethodOwner::Xml) type = {};
      type.opaqueName = {"xml"};
      type.flavor = sqlServerXmlContextNode;
      type.nullability = Nullability::NotNull;
      output.columns.push_back({"node", ValueType::Unknown, std::make_shared<const SqlType>(std::move(type)), true});
      return output;
    }
    if (function.kind == Kind::UserDefined) {
      ModelExpression resolved;
      validateRoutine(table.name, count, false, origin, &resolved);
      if (resolved.routineResolved && resolved.routineKind != RoutineKind::Unknown &&
          resolved.routineKind != RoutineKind::TableFunction)
        c.report(DiagnosticCode::InvalidQueryShape, origin, "FROM requires a table-valued function");
      if (catalog && resolved.routineKind == RoutineKind::TableFunction)
        for (const auto &routine : catalog->findRoutines(names, table.name, false))
          if (routine.tableResult && count >= routine.minArguments &&
              (routine.variadic || count <= routine.maxArguments))
            return *routine.tableResult;
      output.complete = false;
      output.arityKnown = false;
      return output;
    }
    if (function.fullText) {
      const auto &fts = *function.fullText;
      if (fts.relation.size() == 4 && !fts.relation.front().empty())
        c.report(DiagnosticCode::InvalidQueryShape, fts.relationOrigin,
                 "SQL Server full-text row sources cannot query a linked server");
      const auto source = sqlServerRelationCatalogName(fts.relation, names, catalog);
      if (catalog && !source.empty()) {
        const auto definition = catalog->findTable(names, source);
        if (!definition && catalog->tableLookupComplete(names, source))
          c.report(DiagnosticCode::UnknownTable, fts.relationOrigin,
                   "full-text source table or view not found in the supplied catalog");
        if (definition && definition->complete)
          for (const auto &column : fts.columns) {
            checkStop(c);
            const auto field = std::find_if(definition->columns.begin(), definition->columns.end(),
                [&](const auto &candidate) { return columnEquals(candidate.name, column.name); });
            if (field == definition->columns.end())
              c.report(DiagnosticCode::UnknownColumn, column.origin,
                       "column not found on the full-text source: " + column.name);
            else if (!possibleSqlServerFullTextColumn(field->type, field->sqlType.get()))
              c.report(DiagnosticCode::InvalidQueryShape, column.origin,
                       "column type is ineligible for a SQL Server full-text index");
          }
      }
      auto rank = categoryType(ValueType::Integer, Nullability::NotNull);
      rank.bits = 32;
      rank.unsignedInteger = false;
      output.columns.push_back({"KEY", ValueType::Unknown,
          std::make_shared<const SqlType>(categoryType(ValueType::Unknown, Nullability::NotNull)), true});
      output.columns.push_back({"RANK", ValueType::Integer,
          std::make_shared<const SqlType>(std::move(rank)), true});
      return output;
    }
    const bool openJson = function.kind == Kind::OpenJson;
    if (count < (openJson ? 1u : 2u) || count > (openJson ? 2u : 3u))
      c.report(DiagnosticCode::RoutineArgumentCount, origin,
               std::string(sqlServerRowFunctionName(function.kind)) + " called with the wrong number of arguments");
    const auto add = [&](std::string name, SqlType type) {
      const auto category = valueCategory(type);
      output.columns.push_back({std::move(name), category, std::make_shared<const SqlType>(std::move(type))});
    };
    const auto integer = [](int bits) {
      auto type = categoryType(ValueType::Integer);
      type.bits = bits;
      type.unsignedInteger = false;
      return type;
    };
    const auto signedLiteral = [&](const ModelExpression &argument) {
      const auto *literal = &argument;
      bool negative = false;
      while (literal->kind == ExprKind::Unary && literal->operands.size() == 1 &&
             (literal->value == "-" || literal->value == "+")) {
        checkStop(c);
        if (literal->value == "-") negative = !negative;
        literal = &m.expressions.at(literal->operands.front());
      }
      return std::make_pair(literal, negative);
    };
    const auto argumentType = [&](std::size_t index) -> SqlType {
      if (index >= count) return {};
      const auto &argument = m.expressions.at(function.arguments[index]);
      if (argument.castType)
        return resolveDeclaredType(*argument.castType, c.dialect, TypeUse::Cast).type;
      if (argument.binding && argument.binding->scope == m.id) {
        const auto &binding = *argument.binding;
        const auto &definition = m.tables.at(binding.table).definition;
        if (definition && definition->columns.at(binding.column).sqlType)
          return *definition->columns.at(binding.column).sqlType;
      }
      if (argument.sqlServerOrEmpty().scalar && m.context.sqlServerScalars) {
        const auto &local = m.context.sqlServerScalars->at(*argument.sqlServerOrEmpty().scalar);
        if (local.type) return *local.type;
      }
      if (argument.localSymbol)
        for (const auto &local : m.context.localSymbols())
          if (local.symbol == argument.localSymbol && local.sqlType) return *local.sqlType;
      const auto [literal, negative] = signedLiteral(argument);
      if (literal->kind == ExprKind::Number) return sqlServerNumericLiteral(literal->value, negative);
      auto type = categoryType(argument.type);
      if (argument.kind == ExprKind::String) type.nationalCharacter = argument.extraOrEmpty().unicodeString;
      return type;
    };
    if (openJson && count == 2 && c.options.extension == SqlExtension::None) {
      const auto &path = m.expressions.at(function.arguments[1]);
      if (path.kind == ExprKind::Parameter &&
          featureStatus(c.dialect, c.options, SqlFeature::SqlServerOpenJsonVariablePath) == FeatureStatus::RequiresNewerVersion)
        c.report(DiagnosticCode::UnsupportedVersion, path.origin,
                 "a variable OPENJSON path requires SQL Server 2017 or later");
    }
    if (openJson && !function.columns.empty()) {
      std::set<std::string> namesSeen;
      for (const auto &column : function.columns) {
        checkStop(c);
        const auto resolved = resolveDeclaredType(column.type, c.dialect);
        if (!resolved.error.empty())
          c.report(DiagnosticCode::InvalidQueryShape, column.origin, resolved.error);
        const auto name = asciiUpper(column.name);
        if (!namesSeen.insert(name).second)
          c.report(DiagnosticCode::DuplicateAlias, column.origin, "duplicate OPENJSON output column: " + column.name);
        if (column.asJson && !sqlServerJsonFragmentType(column.type))
          c.report(DiagnosticCode::InvalidQueryShape, column.origin, "OPENJSON AS JSON requires nvarchar(max)");
        add(column.name, resolved.type);
      }
    } else if (openJson) {
      SqlType text;
      text.family = TypeFamily::VarCharacter;
      text.nationalCharacter = true;
      text.lengthUnit = LengthUnit::Utf16CodeUnits;
      auto key = text;
      key.length = 4000;
      text.flavor = "max";
      text.collation = argumentType(0).collation;
      add("key", std::move(key));
      add("value", std::move(text));
      add("type", integer(32));
    } else if (function.kind == Kind::StringSplit) {
      auto value = argumentType(0);
      const auto separator = argumentType(1);
      if (separator.nationalCharacter.value_or(false)) value.nationalCharacter = true;
      value.family = TypeFamily::VarCharacter;
      if (value.nationalCharacter)
        value.lengthUnit = *value.nationalCharacter ? LengthUnit::Utf16CodeUnits : LengthUnit::Bytes;
      add("value", std::move(value));
      if (count == 3) {
        const auto &ordinal = m.expressions.at(function.arguments[2]);
        if (c.options.extension == SqlExtension::None &&
            featureStatus(c.dialect, c.options, SqlFeature::SqlServerStringSplitOrdinal) == FeatureStatus::RequiresNewerVersion) {
          c.report(DiagnosticCode::UnsupportedVersion, ordinal.origin,
                   "the STRING_SPLIT enable_ordinal argument requires SQL Server 2022 or later");
          return output;
        }
        const auto [literal, negative] = signedLiteral(ordinal);
        if (literal->kind == ExprKind::Number) {
          const std::string_view spelling(literal->value);
          const auto nonzero = spelling.find_first_not_of('0');
          if (nonzero != std::string_view::npos) {
            if (!negative && spelling.substr(nonzero) == "1") {
              add("ordinal", integer(64));
            } else {
              c.report(DiagnosticCode::InvalidQueryShape, ordinal.origin,
                       "STRING_SPLIT ordinal requires a constant bit or integer 0 or 1");
            }
          }
        } else if (ordinal.kind != ExprKind::Null) {
          if (literal->kind == ExprKind::Name || literal->kind == ExprKind::Parameter || literal->kind == ExprKind::String)
            c.report(DiagnosticCode::InvalidQueryShape, ordinal.origin, "STRING_SPLIT ordinal requires a constant bit or integer 0 or 1");
          output.complete = false;
          output.arityKnown = false;
        }
      }
    } else {
      SqlType outputType;
      int decimalWhole = 0, decimalScale = 0;
      bool decimalShapeKnown = true, allNull = count != 0;
      std::string decimalSpelling;
      for (std::size_t index = 0; index < count; ++index) {
        checkStop(c);
        const auto &argument = m.expressions.at(function.arguments[index]);
        const auto type = argumentType(index);
        allNull &= type.family == TypeFamily::Null;
        if (!type.opaqueName.empty() || type.family == TypeFamily::Unknown || type.family == TypeFamily::Numeric ||
            type.family == TypeFamily::Null) continue;
        const auto error = [&](const char *message) { c.report(DiagnosticCode::InvalidQueryShape, argument.origin, message); };
        if (type.arrayDimensions || (type.family != TypeFamily::Integer && type.family != TypeFamily::Decimal) ||
            type.bits == 1) {
          error("GENERATE_SERIES expects tinyint, smallint, int, bigint, decimal or numeric arguments");
          continue;
        }
        if (outputType.family == TypeFamily::Unknown ||
            (outputType.family == TypeFamily::Integer && !outputType.bits && type.family == TypeFamily::Integer))
          outputType = type;
        if (outputType.family != type.family || (type.family == TypeFamily::Integer && outputType.bits &&
            type.bits && outputType.bits != type.bits)) {
          error("GENERATE_SERIES arguments must use the same SQL Server numeric type");
          continue;
        }
        if (type.family != TypeFamily::Decimal) continue;
        const auto written = argument.castType && argument.castType->name.size() == 1
            ? asciiUpper(argument.castType->name.front()) : std::string{};
        const auto literal = signedLiteral(argument).first->kind == ExprKind::Number;
        const auto spelling = written == "DECIMAL" || written == "DEC" ? "DECIMAL" :
            written == "NUMERIC" || literal ? "NUMERIC" : "";
        if (*spelling) {
          if (!decimalSpelling.empty() && decimalSpelling != spelling)
            error("GENERATE_SERIES requires matching DECIMAL or NUMERIC argument types");
          decimalSpelling = spelling;
        }
        if (!type.precision || !type.scale) decimalShapeKnown = false;
        else {
          decimalWhole = std::max(decimalWhole, *type.precision - *type.scale);
          decimalScale = std::max(decimalScale, *type.scale);
        }
      }
      if (allNull) outputType = integer(32);
      if (outputType.family == TypeFamily::Decimal) {
        if (decimalWhole + decimalScale > 38)
          c.report(DiagnosticCode::InvalidQueryShape, origin, "GENERATE_SERIES combined decimal precision exceeds 38 digits");
        outputType.precision = decimalShapeKnown ? std::optional<int>{std::max(1, decimalWhole + decimalScale)} : std::nullopt;
        outputType.scale = decimalShapeKnown ? std::optional<int>{decimalScale} : std::nullopt;
      }
      outputType.nullability = Nullability::Unknown;
      add("value", std::move(outputType));
      if (count == 3) {
        const auto &step = m.expressions.at(function.arguments[2]);
        const auto *literal = signedLiteral(step).first;
        if (literal->kind == ExprKind::Number) {
          const std::string_view spelling(literal->value);
          const auto mantissa = spelling.substr(0, spelling.find_first_of("eE"));
          if (mantissa.find_first_not_of("0.") == std::string_view::npos)
            c.report(DiagnosticCode::InvalidQueryShape, step.origin, "GENERATE_SERIES step must be nonzero");
        }
      }
    }
    return output;
  }

void Lowering::validateDistribution(const ModelDdl &ddl, StatementKind statement) {
    using Option = DistributionOptionKind;
    using Clustering = PrimaryKeyClustering;
    const auto error = [&](SourceRange range, std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
    };
    std::set<Option> seen;
    std::optional<std::uint64_t> shards;
    const DistributionOption *preSplit = nullptr;
    for (const auto &option : ddl.distribution) {
      if (!seen.insert(option.kind).second)
        error(option.origin, "duplicate " + std::string(distributionOptionName(option.kind)));
      if (option.kind == Option::ShardRowIdBits) {
        shards = std::get<std::uint64_t>(option.value);
        if (*shards > 15) error(option.origin, "SHARD_ROW_ID_BITS must be between 0 and 15");
      } else if (option.kind == Option::PreSplitRegions) {
        preSplit = &option;
        if (std::get<std::uint64_t>(option.value) > 15)
          error(option.origin, "PRE_SPLIT_REGIONS must be between 0 and 15");
      } else if (option.kind == Option::Sharding) {
        const auto &mode = std::get<std::string>(option.value);
        if (std::find(oceanBaseTableGroupShardingModes.begin(), oceanBaseTableGroupShardingModes.end(), mode) ==
            oceanBaseTableGroupShardingModes.end())
          error(option.origin, "SHARDING must be NONE, PARTITION, or ADAPTIVE");
      }
    }
    if (!dialectSemanticTraits(c.dialect).isTiDb || ddl.object != ObjectKind::Table) return;

    const BasicConstraint<std::string, std::vector<std::string>> *primary = nullptr;
    const auto findPrimary = [&](const auto &constraint) {
      if (constraint.kind == ConstraintKind::PrimaryKey && !primary) primary = &constraint;
    };
    for (const auto &constraint : ddl.constraints) findPrimary(constraint);
    for (const auto &column : ddl.definitions)
      for (const auto &constraint : column.constraints) findPrimary(constraint);

    const bool creating = statement == StatementKind::Create;
    std::optional<std::uint64_t> randomShards;
    const auto checkColumn = [&](const auto &column) {
      if (!column.autoRandom) return;
      const auto &random = *column.autoRandom;
      const auto shardBits = random.shardBits.value_or(5);
      const auto rangeBits = random.rangeBits.value_or(64);
      if (randomShards) error(random.origin, "only one column may use AUTO_RANDOM");
      randomShards = shardBits;
      if (shardBits < 1 || shardBits > 15)
        error(random.origin, "AUTO_RANDOM shard bits must be between 1 and 15");
      if (rangeBits < 32 || rangeBits > 64)
        error(random.origin, "AUTO_RANDOM range bits must be between 32 and 64");
      if (!column.type.name.empty() &&
          (column.type.name.size() != 1 ||
           (asciiUpper(column.type.name.front()) != "BIGINT" && asciiUpper(column.type.name.front()) != "INT8")))
        error(random.origin, "AUTO_RANDOM requires a BIGINT column");
      const auto unsignedType = std::any_of(column.type.modifiers.begin(), column.type.modifiers.end(),
          [](const auto &word) { return asciiUpper(word) == "UNSIGNED" || asciiUpper(word) == "ZEROFILL"; });
      if (rangeBits <= 64 && shardBits <= 15 && rangeBits < shardBits + (unsignedType ? 27 : 28))
        error(random.origin, "AUTO_RANDOM must leave at least 27 auto-increment bits");
      if (column.defaultValue || column.generated || column.identity != IdentityKind::None)
        error(random.origin, "AUTO_RANDOM conflicts with DEFAULT, GENERATED or AUTO_INCREMENT");
      if (creating && (!primary || primary->columns.empty() ||
          !columnEquals(primary->columns.front(), column.name) ||
          primary->clustering == Clustering::Nonclustered))
        error(random.origin, "AUTO_RANDOM requires the first column of a clustered PRIMARY KEY");
    };
    for (const auto &column : ddl.definitions) checkColumn(column);
    for (const auto &action : ddl.actions)
      if (action.column) checkColumn(*action.column);

    if (shards.value_or(0) &&
        (randomShards || (primary && primary->clustering == Clustering::Clustered))) {
      const auto option = std::find_if(ddl.distribution.begin(), ddl.distribution.end(),
          [](const auto &value) { return value.kind == Option::ShardRowIdBits; });
      error(option->origin, "SHARD_ROW_ID_BITS requires an implicit row ID");
    }
    const auto splitBits = randomShards ? randomShards : shards;
    if (preSplit && splitBits && std::get<std::uint64_t>(preSplit->value) > *splitBits)
      error(preSplit->origin, "PRE_SPLIT_REGIONS exceeds the configured shard bits");
  }

void Lowering::applyRowMatch(const RowMatchSyntax &syntax,ModelTable &table) {
    if (syntax.order.text.empty()) return; ModelRowMatch match;
    if (syntax.partition) match.partition=identifier(c,*syntax.partition);
    match.order=identifier(c,syntax.order);
    match.measure=identifier(c,syntax.measure);
    match.variable=identifier(c,syntax.variable);
    match.testColumn=identifier(c,syntax.testColumn);
    match.comparison=syntax.comparison;
    match.threshold=syntax.threshold;
    match.descending=syntax.descending;
    match.nullOrdering=syntax.nullOrdering;
    match.origin=syntax.origin;
    const auto input=table.definition;
    const auto field=[&](std::string_view name,SourceRange range)->const ColumnDefinition * {
      if (!input || !input->complete || !input->arityKnown) return nullptr;
      const auto found=std::find_if(input->columns.begin(),input->columns.end(),[&](const auto &value) {
        return columnEquals(value.name,name);
      });
      if (found!=input->columns.end()) return &*found;
      c.report(DiagnosticCode::UnknownColumn,range,"row pattern input column not found: "+std::string(name));
      return nullptr;
    };
    field(match.order,syntax.order.range);
    if (const auto *test=field(match.testColumn,syntax.testColumn.range);test && test->sqlType) {
      const auto family=test->sqlType->family;
      if (test->sqlType->arrayDimensions || (family!=TypeFamily::Integer &&
          family!=TypeFamily::Decimal && family!=TypeFamily::Numeric))
        c.report(DiagnosticCode::InvalidQueryShape,syntax.testColumn.range,
                 "row pattern comparison needs a numeric input column");
    }
    TableDefinition output;
    output.name=table.alias.empty()?table.name.back():table.alias;
    output.kind=ObjectKind::View;
    if (match.partition) {
      const auto *column=field(*match.partition,syntax.partition->range);
      output.columns.push_back(column?*column:ColumnDefinition{*match.partition});
      if (columnEquals(*match.partition,match.measure))
        c.report(DiagnosticCode::DuplicateAlias,syntax.measure.range,
                 "row pattern measure duplicates the partition column");
    }
    const auto type=std::make_shared<const SqlType>(resolveAggregateType(c.dialect,"COUNT",{}).type);
    output.columns.push_back({match.measure,valueCategory(*type),type,true});
    chargeColumns(output.columns.size());
    table.matchInput=input;
    table.definition=std::make_shared<const TableDefinition>(std::move(output));
    table.rowMatch=std::move(match);
  }

void Lowering::applyPivot(const PivotSyntax &syntax, const std::unordered_map<ExprId, ExprId> &ids,
                  const ModelSelect &query, ModelTable &table) {
    auto pivot = std::make_shared<ModelPivot>();
    pivot->aggregate = syntax.aggregate;
    pivot->argument = qualified(c, syntax.argument);
    pivot->axes = qualified(c, syntax.axes);
    pivot->origin = syntax.origin;
    pivot->argumentOrigin = syntax.argumentOrigin;
    pivot->axisOrigin = syntax.axisOrigin;
    if (syntax.aggregateAlias) pivot->aggregateAlias = identifier(c, *syntax.aggregateAlias);
    if (syntax.inputAlias) pivot->inputAlias = identifier(c, *syntax.inputAlias);
    if (syntax.relationAlias) pivot->relationAlias = identifier(c, *syntax.relationAlias);
    const auto input = table.definition;
    const bool known = input && input->complete && input->arityKnown;
    const auto sourceColumn = [&](const auto &name, SourceRange range) -> std::optional<std::size_t> {
      if (name.empty()) return {};
      if (name.size() > 1) {
        const std::vector<std::string> prefix(name.begin(), name.end() - 1);
        const bool matches = pivot->inputAlias
            ? prefix.size() == 1 && relationEquals(prefix.front(), *pivot->inputAlias)
            : (prefix.size() == 1 && !table.name.empty() && relationEquals(prefix.front(), table.name.back())) ||
              (prefix.size() == table.name.size() && std::equal(prefix.begin(), prefix.end(), table.name.begin(),
                   [&](const auto &a, const auto &b) { return relationEquals(a, b); }));
        if (!matches) {
          c.report(DiagnosticCode::UnknownColumn, range, "PIVOT column is outside the input relation");
          return {};
        }
      }
      if (!known) return {};
      std::optional<std::size_t> found;
      for (std::size_t i = 0; i < input->columns.size(); ++i) {
        if (!columnEquals(name.back(), input->columns[i].name)) continue;
        if (found) {
          c.report(DiagnosticCode::AmbiguousColumn, range, "ambiguous PIVOT input column: " + name.back());
          return {};
        }
        found = i;
      }
      if (!found) c.report(DiagnosticCode::UnknownColumn, range, "PIVOT input column not found: " + name.back());
      return found;
    };
    std::set<std::size_t> consumed;
    for (std::size_t i=0;i<pivot->axes.size();++i) {
      checkStop(c);
      const auto axis=sourceColumn(std::vector<std::string>{pivot->axes[i]},syntax.axes[i].range);
      if (!axis) continue;
      if (!consumed.insert(*axis).second)
        c.report(DiagnosticCode::DuplicateAlias,syntax.axes[i].range,"PIVOT axis column is repeated");
      pivot->axisOrdinals.push_back(*axis);
    }
    pivot->argumentOrdinal = sourceColumn(pivot->argument, pivot->argumentOrigin);
    if (pivot->argumentOrdinal) consumed.insert(*pivot->argumentOrdinal);
    TableDefinition output;
    output.name = pivot->relationAlias.value_or(table.name.empty() ? std::string{} : table.name.back());
    output.kind = ObjectKind::View;
    output.complete = !pivot->axes.empty() && pivot->axisOrdinals.size()==pivot->axes.size() &&
        (pivot->argument.empty() || pivot->argumentOrdinal);
    output.arityKnown = output.complete;
    if (output.complete) {
      for (std::size_t i = 0; i < input->columns.size(); ++i) {
        checkStop(c);
        if (consumed.count(i)) continue;
        pivot->groupingOrdinals.push_back(i);
        output.columns.push_back(input->columns[i]);
      }
    }
    SqlType measured;
    if (pivot->argumentOrdinal) {
      const auto &column = input->columns[*pivot->argumentOrdinal];
      measured = column.sqlType ? *column.sqlType : categoryType(column.type);
    }
    auto type = resolveAggregateType(c.dialect, pivot->aggregate, measured);
    if (!type.error.empty()) c.report(DiagnosticCode::InvalidQueryShape, pivot->argumentOrigin, type.error);
    auto result = std::make_shared<const SqlType>(std::move(type.type));
    const auto literalHeading=[&](const auto &constant)->std::string {
      if (constant.kind==ExprKind::String && !constant.extraOrEmpty().unicodeString &&
          constant.value.find('\'')==std::string::npos)
        return "'"+constant.value+"'";
      if (!dialectSemanticTraits(c.dialect).isPostgres) return {};
      if (constant.kind==ExprKind::Number) return constant.value;
      if (constant.kind==ExprKind::Null) return "NULL";
      if (constant.kind==ExprKind::Unary && constant.operands.size()==1 &&
          (constant.value=="+" || constant.value=="-")) {
        const auto &number=query.expressions.at(constant.operands.front());
        if (number.kind==ExprKind::Number) return constant.value+number.value;
      }
      return {};
    };
    for (const auto &bucket : syntax.buckets) {
      checkStop(c);
      BasicPivotBucket<std::string> lowered;
      if (bucket.name) lowered.name = identifier(c, *bucket.name);
      for (auto id:bucket.values) lowered.values.push_back(ids.at(id));
      lowered.origin = bucket.origin;
      if (!dialectSemanticTraits(c.dialect).isSqlServer && lowered.values.size()!=pivot->axes.size()) {
        c.report(DiagnosticCode::InvalidQueryShape,bucket.origin,"PIVOT bucket width must equal the axis width");
        output.complete=false;
      }
      std::string heading;
      if (lowered.name) heading = *lowered.name;
      else {
        for (auto id:lowered.values) {
          const auto value=literalHeading(query.expressions.at(id));
          if (value.empty()) { heading.clear(); break; }
          if (!heading.empty()) heading+='_';
          heading+=value;
        }
      }
      if (heading.empty()) output.complete = false;
      if (pivot->aggregateAlias && !heading.empty()) heading += "_" + *pivot->aggregateAlias;
      if (!heading.empty() && std::any_of(output.columns.begin(), output.columns.end(), [&](const auto &col) {
            return columnEquals(col.name, heading);
          })) c.report(DiagnosticCode::DuplicateAlias, bucket.origin, "PIVOT produces a duplicate output column: " + heading);
      output.columns.push_back({std::move(heading), valueCategory(*result), result,
          dialectSemanticTraits(c.dialect).isPostgres && pivot->aggregate=="COUNT"});
      pivot->buckets.push_back(std::move(lowered));
    }
    if (output.columns.size() > c.options.limits.columnsPerQuery)
      limit("PIVOT output column limit exceeded");
    chargeColumns(output.columns.size());
    table.pivotInput=input;
    table.definition = std::make_shared<const TableDefinition>(std::move(output));
    table.alias = pivot->relationAlias.value_or(std::string{});
    table.pivot = std::move(pivot);
  }

void Lowering::applyUnpivot(const UnpivotSyntax &syntax,const std::unordered_map<ExprId,ExprId> &ids,
                    const ModelSelect &query,ModelTable &table) {
    auto unpivot=std::make_shared<ModelUnpivot>();
    unpivot->origin=syntax.origin;
    const auto lowerNames=[&](const auto &names) {
      std::vector<std::string> result;
      for (const auto &name:names) result.push_back(identifier(c,name));
      return result;
    };
    unpivot->measures=lowerNames(syntax.measures);
    unpivot->descriptors=lowerNames(syntax.descriptors);
    unpivot->includeNulls=syntax.includeNulls;
    if (syntax.inputAlias) unpivot->inputAlias=identifier(c,*syntax.inputAlias);
    if (syntax.relationAlias) unpivot->relationAlias=identifier(c,*syntax.relationAlias);
    const auto input=table.definition;
    const bool known=input && input->complete && input->arityKnown;
    const bool oracle=dialectSemanticTraits(c.dialect).isOracle;
    const bool postgres=dialectSemanticTraits(c.dialect).isPostgres;
    std::set<std::size_t> consumed;
    std::vector<ValueType> categories(syntax.measures.size(),ValueType::Unknown);
    std::vector<bool> descriptorNotNull(syntax.descriptors.size(),true);
    std::map<std::string,std::pair<std::optional<std::size_t>,bool>> bindings;
    for (const auto &item:syntax.inputs) {
      checkStop(c);
      ModelUnpivot::Input lowered;
      lowered.origin=item.origin;
      lowered.columns=lowerNames(item.columns);
      for (auto label:item.labels) lowered.labels.push_back(ids.at(label));
      unpivot->inputs.push_back(std::move(lowered));
      if (item.columns.size()!=syntax.measures.size()) {
        c.report(DiagnosticCode::InvalidQueryShape,item.origin,"UNPIVOT input tuple width must match the measure list");
        continue;
      }
      if (!item.labels.empty() && item.labels.size()!=syntax.descriptors.size()) {
        c.report(DiagnosticCode::InvalidQueryShape,item.origin,"UNPIVOT label tuple width must match the descriptor list");
        continue;
      }
      for (std::size_t i=0;i<item.labels.size();++i) {
        const auto &label=query.expressions.at(ids.at(item.labels[i]));
        if (label.kind==ExprKind::Null || (oracle && label.kind==ExprKind::String && label.value.empty()))
          descriptorNotNull[i]=false;
      }
      if (!known) continue;
      std::vector<std::size_t> ordinals;
      for (std::size_t j=0;j<item.columns.size();++j) {
        const auto &name=unpivot->inputs.back().columns[j];
        auto [binding,first]=bindings.try_emplace(name);
        auto &[ordinal,ambiguous]=binding->second;
        if (first)
          for (std::size_t i=0;i<input->columns.size();++i) {
            if ((i&63u)==0) checkStop(c);
            if (!columnEquals(name,input->columns[i].name)) continue;
            if (ordinal) { ambiguous=true; break; }
            ordinal=i;
          }
        if (!ordinal || ambiguous) {
          c.report(ambiguous?DiagnosticCode::AmbiguousColumn:DiagnosticCode::UnknownColumn,item.columns[j].range,
                   ambiguous?"ambiguous UNPIVOT input column: "+name:"UNPIVOT input column not found: "+name);
          continue;
        }
        consumed.insert(*ordinal);
        ordinals.push_back(*ordinal);
        const auto type=input->columns[*ordinal].type;
        if (type==ValueType::Unknown || type==ValueType::Null) continue;
        auto &category=categories[j];
        if (category==ValueType::Unknown) category=type;
        else if (category!=type) {
          const auto numeric=[](ValueType kind) { return kind==ValueType::Integer || kind==ValueType::Decimal; };
          if ((oracle || postgres) && numeric(category) && numeric(type)) category=ValueType::Decimal;
          else c.report(DiagnosticCode::InvalidQueryShape,item.columns[j].range,
                        "UNPIVOT input columns for one measure have incompatible types");
        }
      }
      if (ordinals.size()==item.columns.size()) unpivot->inputOrdinals.push_back(std::move(ordinals));
    }
    TableDefinition output;
    output.name=unpivot->relationAlias.value_or(table.name.empty()?std::string{}:table.name.back());
    output.kind=ObjectKind::View;
    output.complete=known && unpivot->inputOrdinals.size()==syntax.inputs.size();
    output.arityKnown=output.complete;
    if (output.complete) {
      for (std::size_t i=0;i<input->columns.size();++i) {
        checkStop(c);
        if (consumed.count(i)) continue;
        unpivot->retainedOrdinals.push_back(i);
        output.columns.push_back(input->columns[i]);
      }
    }
    const auto add=[&](const std::string &name,SourceRange origin,SqlType type,bool nonNull) {
      if (std::any_of(output.columns.begin(),output.columns.end(),[&](const auto &field) {
            return columnEquals(field.name,name);
          }))
        c.report(DiagnosticCode::DuplicateAlias,origin,"UNPIVOT output column conflicts with another column: "+name);
      type.nullability=nonNull?Nullability::NotNull:Nullability::Nullable;
      const auto category=valueCategory(type);
      output.columns.push_back({name,category,std::make_shared<const SqlType>(std::move(type)),nonNull});
    };
    auto textLabel=catalogTypeFromText(c.dialect,postgres?"TEXT":oracle?"VARCHAR2(128)":"NVARCHAR(128)").value_or(SqlType{});
    if (oracle) textLabel.length.reset();
    for (std::size_t i=0;i<syntax.descriptors.size();++i)
      add(unpivot->descriptors[i],syntax.descriptors[i].range,oracle?SqlType{}:textLabel,descriptorNotNull[i]);
    const bool measureNotNull=syntax.measures.size()==1 && !unpivot->includeNulls.value_or(false);
    for (std::size_t i=0;i<syntax.measures.size();++i)
      add(unpivot->measures[i],syntax.measures[i].range,categoryType(categories[i]),measureNotNull);
    chargeColumns(output.columns.size());
    table.unpivotInput=input;
    table.definition=std::make_shared<const TableDefinition>(std::move(output));
    table.alias=unpivot->relationAlias.value_or(std::string{});
    table.unpivot=std::move(unpivot);
  }

auto Lowering::postgresJsonTableColumns(const std::vector<BasicPostgresJsonTableColumn<NamePart, QualifiedName>> &syntax,
                           const std::unordered_map<ExprId, ExprId> &ids, TableDefinition &output,
                           std::set<std::string> &seen, bool nested) -> std::vector<BasicPostgresJsonTableColumn<std::string, std::vector<std::string>>> {
    using Kind = JsonTableColumnKind;
    const auto registerName = [&](const NamePart &part) {
      auto name = identifier(c, part);
      if (!seen.insert(name).second)
        c.report(DiagnosticCode::DuplicateAlias, part.range, "duplicate JSON_TABLE column or path name: " + name);
      return name;
    };
    std::vector<BasicPostgresJsonTableColumn<std::string, std::vector<std::string>>> result;
    bool seenOrdinality = false;
    for (const auto &source : syntax) {
      checkStop(c);
      auto &column = result.emplace_back();
      column.kind = source.kind;
      column.path = source.path;
      column.origin = source.origin;
      column.format = source.format;
      column.wrapper = source.wrapper;
      column.quotes = source.quotes;
      column.onEmpty = source.onEmpty;
      column.onError = source.onError;
      column.onEmpty.fallback = ids.at(source.onEmpty.fallback);
      column.onError.fallback = ids.at(source.onError.fallback);
      if (source.kind == Kind::Nested) {
        if (source.pathName) column.pathName = registerName(*source.pathName);
        continue;
      }
      chargeColumns(1);
      column.name = registerName(*source.name);
      const bool ordinality = source.kind == Kind::Ordinality;
      SqlType type;
      if (ordinality) {
        if (seenOrdinality)
          c.report(DiagnosticCode::InvalidQueryShape, source.origin,
                   "only one FOR ORDINALITY column is allowed in the same COLUMNS list");
        seenOrdinality = true;
        type = categoryType(ValueType::Integer);
        type.bits = 32;
        type.unsignedInteger = false;
      } else {
        column.type = lowerTypeSpec(c, source.type);
        const auto declared = resolveDeclaredType(column.type, activeProfile(), TypeUse::Declaration);
        if (declared.error.empty()) type = declared.type;
        else c.report(DiagnosticCode::InvalidQueryShape, source.type.origin, declared.error);
      }
      const bool notNull = ordinality && !nested;
      type.nullability = notNull ? Nullability::NotNull : Nullability::Nullable;
      output.columns.push_back({*column.name, valueCategory(type),
                                std::make_shared<const SqlType>(std::move(type)), notNull});
    }
    // PostgreSQL exposes a path's own columns before the sibling child paths,
    // even when a NESTED declaration precedes a regular column in the source.
    for (std::size_t i = 0; i < syntax.size(); ++i)
      if (syntax[i].kind == Kind::Nested)
        result[i].children = postgresJsonTableColumns(syntax[i].children, ids, output, seen, true);
    return result;
  }

auto Lowering::jsonTableColumns(const std::vector<BasicJsonTableColumn<NamePart, QualifiedName>> &syntax,
                   TableDefinition &output, std::set<std::string> &seen, bool complemented) -> std::vector<BasicJsonTableColumn<std::string, std::vector<std::string>>> {
    std::vector<BasicJsonTableColumn<std::string, std::vector<std::string>>> result;
    for (const auto &source : syntax) {
      checkStop(c);
      BasicJsonTableColumn<std::string, std::vector<std::string>> column;
      column.kind = source.kind;
      column.path = source.path;
      column.origin = source.origin;
      column.onEmpty = source.onEmpty;
      column.onError = source.onError;
      if (source.kind == JsonTableColumnKind::Nested) {
        column.children = jsonTableColumns(source.children, output, seen, true);
      } else {
        chargeColumns(1);
        column.name = identifier(c, *source.name);
        if (!seen.insert(asciiUpper(*column.name)).second)
          c.report(DiagnosticCode::DuplicateAlias, source.name->range,
                   "duplicate JSON_TABLE output column: " + *column.name);
        ColumnDefinition field;
        field.name = *column.name;
        if (source.kind == JsonTableColumnKind::Ordinality) {
          field.type = ValueType::Integer;
          SqlType type;
          type.family = TypeFamily::Integer;
          type.bits = 32;
          type.unsignedInteger = true;
          field.sqlType = std::make_shared<const SqlType>(std::move(type));
          field.nonNullKnown = !complemented;
        } else {
          column.type = lowerTypeSpec(c, source.type);
          const auto resolved = resolveDeclaredType(column.type, activeProfile(), TypeUse::Declaration);
          if (!resolved.error.empty())
            c.report(DiagnosticCode::InvalidQueryShape, source.type.origin, resolved.error);
          field.type = typeCategory(column.type.name, c.dialect);
          field.sqlType = std::make_shared<const SqlType>(resolved.type);
        }
        output.columns.push_back(std::move(field));
      }
      result.push_back(std::move(column));
    }
    return result;
  }

void Lowering::finishValuesOutput(ModelSelect &q) {
    auto output = *q.tables.front().definition;
    auto &columns = output.columns;
    for (auto &column : columns) column.type = ValueType::Null;
    for (const auto &row : q.rows) {
      checkStop(c);
      if (row.size() != columns.size()) {
        c.report(DiagnosticCode::InvalidQueryShape, q.expressions[row.front()].origin,
                 "VALUES rows have different numbers of columns");
        continue;
      }
      for (std::size_t i = 0; i < row.size(); ++i) {
        const auto *cellExpr = &q.expressions[row[i]];
        while (cellExpr->kind == ExprKind::Unary && cellExpr->operands.size() == 1 &&
               (cellExpr->value == "+" || cellExpr->value == "-"))
          cellExpr = &q.expressions[cellExpr->operands.front()];
        const auto cell = cellExpr->kind == ExprKind::Number ? cellExpr->type : q.expressions[row[i]].type;
        auto &column = columns[i].type;
        if (dialectSemanticTraits(c.dialect).isTrino) {
          auto &fact = columns[i].sqlType;
          if (&row == &q.rows.front()) {
            auto type = earlyRowSourceType(q, row[i]);
            if (type.arrayDimensions || type.structured) fact = std::make_shared<const SqlType>(std::move(type));
          } else if (fact && cell != ValueType::Null && *fact != earlyRowSourceType(q, row[i])) {
            fact.reset();
          }
        }
        if (column == ValueType::Null) column = cell;
        else if (cell != ValueType::Null && column != cell) {
          const bool numbers = (column == ValueType::Integer && cell == ValueType::Decimal) ||
                               (column == ValueType::Decimal && cell == ValueType::Integer);
          column = numbers ? ValueType::Decimal : ValueType::Unknown;
        }
      }
    }
    for (std::size_t i = 0; i < columns.size(); ++i)
      q.expressions[q.projections[i].expression].type = columns[i].type;
    q.tables.front().definition = std::make_shared<const TableDefinition>(std::move(output));
  }

auto Lowering::lowerPostgresRecursiveView(const Statement &syntax, const Ctes &parent, const Frames &outer) -> QueryId {
    // CREATE RECURSIVE VIEW s.v (x) AS ... binds like an implicit
    // WITH RECURSIVE v(x) AS (...) SELECT x FROM v. Keep the original query
    // and offsets; don't invent SELECT tokens or expose a CTE to siblings.
    const auto &view = *syntax.ddl;
    if (view.columns.size() > c.options.limits.columnsPerQuery)
      limit("递归视图列数超过限制");
    CommonTableExpression self;
    self.name = view.name.back();
    self.columns = view.columns;
    self.query = syntax.source;
    self.range = {self.name.range.begin, self.columns.back().range.end};
    Ctes scope{parent.visibleScope(), {}};
    // A placeholder shadows an equally named catalog relation in the seed.
    // A schema-qualified relation never resolves through this binding.
    scope.local[cteKey(identifier(c, self.name))] = {};
    return run(syntaxQuery(c, self.query), scope, outer, &self);
  }

void Lowering::deduplicateDuckDbColumns(TableDefinition &definition) {
    if (c.options.extension != SqlExtension::DuckDb) return;
    std::map<std::string, std::size_t> used;
    for (auto &column : definition.columns) {
      checkStop(c);
      if (column.name.empty()) continue;
      const auto key = asciiUpper(column.name);
      auto [entry, inserted] = used.try_emplace(key, 1);
      if (inserted) continue;
      for (;;) {
        checkStop(c);
        auto candidate = column.name + "_" + std::to_string(entry->second++);
        if (!used.try_emplace(asciiUpper(candidate), 1).second) continue;
        column.name = std::move(candidate);
        break;
      }
    }
  }

void Lowering::renamePostgresRelationColumns(const TableSource &source, ModelTable &table) {
    table.columnAliases = qualified(c, source.columnAliases);
    const SourceRange range{source.columnAliases.front().range.begin, source.columnAliases.back().range.end};
    // Two scans of a CTE may expose different names. Never mutate its shared
    // shape or the catalog. Without a known shape only the prefix is known.
    chargeColumns(std::max(table.columnAliases.size(),
                           table.definition ? table.definition->columns.size() : std::size_t{0}));
    TableDefinition shape;
    if (table.definition) shape = *table.definition;
    else shape.complete = shape.arityKnown = false;
    const bool complete = shape.complete;
    applyDerivedColumnAliases(shape, table.columnAliases, range);
    if (!table.query && !complete) shape.complete = false;
    if (!shape.arityKnown) {
      shape.primaryKeyKnown = false;
      shape.primaryKey.clear();
      shape.strictUniqueKeys.clear();
    } else if (!shape.primaryKey.empty() || !shape.strictUniqueKeys.empty()) {
      // Map keys in one pass by original position, including swaps like
      // t(b, a). A repeated output label cannot prove uniqueness by name.
      std::map<std::string_view, std::string_view> renamed;
      std::map<std::string_view, std::size_t> labels;
      for (std::size_t i = 0; i < shape.columns.size(); ++i) {
        const auto &label = shape.columns[i].name;
        ++labels[label];
        renamed.emplace(table.definition->columns[i].name, label);
      }
      const auto remap = [&](auto &key) {
        for (auto &column : key) {
          const auto it = renamed.find(column);
          if (it == renamed.end() || labels.at(it->second) != 1) return false;
          column = it->second;
        }
        return true;
      };
      if (!remap(shape.primaryKey)) shape.primaryKey.clear();
      auto &keys = shape.strictUniqueKeys;
      for (auto &key : keys)
        if (!remap(key)) key.clear();
      keys.erase(std::remove_if(keys.begin(), keys.end(), [](const auto &key) { return key.empty(); }), keys.end());
    }
    table.definition = std::make_shared<const TableDefinition>(std::move(shape));
  }

void Lowering::applyDerivedColumnAliases(TableDefinition &definition, const std::vector<std::string> &aliases,
                                 SourceRange origin) {
    const bool exact = !dialectSemanticTraits(c.dialect).isPostgres;
    if (definition.arityKnown && (aliases.size() > definition.columns.size() ||
                                 (exact && aliases.size() != definition.columns.size()))) {
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "derived column alias count does not match the query output");
      return;
    }
    if (!definition.arityKnown) {
      // An unresolved wildcard can shift all later expressions. Do not
      // attach their inferred types to the declared names by position.
      definition.columns.assign(aliases.size(), ColumnDefinition{});
      definition.arityKnown = exact;
    }
    for (std::size_t i = 0; i < aliases.size(); ++i)
      definition.columns[i].name = aliases[i];
    definition.complete = definition.arityKnown &&
        std::all_of(definition.columns.begin(), definition.columns.end(),
                    [](const auto &column) { return !column.name.empty(); });
    if (exact && !dialectSemanticTraits(c.dialect).isTrino) {
      std::set<std::string> names;
      for (const auto &alias : aliases)
        if (!names.insert(dialectSemanticTraits(c.dialect).isMySql ? asciiUpper(alias) : alias).second) {
          c.report(DiagnosticCode::DuplicateAlias, origin, "duplicate derived column alias: " + alias);
          break;
        }
    }
  }

void Lowering::applySqliteBooleanOutputNames(TableDefinition &definition) const {
    if (!dialectSemanticTraits(c.dialect).isSqlite) return;
    bool adjusted = false;
    for (std::size_t i = 0; i < definition.columns.size(); ++i) {
      auto &name = definition.columns[i].name;
      const auto word = asciiUpper(name);
      if (word != "TRUE" && word != "FALSE") continue;
      adjusted = true;
      if (definition.arityKnown) name = "column" + std::to_string(i + 1);
      else name.clear();
    }
    if (!adjusted) return;
    // The engine disambiguates duplicate output names with additional suffixes.
    // Preserve incomplete shape when such suffixes would need to be inferred.
    std::set<std::string> names;
    for (const auto &column : definition.columns)
      if (column.name.empty() || !names.insert(asciiUpper(column.name)).second) {
        definition.complete = false;
        break;
      }
  }

auto Lowering::validateRecursiveMember(const Statement &syntax, const ModelSelect &member,
                               QueryId owner) -> bool {
    const auto references = std::count_if(member.tables.begin(), member.tables.end(),
        [&](const auto &table) { return table.workingTableOf == owner; });
    if (!references) return false;
    const auto features = inspectQueryFeatures(member, c.dialect, c.options.limits.nodes,
                                               c.options.shouldStop);
    if (!features) limit("recursive member feature inspection limit exceeded");
    if (dialectSemanticTraits(activeProfile()).isNativePostgres) {
      // The working relation is forbidden only on the null-supplying side.
      // Keep this separate from the stricter recursive member rules used by
      // other engines. A window aggregate isn't a grouping aggregate here.
      const auto nullable = detail::nullableJoinInputs(member, [&] { checkStop(c); });
      bool seen = false;
      for (std::size_t i = 0; i < member.tables.size(); ++i) {
        const auto &input = member.tables[i];
        if (input.workingTableOf != owner) continue;
        if (seen)
          c.report(DiagnosticCode::UnsupportedSyntax, input.sourceNameOrigin,
                   "recursive term can reference the working table only once directly");
        if (nullable[i])
          c.report(DiagnosticCode::UnsupportedSyntax, input.sourceNameOrigin,
                   "recursive working table cannot appear on the nullable side of an outer join");
        seen = true;
      }
      if (features->aggregate)
        c.report(DiagnosticCode::UnsupportedSyntax, member.origin,
                 "PostgreSQL recursive term cannot aggregate over the working table");
      if (!syntax.orderBy.empty() || syntax.limit.syntax != LimitSyntax::None || !syntax.rowLocks.empty())
        c.report(DiagnosticCode::UnsupportedSyntax, syntax.range,
                 "递归 UNION 顶层不能指定 ORDER BY、分页或行锁，请将它们移到外层查询");
      return true;
    }
    const bool outerJoin = std::any_of(member.relations.begin(), member.relations.end(),
        [](const auto &r) { return r.join == JoinKind::Left || r.join == JoinKind::Right ||
                                   r.join == JoinKind::Full; });
    const auto recursiveLimit = featureStatus(c.dialect, c.options, SqlFeature::BoundedRecursiveUnion);
    const bool cappedUnion = syntax.limit.count || syntax.limit.offset;
    if (references != 1 || member.distinct || member.having ||
        !member.groupBy.empty() || member.groupByAll || features->aggregate || features->window ||
        outerJoin || !member.orderBy.empty() || member.limit || member.offset ||
        !syntax.orderBy.empty() || (cappedUnion && recursiveLimit == FeatureStatus::Unavailable))
      c.report(DiagnosticCode::UnsupportedSyntax, member.origin,
               "recursive member requires one direct work-table input and no aggregation, window, outer join, ordering or member pagination");
    if (cappedUnion && recursiveLimit == FeatureStatus::RequiresNewerVersion)
      c.report(DiagnosticCode::UnsupportedVersion, syntax.range, "recursive CTE LIMIT requires MySQL 8.0.19 or later");
    return true;
  }

auto Lowering::bindOracleCollectionSubscript(const ModelSelect &query, ModelExpression &call, bool procedural) -> bool {
    if (!dialectSemanticTraits(activeProfile()).isNativeOracle && activeProfile().extension != SqlExtension::Dameng)
      return false;
    if (!procedural && names.environment == SemanticEnvironment::Sql &&
        builtinOperator(c.dialect, call.name, call.nameQuoted, call.argumentCount()))
      return false;
    const auto *source = localBinding(call.name);
    auto collection = source ? source->oracleCollection : nullptr;
    if (!collection && !source && call.name.size() > 1) {
      for (auto size = std::min<std::size_t>(2, call.name.size() - 1); size > 0; --size) {
        const auto first = call.name.begin() + size;
        source = localBinding(std::vector<std::string>(call.name.begin(), first), true);
        if (!source) continue;
        const auto field = findProceduralRecordField(source->recordDefinition, first, call.name.end());
        if (field.column && field.column->oracleCollection) {
          collection = field.column->oracleCollection;
          call.extraMut().localRecordMember = true;
          call.extraMut().localRecordMembers = static_cast<std::uint8_t>(call.name.size() - size);
        }
        break;
      }
    }
    if (!source || !source->symbol || !collection) return false;
    if (call.operands.size() != 1 || query.expressions.at(call.operands.front()).kind == ExprKind::NamedArgument) {
      c.report(DiagnosticCode::InvalidQueryShape, call.origin, "a collection subscript requires one positional index");
      return true;
    }
    call.localSymbol = source->symbol;
    call.oracleMut().collectionSubscript = true;
    call.extraMut().routineType = std::shared_ptr<const SqlType>(collection, &collection->element);
    call.oracleMut().subscriptReceiver = std::move(collection);
    call.oracleMut().collectionValue = call.oracleOrEmpty().subscriptReceiver->elementCollection;
    call.type = valueCategory(*call.extraOrEmpty().routineType);
    return true;
  }

void Lowering::bindOracleCollectionAccess(ModelSelect &query, ModelExpression &value) {
    const auto &receiver = query.expressions.at(value.operands.front());
    if (!receiver.localSymbol && !receiver.oracleOrEmpty().collectionValue && !receiver.oracleOrEmpty().subscriptReceiver) {
      c.report(DiagnosticCode::UnsupportedSyntax, value.origin,
               "PL/SQL collection access requires a bound local collection");
      return;
    }
    value.localSymbol = receiver.localSymbol;
    ProceduralRecordField receiverField;
    if (receiver.kind == ExprKind::OracleRecordField)
      receiverField = findProceduralRecordField(receiver.extraOrEmpty().localRecord, receiver.name.begin(), receiver.name.end());
    if (value.kind == ExprKind::OracleNestedCollectionElement) {
      auto collection = receiver.oracleOrEmpty().collectionValue;
      if (!collection) {
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "the indexed PL/SQL value is not a collection");
        return;
      }
      value.oracleMut().collectionSubscript = true;
      value.extraMut().routineType = std::shared_ptr<const SqlType>(collection, &collection->element);
      value.oracleMut().subscriptReceiver = std::move(collection);
      value.oracleMut().collectionValue = value.oracleOrEmpty().subscriptReceiver->elementCollection;
    } else {
      value.extraMut().localRecord = receiver.oracleOrEmpty().subscriptReceiver ? receiver.oracleOrEmpty().subscriptReceiver->elementRecord
                                                            : receiverField.nested;
      if (!value.extraOrEmpty().localRecord && receiver.extraOrEmpty().routineType &&
          (receiver.extraOrEmpty().routineType->family != TypeFamily::Unknown ||
           (receiver.oracleOrEmpty().subscriptReceiver && receiver.oracleOrEmpty().subscriptReceiver->elementCollection))) {
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "the PL/SQL value is not a record");
        return;
      }
      const auto field = findProceduralRecordField(value.extraOrEmpty().localRecord, value.name.begin(), value.name.end());
      if (field.missing) {
        c.report(DiagnosticCode::UnknownColumn, value.origin, "field not found in PL/SQL record: " + value.name.front());
        return;
      }
      if (field.column) {
        value.extraMut().routineType = field.column->sqlType;
        value.oracleMut().collectionValue = field.column->oracleCollection;
      }
    }
    if (value.extraOrEmpty().routineType) value.type = valueCategory(*value.extraOrEmpty().routineType);
  }

void Lowering::bindOracleExceptionStatus(const ModelSelect &query, ModelExpression &expression) {
    const bool mariaOra = activeProfile().extension == SqlExtension::MariaDbOracle;
    if ((!dialectSemanticTraits(activeProfile()).isNativeOracle && activeProfile().extension != SqlExtension::Dameng && !mariaOra) || (!mariaOra && names.environment == SemanticEnvironment::Sql) || expression.localSymbol || (expression.kind != ExprKind::Name && expression.kind != ExprKind::Call)) return;
    const auto builtin = oracleExceptionStatusName(expression.name);
    if (builtin.empty() || std::any_of(names.routines.begin(), names.routines.end(), [&](const auto &routine) {
          return oracleLocalRoutineMatches(routine, expression.name);
        }))
      return;
    const bool code = builtin == "SQLCODE";
    expression.kind = ExprKind::OracleExceptionStatus;
    expression.value = builtin;
    expression.type = code ? ValueType::Integer : ValueType::String;
    expression.routineVolatility = FunctionVolatility::Volatile;
    if (expression.operands.size() > (code ? 0u : 1u))
      c.report(DiagnosticCode::RoutineArgumentCount, expression.origin,
               code ? "SQLCODE takes no arguments" : "SQLERRM takes at most one error code");
    else if (!expression.operands.empty() &&
             query.expressions.at(expression.operands.front()).kind == ExprKind::NamedArgument)
      c.report(DiagnosticCode::RoutineArgumentName, expression.origin, "SQLERRM requires a positional error code");
  }

auto Lowering::validOracleCollectionMethod(const ModelSelect &query, const ExternalSymbol &receiver,
                                   const OracleCollectionMethodSpec &method, const std::vector<ExprId> &arguments,
                                   bool procedure, SourceRange origin) -> bool {
    const auto report = [&](DiagnosticCode code, std::string message) {
      c.report(code, origin, std::move(message));
      return false;
    };
    if (query.context.environment == SemanticEnvironment::Sql)
      return report(DiagnosticCode::InvalidQueryShape, "Oracle collection methods can only be used in PL/SQL");
    if (method.procedure() != procedure)
      return report(DiagnosticCode::InvalidQueryShape, std::string(method.name) +
          (procedure ? " returns a value and cannot be invoked as a procedure" : " must be invoked as a procedure"));
    if (procedure && !receiver.writable)
      return report(DiagnosticCode::InvalidQueryShape, "a collection procedure cannot modify a read-only receiver");
    const auto maximum = method.maxArguments(receiver.oracleCollection->kind);
    if (!maximum)
      return report(DiagnosticCode::InvalidQueryShape, std::string(method.name) + " is unavailable for this collection type");
    if (arguments.size() < method.minimum || arguments.size() > *maximum)
      return report(DiagnosticCode::RoutineArgumentCount, "wrong number of arguments for " + std::string(method.name));
    for (const auto argument : arguments)
      if (query.expressions.at(argument).kind == ExprKind::NamedArgument)
        return report(DiagnosticCode::RoutineArgumentName, "Oracle collection methods require positional arguments");
    return true;
  }

auto Lowering::bindOracleCollectionMethod(const ModelSelect &query, ModelExpression &access,
                                  const Visible &visible, const Frames &outer) -> bool {
    if (access.localSymbol) return false;
    std::vector<std::string> receiver;
    const auto *local = oracleCollectionReceiver(access.name, receiver);
    if (!local) return false;
    if (query.context.environment == SemanticEnvironment::Sql) {
      const auto aliasVisible = [&](const ModelSelect &owner, const Visible &tables) {
        return std::any_of(tables.begin(), tables.end(), [&](auto table) { return matchesTable(owner, table, receiver); });
      };
      if (aliasVisible(query, visible) || std::any_of(outer.begin(), outer.end(), [&](const auto &scope) {
            return aliasVisible(*scope.query, scope.visible);
          })) return false;
    }
    const auto *method = oracleCollectionMethodSpec(access.name.back());
    if (!method) {
      if (query.context.environment == SemanticEnvironment::Sql) return false;
      c.report(DiagnosticCode::UnknownRoutine, access.origin, "unknown Oracle collection method: " + access.name.back());
      return true;
    }
    if (!validOracleCollectionMethod(query, *local, *method, access.operands, false, access.origin)) return true;
    SqlType result;
    using Result = OracleCollectionMethodSpec::Result;
    if (method->result == Result::Index) {
      result = local->oracleCollection->index;
      result.nullability = Nullability::Nullable;
    } else if (method->result == Result::Boolean) {
      result = categoryType(ValueType::Boolean, Nullability::NotNull);
    } else {
      result.family = TypeFamily::Integer;
      result.bits = 32;
      result.nullability = method->method == OracleCollectionMethod::Count ||
              local->oracleCollection->kind == OracleCollectionKind::Varray
          ? Nullability::NotNull : Nullability::Nullable;
    }
    access.localSymbol = local->symbol;
    access.oracleMut().collectionMethod = method->method;
    access.routineResolved = true;
    access.routineKind = RoutineKind::Scalar;
    access.type = valueCategory(result);
    access.extraMut().routineType = std::make_shared<const SqlType>(std::move(result));
    return true;
  }

auto Lowering::lowerDuckDbMacroBody(const BasicDuckDbMacro<std::string, std::vector<std::string>> &macro,
                              const Statement &body, const Ctes &ctes, const Frames &outer) -> QueryId {
    struct RestoreLocalScope {
      NameResolutionContext &names;
      std::vector<ExternalSymbol> locals;
      std::shared_ptr<const LocalBindingScope> scope;
      std::optional<LocalBindingIndex> &index;
      std::optional<LocalBindingIndex> enclosingIndex;
      LocalNamePolicy policy;
      ~RestoreLocalScope() {
        names.locals = std::move(locals);
        names.localScope = std::move(scope);
        index = std::move(enclosingIndex);
        names.localPolicy = policy;
      }
    } restore{names, std::move(names.locals), std::move(names.localScope),
              localBindings, std::move(localBindings), names.localPolicy};
    localBindings.reset();
    names.localPolicy = LocalNamePolicy::PreferLocals;
    for (const auto &parameter : macro.parameters) {
      ExternalSymbol symbol;
      symbol.name = {parameter.name};
      symbol.symbol = static_cast<std::uint32_t>(names.locals.size() + 1);
      if (parameter.type) {
        const auto type = resolveDeclaredType(*parameter.type, activeProfile(), TypeUse::Signature);
        if (!type.error.empty())
          c.report(DiagnosticCode::InvalidQueryShape, parameter.type->origin, type.error);
        symbol.type = valueCategory(type.type);
        symbol.sqlType = std::make_shared<const SqlType>(type.type);
      }
      names.locals.push_back(std::move(symbol));
    }
    const auto id = run(body, ctes, outer, nullptr);
    const auto &query = c.model.queries.at(id - 1);
    if (!macro.table && query.tables.empty())
      for (const auto &expression : query.expressions)
        if (expression.kind == ExprKind::Name && !expression.name.empty() && !expression.localSymbol &&
            !expression.duckDbOrEmpty().lambdaSymbol && !expression.binding)
          c.report(DiagnosticCode::UnknownColumn, expression.origin,
                   "unknown DuckDB macro parameter: " + expression.name.front());
    return id;
  }

void Lowering::lowerPostgresSchemaElements(const PgNamespaceSyntax &syntax, ModelDdl &ddl) {
    auto ns = std::make_shared<ModelPgNamespace>(*ddl.postgresNamespace);
    struct RestoreScope {
      const CatalogSnapshot *&catalog;
      const CatalogSnapshot *parent;
      NameResolutionContext &names;
      NameResolutionContext enclosing;
      ~RestoreScope() { catalog = parent; names = std::move(enclosing); }
    } restore{catalog, catalog, names, names};
    if (!ddl.name.empty()) {
      const auto path = names.postgresSearchPath;
      auto elements = std::make_shared<std::vector<PgSearchPathEntry>>();
      names.schema = ddl.name.front();
      elements->push_back({names.schema});
      if (path) {
        for (const auto &entry : *path)
          if (entry.name != names.schema) elements->push_back(entry);
      } else if (!restore.enclosing.schema.empty() && restore.enclosing.schema != names.schema) {
        elements->push_back({restore.enclosing.schema});
      }
      names.postgresSearchPath = std::move(elements);
      names.postgresSearchPathUnknown = false;
    } else {
      names.schema.clear();
      names.postgresSearchPath.reset();
      names.postgresSearchPathUnknown = true;
    }
    ScriptContext scoped(c.dialect, ddl.name.empty() ? nullptr : catalog, names);
    catalog = &scoped;

    // Released versions through PostgreSQL 19 run each class in order when
    // deploying a compound schema definition, preserving order within a class.
    std::array<std::vector<QueryId>, 6> batches;
    for (const auto id : syntax.elements) {
      const auto &element = syntaxQuery(c, id);
      std::size_t phase = 5;
      if (element.trigger) phase = 4;
      else if (element.ddl) {
        switch (element.ddl->object) {
        case ObjectKind::Sequence: phase = 0; break;
        case ObjectKind::Table: phase = 1; break;
        case ObjectKind::View: phase = 2; break;
        case ObjectKind::Index: phase = 3; break;
        default: break;
        }
      }
      batches[phase].push_back(id);
    }
    for (const auto &batch : batches)
      for (const auto id : batch) {
        checkStop(c);
        const auto before = c.diagnostics.size();
        const auto model = run(syntaxQuery(c, id));
        ns->elements.push_back(model);
        if (c.diagnostics.size() == before)
          if (const auto error = scoped.observe(c.model, model)) {
            c.report(error->code, error->range, error->message);
            if (error->code == DiagnosticCode::ResourceLimit) throw CompilationAborted{};
          }
      }
    ddl.postgresNamespace = std::move(ns);
  }

} // namespace quesail::sql::compiler::model_detail
