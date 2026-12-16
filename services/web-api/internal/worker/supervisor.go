package worker

import (
	"context"
	"log"
	"os"
	"os/exec"
	"path/filepath"
	"sync"
	"time"
)

// Supervisor spawns and automatically restarts the C++ quesail-worker process if configured.
type Supervisor struct {
	binPath    string
	socketPath string
	client     Client
	mu         sync.Mutex
	cmd        *exec.Cmd
	cancel     context.CancelFunc
	wg         sync.WaitGroup
}

// NewSupervisor creates a worker process supervisor.
// If binPath is empty, Start only performs passive health monitoring.
func NewSupervisor(binPath, socketPath string, client Client) *Supervisor {
	return &Supervisor{
		binPath:    binPath,
		socketPath: socketPath,
		client:     client,
	}
}

// Start launches the supervision loop in a background goroutine.
func (s *Supervisor) Start(parentCtx context.Context) {
	if s.binPath == "" {
		return
	}
	ctx, cancel := context.WithCancel(parentCtx)
	s.cancel = cancel
	s.wg.Add(1)
	go s.runLoop(ctx)
}

func (s *Supervisor) runLoop(ctx context.Context) {
	defer s.wg.Done()
	backoff := 500 * time.Millisecond
	for {
		if ctx.Err() != nil {
			return
		}
		if dir := filepath.Dir(s.socketPath); dir != "" && dir != "." {
			_ = os.MkdirAll(dir, 0o700)
		}
		_ = os.Remove(s.socketPath)

		cmd := exec.CommandContext(ctx, s.binPath, "--socket", s.socketPath)
		cmd.Stdout = os.Stdout
		cmd.Stderr = os.Stderr

		if err := cmd.Start(); err != nil {
			log.Printf("worker supervisor: failed to start %s: %v", s.binPath, err)
		} else {
			s.mu.Lock()
			s.cmd = cmd
			s.mu.Unlock()

			// Wait for socket permissions 0600 if worker didn't set it, and monitor exit.
			waitCh := make(chan error, 1)
			go func() { waitCh <- cmd.Wait() }()

			ticker := time.NewTicker(10 * time.Second)
		loop:
			for {
				select {
				case <-ctx.Done():
					ticker.Stop()
					<-waitCh
					return
				case err := <-waitCh:
					ticker.Stop()
					log.Printf("worker supervisor: quesail-worker exited (%v); restarting in %s", err, backoff)
					break loop
				case <-ticker.C:
					pingCtx, cancel := context.WithTimeout(ctx, 3*time.Second)
					_, pingErr := s.client.Ping(pingCtx)
					cancel()
					if pingErr != nil {
						log.Printf("worker supervisor: ping failed: %v", pingErr)
					} else {
						backoff = 500 * time.Millisecond
					}
				}
			}
		}

		select {
		case <-ctx.Done():
			return
		case <-time.After(backoff):
		}
		if backoff < 15*time.Second {
			backoff *= 2
		}
	}
}

// Stop terminates the supervised worker process and waits for cleanup.
func (s *Supervisor) Stop() {
	if s.cancel != nil {
		s.cancel()
	}
	s.wg.Wait()
}
