package httpapi

import (
	"context"
	"net/http"
	"regexp"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

type lineageNode struct {
	ID     string `json:"id"`
	Kind   string `json:"kind"` // table_col | saved_query | bi_report | schedule | notebook | pipeline | view
	Label  string `json:"label"`
	Table  string `json:"table,omitempty"`
	Column string `json:"column,omitempty"`
	Detail string `json:"detail,omitempty"`
}

type lineageEdge struct {
	Source   string `json:"source"`
	Target   string `json:"target"`
	Relation string `json:"relation"` // projection | filter | join | aggregate | write_target
}

func (s *Server) registerColumnLineageRoutes(mux *http.ServeMux) {
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/column-lineage", s.rbac.Middleware("query:read", s.handleColumnLineage))
}

var (
	selectProjRe  = regexp.MustCompile(`(?is)\bSELECT\s+(.*?)\s+\bFROM\b`)
	aliasAsRe     = regexp.MustCompile(`(?i)(.+?)\s+\bAS\s+([A-Za-z_][A-Za-z0-9_]*)$`)
	insertIntoRe  = regexp.MustCompile(`(?i)\bINSERT\s+INTO\s+([A-Za-z0-9_."]+)\s*\(([^)]+)\)`)
	createViewRe  = regexp.MustCompile(`(?i)\bCREATE\s+(?:OR\s+REPLACE\s+)?VIEW\s+([A-Za-z0-9_."]+)`)
	sqlWhereJoinRe = regexp.MustCompile(`(?i)\b(WHERE|JOIN|ON|GROUP\s+BY|ORDER\s+BY)\b`)
)

func extractSQLColumnRelations(sqlText string, tblRe, colRe *regexp.Regexp) (outCols []string, relations []string) {
	if !tblRe.MatchString(sqlText) {
		return nil, nil
	}
	if colRe != nil && !colRe.MatchString(sqlText) {
		return nil, nil
	}
	relSet := map[string]bool{}
	seenOut := map[string]bool{}
	addRel := func(r string) {
		if !relSet[r] {
			relSet[r] = true
			relations = append(relations, r)
		}
	}
	for _, m := range selectProjRe.FindAllStringSubmatch(sqlText, 8) {
		proj := m[1]
		for _, rawItem := range strings.Split(proj, ",") {
			item := strings.TrimSpace(rawItem)
			if item == "" {
				continue
			}
			if colRe != nil && !colRe.MatchString(item) {
				continue
			}
			targetCol := item
			if am := aliasAsRe.FindStringSubmatch(item); am != nil {
				targetCol = strings.TrimSpace(am[2])
			} else if dot := strings.LastIndexByte(item, '.'); dot >= 0 && dot+1 < len(item) {
				targetCol = strings.TrimSpace(item[dot+1:])
			}
			if strings.ContainsAny(item, "()") && regexp.MustCompile(`(?i)\b(SUM|COUNT|AVG|MIN|MAX)\s*\(`).MatchString(item) {
				addRel("aggregate")
			} else {
				addRel("projection")
			}
			if len(targetCol) <= 64 && !seenOut[targetCol] {
				seenOut[targetCol] = true
				outCols = append(outCols, targetCol)
			}
		}
	}
	for _, m := range sqlWhereJoinRe.FindAllStringSubmatch(sqlText, 8) {
		kw := strings.ToUpper(m[1])
		if strings.Contains(kw, "JOIN") || kw == "ON" {
			addRel("join")
		} else if kw == "WHERE" {
			addRel("filter")
		} else if strings.Contains(kw, "GROUP") {
			addRel("aggregate")
		}
	}
	if m := insertIntoRe.FindStringSubmatch(sqlText); m != nil {
		addRel("write_target")
	}
	if m := createViewRe.FindStringSubmatch(sqlText); m != nil {
		addRel("projection")
	}
	if len(relations) == 0 {
		relations = []string{"projection"}
	}
	return outCols, relations
}

func (s *Server) handleColumnLineage(w http.ResponseWriter, r *http.Request) {
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		TableName  string `json:"tableName"`
		ColumnName string `json:"columnName"`
		Schema     string `json:"schema"`
		Database   string `json:"database"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	tbl := strings.TrimSpace(req.TableName)
	if tbl == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "tableName 不能为空")
		return
	}
	tblRe, err := compileIdentRegex(tbl)
	if err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	col := strings.TrimSpace(req.ColumnName)
	var colRe *regexp.Regexp
	if col != "" {
		colRe, err = compileIdentRegex(col)
		if err != nil {
			writeError(w, http.StatusBadRequest, "bad_request", err.Error())
			return
		}
	}

	rootID := "src:" + tbl
	rootLabel := tbl
	if col != "" {
		rootID += "." + col
		rootLabel = tbl + "." + col
	}
	nodes := []lineageNode{{
		ID:     rootID,
		Kind:   "table_col",
		Label:  rootLabel,
		Table:  tbl,
		Column: col,
		Detail: strings.TrimSpace(req.Schema),
	}}
	edges := make([]lineageEdge, 0, 16)
	byKind := map[string]int{}

	var sgClient worker.SemanticGraphClient
	if sc, ok := s.worker.(worker.SemanticGraphClient); ok {
		sgClient = sc
	}
	resolveRelations := func(ctx context.Context, sqlText string) ([]string, []string) {
		if sgClient != nil {
			res, err := sgClient.ColumnLineage(ctx, worker.ColumnLineageRequest{
				Driver:     asset.DriverKey,
				SQL:        sqlText,
				TableName:  tbl,
				ColumnName: col,
			})
			if err == nil && len(res.Nodes) > 0 {
				var outCols []string
				relSet := map[string]bool{}
				seenOut := map[string]bool{}
				var rels []string
				for _, n := range res.Nodes {
					if (n.Kind == "output" || n.Kind == "target_table") && n.ColumnName != "" && !seenOut[n.ColumnName] {
						seenOut[n.ColumnName] = true
						outCols = append(outCols, n.ColumnName)
					}
					if n.Kind == "target_table" && !relSet["write_target"] {
						relSet["write_target"] = true
						rels = append(rels, "write_target")
					}
				}
				for _, e := range res.Edges {
					tr := strings.ToLower(strings.TrimSpace(e.Transform))
					rel := "projection"
					if strings.Contains(tr, "sum") || strings.Contains(tr, "count") || strings.Contains(tr, "avg") || strings.Contains(tr, "min") || strings.Contains(tr, "max") {
						rel = "aggregate"
					} else if strings.Contains(tr, "join") {
						rel = "join"
					} else if strings.Contains(tr, "filter") || strings.Contains(tr, "where") {
						rel = "filter"
					}
					if !relSet[rel] {
						relSet[rel] = true
						rels = append(rels, rel)
					}
				}
				if len(rels) == 0 {
					rels = []string{"projection"}
				}
				return outCols, rels
			}
		}
		// Minimal offline fallback when the C++ worker lineage RPC is unavailable.
		return extractSQLColumnRelations(sqlText, tblRe, colRe)
	}

	addConsumer := func(kind, id, title, sqlText string) {
		outCols, rels := resolveRelations(r.Context(), sqlText)
		if len(rels) == 0 {
			return
		}
		nodeID := kind + ":" + id
		detail := ""
		if len(outCols) > 0 {
			if len(outCols) > 4 {
				outCols = outCols[:4]
			}
			detail = "输出列: " + strings.Join(outCols, ", ")
		}
		nodes = append(nodes, lineageNode{
			ID:     nodeID,
			Kind:   kind,
			Label:  title,
			Detail: detail,
		})
		for _, rel := range rels {
			edges = append(edges, lineageEdge{
				Source:   rootID,
				Target:   nodeID,
				Relation: rel,
			})
		}
		byKind[kind]++
	}

	username, userID := "", ""
	if p != nil {
		username = p.User.Username
		userID = p.User.ID
	}
	if qs, err := s.store.ListSavedQueries(r.Context(), username); err == nil {
		for _, q := range qs {
			if q.AssetID != "" && q.AssetID != asset.ID {
				continue
			}
			addConsumer("saved_query", q.ID, q.Title, q.SQLText)
		}
	}
	if reps, err := s.store.ListBIReports(r.Context(), userID); err == nil {
		for _, rep := range reps {
			if rep.AssetID != "" && rep.AssetID != asset.ID {
				continue
			}
			addConsumer("bi_report", rep.ID, rep.ReportName, rep.SQLText)
		}
	}
	if jobs, err := s.store.ListScheduledSQLJobs(r.Context()); err == nil {
		for _, j := range jobs {
			if j.AssetID != "" && j.AssetID != asset.ID {
				continue
			}
			addConsumer("schedule", j.ID, j.JobName, j.SQLText)
		}
	}
	for _, nb := range s.loadNotebooks(r.Context()) {
		if nb.AssetID != "" && nb.AssetID != asset.ID {
			continue
		}
		var combined strings.Builder
		for _, c := range nb.Cells {
			if c.Kind == "sql" {
				combined.WriteString(c.Content)
				combined.WriteByte('\n')
			}
		}
		if combined.Len() > 0 {
			addConsumer("notebook", nb.ID, nb.Title, combined.String())
		}
	}
	if pipes, err := s.store.ListReleasePipelines(r.Context(), 50); err == nil {
		for _, rp := range pipes {
			touches := false
			for _, st := range rp.Stages {
				if st.AssetID == asset.ID {
					touches = true
					break
				}
			}
			if touches {
				addConsumer("pipeline", rp.ID, rp.Title, rp.SQLScript)
			}
		}
	}

	writeJSON(w, http.StatusOK, map[string]any{
		"tableName":  tbl,
		"columnName": col,
		"nodes":      nodes,
		"edges":      edges,
		"blastRadius": map[string]any{
			"totalImpacted": len(nodes) - 1,
			"byKind":        byKind,
		},
	})
}
