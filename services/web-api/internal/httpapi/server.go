// Package httpapi implements all REST, SSE, and WebSocket routes matching docs/specs/web-openapi-v1.yaml.
package httpapi

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"io"
	"log"
	"net"
	"net/http"
	"os"
	"runtime/debug"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/audit"
	"github.com/quesail/quesail/services/web-api/internal/auth"
	"github.com/quesail/quesail/services/web-api/internal/config"
	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/edgeagent"
	"github.com/quesail/quesail/services/web-api/internal/migrationcoord"
	"github.com/quesail/quesail/services/web-api/internal/events"
	"github.com/quesail/quesail/services/web-api/internal/guac"
	"github.com/quesail/quesail/services/web-api/internal/inspection"
	"github.com/quesail/quesail/services/web-api/internal/onlineddl"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/recording"
	"github.com/quesail/quesail/services/web-api/internal/sshproxy"
	"github.com/quesail/quesail/services/web-api/internal/telemetry"
	"github.com/quesail/quesail/services/web-api/internal/ticket"
	"github.com/quesail/quesail/services/web-api/internal/ui"
	"github.com/quesail/quesail/services/web-api/internal/wireproxy"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

// Server wires all domain services onto an HTTP ServeMux.
type Server struct {
	cfg               config.Config
	store             *db.Store
	vault             *crypto.Vault
	auth              *auth.Service
	rbac              *rbac.Enforcer
	worker            worker.Client
	ticket            *ticket.Service
	inspection        *inspection.Service
	ssh               *sshproxy.Service
	recStorage        recording.RecordingStorage
	audit             *audit.Service
	spa               http.Handler
	migHub            *migrationHub
	migCoord          *migrationcoord.Coordinator
	events            *events.Hub
	redisBus          *events.RedisBus
	wsTickets         *auth.WSTicketStore
	onlineDDL         *onlineddl.Manager
	edgeHub           *edgeagent.Hub
	wireProxy         *wireproxy.Service
	guacReg           *guac.Registry
	siem              *audit.SIEMForwarder
	tracer            *telemetry.Tracer
	queryGuard        *QueryConcurrencyGuard
	ssoHTTPClient     *http.Client
	warmMu            sync.Mutex
	warmInFlight      map[string]time.Time
	exfilMu           sync.Mutex
	exfilBuckets      map[string][]int64
	mfaStepUpMu       sync.Mutex
	mfaStepUpUntil    map[string]time.Time
	assetDiagCache    sync.Map
	dataDir           string
	nodeID            string
	startedAt         time.Time
	httpRequests      atomic.Uint64
	httpStatus2xx     atomic.Uint64
	httpStatus3xx     atomic.Uint64
	httpStatus4xx     atomic.Uint64
	httpStatus5xx     atomic.Uint64
	httpDurationMsSum atomic.Uint64
	bgCtx             context.Context
	bgCancel          context.CancelFunc
}

// Deps bundles dependencies required to construct the HTTP Server.
type Deps struct {
	Config     config.Config
	Store      *db.Store
	Vault      *crypto.Vault
	Auth       *auth.Service
	RBAC       *rbac.Enforcer
	Worker     worker.Client
	Ticket     *ticket.Service
	Inspection *inspection.Service
	SSH        *sshproxy.Service
	RecStorage recording.RecordingStorage
	Audit      *audit.Service
	DataDir    string
}

// NewServer constructs an HTTP API Server.
func NewServer(d Deps) *Server {
	bgCtx, bgCancel := context.WithCancel(context.Background())
	evHub := events.NewHub()
	edgeHub := edgeagent.NewHub(d.Store, evHub)
	dialViaZoneOrTCP := func(ctx context.Context, asset db.Asset, host string, port int) (net.Conn, error) {
		if strings.TrimSpace(asset.NetworkZoneID) != "" && edgeHub != nil {
			if conn, err := edgeHub.DialZone(ctx, strings.TrimSpace(asset.NetworkZoneID), host, port); err == nil {
				return conn, nil
			}
		}
		dl := net.Dialer{Timeout: 6 * time.Second}
		return dl.DialContext(ctx, "tcp", net.JoinHostPort(host, strconv.Itoa(port)))
	}
	hostName, _ := os.Hostname()
	nodeID := strings.TrimSpace(os.Getenv("QUESAIL_NODE_ID"))
	if nodeID == "" {
		uid := db.NewUUIDv7()
		if len(uid) > 8 {
			uid = uid[len(uid)-8:]
		}
		nodeID = firstString(hostName, "node") + "-" + uid
	}
	srv := &Server{
		cfg:            d.Config,
		store:          d.Store,
		vault:          d.Vault,
		auth:           d.Auth,
		rbac:           d.RBAC,
		worker:         d.Worker,
		ticket:         d.Ticket,
		inspection:     d.Inspection,
		ssh:            d.SSH,
		recStorage:     d.RecStorage,
		audit:          d.Audit,
		spa:            ui.NewSPAHandler(d.Config.WebDir, d.Config.EmbedUI),
		migHub:         newMigrationHub(),
		migCoord:       migrationcoord.NewCoordinator(),
		events:         evHub,
		wsTickets:      auth.NewWSTicketStore(),
		onlineDDL:      onlineddl.NewManager(d.Store, d.Worker, evHub),
		edgeHub:        edgeHub,
		wireProxy:      wireproxy.NewService(d.Store, d.Vault, d.Audit, dialViaZoneOrTCP),
		guacReg:        guac.NewRegistry(),
		tracer:         telemetry.NewTracerFromEnv(),
		queryGuard:     NewQueryConcurrencyGuard(),
		warmInFlight:   make(map[string]time.Time),
		mfaStepUpUntil: make(map[string]time.Time),
		dataDir:        d.DataDir,
		nodeID:         nodeID,
		startedAt:      time.Now(),
		bgCtx:          bgCtx,
		bgCancel:       bgCancel,
	}
	if d.Config.RedisAddr != "" {
		srv.redisBus = events.NewRedisBus(d.Config.RedisAddr, d.Config.RedisPassword, d.Config.RedisChannel, nodeID, evHub)
	}
	if srv.ticket != nil {
		srv.ticket.SetDelegationResolver(func(ctx context.Context, userIDs []string) []string {
			return srv.resolveActiveDelegatesForUsers(ctx, userIDs)
		})
	}
	if d.Config.DriversDir != "" {
		if srv.inspection != nil {
			srv.inspection.SetDriversDir(d.Config.DriversDir)
		}
		if srv.ticket != nil {
			srv.ticket.SetDriversDir(d.Config.DriversDir)
		}
	}
	if srv.rbac != nil && srv.wsTickets != nil {
		srv.rbac.SetTicketRedeemer(srv.wsTickets.Redeem)
	}
	if srv.ticket != nil && srv.ticket.Broker != nil {
		srv.ticket.Broker.SetOnPublish(func(ticketID, eventName string, data json.RawMessage) {
			if srv.events != nil {
				srv.events.Broadcast("ticket.exec_log", map[string]any{
					"ticketId": ticketID,
					"event":    eventName,
					"data":     json.RawMessage(data),
				})
			}
		})
	}
	srv.initSIEMForwarder(bgCtx)
	srv.startTicketScheduler()
	srv.startEnterpriseSweeper()
	if srv.wireProxy != nil && (d.Config.ProxyPGAddr != "" || d.Config.ProxyMySQLAddr != "" || d.Config.ProxyRedisAddr != "") {
		srv.wireProxy.Start(bgCtx, wireproxy.Config{
			PGAddr:    d.Config.ProxyPGAddr,
			MySQLAddr: d.Config.ProxyMySQLAddr,
			RedisAddr: d.Config.ProxyRedisAddr,
		})
	}
	return srv
}

// Close stops background workers owned by the Server.
func (s *Server) Close() {
	if s.redisBus != nil {
		s.redisBus.Close()
	}
	if s.siem != nil {
		s.siem.Close()
	}
	if s.wireProxy != nil {
		s.wireProxy.Close()
	}
	if s.bgCancel != nil {
		s.bgCancel()
	}
}

