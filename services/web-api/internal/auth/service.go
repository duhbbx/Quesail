package auth

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"strings"
	"time"

	"github.com/golang-jwt/jwt/v5"
	"github.com/quesail/quesail/services/web-api/internal/db"
)

const (
	RefreshCookieName   = "quesail_refresh"
	ProviderSettingsKey = "auth_providers"
)

var (
	ErrInvalidCredentials = errors.New("用户名或密码错误")
	ErrAccountLocked      = errors.New("账号已因多次失败登录被临时锁定")
	ErrAccountDisabled    = errors.New("账号已被停用")
	ErrInvalidToken       = errors.New("无效或已过期的令牌")
	ErrAlreadyBootstrapped = errors.New("系统已完成初始化，禁止重复创建超级管理员")
)

// Claims represents JWT access/refresh payload.
type Claims struct {
	UserID    string `json:"uid"`
	Username  string `json:"uname"`
	TokenKind string `json:"kind"` // access | refresh
	jwt.RegisteredClaims
}

// LoginRequest covers local password, LDAP, and OIDC code callback logins.
type LoginRequest struct {
	Mode        string `json:"mode"` // local | ldap | oidc
	AuthSource  string `json:"authSource"`
	Username    string `json:"username"`
	Password    string `json:"password"`
	Code        string `json:"code"`
	RedirectURI string `json:"redirectUri"`
}

// TokenPair returns issued access and refresh JWTs alongside the authenticated user.
type TokenPair struct {
	AccessToken  string  `json:"accessToken"`
	RefreshToken string  `json:"-"`
	ExpiresInSec int64   `json:"expiresInSec"`
	User         db.User `json:"user"`
}

// Service implements bootstrap, login, token rotation, and provider configuration.
type Service struct {
	store           *db.Store
	jwtSecret       []byte
	accessTTL       time.Duration
	refreshTTL      time.Duration
	maxFailedLogins int
	lockoutDuration time.Duration
	ldap            LDAPAuthenticator
	oidc            OIDCAuthenticator
}

// NewService creates an authentication service.
func NewService(store *db.Store, jwtSecret []byte, accessTTL, refreshTTL time.Duration, maxFailed int, lockout time.Duration) *Service {
	if accessTTL <= 0 {
		accessTTL = 15 * time.Minute
	}
	if refreshTTL <= 0 {
		refreshTTL = 7 * 24 * time.Hour
	}
	if maxFailed <= 0 {
		maxFailed = 5
	}
	if lockout <= 0 {
		lockout = 15 * time.Minute
	}
	return &Service{
		store:           store,
		jwtSecret:       jwtSecret,
		accessTTL:       accessTTL,
		refreshTTL:      refreshTTL,
		maxFailedLogins: maxFailed,
		lockoutDuration: lockout,
		ldap:            SimpleLDAPAuthenticator{},
		oidc:            HTTPClientOIDCAuthenticator{},
	}
}

// SetExternalAuthenticators overrides LDAP/OIDC implementations (primarily for testing).
func (s *Service) SetExternalAuthenticators(ldap LDAPAuthenticator, oidc OIDCAuthenticator) {
	if ldap != nil {
		s.ldap = ldap
	}
	if oidc != nil {
		s.oidc = oidc
	}
}

// BootstrapSuperAdmin initializes the first super-admin when no users exist yet.
func (s *Service) BootstrapSuperAdmin(ctx context.Context, username, displayName, email, password string) (db.User, error) {
	username = strings.TrimSpace(username)
	if username == "" {
		return db.User{}, errors.New("用户名不能为空")
	}
	if displayName == "" {
		displayName = username
	}
	normEmail := strings.TrimSpace(email)
	if normEmail != "" {
		var err error
		normEmail, err = ValidateEmail(normEmail)
		if err != nil {
			return db.User{}, err
		}
	}
	if err := ValidatePasswordComplexity(password); err != nil {
		return db.User{}, err
	}
	pwHash, err := HashPassword(password)
	if err != nil {
		return db.User{}, err
	}
	u, err := s.store.BootstrapSuperAdmin(ctx, username, displayName, normEmail, pwHash)
	if errors.Is(err, db.ErrConflict) {
		return db.User{}, ErrAlreadyBootstrapped
	}
	return u, err
}

