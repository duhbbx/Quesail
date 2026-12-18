package httpapi

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

func canManageGrants(p *rbac.Principal) bool {
	return p != nil && (p.IsSuperAdmin || p.HasCapability("users:manage") || p.HasCapability("assets:manage"))
}

func canReviewAccessRequests(p *rbac.Principal) bool {
	return canManageGrants(p)
}

func (s *Server) pushAccessRequestEvents(req db.DBAccessRequest, reason string) {
	if s.events == nil {
		return
	}
	s.events.Broadcast("access_request.updated", map[string]any{
		"requestId":   req.ID,
		"requestNo":   req.RequestNo,
		"reqState":    req.ReqState,
		"applicantId": req.ApplicantID,
		"reason":      reason,
	})
	users := s.events.ConnectedUsers()
	if len(users) == 0 {
		return
	}
	baseCtx := s.bgCtx
	if baseCtx == nil {
		baseCtx = context.Background()
	}
	go func() {
		ctx, cancel := context.WithTimeout(baseCtx, 5*time.Second)
		defer cancel()
		cnt, err := s.store.CountPendingDBAccessRequests(ctx)
		if err != nil {
			return
		}
		for _, u := range users {
			if ctx.Err() != nil {
				return
			}
			p, err := s.rbac.LoadPrincipal(ctx, u.UserID)
			if err != nil || !canReviewAccessRequests(p) {
				continue
			}
			s.events.PublishToUser(u.UserID, "access_request.pending_count", map[string]any{
				"count": cnt,
			})
		}
	}()
}

func (s *Server) handleListUserGrants(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canManageGrants(p) {
		writeError(w, http.StatusForbidden, "forbidden", "缺少用户库权限分配权限")
		return
	}
	userID := r.PathValue("userId")
	if _, err := s.store.GetUserByID(r.Context(), userID); errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "用户不存在")
		return
	} else if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	activeOnly := r.URL.Query().Get("activeOnly") == "true"
	items, err := s.store.ListUserAssetGrants(r.Context(), userID, r.URL.Query().Get("assetId"), activeOnly, time.Now().UnixMilli())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

type grantAssignInput struct {
	AssetID      string `json:"assetId"`
	DatabaseName string `json:"databaseName"`
	SchemaName   string `json:"schemaName"`
	AccessMode   string `json:"accessMode"`
	ExpireHours  int    `json:"expireHours"`
	Remark       string `json:"remark"`
}

func (s *Server) handleCreateUserGrant(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	if !canManageGrants(actor) {
		writeError(w, http.StatusForbidden, "forbidden", "缺少用户库权限分配权限")
		return
	}
	userID := r.PathValue("userId")
	if _, err := s.store.GetUserByID(r.Context(), userID); errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "目标用户不存在")
		return
	} else if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}

	var req grantAssignInput
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.AssetID) == "" {
		writeError(w, http.StatusBadRequest, "missing_asset_id", "请选择要授权的数据源或主机资产")
		return
	}
	asset, err := s.store.GetAssetByID(r.Context(), req.AssetID)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "asset_not_found", "目标资产不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	if strings.EqualFold(strings.TrimSpace(req.AccessMode), "ddl") && !strings.EqualFold(asset.EnvTier, "dev") {
		writeError(w, http.StatusBadRequest, "ddl_grant_dev_only", fmt.Sprintf("结构变更 (DDL) 权限仅允许授予开发环境 (dev) 资产，当前资产「%s」属于 %s 环境", asset.AssetName, asset.EnvTier))
		return
	}

	var expireMs int64
	if req.ExpireHours > 0 {
		expireMs = time.Now().Add(time.Duration(req.ExpireHours) * time.Hour).UnixMilli()
	}

	grant, err := s.store.CreateUserAssetGrant(r.Context(), db.UserAssetGrant{
		UserID:       userID,
		AssetID:      asset.ID,
		AssetName:    asset.AssetName,
		DriverKey:    asset.DriverKey,
		EnvTier:      asset.EnvTier,
		DatabaseName: req.DatabaseName,
		SchemaName:   req.SchemaName,
		AccessMode:   req.AccessMode,
		ExpireMs:     expireMs,
		GrantedBy:    actor.User.ID,
		Remark:       strings.TrimSpace(req.Remark),
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "grant_failed", err.Error())
		return
	}

	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, asset.ID, asset.EnvTier, "rbac", "grant_user_db", "high", clientIP(r), map[string]any{
		"targetUserId": userID,
		"database":     grant.DatabaseName,
		"schema":       grant.SchemaName,
		"accessMode":   grant.AccessMode,
		"expireMs":     grant.ExpireMs,
	})
	if s.events != nil {
		s.events.PublishToUser(userID, "grants.updated", map[string]any{"assetId": asset.ID})
	}
	writeJSON(w, http.StatusCreated, map[string]any{"grant": grant})
}

