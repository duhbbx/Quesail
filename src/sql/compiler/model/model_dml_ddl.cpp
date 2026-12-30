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
    if (statement.sqlServerAssignsFromSelect() || statement.ext().mysqlSelectInto || statement.ext().mysqlFileOutput)
      return {};
    if (statement.ext().postgresSearchPath && statement.ext().postgresSearchPath->action == PgSearchPathAction::Show) {
      auto definition = std::make_shared<TableDefinition>();
      definition->columns.push_back({"search_path", ValueType::String});
      return definition;
    }
    if (statement.ext().postgresWalWait) {
      auto definition = std::make_shared<TableDefinition>();
      definition->columns.push_back({"status", ValueType::String});
      return definition;
    }
    if (statement.ext().postgresRuntimeSetting && statement.ext().postgresRuntimeSetting->action == PgSettingAction::Show) {
      const auto &setting = *statement.ext().postgresRuntimeSetting;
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
    if (statement.ext().mysqlHandler && statement.ext().mysqlHandler->action == MySqlHandlerAction::Read)
      return statement.tables.empty() ? nullptr : statement.tables.front().definition;
    if (!statement.ext().h2Explain && !statement.ext().postgresExplain && !statement.ext().cockroachExplain &&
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
        if (query.ext().sqlServerSet) {
          const auto &options = query.ext().sqlServerSet->options;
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

auto Lowering::lowerSqlServerAssignment(const ModelSqlServerScalarAssignment &syntax) -> std::shared_ptr<const ModelSqlServerScalarAssignment> {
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
    auto out = std::make_shared<ModelSqlServerScalarAssignment>(syntax);
    out->localSymbol = local == c.names.localSymbols().end() ? 0u : local->symbol;
    return out;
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

void Lowering::lowerPackage(ModelStatement &statement,const ModelPackage &syntax,
                    const std::unordered_map<ExprId,ExprId> &ids) {
    using Kind=PackageDeclarationKind;
    auto package=std::make_shared<ModelPackage>(syntax);
    package->declarations.clear();
    package->declarations.reserve(syntax.declarations.size());
    const bool edb = c.options.extension == SqlExtension::EdbAdvancedServer;
    statement.transactionEffect = edb ? TransactionEffect::TransactionalDdl : TransactionEffect::ImplicitCommit;
    if(package->endName && *package->endName!=package->name.back()) {
      c.report(DiagnosticCode::InvalidQueryShape,statement.origin,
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
      auto type=input;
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
      auto declaration=member;
      declaration.initializer=ids.at(member.initializer);
      const bool routine=member.kind==Kind::Procedure || member.kind==Kind::Function;
      if(routine) {
        if(nonRoutines.count(declaration.name))
          c.report(DiagnosticCode::InvalidQueryShape,member.origin,"package name collides with a state declaration");
        routineNames.insert(declaration.name);
        std::set<std::string> parameters;
        std::vector<std::string> signature{declaration.name};
        declaration.parameters.clear();
        declaration.parameters.reserve(member.parameters.size());
        for(const auto &parameter:member.parameters) {
          checkStop(c);
          auto bound=parameter;
          bound.defaultValue=ids.at(parameter.defaultValue);
          auto [type,resolved]=lowerType(parameter.type,TypeUse::Signature);
          bound.type=std::move(type);
          if (declaration.oracleSqlMacro && declaration.oracleSqlMacro->kind == OracleSqlMacroKind::Scalar &&
              oracleMacroOperandKind(bound.type.name) == OracleMacroOperandKind::Relation)
            c.report(DiagnosticCode::InvalidQueryShape, bound.type.origin,
                     "a scalar SQL macro cannot take DBMS_TF.TABLE_T");
          if(!parameters.insert(bound.name).second)
            c.report(DiagnosticCode::InvalidQueryShape,parameter.origin,"duplicate package formal parameter");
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
          c.report(DiagnosticCode::InvalidQueryShape,member.origin,"duplicate package declaration");
        if(member.kind==Kind::Constant && !declaration.initializer)
          c.report(DiagnosticCode::InvalidQueryShape,member.origin,"package constant requires an initializer");
        bindInitializer(declaration.initializer);
        if (member.kind == Kind::RecordType) {
          std::set<std::string> fields;
          for (auto &out : declaration.recordFields) {
            checkStop(c);
            out.type = lowerType(out.type, TypeUse::Declaration).first;
            out.initializer = ids.at(out.initializer);
            if (!fields.insert(out.name).second)
              c.report(DiagnosticCode::DuplicateAlias, out.origin, "duplicate EDB package record field: " + out.name);
            if (out.notNull && (!out.initializer || statement.expressions.at(out.initializer).kind == ExprKind::Null))
              c.report(DiagnosticCode::InvalidQueryShape, out.origin, "NOT NULL record fields require a non-null initializer");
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

auto Lowering::cteDependencyOrder(const ModelStatement &owner) -> std::vector<std::size_t> {
    std::vector<std::size_t> order; order.reserve(owner.ctes.size());
    if (!owner.recursiveWith || !dialectSemanticTraits(c.dialect).isPostgres || owner.ctes.size() < 2) {
      for (std::size_t i = 0; i < owner.ctes.size(); ++i) order.push_back(i);
      return order;
    }
    if (owner.ctes.size() > c.options.limits.queries) limit("CTE dependency count exceeded");
    std::unordered_map<std::string, std::size_t> siblings;
    for (std::size_t i = 0; i < owner.ctes.size(); ++i) {
      const auto &cte = owner.ctes[i]; const auto &name = cte.name;
      if (!siblings.emplace(cteKey(name), i).second) {
        c.report(DiagnosticCode::DuplicateAlias, cte.origin, "duplicate CTE name: " + name);
        throw CompilationAborted{};
      }
    }
    std::vector<cst::CteRef> cstCtes;
    if (const auto s = findCstStatementByRange(c, owner.origin))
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
      c.report(DiagnosticCode::UnsupportedSyntax, owner.ctes[first - remaining.begin()].origin, "mutual recursion between PostgreSQL WITH items is not supported");
      throw CompilationAborted{};
    }
    return order;
  }

void Lowering::bindCteTraversal(const ModelSelect::CTE &syntax, const ModelSelect &owner, ModelSelect::CTE &cte,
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
    const auto keys = [&](const std::vector<std::string> &names) {
      std::set<std::string> seen;
      for (const auto &n : names) {
        if (!seen.insert(n).second)
          c.report(DiagnosticCode::DuplicateAlias, range, "recursive traversal key is specified more than once");
        if (definition.complete && !original.count(n))
          c.report(DiagnosticCode::UnknownColumn, range, "traversal key is not an output column of the recursive CTE");
      }
      return names;
    };
    const auto add = [&](const std::string &name, SqlType type) {
      if (original.count(name) || !generated.insert(name).second)
        c.report(DiagnosticCode::DuplicateAlias, range, "generated traversal column conflicts with another CTE output column");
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
      cte.cycle = BasicCteCycle<std::string>{keys(entry.keys), add(entry.markColumn, std::move(type)), !entry.pathColumn.empty() ? add(entry.pathColumn, record(true)) : std::string{}, marked, normal, entry.origin};
    }
  }

auto Lowering::expressionInputs(const ModelStatement &s) -> std::vector<ExprId> {
    std::vector<ExprId> work = s.distinctOn;
    if (s.ext().vitessRows) work.push_back(s.ext().vitessRows);
    if (s.ext().sqlServerPartitionDdl)
      work.insert(work.end(), s.ext().sqlServerPartitionDdl->boundaries.begin(), s.ext().sqlServerPartitionDdl->boundaries.end());
    if (s.ext().sqlServerCreateStatistics)
      work.push_back(s.ext().sqlServerCreateStatistics->filter);
    if (s.ext().postgresStatistics)
      for (const auto &element : s.ext().postgresStatistics->elements) work.push_back(element.expression);
    for (const auto &item : s.ext().clickHouseScalars) work.push_back(item.expression);
    for (const auto &cte : s.ctes)
      if (cte.cycle) {
        work.push_back(cte.cycle->markValue);
        work.push_back(cte.cycle->defaultValue);
      }
    if (s.hierarchy) {
      work.push_back(s.hierarchy->startWith);
      work.push_back(s.hierarchy->connectBy);
    }
    if (s.ext().sqlServerOutput) {
      work.push_back(s.ext().sqlServerOutput->rowName);
      work.push_back(s.ext().sqlServerOutput->rootName);
      work.push_back(s.ext().sqlServerOutput->schemaNamespace);
    }
    for (const auto &window : s.namedWindows)
      work.insert(work.end(), window.keys.begin(), window.keys.end());
    for (auto argument : s.arguments)
      work.push_back(argument);
    if (s.transaction) {
      if (s.transaction->tiDbSnapshot) work.push_back(s.transaction->tiDbSnapshot->timestamp);
      work.push_back(s.transaction->cockroachTimestamp);
    }
    if (s.ext().sqlServerExecute) {
      work.push_back(s.ext().sqlServerExecute->returnStatus);
      work.push_back(s.ext().sqlServerExecute->moduleVariable);
      if (const auto &dynamic = s.ext().sqlServerExecute->dynamic) {
        work.insert(work.end(), dynamic->command.begin(), dynamic->command.end());
        work.push_back(dynamic->principal);
      }
    }
    if (s.ext().tiDbIndexAdvisor)
      work.push_back(s.ext().tiDbIndexAdvisor->queryText);
    if (s.prepared) {
      work.push_back(s.prepared->source);
      work.insert(work.end(), s.prepared->arguments.begin(), s.prepared->arguments.end());
    }
    for (const auto &binding : s.ext().couchbaseBindings) work.push_back(binding.value);
    if (s.ext().couchbaseInsert) {
      work.push_back(s.ext().couchbaseInsert->key);
      work.push_back(s.ext().couchbaseInsert->value);
      work.push_back(s.ext().couchbaseInsert->options);
    }
    if (s.target && s.target->couchbaseSource)
      work.push_back(s.target->couchbaseSource->keys);
    for (const auto &term : s.ext().couchbaseUpdates) {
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
        work.insert(work.end(), t.trinoUnnest->syntax.arguments.begin(), t.trinoUnnest->syntax.arguments.end());
      if (t.snowflakeFlatten) {
        work.push_back(t.snowflakeFlatten->syntax.input);
        work.push_back(t.snowflakeFlatten->syntax.path);
      }
      if (t.googleSqlUnnest) work.push_back(t.googleSqlUnnest->syntax.expression);
      if (t.redshiftSuperSource) work.push_back(t.redshiftSuperSource->syntax.input);
      if (t.couchbaseSource) {
        work.push_back(t.couchbaseSource->expression);
        work.push_back(t.couchbaseSource->keys);
      }
      if (t.sparkGenerator)
        work.insert(work.end(), t.sparkGenerator->syntax.arguments.begin(), t.sparkGenerator->syntax.arguments.end());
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
      if (t.oracleRowSource) work.push_back(t.oracleRowSource->syntax.value);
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
    if (s.ext().manticoreOptions)
      for (const auto &option : *s.ext().manticoreOptions) work.push_back(option.value);
    if (s.inspection) {
      work.push_back(s.inspection->pattern);
      work.push_back(s.inspection->escape);
      if (s.inspection->doltRevision) work.push_back(s.inspection->doltRevision->expression);
    }
    if (s.ext().vitessShow) {
      work.push_back(s.ext().vitessShow->pattern);
      work.push_back(s.ext().vitessShow->filter);
    }
    if (s.ext().trinoSession) work.push_back(s.ext().trinoSession->value);
    if (const auto *unload = s.ext<BasicAthenaUnload<NamePart>>())
      for (const auto &property : unload->properties) work.push_back(property.value);
    if (s.pragma) work.push_back(s.pragma->argument);
    if (s.ext().sqliteMaintenance) work.push_back(s.ext().sqliteMaintenance->filename);
    if (s.trigger) work.push_back(s.trigger->when);
    if(s.package)for(const auto &declaration:s.package->declarations) {
      work.push_back(declaration.initializer);
      for(const auto &parameter:declaration.parameters)work.push_back(parameter.defaultValue);
      for (const auto &field : declaration.recordFields) work.push_back(field.initializer);
    }
    work.push_back(s.prewhere);
    work.push_back(s.qualify);
    if (s.ext().teradataSample)
      for (const auto &group : s.ext().teradataSample->groups) work.push_back(group.predicate);
    if (s.ext().exasolSkyline) {
      for (const auto &term : s.ext().exasolSkyline->terms) work.push_back(term.expression);
      work.insert(work.end(), s.ext().exasolSkyline->partitionBy.begin(), s.ext().exasolSkyline->partitionBy.end());
    }
    if (s.ext().tdengineWindow) {
      work.insert(work.end(), s.ext().tdengineWindow->keys.begin(), s.ext().tdengineWindow->keys.end());
      work.insert(work.end(), s.ext().tdengineWindow->fillValues.begin(), s.ext().tdengineWindow->fillValues.end());
    }
    if (s.ext().questDbLatest) {
      work.push_back(s.ext().questDbLatest->timestamp);
      work.insert(work.end(), s.ext().questDbLatest->keys.begin(), s.ext().questDbLatest->keys.end());
    }
    if (s.ext().questDbSample)
      for (const auto &fill : s.ext().questDbSample->fill) work.push_back(fill.value);
    work.push_back(s.systemTime);
    if (s.ext().druidIngestion) {
      work.push_back(s.ext().druidIngestion->overwriteWhere);
      for (const auto &key : s.ext().druidIngestion->clusteredBy) work.push_back(key.expression);
    }
    if (s.ext().cqlRead) work.push_back(s.ext().cqlRead->perPartitionLimit);
    if (const auto &w = s.ext().cqlWrite) {
      work.push_back(w->ttl); work.push_back(w->timestamp); work.push_back(w->ifCondition);
      work.insert(work.end(), w->deleteTargets.begin(), w->deleteTargets.end());
    }
    work.push_back(s.ext().verticaProjectionSegmentation);
    if (s.limitBy) {
      work.push_back(s.limitBy->count);
      work.push_back(s.limitBy->offset);
      work.insert(work.end(), s.limitBy->keys.begin(), s.limitBy->keys.end());
      for (const auto &item : s.limitBy->order) work.push_back(item.expression);
    }
    work.push_back(s.where);
    if (s.rowPolicy) work.push_back(s.rowPolicy->check);
    work.push_back(s.having);
    work.push_back(s.limit);
    work.push_back(s.offset);
    work.push_back(s.ext().sqlAnywhereStartAt);
    if (s.ext().ksqlQuery && s.ext().ksqlQuery->partition) {
      const auto &keys = s.ext().ksqlQuery->partition->keys;
      work.insert(work.end(), keys.begin(), keys.end());
    }
    work.push_back(s.ext().cubridOrderFilter);
    if (s.ext().cubridIndexHints)
      for (const auto &index : s.ext().cubridIndexHints->indexes)
        work.insert(work.end(), {index.keyLimit.count, index.keyLimit.offset});
    if (s.rowNumberRange)
      work.insert(work.end(), {s.rowNumberRange->first, s.rowNumberRange->last});
    for (auto id : s.groupBy)
      work.push_back(id);
    for (const auto &o : s.orderBy) {
      work.push_back(o.expression);
      if (const auto &fill = o.clickHouseFill)
        work.insert(work.end(), {fill->from, fill->to, fill->step, fill->staleness});
    }
    if (s.ext().sparkPartitioning) {
      work.insert(work.end(), s.ext().sparkPartitioning->keys.begin(), s.ext().sparkPartitioning->keys.end());
      for (const auto &key : s.ext().sparkPartitioning->localOrder) work.push_back(key.expression);
    }
    if (s.ext().clickHouseInterpolation)
      for (const auto &item : s.ext().clickHouseInterpolation->items)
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
    if (s.ext().oracleMultiInsert)
      for (const auto &branch : s.ext().oracleMultiInsert->branches) {
        work.push_back(branch.condition);
        for (const auto &target : branch.targets)
          work.insert(work.end(), target.values.begin(), target.values.end());
      }
    const auto collectPortion = [&](const auto &portion) {
      if (!portion) return;
      work.push_back(portion->from);
      work.push_back(portion->to);
    };
    collectPortion(s.ext().db2BusinessPortion);
    if (s.ext().oracleErrorLogging) work.push_back(s.ext().oracleErrorLogging->tag);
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
    if (s.ext().outputInto)
      for (const auto &p:s.ext().outputInto->projections) work.push_back(p.expression);
    for (auto e : s.returningInto)
      work.push_back(e);
    work.insert(work.end(), s.ext().oracleBulkSelectInto.begin(), s.ext().oracleBulkSelectInto.end());
    for (const auto &r : s.relations)
      if (!lowerLateralAsApply(s, r)) work.push_back(r.condition);
    if (s.ddl)
      collectDdlExpressions(*s.ddl, work);
    return work;
  }

void Lowering::lowerPostgresTrigger(const ModelTrigger &syntax, ModelTrigger &trigger, SourceRange origin) {
    const auto &native = syntax.postgres;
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
    trigger.postgres = native;
  }

auto Lowering::lateralInputs(const ModelStatement &s, RelationId root, std::size_t built) -> Visible {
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
    if (google && value.query && c.model.queries.at(value.query - 1).ext().googleSqlValueTable &&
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
    if (!query.ext().googleSqlValueTable || depth >= 32) return {};
    checkStop(c);
    if (query.setOperation)
      return googleSqlEarlyValueType(c.model.queries.at(query.setOperation->left - 1), depth + 1);
    const auto &table = *query.ext().googleSqlValueTable;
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

void Lowering::bindSparkGenerator(ModelStatement &query, const ModelStatement &statement, const ModelTable &table,
                            ModelTable &output, const std::unordered_map<ExprId, ExprId> &ids, std::size_t tableOffset,
                            const Ctes &ctes, const Frames &outer, PendingExpressions &pendingQueries) {
    const auto &source = table.sparkGenerator->syntax;
    const auto site = source.site == SparkGeneratorSite::LateralView ? "LATERAL VIEW" : "table-valued function";
    auto view = std::make_shared<ModelSparkGenerator>();
    view->syntax = source;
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
    output.columnAliases = table.columnAliases;
    output.columnAliasOrigins = table.columnAliasOrigins;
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

void Lowering::bindRedshiftSuperSource(ModelStatement &query, const ModelStatement &statement, const ModelTable &table,
                               ModelTable &output, ExprId input, std::size_t tableOffset,
                               const Ctes &ctes, const Frames &outer, PendingExpressions &pendingQueries) {
    const auto &source = table.redshiftSuperSource->syntax;
    auto row = std::make_shared<ModelRedshiftSuperSource>();
    auto &syntax = row->syntax;
    syntax = source;
    syntax.input = input;
    output.sourceNameOrigin = source.origin;
    if (!syntax.keyName && source.withOffset) syntax.keyName = "offset_col";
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
        c.report(DiagnosticCode::DuplicateAlias, source.origin,
                 "Redshift SUPER element and position names must differ");
      addColumn(*syntax.keyName, categoryType(object ? ValueType::String : ValueType::Integer, Nullability::NotNull));
    }
    chargeColumns(definition.columns.size());
    output.definition = std::make_shared<const TableDefinition>(std::move(definition));
    output.redshiftSuperSource = std::move(row);
  }

void Lowering::bindGoogleSqlUnnest(ModelStatement &query, const ModelStatement &statement, const ModelTable &table,
                           ModelTable &output, ExprId argument, std::size_t tableOffset,
                           const Ctes &ctes, const Frames &outer, PendingExpressions &pendingQueries) {
    const auto &source = table.googleSqlUnnest->syntax;
    auto unnest = std::make_shared<ModelGoogleSqlUnnest>();
    auto &syntax = unnest->syntax;
    syntax = source;
    syntax.expression = argument;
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
        c.report(DiagnosticCode::DuplicateAlias, source.origin,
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


} // namespace quesail::sql::compiler::model_detail
