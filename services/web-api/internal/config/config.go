// Package config loads and validates runtime configuration for quesail-web.
package config

import (
	"crypto/rand"
	"encoding/base64"
	"encoding/hex"
	"errors"
	"flag"
	"fmt"
	"os"
	"strconv"
	"strings"
	"time"
)

// Config holds all configuration options for the Quesail Go control plane.
type Config struct {
	ListenAddr       string
	DBDriver         string
	DBDSN            string
	MasterKey        []byte
	PrevMasterKey    []byte
	JWTSecret        []byte
	AccessTokenTTL   time.Duration
	RefreshTokenTTL  time.Duration
	WorkerSocket     string
	WorkerBin        string
	RecordingsDir    string
	RecordingMaxByte int64
	RecordingTTLDays int
	DriversDir       string
	WebDir           string
	EmbedUI          bool
	CookieSecure     bool
	MaxFailedLogins  int
	LockoutDuration  time.Duration
	ImportQuesail    string
	ProxyPGAddr      string
	ProxyMySQLAddr   string
	ProxyRedisAddr   string
	RedisAddr        string
	RedisPassword    string
	RedisChannel     string
	StorageBackend   string // local | s3
	S3Endpoint       string
	S3Region         string
	S3Bucket         string
	S3AccessKey      string
	S3SecretKey      string
	S3Prefix         string
	S3PathStyle      bool
	GuacdAddr        string
}

// Default returns a Config populated from environment variables and sensible defaults.
func Default() Config {
	return Config{
		ListenAddr:       envOr("QUESAIL_LISTEN", ":8080"),
		DBDriver:         strings.ToLower(envOr("QUESAIL_DB_DRIVER", "sqlite")),
		DBDSN:            envOr("QUESAIL_DB_DSN", "./data/quesail.db"),
		WorkerSocket:     envOr("QUESAIL_WORKER_SOCKET", "/run/quesail/worker.sock"),
		WorkerBin:        os.Getenv("QUESAIL_WORKER_BIN"),
		RecordingsDir:    envOr("QUESAIL_RECORDINGS_DIR", "./data/recordings"),
		RecordingMaxByte: envInt64("QUESAIL_RECORDING_MAX_BYTES", 50*1024*1024),
		RecordingTTLDays: envInt("QUESAIL_RECORDING_TTL_DAYS", 90),
		DriversDir:       envOr("QUESAIL_DRIVERS_DIR", "./data/drivers"),
		WebDir:           os.Getenv("QUESAIL_WEB_DIR"),
		EmbedUI:          envBool("QUESAIL_EMBED_UI", false),
		CookieSecure:     envBool("QUESAIL_COOKIE_SECURE", false),
		AccessTokenTTL:   15 * time.Minute,
		RefreshTokenTTL:  7 * 24 * time.Hour,
		MaxFailedLogins:  envInt("QUESAIL_MAX_FAILED_LOGINS", 5),
		LockoutDuration:  15 * time.Minute,
		ProxyPGAddr:      envOr("QUESAIL_PROXY_PG_ADDR", ":15432"),
		ProxyMySQLAddr:   envOr("QUESAIL_PROXY_MYSQL_ADDR", ":13306"),
		ProxyRedisAddr:   envOr("QUESAIL_PROXY_REDIS_ADDR", ":16379"),
		RedisAddr:        strings.TrimSpace(os.Getenv("QUESAIL_REDIS_ADDR")),
		RedisPassword:    os.Getenv("QUESAIL_REDIS_PASSWORD"),
		RedisChannel:     envOr("QUESAIL_REDIS_CHANNEL", "quesail:events"),
		StorageBackend:   strings.ToLower(envOr("QUESAIL_STORAGE_BACKEND", "local")),
		S3Endpoint:       strings.TrimSpace(os.Getenv("QUESAIL_S3_ENDPOINT")),
		S3Region:         envOr("QUESAIL_S3_REGION", "us-east-1"),
		S3Bucket:         strings.TrimSpace(os.Getenv("QUESAIL_S3_BUCKET")),
		S3AccessKey:      strings.TrimSpace(os.Getenv("QUESAIL_S3_ACCESS_KEY")),
		S3SecretKey:      strings.TrimSpace(os.Getenv("QUESAIL_S3_SECRET_KEY")),
		S3Prefix:         strings.Trim(strings.TrimSpace(os.Getenv("QUESAIL_S3_PREFIX")), "/"),
		S3PathStyle:      envBool("QUESAIL_S3_PATH_STYLE", true),
		GuacdAddr:        envOr("QUESAIL_GUACD_ADDR", "127.0.0.1:4822"),
	}
}

