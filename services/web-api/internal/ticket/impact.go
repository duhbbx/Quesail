package ticket

import (
	"context"
	"encoding/json"
	"fmt"
	"regexp"
	"strconv"
	"strings"
	"time"
	"unicode"

	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/drivers"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

// RelatedTableImpact describes a downstream or related object affected by a statement.
type RelatedTableImpact struct {
	TableName      string `json:"tableName"`
	ConstraintName string `json:"constraintName,omitempty"`
	RelationKind   string `json:"relationKind"` // fk_child_restrict | fk_child_cascade | fk_child_set_null | fk_child | fk_parent | trigger | view
	OnDeleteAction string `json:"onDeleteAction,omitempty"`
	OnUpdateAction string `json:"onUpdateAction,omitempty"`
	EstimatedRows  int64  `json:"estimatedRows"`
	Detail         string `json:"detail,omitempty"`
}

// StatementImpact summarizes affected row estimates and related dependencies for one SQL statement.
type StatementImpact struct {
	Index          int                  `json:"index"`
	Kind           string               `json:"kind"`
	TargetTable    string               `json:"targetTable,omitempty"`
	SQLPreview     string               `json:"sqlPreview"`
	AffectedRows   int64                `json:"affectedRows"`
	EstimationMode string               `json:"estimationMode"` // exact_count | explain_estimate | values_count | ddl | select | unavailable
	HasWhereClause bool                 `json:"hasWhereClause"`
	RiskWarning    string               `json:"riskWarning,omitempty"`
	RelatedImpacts []RelatedTableImpact `json:"relatedImpacts,omitempty"`
}

// ImpactReport aggregates read-only pre-change impact analysis across all statements in a ticket.
type ImpactReport struct {
	Database          string            `json:"database"`
	Schema            string            `json:"schema,omitempty"`
	AnalyzedAtMs      int64             `json:"analyzedAtMs"`
	TotalAffectedRows int64             `json:"totalAffectedRows"`
	HasRelatedImpact  bool              `json:"hasRelatedImpact"`
	Summary           string            `json:"summary"`
	Statements        []StatementImpact `json:"statements"`
}

type incomingFK struct {
	ChildSchema    string
	ChildTable     string
	ChildColumn    string
	ParentColumn   string
	ConstraintName string
	OnDelete       string
	OnUpdate       string
}

type impactEnvCache struct {
	viewsLoaded bool
	viewSources map[string]string // viewName -> SQL
	tableDetail map[string]worker.TableDetailResult
	incomingFKs map[string][]incomingFK
}

// AnalyzeImpact performs strictly read-only affected-row estimation and related-object impact analysis.
func (s *Service) AnalyzeImpact(ctx context.Context, userID string, asset db.Asset, database, schema, sqlText string) (*ImpactReport, error) {
	targetDB := firstNonEmpty(strings.TrimSpace(database), asset.DBName)
	schema = strings.TrimSpace(schema)

	var sec crypto.SecretBlob
	if asset.SecretBlob != "" && s.vault != nil {
		if err := s.vault.DecryptJSON(asset.SecretBlob, &sec); err != nil {
			return nil, err
		}
	}

	sslMode := strings.TrimSpace(sec.Options["sslMode"])
	prof := worker.Profile{
		ConnectionID: asset.ID,
		Driver:       asset.DriverKey,
		Host:         asset.Host,
		Port:         asset.Port,
		Database:     targetDB,
		User:         asset.Username,
		Password:     sec.Password,
		Environment:  asset.EnvTier,
		ReadOnly:     worker.EffectiveReadOnly(asset.DriverKey, true),
		TLSEnabled:   sslMode == "require" || sslMode == "verify-ca" || sslMode == "verify-full",
		SSLMode:      sslMode,
		Options:      drivers.ApplyInstalledJarOption(s.driversDir, asset.DriverKey, sec.Options),
	}

	stmts := splitSQLStatements(sqlText)
	if len(stmts) == 0 && strings.TrimSpace(sqlText) != "" {
		stmts = []string{strings.TrimSpace(sqlText)}
	}

	report := &ImpactReport{
		Database:     targetDB,
		Schema:       schema,
		AnalyzedAtMs: time.Now().UnixMilli(),
		Statements:   make([]StatementImpact, 0, len(stmts)),
	}

	cache := &impactEnvCache{
		viewSources: make(map[string]string),
		tableDetail: make(map[string]worker.TableDetailResult),
		incomingFKs: make(map[string][]incomingFK),
	}

	var totalRelated int
	var hasUnavailable bool
	for idx, stmt := range stmts {
		stImpact := s.analyzeSingleStatement(ctx, idx, userID, prof, asset.DriverKey, targetDB, schema, stmt, cache)
		if stImpact.AffectedRows >= 0 {
			report.TotalAffectedRows += stImpact.AffectedRows
		} else {
			hasUnavailable = true
		}
		if len(stImpact.RelatedImpacts) > 0 {
			report.HasRelatedImpact = true
			totalRelated += len(stImpact.RelatedImpacts)
		}
		report.Statements = append(report.Statements, stImpact)
	}

	if len(report.Statements) == 0 {
		report.Summary = "未检测到可分析的 SQL 语句"
	} else {
		rowPart := fmt.Sprintf("预计影响 %d 行", report.TotalAffectedRows)
		if hasUnavailable {
			rowPart = fmt.Sprintf("已预估影响 %d 行（部分语句无法精确预估）", report.TotalAffectedRows)
		}
		if totalRelated > 0 {
			report.Summary = fmt.Sprintf("共分析 %d 条语句，%s；检测到 %d 项关联对象影响（外键子表/触发器/视图）", len(report.Statements), rowPart, totalRelated)
		} else {
			report.Summary = fmt.Sprintf("共分析 %d 条语句，%s；未发现关联外键子表、触发器或依赖视图", len(report.Statements), rowPart)
		}
	}

	return report, nil
}

func (s *Service) analyzeSingleStatement(
	ctx context.Context,
	index int,
	userID string,
	prof worker.Profile,
	driverKey, targetDB, defaultSchema, stmt string,
	cache *impactEnvCache,
) StatementImpact {
	preview := strings.Join(strings.Fields(stmt), " ")
	if len(preview) > 160 {
		preview = preview[:160]
	}

	parsed := parseImpactStatement(stmt, defaultSchema, driverKey)
	out := StatementImpact{
		Index:          index,
		Kind:           parsed.Kind,
		TargetTable:    parsed.QualifiedTable,
		SQLPreview:     preview,
		AffectedRows:   0,
		EstimationMode: parsed.DefaultMode,
		HasWhereClause: parsed.HasWhereClause,
		RiskWarning:    parsed.RiskWarning,
	}

	switch parsed.Kind {
	case "insert":
		if parsed.ValuesCount > 0 {
			out.AffectedRows = int64(parsed.ValuesCount)
			out.EstimationMode = "values_count"
		} else if parsed.CountSQL != "" {
			if cnt, ok := s.runReadOnlyCount(ctx, userID, prof, targetDB, parsed.CountSQL); ok {
				out.AffectedRows = cnt
				out.EstimationMode = "exact_count"
			} else {
				out.estimateViaExplain(ctx, s.worker, userID, prof, targetDB, defaultSchema, stmt)
			}
		} else {
			out.estimateViaExplain(ctx, s.worker, userID, prof, targetDB, defaultSchema, stmt)
		}
	case "delete", "update", "truncate":
		if parsed.CountSQL != "" {
			if cnt, ok := s.runReadOnlyCount(ctx, userID, prof, targetDB, parsed.CountSQL); ok {
				out.AffectedRows = cnt
				out.EstimationMode = "exact_count"
			} else {
				out.estimateViaExplain(ctx, s.worker, userID, prof, targetDB, defaultSchema, stmt)
			}
		} else {
			out.estimateViaExplain(ctx, s.worker, userID, prof, targetDB, defaultSchema, stmt)
		}
	case "ddl":
		out.EstimationMode = "ddl"
		out.AffectedRows = 0
	case "select":
		out.EstimationMode = "select"
		out.AffectedRows = 0
	default:
		out.estimateViaExplain(ctx, s.worker, userID, prof, targetDB, defaultSchema, stmt)
	}

	if s.worker != nil && parsed.BareTable != "" && parsed.Kind != "select" {
		out.RelatedImpacts = s.collectRelatedImpacts(ctx, userID, prof, driverKey, targetDB, parsed, cache)
	}

	return out
}

func (st *StatementImpact) estimateViaExplain(
	ctx context.Context,
	w worker.Client,
	userID string,
	prof worker.Profile,
	targetDB, schema, stmt string,
) {
	if w == nil {
		st.AffectedRows = -1
		st.EstimationMode = "unavailable"
		return
	}
	res, err := w.Explain(ctx, worker.ExplainParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: userID,
		Profile:      prof,
		Database:     targetDB,
		Schema:       schema,
		SQL:          stmt,
		Analyze:      false,
	})
	if err == nil && res.Error == "" {
		if est, ok := extractExplainEstimatedRows(res); ok {
			st.AffectedRows = est
			st.EstimationMode = "explain_estimate"
			return
		}
	}
	st.AffectedRows = -1
	st.EstimationMode = "unavailable"
}

