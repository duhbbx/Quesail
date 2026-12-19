package httpapi

import (
	"context"
	"net"
	"net/http"
	"strings"
	"sync"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

func mcpIPAllowed(clientIPStr string, cidrs []string) bool {
	if len(cidrs) == 0 {
		return true
	}
	host := strings.TrimSpace(clientIPStr)
	if h, _, err := net.SplitHostPort(host); err == nil {
		host = h
	}
	parsed := net.ParseIP(host)
	if parsed == nil {
		return false
	}
	if v4 := parsed.To4(); v4 != nil {
		parsed = v4
	}
	for _, entry := range cidrs {
		e := strings.TrimSpace(entry)
		if e == "" {
			continue
		}
		if strings.Contains(e, "/") {
			if _, ipNet, err := net.ParseCIDR(e); err == nil && ipNet.Contains(parsed) {
				return true
			}
		} else {
			if ip := net.ParseIP(e); ip != nil {
				if v4 := ip.To4(); v4 != nil {
					ip = v4
				}
				if ip.Equal(parsed) {
					return true
				}
			}
		}
	}
	return false
}

var mcpTokenRateLimiter = struct {
	sync.Mutex
	buckets map[string][]int64
}{buckets: map[string][]int64{}}

func allowMCPTokenRPM(tokenID string, rpm int) bool {
	if rpm <= 0 {
		return true
	}
	now := time.Now().UnixMilli()
	cutoff := now - 60*1000
	mcpTokenRateLimiter.Lock()
	defer mcpTokenRateLimiter.Unlock()
	cur := mcpTokenRateLimiter.buckets[tokenID]
	kept := cur[:0]
	for _, ts := range cur {
		if ts >= cutoff {
			kept = append(kept, ts)
		}
	}
	if len(kept) >= rpm {
		mcpTokenRateLimiter.buckets[tokenID] = kept
		return false
	}
	kept = append(kept, now)
	mcpTokenRateLimiter.buckets[tokenID] = kept
	return true
}

func (s *Server) notifyMCPAlert(pol MCPPolicyConfig, title, body string) {
	chID := strings.TrimSpace(pol.AlertChannelID)
	if chID == "" || s.store == nil {
		return
	}
	go func() {
		ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
		defer cancel()
		ch, err := s.store.GetNotificationChannel(ctx, chID)
		if err != nil || !ch.Enabled {
			return
		}
		_ = dispatchNotification(ctx, ch, title, body)
	}()
}

func formatMCPTokenWithGuard(t db.MCPToken, g db.MCPTokenGuard) map[string]any {
	cidrs := g.AllowedCIDRs
	if cidrs == nil {
		cidrs = []string{}
	}
	return map[string]any{
		"id":              t.ID,
		"name":            t.Name,
		"userId":          t.UserID,
		"username":        t.Username,
		"tokenPrefix":     t.TokenPrefix,
		"maxPermission":   t.MaxPermission,
		"allowedAssetIds": t.AllowedAssetIDs,
		"expireMs":        t.ExpireMs,
		"lastUsedMs":      t.LastUsedMs,
		"revoked":         t.Revoked,
		"createdBy":       t.CreatedBy,
		"createdMs":       t.CreatedMs,
		"allowedCidrs":    cidrs,
		"rateLimitRpm":    g.RateLimitRPM,
	}
}

func (s *Server) handleRotateMCPToken(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !canManageMCP(p) {
		writeError(w, http.StatusForbidden, "forbidden", "仅管理员可轮换 MCP 访问令牌")
		return
	}
	s.rotateMCPTokenInternal(w, r, p, false)
}

func (s *Server) handleRotateMyMCPToken(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	s.rotateMCPTokenInternal(w, r, p, true)
}

func (s *Server) rotateMCPTokenInternal(w http.ResponseWriter, r *http.Request, p *rbac.Principal, selfOnly bool) {
	id := strings.TrimSpace(r.PathValue("tokenId"))
	all, err := s.store.ListMCPTokens(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	var target *db.MCPToken
	for i := range all {
		if all[i].ID == id {
			cp := all[i]
			target = &cp
			break
		}
	}
	if target == nil {
		writeError(w, http.StatusNotFound, "not_found", "未找到指定 MCP 令牌")
		return
	}
	if selfOnly && target.UserID != p.User.ID && !canManageMCP(p) {
		writeError(w, http.StatusForbidden, "forbidden", "无权轮换其他用户的 MCP 令牌")
		return
	}
	if target.Revoked {
		writeError(w, http.StatusConflict, "token_revoked", "已吊销的令牌不可轮换，请重新签发")
		return
	}
	plain, prefix, hash, err := generateMCPToken()
	if err != nil {
		writeError(w, http.StatusInternalServerError, "token_gen_failed", err.Error())
		return
	}
	if err := s.store.UpdateMCPTokenSecret(r.Context(), target.ID, prefix, hash); err != nil {
		writeError(w, http.StatusInternalServerError, "rotate_failed", err.Error())
		return
	}
	target.TokenPrefix = prefix
	guard, _ := s.store.GetMCPTokenGuard(r.Context(), target.ID)
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "settings", "rotate_mcp_token", "medium", clientIP(r), map[string]any{"tokenId": target.ID})
	writeJSON(w, http.StatusOK, map[string]any{
		"item":     formatMCPTokenWithGuard(*target, guard),
		"token":    plain,
		"snippets": buildMCPClientSnippets(r, plain),
	})
}
