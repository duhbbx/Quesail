package main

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

// Client wraps Quesail Web Control Plane HTTP REST APIs for IaC resource management.
type Client struct {
	Endpoint string
	Token    string
	HTTP     *http.Client
}

// NewClient constructs a Quesail API client.
func NewClient(endpoint, token string) *Client {
	return &Client{
		Endpoint: strings.TrimRight(strings.TrimSpace(endpoint), "/"),
		Token:    strings.TrimSpace(token),
		HTTP:     &http.Client{Timeout: 10 * time.Second},
	}
}

func (c *Client) doJSON(ctx context.Context, method, path string, body any, dst any) error {
	var r io.Reader
	if body != nil {
		raw, err := json.Marshal(body)
		if err != nil {
			return err
		}
		r = bytes.NewReader(raw)
	}
	req, err := http.NewRequestWithContext(ctx, method, c.Endpoint+path, r)
	if err != nil {
		return err
	}
	req.Header.Set("Content-Type", "application/json")
	if c.Token != "" {
		req.Header.Set("Authorization", "Bearer "+c.Token)
	}
	resp, err := c.HTTP.Do(req)
	if err != nil {
		return err
	}
	defer resp.Body.Close()
	data, _ := io.ReadAll(io.LimitReader(resp.Body, 4<<20))
	if resp.StatusCode >= 300 {
		return fmt.Errorf("%s %s returned HTTP %d: %s", method, path, resp.StatusCode, strings.TrimSpace(string(data)))
	}
	if dst != nil && len(data) > 0 {
		return json.Unmarshal(data, dst)
	}
	return nil
}

// ProjectSpec matches quesail_project resource.
type ProjectSpec struct {
	ID          string `json:"id,omitempty"`
	ProjCode    string `json:"projCode"`
	ProjName    string `json:"projName"`
	Description string `json:"description,omitempty"`
}

// AssetSpec matches quesail_asset resource.
type AssetSpec struct {
	ID        string `json:"id,omitempty"`
	ProjectID string `json:"projectId"`
	AssetName string `json:"assetName"`
	AssetKind string `json:"assetKind"`
	DriverKey string `json:"driverKey"`
	EnvTier   string `json:"envTier"`
	Host      string `json:"host"`
	Port      int    `json:"port"`
	DBName    string `json:"dbName,omitempty"`
	Username  string `json:"username,omitempty"`
	Password  string `json:"password,omitempty"`
}

// EnvPolicySpec matches quesail_env_policy resource.
type EnvPolicySpec struct {
	EnvTier        string `json:"envTier"`
	WatermarkOn    bool   `json:"watermarkOn"`
	RequireTicket  bool   `json:"requireTicket"`
	AllowDirectDDL bool   `json:"allowDirectDdl"`
	ExportRowCap   int    `json:"exportRowCap"`
}

// ExportHCL fetches generated main.tf and variables.tf from Quesail control plane.
func (c *Client) ExportHCL(ctx context.Context) (mainTF, variablesTF string, err error) {
	var out struct {
		MainTF      string `json:"mainTf"`
		VariablesTF string `json:"variablesTf"`
	}
	if err := c.doJSON(ctx, http.MethodGet, "/iac/terraform/export", nil, &out); err != nil {
		return "", "", err
	}
	return out.MainTF, out.VariablesTF, nil
}

// CreateAsset creates a data/host asset via /assets.
func (c *Client) CreateAsset(ctx context.Context, spec AssetSpec) (AssetSpec, error) {
	var out struct {
		Asset AssetSpec `json:"asset"`
	}
	if err := c.doJSON(ctx, http.MethodPost, "/assets", spec, &out); err != nil {
		return AssetSpec{}, err
	}
	return out.Asset, nil
}

// UpsertEnvPolicy updates an environment governance policy via /env-policies.
func (c *Client) UpsertEnvPolicy(ctx context.Context, spec EnvPolicySpec) error {
	return c.doJSON(ctx, http.MethodPut, "/env-policies", spec, nil)
}