func (s *Server) handleDeleteUserGrant(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	if !canManageGrants(actor) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可撤销已分配的数据库权限")
		return
	}
	userID := r.PathValue("userId")
	grantID := r.PathValue("grantId")
	if err := s.store.DeleteUserAssetGrant(r.Context(), grantID); errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "授权记录不存在")
		return
	} else if err != nil {
		writeError(w, http.StatusInternalServerError, "delete_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "rbac", "revoke_user_db", "high", clientIP(r), map[string]any{
		"targetUserId": userID,
		"grantId":      grantID,
	})
	if s.events != nil {
		s.events.PublishToUser(userID, "grants.updated", map[string]any{"grantId": grantID})
	}
	w.WriteHeader(http.StatusNoContent)
}

func (s *Server) handleListMyGrants(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	items, err := s.store.ListUserAssetGrants(r.Context(), p.User.ID, "", true, time.Now().UnixMilli())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleListAccessRequests(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	limit, offset := parseLimitOffset(r, 100)
	applicantID := ""
	if !canReviewAccessRequests(p) || r.URL.Query().Get("mine") == "true" {
		applicantID = p.User.ID
	}
	items, err := s.store.ListDBAccessRequests(r.Context(), applicantID, r.URL.Query().Get("state"), limit, offset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handlePendingAccessRequestCount(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canReviewAccessRequests(p) {
		writeJSON(w, http.StatusOK, map[string]any{"count": 0})
		return
	}
	cnt, err := s.store.CountPendingDBAccessRequests(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"count": cnt})
}

func (s *Server) handleCreateAccessRequest(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		RequestedScope string `json:"requestedScope"`
		AccessMode     string `json:"accessMode"`
		ExpireHours    int    `json:"expireHours"`
		Reason         string `json:"reason"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	scope := strings.TrimSpace(req.RequestedScope)
	reason := strings.TrimSpace(req.Reason)
	if scope == "" {
		writeError(w, http.StatusBadRequest, "missing_scope", "请说明需要申请访问的数据库或 Schema")
		return
	}
	if reason == "" {
		writeError(w, http.StatusBadRequest, "missing_reason", "请填写申请原因或业务用途")
		return
	}
	applicantName := firstString(p.User.DisplayName, p.User.Username)
	created, err := s.store.CreateDBAccessRequest(r.Context(), db.DBAccessRequest{
		ApplicantID:    p.User.ID,
		ApplicantName:  applicantName,
		ApplicantEmail: p.User.Email,
		RequestedScope: scope,
		AccessMode:     req.AccessMode,
		ExpireHours:    req.ExpireHours,
		Reason:         reason,
		ReqState:       "pending",
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "create_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "rbac", "submit_db_access_request", "medium", clientIP(r), map[string]any{
		"requestNo":      created.RequestNo,
		"requestedScope": created.RequestedScope,
		"accessMode":     created.AccessMode,
	})
	s.pushAccessRequestEvents(created, "created")
	s.notifyAccessRequestAsync(created)
	writeJSON(w, http.StatusCreated, map[string]any{"request": created})
}

func (s *Server) handleCancelAccessRequest(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	reqID := r.PathValue("requestId")
	existing, err := s.store.GetDBAccessRequestByID(r.Context(), reqID)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "权限申请记录不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	if existing.ApplicantID != p.User.ID && !canReviewAccessRequests(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅申请人本人可撤回待审批的申请")
		return
	}
	updated, err := s.store.UpdateDBAccessRequestDecision(r.Context(), reqID, "cancelled", p.User.ID, firstString(p.User.DisplayName, p.User.Username), "申请人主动撤回", nil)
	if errors.Is(err, db.ErrConflict) {
		writeError(w, http.StatusConflict, "invalid_state", "当前申请状态不允许撤回")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "update_failed", err.Error())
		return
	}
	s.pushAccessRequestEvents(updated, "cancelled")
	writeJSON(w, http.StatusOK, map[string]any{"request": updated})
}

func (s *Server) handleReviewAccessRequest(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	if !canReviewAccessRequests(actor) {
		writeError(w, http.StatusForbidden, "forbidden", "缺少审批并分配库权限的管理权限")
		return
	}
	reqID := r.PathValue("requestId")
	existing, err := s.store.GetDBAccessRequestByID(r.Context(), reqID)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "权限申请记录不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}

	var body struct {
		Decision string             `json:"decision"` // approve | reject
		Remark   string             `json:"remark"`
		Grants   []grantAssignInput `json:"grants"`
	}
	if err := decodeJSON(r, &body); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	decision := strings.ToLower(strings.TrimSpace(body.Decision))
	if decision != "approve" && decision != "reject" {
		writeError(w, http.StatusBadRequest, "invalid_decision", "审批决策仅支持 approve 或 reject")
		return
	}

	reviewerName := firstString(actor.User.DisplayName, actor.User.Username)
	if decision == "reject" {
		updated, err := s.store.UpdateDBAccessRequestDecision(r.Context(), reqID, "rejected", actor.User.ID, reviewerName, strings.TrimSpace(body.Remark), nil)
		if errors.Is(err, db.ErrConflict) {
			writeError(w, http.StatusConflict, "already_decided", "该权限申请已完成处理")
			return
		}
		if err != nil {
			writeError(w, http.StatusInternalServerError, "update_failed", err.Error())
			return
		}
		_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "rbac", "reject_db_access_request", "medium", clientIP(r), map[string]any{
			"requestId": reqID,
			"requestNo": existing.RequestNo,
		})
		s.pushAccessRequestEvents(updated, "rejected")
		s.createAndPushNotification(r.Context(), db.UserNotification{
			UserID:   existing.ApplicantID,
			Category: "access_request",
			Severity: "error",
			Title:    fmt.Sprintf("库权限申请被驳回：%s", existing.RequestNo),
			Body:     firstString(strings.TrimSpace(body.Remark), fmt.Sprintf("您的权限申请（%s）未获批准", existing.RequestedScope)),
			RefKind:  "access_request",
			RefID:    existing.ID,
		})
		writeJSON(w, http.StatusOK, map[string]any{"request": updated, "grants": []db.UserAssetGrant{}})
		return
	}

	if len(body.Grants) == 0 {
		writeError(w, http.StatusBadRequest, "missing_grants", "批准申请时至少需要分配一条资产 / 数据库 / Schema 权限")
		return
	}

	type resolvedGrant struct {
		asset db.Asset
		mode  string
		hours int
		input grantAssignInput
	}
	resolved := make([]resolvedGrant, 0, len(body.Grants))
	for _, gi := range body.Grants {
		if strings.TrimSpace(gi.AssetID) == "" {
			writeError(w, http.StatusBadRequest, "missing_asset_id", "分配项缺少目标资产")
			return
		}
		asset, err := s.store.GetAssetByID(r.Context(), gi.AssetID)
		if errors.Is(err, db.ErrNotFound) {
			writeError(w, http.StatusNotFound, "asset_not_found", "指定的数据源或主机资产不存在")
			return
		}
		if err != nil {
			writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
			return
		}
		mode := strings.TrimSpace(gi.AccessMode)
		if mode == "" {
			mode = existing.AccessMode
		}
		if strings.EqualFold(mode, "ddl") && !strings.EqualFold(asset.EnvTier, "dev") {
			writeError(w, http.StatusBadRequest, "ddl_grant_dev_only", fmt.Sprintf("结构变更 (DDL) 权限仅允许授予开发环境 (dev) 资产，当前资产「%s」属于 %s 环境", asset.AssetName, asset.EnvTier))
			return
		}
		hours := gi.ExpireHours
		if hours == 0 {
			hours = existing.ExpireHours
		}
		resolved = append(resolved, resolvedGrant{asset: asset, mode: mode, hours: hours, input: gi})
	}

	createdGrants := make([]db.UserAssetGrant, 0, len(resolved))
	for _, item := range resolved {
		var expireMs int64
		if item.hours > 0 {
			expireMs = time.Now().Add(time.Duration(item.hours) * time.Hour).UnixMilli()
		}
		g, err := s.store.CreateUserAssetGrant(r.Context(), db.UserAssetGrant{
			UserID:       existing.ApplicantID,
			AssetID:      item.asset.ID,
			AssetName:    item.asset.AssetName,
			DriverKey:    item.asset.DriverKey,
			EnvTier:      item.asset.EnvTier,
			DatabaseName: item.input.DatabaseName,
			SchemaName:   item.input.SchemaName,
			AccessMode:   item.mode,
			ExpireMs:     expireMs,
			GrantedBy:    actor.User.ID,
			Remark:       firstString(strings.TrimSpace(item.input.Remark), "审批单 "+existing.RequestNo),
		})
		if err != nil {
			writeError(w, http.StatusInternalServerError, "grant_failed", err.Error())
			return
		}
		createdGrants = append(createdGrants, g)
	}

	grantedRaw, _ := json.Marshal(createdGrants)
	updated, err := s.store.UpdateDBAccessRequestDecision(r.Context(), reqID, "approved", actor.User.ID, reviewerName, strings.TrimSpace(body.Remark), grantedRaw)
	if errors.Is(err, db.ErrConflict) {
		writeError(w, http.StatusConflict, "already_decided", "该权限申请已完成处理")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "update_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, "", "", "rbac", "approve_db_access_request", "high", clientIP(r), map[string]any{
		"requestId":   reqID,
		"requestNo":   existing.RequestNo,
		"applicantId": existing.ApplicantID,
		"grantCount":  len(createdGrants),
	})
	if s.events != nil {
		s.events.PublishToUser(existing.ApplicantID, "grants.updated", map[string]any{"requestNo": existing.RequestNo})
	}
	s.pushAccessRequestEvents(updated, "approved")
	s.createAndPushNotification(r.Context(), db.UserNotification{
		UserID:   existing.ApplicantID,
		Category: "access_request",
		Severity: "success",
		Title:    fmt.Sprintf("库权限申请已通过：%s", existing.RequestNo),
		Body:     fmt.Sprintf("管理员已为您分配 %d 项数据库/Schema 访问授权，刷新后即可使用。", len(createdGrants)),
		RefKind:  "access_request",
		RefID:    existing.ID,
	})
	writeJSON(w, http.StatusOK, map[string]any{
		"request": updated,
		"grants":  createdGrants,
	})
}