// ParseFlags binds CLI flags onto a Config and parses args.
func ParseFlags(args []string) (Config, error) {
	cfg := Default()
	fs := flag.NewFlagSet("quesail-web", flag.ContinueOnError)
	var masterKeyInput string
	var masterKeyFile string
	var prevKeyInput string
	var jwtSecretInput string

	fs.StringVar(&cfg.ListenAddr, "listen", cfg.ListenAddr, "HTTP listen address")
	fs.StringVar(&cfg.DBDriver, "db-driver", cfg.DBDriver, "Metadata DB driver (sqlite|mysql|postgres|oracle)")
	fs.StringVar(&cfg.DBDSN, "db-dsn", cfg.DBDSN, "Metadata DB DSN")
	fs.StringVar(&masterKeyInput, "master-key", os.Getenv("QUESAIL_MASTER_KEY"), "32-byte AES-256-GCM master key (hex or base64)")
	fs.StringVar(&masterKeyFile, "master-key-file", os.Getenv("QUESAIL_MASTER_KEY_FILE"), "Path to file containing 32-byte master key")
	fs.StringVar(&prevKeyInput, "prev-master-key", os.Getenv("QUESAIL_PREV_MASTER_KEY"), "Optional previous master key for secret rotation")
	fs.StringVar(&jwtSecretInput, "jwt-secret", os.Getenv("QUESAIL_JWT_SECRET"), "HMAC-SHA256 secret for JWT tokens")
	fs.StringVar(&cfg.WorkerSocket, "worker-socket", cfg.WorkerSocket, "Unix domain socket path for quesail-worker")
	fs.StringVar(&cfg.WorkerBin, "worker-bin", cfg.WorkerBin, "Optional path to quesail-worker binary for supervision")
	fs.StringVar(&cfg.RecordingsDir, "recordings-dir", cfg.RecordingsDir, "Directory for SSH asciinema .cast.gz recordings")
	fs.Int64Var(&cfg.RecordingMaxByte, "recording-max-bytes", cfg.RecordingMaxByte, "Per-session SSH recording max bytes")
	fs.IntVar(&cfg.RecordingTTLDays, "recording-ttl-days", cfg.RecordingTTLDays, "SSH recording retention days")
	fs.StringVar(&cfg.DriversDir, "drivers-dir", cfg.DriversDir, "Directory for managed and vendor JDBC driver JARs")
	fs.StringVar(&cfg.WebDir, "web-dir", cfg.WebDir, "Directory containing built SPA static files")
	fs.BoolVar(&cfg.EmbedUI, "embed-ui", cfg.EmbedUI, "Serve embedded SPA static files (requires embed_ui build tag)")
	fs.BoolVar(&cfg.CookieSecure, "cookie-secure", cfg.CookieSecure, "Set Secure flag on refresh cookies")
	fs.StringVar(&cfg.ImportQuesail, "import-quesail", "", "Import sanitized Quesail connections JSON file ('-' for stdin) and exit")
	fs.StringVar(&cfg.ProxyPGAddr, "proxy-pg-addr", cfg.ProxyPGAddr, "Wire Proxy PostgreSQL listen address (empty to disable)")
	fs.StringVar(&cfg.ProxyMySQLAddr, "proxy-mysql-addr", cfg.ProxyMySQLAddr, "Wire Proxy MySQL listen address (empty to disable)")
	fs.StringVar(&cfg.ProxyRedisAddr, "proxy-redis-addr", cfg.ProxyRedisAddr, "Wire Proxy Redis listen address (empty to disable)")
	fs.StringVar(&cfg.RedisAddr, "redis-addr", cfg.RedisAddr, "Optional Redis address for cross-replica SSE/event PubSub")
	fs.StringVar(&cfg.RedisChannel, "redis-channel", cfg.RedisChannel, "Redis PubSub channel for cross-replica events")
	fs.StringVar(&cfg.StorageBackend, "storage-backend", cfg.StorageBackend, "Artifact/recording storage backend (local|s3)")
	fs.StringVar(&cfg.S3Endpoint, "s3-endpoint", cfg.S3Endpoint, "S3/MinIO/OSS endpoint URL")
	fs.StringVar(&cfg.S3Region, "s3-region", cfg.S3Region, "S3 signing region")
	fs.StringVar(&cfg.S3Bucket, "s3-bucket", cfg.S3Bucket, "S3 bucket name")
	fs.StringVar(&cfg.GuacdAddr, "guacd-addr", cfg.GuacdAddr, "Apache guacd daemon address for RDP/VNC bastion proxy")

	if err := fs.Parse(args); err != nil {
		return Config{}, err
	}
	cfg.DBDriver = strings.ToLower(strings.TrimSpace(cfg.DBDriver))
	switch cfg.DBDriver {
	case "sqlite", "mysql", "postgres", "postgresql", "oracle":
		if cfg.DBDriver == "postgresql" {
			cfg.DBDriver = "postgres"
		}
	default:
		return Config{}, fmt.Errorf("unsupported db-driver %q (expected sqlite|mysql|postgres|oracle)", cfg.DBDriver)
	}

	if masterKeyInput == "" && masterKeyFile != "" {
		raw, err := os.ReadFile(masterKeyFile)
		if err != nil {
			return Config{}, fmt.Errorf("read master-key-file: %w", err)
		}
		masterKeyInput = strings.TrimSpace(string(raw))
	}
	if masterKeyInput != "" {
		k, err := DecodeKey32(masterKeyInput)
		if err != nil {
			return Config{}, fmt.Errorf("invalid master key: %w", err)
		}
		cfg.MasterKey = k
	} else {
		// Auto-generate ephemeral 32-byte key in dev/trial mode when omitted.
		buf := make([]byte, 32)
		if _, err := rand.Read(buf); err != nil {
			return Config{}, err
		}
		cfg.MasterKey = buf
	}

	if prevKeyInput != "" {
		k, err := DecodeKey32(prevKeyInput)
		if err != nil {
			return Config{}, fmt.Errorf("invalid prev master key: %w", err)
		}
		cfg.PrevMasterKey = k
	}

	if jwtSecretInput != "" {
		cfg.JWTSecret = []byte(jwtSecretInput)
	} else {
		buf := make([]byte, 32)
		if _, err := rand.Read(buf); err != nil {
			return Config{}, err
		}
		cfg.JWTSecret = buf
	}

	if cfg.RecordingMaxByte <= 0 {
		cfg.RecordingMaxByte = 50 * 1024 * 1024
	}
	if cfg.MaxFailedLogins <= 0 {
		cfg.MaxFailedLogins = 5
	}
	return cfg, nil
}

