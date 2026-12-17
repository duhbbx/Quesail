package ticket

import (
	"context"
	"encoding/json"
	"fmt"
	"strconv"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func quoteSnapIdent(ident, driverKey string) string {
	trimmed := strings.TrimSpace(ident)
	if isMySQLFamily(driverKey) {
		return "`" + strings.ReplaceAll(trimmed, "`", "``") + "`"
	}
	return quoteDoubleIdent(trimmed)
}

func formatRollbackLiteral(val any) string {
	if val == nil {
		return "NULL"
	}
	switch v := val.(type) {
	case bool:
		if v {
			return "TRUE"
		}
		return "FALSE"
	case int:
		return strconv.Itoa(v)
	case int64:
		return strconv.FormatInt(v, 10)
	case float64:
		return strconv.FormatFloat(v, 'f', -1, 64)
	default:
		s := fmt.Sprint(v)
		if s == "<nil>" {
			return "NULL"
		}
		return "'" + escapeSQLLiteral(s) + "'"
	}
}

// capturePreChangeSnapshots inspects UPDATE/DELETE statements in an approved SQL ticket,
// captures bounded pre-change rows (max 500 per statement), encrypts the raw snapshot,
// and writes exact reverse INSERT/UPDATE rollback SQL onto both ticket_dml_snapshot and sql_ticket.rollback_sql.
func (s *Service) capturePreChangeSnapshots(
	ctx context.Context,
	tkt db.Ticket,
	asset db.Asset,
	prof worker.Profile,
	payload Payload,
	stmts []string,
	searchPathPrefix string,
	executorID string,
) {
	if s.store == nil || s.worker == nil {
		return
	}
	var allRollbackBlocks []string

	for _, stmt := range stmts {
		parsed := parseImpactStatement(stmt, payload.Schema, asset.DriverKey)
		if parsed.Kind != "update" && parsed.Kind != "delete" {
			continue
		}
		if parsed.QualifiedTable == "" || parsed.ChildSubqueryFrom == "" {
			continue
		}

		proj := "*"
		if parsed.TableAlias != "" {
			proj = parsed.TableAlias + ".*"
		}
		selectSQL := searchPathPrefix + fmt.Sprintf("SELECT %s FROM %s", proj, parsed.ChildSubqueryFrom)
		res, err := s.worker.Query(ctx, worker.QueryParams{
			RequestID:    db.NewUUIDv7(),
			TenantUserID: executorID,
			Profile:      prof,
			Database:     prof.Database,
			SQL:          selectSQL,
			TicketExec:   true,
			Limits:       worker.QueryLimits{MaxRows: 500, MaxBytes: 8 * 1024 * 1024, MaxCellBytes: 65536},
		})
		cols := res.Columns
		rows := res.Rows
		if (len(cols) == 0 || len(rows) == 0) && len(res.ResultSets) > 0 {
			for i := len(res.ResultSets) - 1; i >= 0; i-- {
				if len(res.ResultSets[i].Columns) > 0 && len(res.ResultSets[i].Rows) > 0 {
					cols = res.ResultSets[i].Columns
					rows = res.ResultSets[i].Rows
					break
				}
			}
		}
		if err != nil || res.Error != "" || len(cols) == 0 || len(rows) == 0 {
			continue
		}

		pkSet := map[string]bool{}
		if td, tdErr := s.worker.TableDetail(ctx, worker.TableDetailParams{
			RequestID:    db.NewUUIDv7(),
			TenantUserID: executorID,
			Profile:      prof,
			Database:     prof.Database,
			Schema:       firstNonEmpty(parsed.TableSchema, payload.Schema),
			Table:        parsed.BareTable,
			Kind:         "table",
		}); tdErr == nil && len(td.Columns) > 0 {
			var tdCols []struct {
				Name       string `json:"name"`
				PrimaryKey bool   `json:"primaryKey"`
			}
			if json.Unmarshal(td.Columns, &tdCols) == nil {
				for _, c := range tdCols {
					if c.PrimaryKey {
						pkSet[strings.ToLower(c.Name)] = true
					}
				}
			}
		}

		quotedCols := make([]string, len(cols))
		for i, col := range cols {
			quotedCols[i] = quoteSnapIdent(col, asset.DriverKey)
		}

		var rbLines []string
		rbLines = append(rbLines, fmt.Sprintf("-- Auto Pre-Change Snapshot (%s %s · %d 行)", strings.ToUpper(parsed.Kind), parsed.QualifiedTable, len(rows)))

		for _, row := range rows {
			if parsed.Kind == "delete" {
				lits := make([]string, len(cols))
				for ci := range cols {
					var cell any
					if ci < len(row) {
						cell = row[ci]
					}
					lits[ci] = formatRollbackLiteral(cell)
				}
				rbLines = append(rbLines, fmt.Sprintf("INSERT INTO %s (%s) VALUES (%s);",
					parsed.QualifiedTable, strings.Join(quotedCols, ", "), strings.Join(lits, ", ")))
				continue
			}

			// UPDATE rollback: SET original columns WHERE PK columns (or all original columns if no PK known).
			var setParts []string
			var whereParts []string
			for ci, colName := range cols {
				var cell any
				if ci < len(row) {
					cell = row[ci]
				}
				lit := formatRollbackLiteral(cell)
				isPK := pkSet[strings.ToLower(colName)]
				if !isPK {
					setParts = append(setParts, fmt.Sprintf("%s = %s", quotedCols[ci], lit))
				}
				if isPK || len(pkSet) == 0 {
					if cell == nil {
						whereParts = append(whereParts, fmt.Sprintf("%s IS NULL", quotedCols[ci]))
					} else {
						whereParts = append(whereParts, fmt.Sprintf("%s = %s", quotedCols[ci], lit))
					}
				}
			}
			if len(setParts) == 0 {
				for ci := range cols {
					var cell any
					if ci < len(row) {
						cell = row[ci]
					}
					setParts = append(setParts, fmt.Sprintf("%s = %s", quotedCols[ci], formatRollbackLiteral(cell)))
				}
			}
			if len(whereParts) == 0 {
				continue
			}
			rbLines = append(rbLines, fmt.Sprintf("UPDATE %s SET %s WHERE %s;",
				parsed.QualifiedTable, strings.Join(setParts, ", "), strings.Join(whereParts, " AND ")))
		}

		rbSQL := strings.Join(rbLines, "\n")
		allRollbackBlocks = append(allRollbackBlocks, rbSQL)

		blob := ""
		if s.vault != nil {
			if enc, encErr := s.vault.EncryptJSON(map[string]any{
				"columns": cols,
				"rows":    rows,
			}); encErr == nil {
				blob = enc
			}
		}

		snap, saveErr := s.store.CreateTicketDMLSnapshot(ctx, db.TicketDMLSnapshot{
			TicketID:     tkt.ID,
			AssetID:      asset.ID,
			DatabaseName: prof.Database,
			SchemaName:   firstNonEmpty(parsed.TableSchema, payload.Schema),
			TableName:    parsed.BareTable,
			Operation:    strings.ToUpper(parsed.Kind),
			RowCount:     len(rows),
			SnapshotBlob: blob,
			RollbackSQL:  rbSQL,
		})
		if saveErr == nil && s.Broker != nil {
			s.Broker.Publish(tkt.ID, "snapshot_captured", map[string]any{
				"snapshotId": snap.ID,
				"table":      snap.TableName,
				"operation":  snap.Operation,
				"rowCount":   snap.RowCount,
			})
		}
	}

	if len(allRollbackBlocks) > 0 {
		combined := strings.Join(allRollbackBlocks, "\n\n")
		_ = s.store.UpdateTicketRollbackSQL(ctx, tkt.ID, combined)
	}
}
