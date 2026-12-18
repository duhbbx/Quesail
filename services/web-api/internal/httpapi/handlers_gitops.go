package httpapi

import (
	"bytes"
	"context"
	"crypto/hmac"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"path/filepath"
	"strconv"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/ticket"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

type gitOpsFileChange struct {
	Path string `json:"path"`
	SQL  string `json:"sql"`
}

type gitOpsPipelineInput struct {
	EventType        string
	Branch           string
	CommitSHA        string
	PRNumber         string
	ActorName        string
	CommentURL       string
	Files            []gitOpsFileChange
	ForceCreateTkt   bool
	RequestedByAdmin *db.User
}

func maskGitOpsRepo(repo db.GitOpsRepo, assetNames map[string]string) db.GitOpsRepo {
	repo.WebhookSecretSet = strings.TrimSpace(repo.WebhookSecret) != ""
	repo.CommentTokenSet = strings.TrimSpace(repo.CommentAPIToken) != ""
	repo.WebhookSecret = ""
	repo.CommentAPIToken = ""
	if name, ok := assetNames[repo.AssetID]; ok {
		repo.AssetName = name
	}
	return repo
}

func (s *Server) handleListGitOpsRepos(w http.ResponseWriter, r *http.Request) {
	items, err := s.store.ListGitOpsRepos(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "list_gitops_repos_failed", err.Error())
		return
	}
	assets, _ := s.store.ListAssets(r.Context(), nil, "")
	assetNames := make(map[string]string, len(assets))
	for _, a := range assets {
		assetNames[a.ID] = a.AssetName
	}
	masked := make([]db.GitOpsRepo, 0, len(items))
	for _, it := range items {
		masked = append(masked, maskGitOpsRepo(it, assetNames))
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": masked})
}

func (s *Server) handleSaveGitOpsRepo(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req db.GitOpsRepo
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	req.RepoName = strings.TrimSpace(req.RepoName)
	req.AssetID = strings.TrimSpace(req.AssetID)
	if req.RepoName == "" || req.AssetID == "" {
		writeError(w, http.StatusBadRequest, "missing_fields", "仓库名称与绑定目标数据源不能为空")
		return
	}
	asset, err := s.store.GetAssetByID(r.Context(), req.AssetID)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_asset", "绑定目标数据源不存在")
		return
	}
	if req.ID != "" {
		if prev, pErr := s.store.GetGitOpsRepoByID(r.Context(), req.ID); pErr == nil {
			if strings.TrimSpace(req.WebhookSecret) == "" {
				req.WebhookSecret = prev.WebhookSecret
			}
			if strings.TrimSpace(req.CommentAPIToken) == "" {
				req.CommentAPIToken = prev.CommentAPIToken
			}
		}
	}
	saved, err := s.store.SaveGitOpsRepo(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_gitops_repo_failed", err.Error())
		return
	}
	if s.audit != nil {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, saved.AssetID, asset.EnvTier, "gitops", "save_gitops_repo", "medium", clientIP(r), map[string]any{
			"repoId":           saved.ID,
			"repoName":         saved.RepoName,
			"provider":         saved.Provider,
			"targetBranch":     saved.TargetBranch,
			"autoCreateTicket": saved.AutoCreateTicket,
		})
	}
	masked := maskGitOpsRepo(saved, map[string]string{asset.ID: asset.AssetName})
	writeJSON(w, http.StatusOK, map[string]any{"item": masked})
}