func (s *Service) runReadOnlyCount(ctx context.Context, userID string, prof worker.Profile, targetDB, countSQL string) (int64, bool) {
	if s.worker == nil || strings.TrimSpace(countSQL) == "" {
		return 0, false
	}
	prof.ReadOnly = true
	res, err := s.worker.Query(ctx, worker.QueryParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: userID,
		Profile:      prof,
		Database:     targetDB,
		SQL:          countSQL,
		TicketExec:   false,
		Limits:       worker.QueryLimits{MaxRows: 10, MaxBytes: 1024 * 1024, MaxCellBytes: 65536},
	})
	if err != nil || res.Error != "" || len(res.Rows) == 0 || len(res.Rows[0]) == 0 {
		return 0, false
	}
	return parseAnyInt64(res.Rows[0][0])
}

func (s *Service) collectRelatedImpacts(
	ctx context.Context,
	userID string,
	prof worker.Profile,
	driverKey, targetDB string,
	parsed parsedImpactStmt,
	cache *impactEnvCache,
) []RelatedTableImpact {
	var impacts []RelatedTableImpact
	seen := make(map[string]bool)
	addImpact := func(item RelatedTableImpact) {
		key := strings.ToLower(item.RelationKind + "|" + item.TableName + "|" + item.ConstraintName)
		if seen[key] {
			return
		}
		seen[key] = true
		impacts = append(impacts, item)
	}

	// 1. TableDetail: triggers and outgoing FK constraints on target table.
	detailKey := strings.ToLower(parsed.TableSchema + "|" + parsed.BareTable)
	detail, ok := cache.tableDetail[detailKey]
	if !ok {
		var err error
		detail, err = s.worker.TableDetail(ctx, worker.TableDetailParams{
			RequestID:    db.NewUUIDv7(),
			TenantUserID: userID,
			Profile:      prof,
			Database:     targetDB,
			Schema:       parsed.TableSchema,
			Table:        parsed.BareTable,
		})
		if err == nil {
			cache.tableDetail[detailKey] = detail
		}
	}
	if len(detail.Objects) > 0 {
		for _, item := range parseTableDetailImpacts(parsed.BareTable, parsed.Kind, detail.Objects) {
			addImpact(item)
		}
	}

	// 2. Incoming FK child references apply when updating/deleting/truncating/dropping parent rows, not on plain INSERT.
	if parsed.Kind != "insert" {
		fks, fkOK := cache.incomingFKs[detailKey]
		if !fkOK {
			fks = s.queryIncomingFKs(ctx, userID, prof, driverKey, targetDB, parsed.TableSchema, parsed.BareTable)
			cache.incomingFKs[detailKey] = fks
		}
		for _, fk := range fks {
			relKind := classifyIncomingFKRelation(parsed.Kind, fk.OnDelete, fk.OnUpdate)
			estRows := int64(-1)
			childRef := fk.ChildTable
			if fk.ChildSchema != "" && !strings.EqualFold(fk.ChildSchema, "main") {
				childRef = fk.ChildSchema + "." + fk.ChildTable
			}
			if (parsed.Kind == "delete" || parsed.Kind == "update" || parsed.Kind == "truncate" || parsed.Kind == "ddl") &&
				fk.ChildColumn != "" && fk.ParentColumn != "" && parsed.ChildSubqueryFrom != "" {
				var childCountSQL string
				if parsed.Kind == "truncate" || (parsed.Kind == "ddl" && strings.Contains(strings.ToUpper(parsed.RawStmt), "DROP ")) {
					childCountSQL = fmt.Sprintf("SELECT COUNT(*) FROM %s", childRef)
				} else {
					parentColExpr := fk.ParentColumn
					if parsed.TableAlias != "" {
						parentColExpr = parsed.TableAlias + "." + fk.ParentColumn
					}
					childCountSQL = fmt.Sprintf(
						"SELECT COUNT(*) FROM %s WHERE %s IN (SELECT %s FROM %s)",
						childRef, fk.ChildColumn, parentColExpr, parsed.ChildSubqueryFrom,
					)
				}
				if cnt, ok := s.runReadOnlyCount(ctx, userID, prof, targetDB, childCountSQL); ok {
					estRows = cnt
				}
			}
			action := firstNonEmpty(fk.OnDelete, "NO ACTION")
			if parsed.Kind == "update" {
				action = firstNonEmpty(fk.OnUpdate, "NO ACTION")
			}
			addImpact(RelatedTableImpact{
				TableName:      childRef,
				ConstraintName: fk.ConstraintName,
				RelationKind:   relKind,
				OnDeleteAction: fk.OnDelete,
				OnUpdateAction: fk.OnUpdate,
				EstimatedRows:  estRows,
				Detail:         fmt.Sprintf("子表 %s(%s) 外键引用 %s(%s)，动作: %s", childRef, fk.ChildColumn, parsed.BareTable, fk.ParentColumn, action),
			})
		}
	}

	// 3. Views referencing target table via Schema / Catalog + ObjectSource.
	if !cache.viewsLoaded {
		cache.viewsLoaded = true
		s.loadViewSources(ctx, userID, prof, targetDB, cache)
	}
	tblPattern := regexp.MustCompile(`(?i)\b` + regexp.QuoteMeta(parsed.BareTable) + `\b`)
	for viewName, viewSQL := range cache.viewSources {
		if strings.EqualFold(viewName, parsed.BareTable) {
			continue
		}
		if tblPattern.MatchString(viewSQL) {
			addImpact(RelatedTableImpact{
				TableName:     viewName,
				RelationKind:  "view",
				EstimatedRows: -1,
				Detail:        fmt.Sprintf("视图 %s 的定义引用了表 %s", viewName, parsed.BareTable),
			})
		}
	}

	return impacts
}

