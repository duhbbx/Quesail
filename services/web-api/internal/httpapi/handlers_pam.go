package httpapi

import (
	"context"
	"crypto/rand"
	"fmt"
	"math/big"
	"net/http"
	"strconv"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/drivers"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func (s *Server) handleListPamPolicies(w http.ResponseWriter, r *http.Request) {
	items, err := s.store.ListPamPolicies(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "list_pam_policies_failed", err.Error())
		return
	}
	assets, _ := s.store.ListAssets(r.Context(), nil, "")
	assetMap := make(map[string]db.Asset, len(assets))
	for _, a := range assets {
		assetMap[a.ID] = a
	}
	for i := range items {
		if a, ok := assetMap[items[i].AssetID]; ok {
			items[i].AssetName = a.AssetName
			items[i].DriverKey = a.DriverKey
			items[i].EnvTier = a.EnvTier
		}
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func (s *Server) handleSavePamPolicy(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req db.PamRotationPolicy
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	req.AssetID = strings.TrimSpace(req.AssetID)
	if req.AssetID == "" {
		writeError(w, http.StatusBadRequest, "missing_fields", "目标资产不能为空")
		return
	}
	asset, err := s.store.GetAssetByID(r.Context(), req.AssetID)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_asset", "目标资产不存在")
		return
	}
	if strings.TrimSpace(req.AccountName) == "" {
		req.AccountName = strings.TrimSpace(asset.Username)
	}
	if req.AccountName == "" {
		writeError(w, http.StatusBadRequest, "missing_account", "请填写待轮换账号名称")
		return
	}
	if req.ID != "" {
		if prev, pErr := s.store.GetPamPolicyByID(r.Context(), req.ID); pErr == nil {
			req.LastRotatedMs = prev.LastRotatedMs
			req.LastStatus = prev.LastStatus
			req.LastError = prev.LastError
			if req.NextDueMs == 0 {
				req.NextDueMs = prev.NextDueMs
			}
		}
	}
	saved, err := s.store.SavePamPolicy(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "save_pam_policy_failed", err.Error())
		return
	}
	saved.AssetName = asset.AssetName
	saved.DriverKey = asset.DriverKey
	saved.EnvTier = asset.EnvTier
	if s.audit != nil {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, saved.AssetID, asset.EnvTier, "pam", "save_pam_policy", "high", clientIP(r), map[string]any{
			"policyId":     saved.ID,
			"accountName":  saved.AccountName,
			"rotationDays": saved.RotationDays,
			"kickSessions": saved.KickSessions,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{"item": saved})
}