func (s *Server) handleDeleteGitOpsRepo(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	repoID := strings.TrimSpace(r.PathValue("repoId"))
	if err := s.store.DeleteGitOpsRepo(r.Context(), repoID); err != nil {
		writeError(w, http.StatusNotFound, "not_found", err.Error())
		return
	}
	if s.audit != nil {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "gitops", "delete_gitops_repo", "medium", clientIP(r), map[string]any{
			"repoId": repoID,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

func (s *Server) handleListGitOpsRuns(w http.ResponseWriter, r *http.Request) {
	repoID := strings.TrimSpace(r.URL.Query().Get("repoId"))
	limit, _ := strconv.Atoi(strings.TrimSpace(r.URL.Query().Get("limit")))
	items, err := s.store.ListGitOpsRuns(r.Context(), repoID, limit)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "list_gitops_runs_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleSimulateGitOpsRepo(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	repoID := strings.TrimSpace(r.PathValue("repoId"))
	repo, err := s.store.GetGitOpsRepoByID(r.Context(), repoID)
	if err != nil {
		writeError(w, http.StatusNotFound, "not_found", "GitOps 仓库绑定不存在")
		return
	}
	var req struct {
		EventType        string             `json:"eventType"`
		Branch           string             `json:"branch"`
		CommitSHA        string             `json:"commitSha"`
		PRNumber         string             `json:"prNumber"`
		ActorName        string             `json:"actorName"`
		Files            []gitOpsFileChange `json:"files"`
		SQL              string             `json:"sql"`
		FilePath         string             `json:"filePath"`
		AutoCreateTicket bool               `json:"autoCreateTicket"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	files := req.Files
	if len(files) == 0 && strings.TrimSpace(req.SQL) != "" {
		path := firstString(strings.TrimSpace(req.FilePath), "migrations/001_change.sql")
		files = append(files, gitOpsFileChange{Path: path, SQL: req.SQL})
	}
	if len(files) == 0 {
		writeError(w, http.StatusBadRequest, "missing_sql", "请至少提供一条待校验的 SQL 变更文件内容")
		return
	}
	run, err := s.executeGitOpsPipeline(r.Context(), repo, gitOpsPipelineInput{
		EventType:        firstString(strings.TrimSpace(req.EventType), "pull_request"),
		Branch:           firstString(strings.TrimSpace(req.Branch), repo.TargetBranch),
		CommitSHA:        firstString(strings.TrimSpace(req.CommitSHA), "sim-"+db.NewUUIDv7()[:8]),
		PRNumber:         strings.TrimSpace(req.PRNumber),
		ActorName:        firstString(strings.TrimSpace(req.ActorName), p.User.Username),
		Files:            files,
		ForceCreateTkt:   req.AutoCreateTicket,
		RequestedByAdmin: &p.User,
	}, clientIP(r))
	if err != nil {
		writeError(w, http.StatusBadRequest, "gitops_pipeline_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"item": run})
}

func (s *Server) handleGitOpsWebhook(w http.ResponseWriter, r *http.Request) {
	repoID := strings.TrimSpace(r.PathValue("repoId"))
	repo, err := s.store.GetGitOpsRepoByID(r.Context(), repoID)
	if err != nil {
		writeError(w, http.StatusNotFound, "not_found", "GitOps 仓库绑定不存在")
		return
	}
	if !repo.Enabled {
		writeJSON(w, http.StatusOK, map[string]any{"ignored": true, "reason": "repo_disabled"})
		return
	}
	rawBody, err := io.ReadAll(io.LimitReader(r.Body, 4<<20))
	if err != nil {
		writeError(w, http.StatusBadRequest, "read_body_failed", err.Error())
		return
	}
	if strings.TrimSpace(repo.WebhookSecret) != "" {
		if !verifyGitOpsWebhookSignature(r, rawBody, repo.WebhookSecret) {
			writeError(w, http.StatusUnauthorized, "invalid_signature", "GitOps Webhook 签名校验失败")
			return
		}
	}
	input, err := parseGitOpsWebhookPayload(r, repo, rawBody)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_payload", err.Error())
		return
	}
	run, err := s.executeGitOpsPipeline(r.Context(), repo, input, clientIP(r))
	if err != nil {
		writeError(w, http.StatusInternalServerError, "gitops_pipeline_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"item": run})
}

func verifyGitOpsWebhookSignature(r *http.Request, body []byte, secret string) bool {
	if sig := strings.TrimSpace(r.Header.Get("X-Hub-Signature-256")); sig != "" {
		const prefix = "sha256="
		if !strings.HasPrefix(sig, prefix) {
			return false
		}
		got, err := hex.DecodeString(strings.TrimPrefix(sig, prefix))
		if err != nil {
			return false
		}
		mac := hmac.New(sha256.New, []byte(secret))
		mac.Write(body)
		return hmac.Equal(got, mac.Sum(nil))
	}
	if glTok := strings.TrimSpace(r.Header.Get("X-Gitlab-Token")); glTok != "" {
		return subtle.ConstantTimeCompare([]byte(glTok), []byte(secret)) == 1
	}
	return false
}

func parseGitOpsWebhookPayload(r *http.Request, repo db.GitOpsRepo, rawBody []byte) (gitOpsPipelineInput, error) {
	var payload struct {
		Action     string             `json:"action"`
		ObjectKind string             `json:"object_kind"`
		Ref        string             `json:"ref"`
		After      string             `json:"after"`
		EventType  string             `json:"eventType"`
		Branch     string             `json:"branch"`
		CommitSHA  string             `json:"commitSha"`
		PRNumber   string             `json:"prNumber"`
		ActorName  string             `json:"actorName"`
		CommentURL string             `json:"commentUrl"`
		Files      []gitOpsFileChange `json:"files"`
		Sender     struct {
			Login    string `json:"login"`
			Username string `json:"username"`
		} `json:"sender"`
		User struct {
			Username string `json:"username"`
		} `json:"user"`
		Pusher struct {
			Name string `json:"name"`
		} `json:"pusher"`
		PullRequest struct {
			Number      int    `json:"number"`
			Merged      bool   `json:"merged"`
			CommentsURL string `json:"comments_url"`
			Head        struct {
				SHA string `json:"sha"`
			} `json:"head"`
			Base struct {
				Ref string `json:"ref"`
			} `json:"base"`
		} `json:"pull_request"`
		ObjectAttributes struct {
			IID       int    `json:"iid"`
			Action    string `json:"action"`
			State     string `json:"state"`
			Target    string `json:"target_branch"`
			LastCommit struct {
				ID string `json:"id"`
			} `json:"last_commit"`
		} `json:"object_attributes"`
		Commits []struct {
			ID       string             `json:"id"`
			Added    []string           `json:"added"`
			Modified []string           `json:"modified"`
			Files    []gitOpsFileChange `json:"files"`
		} `json:"commits"`
	}
	if err := json.Unmarshal(rawBody, &payload); err != nil {
		return gitOpsPipelineInput{}, err
	}

	out := gitOpsPipelineInput{
		EventType:  strings.TrimSpace(payload.EventType),
		Branch:     strings.TrimSpace(payload.Branch),
		CommitSHA:  strings.TrimSpace(payload.CommitSHA),
		PRNumber:   strings.TrimSpace(payload.PRNumber),
		ActorName:  firstString(strings.TrimSpace(payload.ActorName), firstString(payload.Sender.Login, firstString(payload.User.Username, payload.Pusher.Name))),
		CommentURL: firstString(strings.TrimSpace(payload.CommentURL), strings.TrimSpace(payload.PullRequest.CommentsURL)),
		Files:      payload.Files,
	}

	ghEvent := strings.ToLower(strings.TrimSpace(r.Header.Get("X-GitHub-Event")))
	if payload.PullRequest.Number > 0 || ghEvent == "pull_request" {
		if payload.PullRequest.Merged {
			out.EventType = "merge"
		} else if out.EventType == "" {
			out.EventType = "pull_request"
		}
		if out.Branch == "" {
			out.Branch = payload.PullRequest.Base.Ref
		}
		if out.CommitSHA == "" {
			out.CommitSHA = payload.PullRequest.Head.SHA
		}
		if out.PRNumber == "" && payload.PullRequest.Number > 0 {
			out.PRNumber = "#" + strconv.Itoa(payload.PullRequest.Number)
		}
	} else if payload.ObjectKind == "merge_request" {
		if strings.EqualFold(payload.ObjectAttributes.State, "merged") || strings.EqualFold(payload.ObjectAttributes.Action, "merge") {
			out.EventType = "merge"
		} else if out.EventType == "" {
			out.EventType = "pull_request"
		}
		if out.Branch == "" {
			out.Branch = payload.ObjectAttributes.Target
		}
		if out.CommitSHA == "" {
			out.CommitSHA = payload.ObjectAttributes.LastCommit.ID
		}
		if out.PRNumber == "" && payload.ObjectAttributes.IID > 0 {
			out.PRNumber = "!" + strconv.Itoa(payload.ObjectAttributes.IID)
		}
	} else if payload.Ref != "" || ghEvent == "push" || payload.ObjectKind == "push" {
		branch := strings.TrimPrefix(payload.Ref, "refs/heads/")
		if out.Branch == "" {
			out.Branch = branch
		}
		if out.CommitSHA == "" {
			out.CommitSHA = payload.After
		}
		if out.EventType == "" {
			if strings.EqualFold(branch, repo.TargetBranch) {
				out.EventType = "merge"
			} else {
				out.EventType = "push"
			}
		}
	}
	if out.EventType == "" {
		out.EventType = "pull_request"
	}
	if out.Branch == "" {
		out.Branch = repo.TargetBranch
	}
	for _, c := range payload.Commits {
		if out.CommitSHA == "" {
			out.CommitSHA = c.ID
		}
		out.Files = append(out.Files, c.Files...)
		for _, path := range append(c.Added, c.Modified...) {
			found := false
			for _, f := range out.Files {
				if f.Path == path {
					found = true
					break
				}
			}
			if !found {
				out.Files = append(out.Files, gitOpsFileChange{Path: path})
			}
		}
	}
	return out, nil
}

func matchSQLPathGlob(globPattern, filePath string) bool {
	globPattern = strings.TrimSpace(globPattern)
	if globPattern == "" {
		globPattern = "*.sql"
	}
	filePath = strings.TrimSpace(filePath)
	base := filepath.Base(filePath)
	for _, pat := range strings.Split(globPattern, ",") {
		pat = strings.TrimSpace(pat)
		if pat == "" {
			continue
		}
		if ok, _ := filepath.Match(pat, filePath); ok {
			return true
		}
		if ok, _ := filepath.Match(pat, base); ok {
			return true
		}
		if strings.HasPrefix(pat, "**/*") {
			suffix := strings.TrimPrefix(pat, "**/*")
			if strings.HasSuffix(strings.ToLower(filePath), strings.ToLower(suffix)) {
				return true
			}
		}
	}
	return false
}

func (s *Server) resolveGitOpsSubmitter(ctx context.Context, preferred *db.User, actorName string) (db.User, error) {
	if preferred != nil && preferred.ID != "" {
		return *preferred, nil
	}
	if strings.TrimSpace(actorName) != "" {
		if u, err := s.store.GetUserByUsername(ctx, strings.TrimSpace(actorName)); err == nil && u.IsActive {
			return u, nil
		}
	}
	ids, err := s.store.ListUserIDsByRoleCode(ctx, "super_admin", "")
	if err == nil {
		for _, uid := range ids {
			if u, uErr := s.store.GetUserByID(ctx, uid); uErr == nil && u.IsActive {
				return u, nil
			}
		}
	}
	users, err := s.store.ListUsers(ctx, "", nil, 10, 0)
	if err == nil {
		for _, u := range users {
			if u.IsActive {
				return u, nil
			}
		}
	}
	return db.User{}, fmt.Errorf("未找到可用的激活提交人账号")
}

func (s *Server) executeGitOpsPipeline(ctx context.Context, repo db.GitOpsRepo, input gitOpsPipelineInput, ip string) (db.GitOpsRun, error) {
	asset, err := s.store.GetAssetByID(ctx, repo.AssetID)
	if err != nil {
		return db.GitOpsRun{}, fmt.Errorf("目标资产不存在: %w", err)
	}

	matchedFiles := make([]gitOpsFileChange, 0, len(input.Files))
	var sqlBuilder strings.Builder
	for _, f := range input.Files {
		if !matchSQLPathGlob(repo.SQLPathGlob, f.Path) {
			continue
		}
		matchedFiles = append(matchedFiles, f)
		if strings.TrimSpace(f.SQL) != "" {
			sqlBuilder.WriteString(fmt.Sprintf("-- [GitOps File: %s]\n%s\n\n", f.Path, strings.TrimSpace(f.SQL)))
		}
	}
	combinedSQL := strings.TrimSpace(sqlBuilder.String())

	var envRuleSet json.RawMessage
	if envPol, pErr := s.store.GetEnvPolicy(ctx, asset.EnvTier); pErr == nil {
		var parsed struct {
			SQLRuleSet json.RawMessage `json:"sqlRuleSet"`
		}
		if json.Unmarshal(envPol.PolicyJSON, &parsed) == nil && len(parsed.SQLRuleSet) > 0 {
			envRuleSet = parsed.SQLRuleSet
		}
	}

	policyStatus := "passed"
	var violations []worker.PolicyViolation
	var diffs []ticket.ObjectDiffItem
	summary := fmt.Sprintf("检测到 %d 个匹配 %s 的变更文件", len(matchedFiles), repo.SQLPathGlob)

	if combinedSQL != "" && s.worker != nil {
		polRes, pErr := s.worker.PolicyCheck(ctx, worker.PolicyCheckParams{
			Driver:      asset.DriverKey,
			Environment: asset.EnvTier,
			SQL:         combinedSQL,
			RuleSet:     envRuleSet,
		})
		if pErr != nil {
			policyStatus = "warning"
			summary = "策略预检调用异常: " + pErr.Error()
		} else {
			appendSQLLintToPolicyCheck(&polRes, s.evaluateSQLLint(ctx, combinedSQL, asset.EnvTier))
			violations = polRes.Violations
			if !polRes.Allowed || strings.EqualFold(polRes.EffectiveAction, "block") {
				policyStatus = "blocked"
			} else if len(violations) > 0 || strings.EqualFold(polRes.EffectiveAction, "warn") || strings.EqualFold(polRes.EffectiveAction, "require_rollback_plan") {
				policyStatus = "warning"
			}
			if strings.TrimSpace(polRes.Summary) != "" {
				summary = polRes.Summary
			}
		}
		if s.ticket != nil {
			if objDiffs, dErr := s.ticket.AnalyzeObjectDiffs(ctx, "gitops-pipeline", asset, firstString(repo.DatabaseName, asset.DBName), repo.SchemaName, combinedSQL, nil); dErr == nil {
				diffs = objDiffs
			}
		}
	} else if len(matchedFiles) == 0 {
		summary = fmt.Sprintf("无匹配 %s 的 SQL 文件，跳过审核", repo.SQLPathGlob)
	}

	var ticketID, ticketNo string
	shouldSubmitTicket := combinedSQL != "" && policyStatus != "blocked" && (input.ForceCreateTkt || (repo.AutoCreateTicket && strings.EqualFold(input.EventType, "merge") && strings.EqualFold(input.Branch, repo.TargetBranch)))
	if shouldSubmitTicket && s.ticket != nil {
		submitter, uErr := s.resolveGitOpsSubmitter(ctx, input.RequestedByAdmin, input.ActorName)
		if uErr == nil {
			tktKind := classifyGitOpsTicketKind(combinedSQL)
			title := fmt.Sprintf("[GitOps %s] %s %s", repo.RepoName, firstString(input.PRNumber, input.Branch), firstString(shortCommit(input.CommitSHA), "change"))
			submitted, sErr := s.ticket.Submit(ctx, submitter, ticket.SubmitRequest{
				TicketKind: tktKind,
				ProjectID:  asset.ProjectID,
				AssetID:    asset.ID,
				Title:      title,
				Payload: ticket.Payload{
					SQL:         combinedSQL,
					Database:    firstString(repo.DatabaseName, asset.DBName),
					Schema:      repo.SchemaName,
					Reason:      fmt.Sprintf("GitOps 流水线自动发起 (%s branch=%s commit=%s actor=%s)", input.EventType, input.Branch, shortCommit(input.CommitSHA), input.ActorName),
					ObjectDiffs: diffs,
				},
			}, ip)
			if sErr == nil {
				ticketID = submitted.ID
				ticketNo = submitted.TicketNo
				summary += fmt.Sprintf("；已自动生成审批工单 %s", ticketNo)
			} else {
				summary += fmt.Sprintf("；自动创建工单失败: %v", sErr)
			}
		}
	}

	commentPosted := false
	if strings.TrimSpace(repo.CommentAPIToken) != "" && strings.TrimSpace(input.CommentURL) != "" {
		md := formatGitOpsPRCommentMarkdown(repo, asset, input, policyStatus, summary, violations, diffs, ticketNo)
		if postGitOpsPRComment(ctx, repo.Provider, input.CommentURL, repo.CommentAPIToken, md) == nil {
			commentPosted = true
		}
	}

	reportBytes, _ := json.Marshal(map[string]any{
		"assetName":     asset.AssetName,
		"envTier":       asset.EnvTier,
		"files":         matchedFiles,
		"violations":    violations,
		"objectDiffs":   diffs,
		"commentPosted": commentPosted,
		"ticketId":      ticketID,
		"ticketNo":      ticketNo,
	})

	run, err := s.store.CreateGitOpsRun(ctx, db.GitOpsRun{
		RepoID:       repo.ID,
		RepoName:     repo.RepoName,
		EventType:    input.EventType,
		Branch:       input.Branch,
		CommitSHA:    input.CommitSHA,
		PRNumber:     input.PRNumber,
		ActorName:    input.ActorName,
		FilesCount:   len(matchedFiles),
		PolicyStatus: policyStatus,
		Summary:      summary,
		ReportJSON:   reportBytes,
		TicketID:     ticketID,
		TicketNo:     ticketNo,
	})
	if err != nil {
		return db.GitOpsRun{}, err
	}
	if s.audit != nil {
		_ = s.audit.Record(ctx, "", firstString(input.ActorName, "gitops-webhook"), asset.ID, asset.EnvTier, "gitops", "pipeline_"+input.EventType, "medium", ip, map[string]any{
			"repoId":       repo.ID,
			"repoName":     repo.RepoName,
			"runId":        run.ID,
			"policyStatus": policyStatus,
			"filesCount":   len(matchedFiles),
			"ticketNo":     ticketNo,
		})
	}
	if s.events != nil {
		s.events.Broadcast("gitops.run_completed", map[string]any{
			"repoId":       repo.ID,
			"runId":        run.ID,
			"policyStatus": policyStatus,
			"ticketNo":     ticketNo,
		})
	}
	return run, nil
}

func classifyGitOpsTicketKind(sqlText string) string {
	upper := strings.ToUpper(sqlText)
	if strings.Contains(upper, "CREATE ") || strings.Contains(upper, "ALTER ") || strings.Contains(upper, "DROP ") || strings.Contains(upper, "TRUNCATE ") {
		return "ddl_change"
	}
	return "dml_change"
}

func shortCommit(sha string) string {
	sha = strings.TrimSpace(sha)
	if len(sha) > 8 {
		return sha[:8]
	}
	return sha
}

func formatGitOpsPRCommentMarkdown(repo db.GitOpsRepo, asset db.Asset, in gitOpsPipelineInput, status, summary string, violations []worker.PolicyViolation, diffs []ticket.ObjectDiffItem, ticketNo string) string {
	var b strings.Builder
	b.WriteString(fmt.Sprintf("### Quesail GitOps SQL 审核报告 (`%s`)\n\n", strings.ToUpper(status)))
	b.WriteString(fmt.Sprintf("- **目标资产**: `%s` (`%s` / `%s`)\n", asset.AssetName, asset.DriverKey, asset.EnvTier))
	b.WriteString(fmt.Sprintf("- **分支 / 提交**: `%s` (`%s`)\n", in.Branch, shortCommit(in.CommitSHA)))
	b.WriteString(fmt.Sprintf("- **检查结论**: %s\n", summary))
	if ticketNo != "" {
		b.WriteString(fmt.Sprintf("- **关联变更工单**: `%s`\n", ticketNo))
	}
	if len(diffs) > 0 {
		b.WriteString(fmt.Sprintf("\n**对象变更分析 (%d 项)**：\n", len(diffs)))
		for i, d := range diffs {
			if i >= 10 {
				break
			}
			b.WriteString(fmt.Sprintf("- `%s` `%s` (`%s`)\n", d.ChangeType, d.ObjectName, d.ObjectKind))
		}
	}
	if len(violations) > 0 {
		b.WriteString(fmt.Sprintf("\n**规则命中明细 (%d 条)**：\n", len(violations)))
		for i, v := range violations {
			if i >= 10 {
				break
			}
			b.WriteString(fmt.Sprintf("- [%s] `%s`: %s\n", strings.ToUpper(v.Action), v.RuleID, v.Reason))
		}
	}
	return b.String()
}

func postGitOpsPRComment(ctx context.Context, provider, commentURL, token, body string) error {
	payload, _ := json.Marshal(map[string]string{"body": body})
	cCtx, cancel := context.WithTimeout(ctx, 4*time.Second)
	defer cancel()
	req, err := http.NewRequestWithContext(cCtx, http.MethodPost, commentURL, bytes.NewReader(payload))
	if err != nil {
		return err
	}
	req.Header.Set("Content-Type", "application/json")
	if strings.EqualFold(provider, "gitlab") {
		req.Header.Set("PRIVATE-TOKEN", token)
	} else {
		req.Header.Set("Authorization", "Bearer "+token)
		req.Header.Set("Accept", "application/vnd.github+json")
	}
	resp, err := (&http.Client{Timeout: 4 * time.Second}).Do(req)
	if err != nil {
		return err
	}
	defer resp.Body.Close()
	if resp.StatusCode >= 300 {
		return fmt.Errorf("pr comment status %d", resp.StatusCode)
	}
	return nil
}
