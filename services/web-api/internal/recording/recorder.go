// Package recording implements output-only asciinema v2 (.cast.gz) recording and storage.
package recording

import (
	"compress/gzip"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
)

const DefaultMaxRecordingBytes int64 = 50 * 1024 * 1024 // 50 MiB

// RecordingStorage abstracts recording artifact persistence (local FS, NFS mount, or S3 adapter).
type RecordingStorage interface {
	OpenWriter(ctx context.Context, key string) (io.WriteCloser, error)
	OpenReader(ctx context.Context, key string) (io.ReadCloser, error)
	Delete(ctx context.Context, key string) error
	Stat(ctx context.Context, key string) (int64, error)
}

// LocalFSStorage stores .cast.gz files safely under a root directory.
type LocalFSStorage struct {
	baseDir string
}

// NewLocalFSStorage constructs a LocalFSStorage rooted at baseDir.
func NewLocalFSStorage(baseDir string) (*LocalFSStorage, error) {
	if baseDir == "" {
		baseDir = "./data/recordings"
	}
	abs, err := filepath.Abs(baseDir)
	if err != nil {
		return nil, err
	}
	if err := os.MkdirAll(abs, 0o750); err != nil {
		return nil, err
	}
	return &LocalFSStorage{baseDir: abs}, nil
}

func (s *LocalFSStorage) resolve(key string) (string, error) {
	clean := filepath.Clean(strings.TrimLeft(key, "/\\"))
	if clean == "." || clean == ".." || strings.HasPrefix(clean, "..") {
		return "", errors.New("invalid recording storage key")
	}
	target := filepath.Join(s.baseDir, clean)
	if !strings.HasPrefix(target, s.baseDir+string(filepath.Separator)) {
		return "", errors.New("recording path escapes base directory")
	}
	return target, nil
}

func (s *LocalFSStorage) OpenWriter(_ context.Context, key string) (io.WriteCloser, error) {
	p, err := s.resolve(key)
	if err != nil {
		return nil, err
	}
	if err := os.MkdirAll(filepath.Dir(p), 0o750); err != nil {
		return nil, err
	}
	return os.OpenFile(p, os.O_CREATE|os.O_WRONLY|os.O_TRUNC, 0o640)
}

func (s *LocalFSStorage) OpenReader(_ context.Context, key string) (io.ReadCloser, error) {
	p, err := s.resolve(key)
	if err != nil {
		return nil, err
	}
	return os.Open(p)
}

func (s *LocalFSStorage) Delete(_ context.Context, key string) error {
	p, err := s.resolve(key)
	if err != nil {
		return err
	}
	err = os.Remove(p)
	if errors.Is(err, os.ErrNotExist) {
		return nil
	}
	return err
}

func (s *LocalFSStorage) Stat(_ context.Context, key string) (int64, error) {
	p, err := s.resolve(key)
	if err != nil {
		return 0, err
	}
	info, err := os.Stat(p)
	if err != nil {
		return 0, err
	}
	return info.Size(), nil
}

// countingWriter tracks compressed bytes written to the storage sink.
type countingWriter struct {
	w     io.WriteCloser
	bytes atomic.Int64
}

func (c *countingWriter) Write(p []byte) (int, error) {
	n, err := c.w.Write(p)
	c.bytes.Add(int64(n))
	return n, err
}

func (c *countingWriter) Close() error {
	return c.w.Close()
}

// CastStats summarizes a closed asciinema recording.
type CastStats struct {
	FileBytes  int64
	DurationMs int64
	Truncated  bool
	StartedMs  int64
	EndedMs    int64
}

// CastWriter writes output-only ("o") asciinema v2 events into a gzip stream (.cast.gz).
// Stdin ("i") events are intentionally unsupported to protect blind-typed secrets.
type CastWriter struct {
	mu          sync.Mutex
	cw          *countingWriter
	gz          *gzip.Writer
	startedAt   time.Time
	maxBytes    int64
	rawWritten  int64
	truncated   bool
	closed      bool
	onTruncated func()
}