// Handler returns the root HTTP handler with panic recovery and all OpenAPI v1 routes.
func (s *Server) Handler() http.Handler {
	mux := http.NewServeMux()

	// Health & Auth
	mux.HandleFunc("GET /api/v1/health", s.handleHealth)
	mux.HandleFunc("POST /api/v1/auth/bootstrap", s.handleBootstrap)
	mux.HandleFunc("POST /api/v1/auth/login", s.handleLogin)
	mux.HandleFunc("POST /api/v1/auth/refresh", s.handleRefresh)
	mux.HandleFunc("POST /api/v1/auth/logout", s.rbac.MiddlewareAllowPasswordReset(s.handleLogout))
	mux.HandleFunc("POST /api/v1/auth/change-password", s.rbac.MiddlewareAllowPasswordReset(s.handleChangePassword))
	mux.HandleFunc("GET /api/v1/auth/me", s.rbac.MiddlewareAllowPasswordReset(s.handleMe))
	mux.HandleFunc("POST /api/v1/auth/ws-ticket", s.rbac.Middleware("", s.handleIssueWSTicket))
	mux.HandleFunc("GET /api/v1/events/stream", s.rbac.Middleware("", s.handleEventStreamSSE))
	mux.HandleFunc("GET /api/v1/auth/providers/public", s.handleGetPublicProviders)
	mux.HandleFunc("GET /api/v1/auth/providers", s.rbac.Middleware("settings:manage", s.handleGetProviders))
	mux.HandleFunc("PUT /api/v1/auth/providers", s.rbac.Middleware("settings:manage", s.handlePutProviders))
	mux.HandleFunc("GET /api/v1/security/policy", s.rbac.Middleware("settings:manage", s.handleGetSecurityPolicy))
	mux.HandleFunc("PUT /api/v1/security/policy", s.rbac.Middleware("settings:manage", s.handlePutSecurityPolicy))
	mux.HandleFunc("GET /api/v1/security/data-policies", s.rbac.Middleware("policies:manage", s.handleListDataAccessPolicies))
	mux.HandleFunc("POST /api/v1/security/data-policies", s.rbac.Middleware("policies:manage", s.handleSaveDataAccessPolicy))
	mux.HandleFunc("DELETE /api/v1/security/data-policies/{policyId}", s.rbac.Middleware("policies:manage", s.handleDeleteDataAccessPolicy))
	mux.HandleFunc("GET /api/v1/auth/mfa/status", s.rbac.Middleware("", s.handleMFAStatus))
	mux.HandleFunc("POST /api/v1/auth/mfa/setup", s.rbac.Middleware("", s.handleMFASetup))
	mux.HandleFunc("POST /api/v1/auth/mfa/verify", s.rbac.Middleware("", s.handleMFAVerify))
	mux.HandleFunc("POST /api/v1/auth/mfa/disable", s.rbac.Middleware("", s.handleMFADisable))
	mux.HandleFunc("GET /api/v1/auth/mfa/step-up/status", s.rbac.Middleware("", s.handleGetMfaStepUpStatus))
	mux.HandleFunc("POST /api/v1/auth/mfa/step-up", s.rbac.Middleware("", s.handleVerifyMfaStepUp))

	// IAM: Users, Roles, Projects, Grants & Access Requests
	mux.HandleFunc("GET /api/v1/users", s.rbac.Middleware("users:manage", s.handleListUsers))
	mux.HandleFunc("POST /api/v1/users", s.rbac.Middleware("users:manage", s.handleCreateUser))
	mux.HandleFunc("PATCH /api/v1/users/{userId}", s.rbac.Middleware("users:manage", s.handleUpdateUser))
	mux.HandleFunc("GET /api/v1/users/{userId}/grants", s.rbac.Middleware("", s.handleListUserGrants))
	mux.HandleFunc("POST /api/v1/users/{userId}/grants", s.rbac.Middleware("", s.handleCreateUserGrant))
	mux.HandleFunc("DELETE /api/v1/users/{userId}/grants/{grantId}", s.rbac.Middleware("", s.handleDeleteUserGrant))
	mux.HandleFunc("GET /api/v1/my-grants", s.rbac.Middleware("", s.handleListMyGrants))
	mux.HandleFunc("GET /api/v1/access-requests", s.rbac.Middleware("", s.handleListAccessRequests))
	mux.HandleFunc("GET /api/v1/access-requests/pending-count", s.rbac.Middleware("", s.handlePendingAccessRequestCount))
	mux.HandleFunc("POST /api/v1/access-requests", s.rbac.Middleware("", s.handleCreateAccessRequest))
	mux.HandleFunc("POST /api/v1/access-requests/{requestId}/cancel", s.rbac.Middleware("", s.handleCancelAccessRequest))
	mux.HandleFunc("POST /api/v1/access-requests/{requestId}/review", s.rbac.Middleware("", s.handleReviewAccessRequest))
	mux.HandleFunc("GET /api/v1/roles", s.rbac.Middleware("roles:manage", s.handleListRoles))
	mux.HandleFunc("POST /api/v1/roles", s.rbac.Middleware("roles:manage", s.handleCreateRole))
	mux.HandleFunc("PATCH /api/v1/roles/{roleId}", s.rbac.Middleware("roles:manage", s.handleUpdateRole))
	mux.HandleFunc("GET /api/v1/projects", s.rbac.Middleware("", s.handleListProjects))
	mux.HandleFunc("POST /api/v1/projects", s.rbac.Middleware("projects:manage", s.handleCreateProject))

	// Policies & Rules
	mux.HandleFunc("GET /api/v1/env-policies", s.rbac.Middleware("", s.handleListEnvPolicies))
	mux.HandleFunc("PUT /api/v1/env-policies", s.rbac.Middleware("policies:manage", s.handleUpsertEnvPolicy))
	mux.HandleFunc("GET /api/v1/ssh-cmd-rules", s.rbac.Middleware("", s.handleListSSHRules))
	mux.HandleFunc("POST /api/v1/ssh-cmd-rules", s.rbac.Middleware("ssh_rules:manage", s.handleSaveSSHRule))

	// Assets
	mux.HandleFunc("GET /api/v1/assets", s.rbac.Middleware("", s.handleListAssets))
	mux.HandleFunc("POST /api/v1/assets", s.rbac.Middleware("assets:manage", s.handleCreateAsset))
	mux.HandleFunc("POST /api/v1/assets/import-quesail", s.rbac.Middleware("assets:manage", s.handleImportQuesailConnections))
	mux.HandleFunc("POST /api/v1/assets/batch-probe", s.rbac.Middleware("assets:manage", s.handleBatchProbeAssets))
	mux.HandleFunc("PATCH /api/v1/assets/{assetId}", s.rbac.Middleware("assets:manage", s.handleUpdateAsset))
	mux.HandleFunc("DELETE /api/v1/assets/{assetId}", s.rbac.Middleware("assets:manage", s.handleDeleteAsset))
	mux.HandleFunc("POST /api/v1/assets/{assetId}/probe", s.rbac.Middleware("", s.handleProbeAsset))
	mux.HandleFunc("POST /api/v1/assets/{assetId}/test", s.rbac.Middleware("", s.handleTestAsset))
	mux.HandleFunc("POST /api/v1/assets/{assetId}/change-expired-password", s.rbac.Middleware("assets:manage", s.handleAssetChangeExpiredPassword))

	// Workbench
	mux.HandleFunc("GET /api/v1/workbench/saved-queries", s.rbac.Middleware("query:read", s.handleListSavedQueries))
	mux.HandleFunc("POST /api/v1/workbench/saved-queries", s.rbac.Middleware("query:read", s.handleUpsertSavedQuery))
	mux.HandleFunc("DELETE /api/v1/workbench/saved-queries/{queryId}", s.rbac.Middleware("query:read", s.handleDeleteSavedQuery))
	mux.HandleFunc("GET /api/v1/workbench/exports", s.rbac.Middleware("query:read", s.handleListExports))
	mux.HandleFunc("GET /api/v1/exports", s.rbac.Middleware("query:read", s.handleListExports))
	mux.HandleFunc("GET /api/v1/workbench/exports/{exportId}/download", s.rbac.Middleware("query:read", s.handleDownloadExport))
	mux.HandleFunc("GET /api/v1/exports/{exportId}/download", s.rbac.Middleware("query:read", s.handleDownloadExport))
	mux.HandleFunc("POST /api/v1/exports/decode-watermark", s.rbac.Middleware("audit:read", s.handleDecodeExportWatermark))
	mux.HandleFunc("GET /api/v1/reports", s.rbac.Middleware("query:read", s.handleListBIReports))
	mux.HandleFunc("POST /api/v1/reports", s.rbac.Middleware("query:read", s.handleSaveBIReport))
	mux.HandleFunc("DELETE /api/v1/reports/{reportId}", s.rbac.Middleware("query:read", s.handleDeleteBIReport))
	mux.HandleFunc("POST /api/v1/reports/{reportId}/run", s.rbac.Middleware("query:read", s.handleRunBIReport))
	mux.HandleFunc("GET /api/v1/reports/shared/{shareToken}", s.rbac.Middleware("query:read", s.handleGetSharedBIReport))
	mux.HandleFunc("GET /api/v1/workbench/scheduled-sql", s.rbac.Middleware("query:read", s.handleListScheduledSQL))
	mux.HandleFunc("GET /api/v1/scheduled-sql", s.rbac.Middleware("query:read", s.handleListScheduledSQL))
	mux.HandleFunc("POST /api/v1/workbench/scheduled-sql", s.rbac.Middleware("query:read", s.handleUpsertScheduledSQL))
	mux.HandleFunc("POST /api/v1/scheduled-sql", s.rbac.Middleware("query:read", s.handleUpsertScheduledSQL))
	mux.HandleFunc("DELETE /api/v1/workbench/scheduled-sql/{jobId}", s.rbac.Middleware("query:read", s.handleDeleteScheduledSQL))
	mux.HandleFunc("DELETE /api/v1/scheduled-sql/{jobId}", s.rbac.Middleware("query:read", s.handleDeleteScheduledSQL))
	mux.HandleFunc("POST /api/v1/workbench/scheduled-sql/{jobId}/run", s.rbac.Middleware("query:read", s.handleRunScheduledSQL))
	mux.HandleFunc("POST /api/v1/scheduled-sql/{jobId}/run", s.rbac.Middleware("query:read", s.handleRunScheduledSQL))
	mux.HandleFunc("GET /api/v1/workbench/{assetId}/schema", s.rbac.Middleware("query:read", s.handleWorkbenchSchema))
	mux.HandleFunc("GET /api/v1/workbench/{assetId}/dependencies", s.rbac.Middleware("query:read", s.handleWorkbenchDependencies))
	mux.HandleFunc("GET /api/v1/workbench/history", s.rbac.Middleware("query:read", s.handleWorkbenchGlobalHistory))
	mux.HandleFunc("GET /api/v1/workbench/search", s.rbac.Middleware("query:read", s.handleGlobalObjectSearch))
	mux.HandleFunc("POST /api/v1/workbench/import/parse", s.rbac.Middleware("query:read", s.handleParseImportFile))
	mux.HandleFunc("GET /api/v1/workbench/{assetId}/history", s.rbac.Middleware("query:read", s.handleWorkbenchHistory))
	mux.HandleFunc("GET /api/v1/sql-lint/rules", s.rbac.Middleware("", s.handleGetSQLLintRules))
	mux.HandleFunc("PUT /api/v1/sql-lint/rules", s.rbac.Middleware("policies:manage", s.handleSaveSQLLintRules))
	mux.HandleFunc("POST /api/v1/sql-lint/rules/reset", s.rbac.Middleware("policies:manage", s.handleResetSQLLintRules))
	mux.HandleFunc("POST /api/v1/sql-lint/test", s.rbac.Middleware("", s.handleTestSQLLintRules))
	mux.HandleFunc("GET /api/v1/sql-lint/pattern-dsl", s.rbac.Middleware("", s.handleGetSQLPatternDSL))
	mux.HandleFunc("PUT /api/v1/sql-lint/pattern-dsl", s.rbac.Middleware("policies:manage", s.handleSaveSQLPatternDSL))
	mux.HandleFunc("POST /api/v1/sql-lint/pattern-dsl/test", s.rbac.Middleware("", s.handleTestSQLPatternDSL))
	mux.HandleFunc("GET /api/v1/sql/kernel/status", s.rbac.Middleware("", s.handleSQLKernelStatus))
	mux.HandleFunc("POST /api/v1/sql/parse-cst", s.rbac.Middleware("", s.handleSQLKernelParseCST))
	mux.HandleFunc("POST /api/v1/sql/lint", s.rbac.Middleware("", s.handleSQLKernelLint))
	mux.HandleFunc("POST /api/v1/sql/format", s.rbac.Middleware("", s.handleSQLKernelFormat))
	mux.HandleFunc("POST /api/v1/sql/complete", s.rbac.Middleware("", s.handleSQLKernelComplete))
	mux.HandleFunc("POST /api/v1/sql/convert", s.rbac.Middleware("", s.handleSQLKernelConvert))
	mux.HandleFunc("POST /api/v1/sql/convert-procedural", s.rbac.Middleware("", s.handleSQLConvertProcedural))
	mux.HandleFunc("POST /api/v1/sql/optimize", s.rbac.Middleware("", s.handleSQLKernelOptimize))
	mux.HandleFunc("POST /api/v1/sql/explain-feedback", s.rbac.Middleware("", s.handleSQLKernelExplainFeedback))
	mux.HandleFunc("POST /api/v1/sql/explain-calibrate", s.rbac.Middleware("", s.handleSQLKernelExplainCalibrate))
	mux.HandleFunc("GET /api/v1/sql/lint/rule-packs", s.rbac.Middleware("", s.handleGetSQLRulePacks))
	mux.HandleFunc("PUT /api/v1/sql/lint/rule-packs", s.rbac.Middleware("policies:manage", s.handlePutSQLRulePacks))
	mux.HandleFunc("POST /api/v1/sql/lint/rule-packs/validate", s.rbac.Middleware("", s.handleValidateSQLRulePack))
	mux.HandleFunc("POST /api/v1/sql/refactor", s.rbac.Middleware("", s.handleSQLKernelRefactor))
	mux.HandleFunc("POST /api/v1/sql/validate-ai", s.rbac.Middleware("", s.handleSQLKernelValidateAI))
	mux.HandleFunc("POST /api/v1/sql/check-equivalence", s.rbac.Middleware("", s.handleSQLKernelCheckEquivalence))
	mux.HandleFunc("POST /api/v1/sql/deep-lint", s.rbac.Middleware("", s.handleSQLKernelDeepLint))
	mux.HandleFunc("POST /api/v1/sql/infer-format-style", s.rbac.Middleware("", s.handleSQLKernelInferFormatStyle))
	mux.HandleFunc("POST /api/v1/sql/fk-joins", s.rbac.Middleware("", s.handleSQLKernelFkJoins))
	mux.HandleFunc("POST /api/v1/sql/dirty-format", s.rbac.Middleware("", s.handleSQLKernelDirtyFormat))
	mux.HandleFunc("POST /api/v1/sql/workload-indexes", s.rbac.Middleware("", s.handleSQLKernelWorkloadIndexes))
	mux.HandleFunc("POST /api/v1/sql/semantic-optimize", s.rbac.Middleware("", s.handleSQLKernelSemanticOptimize))
	mux.HandleFunc("POST /api/v1/sql/multi-dialect-extract", s.rbac.Middleware("", s.handleSQLKernelMultiDialectExtract))
	mux.HandleFunc("POST /api/v1/sql/procedural-lower", s.rbac.Middleware("", s.handleSQLKernelProceduralLower))
	mux.HandleFunc("POST /api/v1/sql/diff-test-synth", s.rbac.Middleware("", s.handleSQLKernelDiffTestSynth))
	mux.HandleFunc("POST /api/v1/sql/migration-safety", s.rbac.Middleware("", s.handleSQLKernelMigrationSafety))
	mux.HandleFunc("POST /api/v1/sql/rewrite-pack/apply", s.rbac.Middleware("", s.handleApplyRewritePack))
	mux.HandleFunc("GET /api/v1/sql/rewrite-packs", s.rbac.Middleware("", s.handleGetRewritePacks))
	mux.HandleFunc("PUT /api/v1/sql/rewrite-packs", s.rbac.Middleware("policies:manage", s.handlePutRewritePacks))
	mux.HandleFunc("GET /api/v1/sql/dialect-manifests", s.rbac.Middleware("", s.handleGetDialectManifests))
	mux.HandleFunc("POST /api/v1/sql/dialect-manifests/register", s.rbac.Middleware("policies:manage", s.handleRegisterDialectManifest))
	mux.HandleFunc("DELETE /api/v1/sql/dialect-manifests/{id}", s.rbac.Middleware("policies:manage", s.handleDeleteDialectManifest))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/table-child-batch", s.rbac.Middleware("query:read", s.handleWorkbenchTableChildBatch))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/export-dictionary", s.rbac.Middleware("query:read", s.handleWorkbenchExportDictionary))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/fulltext-search", s.rbac.Middleware("query:read", s.handleWorkbenchFullTextSearch))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/rename-namespace/plan", s.rbac.Middleware("query:read", s.handleWorkbenchRenameNamespacePlan))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/rename-namespace/execute", s.rbac.Middleware("query:read", s.handleWorkbenchRenameNamespaceExecute))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/column-impact", s.rbac.Middleware("query:read", s.handleWorkbenchColumnImpact))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/batch-object-sql", s.rbac.Middleware("query:read", s.handleWorkbenchBatchObjectSQL))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/profile-result", s.rbac.Middleware("query:read", s.handleWorkbenchProfileResult))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/es-clear-index", s.rbac.Middleware("query:read", s.handleWorkbenchEsClearIndex))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/scan-pii", s.rbac.Middleware("query:read", s.handleWorkbenchScanPII))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/object-storage", s.rbac.Middleware("query:read", s.handleWorkbenchObjectStorage))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/vector-op", s.rbac.Middleware("query:read", s.handleWorkbenchVectorOp))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/sql-override", s.rbac.Middleware("query:read", s.handleWorkbenchSQLOverride))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/exports", s.rbac.Middleware("export:direct", s.handleCreateExport))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/table-data/commit", s.rbac.Middleware("query:read", s.handleWorkbenchTableDataCommit))
	mux.HandleFunc("POST /api/v1/workbench/schema-compare", s.rbac.Middleware("query:read", s.handleWorkbenchSchemaCompare))
	mux.HandleFunc("POST /api/v1/workbench/data-compare", s.rbac.Middleware("query:read", s.handleWorkbenchDataCompare))
	mux.HandleFunc("POST /api/v1/query/profile", s.rbac.Middleware("query:read", s.handleQueryProfile))
	mux.HandleFunc("POST /api/v1/query/profile-diff", s.rbac.Middleware("query:read", s.handleQueryProfileDiff))
	mux.HandleFunc("GET /api/v1/workbench/lsp", s.rbac.Middleware("query:read", s.handleWorkbenchLSP))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/query", s.rbac.Middleware("query:read", s.withQueryGuard(s.handleWorkbenchQuery)))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/lob-chunk", s.rbac.Middleware("query:read", s.handleWorkbenchLOBChunk))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/{action}", s.rbac.Middleware("query:read", s.handleWorkbenchPostAction))
	s.registerERModelRoutes(mux)
	s.registerEnterpriseSSORoutes(mux)
	s.registerEdgeTopologyRoutes(mux)
	s.registerAIMCPRoutes(mux)
	s.registerAIOpsRoutes(mux)
	s.registerQueryPortalRoutes(mux)
	s.registerRedisToolRoutes(mux)
	s.registerSQLKernelExtRoutes(mux)
	s.registerFileAnalyticsRoutes(mux)
	s.registerNotebookRoutes(mux)
	s.registerColumnLineageRoutes(mux)
	s.registerSemanticGraphRoutes(mux)
	s.registerQueryGitRoutes(mux)
	s.registerRlsUebaRoutes(mux)
	s.registerComplianceRoutes(mux)
	s.registerAiRunbookRoutes(mux)
	s.registerBiDashboardRoutes(mux)
	s.registerSubsetMaskRoutes(mux)
	s.registerDataLakeRoutes(mux)
	s.registerOlapOpsRoutes(mux)
	s.registerDataCatalogRoutes(mux)
	s.registerDataQualityRoutes(mux)
	s.registerSchemaTimeMachineRoutes(mux)

	// Telemetry, Stability Concurrency Guard & JIT Auto-Revocation
	mux.HandleFunc("GET /api/v1/telemetry/traces", s.rbac.Middleware("", s.handleListTelemetryTraces))
	mux.HandleFunc("GET /api/v1/telemetry/config", s.rbac.Middleware("settings:manage", s.handleGetTelemetryConfig))
	mux.HandleFunc("PUT /api/v1/telemetry/config", s.rbac.Middleware("settings:manage", s.handlePutTelemetryConfig))
	mux.HandleFunc("GET /api/v1/stability/guard", s.rbac.Middleware("", s.handleGetStabilityGuard))
	mux.HandleFunc("PUT /api/v1/stability/guard/config", s.rbac.Middleware("settings:manage", s.handlePutStabilityGuardConfig))
	mux.HandleFunc("POST /api/v1/stability/guard/reset/{assetId}", s.rbac.Middleware("settings:manage", s.handleResetStabilityGuardAsset))
	mux.HandleFunc("POST /api/v1/break-glass/reap-expired", s.rbac.Middleware("policies:manage", s.handleReapExpiredJIT))
	mux.HandleFunc("GET /api/v1/break-glass/revocations", s.rbac.Middleware("", s.handleListJITRevocations))

	// Multi-Modal (Redis / ES / Nacos / Consul / NoSQL & MQ) & AI Copilot & Background Migrations
	mux.HandleFunc("POST /api/v1/multimodal/{assetId}/redis/keys", s.rbac.Middleware("query:read", s.handleRedisListKeys))
	mux.HandleFunc("POST /api/v1/multimodal/{assetId}/redis/get", s.rbac.Middleware("query:read", s.handleRedisGetKey))
	mux.HandleFunc("POST /api/v1/multimodal/{assetId}/redis/command", s.rbac.Middleware("query:read", s.handleRedisCommand))
	mux.HandleFunc("POST /api/v1/multimodal/{assetId}/infra/inspect", s.rbac.Middleware("query:read", s.handleInfraInspect))
	mux.HandleFunc("POST /api/v1/multimodal/{assetId}/nosql/inspect", s.rbac.Middleware("query:read", s.handleNoSqlMqInspect))

	mux.HandleFunc("GET /api/v1/ai/config", s.rbac.Middleware("", s.handleGetAIConfig))
	mux.HandleFunc("PUT /api/v1/ai/config", s.rbac.Middleware("", s.handlePutAIConfig))
	mux.HandleFunc("POST /api/v1/ai/chat", s.rbac.Middleware("query:read", s.handleAIChat))

	mux.HandleFunc("GET /api/v1/migrations", s.rbac.Middleware("query:read", s.handleListMigrations))
	mux.HandleFunc("POST /api/v1/migrations", s.rbac.Middleware("query:read", s.handleCreateMigration))
	mux.HandleFunc("GET /api/v1/migrations/{jobId}", s.rbac.Middleware("query:read", s.handleGetMigration))
	mux.HandleFunc("GET /api/v1/migrations/{jobId}/events", s.rbac.Middleware("query:read", s.handleMigrationEventsSSE))
	mux.HandleFunc("POST /api/v1/migrations/distributed/jobs", s.rbac.Middleware("query:write", s.handleCreateDistributedMigrationJob))
	mux.HandleFunc("GET /api/v1/migrations/distributed/jobs/{jobId}", s.rbac.Middleware("query:read", s.handleGetDistributedMigrationJob))
	mux.HandleFunc("POST /api/v1/migrations/distributed/workers/claim", s.rbac.Middleware("query:write", s.handleClaimDistributedMigrationShard))
	mux.HandleFunc("POST /api/v1/migrations/distributed/workers/report", s.rbac.Middleware("query:write", s.handleReportDistributedMigrationShard))
	mux.HandleFunc("POST /api/v1/migrations/distributed/jobs/{jobId}/cutover", s.rbac.Middleware("query:write", s.handleTriggerDistributedMigrationCutover))
	s.registerMigrationStudioRoutes(mux)

	// Workflows & Tickets
	mux.HandleFunc("GET /api/v1/workflows", s.rbac.Middleware("", s.handleListWorkflows))
	mux.HandleFunc("GET /api/v1/workflows/presets", s.rbac.Middleware("", s.handleListWorkflowPresets))
	mux.HandleFunc("POST /api/v1/workflows/presets/apply", s.rbac.Middleware("workflows:manage", s.handleApplyWorkflowPreset))
	mux.HandleFunc("POST /api/v1/workflows", s.rbac.Middleware("workflows:manage", s.handleSaveWorkflowDraft))
	mux.HandleFunc("POST /api/v1/workflows/{workflowId}/validate", s.rbac.Middleware("workflows:manage", s.handleValidateWorkflow))
	mux.HandleFunc("POST /api/v1/workflows/{workflowId}/publish", s.rbac.Middleware("workflows:manage", s.handlePublishWorkflow))

	mux.HandleFunc("GET /api/v1/tickets", s.rbac.Middleware("", s.handleListTickets))
	mux.HandleFunc("GET /api/v1/tickets/pending-count", s.rbac.Middleware("", s.handlePendingTicketCount))
	mux.HandleFunc("GET /api/v1/tickets/approvers", s.rbac.Middleware("ticket:approve", s.handleListTicketApprovers))
	mux.HandleFunc("GET /api/v1/tickets/export", s.rbac.Middleware("", s.handleExportTickets))
	mux.HandleFunc("POST /api/v1/tickets/notifications/ack", s.rbac.Middleware("", s.handleAckTicketNotifications))
	mux.HandleFunc("POST /api/v1/tickets", s.rbac.Middleware("", s.handleCreateTicket))
	mux.HandleFunc("POST /api/v1/tickets/impact-preview", s.rbac.Middleware("query:read", s.handlePreviewTicketImpact))
	mux.HandleFunc("GET /api/v1/tickets/{ticketId}", s.rbac.Middleware("", s.handleGetTicket))
	mux.HandleFunc("POST /api/v1/tickets/{ticketId}/impact-refresh", s.rbac.Middleware("query:read", s.handleRefreshTicketImpact))
	mux.HandleFunc("POST /api/v1/tickets/{ticketId}/approve", s.rbac.Middleware("ticket:approve", s.handleApproveTicket))
	mux.HandleFunc("POST /api/v1/tickets/{ticketId}/comments", s.rbac.Middleware("", s.handleCommentTicket))
	mux.HandleFunc("POST /api/v1/tickets/{ticketId}/cancel", s.rbac.Middleware("", s.handleCancelTicket))
	mux.HandleFunc("GET /api/v1/tickets/{ticketId}/pre-execute-check", s.rbac.Middleware("ticket:execute", s.handlePreExecuteDriftCheck))
	mux.HandleFunc("POST /api/v1/tickets/{ticketId}/execute", s.rbac.Middleware("ticket:execute", s.handleExecuteTicket))
	mux.HandleFunc("GET /api/v1/tickets/{ticketId}/events", s.rbac.Middleware("", s.handleTicketEventsSSE))
	mux.HandleFunc("GET /api/v1/tickets/{ticketId}/snapshots", s.rbac.Middleware("", s.handleListTicketSnapshots))
	mux.HandleFunc("POST /api/v1/tickets/{ticketId}/rollback", s.rbac.Middleware("ticket:submit_sql", s.handleRollbackTicket))
	mux.HandleFunc("POST /api/v1/tickets/{ticketId}/post-check", s.rbac.Middleware("ticket:execute", s.handleRunTicketPostCheck))
	mux.HandleFunc("POST /api/v1/tickets/batch-approve", s.rbac.Middleware("ticket:approve", s.handleBatchApproveTickets))
	mux.HandleFunc("GET /api/v1/tickets/governance-policy", s.rbac.Middleware("", s.handleGetTicketGovernancePolicy))
	mux.HandleFunc("PUT /api/v1/tickets/governance-policy", s.rbac.Middleware("workflows:manage", s.handlePutTicketGovernancePolicy))
	mux.HandleFunc("GET /api/v1/tickets/delegations", s.rbac.Middleware("", s.handleListTicketDelegations))
	mux.HandleFunc("POST /api/v1/tickets/delegations", s.rbac.Middleware("", s.handleUpsertTicketDelegation))
	mux.HandleFunc("DELETE /api/v1/tickets/delegations/{delegationId}", s.rbac.Middleware("", s.handleDeleteTicketDelegation))
	mux.HandleFunc("GET /api/v1/releases", s.rbac.Middleware("", s.handleListReleases))
	mux.HandleFunc("POST /api/v1/releases", s.rbac.Middleware("", s.handleCreateRelease))
	mux.HandleFunc("GET /api/v1/releases/{releaseId}", s.rbac.Middleware("", s.handleGetRelease))
	mux.HandleFunc("POST /api/v1/releases/{releaseId}/advance", s.rbac.Middleware("", s.handleAdvanceRelease))
	mux.HandleFunc("POST /api/v1/releases/{releaseId}/abort", s.rbac.Middleware("", s.handleAbortRelease))
	mux.HandleFunc("GET /api/v1/tickets/{ticketId}/schedule", s.rbac.Middleware("", s.handleGetTicketSchedule))
	mux.HandleFunc("POST /api/v1/tickets/{ticketId}/schedule", s.rbac.Middleware("ticket:execute", s.handleScheduleTicket))

	// Inspections & Diagnostics
	mux.HandleFunc("GET /api/v1/inspections/schedules", s.rbac.Middleware("diagnostics:read", s.handleListInspectSchedules))
	mux.HandleFunc("POST /api/v1/inspections/schedules", s.rbac.Middleware("inspections:manage", s.handleSaveInspectSchedule))
	mux.HandleFunc("POST /api/v1/inspections/{assetId}/run", s.rbac.Middleware("inspections:manage", s.handleRunInspection))
	mux.HandleFunc("GET /api/v1/inspections/reports", s.rbac.Middleware("diagnostics:read", s.handleListInspectReports))
	mux.HandleFunc("GET /api/v1/diagnostics/{assetId}/slow-sql", s.rbac.Middleware("diagnostics:read", s.handleSlowSQL))
	mux.HandleFunc("GET /api/v1/diagnostics/{assetId}/slow-fingerprints", s.rbac.Middleware("diagnostics:read", s.handleSlowSQLFingerprints))
	mux.HandleFunc("GET /api/v1/diagnostics/{assetId}/storage-stats", s.rbac.Middleware("diagnostics:read", s.handleTableStorageStats))
	mux.HandleFunc("GET /api/v1/diagnostics/{assetId}/monitor", s.rbac.Middleware("diagnostics:read", s.handleDBMonitor))
	mux.HandleFunc("POST /api/v1/diagnostics/{assetId}/sessions/{sessionId}/kill", s.rbac.Middleware("diagnostics:kill_session", s.handleKillSession))
	mux.HandleFunc("GET /api/v1/schema-drifts", s.rbac.Middleware("diagnostics:read", s.handleListSchemaDrifts))
	mux.HandleFunc("POST /api/v1/schema-drifts", s.rbac.Middleware("inspections:manage", s.handleSaveSchemaDrift))
	mux.HandleFunc("DELETE /api/v1/schema-drifts/{driftId}", s.rbac.Middleware("inspections:manage", s.handleDeleteSchemaDrift))
	mux.HandleFunc("POST /api/v1/schema-drifts/{driftId}/run", s.rbac.Middleware("inspections:manage", s.handleRunSchemaDrift))
	mux.HandleFunc("GET /api/v1/data-archives", s.rbac.Middleware("diagnostics:read", s.handleListDataArchives))
	mux.HandleFunc("POST /api/v1/data-archives", s.rbac.Middleware("inspections:manage", s.handleSaveDataArchive))
	mux.HandleFunc("DELETE /api/v1/data-archives/{jobId}", s.rbac.Middleware("inspections:manage", s.handleDeleteDataArchive))
	mux.HandleFunc("POST /api/v1/data-archives/{jobId}/run", s.rbac.Middleware("inspections:manage", s.handleRunDataArchive))

	// SSH / SFTP / ServerOps / Recordings / Audit
	mux.HandleFunc("GET /api/v1/ssh/presets", s.rbac.Middleware("", s.handleSSHPresets))
	mux.HandleFunc("POST /api/v1/ssh/batch-exec", s.rbac.Middleware("ssh:connect", s.handleBatchSSHExec))
	mux.HandleFunc("GET /api/v1/ssh/sessions", s.rbac.Middleware("ssh:connect", s.handleListActiveSSHSessions))
	mux.HandleFunc("GET /api/v1/ssh/sessions/{sessionId}/watch", s.rbac.Middleware("ssh:connect", s.handleWatchSSHSession))
	mux.HandleFunc("GET /api/v1/ssh/sessions/{sessionId}/watch-ws", s.rbac.Middleware("ssh:connect", s.handleWatchSSHSessionWS))
	mux.HandleFunc("POST /api/v1/ssh/sessions/{sessionId}/terminate", s.rbac.Middleware("server_ops:control", s.handleTerminateSSHSession))
	mux.HandleFunc("GET /api/v1/ssh/{assetId}/terminal", s.rbac.Middleware("ssh:connect", s.handleSSHTerminal))
	mux.HandleFunc("POST /api/v1/ssh/{assetId}/command-check", s.rbac.Middleware("ssh:connect", s.handleSSHCommandCheck))
	mux.HandleFunc("GET /api/v1/sftp/{assetId}/list", s.rbac.Middleware("sftp:read", s.handleSFTPList))
	mux.HandleFunc("GET /api/v1/sftp/{assetId}/download", s.rbac.Middleware("sftp:read", s.handleSFTPDownload))
	mux.HandleFunc("POST /api/v1/sftp/{assetId}/upload", s.rbac.Middleware("sftp:write", s.handleSFTPUpload))
	mux.HandleFunc("GET /api/v1/server-ops/{assetId}/inspect", s.rbac.Middleware("server_ops:read", s.handleServerOpsInspect))
	mux.HandleFunc("GET /api/v1/recordings", s.rbac.Middleware("audit:read", s.handleListRecordings))
	mux.HandleFunc("GET /api/v1/recordings/{recordingId}/cast", s.rbac.Middleware("audit:read", s.handleGetRecordingCast))
	mux.HandleFunc("GET /api/v1/audit/logs", s.rbac.Middleware("audit:read", s.handleListAuditLogs))
	mux.HandleFunc("GET /api/v1/audit/logs/export", s.rbac.Middleware("audit:read", s.handleExportAuditLogs))
	mux.HandleFunc("GET /api/v1/audit/chain/verify", s.rbac.Middleware("audit:read", s.handleVerifyAuditChain))
	mux.HandleFunc("GET /api/v1/audit/compliance-report", s.rbac.Middleware("audit:read", s.handleComplianceReport))
	mux.HandleFunc("GET /api/v1/audit/watermark-trace", s.rbac.Middleware("audit:read", s.handleWatermarkTrace))
	mux.HandleFunc("GET /api/v1/security/siem", s.rbac.Middleware("settings:manage", s.handleGetSIEMConfig))
	mux.HandleFunc("PUT /api/v1/security/siem", s.rbac.Middleware("settings:manage", s.handleUpdateSIEMConfig))
	mux.HandleFunc("POST /api/v1/security/siem/test", s.rbac.Middleware("settings:manage", s.handleTestSIEMForwarder))

	// Notification Channels, Desktop Sync, Drivers & Prometheus Metrics
	mux.HandleFunc("GET /api/v1/drivers", s.rbac.Middleware("", s.handleListDrivers))
	mux.HandleFunc("POST /api/v1/drivers/{driverKey}/jar", s.rbac.Middleware("assets:manage", s.handleUploadDriverJar))
	mux.HandleFunc("POST /api/v1/drivers/{driverKey}/download", s.rbac.Middleware("assets:manage", s.handleDownloadDriverJar))
	mux.HandleFunc("DELETE /api/v1/drivers/{driverKey}/jar", s.rbac.Middleware("assets:manage", s.handleDeleteDriverJar))
	mux.HandleFunc("GET /api/v1/notifications", s.rbac.Middleware("", s.handleListNotifications))
	mux.HandleFunc("POST /api/v1/notifications/read", s.rbac.Middleware("", s.handleMarkNotificationsRead))
	mux.HandleFunc("GET /api/v1/notifications/channels", s.rbac.Middleware("", s.handleListNotificationChannels))
	mux.HandleFunc("POST /api/v1/notifications/channels", s.rbac.Middleware("settings:manage", s.handleUpsertNotificationChannel))
	mux.HandleFunc("DELETE /api/v1/notifications/channels/{channelId}", s.rbac.Middleware("settings:manage", s.handleDeleteNotificationChannel))
	mux.HandleFunc("POST /api/v1/notifications/channels/{channelId}/test", s.rbac.Middleware("settings:manage", s.handleTestNotificationChannel))
	mux.HandleFunc("GET /api/v1/preferences", s.rbac.Middleware("", s.handleGetPreferences))
	mux.HandleFunc("PUT /api/v1/preferences", s.rbac.Middleware("settings:manage", s.handleSavePreferences))
	mux.HandleFunc("POST /api/v1/preferences/reset", s.rbac.Middleware("settings:manage", s.handleResetPreferences))
	mux.HandleFunc("GET /api/v1/me/connection-layout", s.rbac.Middleware("", s.handleGetMyConnectionLayout))
	mux.HandleFunc("PUT /api/v1/me/connection-layout", s.rbac.Middleware("", s.handleSaveMyConnectionLayout))
	mux.HandleFunc("DELETE /api/v1/me/connection-layout", s.rbac.Middleware("", s.handleResetMyConnectionLayout))
	mux.HandleFunc("GET /api/v1/me/preferences", s.rbac.Middleware("", s.handleGetMyPreferences))
	mux.HandleFunc("PUT /api/v1/me/preferences", s.rbac.Middleware("", s.handleSaveMyPreferences))
	mux.HandleFunc("DELETE /api/v1/me/preferences", s.rbac.Middleware("", s.handleResetMyPreferences))
	mux.HandleFunc("GET /api/v1/sync/desktop-bundle", s.rbac.Middleware("", s.handleDesktopSyncBundle))

	// Pillar 1: Sensitive Data Auto-Discovery & Masking
	mux.HandleFunc("GET /api/v1/sensitive/columns", s.rbac.Middleware("query:read", s.handleListSensitiveColumns))
	mux.HandleFunc("POST /api/v1/sensitive/scan", s.rbac.Middleware("policies:manage", s.handleScanSensitiveColumns))
	mux.HandleFunc("GET /api/v1/sensitive/schedule", s.rbac.Middleware("policies:manage", s.handleGetSensitiveSchedule))
	mux.HandleFunc("PUT /api/v1/sensitive/schedule", s.rbac.Middleware("policies:manage", s.handleSaveSensitiveSchedule))
	mux.HandleFunc("POST /api/v1/sensitive/schedule/run-now", s.rbac.Middleware("policies:manage", s.handleRunSensitiveScheduleNow))
	mux.HandleFunc("POST /api/v1/sensitive/columns/batch-enable", s.rbac.Middleware("policies:manage", s.handleBatchEnableSensitiveColumns))
	mux.HandleFunc("POST /api/v1/sensitive/columns", s.rbac.Middleware("policies:manage", s.handleUpsertSensitiveColumn))
	mux.HandleFunc("PATCH /api/v1/sensitive/columns/{tagId}", s.rbac.Middleware("policies:manage", s.handleUpdateSensitiveColumn))
	mux.HandleFunc("DELETE /api/v1/sensitive/columns/{tagId}", s.rbac.Middleware("policies:manage", s.handleDeleteSensitiveColumn))
	mux.HandleFunc("POST /api/v1/sensitive/preview", s.rbac.Middleware("", s.handlePreviewSensitiveMask))

	// Pillar 2: Break-Glass Emergency Elevation & Audit Review
	mux.HandleFunc("GET /api/v1/break-glass/policy", s.rbac.Middleware("", s.handleGetBreakGlassPolicy))
	mux.HandleFunc("PUT /api/v1/break-glass/policy", s.rbac.Middleware("policies:manage", s.handleSaveBreakGlassPolicy))
	mux.HandleFunc("GET /api/v1/break-glass/active", s.rbac.Middleware("", s.handleMyActiveBreakGlass))
	mux.HandleFunc("GET /api/v1/break-glass/sessions", s.rbac.Middleware("", s.handleListBreakGlassSessions))
	mux.HandleFunc("POST /api/v1/break-glass/sessions", s.rbac.Middleware("", s.handleActivateBreakGlass))
	mux.HandleFunc("POST /api/v1/break-glass/sessions/{sessionId}/revoke", s.rbac.Middleware("", s.handleRevokeBreakGlass))
	mux.HandleFunc("GET /api/v1/break-glass/sessions/{sessionId}/audit", s.rbac.Middleware("", s.handleBreakGlassAuditLogs))
	mux.HandleFunc("POST /api/v1/break-glass/sessions/{sessionId}/review", s.rbac.Middleware("", s.handleReviewBreakGlass))

	// Pillar 3: Interactive IM Cards Settings, Delivery Logs & Signed Public Callbacks
	mux.HandleFunc("GET /api/v1/notifications/settings", s.rbac.Middleware("settings:manage", s.handleGetNotifySettings))
	mux.HandleFunc("PUT /api/v1/notifications/settings", s.rbac.Middleware("settings:manage", s.handleSaveNotifySettings))
	mux.HandleFunc("GET /api/v1/notifications/deliveries", s.rbac.Middleware("settings:manage", s.handleListNotifyDeliveries))
	mux.HandleFunc("POST /api/v1/notifications/channels/{channelId}/test-card", s.rbac.Middleware("settings:manage", s.handleTestNotificationCard))
	mux.HandleFunc("POST /api/v1/callbacks/im/feishu", s.handleFeishuCallback)
	mux.HandleFunc("POST /api/v1/callbacks/im/dingtalk", s.handleDingTalkWeComCallback)
	mux.HandleFunc("POST /api/v1/callbacks/im/wecom", s.handleDingTalkWeComCallback)
	mux.HandleFunc("GET /api/v1/callbacks/im/action", s.handleIMActionConfirmPage)
	mux.HandleFunc("POST /api/v1/callbacks/im/action", s.handleIMActionSubmit)

	// Pillar 4: Online Schema Change (gh-ost / pt-osc / native online DDL)
	mux.HandleFunc("GET /api/v1/online-ddl/tools", s.rbac.Middleware("query:read", s.handleOnlineDDLTools))
	mux.HandleFunc("POST /api/v1/online-ddl/analyze", s.rbac.Middleware("query:read", s.handleAnalyzeOnlineDDL))
	mux.HandleFunc("GET /api/v1/online-ddl/jobs", s.rbac.Middleware("query:read", s.handleListOnlineDDLJobs))
	mux.HandleFunc("GET /api/v1/online-ddl/jobs/{jobId}", s.rbac.Middleware("query:read", s.handleGetOnlineDDLJob))
	mux.HandleFunc("POST /api/v1/online-ddl/jobs", s.rbac.Middleware("query:read", s.handleStartOnlineDDLJob))
	mux.HandleFunc("POST /api/v1/online-ddl/jobs/{jobId}/control", s.rbac.Middleware("query:read", s.handleControlOnlineDDLJob))

	// Pillar 5: Zero-Password Wire Proxy & Intranet Edge Agent Tunnel
	mux.HandleFunc("GET /api/v1/wire-proxy/status", s.rbac.Middleware("query:read", s.handleWireProxyStatus))
	mux.HandleFunc("GET /api/v1/wire-proxy/tokens", s.rbac.Middleware("query:read", s.handleListWireProxyTokens))
	mux.HandleFunc("POST /api/v1/wire-proxy/tokens", s.rbac.Middleware("query:read", s.handleCreateWireProxyToken))
	mux.HandleFunc("POST /api/v1/wire-proxy/tokens/{tokenId}/revoke", s.rbac.Middleware("query:read", s.handleRevokeWireProxyToken))
	mux.HandleFunc("GET /api/v1/wire-proxy/sessions", s.rbac.Middleware("assets:manage", s.handleListWireProxySessions))
	mux.HandleFunc("POST /api/v1/wire-proxy/sessions/{sessionId}/terminate", s.rbac.Middleware("assets:manage", s.handleTerminateWireProxySession))
	mux.HandleFunc("GET /api/v1/edge/connect", s.handleEdgeAgentConnectWS)
	mux.HandleFunc("GET /api/v1/edge/agents", s.rbac.Middleware("assets:manage", s.handleListEdgeAgents))
	mux.HandleFunc("POST /api/v1/edge/agents", s.rbac.Middleware("assets:manage", s.handleCreateEdgeAgent))
	mux.HandleFunc("POST /api/v1/edge/agents/{agentId}/rotate-token", s.rbac.Middleware("assets:manage", s.handleRotateEdgeAgentToken))
	mux.HandleFunc("PATCH /api/v1/edge/agents/{agentId}", s.rbac.Middleware("assets:manage", s.handleUpdateEdgeAgentState))
	mux.HandleFunc("DELETE /api/v1/edge/agents/{agentId}", s.rbac.Middleware("assets:manage", s.handleDeleteEdgeAgent))
	mux.HandleFunc("POST /api/v1/edge/agents/{agentId}/probe", s.rbac.Middleware("assets:manage", s.handleProbeViaEdgeAgent))

	mux.HandleFunc("GET /api/v1/system/ha-status", s.rbac.Middleware("settings:manage", s.handleGetHaStatus))
	mux.HandleFunc("POST /api/v1/system/dist-lock/acquire", s.rbac.Middleware("settings:manage", s.handleAcquireDistLock))

	// D-Phase 2: GitOps PR Pipeline & PAM Password Rotation
	mux.HandleFunc("GET /api/v1/gitops/repos", s.rbac.Middleware("workflows:manage", s.handleListGitOpsRepos))
	mux.HandleFunc("POST /api/v1/gitops/repos", s.rbac.Middleware("workflows:manage", s.handleSaveGitOpsRepo))
	mux.HandleFunc("DELETE /api/v1/gitops/repos/{repoId}", s.rbac.Middleware("workflows:manage", s.handleDeleteGitOpsRepo))
	mux.HandleFunc("GET /api/v1/gitops/runs", s.rbac.Middleware("workflows:manage", s.handleListGitOpsRuns))
	mux.HandleFunc("POST /api/v1/gitops/repos/{repoId}/simulate", s.rbac.Middleware("workflows:manage", s.handleSimulateGitOpsRepo))
	mux.HandleFunc("POST /api/v1/callbacks/gitops/{repoId}", s.handleGitOpsWebhook)
	mux.HandleFunc("GET /api/v1/pam/policies", s.rbac.Middleware("assets:manage", s.handleListPamPolicies))
	mux.HandleFunc("POST /api/v1/pam/policies", s.rbac.Middleware("assets:manage", s.handleSavePamPolicy))
	mux.HandleFunc("DELETE /api/v1/pam/policies/{policyId}", s.rbac.Middleware("assets:manage", s.handleDeletePamPolicy))
	mux.HandleFunc("POST /api/v1/pam/policies/{policyId}/rotate-now", s.rbac.Middleware("assets:manage", s.handleRotatePamPolicyNow))
	mux.HandleFunc("GET /api/v1/pam/logs", s.rbac.Middleware("assets:manage", s.handleListPamLogs))

	// D-Phase 3: Guacamole RDP/VNC Bastion, Backup Drills, External Vault KMS & Terraform IaC
	mux.HandleFunc("GET /api/v1/guac/status", s.rbac.Middleware("ssh:connect", s.handleGuacStatus))
	mux.HandleFunc("GET /api/v1/guac/sessions", s.rbac.Middleware("ssh:connect", s.handleListGuacSessions))
	mux.HandleFunc("POST /api/v1/guac/sessions/{sessionId}/terminate", s.rbac.Middleware("server_ops:control", s.handleTerminateGuacSession))
	mux.HandleFunc("GET /api/v1/guac/{assetId}/ws", s.rbac.Middleware("ssh:connect", s.handleGuacWS))
	mux.HandleFunc("GET /api/v1/backup-drills/plans", s.rbac.Middleware("assets:manage", s.handleListBackupDrillPlans))
	mux.HandleFunc("POST /api/v1/backup-drills/plans", s.rbac.Middleware("assets:manage", s.handleSaveBackupDrillPlan))
	mux.HandleFunc("DELETE /api/v1/backup-drills/plans/{planId}", s.rbac.Middleware("assets:manage", s.handleDeleteBackupDrillPlan))
	mux.HandleFunc("POST /api/v1/backup-drills/plans/{planId}/run-now", s.rbac.Middleware("assets:manage", s.handleRunBackupDrillNow))
	mux.HandleFunc("GET /api/v1/backup-drills/runs", s.rbac.Middleware("assets:manage", s.handleListBackupDrillRuns))
	mux.HandleFunc("GET /api/v1/security/kms", s.rbac.Middleware("settings:manage", s.handleGetExternalKmsConfig))
	mux.HandleFunc("PUT /api/v1/security/kms", s.rbac.Middleware("settings:manage", s.handlePutExternalKmsConfig))
	mux.HandleFunc("POST /api/v1/security/kms/test", s.rbac.Middleware("settings:manage", s.handleTestExternalKms))
	mux.HandleFunc("POST /api/v1/security/kms/sync-asset/{assetId}", s.rbac.Middleware("assets:manage", s.handleSyncAssetKms))
	mux.HandleFunc("GET /api/v1/iac/terraform/export", s.rbac.Middleware("settings:manage", s.handleExportTerraformHCL))

	mux.HandleFunc("GET /api/v1/openapi.json", s.handleOpenAPIJSON)
	mux.HandleFunc("GET /api/v1/openapi.yaml", s.handleOpenAPIYAML)
	mux.HandleFunc("GET /api/v1/docs", s.handleOpenAPIDocsPage)
	mux.HandleFunc("GET /metrics", s.handlePrometheusMetrics)

	// SPA Static fallback
	mux.Handle("/", s.spa)

	return s.recoverMiddleware(s.telemetryMiddleware(s.metricsMiddleware(s.ipAllowlistMiddleware(mux))))
}

