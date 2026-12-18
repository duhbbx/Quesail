package ticket

import (
	"context"
	"encoding/json"
	"fmt"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/drivers"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

// PostCheckItem captures a single read-only verification assertion executed after a ticket finishes.
type PostCheckItem struct {
	CheckType string `json:"checkType"` // row_deviation | object_health | relation_integrity
	Target    string `json:"target"`
	Status    string `json:"status"` // passed | warning | failed
	Detail    string `json:"detail"`
}

// PostCheckReport summarizes post-execution verification checks for a succeeded change ticket.
type PostCheckReport struct {
	CheckedAtMs        int64           `json:"checkedAtMs"`
	OverallStatus      string          `json:"overallStatus"` // passed | warning | failed
	Summary            string          `json:"summary"`
	EstimatedRows      int64           `json:"estimatedRows"`
	ActualAffectedRows int64           `json:"actualAffectedRows"`
	Items              []PostCheckItem `json:"items"`
}

// RunPostCheck executes read-only post-execution verifications (row deviation, object compilation/readability, dependent relations)
// and persists the report inside the ticket's payload_json.
func (s *Service) RunPostCheck(ctx context.Context, ticketID, actorUserID string) (PostCheckReport, error) {
	tkt, err := s.store.GetTicketByID(ctx, ticketID)
	if err != nil {
		return PostCheckReport{}, err
	}
	asset, err := s.store.GetAssetByID(ctx, tkt.AssetID)
	if err != nil {
		return PostCheckReport{}, err
	}

	var payload Payload
	if len(tkt.PayloadJSON) > 0 {
		_ = json.Unmarshal(tkt.PayloadJSON, &payload)
	}
	var logs []ExecStatementLog
	if len(tkt.ExecLogJSON) > 0 {
		_ = json.Unmarshal(tkt.ExecLogJSON, &logs)
	}

	var actualRows int64
	for _, l := range logs {
		if l.AffectedRows > 0 {
			actualRows += l.AffectedRows
		}
	}

	estimatedRows := int64(-1)
	if payload.Impact != nil {
		estimatedRows = payload.Impact.TotalAffectedRows
	}

	items := make([]PostCheckItem, 0)
	if estimatedRows >= 0 {
		diff := actualRows - estimatedRows
		if diff < 0 {
			diff = -diff
		}
		threshold := estimatedRows / 2
		if threshold < 10 {
			threshold = 10
		}
		if diff > threshold {
			items = append(items, PostCheckItem{
				CheckType: "row_deviation",
				Target:    tkt.TicketNo,
				Status:    "warning",
				Detail:    fmt.Sprintf("实际影响行数 (%d) 与执行前预估 (%d) 偏差超过阈值", actualRows, estimatedRows),
			})
		} else {
			items = append(items, PostCheckItem{
				CheckType: "row_deviation",
				Target:    tkt.TicketNo,
				Status:    "passed",
				Detail:    fmt.Sprintf("实际影响行数 (%d) 与预估 (%d) 一致或偏差在安全范围内", actualRows, estimatedRows),
			})
		}
	} else {
		items = append(items, PostCheckItem{
			CheckType: "row_deviation",
			Target:    tkt.TicketNo,
			Status:    "passed",
			Detail:    fmt.Sprintf("共执行 %d 条语句，累计影响 %d 行", len(logs), actualRows),
		})
	}

	if !isNonSQLDriver(asset.DriverKey) && (asset.AssetKind == "" || asset.AssetKind == "database") {
		var sec crypto.SecretBlob
		if asset.SecretBlob != "" && s.vault != nil {
			_ = s.vault.DecryptJSON(asset.SecretBlob, &sec)
		}
		sslMode := strings.TrimSpace(sec.Options["sslMode"])
		dbName := firstNonEmpty(payload.Database, asset.DBName)
		schemaName := strings.TrimSpace(payload.Schema)
		prof := worker.Profile{
			ConnectionID: asset.ID,
			Driver:       asset.DriverKey,
			Host:         asset.Host,
			Port:         asset.Port,
			Database:     dbName,
			User:         asset.Username,
			Password:     sec.Password,
			Environment:  asset.EnvTier,
			ReadOnly:     worker.EffectiveReadOnly(asset.DriverKey, true),
			TLSEnabled:   sslMode == "require" || sslMode == "verify-ca" || sslMode == "verify-full",
			SSLMode:      sslMode,
			Options:      drivers.ApplyInstalledJarOption(s.driversDir, asset.DriverKey, sec.Options),
		}

		for idx, obj := range payload.ObjectDiffs {
			if idx >= 8 {
				break
			}
			targetSchema := firstNonEmpty(strings.TrimSpace(obj.Schema), schemaName)
			qual := formatDiffObjectName(targetSchema, obj.ObjectName)
			isDrop := strings.EqualFold(obj.ChangeType, "drop")
			if strings.EqualFold(obj.ObjectKind, "table") {
				det, dErr := s.worker.TableDetail(ctx, worker.TableDetailParams{
					RequestID:    db.NewUUIDv7(),
					TenantUserID: actorUserID,
					Profile:      prof,
					Database:     dbName,
					Schema:       targetSchema,
					Table:        obj.ObjectName,
				})
				if isDrop {
					if dErr == nil && !det.Exists {
						items = append(items, PostCheckItem{CheckType: "object_health", Target: qual, Status: "passed", Detail: "表已按预期移除"})
					} else if dErr == nil && det.Exists {
						items = append(items, PostCheckItem{CheckType: "object_health", Target: qual, Status: "failed", Detail: "表在 DROP 执行后仍存在"})
					}
				} else {
					if dErr != nil || !det.Exists {
						items = append(items, PostCheckItem{CheckType: "object_health", Target: qual, Status: "failed", Detail: "变更后无法读取表元数据，请检查对象是否正常创建"})
					} else {
						items = append(items, PostCheckItem{CheckType: "object_health", Target: qual, Status: "passed", Detail: fmt.Sprintf("表结构健康，当前共 %d 列", len(det.Columns))})
					}
				}
				continue
			}

			srcRes, sErr := s.worker.ObjectSource(ctx, worker.ObjectSourceParams{
				RequestID:    db.NewUUIDv7(),
				TenantUserID: actorUserID,
				Profile:      prof,
				Node: worker.CatalogNode{
					Kind:     workerNodeKind(obj.ObjectKind),
					Name:     obj.ObjectName,
					Object:   obj.ObjectName,
					Database: dbName,
					Schema:   targetSchema,
				},
			})
			if isDrop {
				if sErr == nil && !srcRes.Exists {
					items = append(items, PostCheckItem{CheckType: "object_health", Target: qual, Status: "passed", Detail: fmt.Sprintf("%s 已按预期删除", objectKindLabel(obj.ObjectKind))})
				} else if sErr == nil && srcRes.Exists {
					items = append(items, PostCheckItem{CheckType: "object_health", Target: qual, Status: "warning", Detail: fmt.Sprintf("%s 执行删除后仍可查询到定义", objectKindLabel(obj.ObjectKind))})
				}
			} else {
				if sErr != nil || !srcRes.Exists {
					items = append(items, PostCheckItem{CheckType: "object_health", Target: qual, Status: "failed", Detail: fmt.Sprintf("%s 变更后不可读或定义丢失", objectKindLabel(obj.ObjectKind))})
				} else {
					items = append(items, PostCheckItem{CheckType: "object_health", Target: qual, Status: "passed", Detail: fmt.Sprintf("%s 定义已可读生效", objectKindLabel(obj.ObjectKind))})
				}
			}
		}

		if payload.Impact != nil {
			checkedRel := map[string]bool{}
			for _, st := range payload.Impact.Statements {
				for _, rel := range st.RelatedImpacts {
					if len(checkedRel) >= 4 || strings.TrimSpace(rel.TableName) == "" || checkedRel[rel.TableName] {
						continue
					}
					checkedRel[rel.TableName] = true
					relSchema := schemaName
					relTbl := rel.TableName
					if parts := strings.SplitN(rel.TableName, ".", 2); len(parts) == 2 {
						relSchema = parts[0]
						relTbl = parts[1]
					}
					if det, dErr := s.worker.TableDetail(ctx, worker.TableDetailParams{
						RequestID:    db.NewUUIDv7(),
						TenantUserID: actorUserID,
						Profile:      prof,
						Database:     dbName,
						Schema:       relSchema,
						Table:        relTbl,
					}); dErr == nil && det.Exists {
						items = append(items, PostCheckItem{
							CheckType: "relation_integrity",
							Target:    rel.TableName,
							Status:    "passed",
							Detail:    fmt.Sprintf("关联表可用（%s）", rel.RelationKind),
						})
					} else {
						items = append(items, PostCheckItem{
							CheckType: "relation_integrity",
							Target:    rel.TableName,
							Status:    "warning",
							Detail:    "未能确认关联表元数据状态",
						})
					}
				}
			}
		}
	}

	overall := "passed"
	warnCnt, failCnt := 0, 0
	for _, it := range items {
		if it.Status == "failed" {
			failCnt++
			overall = "failed"
		} else if it.Status == "warning" {
			warnCnt++
			if overall != "failed" {
				overall = "warning"
			}
		}
	}
	summary := fmt.Sprintf("自动验收完成：共检查 %d 项（通过 %d、告警 %d、失败 %d）", len(items), len(items)-warnCnt-failCnt, warnCnt, failCnt)

	rep := PostCheckReport{
		CheckedAtMs:        time.Now().UnixMilli(),
		OverallStatus:      overall,
		Summary:            summary,
		EstimatedRows:      estimatedRows,
		ActualAffectedRows: actualRows,
		Items:              items,
	}

	payload.PostCheck = &rep
	if rawPayload, mErr := json.Marshal(payload); mErr == nil {
		_ = s.store.UpdateTicketPayload(ctx, tkt.ID, rawPayload)
	}
	if s.audit != nil {
		_ = s.audit.Record(ctx, actorUserID, "", tkt.AssetID, tkt.EnvTier, "ticket", "post_check", overall, "", rep)
	}
	return rep, nil
}