// NewCastWriter opens a .cast.gz writer and writes the asciinema v2 header.
func NewCastWriter(sink io.WriteCloser, cols, rows int, maxBytes int64, onTruncated func()) (*CastWriter, error) {
	if cols <= 0 {
		cols = 80
	}
	if rows <= 0 {
		rows = 24
	}
	if maxBytes <= 0 {
		maxBytes = DefaultMaxRecordingBytes
	}
	cw := &countingWriter{w: sink}
	gz := gzip.NewWriter(cw)
	now := time.Now()
	hdr, err := json.Marshal(struct {
		Version   int   `json:"version"`
		Width     int   `json:"width"`
		Height    int   `json:"height"`
		Timestamp int64 `json:"timestamp"`
	}{
		Version:   2,
		Width:     cols,
		Height:    rows,
		Timestamp: now.Unix(),
	})
	if err != nil {
		_ = gz.Close()
		_ = cw.Close()
		return nil, err
	}
	hdrLine := append(hdr, '\n')
	if _, err := gz.Write(hdrLine); err != nil {
		_ = gz.Close()
		_ = cw.Close()
		return nil, err
	}
	return &CastWriter{
		cw:          cw,
		gz:          gz,
		startedAt:   now,
		maxBytes:    maxBytes,
		rawWritten:  int64(len(hdrLine)),
		onTruncated: onTruncated,
	}, nil
}

// WriteOutput appends an output-only ("o") frame to the .cast.gz recording.
func (w *CastWriter) WriteOutput(data []byte) error {
	if len(data) == 0 {
		return nil
	}
	w.mu.Lock()
	defer w.mu.Unlock()
	if w.closed || w.truncated {
		return nil
	}
	elapsed := time.Since(w.startedAt).Seconds()
	frame, err := json.Marshal([]any{elapsed, "o", string(data)})
	if err != nil {
		return err
	}
	line := append(frame, '\n')
	if w.rawWritten+int64(len(line)) > w.maxBytes {
		w.truncated = true
		if w.onTruncated != nil {
			w.onTruncated()
		}
		return nil
	}
	if _, err := w.gz.Write(line); err != nil {
		return err
	}
	w.rawWritten += int64(len(line))
	return nil
}

// Truncated reports whether the recording hit the per-session byte cap.
func (w *CastWriter) Truncated() bool {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.truncated
}

// Close finalizes the gzip trailer and closes the underlying storage writer.
func (w *CastWriter) Close() (CastStats, error) {
	w.mu.Lock()
	defer w.mu.Unlock()
	if w.closed {
		return CastStats{
			FileBytes:  w.cw.bytes.Load(),
			DurationMs: time.Since(w.startedAt).Milliseconds(),
			Truncated:  w.truncated,
			StartedMs:  w.startedAt.UnixMilli(),
			EndedMs:    time.Now().UnixMilli(),
		}, nil
	}
	w.closed = true
	gzErr := w.gz.Close()
	sinkErr := w.cw.Close()
	ended := time.Now()
	return CastStats{
		FileBytes:  w.cw.bytes.Load(),
		DurationMs: ended.Sub(w.startedAt).Milliseconds(),
		Truncated:  w.truncated,
		StartedMs:  w.startedAt.UnixMilli(),
		EndedMs:    ended.UnixMilli(),
	}, errors.Join(gzErr, sinkErr)
}

// ReadCastPlaintext decompresses a .cast.gz reader into a plain asciinema v2 .cast stream.
func ReadCastPlaintext(r io.Reader) ([]byte, error) {
	gz, err := gzip.NewReader(r)
	if err != nil {
		return nil, fmt.Errorf("open gzip cast: %w", err)
	}
	defer gz.Close()
	return io.ReadAll(io.LimitReader(gz, DefaultMaxRecordingBytes+1024*1024))
}

// CleanupExpired deletes recordings older than ttlDays from metadata DB and storage backend.
func CleanupExpired(ctx context.Context, store *db.Store, storage RecordingStorage, ttlDays int) (int, error) {
	if ttlDays <= 0 || store == nil || storage == nil {
		return 0, nil
	}
	cutoff := time.Now().Add(-time.Duration(ttlDays) * 24 * time.Hour).UnixMilli()
	keys, err := store.DeleteExpiredSSHRecordings(ctx, cutoff)
	if err != nil {
		return 0, err
	}
	for _, k := range keys {
		_ = storage.Delete(ctx, k)
	}
	return len(keys), nil
}
