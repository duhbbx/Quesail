package main

import (
	"context"
	"errors"
	"log"
	"net/http"
	"os"
	"os/signal"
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

	vault, err := crypto.NewVault(cfg.MasterKey, cfg.PrevMasterKey)
	if err != nil {
		log.Fatalf("crypto vault init failed: %v", err)
	}

	recStorage, err := recording.NewLocalFSStorage(cfg.RecordingsDir)
	if err != nil {
		log.Fatalf("recording storage init failed: %v", err)
	}

	workerClient := worker.NewUDSClient(cfg.WorkerSocket)
	workerSup := worker.NewSupervisor(cfg.WorkerBin, cfg.WorkerSocket, workerClient)
	workerSup.Start(rootCtx)
	defer workerSup.Stop()

	auditSvc := audit.NewService(store)
	authSvc := auth.NewService(store, cfg.JWTSecret, cfg.AccessTokenTTL, cfg.RefreshTokenTTL, cfg.MaxFailedLogins, cfg.LockoutDuration)
	enforcer := rbac.NewEnforcer(store, authSvc)
	ticketSvc := ticket.NewService(store, vault, workerClient, auditSvc)
	inspectSvc := inspection.NewService(store, vault, workerClient, auditSvc)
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