type metricsResponseRecorder struct {
	http.ResponseWriter
	status int
}

func (m *metricsResponseRecorder) WriteHeader(code int) {
	m.status = code
	m.ResponseWriter.WriteHeader(code)
}

func (m *metricsResponseRecorder) Flush() {
	if fl, ok := m.ResponseWriter.(http.Flusher); ok {
		fl.Flush()
	}
}

func (m *metricsResponseRecorder) Hijack() (net.Conn, *bufio.ReadWriter, error) {
	if hj, ok := m.ResponseWriter.(http.Hijacker); ok {
		return hj.Hijack()
	}
	return nil, nil, errors.New("hijacker not supported")
}

func (m *metricsResponseRecorder) Unwrap() http.ResponseWriter {
	return m.ResponseWriter
}

func (s *Server) metricsMiddleware(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		start := time.Now()
		s.httpRequests.Add(1)
		rec := &metricsResponseRecorder{ResponseWriter: w, status: http.StatusOK}
		next.ServeHTTP(rec, r)
		durMs := time.Since(start).Milliseconds()
		if durMs > 0 {
			s.httpDurationMsSum.Add(uint64(durMs))
		}
		switch {
		case rec.status >= 500:
			s.httpStatus5xx.Add(1)
		case rec.status >= 400:
			s.httpStatus4xx.Add(1)
		case rec.status >= 300:
			s.httpStatus3xx.Add(1)
		default:
			s.httpStatus2xx.Add(1)
		}
	})
}

