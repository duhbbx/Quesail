package auth

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"encoding/xml"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
)

const EnterpriseSSOSettingKey = "enterprise_sso_orgsync"

// IMProviderConfig configures QR SSO and directory sync for Feishu / DingTalk / WeCom.
type IMProviderConfig struct {
	Enabled      bool              `json:"enabled"`
	AppID        string            `json:"appId"`
	AppSecret    string            `json:"appSecret,omitempty"`
	CorpID       string            `json:"corpId,omitempty"`
	AgentID      string            `json:"agentId,omitempty"`
	RedirectURI  string            `json:"redirectUri"`
	DeptRoleMap  map[string]string `json:"deptRoleMap"`
	DefaultRole  string            `json:"defaultRole"`
}

// SAMLConfig configures enterprise SAML 2.0 SP settings and IdP assertion mapping.
type SAMLConfig struct {
	Enabled         bool              `json:"enabled"`
	IdPEntityID     string            `json:"idpEntityId"`
	IdPSSOURL       string            `json:"idpSsoUrl"`
	SPEntityID      string            `json:"spEntityId"`
	ACSURL          string            `json:"acsUrl"`
	CertificatePEM  string            `json:"certificatePem,omitempty"`
	GroupAttribute  string            `json:"groupAttribute"`
	RoleMapping     map[string]string `json:"roleMapping"`
	DefaultRole     string            `json:"defaultRole"`
}

// OrgSyncPolicy controls automatic directory provisioning & offboarding privilege revocation.
type OrgSyncPolicy struct {
	AutoCreateUsers           bool `json:"autoCreateUsers"`
	AutoRevokeGrantsOnOffboard bool `json:"autoRevokeGrantsOnOffboard"`
	SyncIntervalMinutes       int  `json:"syncIntervalMinutes"`
}

// EnterpriseSSOConfig combines domestic IM QR SSO, SAML 2.0, and directory sync policy.
type EnterpriseSSOConfig struct {
	Feishu   IMProviderConfig `json:"feishu"`
	DingTalk IMProviderConfig `json:"dingtalk"`
	WeCom    IMProviderConfig `json:"wecom"`
	SAML     SAMLConfig       `json:"saml"`
	OrgSync  OrgSyncPolicy    `json:"orgSync"`
}

func DefaultEnterpriseSSOConfig() EnterpriseSSOConfig {
	return EnterpriseSSOConfig{
		Feishu:   IMProviderConfig{DefaultRole: "dev_reader", DeptRoleMap: map[string]string{}},
		DingTalk: IMProviderConfig{DefaultRole: "dev_reader", DeptRoleMap: map[string]string{}},
		WeCom:    IMProviderConfig{DefaultRole: "dev_reader", DeptRoleMap: map[string]string{}},
		SAML: SAMLConfig{
			SPEntityID:     "urn:quesail:sp",
			GroupAttribute: "groups",
			DefaultRole:    "dev_reader",
			RoleMapping:    map[string]string{},
		},
		OrgSync: OrgSyncPolicy{
			AutoCreateUsers:            true,
			AutoRevokeGrantsOnOffboard: true,
			SyncIntervalMinutes:        60,
		},
	}
}

// LoadEnterpriseSSOConfig loads EnterpriseSSOConfig from sys_setting.
func (s *Service) LoadEnterpriseSSOConfig(ctx context.Context) (EnterpriseSSOConfig, error) {
	def := DefaultEnterpriseSSOConfig()
	if s == nil || s.store == nil {
		return def, nil
	}
	raw, err := s.store.GetSetting(ctx, EnterpriseSSOSettingKey)
	if err != nil || strings.TrimSpace(raw) == "" {
		return def, nil
	}
	var cfg EnterpriseSSOConfig
	if json.Unmarshal([]byte(raw), &cfg) != nil {
		return def, nil
	}
	if cfg.SAML.SPEntityID == "" {
		cfg.SAML.SPEntityID = def.SAML.SPEntityID
	}
	if cfg.SAML.GroupAttribute == "" {
		cfg.SAML.GroupAttribute = def.SAML.GroupAttribute
	}
	if cfg.OrgSync.SyncIntervalMinutes <= 0 {
		cfg.OrgSync.SyncIntervalMinutes = 60
	}
	return cfg, nil
}

// SaveEnterpriseSSOConfig persists EnterpriseSSOConfig preserving omitted secrets on edit.
func (s *Service) SaveEnterpriseSSOConfig(ctx context.Context, next EnterpriseSSOConfig) (EnterpriseSSOConfig, error) {
	cur, _ := s.LoadEnterpriseSSOConfig(ctx)
	if next.Feishu.AppSecret == "" {
		next.Feishu.AppSecret = cur.Feishu.AppSecret
	}
	if next.DingTalk.AppSecret == "" {
		next.DingTalk.AppSecret = cur.DingTalk.AppSecret
	}
	if next.WeCom.AppSecret == "" {
		next.WeCom.AppSecret = cur.WeCom.AppSecret
	}
	if next.SAML.CertificatePEM == "" {
		next.SAML.CertificatePEM = cur.SAML.CertificatePEM
	}
	raw, err := json.Marshal(next)
	if err != nil {
		return next, err
	}
	return next, s.store.SetSetting(ctx, EnterpriseSSOSettingKey, string(raw))
}