// DecodeKey32 parses a 32-byte key from hex (64 chars), base64, or exact 32-byte raw string.
func DecodeKey32(s string) ([]byte, error) {
	s = strings.TrimSpace(s)
	if s == "" {
		return nil, errors.New("empty key")
	}
	if len(s) == 64 {
		if b, err := hex.DecodeString(s); err == nil && len(b) == 32 {
			return b, nil
		}
	}
	if b, err := base64.StdEncoding.DecodeString(s); err == nil && len(b) == 32 {
		return b, nil
	}
	if b, err := base64.RawStdEncoding.DecodeString(s); err == nil && len(b) == 32 {
		return b, nil
	}
	if len(s) == 32 {
		return []byte(s), nil
	}
	return nil, errors.New("key must be 32 raw bytes, 64 hex chars, or base64-encoded 32 bytes")
}

func envOr(key, fallback string) string {
	if v := strings.TrimSpace(os.Getenv(key)); v != "" {
		return v
	}
	return fallback
}

func envInt(key string, fallback int) int {
	if v := strings.TrimSpace(os.Getenv(key)); v != "" {
		if n, err := strconv.Atoi(v); err == nil {
			return n
		}
	}
	return fallback
}

func envInt64(key string, fallback int64) int64 {
	if v := strings.TrimSpace(os.Getenv(key)); v != "" {
		if n, err := strconv.ParseInt(v, 10, 64); err == nil {
			return n
		}
	}
	return fallback
}

func envBool(key string, fallback bool) bool {
	if v := strings.TrimSpace(os.Getenv(key)); v != "" {
		b, err := strconv.ParseBool(v)
		if err == nil {
			return b
		}
	}
	return fallback
}
