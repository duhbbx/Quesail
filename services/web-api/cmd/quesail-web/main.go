package main

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log"
	"net/http"
	"os"
	"os/signal"
	"strings"
	"syscall"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/audit"
	"github.com/quesail/quesail/services/web-api/internal/auth"
	"github.com/quesail/quesail/services/web-api/internal/config"
	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/httpapi"
	"github.com/quesail/quesail/services/web-api/internal/inspection"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/recording"
	"github.com/quesail/quesail/services/web-api/internal/sshproxy"
	"github.com/quesail/quesail/services/web-api/internal/ticket"
	"github.com/quesail/quesail/services/web-api/internal/worker"
	"github.com/quesail/quesail/services/web-api/internal/workflow"
)

func main() {
	cfg, err := config.ParseFlags(os.Args[1:])
	if err != nil {
		log.Fatalf("config error: %v", err)
	}

	rootCtx, stop := signal.NotifyContext(context.Background(), syscall.SIGINT, syscall.SIGTERM)
	defer stop()

	store, err := db.Open(rootCtx, cfg.DBDriver, cfg.DBDSN)
	if err != nil {
		log.Fatalf("metadata store open failed: %v", err)
	}
	defer store.Close()

	if cfg.ImportQuesail != "" {
		if err := runImportQuesail(rootCtx, store, cfg.ImportQuesail, os.Stdin, os.Stdout); err != nil {
			log.Fatalf("import-quesail failed: %v", err)
		}
		return
	}

	if err := seedBuiltinWorkflowPresets(rootCtx, store); err != nil {
		log.Printf("warning: seed built-in workflow presets failed: %v", err)
	}

	vault, err := crypto.NewVault(cfg.MasterKey, cfg.PrevMasterKey)
	if err != nil {
		log.Fatalf("crypto vault init failed: %v", err)
	}

	var recStorage recording.RecordingStorage
	if strings.EqualFold(cfg.StorageBackend, "s3") {
		recStorage, err = recording.NewS3Storage(recording.S3Config{
			Endpoint:  cfg.S3Endpoint,
			Region:    cfg.S3Region,
			Bucket:    cfg.S3Bucket,
			AccessKey: cfg.S3AccessKey,
			SecretKey: cfg.S3SecretKey,
			Prefix:    cfg.S3Prefix,
			PathStyle: cfg.S3PathStyle,
		})
	} else {
		recStorage, err = recording.NewLocalFSStorage(cfg.RecordingsDir)
	}
	if err != nil {
		log.Fatalf("recording storage init failed: %v", err)
	}

	workerClient := worker.NewUDSClient(cfg.WorkerSocket)
	defer workerClient.Close()
	workerSup := worker.NewSupervisor(cfg.WorkerBin, cfg.WorkerSocket, workerClient)
	workerSup.Start(rootCtx)
	defer workerSup.Stop()

	auditSvc := audit.NewService(store)
	authSvc := auth.NewService(store, cfg.JWTSecret, cfg.AccessTokenTTL, cfg.RefreshTokenTTL, cfg.MaxFailedLogins, cfg.LockoutDuration)
	enforcer := rbac.NewEnforcer(store, authSvc)
	ticketSvc := ticket.NewService(store, vault, workerClient, auditSvc)
	ticketSvc.SetDriversDir(cfg.DriversDir)
	inspectSvc := inspection.NewService(store, vault, workerClient, auditSvc)
	inspectSvc.SetDriversDir(cfg.DriversDir)
	inspectSvc.StartScheduler(rootCtx)
	defer inspectSvc.Stop()

	sshSvc := sshproxy.NewService(store, vault, workerClient, auditSvc, recStorage, cfg.RecordingMaxByte)

	// Periodic recording TTL cleanup goroutine.
	go func() {
		ticker := time.NewTicker(6 * time.Hour)
		defer ticker.Stop()
		for {
			select {
			case <-rootCtx.Done():
				return
			case <-ticker.C:
				if removed, err := recording.CleanupExpired(rootCtx, store, recStorage, cfg.RecordingTTLDays); err == nil && removed > 0 {
					log.Printf("cleaned %d expired SSH recordings", removed)
				}
			}
		}
	}()

	apiSrv := httpapi.NewServer(httpapi.Deps{
		Config:     cfg,
		Store:      store,
		Vault:      vault,
		Auth:       authSvc,
		RBAC:       enforcer,
		Worker:     workerClient,
		Ticket:     ticketSvc,
		Inspection: inspectSvc,
		SSH:        sshSvc,
		RecStorage: recStorage,
		Audit:      auditSvc,
	})
	defer apiSrv.Close()

	httpSrv := &http.Server{
		Addr:              cfg.ListenAddr,
		Handler:           apiSrv.Handler(),
		ReadHeaderTimeout: 10 * time.Second,
	}

	go func() {
		log.Printf("quesail-web listening on %s (db=%s)", cfg.ListenAddr, cfg.DBDriver)
		if err := httpSrv.ListenAndServe(); err != nil && !errors.Is(err, http.ErrServerClosed) {
			log.Fatalf("http server error: %v", err)
		}
	}()

	<-rootCtx.Done()
	log.Printf("quesail-web shutting down gracefully...")
	shutdownCtx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()
	_ = httpSrv.Shutdown(shutdownCtx)
}

func seedBuiltinWorkflowPresets(ctx context.Context, store *db.Store) error {
	tpls, err := store.ListWorkflowTemplates(ctx)
	if err != nil {
		return err
	}
	existing := make(map[string]bool, len(tpls))
	for _, t := range tpls {
		existing[t.TplName] = true
	}
	seeded := 0
	for _, p := range workflow.BuiltInPresets() {
		if existing[p.Name] {
			continue
		}
		matchRaw, _ := json.Marshal(p.Match)
		graphRaw, _ := json.Marshal(p.Graph)
		tpl, _, err := store.SaveWorkflowDraft(ctx, db.WorkflowTemplate{
			TplName:   p.Name,
			IsEnabled: p.AutoPublish,
			MatchJSON: matchRaw,
		}, graphRaw, "system")
		if err != nil {
			return err
		}
		if p.AutoPublish {
			if _, err := store.PublishWorkflowVersion(ctx, tpl.ID, graphRaw, "system"); err != nil {
				return err
			}
		}
		seeded++
	}
	if seeded > 0 {
		log.Printf("seeded %d built-in workflow preset templates", seeded)
	}
	return nil
}

func runImportQuesail(ctx context.Context, store *db.Store, source string, stdin io.Reader, stdout io.Writer) error {
	if err := store.Ping(ctx); err != nil {
		return fmt.Errorf("metadata store ping failed: %w", err)
	}
	var raw []byte
	var err error
	if source == "-" {
		raw, err = io.ReadAll(io.LimitReader(stdin, 16*1024*1024))
	} else {
		raw, err = os.ReadFile(source)
	}
	if err != nil {
		return fmt.Errorf("read import payload: %w", err)
	}
	var req httpapi.QuesailImportRequest
	if err := json.Unmarshal(raw, &req); err != nil {
		return fmt.Errorf("parse import json: %w", err)
	}
	res, err := httpapi.ImportQuesailConnections(ctx, store, req)
	if err != nil {
		return fmt.Errorf("import connections: %w", err)
	}
	return json.NewEncoder(stdout).Encode(res)
}
