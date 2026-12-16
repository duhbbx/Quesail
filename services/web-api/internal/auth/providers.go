package auth

import (
	"context"
	"crypto/tls"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"strings"
	"time"
)

// ExternalIdentity represents an authenticated identity returned by LDAP or OIDC.
type ExternalIdentity struct {
	Username    string
	DisplayName string
	Email       string
	Groups      []string
}

// LDAPConfig stores enterprise LDAP/AD connection & group-to-role mapping configuration.
type LDAPConfig struct {
	Enabled      bool              `json:"enabled"`
	Host         string            `json:"host"`
	Port         int               `json:"port"`
	UseTLS       bool              `json:"useTls"`
	BaseDN       string            `json:"baseDn"`
	BindUserFmt  string            `json:"bindUserFmt"` // e.g. "uid=%s,ou=users,dc=corp,dc=local" or "%s@corp.local"
	RoleMapping  map[string]string `json:"roleMapping"` // external group -> internal role_code
	DefaultRole  string            `json:"defaultRole"`
}

// OIDCConfig stores enterprise OIDC / OAuth2 configuration.
type OIDCConfig struct {
	Enabled       bool              `json:"enabled"`
	Issuer        string            `json:"issuer"`
	ClientID      string            `json:"clientId"`
	ClientSecret  string            `json:"clientSecret,omitempty"`
	TokenEndpoint string            `json:"tokenEndpoint"`
	UserInfoURL   string            `json:"userInfoUrl"`
	RedirectURI   string            `json:"redirectUri"`
	RoleMapping   map[string]string `json:"roleMapping"`
	DefaultRole   string            `json:"defaultRole"`
}

// ProviderConfig combines LDAP and OIDC settings persisted in sys_setting.
type ProviderConfig struct {
	LDAP LDAPConfig `json:"ldap"`
	OIDC OIDCConfig `json:"oidc"`
}

// LDAPAuthenticator verifies credentials against an LDAP/AD directory.
type LDAPAuthenticator interface {
	Authenticate(ctx context.Context, cfg LDAPConfig, username, password string) (ExternalIdentity, error)
}

// OIDCAuthenticator exchanges an authorization code / token with an OIDC IdP.
type OIDCAuthenticator interface {
	ExchangeCode(ctx context.Context, cfg OIDCConfig, code, redirectURI string) (ExternalIdentity, error)
}

// SimpleLDAPAuthenticator performs a lightweight TCP/TLS LDAPv3 Simple Bind check (RFC 4511).
type SimpleLDAPAuthenticator struct{}

// Authenticate executes an LDAPv3 Simple Bind over TCP or TLS using pure Go ASN.1 BER framing.
func (SimpleLDAPAuthenticator) Authenticate(ctx context.Context, cfg LDAPConfig, username, password string) (ExternalIdentity, error) {
	if !cfg.Enabled || cfg.Host == "" {
		return ExternalIdentity{}, errors.New("LDAP authentication is not configured")
	}
	if password == "" {
		return ExternalIdentity{}, errors.New("password required for LDAP bind")
	}
	port := cfg.Port
	if port <= 0 {
		if cfg.UseTLS {
			port = 636
		} else {
			port = 389
		}
	}
	addr := net.JoinHostPort(cfg.Host, fmt.Sprintf("%d", port))
	dialer := &net.Dialer{Timeout: 5 * time.Second}
	var conn net.Conn
	var err error
	if cfg.UseTLS {
		conn, err = tls.DialWithDialer(dialer, "tcp", addr, &tls.Config{ServerName: cfg.Host, MinVersion: tls.VersionTLS12})
	} else {
		conn, err = dialer.DialContext(ctx, "tcp", addr)
	}
	if err != nil {
		return ExternalIdentity{}, fmt.Errorf("connect ldap %s: %w", addr, err)
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(5 * time.Second))

	bindDN := username
	if cfg.BindUserFmt != "" && strings.Contains(cfg.BindUserFmt, "%s") {
		bindDN = fmt.Sprintf(cfg.BindUserFmt, username)
	} else if cfg.BaseDN != "" && !strings.Contains(username, "=") && !strings.Contains(username, "@") {
		bindDN = fmt.Sprintf("uid=%s,%s", username, cfg.BaseDN)
	}

	req := buildLDAPSimpleBindPacket(1, bindDN, password)
	if _, err := conn.Write(req); err != nil {
		return ExternalIdentity{}, fmt.Errorf("ldap write bind: %w", err)
	}
	resp := make([]byte, 512)
	n, err := conn.Read(resp)
	if err != nil || n < 7 {
		return ExternalIdentity{}, fmt.Errorf("ldap read bind response: %w", err)
	}
	if !parseLDAPBindSuccess(resp[:n]) {
		return ExternalIdentity{}, errors.New("invalid LDAP credentials")
	}
	return ExternalIdentity{
		Username:    username,
		DisplayName: username,
	}, nil
}