// ChangePassword verifies oldPassword, validates complexity of newPassword, clears MustResetPw, and rotates tokens.
func (s *Service) ChangePassword(ctx context.Context, userID, oldPassword, newPassword string) (TokenPair, error) {
	u, err := s.store.GetUserByID(ctx, userID)
	if err != nil {
		return TokenPair{}, err
	}
	if !u.IsActive {
		return TokenPair{}, ErrAccountDisabled
	}
	if u.AuthSource != "" && u.AuthSource != "local" && u.PwHash == "" {
		return TokenPair{}, errors.New("外部身份源账号不支持在本地修改密码")
	}
	if u.PwHash == "" {
		return TokenPair{}, errors.New("当前账号未配置本地密码")
	}
	ok, err := VerifyPassword(oldPassword, u.PwHash)
	if err != nil || !ok {
		return TokenPair{}, errors.New("当前密码不正确")
	}
	if newPassword == oldPassword {
		return TokenPair{}, errors.New("新密码不能与当前密码相同")
	}
	if err := ValidatePasswordComplexity(newPassword); err != nil {
		return TokenPair{}, err
	}
	h, err := HashPassword(newPassword)
	if err != nil {
		return TokenPair{}, err
	}
	u.PwHash = h
	u.MustResetPw = false
	u.FailAttempts = 0
	u.LockedUntilMs = 0
	if err := s.store.UpdateUser(ctx, u, nil, false); err != nil {
		return TokenPair{}, err
	}
	return s.issueTokenPair(u)
}

// Login authenticates local, LDAP, or OIDC users and issues access + refresh tokens.
func (s *Service) Login(ctx context.Context, req LoginRequest) (TokenPair, error) {
	if strings.TrimSpace(req.Mode) == "" && strings.TrimSpace(req.AuthSource) != "" {
		req.Mode = req.AuthSource
	}
	mode := strings.ToLower(strings.TrimSpace(req.Mode))
	if mode == "" {
		mode = "local"
	}

	var u db.User
	var err error
	switch mode {
	case "local":
		u, err = s.loginLocal(ctx, strings.TrimSpace(req.Username), req.Password)
	case "ldap":
		u, err = s.loginLDAP(ctx, strings.TrimSpace(req.Username), req.Password)
	case "oidc":
		u, err = s.loginOIDC(ctx, req.Code, req.RedirectURI)
	default:
		return TokenPair{}, fmt.Errorf("unsupported login mode: %s", mode)
	}
	if err != nil {
		return TokenPair{}, err
	}
	return s.issueTokenPair(u)
}

func (s *Service) loginLocal(ctx context.Context, username, password string) (db.User, error) {
	if username == "" || password == "" {
		return db.User{}, ErrInvalidCredentials
	}
	u, err := s.store.GetUserByUsername(ctx, username)
	if errors.Is(err, db.ErrNotFound) {
		return db.User{}, ErrInvalidCredentials
	}
	if err != nil {
		return db.User{}, err
	}
	if !u.IsActive {
		return db.User{}, ErrAccountDisabled
	}
	now := time.Now().UnixMilli()
	if u.LockedUntilMs > now {
		return db.User{}, ErrAccountLocked
	}
	if u.PwHash == "" {
		return db.User{}, ErrInvalidCredentials
	}
	ok, err := VerifyPassword(password, u.PwHash)
	if err != nil || !ok {
		_, _, _ = s.store.RecordLoginFailure(ctx, u.ID, s.maxFailedLogins, s.lockoutDuration.Milliseconds())
		return db.User{}, ErrInvalidCredentials
	}
	if u.FailAttempts > 0 || u.LockedUntilMs > 0 {
		_ = s.store.ResetLoginFailures(ctx, u.ID)
		u.FailAttempts = 0
		u.LockedUntilMs = 0
	}
	return u, nil
}

func (s *Service) loginLDAP(ctx context.Context, username, password string) (db.User, error) {
	cfg, err := s.GetProviderConfig(ctx)
	if err != nil {
		return db.User{}, err
	}
	ext, err := s.ldap.Authenticate(ctx, cfg.LDAP, username, password)
	if err != nil {
		return db.User{}, err
	}
	return s.syncExternalUser(ctx, "ldap", ext, cfg.LDAP.RoleMapping, cfg.LDAP.DefaultRole)
}

func (s *Service) loginOIDC(ctx context.Context, code, redirectURI string) (db.User, error) {
	cfg, err := s.GetProviderConfig(ctx)
	if err != nil {
		return db.User{}, err
	}
	ext, err := s.oidc.ExchangeCode(ctx, cfg.OIDC, code, redirectURI)
	if err != nil {
		return db.User{}, err
	}
	return s.syncExternalUser(ctx, "oidc", ext, cfg.OIDC.RoleMapping, cfg.OIDC.DefaultRole)
}

func (s *Service) syncExternalUser(ctx context.Context, source string, ext ExternalIdentity, mapping map[string]string, defaultRole string) (db.User, error) {
	u, err := s.store.GetUserByUsername(ctx, ext.Username)
	if err == nil {
		if !u.IsActive {
			return db.User{}, ErrAccountDisabled
		}
		return u, nil
	}
	if !errors.Is(err, db.ErrNotFound) {
		return db.User{}, err
	}

	roleCodes := map[string]bool{}
	for _, g := range ext.Groups {
		if rc, ok := mapping[g]; ok && rc != "" {
			roleCodes[rc] = true
		}
	}
	if len(roleCodes) == 0 && defaultRole != "" {
		roleCodes[defaultRole] = true
	}
	if len(roleCodes) == 0 {
		roleCodes["developer"] = true
	}
	var roleIDs []string
	for rc := range roleCodes {
		r, err := s.store.GetRoleByCode(ctx, rc)
		if err == nil {
			roleIDs = append(roleIDs, r.ID)
		}
	}

	return s.store.CreateUser(ctx, db.User{
		Username:    ext.Username,
		DisplayName: ext.DisplayName,
		Email:       ext.Email,
		AuthSource:  source,
		IsActive:    true,
	}, roleIDs)
}