func (s *Server) recoverMiddleware(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		defer func() {
			if rec := recover(); rec != nil {
				log.Printf("http panic on %s %s: %v\n%s", r.Method, r.URL.Path, rec, string(debug.Stack()))
				writeError(w, http.StatusInternalServerError, "internal_error", "服务器内部错误")
			}
		}()
		next.ServeHTTP(w, r)
	})
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	if status != http.StatusNoContent && v != nil {
		_ = json.NewEncoder(w).Encode(v)
	}
}

func writeError(w http.ResponseWriter, status int, code, msg string) {
	writeJSON(w, status, map[string]any{
		"error": map[string]string{
			"code":    code,
			"message": msg,
		},
	})
}

func decodeJSON(r *http.Request, dst any) error {
	defer r.Body.Close()
	dec := json.NewDecoder(io.LimitReader(r.Body, 4*1024*1024))
	return dec.Decode(dst)
}

func clientIP(r *http.Request) string {
	if xff := strings.TrimSpace(r.Header.Get("X-Forwarded-For")); xff != "" {
		if idx := strings.IndexByte(xff, ','); idx > 0 {
			return strings.TrimSpace(xff[:idx])
		}
		return xff
	}
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err == nil {
		return host
	}
	return r.RemoteAddr
}

func parseLimitOffset(r *http.Request, defaultLimit int) (int, int) {
	limit := defaultLimit
	offset := 0
	if l, err := strconv.Atoi(r.URL.Query().Get("limit")); err == nil && l > 0 && l <= 500 {
		limit = l
	}
	if o, err := strconv.Atoi(r.URL.Query().Get("offset")); err == nil && o >= 0 {
		offset = o
	}
	return limit, offset
}