func (s *Service) loadViewSources(ctx context.Context, userID string, prof worker.Profile, targetDB string, cache *impactEnvCache) {
	if s.worker == nil {
		return
	}
	type viewCandidate struct {
		node worker.CatalogNode
		name string
	}
	seen := make(map[string]bool)
	var candidates []viewCandidate
	addCandidate := func(kind, schema, name, dbName string) {
		k := strings.ToLower(kind)
		if k != "view" && k != "materializedview" && k != "materialized_view" {
			return
		}
		if name == "" {
			return
		}
		fullName := name
		if schema != "" && !strings.EqualFold(schema, "main") {
			fullName = schema + "." + name
		}
		key := strings.ToLower(fullName)
		if seen[key] {
			return
		}
		seen[key] = true
		candidates = append(candidates, viewCandidate{
			name: fullName,
			node: worker.CatalogNode{
				Kind:     kind,
				Name:     name,
				Database: firstNonEmpty(dbName, targetDB),
				Schema:   schema,
				Object:   name,
			},
		})
	}

	if schemaRes, err := s.worker.Schema(ctx, worker.SchemaParams{
		RequestID: db.NewUUIDv7(), TenantUserID: userID, Profile: prof, Database: targetDB,
	}); err == nil {
		for _, t := range schemaRes.Tables {
			addCandidate(t.Kind, t.Schema, t.Name, targetDB)
		}
	}
	if catRes, err := s.worker.Catalog(ctx, worker.CatalogParams{
		RequestID: db.NewUUIDv7(), TenantUserID: userID, Profile: prof,
	}); err == nil {
		for _, n := range catRes.Nodes {
			addCandidate(n.Kind, n.Schema, firstNonEmpty(n.Object, n.Name), n.Database)
		}
	}

	limit := len(candidates)
	if limit > 20 {
		limit = 20
	}
	for i := 0; i < limit; i++ {
		c := candidates[i]
		srcRes, err := s.worker.ObjectSource(ctx, worker.ObjectSourceParams{
			RequestID: db.NewUUIDv7(), TenantUserID: userID, Profile: prof, Node: c.node,
		})
		if err == nil && strings.TrimSpace(srcRes.SQL) != "" {
			cache.viewSources[c.name] = srcRes.SQL
		}
	}
}