// Refresh validates a refresh token and rotates a new access+refresh token pair.
func (s *Service) Refresh(ctx context.Context, refreshToken string) (TokenPair, error) {
	claims, err := s.parseToken(refreshToken, "refresh")
	if err != nil {
		return TokenPair{}, err
	}
	u, err := s.store.GetUserByID(ctx, claims.UserID)
	if err != nil {
		return TokenPair{}, ErrInvalidToken
	}
	if !u.IsActive {
		return TokenPair{}, ErrAccountDisabled
	}
	return s.issueTokenPair(u)
}

// ParseAccessToken validates a bearer JWT access token and returns its claims.
func (s *Service) ParseAccessToken(tokenStr string) (Claims, error) {
	return s.parseToken(tokenStr, "access")
}

func (s *Service) parseToken(tokenStr, expectedKind string) (Claims, error) {
	var claims Claims
	tok, err := jwt.ParseWithClaims(tokenStr, &claims, func(token *jwt.Token) (any, error) {
		if _, ok := token.Method.(*jwt.SigningMethodHMAC); !ok {
			return nil, ErrInvalidToken
		}
		return s.jwtSecret, nil
	})
	if err != nil || !tok.Valid || claims.TokenKind != expectedKind || claims.UserID == "" {
		return Claims{}, ErrInvalidToken
	}
	return claims, nil
}

func (s *Service) issueTokenPair(u db.User) (TokenPair, error) {
	now := time.Now()
	accessClaims := Claims{
		UserID:    u.ID,
		Username:  u.Username,
		TokenKind: "access",
		RegisteredClaims: jwt.RegisteredClaims{
			Subject:   u.ID,
			IssuedAt:  jwt.NewNumericDate(now),
			ExpiresAt: jwt.NewNumericDate(now.Add(s.accessTTL)),
		},
	}
	accessStr, err := jwt.NewWithClaims(jwt.SigningMethodHS256, accessClaims).SignedString(s.jwtSecret)
	if err != nil {
		return TokenPair{}, err
	}

	refreshClaims := Claims{
		UserID:    u.ID,
		Username:  u.Username,
		TokenKind: "refresh",
		RegisteredClaims: jwt.RegisteredClaims{
			Subject:   u.ID,
			IssuedAt:  jwt.NewNumericDate(now),
			ExpiresAt: jwt.NewNumericDate(now.Add(s.refreshTTL)),
		},
	}
	refreshStr, err := jwt.NewWithClaims(jwt.SigningMethodHS256, refreshClaims).SignedString(s.jwtSecret)
	if err != nil {
		return TokenPair{}, err
	}

	return TokenPair{
		AccessToken:  accessStr,
		RefreshToken: refreshStr,
		ExpiresInSec: int64(s.accessTTL.Seconds()),
		User:         u,
	}, nil
}

// SetRefreshCookie writes the HttpOnly refresh cookie onto an HTTP response.
func (s *Service) SetRefreshCookie(w http.ResponseWriter, refreshToken string, secure bool) {
	http.SetCookie(w, &http.Cookie{
		Name:     RefreshCookieName,
		Value:    refreshToken,
		Path:     "/api/v1/auth",
		HttpOnly: true,
		Secure:   secure,
		SameSite: http.SameSiteLaxMode,
		MaxAge:   int(s.refreshTTL.Seconds()),
	})
}

// GetProviderConfig loads LDAP/OIDC provider configuration from sys_setting.
func (s *Service) GetProviderConfig(ctx context.Context) (ProviderConfig, error) {
	raw, err := s.store.GetSetting(ctx, ProviderSettingsKey)
	if errors.Is(err, db.ErrNotFound) {
		return ProviderConfig{}, nil
	}
	if err != nil {
		return ProviderConfig{}, err
	}
	var cfg ProviderConfig
	if err := json.Unmarshal([]byte(raw), &cfg); err != nil {
		return ProviderConfig{}, err
	}
	return cfg, nil
}

// SaveProviderConfig persists LDAP/OIDC provider configuration into sys_setting.
func (s *Service) SaveProviderConfig(ctx context.Context, cfg ProviderConfig) error {
	raw, err := json.Marshal(cfg)
	if err != nil {
		return err
	}
	return s.store.SetSetting(ctx, ProviderSettingsKey, string(raw))
}