// BuildIMQRAuthorizeURL builds the QR scan login URL for Feishu / DingTalk / WeCom.
func BuildIMQRAuthorizeURL(provider string, cfg EnterpriseSSOConfig, state string) (string, error) {
	st := url.QueryEscape(strings.TrimSpace(state))
	switch strings.ToLower(strings.TrimSpace(provider)) {
	case "feishu":
		if !cfg.Feishu.Enabled || cfg.Feishu.AppID == "" {
			return "", errors.New("飞书扫码登录尚未启用或未配置 AppID")
		}
		return fmt.Sprintf("https://passport.feishu.cn/suite/passport/oauth/authorize?client_id=%s&redirect_uri=%s&response_type=code&state=%s",
			url.QueryEscape(cfg.Feishu.AppID), url.QueryEscape(cfg.Feishu.RedirectURI), st), nil
	case "dingtalk":
		if !cfg.DingTalk.Enabled || cfg.DingTalk.AppID == "" {
			return "", errors.New("钉钉扫码登录尚未启用或未配置 AppKey/AppID")
		}
		return fmt.Sprintf("https://login.dingtalk.com/oauth2/auth?redirect_uri=%s&response_type=code&client_id=%s&scope=openid&state=%s&prompt=consent",
			url.QueryEscape(cfg.DingTalk.RedirectURI), url.QueryEscape(cfg.DingTalk.AppID), st), nil
	case "wecom":
		if !cfg.WeCom.Enabled || cfg.WeCom.CorpID == "" {
			return "", errors.New("企业微信扫码登录尚未启用或未配置 CorpID")
		}
		return fmt.Sprintf("https://login.work.weixin.qq.com/wwlogin/sso/login?login_type=CorpApp&appid=%s&agentid=%s&redirect_uri=%s&state=%s",
			url.QueryEscape(cfg.WeCom.CorpID), url.QueryEscape(cfg.WeCom.AgentID), url.QueryEscape(cfg.WeCom.RedirectURI), st), nil
	default:
		return "", fmt.Errorf("不支持的 IM SSO 提供方: %s", provider)
	}
}

// ExchangeIMCode exchanges an OAuth code from Feishu / DingTalk / WeCom via HTTP API.
func ExchangeIMCode(ctx context.Context, client *http.Client, provider string, cfg EnterpriseSSOConfig, code string) (ExternalIdentity, error) {
	if client == nil {
		client = &http.Client{Timeout: 8 * time.Second}
	}
	prov := strings.ToLower(strings.TrimSpace(provider))
	if strings.TrimSpace(code) == "" {
		return ExternalIdentity{}, errors.New("缺少扫码回调授权码 code")
	}

	var userURL string
	switch prov {
	case "feishu":
		if !cfg.Feishu.Enabled {
			return ExternalIdentity{}, errors.New("飞书扫码登录未启用")
		}
		userURL = "https://open.feishu.cn/open-apis/authen/v1/user_info?code=" + url.QueryEscape(code)
	case "dingtalk":
		if !cfg.DingTalk.Enabled {
			return ExternalIdentity{}, errors.New("钉钉扫码登录未启用")
		}
		userURL = "https://api.dingtalk.com/v1.0/contact/users/me?code=" + url.QueryEscape(code)
	case "wecom":
		if !cfg.WeCom.Enabled {
			return ExternalIdentity{}, errors.New("企业微信扫码登录未启用")
		}
		userURL = "https://qyapi.weixin.qq.com/cgi-bin/auth/getuserinfo?code=" + url.QueryEscape(code)
	default:
		return ExternalIdentity{}, fmt.Errorf("不支持的 IM 提供方: %s", provider)
	}

	req, err := http.NewRequestWithContext(ctx, http.MethodGet, userURL, nil)
	if err != nil {
		return ExternalIdentity{}, err
	}
	resp, err := client.Do(req)
	if err != nil {
		return ExternalIdentity{}, fmt.Errorf("%s OAuth 请求失败: %w", prov, err)
	}
	defer resp.Body.Close()
	body, _ := io.ReadAll(io.LimitReader(resp.Body, 256*1024))
	if resp.StatusCode >= 400 {
		return ExternalIdentity{}, fmt.Errorf("%s OAuth HTTP %d: %s", prov, resp.StatusCode, string(body))
	}

	var payload struct {
		Username    string   `json:"username"`
		UserID      string   `json:"user_id"`
		Name        string   `json:"name"`
		Nick        string   `json:"nick"`
		Email       string   `json:"email"`
		Departments []string `json:"departments"`
		Data        *struct {
			UserID string `json:"user_id"`
			Name   string `json:"name"`
			Email  string `json:"email"`
		} `json:"data"`
	}
	if err := json.Unmarshal(body, &payload); err != nil {
		return ExternalIdentity{}, fmt.Errorf("解析 %s 用户信息失败: %w", prov, err)
	}
	uname := strings.TrimSpace(payload.Username)
	if uname == "" {
		uname = strings.TrimSpace(payload.UserID)
	}
	if uname == "" && payload.Data != nil {
		uname = strings.TrimSpace(payload.Data.UserID)
	}
	if uname == "" {
		return ExternalIdentity{}, fmt.Errorf("%s 未返回有效的用户标识", prov)
	}
	dname := strings.TrimSpace(payload.Name)
	if dname == "" {
		dname = strings.TrimSpace(payload.Nick)
	}
	if dname == "" && payload.Data != nil {
		dname = strings.TrimSpace(payload.Data.Name)
	}
	if dname == "" {
		dname = uname
	}
	email := payload.Email
	if email == "" && payload.Data != nil {
		email = payload.Data.Email
	}
	return ExternalIdentity{
		Username:    uname,
		DisplayName: dname,
		Email:       email,
		Groups:      payload.Departments,
	}, nil
}

