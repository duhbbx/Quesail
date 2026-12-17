package httpapi

import (
	"context"
	"net/http"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

// GlobalSearchItem represents one table, view, or column matched across authorized database assets.
type GlobalSearchItem struct {
	Key         string `json:"key"`
	Scope       string `json:"scope"` // table | column | object
	AssetID     string `json:"assetId"`
	AssetName   string `json:"assetName"`
	DriverKey   string `json:"driverKey"`
	EnvTier     string `json:"envTier"`
	Database    string `json:"database"`
	Schema      string `json:"schema"`
	ParentTable string `json:"parentTable,omitempty"`
	Name        string `json:"name"`
	Detail      string `json:"detail"`
	Comment     string `json:"comment,omitempty"`
	PrimaryKey  bool   `json:"primaryKey,omitempty"`
	Kind        string `json:"kind"` // table | view | column
}

func isSearchableSQLDriver(driverKey string) bool {
	d := strings.ToLower(strings.TrimSpace(driverKey))
	for _, skip := range []string{"ssh", "redis", "valkey", "mongo", "elastic", "opensearch", "kafka", "rabbitmq", "rocketmq", "pulsar", "nats", "mqtt", "nacos", "consul", "etcd", "zookeeper", "zk"} {
		if strings.Contains(d, skip) {
			return false
		}
	}
	return true
}

func (s *Server) listAccessibleSearchAssets(ctx context.Context, p *rbac.Principal, assetFilter string) ([]db.Asset, error) {
	if strings.TrimSpace(assetFilter) != "" {
		a, err := s.store.GetAssetByID(ctx, strings.TrimSpace(assetFilter))
		if err != nil {
			return nil, err
		}
		if a.ID == "" || a.AssetKind != "database" {
			return nil, nil
		}
		allowed, err := s.rbac.CanAccessAsset(ctx, p, a, "", "")
		if err != nil || !allowed {
			return nil, err
		}
		return []db.Asset{a}, nil
	}

	var candidates []db.Asset
	if rbac.CanManageAllAssets(p) {
		all, err := s.store.ListAssets(ctx, nil, "")
		if err != nil {
			return nil, err
		}
		candidates = all
	} else {
		seen := make(map[string]struct{})
		projIDs, err := s.rbac.AccessibleProjectIDs(ctx, p)
		if err != nil {
			return nil, err
		}
		if len(projIDs) > 0 {
			pa, err := s.store.ListAssets(ctx, projIDs, "")
			if err != nil {
				return nil, err
			}
			for _, a := range pa {
				if _, ok := seen[a.ID]; !ok {
					seen[a.ID] = struct{}{}
					candidates = append(candidates, a)
				}
			}
		}
		grantAssetIDs, _, err := s.rbac.AccessibleAssetIDsFromGrants(ctx, p)
		if err != nil {
			return nil, err
		}
		if len(grantAssetIDs) > 0 {
			ga, err := s.store.ListAssetsByIDs(ctx, grantAssetIDs, "")
			if err != nil {
				return nil, err
			}
			for _, a := range ga {
				if _, ok := seen[a.ID]; !ok {
					seen[a.ID] = struct{}{}
					candidates = append(candidates, a)
				}
			}
		}
	}

	out := make([]db.Asset, 0, len(candidates))
	for _, a := range candidates {
		if a.AssetKind != "database" || !isSearchableSQLDriver(a.DriverKey) {
			continue
		}
		out = append(out, a)
		if len(out) >= 10 {
			break
		}
	}
	return out, nil
}

func (s *Server) handleGlobalObjectSearch(w http.ResponseWriter, r *http.Request) {
	p, ok := rbac.FromContext(r.Context())
	if !ok || p == nil {
		writeError(w, http.StatusUnauthorized, "unauthorized", "未登录或会话已失效")
		return
	}

	q := strings.ToLower(strings.TrimSpace(r.URL.Query().Get("q")))
	assetID := strings.TrimSpace(r.URL.Query().Get("assetId"))
	dbOverride := strings.TrimSpace(r.URL.Query().Get("database"))
	scope := strings.ToLower(strings.TrimSpace(r.URL.Query().Get("scope")))
	if scope == "" {
		scope = "all"
	}
	refresh := r.URL.Query().Get("refresh") == "true"

	limit := 120
	if rawLim := strings.TrimSpace(r.URL.Query().Get("limit")); rawLim != "" {
		if v, err := strconv.Atoi(rawLim); err == nil && v > 0 {
			if v > 300 {
				v = 300
			}
			limit = v
		}
	}

	assets, err := s.listAccessibleSearchAssets(r.Context(), p, assetID)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "list_assets_failed", err.Error())
		return
	}

	type assetSearchOut struct {
		items []GlobalSearchItem
	}
	results := make([]assetSearchOut, len(assets))
	sem := make(chan struct{}, 4)
	var wg sync.WaitGroup

	for idx, a := range assets {
		wg.Add(1)
		go func(i int, target db.Asset) {
			defer wg.Done()
			sem <- struct{}{}
			defer func() { <-sem }()

			prof, err := s.inspection.BuildWorkerProfile(target)
			if err != nil {
				return
			}
			targetDB := firstString(dbOverride, target.DBName)
			subCtx, cancel := context.WithTimeout(r.Context(), 8*time.Second)
			defer cancel()

			scRes, err := s.worker.Schema(subCtx, worker.SchemaParams{
				RequestID:    db.NewUUIDv7(),
				TenantUserID: p.User.ID,
				Profile:      prof,
				Database:     targetDB,
				ForceRefresh: refresh,
			})
			if err != nil {
				return
			}

			local := make([]GlobalSearchItem, 0, 32)
			for _, tbl := range scRes.Tables {
				if allowed, _ := s.rbac.CanAccessAssetScope(subCtx, p, target, targetDB, tbl.Schema, tbl.Name); !allowed {
					continue
				}
				isView := strings.EqualFold(tbl.Kind, "view") || strings.EqualFold(tbl.Kind, "materialized_view") || strings.EqualFold(tbl.Kind, "materializedView")
				tblScope := "table"
				tblKind := "table"
				if isView {
					tblScope = "object"
					tblKind = "view"
				}
				schemaName := firstString(tbl.Schema, "public")
				tblHaystack := strings.ToLower(tbl.Name + " " + schemaName + " " + tbl.Comment + " " + target.AssetName)
				if (scope == "all" || scope == tblScope) && (q == "" || strings.Contains(tblHaystack, q)) {
					detailStr := "VIEW"
					if !isView {
						detailStr = strconv.Itoa(len(tbl.Columns)) + " 列"
					}
					local = append(local, GlobalSearchItem{
						Key:       target.ID + ":" + tblKind + ":" + schemaName + "." + tbl.Name,
						Scope:     tblScope,
						AssetID:   target.ID,
						AssetName: target.AssetName,
						DriverKey: target.DriverKey,
						EnvTier:   target.EnvTier,
						Database:  targetDB,
						Schema:    schemaName,
						Name:      tbl.Name,
						Detail:    detailStr,
						Comment:   tbl.Comment,
						Kind:      tblKind,
					})
				}

				if scope == "all" || scope == "column" {
					for _, col := range tbl.Columns {
						colHaystack := strings.ToLower(col.Name + " " + col.Type + " " + tbl.Name + " " + schemaName + " " + target.AssetName)
						if q == "" || strings.Contains(colHaystack, q) {
							det := col.Type
							if col.PrimaryKey {
								det += " · PK"
							}
							local = append(local, GlobalSearchItem{
								Key:         target.ID + ":col:" + schemaName + "." + tbl.Name + "." + col.Name,
								Scope:       "column",
								AssetID:     target.ID,
								AssetName:   target.AssetName,
								DriverKey:   target.DriverKey,
								EnvTier:     target.EnvTier,
								Database:    targetDB,
								Schema:      schemaName,
								ParentTable: tbl.Name,
								Name:        col.Name,
								Detail:      det,
								PrimaryKey:  col.PrimaryKey,
								Kind:        "column",
							})
						}
					}
				}
			}
			results[i] = assetSearchOut{items: local}
		}(idx, a)
	}
	wg.Wait()

	merged := make([]GlobalSearchItem, 0, limit)
	truncated := false
	for _, rOut := range results {
		for _, item := range rOut.items {
			if len(merged) >= limit {
				truncated = true
				break
			}
			merged = append(merged, item)
		}
		if truncated {
			break
		}
	}

	writeJSON(w, http.StatusOK, map[string]any{
		"items":         merged,
		"total":         len(merged),
		"scannedAssets": len(assets),
		"truncated":     truncated,
	})
}
