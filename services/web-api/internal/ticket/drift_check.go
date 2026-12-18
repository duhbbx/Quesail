package ticket

import (
	"context"
	"encoding/json"
	"fmt"
	"strings"
	"time"
)

// ExecuteOptions controls optional pre-execute safeguards.
type ExecuteOptions struct {
	ForceOnDrift bool `json:"forceOnDrift,omitempty"`
}

// ObjectDriftEntry describes pre-execute schema drift on one target object.
type ObjectDriftEntry struct {
	ObjectKind      string `json:"objectKind"`
	Schema          string `json:"schema,omitempty"`
	ObjectName      string `json:"objectName"`
	SnapshotExisted bool   `json:"snapshotExisted"`
	LiveExisted     bool   `json:"liveExisted"`
	SnapshotDDL     string `json:"snapshotDdl,omitempty"`
	LiveDDL         string `json:"liveDdl,omitempty"`
	Drifted         bool   `json:"drifted"`
	Reason          string `json:"reason,omitempty"`
}

// PreExecuteDriftReport summarizes live vs submitted schema baseline comparison before ticket execution.
type PreExecuteDriftReport struct {
	CheckedAtMs int64              `json:"checkedAtMs"`
	HasDrift    bool               `json:"hasDrift"`
	Summary     string             `json:"summary"`
	Items       []ObjectDriftEntry `json:"items"`
}

// DriftBlockedError is returned when pre-execute drift check detects changes since ticket submission.
type DriftBlockedError struct {
	Report PreExecuteDriftReport
}

func (e *DriftBlockedError) Error() string {
	if e != nil && strings.TrimSpace(e.Report.Summary) != "" {
		return "执行前对象漂移校验拦截：" + e.Report.Summary
	}
	return "执行前检测到目标对象与工单提交时快照不一致，已阻止自动执行"
}

func normalizeDriftDDL(s string) string {
	s = strings.ReplaceAll(s, "\r\n", "\n")
	lines := strings.Split(s, "\n")
	for i := range lines {
		lines[i] = strings.TrimRight(lines[i], " \t")
	}
	return strings.TrimSpace(strings.Join(lines, "\n"))
}

// CheckPreExecuteDrift re-fetches live definitions for objects in payload.ObjectDiffs and compares them
// against the snapshot saved at ticket submission / impact refresh time.
func (s *Service) CheckPreExecuteDrift(ctx context.Context, ticketID, actorUserID string) (PreExecuteDriftReport, error) {
	tkt, err := s.store.GetTicketByID(ctx, ticketID)
	if err != nil {
		return PreExecuteDriftReport{}, err
	}
	var payload Payload
	_ = json.Unmarshal(tkt.PayloadJSON, &payload)

	rep := PreExecuteDriftReport{
		CheckedAtMs: time.Now().UnixMilli(),
		Items:       make([]ObjectDriftEntry, 0, len(payload.ObjectDiffs)),
	}
	if !isChangeTicketKind(tkt.TicketKind) || len(payload.ObjectDiffs) == 0 {
		rep.Summary = "当前工单无对象结构快照需要比对"
		return rep, nil
	}

	asset, err := s.store.GetAssetByID(ctx, tkt.AssetID)
	if err != nil {
		return PreExecuteDriftReport{}, err
	}
	if isNonSQLDriver(asset.DriverKey) {
		rep.Summary = "非关系型数据源无需 DDL 对象漂移校验"
		return rep, nil
	}

	liveDiffs, err := s.AnalyzeObjectDiffs(
		ctx,
		firstNonEmpty(actorUserID, tkt.ApplicantID),
		asset,
		firstNonEmpty(strings.TrimSpace(payload.Database), asset.DBName),
		strings.TrimSpace(payload.Schema),
		payload.SQL,
		payload.ObjectDiffs,
	)
	if err != nil {
		return PreExecuteDriftReport{}, fmt.Errorf("执行前拉取目标库最新对象定义失败: %w", err)
	}

	liveByKey := make(map[string]ObjectDiffItem, len(liveDiffs)*2)
	liveByBare := make(map[string]ObjectDiffItem, len(liveDiffs))
	for _, ld := range liveDiffs {
		k := diffTargetKey(ld.ObjectKind, firstNonEmpty(ld.Schema, payload.Schema), ld.ObjectName)
		liveByKey[k] = ld
		bare := diffTargetKey(ld.ObjectKind, "", ld.ObjectName)
		if _, ok := liveByBare[bare]; !ok {
			liveByBare[bare] = ld
		}
	}

	var driftedNames []string
	for _, snap := range payload.ObjectDiffs {
		k := diffTargetKey(snap.ObjectKind, firstNonEmpty(snap.Schema, payload.Schema), snap.ObjectName)
		live, ok := liveByKey[k]
		if !ok {
			live, ok = liveByBare[diffTargetKey(snap.ObjectKind, "", snap.ObjectName)]
		}
		if !ok && len(payload.ObjectDiffs) == 1 && len(liveDiffs) == 1 {
			live = liveDiffs[0]
			ok = true
		}

		entry := ObjectDriftEntry{
			ObjectKind:      normalizeObjectKind(snap.ObjectKind),
			Schema:          firstNonEmpty(snap.Schema, payload.Schema),
			ObjectName:      snap.ObjectName,
			SnapshotExisted: snap.ExistedBefore,
			SnapshotDDL:     snap.BeforeDDL,
		}
		if !ok {
			entry.Drifted = true
			entry.Reason = "未能匹配到当前线上对象定义"
		} else {
			entry.LiveExisted = live.ExistedBefore
			entry.LiveDDL = live.BeforeDDL
			if entry.SnapshotExisted != entry.LiveExisted {
				entry.Drifted = true
				if entry.LiveExisted {
					entry.Reason = "提交时目标库不存在该对象，但当前线上已存在同名对象"
				} else {
					entry.Reason = "提交时目标库存在该对象，但当前线上已被删除"
				}
			} else if normalizeDriftDDL(entry.SnapshotDDL) != normalizeDriftDDL(entry.LiveDDL) {
				entry.Drifted = true
				entry.Reason = "审批期间线上对象定义已被其他操作修改，与提交时快照不一致"
			}
		}
		if entry.Drifted {
			rep.HasDrift = true
			driftedNames = append(driftedNames, formatDiffObjectName(entry.Schema, entry.ObjectName))
		}
		rep.Items = append(rep.Items, entry)
	}

	if rep.HasDrift {
		rep.Summary = fmt.Sprintf("检测到 %d 个对象自工单提交后发生结构漂移：%s", len(driftedNames), strings.Join(driftedNames, "、"))
	} else {
		rep.Summary = fmt.Sprintf("已校验 %d 个对象，当前线上定义与工单提交快照一致", len(rep.Items))
	}
	return rep, nil
}
