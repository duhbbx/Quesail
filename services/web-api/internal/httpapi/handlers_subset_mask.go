package httpapi

import (
	"fmt"
	"net/http"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/db"
)

func (s *Server) registerSubsetMaskRoutes(mux *http.ServeMux) {
	mux.HandleFunc("POST /api/v1/workbench/subset-mask/preview", s.rbac.Middleware("query:read", s.handleSubsetMaskPreview))
}

func syntheticMaskValue(category string, idx int) string {
	names := []string{"张伟", "李娜", "王强", "赵敏", "陈晨", "周磊"}
	cities := []string{"上海市浦东新区示例路 88 号", "北京市朝阳区测试街 12 号", "杭州市西湖区园区 6 号", "深圳市南山区科技路 19 号"}
	switch strings.ToLower(category) {
	case "name":
		return names[idx%len(names)]
	case "phone":
		return fmt.Sprintf("138****%04d", 1000+(idx*37)%8999)
	case "email":
		return fmt.Sprintf("user_%d@masked.local", idx+1)
	case "id_card":
		return fmt.Sprintf("110101199001%02d****", (idx%28)+1)
	case "bank_card":
		return fmt.Sprintf("6222****%04d", 2000+(idx*53)%7999)
	case "address":
		return cities[idx%len(cities)]
	case "credential":
		return "***REDACTED***"
	default:
		return fmt.Sprintf("masked_%d", idx+1)
	}
}

func (s *Server) handleSubsetMaskPreview(w http.ResponseWriter, r *http.Request) {
	var req struct {
		SourceAssetID   string   `json:"sourceAssetId"`
		Tables          []string `json:"tables"`
		SampleRatio     float64  `json:"sampleRatio"` // 0.01 .. 1.0
		MaxRowsPerTable int      `json:"maxRowsPerTable"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if req.SourceAssetID == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "sourceAssetId 不能为空")
		return
	}
	if _, ok := s.loadAuthorizedAsset(w, r, req.SourceAssetID, "", ""); !ok {
		return
	}
	ratio := req.SampleRatio
	if ratio <= 0 || ratio > 1 {
		ratio = 0.1
	}
	maxRows := req.MaxRowsPerTable
	if maxRows <= 0 {
		maxRows = 500
	}
	if maxRows > 10000 {
		maxRows = 10000
	}

	tags, _ := s.store.ListSensitiveColumnTags(r.Context(), db.SensitiveColumnFilter{AssetID: req.SourceAssetID})
	tableFilter := map[string]bool{}
	for _, t := range req.Tables {
		if clean := strings.ToLower(strings.TrimSpace(t)); clean != "" {
			tableFilter[clean] = true
		}
	}

	type colMaskPlan struct {
		TableName string `json:"tableName"`
		ColName   string `json:"colName"`
		Category  string `json:"category"`
		Algorithm string `json:"algorithm"`
		SampleVal string `json:"sampleVal"`
	}
	plan := make([]colMaskPlan, 0, len(tags))
	sqlLines := make([]string, 0, 8)
	sqlLines = append(sqlLines, fmt.Sprintf("-- Quesail 生产子集脱敏克隆脚本 (采样比例 %.0f%%, 单表上限 %d 行)", ratio*100, maxRows))
	for i, tg := range tags {
		if len(tableFilter) > 0 && !tableFilter[strings.ToLower(tg.TableName)] {
			continue
		}
		plan = append(plan, colMaskPlan{
			TableName: tg.TableName,
			ColName:   tg.ColumnName,
			Category:  tg.Category,
			Algorithm: firstString(tg.MaskAlgo, "synthetic"),
			SampleVal: syntheticMaskValue(tg.Category, i),
		})
	}
	if len(req.Tables) > 0 {
		for _, tbl := range req.Tables {
			sqlLines = append(sqlLines, fmt.Sprintf("SELECT * FROM %s LIMIT %d; -- 按脱敏规则实时替换敏感列后导入目标库", tbl, maxRows))
		}
	} else {
		sqlLines = append(sqlLines, fmt.Sprintf("-- 请指定目标表名，将按 %d 条敏感标签规则自动脱敏", len(plan)))
	}

	writeJSON(w, http.StatusOK, map[string]any{
		"sourceAssetId":   req.SourceAssetID,
		"sampleRatio":     ratio,
		"maxRowsPerTable": maxRows,
		"maskingCoverage": len(plan),
		"plan":            plan,
		"generatedSql":    strings.Join(sqlLines, "\n"),
	})
}