func (s *Service) queryIncomingFKs(ctx context.Context, userID string, prof worker.Profile, driverKey, targetDB, tableSchema, bareTable string) []incomingFK {
	if s.worker == nil || bareTable == "" {
		return nil
	}
	drv := strings.ToLower(strings.TrimSpace(driverKey))
	prof.ReadOnly = true

	runCat := func(sqlStr string) (worker.QueryResult, bool) {
		res, err := s.worker.Query(ctx, worker.QueryParams{
			RequestID:    db.NewUUIDv7(),
			TenantUserID: userID,
			Profile:      prof,
			Database:     targetDB,
			SQL:          sqlStr,
			TicketExec:   false,
			Limits:       worker.QueryLimits{MaxRows: 200, MaxBytes: 2 * 1024 * 1024, MaxCellBytes: 65536},
		})
		if err != nil || res.Error != "" {
			return worker.QueryResult{}, false
		}
		return res, true
	}

	switch {
	case drv == "sqlite" || drv == "sqlite3" || drv == "libsql":
		tblRes, ok := runCat("SELECT name FROM sqlite_master WHERE type = 'table' AND name NOT LIKE 'sqlite_%' ORDER BY name;")
		if !ok {
			return nil
		}
		var fks []incomingFK
		for _, row := range tblRes.Rows {
			if len(row) == 0 {
				continue
			}
			childTbl := fmt.Sprint(row[0])
			if childTbl == "" || childTbl == "<nil>" {
				continue
			}
			fkRes, ok := runCat("PRAGMA foreign_key_list(" + quoteDoubleIdent(childTbl) + ");")
			if !ok {
				continue
			}
			colIdx := indexColumns(fkRes.Columns)
			for _, frow := range fkRes.Rows {
				refTbl := getCellStr(frow, colIdx, "table", 2)
				if !strings.EqualFold(refTbl, bareTable) {
					continue
				}
				fkID := getCellStr(frow, colIdx, "id", 0)
				fromCol := getCellStr(frow, colIdx, "from", 3)
				toCol := getCellStr(frow, colIdx, "to", 4)
				onUpd := getCellStr(frow, colIdx, "on_update", 5)
				onDel := getCellStr(frow, colIdx, "on_delete", 6)
				fks = append(fks, incomingFK{
					ChildTable:     childTbl,
					ChildColumn:    fromCol,
					ParentColumn:   firstNonEmpty(toCol, "id"),
					ConstraintName: fmt.Sprintf("fk_%s_%s", childTbl, firstNonEmpty(fkID, fromCol)),
					OnDelete:       strings.ToUpper(onDel),
					OnUpdate:       strings.ToUpper(onUpd),
				})
			}
		}
		return fks

	case isPostgresFamily(drv):
		schemaCond := ""
		if tableSchema != "" {
			schemaCond = fmt.Sprintf(" AND pn.nspname = '%s'", escapeSQLLiteral(tableSchema))
		}
		q := fmt.Sprintf(`SELECT cn.nspname, c.relname, ca.attname, pa.attname, con.conname,
CASE con.confdeltype WHEN 'c' THEN 'CASCADE' WHEN 'n' THEN 'SET NULL' WHEN 'd' THEN 'SET DEFAULT' WHEN 'r' THEN 'RESTRICT' ELSE 'NO ACTION' END,
CASE con.confupdtype WHEN 'c' THEN 'CASCADE' WHEN 'n' THEN 'SET NULL' WHEN 'd' THEN 'SET DEFAULT' WHEN 'r' THEN 'RESTRICT' ELSE 'NO ACTION' END
FROM pg_constraint con
JOIN pg_class c ON c.oid = con.conrelid
JOIN pg_namespace cn ON cn.oid = c.relnamespace
JOIN pg_class p ON p.oid = con.confrelid
JOIN pg_namespace pn ON pn.oid = p.relnamespace
JOIN pg_attribute ca ON ca.attrelid = con.conrelid AND ca.attnum = con.conkey[1]
JOIN pg_attribute pa ON pa.attrelid = con.confrelid AND pa.attnum = con.confkey[1]
WHERE con.contype = 'f' AND p.relname = '%s'%s
ORDER BY cn.nspname, c.relname, con.conname`, escapeSQLLiteral(bareTable), schemaCond)
		res, ok := runCat(q)
		if !ok {
			return nil
		}
		return parseCatalogFKRows(res.Rows)

	case isMySQLFamily(drv):
		refSchema := firstNonEmpty(tableSchema, targetDB)
		schemaCond := ""
		if refSchema != "" {
			schemaCond = fmt.Sprintf(" AND k.REFERENCED_TABLE_SCHEMA = '%s'", escapeSQLLiteral(refSchema))
		}
		q := fmt.Sprintf(`SELECT k.TABLE_SCHEMA, k.TABLE_NAME, k.COLUMN_NAME, k.REFERENCED_COLUMN_NAME, k.CONSTRAINT_NAME,
COALESCE(r.DELETE_RULE, 'NO ACTION'), COALESCE(r.UPDATE_RULE, 'NO ACTION')
FROM information_schema.KEY_COLUMN_USAGE k
LEFT JOIN information_schema.REFERENTIAL_CONSTRAINTS r
  ON r.CONSTRAINT_SCHEMA = k.CONSTRAINT_SCHEMA AND r.CONSTRAINT_NAME = k.CONSTRAINT_NAME AND r.TABLE_NAME = k.TABLE_NAME
WHERE k.REFERENCED_TABLE_NAME = '%s'%s
ORDER BY k.TABLE_NAME, k.CONSTRAINT_NAME`, escapeSQLLiteral(bareTable), schemaCond)
		res, ok := runCat(q)
		if !ok {
			return nil
		}
		return parseCatalogFKRows(res.Rows)

	case drv == "sqlserver" || drv == "mssql":
		schemaCond := ""
		if tableSchema != "" {
			schemaCond = fmt.Sprintf(" AND OBJECT_SCHEMA_NAME(fk.referenced_object_id) = '%s'", escapeSQLLiteral(tableSchema))
		}
		q := fmt.Sprintf(`SELECT OBJECT_SCHEMA_NAME(fk.parent_object_id), OBJECT_NAME(fk.parent_object_id),
COL_NAME(fkc.parent_object_id, fkc.parent_column_id), COL_NAME(fkc.referenced_object_id, fkc.referenced_column_id),
fk.name, REPLACE(fk.delete_referential_action_desc, '_', ' '), REPLACE(fk.update_referential_action_desc, '_', ' ')
FROM sys.foreign_keys fk
JOIN sys.foreign_key_columns fkc ON fk.object_id = fkc.constraint_object_id
WHERE OBJECT_NAME(fk.referenced_object_id) = '%s'%s
ORDER BY OBJECT_NAME(fk.parent_object_id), fk.name`, escapeSQLLiteral(bareTable), schemaCond)
		res, ok := runCat(q)
		if !ok {
			return nil
		}
		return parseCatalogFKRows(res.Rows)

	case drv == "oracle" || drv == "dameng" || drv == "dm":
		schemaCond := ""
		if tableSchema != "" {
			schemaCond = fmt.Sprintf(" AND UPPER(pc.owner) = UPPER('%s')", escapeSQLLiteral(tableSchema))
		}
		q := fmt.Sprintf(`SELECT ac.owner, ac.table_name, acc.column_name, pcc.column_name, ac.constraint_name, ac.delete_rule, 'NO ACTION'
FROM all_constraints ac
JOIN all_cons_columns acc ON acc.owner = ac.owner AND acc.constraint_name = ac.constraint_name
JOIN all_constraints pc ON pc.owner = ac.r_owner AND pc.constraint_name = ac.r_constraint_name
JOIN all_cons_columns pcc ON pcc.owner = pc.owner AND pcc.constraint_name = pc.constraint_name AND pcc.position = acc.position
WHERE ac.constraint_type = 'R' AND UPPER(pc.table_name) = UPPER('%s')%s
ORDER BY ac.table_name, ac.constraint_name`, escapeSQLLiteral(bareTable), schemaCond)
		res, ok := runCat(q)
		if !ok {
			return nil
		}
		return parseCatalogFKRows(res.Rows)
	}

	return nil
}

func parseCatalogFKRows(rows [][]any) []incomingFK {
	out := make([]incomingFK, 0, len(rows))
	for _, r := range rows {
		if len(r) < 5 {
			continue
		}
		fk := incomingFK{
			ChildSchema:    cellStr(r[0]),
			ChildTable:     cellStr(r[1]),
			ChildColumn:    cellStr(r[2]),
			ParentColumn:   cellStr(r[3]),
			ConstraintName: cellStr(r[4]),
		}
		if len(r) > 5 {
			fk.OnDelete = strings.ToUpper(cellStr(r[5]))
		}
		if len(r) > 6 {
			fk.OnUpdate = strings.ToUpper(cellStr(r[6]))
		}
		if fk.ChildTable != "" {
			out = append(out, fk)
		}
	}
	return out
}

