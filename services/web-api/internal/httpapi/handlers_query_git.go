package httpapi

import (
	"bytes"
	"context"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"path"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

const queryGitConfigSettingKey = "query_library_git_config_v1"

type queryGitConfig struct {
	Enabled    bool   `json:"enabled"`
	Provider   string `json:"provider"` // github | gitlab
	Repo       string `json:"repo"`     // owner/repo
	Branch     string `json:"branch"`
	PathPrefix string `json:"pathPrefix"`
	APIBaseURL string `json:"apiBaseUrl,omitempty"`
	TokenEnc   string `json:"tokenEnc,omitempty"`
	UpdatedMs  int64  `json:"updatedMs"`
}

func (s *Server) registerQueryGitRoutes(mux *http.ServeMux) {
	mux.HandleFunc("GET /api/v1/query-library/git-config", s.rbac.Middleware("query:read", s.handleGetQueryGitConfig))
	mux.HandleFunc("PUT /api/v1/query-library/git-config", s.rbac.Middleware("settings:manage", s.handlePutQueryGitConfig))
	mux.HandleFunc("POST /api/v1/query-library/git-sync", s.rbac.Middleware("query:read", s.handleQueryGitSync))
}

func (s *Server) loadQueryGitConfig(ctx context.Context) queryGitConfig {
	raw, err := s.store.GetSetting(ctx, queryGitConfigSettingKey)
	if err != nil || strings.TrimSpace(raw) == "" {
		return queryGitConfig{Provider: "github", Branch: "main", PathPrefix: "queries"}
	}
	var cfg queryGitConfig
	if err := json.Unmarshal([]byte(raw), &cfg); err != nil {
		return queryGitConfig{Provider: "github", Branch: "main", PathPrefix: "queries"}
	}
	if cfg.Provider == "" {
		cfg.Provider = "github"
	}
	if cfg.Branch == "" {
		cfg.Branch = "main"
	}
	return cfg
}

func (s *Server) handleGetQueryGitConfig(w http.ResponseWriter, r *http.Request) {
	cfg := s.loadQueryGitConfig(r.Context())
	p, _ := rbac.FromContext(r.Context())
	writeJSON(w, http.StatusOK, map[string]any{
		"enabled":    cfg.Enabled,
		"provider":   cfg.Provider,
		"repo":       cfg.Repo,
		"branch":     cfg.Branch,
		"pathPrefix": cfg.PathPrefix,
		"apiBaseUrl": cfg.APIBaseURL,
		"hasToken":   len(cfg.TokenEnc) > 0,
		"canEdit":    p != nil && (p.IsSuperAdmin || p.HasCapability("settings:manage")),
		"updatedMs":  cfg.UpdatedMs,
	})
}

func (s *Server) handlePutQueryGitConfig(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Enabled    bool   `json:"enabled"`
		Provider   string `json:"provider"`
		Repo       string `json:"repo"`
		Branch     string `json:"branch"`
		PathPrefix string `json:"pathPrefix"`
		APIBaseURL string `json:"apiBaseUrl"`
		Token      string `json:"token"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	prev := s.loadQueryGitConfig(r.Context())
	cfg := queryGitConfig{
		Enabled:    req.Enabled,
		Provider:   firstString(strings.ToLower(strings.TrimSpace(req.Provider)), "github"),
		Repo:       strings.Trim(strings.TrimSpace(req.Repo), "/"),
		Branch:     firstString(strings.TrimSpace(req.Branch), "main"),
		PathPrefix: strings.Trim(strings.TrimSpace(req.PathPrefix), "/"),
		APIBaseURL: strings.TrimRight(strings.TrimSpace(req.APIBaseURL), "/"),
		TokenEnc:   prev.TokenEnc,
		UpdatedMs:  time.Now().UnixMilli(),
	}
	if cfg.Provider != "github" && cfg.Provider != "gitlab" {
		writeError(w, http.StatusBadRequest, "bad_request", "provider 仅支持 github 或 gitlab")
		return
	}
	if tok := strings.TrimSpace(req.Token); tok != "" && s.vault != nil {
		enc, err := s.vault.Encrypt([]byte(tok))
		if err != nil {
			writeError(w, http.StatusInternalServerError, "encrypt_failed", err.Error())
			return
		}
		cfg.TokenEnc = enc
	}
	raw, _ := json.Marshal(cfg)
	if err := s.store.SetSetting(r.Context(), queryGitConfigSettingKey, string(raw)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"enabled":    cfg.Enabled,
		"provider":   cfg.Provider,
		"repo":       cfg.Repo,
		"branch":     cfg.Branch,
		"pathPrefix": cfg.PathPrefix,
		"apiBaseUrl": cfg.APIBaseURL,
		"hasToken":   len(cfg.TokenEnc) > 0,
		"updatedMs":  cfg.UpdatedMs,
	})
}

func slugSQLFileName(title string) string {
	var b strings.Builder
	for _, r := range strings.ToLower(strings.TrimSpace(title)) {
		if (r >= 'a' && r <= 'z') || (r >= '0' && r <= '9') || r == '_' || r == '-' {
			b.WriteRune(r)
		} else if r == ' ' || r == '/' || r == '.' {
			b.WriteByte('_')
		}
	}
	name := strings.Trim(b.String(), "_-")
	if name == "" {
		name = "query"
	}
	if !strings.HasSuffix(name, ".sql") {
		name += ".sql"
	}
	return name
}

func (s *Server) gitAPIBase(cfg queryGitConfig) string {
	if cfg.APIBaseURL != "" {
		return cfg.APIBaseURL
	}
	if cfg.Provider == "gitlab" {
		return "https://gitlab.com/api/v4"
	}
	return "https://api.github.com"
}

func (s *Server) handleQueryGitSync(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		Action        string   `json:"action"` // diff | pull | push
		Branch        string   `json:"branch"`
		CommitMessage string   `json:"commitMessage"`
		QueryIDs      []string `json:"queryIds"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	cfg := s.loadQueryGitConfig(r.Context())
	if !cfg.Enabled || cfg.Repo == "" {
		writeError(w, http.StatusBadRequest, "git_not_configured", "尚未配置或启用 Git 查询库同步")
		return
	}
	token := ""
	if len(cfg.TokenEnc) > 0 && s.vault != nil {
		if dec, err := s.vault.Decrypt(cfg.TokenEnc); err == nil {
			token = string(dec)
		}
	}
	branch := firstString(strings.TrimSpace(req.Branch), cfg.Branch)
	action := firstString(strings.ToLower(strings.TrimSpace(req.Action)), "diff")
	username := ""
	if p != nil {
		username = p.User.Username
	}

	httpClient := &http.Client{Timeout: 15 * time.Second}
	doGitReq := func(method, targetURL string, body []byte) (int, []byte, error) {
		var rd io.Reader
		if len(body) > 0 {
			rd = bytes.NewReader(body)
		}
		hReq, err := http.NewRequestWithContext(r.Context(), method, targetURL, rd)
		if err != nil {
			return 0, nil, err
		}
		if len(body) > 0 {
			hReq.Header.Set("Content-Type", "application/json")
		}
		if cfg.Provider == "gitlab" {
			if token != "" {
				hReq.Header.Set("PRIVATE-TOKEN", token)
			}
		} else {
			hReq.Header.Set("Accept", "application/vnd.github+json")
			if token != "" {
				hReq.Header.Set("Authorization", "Bearer "+token)
			}
		}
		resp, err := httpClient.Do(hReq)
		if err != nil {
			return 0, nil, err
		}
		defer resp.Body.Close()
		raw, _ := io.ReadAll(io.LimitReader(resp.Body, 4*1024*1024))
		return resp.StatusCode, raw, nil
	}

	base := s.gitAPIBase(cfg)
	listURL := fmt.Sprintf("%s/repos/%s/contents/%s?ref=%s", base, cfg.Repo, cfg.PathPrefix, url.QueryEscape(branch))
	if cfg.Provider == "gitlab" {
		listURL = fmt.Sprintf("%s/projects/%s/repository/tree?path=%s&ref=%s", base, url.PathEscape(cfg.Repo), url.QueryEscape(cfg.PathPrefix), url.QueryEscape(branch))
	}

	localQueries, _ := s.store.ListSavedQueries(r.Context(), username)
	localByFile := map[string]db.SavedQuery{}
	for _, q := range localQueries {
		localByFile[slugSQLFileName(q.Title)] = q
	}

	status, rawList, err := doGitReq(http.MethodGet, listURL, nil)
	if err != nil {
		writeError(w, http.StatusBadGateway, "git_unreachable", err.Error())
		return
	}
	if status >= 400 {
		writeError(w, http.StatusBadGateway, "git_api_error", fmt.Sprintf("Git API HTTP %d: %s", status, string(rawList)))
		return
	}

	type remoteFile struct {
		Name string `json:"name"`
		Path string `json:"path"`
		SHA  string `json:"sha"`
	}
	var remoteFiles []remoteFile
	if err := json.Unmarshal(rawList, &remoteFiles); err != nil {
		writeError(w, http.StatusBadGateway, "git_parse_error", "无法解析远端目录响应")
		return
	}
	remoteSQL := map[string]remoteFile{}
	for _, rf := range remoteFiles {
		if strings.HasSuffix(strings.ToLower(rf.Name), ".sql") {
			remoteSQL[rf.Name] = rf
		}
	}

	fetchRemoteSQL := func(rf remoteFile) (string, string, error) {
		fileURL := fmt.Sprintf("%s/repos/%s/contents/%s?ref=%s", base, cfg.Repo, rf.Path, url.QueryEscape(branch))
		st, raw, err := doGitReq(http.MethodGet, fileURL, nil)
		if err != nil {
			return "", "", err
		}
		if st >= 400 {
			return "", "", fmt.Errorf("HTTP %d", st)
		}
		var obj struct {
			Content  string `json:"content"`
			Encoding string `json:"encoding"`
			SHA      string `json:"sha"`
		}
		if err := json.Unmarshal(raw, &obj); err != nil {
			return string(raw), rf.SHA, nil
		}
		if strings.EqualFold(obj.Encoding, "base64") {
			clean := strings.ReplaceAll(obj.Content, "\n", "")
			dec, err := base64.StdEncoding.DecodeString(clean)
			if err == nil {
				return string(dec), firstString(obj.SHA, rf.SHA), nil
			}
		}
		return obj.Content, firstString(obj.SHA, rf.SHA), nil
	}

	type diffItem struct {
		FileName  string `json:"fileName"`
		Status    string `json:"status"` // added | modified | deleted | unchanged
		LocalSQL  string `json:"localSql,omitempty"`
		RemoteSQL string `json:"remoteSql,omitempty"`
	}

	if action == "push" {
		idFilter := map[string]bool{}
		for _, id := range req.QueryIDs {
			idFilter[id] = true
		}
		pushed := []string{}
		commitMsg := firstString(strings.TrimSpace(req.CommitMessage), "chore(queries): sync from Quesail web library")
		for fname, lq := range localByFile {
			if len(idFilter) > 0 && !idFilter[lq.ID] {
				continue
			}
			relPath := fname
			if cfg.PathPrefix != "" {
				relPath = path.Join(cfg.PathPrefix, fname)
			}
			payload := map[string]any{
				"message": commitMsg,
				"content": base64.StdEncoding.EncodeToString([]byte(lq.SQLText)),
				"branch":  branch,
			}
			if rf, exists := remoteSQL[fname]; exists && rf.SHA != "" {
				payload["sha"] = rf.SHA
			}
			rawBody, _ := json.Marshal(payload)
			putURL := fmt.Sprintf("%s/repos/%s/contents/%s", base, cfg.Repo, relPath)
			st, respRaw, err := doGitReq(http.MethodPut, putURL, rawBody)
			if err != nil || st >= 400 {
				writeError(w, http.StatusBadGateway, "git_push_failed", fmt.Sprintf("推送 %s 失败 (HTTP %d): %s", fname, st, string(respRaw)))
				return
			}
			pushed = append(pushed, relPath)
		}
		writeJSON(w, http.StatusOK, map[string]any{"action": "push", "branch": branch, "pushed": pushed})
		return
	}

	diffs := make([]diffItem, 0, len(remoteSQL)+len(localByFile))
	pulled := []string{}
	for fname, rf := range remoteSQL {
		remText, _, err := fetchRemoteSQL(rf)
		if err != nil {
			continue
		}
		lq, exists := localByFile[fname]
		if !exists {
			diffs = append(diffs, diffItem{FileName: fname, Status: "added", RemoteSQL: remText})
			if action == "pull" {
				title := strings.TrimSuffix(fname, path.Ext(fname))
				_, _ = s.store.UpsertSavedQuery(r.Context(), db.SavedQuery{
					Title: title, SQLText: remText, Visibility: "team", CreatedBy: firstString(username, "git-sync"),
				})
				pulled = append(pulled, fname)
			}
		} else if strings.TrimSpace(lq.SQLText) != strings.TrimSpace(remText) {
			diffs = append(diffs, diffItem{FileName: fname, Status: "modified", LocalSQL: lq.SQLText, RemoteSQL: remText})
			if action == "pull" {
				lq.SQLText = remText
				_, _ = s.store.UpsertSavedQuery(r.Context(), lq)
				pulled = append(pulled, fname)
			}
		} else {
			diffs = append(diffs, diffItem{FileName: fname, Status: "unchanged"})
		}
	}
	for fname, lq := range localByFile {
		if _, exists := remoteSQL[fname]; !exists {
			diffs = append(diffs, diffItem{FileName: fname, Status: "deleted", LocalSQL: lq.SQLText})
		}
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"action": action,
		"branch": branch,
		"diffs":  diffs,
		"pulled": pulled,
	})
}
