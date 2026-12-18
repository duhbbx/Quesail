// Package kms implements a lightweight pure-Go HashiCorp Vault KV v2 HTTP client
// with zero external SDK dependencies.
package kms

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"strings"
	"time"
)

// VaultConfig configures connectivity to an external HashiCorp Vault KV v2 engine.
type VaultConfig struct {
	Enabled          bool   `json:"enabled"`
	Addr             string `json:"addr"`
	Namespace        string `json:"namespace,omitempty"`
	MountPath        string `json:"mountPath"`        // default: secret
	PathPrefix       string `json:"pathPrefix"`       // default: quesail/assets
	Token            string `json:"token,omitempty"`
	TokenSet         bool   `json:"tokenSet,omitempty"`
	SyncPamRotations bool   `json:"syncPamRotations"`
}

// VaultClient speaks HashiCorp Vault HTTP API (sys/health and KV v2 read/write).
type VaultClient struct {
	cfg  VaultConfig
	http *http.Client
}

// NewVaultClient constructs a VaultClient with sensible defaults.
func NewVaultClient(cfg VaultConfig) *VaultClient {
	if strings.TrimSpace(cfg.MountPath) == "" {
		cfg.MountPath = "secret"
	}
	cfg.MountPath = strings.Trim(strings.TrimSpace(cfg.MountPath), "/")
	if strings.TrimSpace(cfg.PathPrefix) == "" {
		cfg.PathPrefix = "quesail/assets"
	}
	cfg.PathPrefix = strings.Trim(strings.TrimSpace(cfg.PathPrefix), "/")
	return &VaultClient{
		cfg:  cfg,
		http: &http.Client{Timeout: 5 * time.Second},
	}
}

func (c *VaultClient) doReq(ctx context.Context, method, path string, body any) (int, []byte, error) {
	base := strings.TrimRight(strings.TrimSpace(c.cfg.Addr), "/")
	if base == "" {
		return 0, nil, fmt.Errorf("Vault 地址不能为空")
	}
	var reader io.Reader
	if body != nil {
		raw, err := json.Marshal(body)
		if err != nil {
			return 0, nil, err
		}
		reader = bytes.NewReader(raw)
	}
	req, err := http.NewRequestWithContext(ctx, method, base+path, reader)
	if err != nil {
		return 0, nil, err
	}
	if body != nil {
		req.Header.Set("Content-Type", "application/json")
	}
	if strings.TrimSpace(c.cfg.Token) != "" {
		req.Header.Set("X-Vault-Token", strings.TrimSpace(c.cfg.Token))
	}
	if strings.TrimSpace(c.cfg.Namespace) != "" {
		req.Header.Set("X-Vault-Namespace", strings.TrimSpace(c.cfg.Namespace))
	}
	resp, err := c.http.Do(req)
	if err != nil {
		return 0, nil, err
	}
	defer resp.Body.Close()
	out, _ := io.ReadAll(io.LimitReader(resp.Body, 1<<20))
	return resp.StatusCode, out, nil
}

// Health verifies Vault connectivity via /v1/sys/health or token lookup.
func (c *VaultClient) Health(ctx context.Context) error {
	code, body, err := c.doReq(ctx, http.MethodGet, "/v1/sys/health", nil)
	if err != nil {
		return err
	}
	if code == http.StatusOK || code == 429 || code == 472 || code == 473 {
		return nil
	}
	return fmt.Errorf("Vault sys/health returned HTTP %d: %s", code, strings.TrimSpace(string(body)))
}

// WriteAssetSecret writes secret key/value data under KV v2 /v1/<mount>/data/<prefix>/<assetID>.
func (c *VaultClient) WriteAssetSecret(ctx context.Context, assetID string, data map[string]any) error {
	p := fmt.Sprintf("/v1/%s/data/%s/%s", c.cfg.MountPath, c.cfg.PathPrefix, strings.Trim(assetID, "/"))
	code, body, err := c.doReq(ctx, http.MethodPost, p, map[string]any{"data": data})
	if err != nil {
		return err
	}
	if code < 200 || code >= 300 {
		return fmt.Errorf("Vault KV v2 写入失败 (HTTP %d): %s", code, strings.TrimSpace(string(body)))
	}
	return nil
}

// ReadAssetSecret reads KV v2 secret data from /v1/<mount>/data/<prefix>/<assetID>.
func (c *VaultClient) ReadAssetSecret(ctx context.Context, assetID string) (map[string]string, error) {
	p := fmt.Sprintf("/v1/%s/data/%s/%s", c.cfg.MountPath, c.cfg.PathPrefix, strings.Trim(assetID, "/"))
	code, body, err := c.doReq(ctx, http.MethodGet, p, nil)
	if err != nil {
		return nil, err
	}
	if code < 200 || code >= 300 {
		return nil, fmt.Errorf("Vault KV v2 读取失败 (HTTP %d): %s", code, strings.TrimSpace(string(body)))
	}
	var parsed struct {
		Data struct {
			Data map[string]any `json:"data"`
		} `json:"data"`
	}
	if err := json.Unmarshal(body, &parsed); err != nil {
		return nil, err
	}
	out := make(map[string]string, len(parsed.Data.Data))
	for k, v := range parsed.Data.Data {
		if v != nil {
			out[k] = fmt.Sprintf("%v", v)
		}
	}
	return out, nil
}