func parseTableDetailImpacts(bareTable, stmtKind string, rawObjects json.RawMessage) []RelatedTableImpact {
	trimmed := strings.TrimSpace(string(rawObjects))
	if trimmed == "" || trimmed == "null" {
		return nil
	}
	var out []RelatedTableImpact

	// Format 1: C++ worker array of TableObject JSON entries.
	if strings.HasPrefix(trimmed, "[") {
		var objs []struct {
			Kind             any      `json:"kind"`
			Name             string   `json:"name"`
			Columns          []string `json:"columns"`
			ReferenceSchema  string   `json:"referenceSchema"`
			ReferenceTable   string   `json:"referenceTable"`
			ReferenceColumns []string `json:"referenceColumns"`
			OnDelete         string   `json:"onDelete"`
			OnUpdate         string   `json:"onUpdate"`
			Enabled          *bool    `json:"enabled"`
		}
		if json.Unmarshal(rawObjects, &objs) == nil {
			for _, obj := range objs {
				if obj.Enabled != nil && !*obj.Enabled {
					continue
				}
				kindStr := normalizeTableObjKind(obj.Kind)
				switch kindStr {
				case "trigger":
					out = append(out, RelatedTableImpact{
						TableName:      bareTable,
						ConstraintName: obj.Name,
						RelationKind:   "trigger",
						EstimatedRows:  -1,
						Detail:         fmt.Sprintf("表 %s 上存在触发器 %s，%s 操作可能级联触发", bareTable, obj.Name, strings.ToUpper(stmtKind)),
					})
				case "foreignKey":
					if obj.ReferenceTable != "" {
						refTbl := obj.ReferenceTable
						if obj.ReferenceSchema != "" {
							refTbl = obj.ReferenceSchema + "." + refTbl
						}
						out = append(out, RelatedTableImpact{
							TableName:      refTbl,
							ConstraintName: obj.Name,
							RelationKind:   "fk_parent",
							OnDeleteAction: obj.OnDelete,
							OnUpdateAction: obj.OnUpdate,
							EstimatedRows:  -1,
							Detail:         fmt.Sprintf("当前表通过外键 %s 引用父表 %s", obj.Name, refTbl),
						})
					}
				}
			}
			return out
		}
	}

	// Format 2: Structured object { foreignKeys: [...], triggers: [...] }.
	var objMap struct {
		ForeignKeys []struct {
			Name     string `json:"name"`
			RefTable string `json:"refTable"`
			OnDelete string `json:"onDelete"`
			OnUpdate string `json:"onUpdate"`
		} `json:"foreignKeys"`
		Triggers []struct {
			Name string `json:"name"`
		} `json:"triggers"`
	}
	if json.Unmarshal(rawObjects, &objMap) == nil {
		for _, trg := range objMap.Triggers {
			out = append(out, RelatedTableImpact{
				TableName:      bareTable,
				ConstraintName: trg.Name,
				RelationKind:   "trigger",
				EstimatedRows:  -1,
				Detail:         fmt.Sprintf("表 %s 上存在触发器 %s", bareTable, trg.Name),
			})
		}
		for _, fk := range objMap.ForeignKeys {
			if fk.RefTable != "" {
				out = append(out, RelatedTableImpact{
					TableName:      fk.RefTable,
					ConstraintName: fk.Name,
					RelationKind:   "fk_parent",
					OnDeleteAction: fk.OnDelete,
					OnUpdateAction: fk.OnUpdate,
					EstimatedRows:  -1,
					Detail:         fmt.Sprintf("当前表通过外键 %s 引用父表 %s", fk.Name, fk.RefTable),
				})
			}
		}
	}
	return out
}

func normalizeTableObjKind(raw any) string {
	switch v := raw.(type) {
	case float64:
		switch int(v) {
		case 0:
			return "index"
		case 1:
			return "foreignKey"
		case 2:
			return "check"
		case 3:
			return "trigger"
		}
	case int:
		switch v {
		case 0:
			return "index"
		case 1:
			return "foreignKey"
		case 2:
			return "check"
		case 3:
			return "trigger"
		}
	case string:
		low := strings.ToLower(strings.TrimSpace(v))
		switch low {
		case "trigger", "triggers":
			return "trigger"
		case "foreignkey", "foreign_key", "fk":
			return "foreignKey"
		}
	}
	return ""
}

func classifyIncomingFKRelation(stmtKind, onDelete, onUpdate string) string {
	act := strings.ToUpper(strings.TrimSpace(onDelete))
	if stmtKind == "update" {
		act = strings.ToUpper(strings.TrimSpace(onUpdate))
	}
	switch {
	case strings.Contains(act, "CASCADE"):
		return "fk_child_cascade"
	case strings.Contains(act, "SET NULL"):
		return "fk_child_set_null"
	case strings.Contains(act, "RESTRICT") || strings.Contains(act, "NO ACTION") || act == "":
		return "fk_child_restrict"
	default:
		return "fk_child"
	}
}

// ---------------- SQL Parsing Helpers (Read-Only Analysis) ----------------

type parsedImpactStmt struct {
	Kind              string
	RawStmt           string
	TableSchema       string
	BareTable         string
	QualifiedTable    string
	TableAlias        string
	HasWhereClause    bool
	RiskWarning       string
	CountSQL          string
	ValuesCount       int
	DefaultMode       string
	ChildSubqueryFrom string
}