// buildLDAPSimpleBindPacket constructs a minimal BER-encoded LDAPv3 BindRequest (messageID=1).
func buildLDAPSimpleBindPacket(msgID byte, dn, password string) []byte {
	dnBytes := []byte(dn)
	pwBytes := []byte(password)

	// BindRequest ::= [APPLICATION 0] SEQUENCE { version INTEGER(3), name OCTET STRING, auth [0] OCTET STRING }
	var body []byte
	body = append(body, 0x02, 0x01, 0x03) // version = 3
	body = append(body, berTLV(0x04, dnBytes)...)
	body = append(body, berTLV(0x80, pwBytes)...) // context-specific primitive [0] simple auth

	bindReq := berTLV(0x60, body)
	var msg []byte
	msg = append(msg, 0x02, 0x01, msgID)
	msg = append(msg, bindReq...)
	return berTLV(0x30, msg)
}

func berTLV(tag byte, content []byte) []byte {
	l := len(content)
	var hdr []byte
	hdr = append(hdr, tag)
	switch {
	case l < 128:
		hdr = append(hdr, byte(l))
	case l < 256:
		hdr = append(hdr, 0x81, byte(l))
	default:
		hdr = append(hdr, 0x82, byte(l>>8), byte(l))
	}
	return append(hdr, content...)
}

func parseLDAPBindSuccess(pkt []byte) bool {
	// Look for BindResponse [APPLICATION 1] (0x61) containing ENUMERATED 0x0a 0x01 0x00 (success).
	for i := 0; i+4 < len(pkt); i++ {
		if pkt[i] == 0x61 {
			for j := i + 2; j+2 < len(pkt); j++ {
				if pkt[j] == 0x0a && pkt[j+1] == 0x01 {
					return pkt[j+2] == 0x00
				}
			}
		}
	}
	return false
}

// HTTPClientOIDCAuthenticator exchanges an OAuth2/OIDC code against configured token & userinfo endpoints.
type HTTPClientOIDCAuthenticator struct {
	Client *http.Client
}

// ExchangeCode exchanges an authorization code for user claims.
func (h HTTPClientOIDCAuthenticator) ExchangeCode(ctx context.Context, cfg OIDCConfig, code, redirectURI string) (ExternalIdentity, error) {
	if !cfg.Enabled || cfg.TokenEndpoint == "" || cfg.UserInfoURL == "" {
		return ExternalIdentity{}, errors.New("OIDC authentication is not configured")
	}
	client := h.Client
	if client == nil {
		client = &http.Client{Timeout: 8 * time.Second}
	}
	if redirectURI == "" {
		redirectURI = cfg.RedirectURI
	}

	form := url.Values{
		"grant_type":   {"authorization_code"},
		"code":         {code},
		"redirect_uri": {redirectURI},
		"client_id":    {cfg.ClientID},
	}
	if cfg.ClientSecret != "" {
		form.Set("client_secret", cfg.ClientSecret)
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodPost, cfg.TokenEndpoint, strings.NewReader(form.Encode()))
	if err != nil {
		return ExternalIdentity{}, err
	}
	req.Header.Set("Content-Type", "application/x-www-form-urlencoded")
	resp, err := client.Do(req)
	if err != nil {
		return ExternalIdentity{}, fmt.Errorf("oidc token request: %w", err)
	}
	defer resp.Body.Close()
	body, _ := io.ReadAll(io.LimitReader(resp.Body, 1<<20))
	if resp.StatusCode >= 300 {
		return ExternalIdentity{}, fmt.Errorf("oidc token exchange status %d", resp.StatusCode)
	}
	var tokenResp struct {
		AccessToken string `json:"access_token"`
	}
	if err := json.Unmarshal(body, &tokenResp); err != nil || tokenResp.AccessToken == "" {
		return ExternalIdentity{}, errors.New("oidc token response missing access_token")
	}

	uiReq, err := http.NewRequestWithContext(ctx, http.MethodGet, cfg.UserInfoURL, nil)
	if err != nil {
		return ExternalIdentity{}, err
	}
	uiReq.Header.Set("Authorization", "Bearer "+tokenResp.AccessToken)
	uiResp, err := client.Do(uiReq)
	if err != nil {
		return ExternalIdentity{}, fmt.Errorf("oidc userinfo request: %w", err)
	}
	defer uiResp.Body.Close()
	uiBody, _ := io.ReadAll(io.LimitReader(uiResp.Body, 1<<20))
	if uiResp.StatusCode >= 300 {
		return ExternalIdentity{}, fmt.Errorf("oidc userinfo status %d", uiResp.StatusCode)
	}
	var claims struct {
		Sub               string   `json:"sub"`
		PreferredUsername string   `json:"preferred_username"`
		Name              string   `json:"name"`
		Email             string   `json:"email"`
		Groups            []string `json:"groups"`
	}
	if err := json.Unmarshal(uiBody, &claims); err != nil {
		return ExternalIdentity{}, err
	}
	uname := claims.PreferredUsername
	if uname == "" {
		uname = claims.Email
	}
	if uname == "" {
		uname = claims.Sub
	}
	if uname == "" {
		return ExternalIdentity{}, errors.New("oidc userinfo missing username/sub")
	}
	dname := claims.Name
	if dname == "" {
		dname = uname
	}
	return ExternalIdentity{
		Username:    uname,
		DisplayName: dname,
		Email:       claims.Email,
		Groups:      claims.Groups,
	}, nil
}
