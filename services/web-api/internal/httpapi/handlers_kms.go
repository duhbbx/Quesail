package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/kms"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

const externalKmsSettingKey = "external_kms_config"

func defaultExternalKmsConfig() kms.VaultConfig {
	return kms.VaultConfig{
		Enabled:    false,
		MountPath:  "secret",
		PathPrefix: "quesail/assets",
	}
}

func (s *Server) loadExternalKmsConfig(ctx context.Context) kms.VaultConfig {
	cfg := defaultExternalKmsConfig()
	if s.store == nil {
		return cfg
	}
	raw, err := s.store.GetSetting(ctx, externalKmsSettingKey)
	if err != nil || strings.TrimSpace(raw) == "" {
		return cfg
	}
	_ = json.Unmarshal([]byte(raw), &cfg)
	if cfg.Token != "" && s.vault != nil {
		if dec, err := s.vault.Decrypt(cfg.Token); err == nil {
			cfg.Token = string(dec)
		}
	}
	return cfg
}

func maskKmsConfig(cfg kms.VaultConfig) kms.VaultConfig {
	cfg.TokenSet = strings.TrimSpace(cfg.Token) != ""
	cfg.Token = ""
	return cfg
}

func (s *Server) handleGetExternalKmsConfig(w http.ResponseWriter, r *http.Request) {
	cfg := s.loadExternalKmsConfig(r.Context())
	writeJSON(w, http.StatusOK, map[string]any{"config": maskKmsConfig(cfg)})
}

func (s *Server) handlePutExternalKmsConfig(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req kms.VaultConfig
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	prev := s.loadExternalKmsConfig(r.Context())
	if strings.TrimSpace(req.Token) == "" {
		req.Token = prev.Token
	}
	if strings.TrimSpace(req.MountPath) == "" {
		req.MountPath = "secret"
	}
	if strings.TrimSpace(req.PathPrefix) == "" {
		req.PathPrefix = "quesail/assets"
	}
	toStore := req
	if toStore.Token != "" && s.vault != nil {
		if enc, err := s.vault.Encrypt([]byte(toStore.Token)); err == nil {
			toStore.Token = enc
		}
	}
	raw, _ := json.Marshal(toStore)
	if err := s.store.SetSetting(r.Context(), externalKmsSettingKey, string(raw)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_kms_failed", err.Error())
		return
	}
	if s.audit != nil {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "kms", "save_kms_config", "high", clientIP(r), map[string]any{
			"enabled":          req.Enabled,
			"addr":             req.Addr,
			"mountPath":        req.MountPath,
			"syncPamRotations": req.SyncPamRotations,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{"config": maskKmsConfig(req)})
}

func (s *Server) handleTestExternalKms(w http.ResponseWriter, r *http.Request) {
	cfg := s.loadExternalKmsConfig(r.Context())
	if strings.TrimSpace(cfg.Addr) == "" {
		writeError(w, http.StatusBadRequest, "missing_addr", "请先填写外部 Vault 服务地址")
		return
	}
	cli := kms.NewVaultClient(cfg)
	if err := cli.Health(r.Context()); err != nil {
		writeError(w, http.StatusBadGateway, "kms_health_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"ok":      true,
		"message": "HashiCorp Vault 连通性与密封状态校验通过",
	})
}

func (s *Server) handleSyncAssetKms(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	if !s.requireSensitiveOpMFA(w, r, p, "外部 KMS 资产密钥双向同步") {
		return
	}
	assetID := strings.TrimSpace(r.PathValue("assetId"))
	var req struct {
		Direction string `json:"direction"` // push | pull
	}
	if r.ContentLength != 0 {
		_ = decodeJSON(r, &req)
	}
	dir := strings.ToLower(strings.TrimSpace(req.Direction))
	if dir != "pull" {
		dir = "push"
	}
	cfg := s.loadExternalKmsConfig(r.Context())
	if !cfg.Enabled || strings.TrimSpace(cfg.Addr) == "" {
		writeError(w, http.StatusConflict, "kms_disabled", "请先启用并保存外部 Vault KMS 配置")
		return
	}
	asset, err := s.store.GetAssetByID(r.Context(), assetID)
	if err != nil {
		writeError(w, http.StatusNotFound, "not_found", "资产不存在")
		return
	}
	cli := kms.NewVaultClient(cfg)

	var sec crypto.SecretBlob
	if asset.SecretBlob != "" {
		if dErr := s.vault.DecryptJSON(asset.SecretBlob, &sec); dErr != nil {
			writeError(w, http.StatusInternalServerError, "decrypt_failed", dErr.Error())
			return
		}
	}

	if dir == "push" {
		err = cli.WriteAssetSecret(r.Context(), asset.ID, map[string]any{
			"assetName": asset.AssetName,
			"driverKey": asset.DriverKey,
			"username":  asset.Username,
			"password":  sec.Password,
			"syncedAt":  time.Now().UTC().Format(time.RFC3339),
		})
		if err != nil {
			writeError(w, http.StatusBadGateway, "kms_push_failed", err.Error())
			return
		}
	} else {
		data, rErr := cli.ReadAssetSecret(r.Context(), asset.ID)
		if rErr != nil {
			writeError(w, http.StatusBadGateway, "kms_pull_failed", rErr.Error())
			return
		}
		if pwd := data["password"]; pwd != "" {
			sec.Password = pwd
		}
		if uname := data["username"]; uname != "" {
			asset.Username = uname
		}
		blob, encErr := s.vault.EncryptJSON(sec)
		if encErr != nil {
			writeError(w, http.StatusInternalServerError, "encrypt_failed", encErr.Error())
			return
		}
		asset.SecretBlob = blob
		if uErr := s.store.UpdateAsset(r.Context(), asset); uErr != nil {
			writeError(w, http.StatusInternalServerError, "update_asset_failed", uErr.Error())
			return
		}
	}

	if s.audit != nil {
		_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, asset.ID, asset.EnvTier, "kms", "sync_"+dir, "high", clientIP(r), map[string]any{
			"assetId":   asset.ID,
			"direction": dir,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"synced":    true,
		"direction": dir,
		"assetId":   asset.ID,
	})
}

func (s *Server) syncPamPasswordToKmsIfEnabled(ctx context.Context, assetID, assetName, driverKey, accountName, newPassword string) {
	cfg := s.loadExternalKmsConfig(ctx)
	if !cfg.Enabled || !cfg.SyncPamRotations || strings.TrimSpace(cfg.Addr) == "" {
		return
	}
	cli := kms.NewVaultClient(cfg)
	_ = cli.WriteAssetSecret(ctx, assetID, map[string]any{
		"assetName": assetName,
		"driverKey": driverKey,
		"username":  accountName,
		"password":  newPassword,
		"rotatedBy": "quesail-pam",
		"syncedAt":  time.Now().UTC().Format(time.RFC3339),
	})
}