func parseImpactStatement(stmt, defaultSchema, driverKey string) parsedImpactStmt {
	clean := stripLeadingSQLComments(stmt)
	out := parsedImpactStmt{
		Kind:        "other",
		RawStmt:     clean,
		DefaultMode: "unavailable",
	}
	if clean == "" {
		return out
	}

	kw, pos := nextWord(clean, 0)
	upKW := strings.ToUpper(kw)

	switch upKW {
	case "SELECT", "WITH", "SHOW", "EXPLAIN", "DESCRIBE", "DESC":
		out.Kind = "select"
		out.DefaultMode = "select"
		return out

	case "DELETE":
		out.Kind = "delete"
		// Optional MySQL modifiers.
		nextKW, nextPos := nextWord(clean, pos)
		for isModifier(nextKW, "LOW_PRIORITY", "QUICK", "IGNORE") {
			pos = nextPos
			nextKW, nextPos = nextWord(clean, pos)
		}
		if strings.EqualFold(nextKW, "FROM") {
			pos = nextPos
		} else {
			// Handle MySQL `DELETE alias FROM tbl [alias] ...`
			if fromIdx := findTopLevelKeyword(clean, pos, "FROM"); fromIdx >= 0 {
				pos = fromIdx + len("FROM")
			}
		}
		rawTbl, afterTbl := scanQualifiedIdentifier(clean, pos)
		if rawTbl == "" {
			return out
		}
		out.TableSchema, out.BareTable, out.QualifiedTable = splitSchemaAndTable(rawTbl, defaultSchema, driverKey)
		alias, afterAlias := scanOptionalAlias(clean, afterTbl, "WHERE", "USING", "ORDER", "LIMIT", "RETURNING")
		out.TableAlias = alias

		tail := strings.TrimSpace(clean[afterAlias:])
		tailNoRet := stripFromTopLevelKeyword(tail, "RETURNING")
		out.HasWhereClause = hasTopLevelKeyword(tailNoRet, "WHERE")
		if !out.HasWhereClause {
			out.RiskWarning = "未包含 WHERE 条件，将影响整表数据"
		}
		fromExpr := out.QualifiedTable
		if alias != "" {
			fromExpr += " " + alias
		}
		if tailNoRet != "" {
			fromExpr += " " + tailNoRet
		}
		if hasTopLevelKeyword(tailNoRet, "LIMIT") || hasTopLevelKeyword(tailNoRet, "ORDER") {
			out.CountSQL = "SELECT COUNT(*) FROM (SELECT 1 FROM " + fromExpr + ") _qs_cnt"
		} else {
			out.CountSQL = "SELECT COUNT(*) FROM " + fromExpr
		}
		// Subquery FROM+WHERE for FK child estimation (without LIMIT/ORDER BY).
		whereOnly := stripFromTopLevelKeyword(tailNoRet, "ORDER", "LIMIT")
		subFrom := out.QualifiedTable
		if alias != "" {
			subFrom += " " + alias
		}
		if whereOnly != "" {
			subFrom += " " + whereOnly
		}
		out.ChildSubqueryFrom = subFrom
		return out

	case "UPDATE":
		out.Kind = "update"
		nextKW, nextPos := nextWord(clean, pos)
		for isModifier(nextKW, "LOW_PRIORITY", "IGNORE") {
			pos = nextPos
			nextKW, nextPos = nextWord(clean, pos)
		}
		rawTbl, afterTbl := scanQualifiedIdentifier(clean, pos)
		if rawTbl == "" {
			return out
		}
		out.TableSchema, out.BareTable, out.QualifiedTable = splitSchemaAndTable(rawTbl, defaultSchema, driverKey)
		alias, afterAlias := scanOptionalAlias(clean, afterTbl, "SET")
		out.TableAlias = alias

		setIdx := findTopLevelKeyword(clean, afterAlias, "SET")
		if setIdx < 0 {
			return out
		}
		tailIdx := findFirstTopLevelKeyword(clean, setIdx+len("SET"), "FROM", "WHERE", "ORDER", "LIMIT", "RETURNING")
		var tail string
		if tailIdx >= 0 {
			tail = strings.TrimSpace(clean[tailIdx:])
		}
		tailNoRet := stripFromTopLevelKeyword(tail, "RETURNING")
		out.HasWhereClause = hasTopLevelKeyword(tailNoRet, "WHERE")
		if !out.HasWhereClause {
			out.RiskWarning = "未包含 WHERE 条件，将影响整表数据"
		}

		fromExpr := out.QualifiedTable
		if alias != "" {
			fromExpr += " " + alias
		}
		if tailNoRet != "" {
			w, wNext := nextWord(tailNoRet, 0)
			if strings.EqualFold(w, "FROM") {
				// PG `UPDATE tbl SET ... FROM other_tbl WHERE ...` -> `FROM tbl, other_tbl WHERE ...`
				rest := strings.TrimSpace(tailNoRet[wNext:])
				if rest != "" {
					fromExpr += ", " + rest
				}
			} else {
				fromExpr += " " + tailNoRet
			}
		}
		if hasTopLevelKeyword(tailNoRet, "LIMIT") || hasTopLevelKeyword(tailNoRet, "ORDER") {
			out.CountSQL = "SELECT COUNT(*) FROM (SELECT 1 FROM " + fromExpr + ") _qs_cnt"
		} else {
			out.CountSQL = "SELECT COUNT(*) FROM " + fromExpr
		}
		subTail := stripFromTopLevelKeyword(tailNoRet, "ORDER", "LIMIT")
		subFrom := out.QualifiedTable
		if alias != "" {
			subFrom += " " + alias
		}
		if subTail != "" {
			w, wNext := nextWord(subTail, 0)
			if strings.EqualFold(w, "FROM") {
				if rest := strings.TrimSpace(subTail[wNext:]); rest != "" {
					subFrom += ", " + rest
				}
			} else {
				subFrom += " " + subTail
			}
		}
		out.ChildSubqueryFrom = subFrom
		return out

	case "INSERT", "REPLACE":
		out.Kind = "insert"
		nextKW, nextPos := nextWord(clean, pos)
		for isModifier(nextKW, "LOW_PRIORITY", "DELAYED", "HIGH_PRIORITY", "IGNORE", "INTO") {
			pos = nextPos
			nextKW, nextPos = nextWord(clean, pos)
		}
		rawTbl, afterTbl := scanQualifiedIdentifier(clean, pos)
		if rawTbl == "" {
			return out
		}
		out.TableSchema, out.BareTable, out.QualifiedTable = splitSchemaAndTable(rawTbl, defaultSchema, driverKey)

		// Skip optional column list `(...)`.
		cur := skipWS(clean, afterTbl)
		if cur < len(clean) && clean[cur] == '(' {
			if endParen := findMatchingParen(clean, cur); endParen >= 0 {
				cur = endParen + 1
			}
		}

		kw2, pos2 := nextWord(clean, cur)
		upKW2 := strings.ToUpper(kw2)
		if upKW2 == "VALUES" || upKW2 == "VALUE" {
			valRegion := stripFromTopLevelKeyword(clean[pos2:], "ON", "RETURNING")
			out.ValuesCount = countTopLevelTuples(valRegion)
			out.DefaultMode = "values_count"
			return out
		}
		if upKW2 == "SELECT" || upKW2 == "WITH" {
			selRegion := stripFromTopLevelKeyword(clean[cur:], "ON", "RETURNING")
			if strings.TrimSpace(selRegion) != "" {
				out.CountSQL = "SELECT COUNT(*) FROM (" + strings.TrimSpace(selRegion) + ") _qs_cnt"
			}
			return out
		}
		if selIdx := findFirstTopLevelKeyword(clean, cur, "SELECT", "WITH"); selIdx >= 0 {
			selRegion := stripFromTopLevelKeyword(clean[selIdx:], "ON", "RETURNING")
			out.CountSQL = "SELECT COUNT(*) FROM (" + strings.TrimSpace(selRegion) + ") _qs_cnt"
		}
		return out

	case "TRUNCATE":
		out.Kind = "truncate"
		out.HasWhereClause = false
		out.RiskWarning = "TRUNCATE 将清空全表数据"
		nextKW, nextPos := nextWord(clean, pos)
		if strings.EqualFold(nextKW, "TABLE") {
			pos = nextPos
		}
		rawTbl, _ := scanQualifiedIdentifier(clean, pos)
		if rawTbl == "" {
			return out
		}
		out.TableSchema, out.BareTable, out.QualifiedTable = splitSchemaAndTable(rawTbl, defaultSchema, driverKey)
		out.CountSQL = "SELECT COUNT(*) FROM " + out.QualifiedTable
		out.ChildSubqueryFrom = out.QualifiedTable
		return out

	case "ALTER", "DROP", "CREATE", "RENAME":
		out.Kind = "ddl"
		out.DefaultMode = "ddl"
		nextKW, nextPos := nextWord(clean, pos)
		for isModifier(nextKW, "UNIQUE", "FULLTEXT", "SPATIAL", "TEMPORARY", "TEMP", "OR", "REPLACE") {
			pos = nextPos
			nextKW, nextPos = nextWord(clean, pos)
		}
		switch strings.ToUpper(nextKW) {
		case "TABLE":
			pos = nextPos
			// Skip IF [NOT] EXISTS.
			for {
				m, mPos := nextWord(clean, pos)
				if isModifier(m, "IF", "NOT", "EXISTS") {
					pos = mPos
					continue
				}
				break
			}
			rawTbl, _ := scanQualifiedIdentifier(clean, pos)
			if rawTbl != "" {
				out.TableSchema, out.BareTable, out.QualifiedTable = splitSchemaAndTable(rawTbl, defaultSchema, driverKey)
				out.ChildSubqueryFrom = out.QualifiedTable
			}
			if upKW == "DROP" {
				out.RiskWarning = "DROP TABLE 将永久删除表结构及全部数据"
			}
		case "INDEX":
			if onIdx := findTopLevelKeyword(clean, nextPos, "ON"); onIdx >= 0 {
				rawTbl, _ := scanQualifiedIdentifier(clean, onIdx+len("ON"))
				if rawTbl != "" {
					out.TableSchema, out.BareTable, out.QualifiedTable = splitSchemaAndTable(rawTbl, defaultSchema, driverKey)
				}
			}
		}
		return out
	}

	return out
}

