package httpapi

import (
	"context"
	"errors"
	"strings"
	"unicode"

	"github.com/quesail/quesail/services/web-api/internal/db"
)

// QuesailImportGroup represents a connection group exported from Quesail Desktop.
type QuesailImportGroup struct {
	ID   string `json:"id"`
	Name string `json:"name"`
}

// QuesailImportConnection represents a sanitized (credential-free) connection exported from Quesail Desktop.
type QuesailImportConnection struct {
	ID          string `json:"id"`
	Name        string `json:"name"`
	Driver      string `json:"driver"`
	Host        string `json:"host"`
	Port        int    `json:"port"`
	Database    string `json:"database"`
	User        string `json:"user"`
	GroupID     string `json:"groupId"`
	Environment string `json:"environment"`
	ReadOnly    bool   `json:"readOnly"`
}

// QuesailImportRequest is the payload accepted by POST /api/v1/assets/import-quesail and -import-quesail CLI.
type QuesailImportRequest struct {
	Groups                       []QuesailImportGroup      `json:"groups"`
	Connections                  []QuesailImportConnection `json:"connections"`
	RewriteLocalhostToDockerHost bool                      `json:"rewriteLocalhostToDockerHost"`
}

// QuesailImportResult summarizes the idempotent import outcome.
type QuesailImportResult struct {
	ImportedProjects int `json:"importedProjects"`
	ImportedAssets   int `json:"importedAssets"`
	SkippedAssets    int `json:"skippedAssets"`
	TotalInput       int `json:"totalInput"`
}

// ImportQuesailConnections idempotently imports groups (as projects) and sanitized connections (as assets)
// into the metadata store without accepting or persisting any passwords or secret blobs.
func ImportQuesailConnections(ctx context.Context, store *db.Store, req QuesailImportRequest) (QuesailImportResult, error) {
	if store == nil {
		return QuesailImportResult{}, errors.New("metadata store is nil")
	}

	res := QuesailImportResult{
		TotalInput: len(req.Connections),
	}

	existingProjects, err := store.ListProjects(ctx, "", 0)
	if err != nil {
		return res, err
	}
	projByCode := make(map[string]db.Project, len(existingProjects))
	projByName := make(map[string]db.Project, len(existingProjects))
	for _, p := range existingProjects {
		projByCode[p.ProjCode] = p
		projByName[p.ProjName] = p
	}

	groupToProjectID := make(map[string]string, len(req.Groups))
	for _, g := range req.Groups {
		gid := strings.TrimSpace(g.ID)
		gname := strings.TrimSpace(g.Name)
		if gid == "" && gname == "" {
			continue
		}
		if gname == "" {
			gname = gid
		}
		if gid != "" {
			if existing, ok := projByCode[gid]; ok {
				groupToProjectID[gid] = existing.ID
				continue
			}
		}
		if existing, ok := projByName[gname]; ok {
			if gid != "" {
				groupToProjectID[gid] = existing.ID
			}
			continue
		}

		projCode := makeUniqueProjCode(gid, gname, projByCode)
		created, err := store.CreateProject(ctx, db.Project{
			ProjCode: projCode,
			ProjName: truncateRunes(gname, 128),
			Remark:   "Imported from Quesail Desktop",
		}, nil)
		if err != nil {
			return res, err
		}
		res.ImportedProjects++
		projByCode[created.ProjCode] = created
		projByName[created.ProjName] = created
		if gid != "" {
			groupToProjectID[gid] = created.ID
		}
	}

	ensureDefaultProjectID := func() (string, error) {
		if existing, ok := projByCode["default"]; ok {
			return existing.ID, nil
		}
		if existing, ok := projByName["默认分组"]; ok {
			return existing.ID, nil
		}
		created, err := store.CreateProject(ctx, db.Project{
			ProjCode: "default",
			ProjName: "默认分组",
			Remark:   "Imported from Quesail Desktop",
		}, nil)
		if err != nil {
			return "", err
		}
		res.ImportedProjects++
		projByCode[created.ProjCode] = created
		projByName[created.ProjName] = created
		return created.ID, nil
	}

	existingAssets, err := store.ListAssets(ctx, nil, "")
	if err != nil {
		return res, err
	}
	seenAssets := make(map[string]struct{}, len(existingAssets))
	for _, a := range existingAssets {
		seenAssets[a.ProjectID+"\x00"+a.AssetName] = struct{}{}
	}

	for _, c := range req.Connections {
		name := strings.TrimSpace(c.Name)
		if name == "" {
			continue
		}

		gid := strings.TrimSpace(c.GroupID)
		projectID := ""
		if gid != "" {
			projectID = groupToProjectID[gid]
		}
		if projectID == "" {
			var err error
			projectID, err = ensureDefaultProjectID()
			if err != nil {
				return res, err
			}
		}

		dedupKey := projectID + "\x00" + name
		if _, exists := seenAssets[dedupKey]; exists {
			res.SkippedAssets++
			continue
		}

		driverKey := strings.TrimSpace(strings.ToLower(c.Driver))
		if driverKey == "postgres" {
			driverKey = "postgresql"
		}
		assetKind := "database"
		if driverKey == "ssh" {
			assetKind = "ssh"
		}

		envTier := normalizeQuesailEnvTier(c.Environment)
		host := strings.TrimSpace(c.Host)
		if req.RewriteLocalhostToDockerHost && isLoopbackHost(host) {
			host = "host.docker.internal"
		}

		_, err := store.CreateAsset(ctx, db.Asset{
			ProjectID:  projectID,
			AssetName:  name,
			AssetKind:  assetKind,
			DriverKey:  driverKey,
			EnvTier:    envTier,
			Host:       host,
			Port:       c.Port,
			DBName:     c.Database,
			Username:   c.User,
			ReadOnly:   c.ReadOnly,
			RecEnabled: -1,
			SecretBlob: "",
			HasSecret:  false,
		})
		if err != nil {
			return res, err
		}
		seenAssets[dedupKey] = struct{}{}
		res.ImportedAssets++
	}

	return res, nil
}

