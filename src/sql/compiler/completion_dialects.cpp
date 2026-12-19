#include "completion_internal.hpp"
#include "completion_pipeline.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"

namespace quesail::sql::compiler::completion_detail {

void Completer::grammar() {
    if (sqlServerTriggerGrammar()) return;
    if (dialect == Dialect::SQLServer && options.language.extension == SqlExtension::None &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix && wordAt(before, 0, "CREATE") &&
        wordAt(before, 1, "OR") && (before.size() == 2 || (before.size() == 3 &&
        (wordAt(before, 2, "ALTER") || wordAt(before, 2, "REPLACE"))))) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      keywordChoices.clear();
      if (featureStatus(dialect, options.language, SqlFeature::SqlServerCreateOrAlter) != FeatureStatus::Available)
        return;
      const auto next = nextCompletionToken();
      const auto follows = [&](const char *word) {
        return next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == word;
      };
      if (before.size() == 2) {
        if (!follows("ALTER")) keywordChoices = {"ALTER"};
      } else if (wordAt(before, 2, "ALTER") && !follows("VIEW") && !follows("FUNCTION") &&
                 !follows("PROC") && !follows("PROCEDURE") && !follows("TRIGGER")) {
        sqlServerReplacementHeader = true;
        keywordChoices = {"VIEW", "FUNCTION", "PROCEDURE", "PROC", "TRIGGER"};
      }
      return;
    }
    if (nameSite.typeName && isDorisGrammar(options.language.extension)) {
      dorisTypeSuggestions(nameSite.dorisCollectionDepth);
      return;
    }
    if (olapNamespaceGrammar()) return;
    if (options.language.extension == SqlExtension::StarRocks && nameSite.typeName) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (quotedPrefix || parameterPrefix || !qualifier.empty()) return;
      const bool mapKey = before.size() >= 2 && wordAt(before, before.size() - 2, "MAP") &&
          before.back().value == "<";
      for (const auto *word : {"BOOLEAN", "TINYINT", "SMALLINT", "INT", "BIGINT", "LARGEINT", "DECIMAL",
                               "FLOAT", "DOUBLE", "DATE", "DATETIME", "CHAR", "VARCHAR", "STRING"})
        add(word, word, "StarRocks data type", CompletionKind::Type, 140);
      if (!mapKey) {
        for (const auto *word : {"JSON", "BITMAP", "HLL", "PERCENTILE", "VARBINARY"})
          add(word, word, "StarRocks data type", CompletionKind::Type, 138);
        const auto next = nextCompletionToken();
        const bool existing = next != tokens.end() && next->kind == TokenKind::Symbol &&
                              (next->value == "<" || next->value == "<>");
        for (const std::string word : {"ARRAY", "MAP", "STRUCT"}) {
          if (existing) add(word, word, "StarRocks collection type", CompletionKind::Type, 145);
          else add(word, word + "<>", "StarRocks collection type", CompletionKind::Type, 145, word.size() + 1);
        }
      }
      return;
    }
    if (dorisIndexPropertyGrammar() || olapOutputKey() || db2OrderGrammar()) return;
    if (!routineSite.damengParameterModes.empty() && !quotedPrefix && !parameterPrefix && qualifier.empty()) {
      const auto next = nextCompletionToken();
      // Do not duplicate a mode already to the right of the caret, or
      // consume the following type, destination variable or a comment.
      if (next == tokens.end() || next->kind != TokenKind::Word ||
          (asciiUpper(next->value) != "IN" && asciiUpper(next->value) != "OUT")) {
        const auto end = result.replacement.end;
        const bool space = end >= source.size() || !std::isspace(static_cast<unsigned char>(source[end]));
        for (const auto &mode : routineSite.damengParameterModes)
          add(mode, mode + (space ? " " : ""), "DMSQL parameter mode", CompletionKind::Keyword, 145);
      }
    }
    if (options.language.extension == SqlExtension::Dameng &&
        nameSite.kind == NameCompletionKind::OracleDatabaseLink) {
      // DM links are single identifiers. Do not apply Oracle's domain
      // splitting, owner checks or case folding to a quoted DM link.
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!catalog || !qualifier.empty()) return;
      for (const auto &link : rankedObjects(names, CatalogObjectKind::DatabaseLink, CompletionKind::Keyword)) {
        if (!link.name.empty())
          add(link.name, spelling(link.name, quotedPrefix), link.detail, CompletionKind::Keyword, 148);
      }
      return;
    }
    if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OracleSynonym) &&
        (nameSite.oracleDatabaseLinkDdl || nameSite.kind == NameCompletionKind::OracleDatabaseLink)) {
      oracleDatabaseLinkChoices();
      return;
    }
    if (clickHouseSettingsGrammar()) return;
    if (isInterSystemsSql(dialect) && !before.empty() && wordAt(before, before.size() - 1, "SELECT") &&
        !quotedPrefix && !parameterPrefix && qualifier.empty()) {
      const auto next = nextCompletionToken();
      if (next == tokens.end() || !wordAt(tokens, std::size_t(next - tokens.begin()), "%NOLOCK"))
        add("%NOLOCK", "%NOLOCK", "InterSystems SELECT modifier", CompletionKind::Keyword, 100);
    }
    if (compositeFieldSite) {
      expect = Expect::FixedKeywords;
      return;
    }
    // A dot after a T-SQL variable starts a member lookup. Only a table
    // alias can qualify its columns; unrelated FROM columns are not members.
    if (before.size() >= 2 && isSymbol(before.back(), ".") && sqlServerVariableAt(before.size() - 2)) {
      if (!sqlServerMethodGrammar()) expect = Expect::FixedKeywords;
      return;
    }
    if (!nameSite.oracleViewConstraintTarget.empty()) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!catalog || parameterPrefix || !qualifier.empty()) return;
      const auto view = catalog->findTable(names, nameSite.oracleViewConstraintTarget);
      if (!view || !view->oracleConstraints) return;
      ColumnBudget budget(*this);
      for (const auto &item : *view->oracleConstraints) {
        if (!budget.visit()) break;
        if (!item.name || !budget.accept(*item.name)) continue;
        add(*item.name, spelling(*item.name, quotedPrefix), "Oracle view constraint", CompletionKind::Alias, 150);
      }
      return;
    }
    if (nameSite.oracleViewAliases) {
      listColumns = std::move(*nameSite.oracleViewAliases);
      for (const auto &name : nameSite.oracleViewKeyColumns) assignedColumns.insert(key(name));
      columnListDetail = "Oracle view column";
      expect = Expect::ColumnList;
      punctuationCompletion = true;
      return;
    }
    if (!quotedPrefix && !parameterPrefix && qualifier.empty()) {
      if (nameSite.mysqlUnsignedOption)
        add("UNSIGNED", "UNSIGNED", "nonnegative numeric column", CompletionKind::Keyword, 152);
      if (nameSite.mysqlZerofillOption)
        add("ZEROFILL", "ZEROFILL", "zero-padded display, implies UNSIGNED", CompletionKind::Keyword, 135);
    }
    if (nameSite.duckDbInspectionSource && qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      // Also let the normal Relation site supply catalog and script objects.
      for (auto word : {"SELECT", "FROM", "WITH"})
        grammarKeyword(word, "DuckDB inspection query", 115);
    }
    if (nameSite.columnVisibility && !quotedPrefix && !parameterPrefix && qualifier.empty()) {
      if (dialect != Dialect::MariaDB)
        add("VISIBLE", "VISIBLE", "include the column in wildcard projections", CompletionKind::Keyword, 150);
      add("INVISIBLE", "INVISIBLE", "require an explicit reference to the column", CompletionKind::Keyword, 150);
    }
    if (nameSite.trimDirection || nameSite.trimFrom || nameSite.trimOperand) {
      if (qualifier.empty() && !parameterPrefix && !quotedPrefix) {
        if (nameSite.trimDirection)
          for (const auto *direction : {"BOTH", "LEADING", "TRAILING"})
            add(direction, std::string(direction) + " ", "TRIM direction", CompletionKind::Keyword, 146);
        if (nameSite.trimFrom)
          add("FROM", "FROM ", "TRIM source expression", CompletionKind::Keyword, 145);
      }
      expect = nameSite.trimFrom && !nameSite.trimDirection ? Expect::FixedKeywords : Expect::Expression;
      return;
    }
    if (nameSite.postgresPublicationFilter && !parameterPrefix) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() ||
          (qualifier.size() == 1 && key(qualifier.front()) == key(nameSite.columnAlias))) {
        columnListTarget = std::move(nameSite.columnTable);
        targetColumns();
      }
      if (!quotedPrefix && (qualifier.empty() ||
          (qualifier.size() == 1 && key(qualifier.front()) == "pg_catalog"))) {
        if (qualifier.empty()) keywordChoices = {"TRUE", "FALSE", "NULL", "NOT", "CASE", "CAST"};
        const bool needsParentheses = !openingParenthesisFollows();
        for (const auto &builtin : builtinOperators({dialect, options.language.extension})) {
          stop();
          if (builtin.kind != RoutineKind::Scalar || builtin.volatility != FunctionVolatility::Immutable) continue;
          if (builtin.name == "DATE_BIN" && !options.language.postgresAtLeast(14)) continue;
          const auto name = canonicalIdentifier(dialect, builtin.name, false);
          add(name, needsParentheses ? name + "()" : name, "immutable PostgreSQL built-in",
              CompletionKind::Function, 120, name.size() + std::size_t(needsParentheses));
        }
      }
      return;
    }
    if (nameSite.postgresSubscribedPublications && !parameterPrefix && qualifier.empty()) {
      if (catalog) {
        const auto subscriptions = catalog->matchingObjects(names, CatalogObjectKind::Subscription, 1,
            [&](const auto &, const auto &, const auto &name, const auto &) {
              stop();
              return name == *nameSite.postgresSubscribedPublications;
            });
        for (const auto &subscription : subscriptions) {
          if (!subscription.postgresSubscriptionState || !subscription.postgresSubscriptionState->publications) continue;
          const auto &publications = *subscription.postgresSubscriptionState->publications;
          const auto wanted = fold(prefix);
          std::size_t accepted = 0;
          for (const auto &name : publications) {
            stop();
            const auto score = nameMatch(name, wanted, false);
            if (!score) continue;
            if (++accepted > options.maxCatalogEntries) {
              result.truncated = true;
              if (wanted.empty()) break;
              if (*score == 0) continue;
            }
            add(name, spelling(name, quotedPrefix), "publication in this subscription", CompletionKind::Keyword, 148);
          }
          break;
        }
      }
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return;
    }
    if (nameSite.mySqlTablespace && !parameterPrefix && qualifier.empty()) {
      expect = Expect::CatalogObject;
      objectKind = CatalogObjectKind::Tablespace;
      return;
    }
    if (nameSite.sqlServerPartitionObject && !parameterPrefix && qualifier.empty()) {
      if (catalog) {
        const auto kind = *nameSite.sqlServerPartitionObject;
        const bool function = kind == CatalogObjectKind::PartitionFunction;
        const auto completion = function ? CompletionKind::Function : CompletionKind::TableGroup;
        for (const auto &entry : rankedObjects(names, kind, completion))
          add(entry.name, spelling(entry.name, quotedPrefix), function ? "partition function" : "partition scheme",
              completion, 145);
      }
      expect = Expect::FixedKeywords;
      return;
    }
    if (dialect == Dialect::SQLServer && options.language.extension == SqlExtension::None &&
        before.size() == 1 && qualifier.empty() && !quotedPrefix &&
        (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP"))) {
      add("PARTITION FUNCTION", "PARTITION FUNCTION ", "SQL Server partition function", CompletionKind::Keyword, 140);
      add("PARTITION SCHEME", "PARTITION SCHEME ", "SQL Server partition scheme", CompletionKind::Keyword, 140);
    }
    if (nameSite.postgresReplicationObject && !parameterPrefix) {
      objects(*nameSite.postgresReplicationObject);
      if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return;
    }
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        options.language.postgresAtLeast(10) && before.size() == 1 && qualifier.empty() && !quotedPrefix &&
        (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP"))) {
      add("PUBLICATION", "PUBLICATION ", "PostgreSQL replication publication", CompletionKind::Keyword, 145);
      add("SUBSCRIPTION", "SUBSCRIPTION ", "PostgreSQL replication subscription", CompletionKind::Keyword, 145);
    }
    if (nameSite.kind == NameCompletionKind::OceanBaseTableGroup) {
      objects(CatalogObjectKind::TableGroup);
      expect = Expect::FixedKeywords;
      return;
    }
    if (nameSite.postgresReindexTarget && !parameterPrefix) {
      using Target = PgReindexTarget;
      switch (*nameSite.postgresReindexTarget) {
      case Target::Index: objects(CatalogObjectKind::Index); break;
      case Target::Table:
        objects(CatalogObjectKind::Table);
        objects(CatalogObjectKind::MaterializedView);
        break;
      case Target::Schema: objects(CatalogObjectKind::Schema); break;
      case Target::Database:
      case Target::System:
        if (!names.database.empty() && qualifier.empty())
          add(names.database, spelling(names.database, quotedPrefix), "current PostgreSQL database", CompletionKind::Database, 145);
        break;
      }
      if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return;
    }
    if (postgresRoleGrammar()) return;
    if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None && qualifier.empty() && !parameterPrefix) {
      if (nameSite.mySqlReplication && !nameSite.expression) {
        if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (nameSite.mySqlAccountManagement) {
        if (nameSite.kind == NameCompletionKind::MySqlAccount && catalog) {
          const auto accountLabel = [](const auto &, const auto &host, const auto &user, const auto &) {
            return user + "@" + host;
          };
          for (const auto &account : rankedObjects(names, CatalogObjectKind::MySqlAccount,
                                                   CompletionKind::Keyword, accountLabel)) {
            add(account.name + "@" + account.schema,
                spelling(account.name, true) + "@" + spelling(account.schema, true),
                "MySQL account", CompletionKind::Keyword, 148);
          }
        }
        if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (before.size() == 1 && !quotedPrefix && (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") ||
          wordAt(before, 0, "DROP") || wordAt(before, 0, "RENAME"))) {
        add("USER", "USER ", "MySQL account", CompletionKind::Keyword, 145);
        if (options.language.mySqlAtLeast(8, 0, 11) && (wordAt(before, 0, "CREATE") || wordAt(before, 0, "DROP")))
          add("ROLE", "ROLE ", "MySQL role", CompletionKind::Keyword, 145);
      }
      if (before.size() == 1 && !quotedPrefix && wordAt(before, 0, "SET"))
        add("PASSWORD", "PASSWORD ", "MySQL account password change", CompletionKind::Keyword, 145);
      if (before.size() == 1 && !quotedPrefix) {
        const bool modern = options.language.mySqlAtLeast(8, 0, 22);
        const bool legacy = !options.language.mySqlVersion || !options.language.mySqlAtLeast(8, 4);
        if (wordAt(before, 0, "START") || wordAt(before, 0, "STOP") || wordAt(before, 0, "RESET")) {
          if (modern) add("REPLICA", "REPLICA ", "MySQL replication channel", CompletionKind::Keyword, 145);
          if (legacy) add("SLAVE", "SLAVE ", "legacy MySQL replication channel", CompletionKind::Keyword, 130);
        }
        if (wordAt(before, 0, "RESET") && options.language.mySqlAtLeast(8, 2))
          add("BINARY LOGS AND GTIDS", "BINARY LOGS AND GTIDS", "reset MySQL binary logs and GTID history", CompletionKind::Keyword, 145);
        if (wordAt(before, 0, "CHANGE") && options.language.mySqlAtLeast(8, 0, 23))
          add("REPLICATION SOURCE TO", "REPLICATION SOURCE TO ", "configure a MySQL replica channel", CompletionKind::Keyword, 145);
        if (wordAt(before, 0, "CHANGE") && legacy)
          add("MASTER TO", "MASTER TO ", "legacy MySQL replication source", CompletionKind::Keyword, 130);
        if (wordAt(before, 0, "PURGE"))
          add("BINARY LOGS", "BINARY LOGS ", "purge MySQL binary logs up to a cutoff", CompletionKind::Keyword, 145);
        if (wordAt(before, 0, "FLUSH"))
          add("PRIVILEGES", "PRIVILEGES", "reload the MySQL privilege tables", CompletionKind::Keyword, 145);
      }
    }
    if (dialect == Dialect::MySQL && options.language.extension == SqlExtension::None &&
        !quotedPrefix && qualifier.empty() && before.size() == 1 &&
        (wordAt(before, 0, "INSERT") || wordAt(before, 0, "REPLACE"))) {
      const auto ignored = options.language.mySqlAtLeast(5, 7);
      add("DELAYED", "DELAYED ", ignored ? "deprecated; ignored by current MySQL" : "legacy queued insert",
          CompletionKind::Keyword, 95);
    }
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension)) {
      if (nameSite.kind == NameCompletionKind::PostgresEventTriggerFunction) {
        functions(Invocation::EventTriggerFunction);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (nameSite.postgresEventTrigger || nameSite.kind == NameCompletionKind::PostgresEventTrigger) {
        if (nameSite.kind == NameCompletionKind::PostgresEventTrigger && qualifier.empty() && catalog) {
          for (const auto &entry : rankedObjects(names, CatalogObjectKind::EventTrigger, CompletionKind::Trigger))
            add(entry.name, spelling(entry.name, quotedPrefix), entry.detail, CompletionKind::Trigger, 148);
        }
        if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      const bool wrapper = nameSite.kind == NameCompletionKind::PostgresForeignWrapper;
      const bool server = nameSite.kind == NameCompletionKind::PostgresForeignServer;
      if (wrapper || server || nameSite.postgresForeignData) {
        if ((wrapper || server) && qualifier.empty() && catalog) {
          const auto kind = wrapper ? CatalogObjectKind::ForeignDataWrapper : CatalogObjectKind::ForeignServer;
          for (const auto &entry : rankedObjects(names, kind, CompletionKind::Keyword))
            add(entry.name, spelling(entry.name, quotedPrefix), entry.detail, CompletionKind::Keyword, 148);
        } else if (nameSite.kind == NameCompletionKind::Schema) {
          objects(CatalogObjectKind::Schema);
        } else if (nameSite.kind == NameCompletionKind::FunctionObject) {
          functions();
        }
        if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (!quotedPrefix && qualifier.empty()) {
        const auto offer = [&](const char *entry) {
          add(entry, std::string(entry) + " ", "PostgreSQL foreign data", CompletionKind::Keyword, 145);
        };
        const bool administration = wordAt(before, 0, "CREATE") ||
            wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP");
        if (administration && before.size() == 1) {
          for (const auto *entry : {"FOREIGN DATA WRAPPER", "SERVER", "USER MAPPING", "FOREIGN TABLE"}) offer(entry);
          add("EVENT TRIGGER", "EVENT TRIGGER ", "PostgreSQL event trigger", CompletionKind::Keyword, 146);
        } else if ((administration && before.size() == 2 && wordAt(before, 1, "EVENT")) ||
                   (before.size() == 3 && wordAt(before, 0, "COMMENT") && wordAt(before, 1, "ON") && wordAt(before, 2, "EVENT"))) {
          add("TRIGGER", "TRIGGER ", "PostgreSQL event trigger", CompletionKind::Keyword, 146);
        } else if (before.size() == 2 && wordAt(before, 0, "COMMENT") && wordAt(before, 1, "ON")) {
          add("EVENT TRIGGER", "EVENT TRIGGER ", "PostgreSQL event trigger", CompletionKind::Keyword, 146);
        } else if (administration && before.size() == 2 && wordAt(before, 1, "FOREIGN")) {
          offer("DATA WRAPPER");
          offer("TABLE");
        } else if (administration && before.size() == 3 && wordAt(before, 1, "FOREIGN") && wordAt(before, 2, "DATA")) {
          offer("WRAPPER");
        } else if (administration && before.size() == 2 && wordAt(before, 1, "USER")) {
          offer("MAPPING");
        } else if (wordAt(before, 0, "IMPORT")) {
          if (before.size() == 1) offer("FOREIGN SCHEMA");
          else if (before.size() == 2 && wordAt(before, 1, "FOREIGN")) offer("SCHEMA");
        }
      }
    }
    if (nameSite.postgresPeriodAvailable && !quotedPrefix)
      add("PERIOD", "PERIOD ", "PostgreSQL temporal foreign-key column", CompletionKind::Keyword, 150);
    if (dialect == Dialect::Oracle && options.language.extension == SqlExtension::None) {
      if (!quotedPrefix && qualifier.empty() &&
          (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP"))) {
        std::size_t linkType = 1;
        if (!wordAt(before, 0, "DROP") && wordAt(before, linkType, "SHARED")) ++linkType;
        if (wordAt(before, linkType, "PUBLIC")) ++linkType;
        if (before.size() == linkType) {
          const auto offer = [&](const char *entry) {
            add(entry, std::string(entry) + " ", "Oracle database link", CompletionKind::Keyword, 146);
          };
          offer("DATABASE LINK");
          if (before.size() == 1 || wordAt(before, before.size() - 1, "SHARED")) offer("PUBLIC DATABASE LINK");
          if (before.size() == 1 && !wordAt(before, 0, "DROP")) offer("SHARED DATABASE LINK");
        } else if (before.size() == linkType + 1 && wordAt(before, linkType, "DATABASE")) {
          add("LINK", "LINK ", "Oracle database link", CompletionKind::Keyword, 146);
        }
      }
      // IF EXISTS is optional before a reference. It must not consume the
      // object slot. After IF, the parser still requires EXISTS alone.
      if (nameSite.keywords.size() == 1 && nameSite.keywords.front() == "IF EXISTS" &&
          (nameSite.kind == NameCompletionKind::Table || nameSite.kind == NameCompletionKind::View ||
           nameSite.kind == NameCompletionKind::FunctionObject || nameSite.kind == NameCompletionKind::ProcedureObject ||
           nameSite.kind == NameCompletionKind::Sequence)) {
        if (!quotedPrefix && qualifier.empty() && !parameterPrefix)
          grammarKeyword(nameSite.keywords.front(), "Oracle existence guard", 150);
        nameSite.keywords.clear();
      }
      if (nameSite.kind == NameCompletionKind::OracleIndexName) {
        objects(CatalogObjectKind::Index);
        if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (!quotedPrefix && qualifier.empty() && wordAt(before, 0, "CREATE")) {
        if (before.size() == 1)
          add("BITMAP INDEX", "BITMAP INDEX ", "Oracle bitmap index", CompletionKind::Keyword, 145);
        else if (before.size() == 2 && wordAt(before, 1, "BITMAP"))
          add("INDEX", "INDEX ", "Oracle bitmap index", CompletionKind::Keyword, 145);
      }
      if (!quotedPrefix && qualifier.empty() && before.size() == 1 &&
          (wordAt(before, 0, "CREATE") || wordAt(before, 0, "DROP") || wordAt(before, 0, "ALTER")))
        add("TABLESPACE", "TABLESPACE ", "Oracle tablespace", CompletionKind::Keyword, 145);
    }
    if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::OracleSynonym)) {
      if (nameSite.kind == NameCompletionKind::OracleSynonym || nameSite.kind == NameCompletionKind::OracleSynonymTarget) {
        if (nameSite.kind == NameCompletionKind::OracleSynonym) {
          objects(CatalogObjectKind::Synonym);
        } else {
          for (const auto kind : {CatalogObjectKind::Table, CatalogObjectKind::View, CatalogObjectKind::MaterializedView,
                                  CatalogObjectKind::Sequence, CatalogObjectKind::Function, CatalogObjectKind::Procedure,
                                  CatalogObjectKind::Package, CatalogObjectKind::Type, CatalogObjectKind::Synonym})
            objects(kind);
        }
        if (!quotedPrefix && qualifier.empty()) keywordChoices = std::move(nameSite.keywords);
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
      if (!quotedPrefix && qualifier.empty() &&
          (wordAt(before, 0, "CREATE") || wordAt(before, 0, "DROP") ||
           (options.language.extension == SqlExtension::None && wordAt(before, 0, "ALTER"))) &&
          (before.size() == 1 || (before.size() == 2 && wordAt(before, 1, "PUBLIC")) ||
           (wordAt(before, 0, "CREATE") && wordAt(before, 1, "OR") && wordAt(before, 2, "REPLACE") &&
            (before.size() == 3 || (before.size() == 4 && wordAt(before, 3, "PUBLIC")))))) {
        add("SYNONYM", "SYNONYM ", "Oracle synonym", CompletionKind::Keyword, 145);
        if (!wordAt(before, before.size() - 1, "PUBLIC"))
          add("PUBLIC SYNONYM", "PUBLIC SYNONYM ", "Oracle public synonym", CompletionKind::Keyword, 145);
      }
    }
    if (mysql(dialect) && qualifier.empty() && !quotedPrefix && wordAt(before, 0, "SET")) {
      if (prefix.rfind("@", 0) == 0 && (before.size() == 1 ||
          (mySqlSessionVariableSite() && mySqlSetAtCursor()))) {
        expect = Expect::ScalarVariable;
        punctuationCompletion = true;
        return;
      }
      const bool afterScope = before.size() == 2 &&
          (wordAt(before, 1, "SESSION") || wordAt(before, 1, "GLOBAL") || wordAt(before, 1, "LOCAL") ||
           wordAt(before, 1, "PERSIST") || wordAt(before, 1, "PERSIST_ONLY"));
      if (!parameterPrefix && (before.size() == 1 || afterScope)) {
        for (const std::string name : {"sql_mode", "autocommit", "time_zone", "transaction_isolation", "optimizer_switch"})
          add(name, name + " = ", "MySQL system variable", CompletionKind::Variable, 145);
        if (!afterScope) {
          for (const std::string scope : {"SESSION", "GLOBAL", "LOCAL"})
            add(scope, scope + " ", "MySQL setting scope", CompletionKind::Keyword, 145);
          if (dialect == Dialect::MySQL && options.language.mySqlAtLeast(8, 0, 11))
            for (const std::string scope : {"PERSIST", "PERSIST_ONLY"})
              add(scope, scope + " ", "MySQL persistent setting scope", CompletionKind::Keyword, 145);
        }
      }
    }
    if (nameSite.mySqlExplainDatabase) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      objects(CatalogObjectKind::Database);
      return;
    }
    if (nameSite.h2TypedTableName) {
      expect = Expect::FixedKeywords;
      if (prefix.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("Typed column", "column_name INTEGER = ARRAY[]", "H2 table column declaration",
            CompletionKind::Snippet, 142, 0);
      return;
    }
    if (nameSite.h2TypedTableValue) {
      rowSourceArgument = true;
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        add("ARRAY", "ARRAY[]", "values for this H2 table column", CompletionKind::Keyword, 150, 6);
        add("ROW", "ROW()", "values for this H2 table column", CompletionKind::Keyword, 145, 4);
        keywordChoices = {"NULL"};
      }
      functions();
      variables();
      return;
    }
    if (dialect == Dialect::H2 && before.size() == 1 && wordAt(before, 0, "CALL") &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      const bool opened = openingParenthesisFollows();
      for (const std::string name : {"TABLE", "TABLE_DISTINCT"})
        add(name, name + (opened ? "" : "()"), "H2 typed table",
            CompletionKind::Function, 135, name.size() + (opened ? 0 : 1));
    }
    if (nameSite.mySqlJsonArrowPath) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (prefix.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix)
        add("'$'", "'$'", "JSON path root", CompletionKind::Keyword, 155, 2);
      return;
    }
    if (dialect == Dialect::Oracle && before.size() == 1 && wordAt(before, 0, "SET") &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      add("TRANSACTION", "TRANSACTION ", "configure the current transaction", CompletionKind::Keyword, 148);
      if (options.language.extension == SqlExtension::Dameng) {
        add("IDENTITY_INSERT", "IDENTITY_INSERT ", "configure explicit identity values", CompletionKind::Keyword, 149);
        expect = Expect::FixedKeywords;
        return;
      }
    }
    if (dialect == Dialect::Oracle && before.size() == 1 && wordAt(before, 0, "ALTER") &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      add("SESSION SET", "SESSION SET ", "configure the current session", CompletionKind::Keyword, 148);
      if (options.language.extension == SqlExtension::None)
        for (const std::string kind : {"FUNCTION", "PROCEDURE", "PACKAGE"})
          add(kind, kind + " ", "alter a PL/SQL object", CompletionKind::Keyword, 148);
    }
    if (dialect == Dialect::Db2 && wordAt(before, 0, "SET") && qualifier.empty() &&
        !quotedPrefix && !parameterPrefix && (before.size() == 1 ||
          (before.size() == 2 && wordAt(before, 1, "CURRENT")))) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      keywordChoices = before.size() == 1 ? std::vector<std::string>{"SCHEMA", "CURRENT SCHEMA", "ISOLATION",
          "CURRENT ISOLATION", "PATH", "CURRENT PATH", "CURRENT_PATH", "LOCK TIMEOUT", "CURRENT LOCK TIMEOUT"}
          : std::vector<std::string>{"SCHEMA", "SQLID", "ISOLATION", "PATH", "LOCK TIMEOUT"};
      return;
    }
    if (dialect == Dialect::Db2 && wordAt(before, 0, "SET") && qualifier.empty() &&
        !quotedPrefix && !parameterPrefix &&
        ((before.size() == 2 && wordAt(before, 1, "LOCK")) ||
         (before.size() == 3 && wordAt(before, 1, "CURRENT") && wordAt(before, 2, "LOCK")))) {
      expect = Expect::FixedKeywords;
      keywordChoices = {"TIMEOUT"};
      return;
    }
    if (nameSite.db2PathValue) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !parameterPrefix) {
        if (catalog) objects(CatalogObjectKind::Schema);
        if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
      }
      return;
    }
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        qualifier.empty() && !parameterPrefix && !before.empty() &&
        (wordAt(before, 0, "SET") || wordAt(before, 0, "RESET") || wordAt(before, 0, "SHOW"))) {
      if (nameSite.postgresSearchPathSchema) {
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        objects(CatalogObjectKind::Schema);
        if (!quotedPrefix && (isSymbol(before.back(), "=") || wordAt(before, before.size() - 1, "TO"))) {
          keywordChoices = {"DEFAULT"};
          if (options.language.postgresAtLeast(19)) keywordChoices.emplace_back("NULL");
        }
        return;
      }
      const bool set = wordAt(before, 0, "SET");
      const bool show = wordAt(before, 0, "SHOW");
      if (before.size() == 1 || (set && before.size() == 2 &&
          (wordAt(before, 1, "LOCAL") || wordAt(before, 1, "SESSION")))) {
        postgresParameters(set);
        if (set) {
          for (const std::string clause : {"SCHEMA", "ROLE", "NAMES", "SESSION AUTHORIZATION"})
            add(clause, clause + " ", "PostgreSQL session setting", CompletionKind::Keyword, 142);
          if (before.size() == 1)
            for (const std::string scope : {"LOCAL", "SESSION"})
              add(scope, scope + " ", "PostgreSQL parameter scope", CompletionKind::Keyword, 142);
        } else {
          add("ALL", "ALL", "all PostgreSQL run-time parameters", CompletionKind::Keyword, 142);
          if (show)
            for (const std::string parameter : {"server_encoding", "server_version"})
              add(parameter, parameter, "PostgreSQL server information", CompletionKind::Keyword, 142);
        }
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        return;
      }
    }
    if (nameSite.db2SchemaValue) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !parameterPrefix) {
        if (catalog) objects(CatalogObjectKind::Schema);
        if (!quotedPrefix) keywordChoices = {"USER", "SESSION_USER", "CURRENT_USER", "SYSTEM_USER"};
      }
      return;
    }
    if (nameSite.oracleSessionSchema || nameSite.oracleSessionKeywords) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !parameterPrefix) {
        if (nameSite.oracleSessionSchema) objects(CatalogObjectKind::Schema);
        else if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
      }
      return;
    }
    if (nameSite.oracleDomainIndexType) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!parameterPrefix && (qualifier.empty() || (qualifier.size() == 1 && asciiUpper(qualifier.front()) == "CTXSYS"))) {
        for (const std::string type : {"CONTEXT", "CTXCAT", "CTXRULE"}) {
          const auto candidate = qualifier.empty() ? "CTXSYS." + type : type;
          add(candidate, candidate, "Oracle Text index type", CompletionKind::Type, 145);
        }
      }
      return;
    }
    if (nameSite.privilegeCatalogObject) {
      expect = Expect::CatalogObject;
      objectKind = *nameSite.privilegeCatalogObject;
      return;
    }
    if (nameSite.oracleTransactionOptions || nameSite.oracleTransactionName ||
        nameSite.cockroachTransactionOptions) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        if (nameSite.oracleTransactionName && prefix.empty())
          add("''", "''", "transaction name", CompletionKind::Keyword, 145, 1);
        else keywordChoices = std::move(nameSite.keywords);
      }
      return;
    }
    if (nameSite.windowModifiers) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        keywordChoices = std::move(nameSite.keywords);
      return;
    }
    if (nameSite.mySqlJsonArgument != MySqlJsonArgument::Value && prefix.empty() && qualifier.empty() &&
        !quotedPrefix && !parameterPrefix) {
      using Role = MySqlJsonArgument;
      const auto role = nameSite.mySqlJsonArgument;
      if (role == Role::Mode) {
        add("'one'", "'one'", "one matching path", CompletionKind::Keyword, 152);
        add("'all'", "'all'", "all matching paths", CompletionKind::Keyword, 151);
      } else if (role == Role::Key) {
        if (options.snippets) add("'key'", "'key'", "JSON member name", CompletionKind::Snippet, 150, 1, 3);
      } else if (role != Role::Document) {
        if (role == Role::Path || role == Role::SinglePath)
          add("'$'", "'$'", "JSON path root", CompletionKind::Keyword, 152, 2);
        if (options.snippets) {
          if (role != Role::InsertPath)
            add("'$.field'", "'$.field'", "JSON object member path", CompletionKind::Snippet, 151, 3, 5);
          add("'$[0]'", "'$[0]'", "JSON array element path", CompletionKind::Snippet, 150, 3, 1);
        }
      }
    }
    if (nameSite.sqlServerJsonPath && prefix.empty() && qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      add("'$'", "'$'", "JSON path root", CompletionKind::Keyword, 152, 2);
      if (options.snippets) {
        add("'$.field'", "'$.field'", "JSON object member path", CompletionKind::Snippet, 151, 3, 5);
        add("'$[0]'", "'$[0]'", "JSON array element path", CompletionKind::Snippet, 150, 3, 1);
      }
    }
    if (nameSite.sqlServerJsonSearchMode && qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      add("0", "0", "JSON_CONTAINS · equality", CompletionKind::Keyword, 152);
      add("1", "1", "JSON_CONTAINS · LIKE", CompletionKind::Keyword, 151);
    }
    if (nameSite.sqlServerJsonReturnType) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        for (const auto *type : sqlServerJsonValueTypes)
          add(type, type, "JSON_VALUE RETURNING", CompletionKind::Type, 145);
      return;
    }
    if (nameSite.sqlServerJsonKeywords) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        keywordChoices = std::move(nameSite.keywords);
      return;
    }
    if (nameSite.sqliteJsonRoot && prefix.empty())
      add("'$'", "'$'", "SQLite JSON root path", CompletionKind::Keyword, 110);
    if (nameSite.duckDbLambdaArgument && qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      const bool reduce = *nameSite.duckDbLambdaArgument == DuckDbLambdaFunction::Reduce;
      const std::string parameters = reduce ? "lambda acc, x: " : "lambda x: ";
      add("LAMBDA", parameters, "DuckDB list callback", CompletionKind::Snippet, 180, 7, reduce ? 3 : 1);
    }
    if (nameSite.cockroachShardColumns) {
      expect = Expect::ColumnList;
      listColumns = std::move(*nameSite.cockroachShardColumns);
      columnListDetail = "next column of the hash-sharded index key";
      return;
    }
    if (nameSite.sqlServerLocalIndexColumns) {
      expect = Expect::ColumnList;
      listColumns = std::move(*nameSite.sqlServerLocalIndexColumns);
      columnListDetail = "column declared in this table type or variable";
      return;
    }
    if (nameSite.oracleIteratorRecord && !qualifier.empty() && !parameterPrefix) {
      expect = Expect::FixedKeywords;
      ColumnBudget budget(*this);
      for (const auto &column : nameSite.oracleIteratorRecord->columns) {
        if (!budget.visit()) break;
        if (!budget.accept(column.name)) continue;
        add(column.name, spelling(column.name, quotedPrefix), "PL/SQL iterator record field", CompletionKind::Column, 185);
      }
      return;
    }
    if (nameSite.oracleIteratorCursors && !parameterPrefix) {
      ColumnBudget budget(*this);
      for (const auto &cursor : *nameSite.oracleIteratorCursors) {
        stop();
        if ((cursor.weak && !nameSite.oracleIteratorAllowsWeakCursor) ||
            (cursor.cursor && !nameSite.oracleIteratorAllowsNamedCursor) ||
            cursor.name.size() != qualifier.size() + 1 ||
            !std::equal(qualifier.begin(), qualifier.end(), cursor.name.begin())) continue;
        if (!budget.visit()) break;
        const auto &name = cursor.name.back();
        if (!budget.accept(name)) continue;
        add(name, spelling(name, quotedPrefix), cursor.variable ? "PL/SQL REF CURSOR" : "PL/SQL cursor",
            CompletionKind::Cursor, 184);
      }
    }
    if (qualifier.empty() && !parameterPrefix)
      for (const auto &name : nameSite.oracleIteratorCursorParameters) {
        stop();
        auto insertion = spelling(name, quotedPrefix);
        if (!nameSite.oracleIteratorCursorAssociationPresent) insertion += " => ";
        add(name, insertion, "PL/SQL cursor parameter", CompletionKind::RoutineParameter, 186);
      }
    if (!nameSite.oracleIteratorLocals.empty() && qualifier.empty() && !parameterPrefix) {
      punctuationCompletion = true;
      for (const auto &name : nameSite.oracleIteratorLocals)
        add(name, spelling(name, quotedPrefix), "PL/SQL iterator variable", CompletionKind::Variable, 185);
    }
    if (!nameSite.lambdaLocals.empty()) {
      punctuationCompletion = true;
      if (nameSite.duckDbColumnLambdaBody) {
        expect = Expect::FixedKeywords;
        if (qualifier.empty() && !quotedPrefix && !parameterPrefix) functions();
      }
      if (qualifier.empty() && !parameterPrefix)
        for (const auto &name : nameSite.lambdaLocals)
          add(name, spelling(name, quotedPrefix), options.language.extension == SqlExtension::ClickHouse
              ? "ClickHouse lambda parameter" : "DuckDB lambda parameter", CompletionKind::Variable, 185);
      return;
    }
    if (nameSite.mySqlSelectIntoTarget) {
      expect = Expect::VariableTarget;
      if (!before.empty() && wordAt(before, before.size() - 1, "INTO") && !quotedPrefix && !parameterPrefix)
        keywordChoices = {"OUTFILE", "DUMPFILE"};
      return;
    }
    if (nameSite.postgresPageWords) {
      punctuationCompletion = true;
      expect = Expect::FixedKeywords;
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix)
        keywordChoices = *nameSite.postgresPageWords;
      if (nameSite.postgresPaginationValue) {
        postgresPageExpression = true;
        columns();
        variables();
        functions();
      }
      return;
    }
    if (mySqlLoadGrammar() || mySqlFileOutputGrammar() || postgresNotificationGrammar() || sqlServerSetGrammar() || tiDbAdvisorGrammar() || tiDbExplainGrammar() || tiDbSnapshotGrammar() || oracleFlashbackGrammar() || oraclePaginationGrammar() || mySqlJsonValueGrammar() ||
        mySqlJsonMembershipGrammar() || mySqlFullTextGrammar() || postgresJsonPredicateGrammar() ||
        postgresJsonGrammar() || sqlServerMethodGrammar() || sqlServerFullTextGrammar()) return;
    if (dialect == Dialect::SQLServer && before.size() == 1 &&
        (wordAt(before, 0, "CREATE") || wordAt(before, 0, "UPDATE") || wordAt(before, 0, "DROP")) &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix)
      add("STATISTICS", "STATISTICS", "SQL Server optimizer statistics", CompletionKind::Keyword, 150);
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        options.language.postgresAtLeast(10) && before.size() == 1 &&
        (wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP")) &&
        qualifier.empty() && !parameterPrefix && !quotedPrefix)
      add("STATISTICS", "STATISTICS", "PostgreSQL extended statistics", CompletionKind::Keyword, 145);
    if (nameSite.collationName) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (parameterPrefix) return;
      const auto offer = [&](std::initializer_list<const char *> names) {
        for (const auto *name : names)
          add(name, dialect == Dialect::PostgreSQL ? quote(name) :
                    dialect == Dialect::SQLServer ? name : spelling(name, quotedPrefix),
              "collation", CompletionKind::Keyword, 145);
      };
      if (dialect == Dialect::PostgreSQL) {
        if (qualifier.empty() || (qualifier.size() == 1 && qualifier.front() == "pg_catalog"))
          offer({"C", "POSIX", "default"});
      } else if (qualifier.empty()) {
        if (dialect == Dialect::SQLite) offer({"BINARY", "NOCASE", "RTRIM"});
        else if (mysql(dialect)) offer({"utf8mb4_bin", "utf8mb4_general_ci", "utf8mb4_unicode_ci"});
        else if (dialect == Dialect::SQLServer && !quotedPrefix) offer({"database_default"});
      }
      return;
    }
    if (!nameSite.postgresIndexChoices.empty() && !parameterPrefix && !quotedPrefix && qualifier.empty()) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      for (const auto &choice : nameSite.postgresIndexChoices)
        add(choice, choice, options.language.extension == SqlExtension::CockroachDb ? "CockroachDB index" :
            choice == "hnsw" || choice == "ivfflat" ? "pgvector index method" :
            "PostgreSQL index", CompletionKind::Keyword, 148);
      return;
    }
    if (nameSite.collationSuffix && !parameterPrefix && !quotedPrefix && qualifier.empty())
      add("COLLATE", "COLLATE ", "select a comparison or sorting collation", CompletionKind::Keyword, 108);
    if (!nameSite.oracleBulkAttributeMembers.empty()) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!quotedPrefix) keywordChoices = std::move(nameSite.oracleBulkAttributeMembers);
      return;
    }
    if (nameSite.oracleCursorForAttribute) {
      const auto &owner = *nameSite.oracleCursorForAttribute;
      bool visible = owner == "SQL";
      for (auto scope = visibleRoutineScope(); scope && !visible; scope = routine.ast.scopes[scope].parent) {
        bool shadowed = false;
        for (auto id : routine.ast.scopes[scope].symbols) {
          stop();
          const auto &symbol = routine.ast.symbols[id];
          if (symbol.name == owner && routineSymbolVisible(symbol, cursor)) {
            visible = oracleRefcursor(symbol);
            shadowed = true;
            break;
          }
        }
        if (shadowed) break;
        for (auto id : routine.ast.scopes[scope].cursors) {
          stop();
          const auto &cursor = routine.ast.cursors[id];
          if (cursor.name == owner && cursor.origin.end <= result.replacement.begin) {
            visible = true;
            break;
          }
        }
      }
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (visible)
        for (auto name : oracleCursorAttributes) keywordChoices.emplace_back(name);
      if (owner == "SQL" && options.language.extension == SqlExtension::None) {
        add("BULK_ROWCOUNT", "BULK_ROWCOUNT()", "rows affected by one FORALL iteration",
            CompletionKind::Keyword, 155, std::string_view("BULK_ROWCOUNT(").size());
        add("BULK_EXCEPTIONS", "BULK_EXCEPTIONS", "errors from the most recent FORALL",
            CompletionKind::Keyword, 155);
      }
      return;
    }
    if (caseGrammar() || anchoredDeclarationGrammar()) return;
    if (routineSite.oracleForallCollection) {
      expect = Expect::ScalarVariable;
      punctuationCompletion = true;
      return;
    }
    if (oracleCollectionIndexSite || routineSite.oracleForallBoundStart) {
      expect = Expect::Expression;
      expressionSlot = punctuationCompletion = true;
      if (routineSite.oracleForallBoundStart && qualifier.empty() && !quotedPrefix && !parameterPrefix) {
        add("INDICES OF", "INDICES OF ", "iterate over populated indices", CompletionKind::Keyword, 150);
        add("VALUES OF", "VALUES OF ", "use a collection of indices", CompletionKind::Keyword, 150);
      }
      return;
    }
    if (routineSite.oracleIterationRefCursor)
      cursorNames(true, false, !*routineSite.oracleIterationRefCursor, !routineSite.oracleCollectionIterationCursor);
    else if (routineSite.oracleCursorForStart || routineSite.postgresCursorForStart)
      cursorNames();
    if (routineSite.oracleIterationControlStart && !quotedPrefix && !parameterPrefix && qualifier.empty()) {
      const bool reversed = !before.empty() && wordAt(before, before.size() - 1, "REVERSE");
      if (*routineSite.oracleIterationControlStart) {
        expect = Expect::FixedKeywords;
        keywordChoices = reversed ? std::vector<std::string>{"PAIRS OF"} :
                                    std::vector<std::string>{"PAIRS OF", "REVERSE PAIRS OF"};
        return;
      }
      expect = Expect::Expression;
      if (!reversed) {
        if (!routineSite.oracleCursorForStart && !routineSite.oracleIterationRefCursor) cursorNames(false);
        add("REPEAT", "REPEAT", "re-evaluate an iteration expression", CompletionKind::Keyword, 150);
        add("REVERSE", "REVERSE", "reverse an iteration range or collection", CompletionKind::Keyword, 150);
      }
      add("VALUES OF", "VALUES OF", "iterate over collection values", CompletionKind::Keyword, 150);
      add("INDICES OF", "INDICES OF", "iterate over collection indices", CompletionKind::Keyword, 150);
      return;
    }
    if (routineSite.cursorOpenQueryStart) {
      expect = Expect::QueryStart;
      if (dialect == Dialect::PostgreSQL)
        add("EXECUTE", "EXECUTE", "dynamic cursor query", CompletionKind::Keyword, 150);
      if (dialect == Dialect::Oracle) {
        if (!routineSite.oracleCursorOpenStatic) expect = Expect::Expression;
        add("SELECT", "SELECT", "static cursor query", CompletionKind::Keyword, 150);
        add("WITH", "WITH", "static cursor query", CompletionKind::Keyword, 150);
      }
      return;
    }
    for (const auto &name : routineSite.cursorArguments)
      add(name, spelling(name, quotedPrefix) + (routineSite.cursorAssociationPresent ? "" : " => "),
          "cursor parameter", CompletionKind::RoutineParameter, 152);
    if (routineSite.queryForStart && !quotedPrefix && !parameterPrefix && qualifier.empty()) {
      expect = Expect::Expression;
      for (auto word : {"SELECT", "WITH"})
        add(word, word, "query loop source", CompletionKind::Keyword, 150);
      if (routineSite.oracleDynamicIteratorStart)
        add("EXECUTE IMMEDIATE", "EXECUTE IMMEDIATE ", "dynamic query loop source", CompletionKind::Keyword, 150);
      if (dialect == Dialect::PostgreSQL)
        for (auto word : {"TABLE", "VALUES", "EXECUTE"})
          add(word, word, "query loop source", CompletionKind::Keyword, 150);
      return;
    }
    if (routineSite.returnQueryStart) {
      if (dialect == Dialect::SQLServer) keywordChoices = {"SELECT", "WITH"};
      else keywordChoices = {"SELECT", "WITH", "VALUES", "TABLE", "EXECUTE"};
      expect = Expect::FixedKeywords;
      return;
    }
    if (nameSite.routineIdentity) {
      expect = Expect::Type;
      punctuationCompletion = true;
      if (catalog && qualifier.empty()) {
        const auto &site = *nameSite.routineIdentity;
        const auto offer = [&](bool procedure) {
          for (const auto &routine : catalog->findRoutines(names, site.name, procedure)) {
            stop();
            if (!routine.parameters || site.index >= routine.parameters->size()) continue;
            const auto &parameter = (*routine.parameters)[site.index];
            if (site.outputOnly != parameter.outputOnly || parameter.typeName.empty() ||
                !nameMatch(parameter.typeName, fold(prefix), false).has_value())
              continue;
            if (catalogTypeFromText(dialect, parameter.typeName))
              add(parameter.typeName, parameter.typeName, "routine overload · " + routine.name,
                  CompletionKind::Type, 150);
          }
        };
        if (site.object != ObjectKind::Procedure) offer(false);
        if (site.object != ObjectKind::Function) offer(true);
      }
      return;
    }
    if (loadableFunctionGrammar() || executeModuleGrammar()) return;
    if (nameSite.sqlServerOutputIntoColumn) {
      sqlServerLocalWriteTarget = nameSite.sqlServerOutputIntoLocal;
      expect = Expect::WriteColumn;
      columnListTarget = nameSite.columnTable;
      if (cursorQuery && cursorQuery->outputInto)
        for (const auto &column : cursorQuery->outputInto->columns) {
          stop();
          assignedColumns.insert(key(column));
        }
      return;
    }
    if (nameSite.sqlServerTableVariable) {
      expect = Expect::Relation;
      return;
    }
    if (nameSite.sqlServerCursorDestination || nameSite.sqlServerWriteVariable) {
      expect = Expect::VariableTarget;
      return;
    }
    if (nameSite.sqlServerCursorUpdateColumns) {
      expect = Expect::CursorUpdateColumn;
      return;
    }
    if (nameSite.cursorName) {
      expect = Expect::FixedKeywords;
      keywordChoices = std::move(nameSite.keywords);
      if (dialect == Dialect::Oracle || dialect == Dialect::Firebird)
        cursorNames(false, dialect == Dialect::Firebird);
      if ((dialect == Dialect::SQLServer && !nameSite.sqlServerGlobalCursor) ||
          dialect == Dialect::PostgreSQL)
        variables(true);
      if (dialect == Dialect::SQLServer && qualifier.empty() && !parameterPrefix)
        for (const auto &[name, global] : routineSite.sqlServerDeclaredCursors) {
          stop();
          if (!nameSite.sqlServerGlobalCursor || global)
            add(name, spelling(name, quotedPrefix), "cursor declared in this routine",
                CompletionKind::Cursor, 148);
        }
      if (dialect == Dialect::SQLServer && declarations && qualifier.empty()) {
        const auto cursors = rankedNames(CompletionKind::Cursor, [&](std::size_t count, const auto &matches) {
          return declarations->sqlServerCursorNames(nameSite.sqlServerGlobalCursor, count, [&](const auto &name) {
            return (!parameterPrefix || (!name.empty() && name.front() == '@')) && matches(name);
          });
        });
        for (const auto &name : cursors) {
          stop();
          const bool variable = !name.empty() && name.front() == '@';
          add(name, variable ? name : spelling(name, quotedPrefix), "cursor declared in this script",
              CompletionKind::Cursor, 148);
        }
      }
      if (declarations && dialect == Dialect::PostgreSQL && qualifier.empty() && !parameterPrefix) {
        const auto keyword = [&](const std::string &name) {
          static const std::set<std::string> reserved = {
              "all", "from", "in", "next", "prior", "first", "last", "absolute", "relative",
              "forward", "backward"};
          return reserved.count(name);
        };
        const auto cursors = rankedNames(CompletionKind::Cursor, [&](std::size_t count, const auto &matches) {
          return declarations->cursorNames(count, matches);
        });
        for (const auto &name : cursors) {
          stop();
          add(name, spelling(name, quotedPrefix || keyword(name)), "cursor declared in this script", CompletionKind::Cursor, 145);
        }
      }
      return;
    }
    if (nameSite.preparedName) {
      expect = Expect::FixedKeywords;
      keywordChoices = std::move(nameSite.keywords);
      if (declarations && qualifier.empty() && !parameterPrefix) {
        const auto prepared = rankedNames(CompletionKind::PreparedStatement, [&](std::size_t count, const auto &matches) {
          return declarations->preparedNames(count, matches);
        });
        for (const auto &name : prepared) {
          stop();
          add(name, spelling(name, quotedPrefix), "prepared in this SQL script", CompletionKind::PreparedStatement, 145);
        }
      }
      return;
    }
    if (nameSite.typeName) {
      expect = Expect::Type;
      punctuationCompletion = true;
      return;
    }
    if (mysqlHandlerGrammar()) return;
    if (nameSite.kind == NameCompletionKind::SqlServerDropStatisticsName) {
      if (catalog && !qualifier.empty() && catalog->findTable(names, qualifier)) {
        expect = Expect::FixedKeywords;
        punctuationCompletion = true;
        sqlServerStatisticsNames(qualifier);
      } else {
        expect = Expect::Relation;
      }
      return;
    }
    if (nameSite.kind == NameCompletionKind::SqlServerAlterIndexName ||
        nameSite.kind == NameCompletionKind::SqlServerStatisticsName) {
      const bool statistics = nameSite.kind == NameCompletionKind::SqlServerStatisticsName;
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (qualifier.empty() && !parameterPrefix) {
        if (!quotedPrefix) {
          if (statistics) keywordChoices = std::move(nameSite.keywords);
          else keywordChoices.emplace_back("ALL");
        }
        if (catalog) {
          const auto description = [&](const std::string &owner) {
            return owner + (catalog->current() ? "" : " · cached");
          };
          if (!nameSite.columnTable.empty()) {
            if (statistics) sqlServerStatisticsNames(nameSite.columnTable);
            for (const auto &index : rankedTableObjects(nameSite.columnTable, CatalogObjectKind::Index)) {
              stop();
              add(index, spelling(index, quotedPrefix), description(nameSite.columnTable.back()),
                  CompletionKind::Index, 148);
            }
          } else if (!statistics) {
            const auto inDatabase = [&](const auto &db, const auto &, const auto &name,
                                        const auto &) -> std::optional<std::string> {
              if (!db.empty() && key(db) != key(names.database)) return {};
              return name;
            };
            for (const auto &index : rankedObjects(names, CatalogObjectKind::Index, CompletionKind::Index, inDatabase))
              add(index.name, spelling(index.name, quotedPrefix), description(index.parent),
                  CompletionKind::Index, 140);
          }
        }
      }
      return;
    }
    if (nameSite.partitionKeyColumns) {
      expect = Expect::ColumnList;
      listColumns = *nameSite.partitionKeyColumns;
      columnListDetail = "partition key column declared in this table";
      return;
    }
    if (!nameSite.postgresTypeAttributeTarget.empty()) {
      expect = Expect::ColumnList;
      columnListDetail = "composite type attribute";
      if (catalog && qualifier.empty())
        if (const auto type = catalog->findPostgresType(names, nameSite.postgresTypeAttributeTarget);
            type && type->postgresType && type->postgresType->composite)
          for (const auto &column : type->postgresType->composite->columns)
            listColumns.push_back(column.name);
      return;
    }
    if (nameSite.kind == NameCompletionKind::PostgresTableIndexName) {
      expect = Expect::FixedKeywords;
      if (qualifier.empty() && !parameterPrefix) {
        addTableIndexCompletions(nameSite.columnTable, {}, nameSite.cockroachExcludedIndexes);
        if (nameSite.cockroachIndexShorthand && options.snippets && !quotedPrefix &&
            prefix.empty() && result.replacement.begin == result.replacement.end) {
          const std::string flags = "{FORCE_INDEX=}";
          add(flags, flags, "指定扫描索引", CompletionKind::Snippet, 139, flags.size() - 1);
          add("{NO_FULL_SCAN}", "{NO_FULL_SCAN}", "禁止全表扫描", CompletionKind::Snippet, 138);
        }
      }
      return;
    }
    if (nameSite.kind == NameCompletionKind::PostgresTableTriggerName) {
      expect = Expect::FixedKeywords;
      if (!qualifier.empty() || parameterPrefix || nameSite.columnTable.empty()) return;
      if (!quotedPrefix) keywordChoices = nameSite.keywords;
      if (!catalog) return;
      const auto &table = nameSite.columnTable;
      const auto owner = catalog->findTable(names, table);
      const auto tableSchema = owner ? owner->schema : (table.size() >= 2 ? table[table.size() - 2] : names.schema);
      const auto onTable = [&](const auto &, const auto &schema, const auto &name,
                               const auto &parent) -> std::optional<std::string> {
        if (key(parent) != key(table.back()) || (!tableSchema.empty() && key(schema) != key(tableSchema))) return {};
        return name;
      };
      for (const auto &entry : rankedObjects(names, CatalogObjectKind::Trigger, CompletionKind::Trigger, onTable))
        add(entry.name, spelling(entry.name, quotedPrefix), "trigger on " + table.back(), CompletionKind::Trigger, 148);
      return;
    }
    if (nameSite.kind == NameCompletionKind::MySqlAlterIndexName) {
      expect = Expect::FixedKeywords;
      if (!parameterPrefix && qualifier.empty()) {
        if (!quotedPrefix) keywordChoices = std::move(nameSite.keywords);
        if (catalog && !nameSite.columnTable.empty()) {
          const auto eligible = [&](const std::string &index) {
            return isOlapExtension(options.language.extension) || asciiUpper(index) != "PRIMARY";
          };
          for (const auto &index : rankedTableObjects(nameSite.columnTable, CatalogObjectKind::Index, eligible)) {
            stop();
            add(index, spelling(index, quotedPrefix || asciiUpper(index) == "PRIMARY"),
                nameSite.columnTable.back(), CompletionKind::Index, 148);
          }
        }
      }
      return;
    }
    if (nameSite.ttlColumns) {
      if (!qualifier.empty() || parameterPrefix) {
        expect = Expect::FixedKeywords;
      } else if (wordAt(before, 0, "CREATE")) {
        expect = Expect::ColumnList;
        listColumns = *nameSite.ttlColumns;
        columnListDetail = dialect == Dialect::TiDB ? "TiDB TTL date column" : "Spanner TTL timestamp column";
      } else {
        expect = Expect::WriteColumn;
        columnListTarget = nameSite.columnTable;
      }
      return;
    }
    if (nameSite.kind == NameCompletionKind::MySqlIndexColumn) {
      expect = Expect::ColumnList;
      indexExpressionList = nameSite.mysqlIndexExpression;
      if (!qualifier.empty()) {
        if (!indexExpressionList || qualifier.size() > nameSite.columnTable.size() ||
            !std::equal(qualifier.rbegin(), qualifier.rend(), nameSite.columnTable.rbegin(),
                        [&](const auto &a, const auto &b) { return key(a) == key(b); }))
          return;
      }
      if (!indexExpressionList)
        if (const auto list = openColumnList()) excludeEarlierListColumns(*list);
      const auto fill = [&](const TableDefinition &table) {
        ColumnBudget budget(*this);
        for (const auto &column : table.columns) {
          stop();
          if (indexExpressionList && dialect == Dialect::MySQL &&
              options.language.extension == SqlExtension::None && column.mysqlAutoIncrement) continue;
          if (assignedColumns.count(key(column.name))) continue;
          if (!budget.visit()) break;
          if (budget.accept(column.name)) appendCatalogColumn(column);
        }
      };
      if (cursorQuery && !cursorQuery->tables.empty() &&
          cursorQuery->tables.back().definition)
        fill(*cursorQuery->tables.back().definition);
      else if (nameSite.mysqlIndexDeclaration || !nameSite.mysqlInlineIndexColumns.empty())
        listColumns = std::move(nameSite.mysqlInlineIndexColumns);
      else if (catalog)
        if (const auto table = catalog->findTable(names, nameSite.columnTable)) fill(*table);
      return;
    }
    if (nameSite.sqlServerIndexPartitionExpression) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      if (!quotedPrefix && !parameterPrefix && qualifier.empty()) keywordChoices = nameSite.keywords;
      variables();
      functions();
      return;
    }
    if (nameSite.clickHouseInterpolationTarget) {
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      clickHouseInterpolationColumns();
      return;
    }
    if (nameSite.tiDbHistoricalName || nameSite.tiDbRecoveryDestination) {
      expect = Expect::FixedKeywords;
      if (nameSite.tiDbHistoricalName) {
        punctuationCompletion = true;
        tiDbHistoricalNames(*nameSite.tiDbHistoricalName);
        if (!quotedPrefix && !parameterPrefix && qualifier.empty())
          keywordChoices = std::move(nameSite.keywords);
      }
      return;
    }
    if (dialect == Dialect::MySQL && nameSite.kind == NameCompletionKind::LockRelation &&
        cursorQuery && !cursorQuery->rowLocks.empty()) {
      expect = Expect::FixedKeywords;
      for (const auto &entry : cursorQuery->scope.tables) {
        stop();
        const auto &table = cursorQuery->tables.at(entry.table);
        if (!table.pseudo && (qualifier.empty() ||
            (qualifier.size() == 1 && table.alias.empty() && table.name.size() == 2 &&
             key(table.name.front()) == key(qualifier.front()))))
          add(entry.name, spelling(entry.name, quotedPrefix), "relation in this SELECT", CompletionKind::Alias, 145);
      }
      return;
    }
    if (privilegeGrammar()) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices.insert(keywordChoices.end(), nameSite.keywords.begin(), nameSite.keywords.end());
      return;
    }
    // The synthetic SELECT used to compile a PSQL scalar can suggest query
    // prefixes such as FIRST and SKIP. The editor is in the scalar itself.
    const bool firebirdScalar = routine.ast.firebirdModule && routineQueryContext &&
        routineQueryContext->environment != SemanticEnvironment::Sql && expressionSlot;
    if (!firebirdScalar && qualifier.empty() && !quotedPrefix && !parameterPrefix)
      for (const auto &word : nameSite.expressionKeywords)
        add(word, word + " ", "optional keyword before an expression", CompletionKind::Keyword, 120);
    if (oracleReturningProjection) {
      expect = Expect::Expression;
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        for (const auto &word : nameSite.keywords)
          add(word, word + " ", "Oracle RETURNING row version", CompletionKind::Keyword, 150);
      return;
    }
    if (nameSite.spannerChangeReadFunction && catalog && !parameterPrefix) {
      const bool postgres = options.language.extension == SqlExtension::SpannerPostgres;
      if (qualifier.empty() || (postgres && qualifier.size() == 1 && qualifier.front() == "spanner")) {
        auto scope = names;
        if (postgres) scope.schema = "public";
        const std::string schema = postgres && qualifier.empty() ? "spanner." : "";
        const std::string stem = postgres ? "read_json_" : "READ_";
        const bool shortName = fold(prefix).rfind("READ", 0) == 0;
        const auto functionLabel = [&](const auto &, const auto &, const auto &name, const auto &) {
          return shortName ? stem + name : schema + stem + name;
        };
        for (const auto &stream : rankedObjects(scope, CatalogObjectKind::ChangeStream,
                                                CompletionKind::Function, functionLabel)) {
          const auto name = stem + stream.name;
          const bool quoted = quotedPrefix || (postgres && canonicalIdentifier(dialect, name, false) != name);
          const auto label = schema + name;
          const auto insertion = schema + spelling(name, quoted);
          add(label, insertion + "()", "Spanner change stream", CompletionKind::Function, 152,
              insertion.size() + 1, 0, {std::size_t(-1), std::size_t(-1)}, shortName ? name : label);
        }
      }
    }
    if (nameSite.kind == NameCompletionKind::VerticaProjection) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices = std::move(nameSite.keywords);
      objectKind = CatalogObjectKind::Projection;
      expect = Expect::CatalogObject;
      return;
    }
    if (nameSite.kind == NameCompletionKind::SpannerStreamRelation ||
        nameSite.kind == NameCompletionKind::SpannerChangeStream) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices = std::move(nameSite.keywords);
      objectKind = nameSite.kind == NameCompletionKind::SpannerStreamRelation
          ? CatalogObjectKind::Table : CatalogObjectKind::ChangeStream;
      expect = Expect::CatalogObject;
      return;
    }
    if (nameSite.exasolPreferenceExpression) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        for (const auto &word : nameSite.keywords)
          add(word, word, "Exasol Skyline preference", CompletionKind::Keyword, 145);
      expect = Expect::Expression;
      punctuationCompletion = true;
      return;
    }
    if (!nameSite.keywords.empty() && !firebirdScalar) {
      if (nameSite.kind == NameCompletionKind::Table &&
          (options.language.extension == SqlExtension::Spanner || options.language.extension == SqlExtension::SpannerPostgres)) {
        if (!quotedPrefix && !parameterPrefix && qualifier.empty())
          for (const auto &word : nameSite.keywords)
            add(word, word, "Spanner interleave clause", CompletionKind::Keyword, 150);
        objectKind = CatalogObjectKind::Table;
        expect = Expect::CatalogObject;
        return;
      }
      if (nameSite.kind == NameCompletionKind::MaterializedView) {
        if (!quotedPrefix && !parameterPrefix && qualifier.empty())
          for (const auto &word : nameSite.keywords)
            add(word, word, "materialized view option", CompletionKind::Keyword, 150);
        objectKind = CatalogObjectKind::MaterializedView;
        expect = Expect::CatalogObject;
        return;
      }
      const bool triggerTarget = nameSite.kind == NameCompletionKind::Relation && dialect == Dialect::SQLServer &&
          (wordAt(before, 0, "ENABLE") || wordAt(before, 0, "DISABLE")) && wordAt(before, 1, "TRIGGER");
      if (nameSite.kind == NameCompletionKind::LockRelation || triggerTarget) {
        if (!quotedPrefix && !parameterPrefix && qualifier.empty())
          for (const auto &word : nameSite.keywords)
            add(word, word, triggerTarget ? "SQL Server trigger scope" : "table lock clause", CompletionKind::Keyword, 150);
        expect = Expect::Relation;
        return;
      }
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices = std::move(nameSite.keywords);
      punctuationCompletion = nameSite.keywordPunctuation;
      expect = Expect::FixedKeywords;
      return;
    }
    if (hasFeatureGrammar({dialect, options.language.extension}, SqlFeature::CockroachReturningNothing) &&
        cursorQuery && (cursorQuery->kind == StatementKind::Insert || cursorQuery->kind == StatementKind::Update ||
                        cursorQuery->kind == StatementKind::Delete) &&
        !before.empty() && wordAt(before, before.size() - 1, "RETURNING") && qualifier.empty() &&
        !quotedPrefix && !parameterPrefix)
      add("NOTHING", "NOTHING", "return no result rows", CompletionKind::Keyword, 145);
    if (!nameSite.sqlServerExecKeywords.empty()) {
      keywordChoices = std::move(nameSite.sqlServerExecKeywords);
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      return;
    }
    if (nameSite.sqlServerExecResultType) {
      expect = Expect::Type;
      return;
    }
    if (routineSite.preparedNameTarget) {
      if (qualifier.empty() && !parameterPrefix)
        for (const auto &name:routineSite.preparedNames)
          add(name,spelling(name,quotedPrefix),"prepared in this procedure",CompletionKind::PreparedStatement,145);
      expect=Expect::FixedKeywords;
      return;
    }
    if (routineSite.labelTarget) {
      if (qualifier.empty() && !parameterPrefix) {
        for (const auto &[label,loop]:routineSite.labels)
          add(label,spelling(label,quotedPrefix),loop?"loop label":"block label",CompletionKind::Label,150);
        if (!quotedPrefix) keywordChoices = std::move(routineSite.keywords);
      }
      expect=Expect::FixedKeywords;
      return;
    }
    using AssignmentDefault = RoutineCompletionSite::AssignmentDefault;
    if (routineSite.mysqlAssignmentDefault && routineSite.mysqlAssignmentDefault != AssignmentDefault::Unavailable &&
        qualifier.empty() && !quotedPrefix && !parameterPrefix) {
      const auto detail = routineSite.mysqlAssignmentDefault == AssignmentDefault::MariaDbTriggerField
          ? "native MariaDB trigger field initialization" : "re-evaluate the declared variable default";
      add("DEFAULT", "DEFAULT", detail, CompletionKind::Keyword, 135);
    }
    if (routineSite.variableTarget) {
      if (!quotedPrefix && !parameterPrefix && qualifier.empty())
        keywordChoices=std::move(routineSite.keywords);
      expect=Expect::VariableTarget;
      return;
    }
    if (routine.ast.firebirdModule && !before.empty() && isSymbol(before.back(), ":")) {
      expect = Expect::ScalarVariable;
      punctuationCompletion = true;
      return;
    }
    // ON accepts both a DML target and a scope keyword. Keep the table
    // list available when the routine parser also offered DATABASE / ALL SERVER.
    if (dialect == Dialect::SQLServer && routineSite.triggerRelation) {
      if (!quotedPrefix && qualifier.empty() && !parameterPrefix)
        for (const auto &word : routineSite.keywords)
          grammarKeyword(word, "trigger scope", 145);
      expect = Expect::Relation;
      nameSite.kind = NameCompletionKind::Relation;
      return;
    }
    if (((!quotedPrefix && !routineSite.keywords.empty()) || !routineSite.conditionNames.empty()) &&
        !parameterPrefix && qualifier.empty()) {
      if (!quotedPrefix) keywordChoices=std::move(routineSite.keywords);
      for (const auto &condition:routineSite.conditionNames)
        add(condition,spelling(condition,quotedPrefix),"declared SQLSTATE condition",CompletionKind::Variable,145);
      expect=Expect::FixedKeywords;
      return;
    }
    if (routineSite.scalarVariable) {
      expect=Expect::ScalarVariable;
      return;
    }
    if (!routineSite.mariaDbTriggerUpdateColumnTable.empty()) {
      expect = Expect::WriteColumn;
      columnListTarget = std::move(routineSite.mariaDbTriggerUpdateColumnTable);
      return;
    }
    if (routineSite.triggerRelation) {
      expect = Expect::Relation;
      nameSite.kind = NameCompletionKind::Relation;
      return;
    }
    if (routine.ast.damengTrigger && (parameterPrefix ||
        (!qualifier.empty() && !qualifier.front().empty() && qualifier.front().front() == ':'))) {
      expect = parameterPrefix && routineSite.statement && !routineSite.damengTriggerCondition
          ? Expect::VariableTarget : Expect::ScalarVariable;
      return;
    }
    if (routine.ast.damengTrigger && routineSite.damengTriggerCondition) {
      expect = Expect::Expression;
      return;
    }
    if (routineSite.cursorName) {
      expect = Expect::CursorName;
      if (dialect == Dialect::PostgreSQL) {
        variables(true);
      }
      if (dialect == Dialect::PostgreSQL || dialect == Dialect::Firebird)
        for (const auto &word : routineSite.cursorKeywords)
          add(word, word, "cursor direction", CompletionKind::Keyword, 142);
      return;
    }
    if (routineSite.oraclePackageName) {
      expect = Expect::CatalogObject;
      objectKind = CatalogObjectKind::Package;
      return;
    }
    if (routineSite.oracleProcedureName && !qualifier.empty()) {
      expect = Expect::Procedure;
      return;
    }
    if (routineSite.statement && !quotedPrefix && !parameterPrefix &&
        qualifier.empty()) {
      if (!afterRoutineEnd) {
        if (routineSite.sqlServerLoopJump) {
          add("BREAK", "BREAK;", "exit the innermost WHILE", CompletionKind::Keyword, 150);
          add("CONTINUE", "CONTINUE;", "restart the innermost WHILE", CompletionKind::Keyword, 150);
        }
        expect = Expect::Statement;
        return;
      }
      if (routineSite.closingKeyword) {
        expect = Expect::FixedKeywords;
        endRoutineBlockCompletion(*routineSite.closingKeyword, true);
        return;
      }
    }
    if (unpivotInputGrammar() || unpivotHeaderGrammar() || pivotGrammar()) return;
    if (sqlServerOutput) {
      if (cursorQuery->kind==StatementKind::Merge && qualifier.empty() && !parameterPrefix && !quotedPrefix)
        add("$action","$action","MERGE action · nvarchar(10)",CompletionKind::Column,155);
      return;
    }
    if (nameSite.derbyTrigger) {
      const auto &site = *nameSite.derbyTrigger;
      const auto contains = [&](const auto &aliases, std::string_view name) {
        return std::find(aliases.begin(), aliases.end(), name) != aliases.end();
      };
      if (qualifier.size() == 1 && (contains(site.rows, qualifier.front()) || contains(site.tables, qualifier.front()))) {
        if (std::none_of(visible.begin(), visible.end(), [&](const auto &relation) {
              return relation.alias == qualifier.front() && relation.table.definition && !relation.table.pseudo;
            })) {
          expect = Expect::WriteColumn;
          columnListTarget = site.target;
          return;
        }
      } else if (qualifier.empty()) {
        for (const auto &name : site.rows)
          add(name, spelling(name, quotedPrefix) + qualifierSuffix(), "Derby transition row", CompletionKind::Alias, 145);
        if (nameSite.kind == NameCompletionKind::Table || nameSite.kind == NameCompletionKind::Relation)
          for (const auto &name : site.tables)
            add(name, spelling(name, quotedPrefix), "Derby transition table", CompletionKind::Table, 145);
      }
    }
    if (nameSite.postgresTriggerWhen) {
      const auto &site = *nameSite.postgresTriggerWhen;
      if (qualifier.empty()) {
        if (site.oldRow) add("old", "old.", "trigger row before the change", CompletionKind::Table, 141);
        if (site.newRow) add("new", "new.", "trigger row after the change", CompletionKind::Table, 141);
        punctuationCompletion = true;
      } else {
        const auto &row = qualifier.front();
        if (qualifier.size() == 1 && ((row == "old" && site.oldRow) || (row == "new" && site.newRow))) {
          expect = Expect::WriteColumn;
          columnListTarget = site.table;
        } else expect = Expect::FixedKeywords;
        return;
      }
    }
    if (oracleMacroOperandGrammar()) return;
    if (rowSourceArgument) {
      namedCallArgumentGrammar();
      return;
    }
    if (usingJoin) {
      expect = Expect::JoinColumn;
      return;
    }
    if (sqliteMaintenanceGrammar() || tableIndexHintGrammar() || postgresCteTraversalGrammar()) return;
    if (triggerRowGrammar() || constraintColumnGrammar() || indexColumnGrammar() ||
        conflictColumnGrammar() || conflictAssignmentGrammar() || openGaussDuplicateGrammar() || conflictActionGrammar() ||
        postgresReturningGrammar() || postgresIdentityOverrideGrammar() ||
        outputIntoGrammar() || writeColumnGrammar() || referenceColumnGrammar()) return;
    aliasClause = aliasClauseAtCursor();
    if (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(options.language.extension) &&
        !quotedPrefix && qualifier.empty() && before.size() >= 2 &&
        wordAt(before, before.size() - 1, "DISTINCT") &&
        wordAt(before, before.size() - 2, "SELECT"))
      add("ON", "ON ()", "select one row per key", CompletionKind::Keyword, 170, 4);
    if (aliasClause == AliasClause::OrderBy && (cursorQuery->setOperation || cursorQuery->mySqlQueryGroup)) {
      expect = Expect::OutputColumn;
      return;
    }
    if (options.language.extension == SqlExtension::StarRocks &&
        !quotedPrefix && qualifier.empty() && !parameterPrefix) {
      const bool viewCommand = wordAt(before, 0, "CREATE") || wordAt(before, 0, "ALTER");
      if (before.size() == 1 && wordAt(before, 0, "CANCEL")) {
        keywordChoices = {"REFRESH MATERIALIZED VIEW"};
        expect = Expect::FixedKeywords;
        return;
      }
      if (before.size() == 1 && viewCommand)
        add("MATERIALIZED VIEW", "MATERIALIZED VIEW ", "StarRocks materialized view", CompletionKind::Keyword, 140);
      if (viewCommand && before.size() == 2 && wordAt(before, 1, "MATERIALIZED")) {
        keywordChoices = {"VIEW"};
        expect = Expect::FixedKeywords;
        return;
      }
    }
    if (dialect == Dialect::PostgreSQL && options.language.extension == SqlExtension::None &&
        before.size() == 1 && (wordAt(before, 0, "ALTER") || wordAt(before, 0, "DROP")) &&
        !quotedPrefix && qualifier.empty() && !parameterPrefix)
      add("VIEW", "VIEW ", "PostgreSQL 视图", CompletionKind::Keyword, 140);
    if (isOlapExtension(options.language.extension) && before.size() == 1 && wordAt(before, 0, "DROP") &&
        !quotedPrefix && qualifier.empty() && !parameterPrefix)
      add("MATERIALIZED VIEW", "MATERIALIZED VIEW ", "DROP MATERIALIZED VIEW", CompletionKind::Keyword, 140);
    if (mysqlPartitionGrammar() || vendorTableGrammar() || distributionGrammar()) return;
    if(inspectionGrammar())return;
    if (namedCallArgumentGrammar() || groupConcatGrammar() || oracleListAggGrammar() || orderedSetGrammar()) return;
    if(windowReferenceGrammar() || windowGrammar())return;
    if(fetchGrammar())return;
    if(pgDiagnosticsGrammar())return;
    if(selectIntoGrammar())return;
    if(temporalGrammar())return;
    if (mysqlViewHeaderGrammar()) return;
    if (alterTableGrammar()) return;
    switch (nameSite.kind) {
    case NameCompletionKind::AliasDeclaration:
    case NameCompletionKind::SpannerStreamRelation:
    case NameCompletionKind::SpannerChangeStream:
      return;
    case NameCompletionKind::TableColumn:
      expect = Expect::WriteColumn;
      for (const auto &column : nameSite.oracleViewKeyColumns) assignedColumns.insert(key(column));
      for (const auto &column : nameSite.oracleMergeInsertColumns) assignedColumns.insert(key(column));
      if (nameSite.oracleAssignmentTarget && cursorQuery && cursorQuery->kind == StatementKind::Merge) {
        for (const auto &column : cursorQuery->oracleMergeOnColumns) assignedColumns.insert(key(column));
        for (const auto &clause : cursorQuery->mergeClauses) {
          for (const auto &assignment : clause.assignments) {
            stop();
            for (const auto id : assignment.targets) {
              const auto &target = cursorQuery->expressions.at(id);
              if (!target.name.empty()) assignedColumns.insert(key(target.name.back()));
            }
          }
        }
      }
      if (nameSite.spannerStreamSelectedColumns)
        for (const auto &column : *nameSite.spannerStreamSelectedColumns) assignedColumns.insert(key(column));
      if (qualifier.empty() || (qualifier.size() == 1 && key(qualifier.front()) == key(nameSite.columnAlias)))
        columnListTarget = std::move(nameSite.columnTable);
      return;
    case NameCompletionKind::Procedure:
      expect = Expect::Procedure;
      return;
    case NameCompletionKind::TriggerFunction:
      expect = Expect::TriggerFunction;
      return;
    case NameCompletionKind::FunctionObject:
    case NameCompletionKind::ProcedureObject:
      objectKind = nameSite.kind == NameCompletionKind::FunctionObject
          ? CatalogObjectKind::Function : CatalogObjectKind::Procedure;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::RoutineObject:
      expect = Expect::RoutineObject;
      return;
    case NameCompletionKind::QualifiedRelationColumn:
      if (catalog && catalog->findTable(names, nameSite.columnTable)) {
        expect = Expect::WriteColumn;
        columnListTarget = std::move(nameSite.columnTable);
      } else {
        expect = Expect::Relation;
      }
      return;
    case NameCompletionKind::MySqlAlterIndexName:
    case NameCompletionKind::MySqlIndexColumn:
    case NameCompletionKind::PostgresTableIndexName:
    case NameCompletionKind::PostgresTableTriggerName:
    case NameCompletionKind::VerticaProjection:
    case NameCompletionKind::SqlServerAlterIndexName:
    case NameCompletionKind::SqlServerStatisticsName:
    case NameCompletionKind::SqlServerDropStatisticsName:
      return;
    case NameCompletionKind::SqlServerAlterIndexRelation:
    case NameCompletionKind::LockRelation:
    case NameCompletionKind::RowSource:
    case NameCompletionKind::RowFunction:
    case NameCompletionKind::TableQuery:
    case NameCompletionKind::Relation:
      expect = Expect::Relation;
      return;
    case NameCompletionKind::IndexRelation:
      expect = Expect::FixedKeywords;
      punctuationCompletion = true;
      objects(CatalogObjectKind::Table);
      objects(CatalogObjectKind::MaterializedView);
      if (qualifier.empty() && !quotedPrefix && !parameterPrefix && !before.empty() &&
          wordAt(before, before.size() - 1, "ON"))
        add("ONLY", "ONLY ", "index this relation without descendants", CompletionKind::Keyword, 140);
      return;
    case NameCompletionKind::Table:
      objectKind = CatalogObjectKind::Table;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::View:
      objectKind = CatalogObjectKind::View;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::Schema:
      objectKind = CatalogObjectKind::Schema;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::Database:
      objectKind = CatalogObjectKind::Database;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::Sequence:
      objectKind = CatalogObjectKind::Sequence;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::TypeObject:
      objectKind = CatalogObjectKind::Type;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::MaterializedView:
      objectKind = CatalogObjectKind::MaterializedView;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::Package:
      objectKind = CatalogObjectKind::Package;
      expect = Expect::CatalogObject;
      return;
    case NameCompletionKind::UpdateAssignmentTarget:
    case NameCompletionKind::MySqlHandlerName:
    case NameCompletionKind::MySqlHandlerIndex:
    case NameCompletionKind::OracleSynonym:
    case NameCompletionKind::OracleSynonymTarget:
    case NameCompletionKind::OracleIndexName:
    case NameCompletionKind::OracleDatabaseLink:
    case NameCompletionKind::PostgresForeignWrapper:
    case NameCompletionKind::PostgresForeignServer:
    case NameCompletionKind::PostgresEventTrigger:
    case NameCompletionKind::PostgresEventTriggerFunction:
    case NameCompletionKind::OceanBaseTableGroup:
    case NameCompletionKind::MySqlAccount:
    case NameCompletionKind::None:
      break;
    }
    if (routineHeader && (expressionSlot || nameSite.expression)) return;
    if (nameSite.expression && !nameSite.duckDbMacroParameters.empty()) {
      expect = Expect::Expression;
      return;
    }
    CompletionPipeline pipeline;
    pipeline.add("dialect_column_wildcard", "clause_grammar", [](Completer &c) {
      return c.duckDbColumnSelectorGrammar() || c.duckDbWildcardGrammar() ||
             c.wildcardExclusionGrammar() || c.dorisWildcardContinuation() ||
             c.starRocksQualifyGrammar();
    });
    pipeline.add("object_ddl", "clause_grammar", [](Completer &c) { return c.objectGrammar(); });
    pipeline.add("row_ordinality", "clause_grammar", [](Completer &c) { return c.rowOrdinalityGrammar(); });
    pipeline.add("predicate_operator", "predicate_operator", [](Completer &c) { return c.predicateOperatorGrammar(); });
    pipeline.add("select_continuation", "tail_continuation", [](Completer &c) {
      if (!c.selectContinuationGrammar()) return false;
      if (!c.nameSite.additiveTailKeywords.empty() && !c.quotedPrefix &&
          !c.parameterPrefix && c.qualifier.empty()) {
        const auto typed = fold(c.prefix);
        for (const auto &kw : c.nameSite.additiveTailKeywords) {
          if (!typed.empty() && kw.rfind(typed, 0) != 0) continue;
          if (std::find(c.keywordChoices.begin(), c.keywordChoices.end(), kw) ==
              c.keywordChoices.end()) {
            c.keywordChoices.push_back(kw);
          }
        }
      }
      return true;
    });
    pipeline.add("additive_tail_probe", "tail_continuation", [](Completer &c) {
      if (c.nameSite.additiveTailKeywords.empty() || c.quotedPrefix ||
          c.parameterPrefix || !c.qualifier.empty())
        return false;
      const auto typed = fold(c.prefix);
      std::vector<std::string> matched;
      for (const auto &kw : c.nameSite.additiveTailKeywords) {
        if (typed.empty() || kw.rfind(typed, 0) == 0) matched.push_back(kw);
      }
      if (matched.empty()) return false;
      c.keywordChoices = std::move(matched);
      c.punctuationCompletion = c.nameSite.keywordPunctuation;
      c.expect = Expect::FixedKeywords;
      return true;
    });
    pipeline.add("cst_clause_router", "cst_clause", [](Completer &c) {
      return c.classifyClauseFromCst();
    });
    if (pipeline.execute(*this, options.enableTrace ? &result.providerTrace : nullptr)) return;
    const auto boundary = [](const Token &token) {
      if (token.kind == TokenKind::Symbol) return token.value == ";";
      if (token.kind != TokenKind::Word) return false;
      const auto word = fold(token.value);
      return word == "BEGIN" || word == "THEN" || word == "ELSE" ||
             word == "LOOP" || word == "DO" || word == "TRY" || word == "CATCH";
    };
    if (before.empty() ||
        (before.back().kind == TokenKind::Symbol && before.back().value == ";") ||
        (routineHeader && boundary(before.back()))) {
      expect=Expect::Statement;
      return;
    }
    auto last = fold(before.back().value);
    std::string previous = before.size() > 1 ? fold(before[before.size() - 2].value) : "";
    if (routineHeader && (mysql(dialect) || dialect == Dialect::SQLServer) &&
        last == "SET" && before.back().kind == TokenKind::Word && before.size() > 1 &&
        boundary(before[before.size() - 2])) {
      expect = Expect::VariableTarget;
      return;
    }
    const bool arrayQuery=dialect==Dialect::PostgreSQL && previous=="ARRAY" &&
        before.size()>1 && before[before.size()-2].kind==TokenKind::Word;
    if (last=="(" && (previous=="AS" || previous=="FROM" || previous=="JOIN" ||
                       (dialect == Dialect::SQLServer && previous == "APPLY") || arrayQuery)) {
      expect=Expect::QueryStart;
      return;
    }
    // A completed expression probe is stronger evidence than a preceding
    // FROM, especially after a subquery or a comma in a sort/group list.
    if ((expressionSlot || partialSelectExpression || nameSite.sqlServerMethodReceiver) &&
        (last == "." || last == ",")) {
      expect = Expect::Expression;
      return;
    }
    std::string clause;
    for (std::size_t i = 0; i < before.size(); ++i) {
      const auto &t = before[i];
      if (isSymbol(t, ";")) {
        clause.clear();
        continue;
      }
      if (t.kind != TokenKind::Word) continue;
      auto u = fold(t.value);
      if (u == "SELECT" || u == "FROM" || u == "WHERE" || u == "ON" || u == "HAVING" ||
          ((u == "GROUP" || u == "ORDER") && wordAt(before, i + 1, "BY")) ||
          u == "JOIN" || (dialect == Dialect::SQLServer && u == "APPLY") || u == "TABLE" ||
          u == "SET" || u == "VALUES" || u == "RETURNING" ||
          u == "CALL" || u == "EXEC" || u == "EXECUTE" ||
          (dialectSpecFor({dialect, options.language.extension}).supportsHierarchyClauses &&
           ((u == "START" && wordAt(before, i + 1, "WITH")) ||
            (u == "CONNECT" && wordAt(before, i + 1, "BY")))))
        clause = u;
    }
    if (dialect != Dialect::SQLite && dialect != Dialect::TiDB && dialect != Dialect::SQLServer &&
        (last == "CALL" || (last == "." && clause == "CALL")))
      expect = Expect::Procedure;
    else if (last == "CREATE" || (last == "REPLACE" && previous == "OR"))
      expect = Expect::CreateObject;
    else if (last == "FROM" || last == "JOIN" || (dialect == Dialect::SQLServer && last == "APPLY") || last == "UPDATE" ||
             last == "INTO" || last == "REFERENCES" || last == "TABLE" ||
             last == "VIEW" || (last == "," && clause == "FROM"))
      expect = Expect::Relation;
    else if (last == "." && (clause == "FROM" || clause == "JOIN" || clause == "APPLY" || clause == "TABLE"))
      expect = Expect::Relation;
    else if (before.size() > 1 && ident(before.back()) &&
             (previous == "(" || previous == "," || previous == "DECLARE") &&
             std::any_of(before.begin(), before.end(), [](const auto &t) {
               return fold(t.value) == "CREATE" || fold(t.value) == "DECLARE";
             }))
      expect = Expect::Type;
  }