func (s *Server) handleHealth(w http.ResponseWriter, r *http.Request) {
	dbErr := s.store.Ping(r.Context())
	userCount, _ := s.store.CountUsers(r.Context())
	workerStatus := "unavailable"
	var workerPing worker.PingResult
	if s.worker != nil {
		if res, err := s.worker.Ping(r.Context()); err == nil {
			workerStatus = res.Status
			workerPing = res
		}
	}
	statusCode := http.StatusOK
	status := "ok"
	if dbErr != nil {
		statusCode = http.StatusServiceUnavailable
		status = "degraded"
	}
	writeJSON(w, statusCode, map[string]any{
		"status":                  status,
		"dbDriver":                string(s.store.Dialect()),
		"sqliteSingleNodeWarning": s.store.Dialect() == db.DialectSQLite,
		"needsBootstrap":          userCount == 0,
		"bootstrapRequired":       userCount == 0,
		"workerStatus":            workerStatus,
		"worker":                  workerPing,
	})
}

func (s *Server) handleBootstrap(w http.ResponseWriter, r *http.Request) {
	var req struct {
		Username    string `json:"username"`
		DisplayName string `json:"displayName"`
		Email       string `json:"email"`
		Password    string `json:"password"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", "请求体 JSON 格式错误")
		return
	}
	u, err := s.auth.BootstrapSuperAdmin(r.Context(), req.Username, req.DisplayName, req.Email, req.Password)
	if errors.Is(err, auth.ErrAlreadyBootstrapped) {
		writeError(w, http.StatusConflict, "already_bootstrapped", err.Error())
		return
	}
	if err != nil {
		writeError(w, http.StatusBadRequest, "bootstrap_failed", err.Error())
		return
	}
	pair, err := s.auth.Login(r.Context(), auth.LoginRequest{
		Mode:     "local",
		Username: req.Username,
		Password: req.Password,
	})
	if err != nil {
		writeError(w, http.StatusInternalServerError, "bootstrap_login_failed", err.Error())
		return
	}
	s.auth.SetRefreshCookie(w, pair.RefreshToken, s.cfg.CookieSecure)
	_ = s.audit.Record(r.Context(), u.ID, u.Username, "", "", "login", "bootstrap_super_admin", "medium", clientIP(r), nil)
	writeJSON(w, http.StatusCreated, map[string]any{
		"user":         pair.User,
		"accessToken":  pair.AccessToken,
		"expiresInSec": pair.ExpiresInSec,
	})
}

func (s *Server) handleLogin(w http.ResponseWriter, r *http.Request) {
	var req auth.LoginRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", "请求体 JSON 格式错误")
		return
	}
	pair, err := s.auth.Login(r.Context(), req)
	if err != nil {
		risk := "medium"
		if errors.Is(err, auth.ErrAccountLocked) {
			risk = "high"
		}
		_ = s.audit.Record(r.Context(), "", req.Username, "", "", "login", "login_failed", risk, clientIP(r), map[string]any{"reason": err.Error()})
		status := http.StatusUnauthorized
		if errors.Is(err, auth.ErrAccountLocked) || errors.Is(err, auth.ErrAccountDisabled) {
			status = http.StatusForbidden
		}
		writeError(w, status, "login_failed", err.Error())
		return
	}
	s.auth.SetRefreshCookie(w, pair.RefreshToken, s.cfg.CookieSecure)
	_ = s.audit.Record(r.Context(), pair.User.ID, pair.User.Username, "", "", "login", "login_success", "low", clientIP(r), map[string]any{"mode": req.Mode})
	writeJSON(w, http.StatusOK, pair)
}

func (s *Server) handleRefresh(w http.ResponseWriter, r *http.Request) {
	c, err := r.Cookie(auth.RefreshCookieName)
	if err != nil || c.Value == "" {
		writeError(w, http.StatusUnauthorized, "missing_refresh_cookie", "缺少刷新令牌")
		return
	}
	pair, err := s.auth.Refresh(r.Context(), c.Value)
	if err != nil {
		writeError(w, http.StatusUnauthorized, "refresh_failed", err.Error())
		return
	}
	s.auth.SetRefreshCookie(w, pair.RefreshToken, s.cfg.CookieSecure)
	writeJSON(w, http.StatusOK, pair)
}

func (s *Server) handleMe(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	writeJSON(w, http.StatusOK, p)
}

func (s *Server) handleChangePassword(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		OldPassword string `json:"oldPassword"`
		NewPassword string `json:"newPassword"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", "请求体 JSON 格式错误")
		return
	}
	pair, err := s.auth.ChangePassword(r.Context(), p.User.ID, req.OldPassword, req.NewPassword)
	if err != nil {
		writeError(w, http.StatusBadRequest, "change_password_failed", err.Error())
		return
	}
	s.auth.SetRefreshCookie(w, pair.RefreshToken, s.cfg.CookieSecure)
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "login", "change_password", "medium", clientIP(r), nil)
	writeJSON(w, http.StatusOK, pair)
}

func (s *Server) handleLogout(w http.ResponseWriter, r *http.Request) {
	http.SetCookie(w, &http.Cookie{
		Name:     auth.RefreshCookieName,
		Value:    "",
		Path:     "/api/v1/auth",
		HttpOnly: true,
		Secure:   s.cfg.CookieSecure,
		SameSite: http.SameSiteLaxMode,
		MaxAge:   -1,
	})
	w.WriteHeader(http.StatusNoContent)
}

func (s *Server) handleGetProviders(w http.ResponseWriter, r *http.Request) {
	cfg, err := s.auth.GetProviderConfig(r.Context())
	if err != nil {
		writeError(w, http.StatusInternalServerError, "load_failed", err.Error())
		return
	}
	cfg.OIDC.ClientSecret = "" // redact secret
	writeJSON(w, http.StatusOK, cfg)
}

func (s *Server) handlePutProviders(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var cfg auth.ProviderConfig
	if err := decodeJSON(r, &cfg); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if err := s.auth.SaveProviderConfig(r.Context(), cfg); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "rbac", "update_auth_providers", "high", clientIP(r), nil)
	cfg.OIDC.ClientSecret = ""
	writeJSON(w, http.StatusOK, cfg)
}