func stripLeadingSQLComments(s string) string {
	i := 0
	n := len(s)
	for i < n {
		for i < n && unicode.IsSpace(rune(s[i])) {
			i++
		}
		if i+1 < n && s[i] == '-' && s[i+1] == '-' {
			nl := strings.IndexByte(s[i:], '\n')
			if nl < 0 {
				return ""
			}
			i += nl + 1
			continue
		}
		if i+1 < n && s[i] == '/' && s[i+1] == '*' {
			end := strings.Index(s[i+2:], "*/")
			if end < 0 {
				return ""
			}
			i += 2 + end + 2
			continue
		}
		break
	}
	return strings.TrimSpace(s[i:])
}

func skipWS(s string, pos int) int {
	for pos < len(s) && unicode.IsSpace(rune(s[pos])) {
		pos++
	}
	return pos
}

func nextWord(s string, pos int) (string, int) {
	pos = skipWS(s, pos)
	start := pos
	for pos < len(s) {
		ch := s[pos]
		if (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '$' {
			pos++
			continue
		}
		break
	}
	return s[start:pos], pos
}

func isModifier(word string, candidates ...string) bool {
	for _, c := range candidates {
		if strings.EqualFold(word, c) {
			return true
		}
	}
	return false
}

func scanSingleIdentifier(s string, pos int) (string, int) {
	pos = skipWS(s, pos)
	if pos >= len(s) {
		return "", pos
	}
	switch s[pos] {
	case '"', '`':
		quote := s[pos]
		i := pos + 1
		for i < len(s) {
			if s[i] == quote {
				if i+1 < len(s) && s[i+1] == quote {
					i += 2
					continue
				}
				return s[pos : i+1], i + 1
			}
			i++
		}
		return s[pos:], len(s)
	case '[':
		end := strings.IndexByte(s[pos+1:], ']')
		if end >= 0 {
			return s[pos : pos+1+end+1], pos + 1 + end + 1
		}
		return s[pos:], len(s)
	default:
		start := pos
		for pos < len(s) {
			ch := s[pos]
			if (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '$' {
				pos++
				continue
			}
			break
		}
		return s[start:pos], pos
	}
}

func scanQualifiedIdentifier(s string, pos int) (string, int) {
	first, p1 := scanSingleIdentifier(s, pos)
	if first == "" {
		return "", p1
	}
	out := first
	cur := p1
	for {
		ws := skipWS(s, cur)
		if ws < len(s) && s[ws] == '.' {
			part, p2 := scanSingleIdentifier(s, ws+1)
			if part == "" {
				break
			}
			out += "." + part
			cur = p2
			continue
		}
		break
	}
	return out, cur
}

func scanOptionalAlias(s string, pos int, stopKeywords ...string) (string, int) {
	w1, p1 := nextWord(s, pos)
	if w1 == "" {
		return "", pos
	}
	if strings.EqualFold(w1, "AS") {
		alias, p2 := scanSingleIdentifier(s, p1)
		if alias != "" {
			return unquoteIdent(alias), p2
		}
		return "", pos
	}
	for _, stop := range stopKeywords {
		if strings.EqualFold(w1, stop) {
			return "", pos
		}
	}
	return unquoteIdent(w1), p1
}

func unquoteIdent(s string) string {
	s = strings.TrimSpace(s)
	if len(s) >= 2 {
		if (s[0] == '"' && s[len(s)-1] == '"') ||
			(s[0] == '`' && s[len(s)-1] == '`') ||
			(s[0] == '[' && s[len(s)-1] == ']') {
			return s[1 : len(s)-1]
		}
	}
	return s
}

func splitSchemaAndTable(raw, defaultSchema, driverKey string) (tableSchema, bareTable, qualified string) {
	parts := strings.Split(raw, ".")
	for i := range parts {
		parts[i] = unquoteIdent(parts[i])
	}
	switch len(parts) {
	case 1:
		bareTable = parts[0]
		tableSchema = defaultSchema
	case 2:
		tableSchema = parts[0]
		bareTable = parts[1]
	default:
		tableSchema = parts[len(parts)-2]
		bareTable = parts[len(parts)-1]
	}
	if len(parts) >= 2 {
		qualified = strings.Join(parts, ".")
	} else if defaultSchema != "" {
		if strings.EqualFold(driverKey, "sqlite") && strings.EqualFold(defaultSchema, "main") {
			qualified = bareTable
		} else {
			qualified = defaultSchema + "." + bareTable
		}
	} else {
		qualified = bareTable
	}
	return tableSchema, bareTable, qualified
}

func findTopLevelKeyword(s string, startPos int, keyword string) int {
	return findFirstTopLevelKeyword(s, startPos, keyword)
}

func findFirstTopLevelKeyword(s string, startPos int, keywords ...string) int {
	depth := 0
	inSingle, inDouble, inBacktick := false, false, false
	n := len(s)
	for i := startPos; i < n; i++ {
		ch := s[i]
		if inSingle {
			if ch == '\'' {
				if i+1 < n && s[i+1] == '\'' {
					i++
					continue
				}
				inSingle = false
			}
			continue
		}
		if inDouble {
			if ch == '"' {
				if i+1 < n && s[i+1] == '"' {
					i++
					continue
				}
				inDouble = false
			}
			continue
		}
		if inBacktick {
			if ch == '`' {
				inBacktick = false
			}
			continue
		}
		switch ch {
		case '\'':
			inSingle = true
		case '"':
			inDouble = true
		case '`':
			inBacktick = true
		case '(':
			depth++
		case ')':
			if depth > 0 {
				depth--
			}
		case '-':
			if i+1 < n && s[i+1] == '-' {
				nl := strings.IndexByte(s[i:], '\n')
				if nl < 0 {
					return -1
				}
				i += nl
			}
		case '/':
			if i+1 < n && s[i+1] == '*' {
				end := strings.Index(s[i+2:], "*/")
				if end < 0 {
					return -1
				}
				i += 2 + end + 1
			}
		default:
			if depth == 0 && isIdentStart(ch) {
				if i > 0 && isIdentPart(s[i-1]) {
					continue
				}
				j := i + 1
				for j < n && isIdentPart(s[j]) {
					j++
				}
				word := s[i:j]
				for _, kw := range keywords {
					if strings.EqualFold(word, kw) {
						return i
					}
				}
				i = j - 1
			}
		}
	}
	return -1
}

func hasTopLevelKeyword(s string, keyword string) bool {
	return findTopLevelKeyword(s, 0, keyword) >= 0
}

func stripFromTopLevelKeyword(s string, keywords ...string) string {
	idx := findFirstTopLevelKeyword(s, 0, keywords...)
	if idx < 0 {
		return strings.TrimSpace(s)
	}
	return strings.TrimSpace(s[:idx])
}

func findMatchingParen(s string, openPos int) int {
	depth := 0
	inSingle, inDouble, inBacktick := false, false, false
	for i := openPos; i < len(s); i++ {
		ch := s[i]
		if inSingle {
			if ch == '\'' {
				if i+1 < len(s) && s[i+1] == '\'' {
					i++
					continue
				}
				inSingle = false
			}
			continue
		}
		if inDouble {
			if ch == '"' {
				inDouble = false
			}
			continue
		}
		if inBacktick {
			if ch == '`' {
				inBacktick = false
			}
			continue
		}
		switch ch {
		case '\'':
			inSingle = true
		case '"':
			inDouble = true
		case '`':
			inBacktick = true
		case '(':
			depth++
		case ')':
			depth--
			if depth == 0 {
				return i
			}
		}
	}
	return -1
}

func countTopLevelTuples(s string) int {
	count := 0
	depth := 0
	inSingle, inDouble, inBacktick := false, false, false
	for i := 0; i < len(s); i++ {
		ch := s[i]
		if inSingle {
			if ch == '\'' {
				if i+1 < len(s) && s[i+1] == '\'' {
					i++
					continue
				}
				inSingle = false
			}
			continue
		}
		if inDouble {
			if ch == '"' {
				inDouble = false
			}
			continue
		}
		if inBacktick {
			if ch == '`' {
				inBacktick = false
			}
			continue
		}
		switch ch {
		case '\'':
			inSingle = true
		case '"':
			inDouble = true
		case '`':
			inBacktick = true
		case '(':
			if depth == 0 {
				count++
			}
			depth++
		case ')':
			if depth > 0 {
				depth--
			}
		}
	}
	return count
}

func isIdentStart(ch byte) bool {
	return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_'
}

func isIdentPart(ch byte) bool {
	return isIdentStart(ch) || (ch >= '0' && ch <= '9') || ch == '$'
}

var explainRowsRe = regexp.MustCompile(`(?i)\brows[=:\s]+(\d+)`)

func extractExplainEstimatedRows(res worker.ExplainResult) (int64, bool) {
	for cIdx, col := range res.Columns {
		low := strings.ToLower(strings.TrimSpace(col))
		if low == "rows" || low == "estimated_rows" || low == "est_rows" {
			if len(res.Rows) > 0 && cIdx < len(res.Rows[0]) {
				if v, ok := parseAnyInt64(res.Rows[0][cIdx]); ok {
					return v, true
				}
			}
		}
	}
	if m := explainRowsRe.FindStringSubmatch(res.PlanText); len(m) >= 2 {
		if v, err := strconv.ParseInt(m[1], 10, 64); err == nil {
			return v, true
		}
	}
	for _, row := range res.Rows {
		for _, cell := range row {
			if m := explainRowsRe.FindStringSubmatch(fmt.Sprint(cell)); len(m) >= 2 {
				if v, err := strconv.ParseInt(m[1], 10, 64); err == nil {
					return v, true
				}
			}
		}
	}
	return 0, false
}

func parseAnyInt64(v any) (int64, bool) {
	switch x := v.(type) {
	case int:
		return int64(x), true
	case int64:
		return x, true
	case float64:
		return int64(x), true
	case json.Number:
		n, err := x.Int64()
		return n, err == nil
	case string:
		n, err := strconv.ParseInt(strings.TrimSpace(x), 10, 64)
		return n, err == nil
	default:
		n, err := strconv.ParseInt(strings.TrimSpace(fmt.Sprint(v)), 10, 64)
		return n, err == nil
	}
}

func indexColumns(cols []string) map[string]int {
	m := make(map[string]int, len(cols))
	for i, c := range cols {
		m[strings.ToLower(strings.TrimSpace(c))] = i
	}
	return m
}

func getCellStr(row []any, colIdx map[string]int, name string, fallbackIdx int) string {
	idx := fallbackIdx
	if i, ok := colIdx[name]; ok {
		idx = i
	}
	if idx < 0 || idx >= len(row) {
		return ""
	}
	return cellStr(row[idx])
}

func cellStr(v any) string {
	if v == nil {
		return ""
	}
	s := strings.TrimSpace(fmt.Sprint(v))
	if s == "<nil>" {
		return ""
	}
	return s
}

func escapeSQLLiteral(s string) string {
	return strings.ReplaceAll(s, "'", "''")
}

func quoteDoubleIdent(ident string) string {
	return `"` + strings.ReplaceAll(strings.TrimSpace(ident), `"`, `""`) + `"`
}

func quotePgIdent(ident string) string {
	return quoteDoubleIdent(ident)
}

func isPostgresFamily(drv string) bool {
	switch strings.ToLower(strings.TrimSpace(drv)) {
	case "postgres", "postgresql", "pgx", "opengauss", "kingbase", "kingbasees", "mogdb", "greenplum", "cockroach", "cockroachdb", "highgo", "vastbase":
		return true
	default:
		return false
	}
}

func isMySQLFamily(drv string) bool {
	switch strings.ToLower(strings.TrimSpace(drv)) {
	case "mysql", "mariadb", "tidb", "oceanbase", "polardb", "polardb_mysql", "greatsql":
		return true
	default:
		return false
	}
}