func normalizeQuesailEnvTier(raw string) string {
	switch strings.TrimSpace(strings.ToLower(raw)) {
	case "dev", "test", "staging", "prod":
		return strings.TrimSpace(strings.ToLower(raw))
	default:
		return "dev"
	}
}

func isLoopbackHost(host string) bool {
	return host == "127.0.0.1" || strings.EqualFold(host, "localhost") || host == "::1"
}

func makeUniqueProjCode(gid, gname string, existing map[string]db.Project) string {
	base := strings.TrimSpace(gid)
	if base == "" {
		base = slugifyProjCode(gname)
	}
	if base == "" {
		base = "grp-" + db.NewUUIDv7()[:8]
	}
	if len(base) > 48 {
		base = base[:48]
	}
	if _, taken := existing[base]; !taken {
		return base
	}
	prefix := base
	if len(prefix) > 39 {
		prefix = prefix[:39]
	}
	for {
		candidate := prefix + "-" + db.NewUUIDv7()[:8]
		if _, taken := existing[candidate]; !taken {
			return candidate
		}
	}
}

func slugifyProjCode(s string) string {
	var b strings.Builder
	prevDash := false
	for _, r := range strings.ToLower(strings.TrimSpace(s)) {
		if (r >= 'a' && r <= 'z') || (r >= '0' && r <= '9') {
			b.WriteRune(r)
			prevDash = false
		} else if (unicode.IsSpace(r) || r == '-' || r == '_') && !prevDash && b.Len() > 0 {
			b.WriteByte('-')
			prevDash = true
		}
		if b.Len() >= 40 {
			break
		}
	}
	return strings.Trim(b.String(), "-")
}

func truncateRunes(s string, max int) string {
	if max <= 0 {
		return ""
	}
	n := 0
	for i := range s {
		if n == max {
			return s[:i]
		}
		n++
	}
	return s
}