void Completer::endRoutineBlockCompletion(RoutineEnd end, bool afterEnd) {
    const std::string word(routineEndKeyword(end));
    auto range = result.replacement;
    const auto close = "END " + word + ";";
    auto insert = close;
    if (afterEnd) {
      // Leave existing comments and line breaks outside the edit.
      if (skipHorizontal(before.back().range.end) == range.begin)
        range.begin = before.back().range.begin;
      else
        insert = word + ";";
    }
    const auto nextCode = [&](std::size_t at) {
      const auto first = std::lower_bound(tokens.begin(), tokens.end(), at,
          [](const Token &token, std::size_t offset) { return token.range.begin < offset; });
      return std::find_if(first, tokens.end(), [](const Token &t) { return t.kind != TokenKind::Comment; });
    };
    auto next = nextCode(range.end);
    if (!afterEnd && next != tokens.end() && next->kind == TokenKind::Word && fold(next->value) == word) {
      const auto tail = nextCode(next->range.end);
      if (next->range.begin == skipHorizontal(range.end)) {
        range.end = next->range.end;
        next = tail;
      } else if (tail != tokens.end() && isSymbol(*tail, ";") &&
                 !std::binary_search(clientSeparators.begin(), clientSeparators.end(), tail->range.begin)) {
        // EN| /* note */ IF; already has the correct suffix.
        insert = "END";
      }
    }
    if (next != tokens.end() && isSymbol(*next, ";") &&
        !std::binary_search(clientSeparators.begin(), clientSeparators.end(), next->range.begin)) {
      if (next->range.begin == skipHorizontal(range.end)) range.end = next->range.end;
      else insert.pop_back(); // existing semicolon follows a comment or line break
    }
    add(close, insert, "close the procedural " + word + " block",
        CompletionKind::Keyword, 200, std::string::npos, 0, range,
        afterEnd ? word + ";" : "");
  }

} // namespace quesail::sql::compiler::completion_detail