func (s *Server) handleDeletePamPolicy(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	policyID := strings.TrimSpace(r.PathValue("policyId"))
	if err := s.store.DeletePamPolicy(r.Context(), policyID); err != nil {
		writeError(w, http.StatusNotFound, "not_found", err.Error())
		return
	}
	if s.audit != nil {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "pam", "delete_pam_policy", "high", clientIP(r), map[string]any{
			"policyId": policyID,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

func (s *Server) handleRotatePamPolicyNow(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !s.requireSensitiveOpMFA(w, r, p, "PAM 特权账号改密轮换") {
		return
	}
	policyID := strings.TrimSpace(r.PathValue("policyId"))
	pol, err := s.store.GetPamPolicyByID(r.Context(), policyID)
	if err != nil {
		writeError(w, http.StatusNotFound, "not_found", "PAM 轮换策略不存在")
		return
	}
	logEntry, updatedPol, rotErr := s.executePamRotation(r.Context(), pol, p.User.Username, clientIP(r))
	if rotErr != nil {
		writeJSON(w, http.StatusBadGateway, map[string]any{
			"code":    "pam_rotation_failed",
			"message": rotErr.Error(),
			"policy":  updatedPol,
			"log":     logEntry,
		})
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"policy": updatedPol,
		"log":    logEntry,
	})
}

func (s *Server) handleListPamLogs(w http.ResponseWriter, r *http.Request) {
	policyID := strings.TrimSpace(r.URL.Query().Get("policyId"))
	limit, _ := strconv.Atoi(strings.TrimSpace(r.URL.Query().Get("limit")))
	items, err := s.store.ListPamRotationLogs(r.Context(), policyID, limit)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "list_pam_logs_failed", err.Error())
		return
	}
	assets, _ := s.store.ListAssets(r.Context(), nil, "")
	assetNames := make(map[string]string, len(assets))
	for _, a := range assets {
		assetNames[a.ID] = a.AssetName
	}
	for i := range items {
		items[i].AssetName = assetNames[items[i].AssetID]
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": items})
}

func generateStrongPassword(length int) (string, error) {
	if length < 16 {
		length = 20
	}
	if length > 64 {
		length = 64
	}
	const upper = "ABCDEFGHJKLMNPQRSTUVWXYZ"
	const lower = "abcdefghijkmnopqrstuvwxyz"
	const digits = "23456789"
	const symbols = "!@#%^&*-_=+"
	const all = upper + lower + digits + symbols

	pick := func(charset string) (byte, error) {
		n, err := rand.Int(rand.Reader, big.NewInt(int64(len(charset))))
		if err != nil {
			return 0, err
		}
		return charset[n.Int64()], nil
	}

	buf := make([]byte, length)
	required := []string{upper, lower, digits, symbols}
	for i, cs := range required {
		ch, err := pick(cs)
		if err != nil {
			return "", err
		}
		buf[i] = ch
	}
	for i := len(required); i < length; i++ {
		ch, err := pick(all)
		if err != nil {
			return "", err
		}
		buf[i] = ch
	}
	// Fisher-Yates shuffle with crypto/rand.
	for i := len(buf) - 1; i > 0; i-- {
		jBig, err := rand.Int(rand.Reader, big.NewInt(int64(i+1)))
		if err != nil {
			return "", err
		}
		j := int(jBig.Int64())
		buf[i], buf[j] = buf[j], buf[i]
	}
	return string(buf), nil
}

func buildPamAlterUserSQL(driverKey, accountName, newPassword string) (string, error) {
	d := strings.ToLower(strings.TrimSpace(driverKey))
	acct := strings.TrimSpace(accountName)
	escSQ := strings.ReplaceAll(newPassword, "'", "''")
	escDQ := strings.ReplaceAll(newPassword, "\"", "\"\"")

	switch {
	case strings.Contains(d, "postgres") || strings.Contains(d, "cockroach") || strings.Contains(d, "kingbase") || strings.Contains(d, "opengauss") || strings.Contains(d, "greenplum"):
		ident := `"` + strings.ReplaceAll(acct, `"`, `""`) + `"`
		return fmt.Sprintf("ALTER USER %s WITH PASSWORD '%s'", ident, escSQ), nil
	case strings.Contains(d, "mysql") || strings.Contains(d, "mariadb") || strings.Contains(d, "tidb") || d == "oceanbase" || d == "oceanbase_mysql":
		userHost := "'" + strings.ReplaceAll(acct, "'", "''") + "'"
		if !strings.Contains(acct, "@") {
			userHost += "@'%'"
		} else if parts := strings.SplitN(acct, "@", 2); len(parts) == 2 {
			userHost = "'" + strings.ReplaceAll(parts[0], "'", "''") + "'@'" + strings.ReplaceAll(parts[1], "'", "''") + "'"
		}
		return fmt.Sprintf("ALTER USER %s IDENTIFIED BY '%s'", userHost, escSQ), nil
	case strings.Contains(d, "oracle") || strings.Contains(d, "dameng"):
		ident := `"` + strings.ReplaceAll(acct, `"`, `""`) + `"`
		return fmt.Sprintf(`ALTER USER %s IDENTIFIED BY "%s"`, ident, escDQ), nil
	case strings.Contains(d, "mssql") || strings.Contains(d, "sqlserver"):
		ident := "[" + strings.ReplaceAll(acct, "]", "]]") + "]"
		return fmt.Sprintf("ALTER LOGIN %s WITH PASSWORD = N'%s'", ident, escSQ), nil
	default:
		return "", fmt.Errorf("驱动 %s 暂不支持自动改密", driverKey)
	}
}

func (s *Server) executePamRotation(ctx context.Context, pol db.PamRotationPolicy, triggeredBy, ip string) (db.PamRotationLog, db.PamRotationPolicy, error) {
	now := time.Now().UnixMilli()
	asset, err := s.store.GetAssetByID(ctx, pol.AssetID)
	if err != nil {
		return db.PamRotationLog{}, pol, fmt.Errorf("目标资产不存在: %w", err)
	}
	var sec crypto.SecretBlob
	if asset.SecretBlob != "" {
		if dErr := s.vault.DecryptJSON(asset.SecretBlob, &sec); dErr != nil {
			return db.PamRotationLog{}, pol, fmt.Errorf("解密资产当前凭据失败: %w", dErr)
		}
	}
	acct := firstString(strings.TrimSpace(pol.AccountName), strings.TrimSpace(asset.Username))
	if acct == "" {
		return db.PamRotationLog{}, pol, fmt.Errorf("目标账号为空")
	}
	newPwd, err := generateStrongPassword(pol.PasswordLength)
	if err != nil {
		return db.PamRotationLog{}, pol, fmt.Errorf("生成高强度密码失败: %w", err)
	}

	sanitizeErr := func(e error) string {
		if e == nil {
			return ""
		}
		return strings.ReplaceAll(e.Error(), newPwd, "[REDACTED]")
	}

	var rotErr error
	verified := false

	if asset.AssetKind == "ssh" || strings.EqualFold(asset.DriverKey, "ssh") {
		rotErr = s.rotateAndVerifySSHPassword(asset, sec, acct, newPwd, &verified)
	} else {
		rotErr = s.rotateAndVerifyDBPassword(ctx, asset, sec, acct, newPwd, &verified)
	}

	kicked := 0
	if rotErr == nil && verified {
		s.syncPamPasswordToKmsIfEnabled(ctx, asset.ID, asset.AssetName, asset.DriverKey, acct, newPwd)
		sec.Password = newPwd
		newBlob, encErr := s.vault.EncryptJSON(sec)
		if encErr != nil {
			rotErr = fmt.Errorf("加密新凭据写入托管库失败: %w", encErr)
		} else {
			asset.SecretBlob = newBlob
			if strings.TrimSpace(asset.Username) == "" {
				asset.Username = acct
			}
			if uErr := s.store.UpdateAsset(ctx, asset); uErr != nil {
				rotErr = fmt.Errorf("更新托管资产密文失败: %w", uErr)
			}
		}
	}

	if rotErr == nil && pol.KickSessions && s.ssh != nil {
		for _, sess := range s.ssh.ListActiveSessions() {
			if sess.AssetID == asset.ID {
				if s.ssh.TerminateSession(sess.SessionID, "pam_rotation") {
					kicked++
				}
			}
		}
	}

	status := "succeeded"
	msg := "已完成改密并验证新凭据可用"
	pol.LastRotatedMs = now
	if rotErr != nil {
		status = "failed"
		msg = sanitizeErr(rotErr)
		pol.LastStatus = "failed"
		pol.LastError = msg
	} else {
		pol.LastStatus = "succeeded"
		pol.LastError = ""
		days := pol.RotationDays
		if days <= 0 {
			days = 30
		}
		pol.NextDueMs = now + int64(days)*24*3600*1000
	}
	if savedPol, sErr := s.store.SavePamPolicy(ctx, pol); sErr == nil {
		pol = savedPol
	}
	pol.AssetName = asset.AssetName
	pol.DriverKey = asset.DriverKey
	pol.EnvTier = asset.EnvTier

	logEntry, _ := s.store.AppendPamRotationLog(ctx, db.PamRotationLog{
		PolicyID:       pol.ID,
		AssetID:        asset.ID,
		AssetName:      asset.AssetName,
		AccountName:    acct,
		Status:         status,
		Verified:       verified,
		KickedSessions: kicked,
		TriggeredBy:    firstString(triggeredBy, "pam-scheduler"),
		Message:        msg,
		RotatedMs:      now,
	})
	logEntry.AssetName = asset.AssetName

	if s.audit != nil {
		_ = s.audit.Record(ctx, "", firstString(triggeredBy, "pam-scheduler"), asset.ID, asset.EnvTier, "pam", "rotate_password_"+status, "high", ip, map[string]any{
			"policyId":       pol.ID,
			"accountName":    acct,
			"verified":       verified,
			"kickedSessions": kicked,
			"status":         status,
		})
	}
	if s.events != nil {
		s.events.Broadcast("pam.rotated", map[string]any{
			"policyId": pol.ID,
			"assetId":  asset.ID,
			"status":   status,
			"verified": verified,
		})
	}

	if rotErr != nil {
		return logEntry, pol, fmt.Errorf("%s", msg)
	}
	return logEntry, pol, nil
}

func (s *Server) rotateAndVerifyDBPassword(ctx context.Context, asset db.Asset, oldSec crypto.SecretBlob, acct, newPwd string, verified *bool) error {
	if s.worker == nil {
		return fmt.Errorf("worker client 未就绪")
	}
	alterSQL, err := buildPamAlterUserSQL(asset.DriverKey, acct, newPwd)
	if err != nil {
		return err
	}
	oldProf := worker.Profile{
		ConnectionID: asset.ID,
		Driver:       asset.DriverKey,
		Host:         asset.Host,
		Port:         asset.Port,
		Database:     asset.DBName,
		User:         asset.Username,
		Password:     oldSec.Password,
		Environment:  asset.EnvTier,
		SSLMode:      oldSec.Options["sslMode"],
		Options:      drivers.ApplyInstalledJarOption(s.cfg.DriversDir, asset.DriverKey, oldSec.Options),
	}
	res, err := s.worker.Query(ctx, worker.QueryParams{
		RequestID:    "pam-rot-" + db.NewUUIDv7()[:8],
		TenantUserID: "pam-system",
		Profile:      oldProf,
		Database:     asset.DBName,
		SQL:          alterSQL,
		TicketExec:   true,
		Limits:       worker.QueryLimits{MaxRows: 10, MaxBytes: 64 * 1024, MaxCellBytes: 4096},
	})
	if err != nil {
		return fmt.Errorf("执行数据库改密失败: %w", err)
	}
	if strings.TrimSpace(res.Error) != "" {
		return fmt.Errorf("数据库改密语句失败: %s", res.Error)
	}
	for _, rs := range res.ResultSets {
		if strings.TrimSpace(rs.Error) != "" {
			return fmt.Errorf("数据库改密语句失败: %s", rs.Error)
		}
	}

	newProf := oldProf
	newProf.User = acct
	newProf.Password = newPwd
	verifyRes, vErr := s.worker.Query(ctx, worker.QueryParams{
		RequestID:    "pam-ver-" + db.NewUUIDv7()[:8],
		TenantUserID: "pam-system",
		Profile:      newProf,
		Database:     asset.DBName,
		SQL:          "SELECT 1",
		TicketExec:   false,
		Limits:       worker.QueryLimits{MaxRows: 10, MaxBytes: 64 * 1024, MaxCellBytes: 4096},
	})
	if vErr != nil {
		return fmt.Errorf("新密码连通性验证失败（托管密码保持原值）: %w", vErr)
	}
	if strings.TrimSpace(verifyRes.Error) != "" {
		return fmt.Errorf("新密码校验返回错误（托管密码保持原值）: %s", verifyRes.Error)
	}
	for _, rs := range verifyRes.ResultSets {
		if strings.TrimSpace(rs.Error) != "" {
			return fmt.Errorf("新密码校验返回错误（托管密码保持原值）: %s", rs.Error)
		}
	}
	*verified = true
	return nil
}

func (s *Server) rotateAndVerifySSHPassword(asset db.Asset, oldSec crypto.SecretBlob, acct, newPwd string, verified *bool) error {
	if s.ssh == nil {
		return fmt.Errorf("SSH 代理服务未就绪")
	}
	client, err := s.ssh.DialSSH(asset)
	if err != nil {
		return fmt.Errorf("连接目标主机失败: %w", err)
	}
	sess, err := client.NewSession()
	if err != nil {
		_ = client.Close()
		return fmt.Errorf("创建 SSH 改密会话失败: %w", err)
	}
	// Pass credentials on stdin so the new password never appears in /proc cmdline or shell history.
	sess.Stdin = strings.NewReader(acct + ":" + newPwd + "\n")
	cmd := "chpasswd 2>/dev/null || sudo -n chpasswd"
	if out, runErr := sess.CombinedOutput(cmd); runErr != nil {
		_ = sess.Close()
		_ = client.Close()
		return fmt.Errorf("执行 chpasswd 失败: %v (%s)", runErr, strings.TrimSpace(string(out)))
	}
	_ = sess.Close()
	_ = client.Close()

	newSec := oldSec
	newSec.Password = newPwd
	newSec.PrivateKey = ""
	tmpBlob, err := s.vault.EncryptJSON(newSec)
	if err != nil {
		return err
	}
	verifyAsset := asset
	verifyAsset.Username = acct
	verifyAsset.SecretBlob = tmpBlob
	vClient, vErr := s.ssh.DialSSH(verifyAsset)
	if vErr != nil {
		return fmt.Errorf("SSH 新密码连通性验证失败（托管密码保持原值）: %w", vErr)
	}
	_ = vClient.Close()
	*verified = true
	return nil
}

func (s *Server) sweepDuePamRotations(ctx context.Context) {
	if ctx.Err() != nil || s.store == nil {
		return
	}
	if ok, err := s.store.TryAcquireDistLock(ctx, "scheduler:pam_rotation", firstString(s.nodeID, "node-local"), 30000); err != nil || !ok {
		return
	}
	policies, err := s.store.ListPamPolicies(ctx)
	if err != nil {
		return
	}
	now := time.Now().UnixMilli()
	for _, pol := range policies {
		if !pol.Enabled || pol.NextDueMs <= 0 || pol.NextDueMs > now {
			continue
		}
		_, _, _ = s.executePamRotation(ctx, pol, "pam-scheduler", "scheduler")
	}
}
