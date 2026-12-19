package httpapi

import (
	"context"
	"encoding/json"
	"errors"
	"net/http"
	"strings"
	"time"
	"unicode/utf8"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

func estimateTokens(text string) int {
	if text == "" {
		return 0
	}
	n := utf8.RuneCountInString(text)
	tok := (n + 2) / 3
	if tok < 1 {
		tok = 1
	}
	return tok
}

func (s *Server) recordAIChatAudit(
	ctx context.Context,
	p *rbac.Principal,
	prep preparedAIChat,
	modelID string,
	modelName string,
	status string,
	fallbackFrom string,
	replyText string,
) {
	if s.store == nil || p == nil {
		return
	}
	promptEst := estimateTokens(prep.sysPrompt)
	for _, m := range prep.messages {
		promptEst += estimateTokens(m["content"])
	}
	var assetID, assetName string
	if prep.asset != nil {
		assetID = prep.asset.ID
		assetName = prep.asset.AssetName
	}
	elapsed := time.Since(prep.startedAt).Milliseconds()
	if elapsed < 0 {
		elapsed = 0
	}
	_, _ = s.store.CreateAIChatAudit(ctx, db.AIChatAudit{
		UserID:          p.User.ID,
		Username:        p.User.Username,
		ModelID:         modelID,
		ModelName:       modelName,
		AssetID:         assetID,
		AssetName:       assetName,
		Mode:            firstString(prep.req.Mode, "chat"),
		Status:          status,
		FallbackFrom:    fallbackFrom,
		RedactedCount:   prep.ctxMeta.RedactedCount,
		EstPromptTokens: promptEst,
		EstOutputTokens: estimateTokens(replyText),
		ElapsedMs:       elapsed,
	})
}

func (s *Server) handleListAISessions(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	items, err := s.store.ListAIChatSessions(r.Context(), p.User.ID, r.URL.Query().Get("assetId"), r.URL.Query().Get("q"), 50)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleUpsertAISession(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		ID           string          `json:"id"`
		Title        string          `json:"title"`
		AssetID      string          `json:"assetId"`
		AssetName    string          `json:"assetName"`
		DatabaseName string          `json:"database"`
		SchemaName   string          `json:"schema"`
		ModelID      string          `json:"modelId"`
		Messages     json.RawMessage `json:"messages"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if len(req.Messages) > 256*1024 {
		writeError(w, http.StatusBadRequest, "payload_too_large", "单个会话历史不能超过 256 KB")
		return
	}
	if strings.TrimSpace(req.ID) != "" {
		if existing, err := s.store.GetAIChatSession(r.Context(), strings.TrimSpace(req.ID)); err == nil && existing.UserID != p.User.ID {
			writeError(w, http.StatusForbidden, "forbidden", "无权修改其他用户的 AI 会话")
			return
		} else if err != nil && !errors.Is(err, db.ErrNotFound) {
			writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
			return
		}
	}
	title := strings.TrimSpace(req.Title)
	if title == "" {
		var msgs []struct {
			Role string `json:"role"`
			Text string `json:"text"`
		}
		if json.Unmarshal(req.Messages, &msgs) == nil {
			for _, m := range msgs {
				if m.Role == "user" && strings.TrimSpace(m.Text) != "" {
					title = truncateStr(strings.TrimSpace(m.Text), 48)
					break
				}
			}
		}
	}
	saved, err := s.store.UpsertAIChatSession(r.Context(), db.AIChatSession{
		ID:           strings.TrimSpace(req.ID),
		UserID:       p.User.ID,
		Username:     p.User.Username,
		Title:        firstString(title, "新对话"),
		AssetID:      strings.TrimSpace(req.AssetID),
		AssetName:    strings.TrimSpace(req.AssetName),
		DatabaseName: strings.TrimSpace(req.DatabaseName),
		SchemaName:   strings.TrimSpace(req.SchemaName),
		ModelID:      strings.TrimSpace(req.ModelID),
		MessagesJSON: req.Messages,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"session": saved})
}

func (s *Server) handleDeleteAISession(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	id := strings.TrimSpace(r.PathValue("sessionId"))
	existing, err := s.store.GetAIChatSession(r.Context(), id)
	if errors.Is(err, db.ErrNotFound) {
		writeError(w, http.StatusNotFound, "not_found", "会话不存在")
		return
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	if existing.UserID != p.User.ID {
		writeError(w, http.StatusForbidden, "forbidden", "无权删除其他用户的 AI 会话")
		return
	}
	if err := s.store.DeleteAIChatSession(r.Context(), id, p.User.ID); err != nil {
		writeError(w, http.StatusInternalServerError, "delete_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

func (s *Server) handleAdminListAIAudit(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canConfigureAI(p) && !p.HasCapability("audit:read") {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员或审计员可查看 AI 调用审计")
		return
	}
	items, err := s.store.ListAIChatAudits(r.Context(), 200)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleAdminAIStats(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canConfigureAI(p) && !p.HasCapability("audit:read") {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员或审计员可查看 AI 调用统计")
		return
	}
	items, err := s.store.ListAIChatAudits(r.Context(), 500)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	type agg struct {
		Name   string `json:"name"`
		Calls  int    `json:"calls"`
		Tokens int    `json:"tokens"`
	}
	modelMap := map[string]*agg{}
	userMap := map[string]*agg{}
	var successCalls, fallbackCalls, builtinCalls, totalPrompt, totalOutput, totalRedacted int
	var elapsedSum int64
	for _, it := range items {
		switch it.Status {
		case "ok":
			successCalls++
		case "fallback":
			fallbackCalls++
		case "builtin":
			builtinCalls++
		}
		totalPrompt += it.EstPromptTokens
		totalOutput += it.EstOutputTokens
		totalRedacted += it.RedactedCount
		elapsedSum += it.ElapsedMs
		mk := firstString(it.ModelName, firstString(it.ModelID, "quesail-builtin-copilot"))
		if _, ok := modelMap[mk]; !ok {
			modelMap[mk] = &agg{Name: mk}
		}
		modelMap[mk].Calls++
		modelMap[mk].Tokens += it.EstPromptTokens + it.EstOutputTokens
		uk := firstString(it.Username, it.UserID)
		if _, ok := userMap[uk]; !ok {
			userMap[uk] = &agg{Name: uk}
		}
		userMap[uk].Calls++
		userMap[uk].Tokens += it.EstPromptTokens + it.EstOutputTokens
	}
	byModel := make([]agg, 0, len(modelMap))
	for _, v := range modelMap {
		byModel = append(byModel, *v)
	}
	byUser := make([]agg, 0, len(userMap))
	for _, v := range userMap {
		byUser = append(byUser, *v)
	}
	var avgElapsed int64
	if len(items) > 0 {
		avgElapsed = elapsedSum / int64(len(items))
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"totalCalls":        len(items),
		"successCalls":      successCalls,
		"fallbackCalls":     fallbackCalls,
		"builtinCalls":      builtinCalls,
		"totalPromptTokens": totalPrompt,
		"totalOutputTokens": totalOutput,
		"totalRedacted":     totalRedacted,
		"avgElapsedMs":      avgElapsed,
		"byModel":           byModel,
		"byUser":            byUser,
	})
}
