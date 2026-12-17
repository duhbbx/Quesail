package auth

import (
	"context"
	"errors"
	"path/filepath"
	"testing"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
)

type mockLDAP struct {
	id  ExternalIdentity
	err error
}

func (m mockLDAP) Authenticate(_ context.Context, _ LDAPConfig, _ string, _ string) (ExternalIdentity, error) {
	return m.id, m.err
}

type mockOIDC struct {
	id  ExternalIdentity
	err error
}

func (m mockOIDC) ExchangeCode(_ context.Context, _ OIDCConfig, _, _ string) (ExternalIdentity, error) {
	return m.id, m.err
}

func TestArgon2idAndAuthFlow(t *testing.T) {
	ctx := context.Background()
	st, err := db.Open(ctx, "sqlite", filepath.Join(t.TempDir(), "auth.db"))
	if err != nil {
		t.Fatalf("Open: %v", err)
	}
	defer st.Close()

	svc := NewService(st, []byte("test-jwt-secret-32bytes-long-123"), 15*time.Minute, 24*time.Hour, 3, time.Minute)

	// Bootstrap superadmin.
	admin, err := svc.BootstrapSuperAdmin(ctx, "rootadmin", "Root Admin", "root@quesail.io", "Str0ngPass!")
	if err != nil {
		t.Fatalf("BootstrapSuperAdmin: %v", err)
	}
	if admin.PwHash == "" {
		t.Fatalf("expected non-empty Argon2id hash")
	}

	// Second bootstrap fails.
	if _, err := svc.BootstrapSuperAdmin(ctx, "other", "Other", "", "Str0ngPass!"); !errors.Is(err, ErrAlreadyBootstrapped) {
		t.Fatalf("expected ErrAlreadyBootstrapped, got %v", err)
	}

	// Successful login + token validation + refresh rotation.
	pair, err := svc.Login(ctx, LoginRequest{Mode: "local", Username: "rootadmin", Password: "Str0ngPass!"})
	if err != nil {
		t.Fatalf("Login: %v", err)
	}
	claims, err := svc.ParseAccessToken(pair.AccessToken)
	if err != nil || claims.UserID != admin.ID {
		t.Fatalf("ParseAccessToken: claims=%+v err=%v", claims, err)
	}
	refreshed, err := svc.Refresh(ctx, pair.RefreshToken)
	if err != nil || refreshed.User.ID != admin.ID {
		t.Fatalf("Refresh: %v", err)
	}

	// Brute-force lockout after 3 wrong attempts.
	for i := 0; i < 3; i++ {
		_, err := svc.Login(ctx, LoginRequest{Mode: "local", Username: "rootadmin", Password: "WrongPassword1"})
		if !errors.Is(err, ErrInvalidCredentials) {
			t.Fatalf("attempt %d: expected ErrInvalidCredentials, got %v", i, err)
		}
	}
	if _, err := svc.Login(ctx, LoginRequest{Mode: "local", Username: "rootadmin", Password: "Str0ngPass!"}); !errors.Is(err, ErrAccountLocked) {
		t.Fatalf("expected ErrAccountLocked after 3 failures, got %v", err)
	}

	// LDAP + OIDC provisioning with role mapping.
	svc.SetExternalAuthenticators(
		mockLDAP{id: ExternalIdentity{Username: "ldap_alice", DisplayName: "Alice", Email: "alice@corp.io", Groups: []string{"db_admins"}}},
		mockOIDC{id: ExternalIdentity{Username: "oidc_bob", DisplayName: "Bob", Email: "bob@corp.io", Groups: []string{"sec_audit"}}},
	)
	if err := svc.SaveProviderConfig(ctx, ProviderConfig{
		LDAP: LDAPConfig{Enabled: true, RoleMapping: map[string]string{"db_admins": "dba"}},
		OIDC: OIDCConfig{Enabled: true, RoleMapping: map[string]string{"sec_audit": "auditor"}},
	}); err != nil {
		t.Fatalf("SaveProviderConfig: %v", err)
	}

	ldapPair, err := svc.Login(ctx, LoginRequest{Mode: "ldap", Username: "ldap_alice", Password: "ok"})
	if err != nil || ldapPair.User.AuthSource != "ldap" {
		t.Fatalf("LDAP login failed: %v", err)
	}
	roles, _ := st.ListUserRoles(ctx, ldapPair.User.ID)
	if len(roles) != 1 || roles[0].RoleCode != "dba" {
		t.Fatalf("expected mapped dba role, got %+v", roles)
	}

	oidcPair, err := svc.Login(ctx, LoginRequest{Mode: "oidc", Code: "auth-code-1"})
	if err != nil || oidcPair.User.AuthSource != "oidc" {
		t.Fatalf("OIDC login failed: %v", err)
	}
	rolesBob, _ := st.ListUserRoles(ctx, oidcPair.User.ID)
	if len(rolesBob) != 1 || rolesBob[0].RoleCode != "auditor" {
		t.Fatalf("expected mapped auditor role, got %+v", rolesBob)
	}

	// Verify strong password complexity & generator & email validation.
	for _, weak := range []string{"short1!", "onlylowercaseletters", "123456789012", "Abcd1234"} {
		if err := ValidatePasswordComplexity(weak); err == nil {
			t.Fatalf("expected weak password %q to be rejected", weak)
		}
	}
	genPw, err := GenerateComplexInitialPassword(16)
	if err != nil {
		t.Fatalf("GenerateComplexInitialPassword: %v", err)
	}
	if len(genPw) != 16 {
		t.Fatalf("expected length 16, got %d", len(genPw))
	}
	if err := ValidatePasswordComplexity(genPw); err != nil {
		t.Fatalf("expected generated password %q to pass complexity: %v", genPw, err)
	}
	if norm, err := ValidateEmail("  User@Example.COM "); err != nil || norm != "user@example.com" {
		t.Fatalf("expected normalized email, got %q err=%v", norm, err)
	}
	if _, err := ValidateEmail("invalid-email"); err == nil {
		t.Fatalf("expected invalid-email to be rejected")
	}

	// Create local user with MustResetPw=true and verify ChangePassword flow.
	devRole, _ := st.GetRoleByCode(ctx, "developer")
	pwHash, _ := HashPassword(genPw)
	newUser, err := st.CreateUser(ctx, db.User{
		Username:    "mustchange_user",
		DisplayName: "Must Change",
		Email:       "mustchange@example.com",
		PwHash:      pwHash,
		AuthSource:  "local",
		IsActive:    true,
		MustResetPw: true,
	}, []string{devRole.ID})
	if err != nil {
		t.Fatalf("CreateUser: %v", err)
	}
	if _, err := svc.ChangePassword(ctx, newUser.ID, "WrongOld123!", "NewStr0ng!Pass"); err == nil {
		t.Fatalf("expected wrong old password to fail")
	}
	if _, err := svc.ChangePassword(ctx, newUser.ID, genPw, genPw); err == nil {
		t.Fatalf("expected same new password to fail")
	}
	changedPair, err := svc.ChangePassword(ctx, newUser.ID, genPw, "NewStr0ng!Pass2026")
	if err != nil {
		t.Fatalf("ChangePassword: %v", err)
	}
	if changedPair.User.MustResetPw {
		t.Fatalf("expected MustResetPw=false after ChangePassword")
	}
}