type samlResponseXML struct {
	Assertion struct {
		Conditions struct {
			NotOnOrAfter string `xml:"NotOnOrAfter,attr"`
		} `xml:"Conditions"`
		Subject struct {
			NameID string `xml:"NameID"`
		} `xml:"Subject"`
		AttributeStatement struct {
			Attributes []struct {
				Name   string   `xml:"Name,attr"`
				Values []string `xml:"AttributeValue"`
			} `xml:"Attribute"`
		} `xml:"AttributeStatement"`
	} `xml:"Assertion"`
}

// ParseSAMLResponse decodes and validates a Base64-encoded SAML 2.0 XML Response assertion.
func ParseSAMLResponse(b64Response string, groupAttr string) (ExternalIdentity, error) {
	rawXML, err := base64.StdEncoding.DecodeString(strings.TrimSpace(b64Response))
	if err != nil {
		return ExternalIdentity{}, errors.New("SAMLResponse Base64 解码失败")
	}
	var doc samlResponseXML
	if err := xml.Unmarshal(rawXML, &doc); err != nil {
		return ExternalIdentity{}, fmt.Errorf("SAML 断言 XML 解析失败: %w", err)
	}
	nameID := strings.TrimSpace(doc.Assertion.Subject.NameID)
	if nameID == "" {
		return ExternalIdentity{}, errors.New("SAML 断言缺少 Subject/NameID")
	}
	if exp := strings.TrimSpace(doc.Assertion.Conditions.NotOnOrAfter); exp != "" {
		if t, tErr := time.Parse(time.RFC3339, exp); tErr == nil && time.Now().After(t.Add(30*time.Second)) {
			return ExternalIdentity{}, errors.New("SAML 断言已过期")
		}
	}
	if groupAttr == "" {
		groupAttr = "groups"
	}
	ext := ExternalIdentity{Username: nameID, DisplayName: nameID}
	for _, attr := range doc.Assertion.AttributeStatement.Attributes {
		low := strings.ToLower(strings.TrimSpace(attr.Name))
		if len(attr.Values) == 0 {
			continue
		}
		switch {
		case low == strings.ToLower(groupAttr) || strings.HasSuffix(low, "/groups") || low == "department":
			ext.Groups = append(ext.Groups, attr.Values...)
		case low == "email" || low == "mail":
			ext.Email = strings.TrimSpace(attr.Values[0])
		case low == "displayname" || low == "cn" || low == "name":
			ext.DisplayName = strings.TrimSpace(attr.Values[0])
		}
	}
	return ext, nil
}

// LoginWithExternalIdentity provisions or loads an active external identity and issues a TokenPair.
func (s *Service) LoginWithExternalIdentity(ctx context.Context, source string, ext ExternalIdentity, mapping map[string]string, defaultRole string) (TokenPair, error) {
	u, err := s.syncExternalUser(ctx, source, ext, mapping, defaultRole)
	if err != nil {
		return TokenPair{}, err
	}
	return s.issueTokenPair(u)
}

// UpsertOrgDirectoryUser syncs one active directory user and ensures department role mapping.
func (s *Service) UpsertOrgDirectoryUser(ctx context.Context, source string, ext ExternalIdentity, mapping map[string]string, defaultRole string, allowCreate bool) (created bool, updated bool, user db.User, err error) {
	u, err := s.store.GetUserByUsername(ctx, ext.Username)
	if errors.Is(err, db.ErrNotFound) {
		if !allowCreate {
			return false, false, db.User{}, nil
		}
		createdUser, cErr := s.syncExternalUser(ctx, source, ext, mapping, defaultRole)
		if cErr != nil {
			return false, false, db.User{}, cErr
		}
		return true, false, createdUser, nil
	}
	if err != nil {
		return false, false, db.User{}, err
	}
	if !u.IsActive || u.DisplayName != ext.DisplayName || (ext.Email != "" && u.Email != ext.Email) {
		u.IsActive = true
		if ext.DisplayName != "" {
			u.DisplayName = ext.DisplayName
		}
		if ext.Email != "" {
			u.Email = ext.Email
		}
		if uErr := s.store.UpdateUser(ctx, u, nil, false); uErr != nil {
			return false, false, db.User{}, uErr
		}
		return false, true, u, nil
	}
	return false, false, u, nil
}
