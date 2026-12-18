package recording

import (
	"context"
	"io"
	"net/http"
	"net/http/httptest"
	"strconv"
	"strings"
	"sync"
	"testing"
)

func TestS3StoragePutGetStatDeleteWithSigV4(t *testing.T) {
	var mu sync.Mutex
	objects := map[string][]byte{}
	var lastAuth string

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		mu.Lock()
		defer mu.Unlock()
		lastAuth = r.Header.Get("Authorization")
		switch r.Method {
		case http.MethodPut:
			b, _ := io.ReadAll(r.Body)
			objects[r.URL.Path] = b
			w.WriteHeader(http.StatusOK)
		case http.MethodGet:
			b, ok := objects[r.URL.Path]
			if !ok {
				w.WriteHeader(http.StatusNotFound)
				return
			}
			w.WriteHeader(http.StatusOK)
			_, _ = w.Write(b)
		case http.MethodHead:
			b, ok := objects[r.URL.Path]
			if !ok {
				w.WriteHeader(http.StatusNotFound)
				return
			}
			w.Header().Set("Content-Length", strconv.Itoa(len(b)))
			w.WriteHeader(http.StatusOK)
		case http.MethodDelete:
			delete(objects, r.URL.Path)
			w.WriteHeader(http.StatusNoContent)
		}
	}))
	defer srv.Close()

	st, err := NewS3Storage(S3Config{
		Endpoint:  srv.URL,
		Region:    "us-east-1",
		Bucket:    "quesail-recordings",
		AccessKey: "minioadmin",
		SecretKey: "miniosecret",
		Prefix:    "prod",
		PathStyle: true,
	})
	if err != nil {
		t.Fatalf("NewS3Storage: %v", err)
	}

	ctx := context.Background()
	wc, err := st.OpenWriter(ctx, "2026/12/sess-1.cast.gz")
	if err != nil {
		t.Fatalf("OpenWriter: %v", err)
	}
	payload := "cast-v2-sample-payload-123456"
	if _, err := wc.Write([]byte(payload)); err != nil {
		t.Fatalf("Write: %v", err)
	}
	if err := wc.Close(); err != nil {
		t.Fatalf("Close (upload): %v", err)
	}

	if !strings.Contains(lastAuth, "AWS4-HMAC-SHA256") || !strings.Contains(lastAuth, "Signature=") {
		t.Fatalf("expected SigV4 Authorization header, got %q", lastAuth)
	}

	rc, err := st.OpenReader(ctx, "2026/12/sess-1.cast.gz")
	if err != nil {
		t.Fatalf("OpenReader: %v", err)
	}
	got, _ := io.ReadAll(rc)
	_ = rc.Close()
	if string(got) != payload {
		t.Fatalf("downloaded payload mismatch: got %q want %q", string(got), payload)
	}

	if size, sErr := st.Stat(ctx, "2026/12/sess-1.cast.gz"); sErr != nil || size != int64(len(payload)) {
		t.Fatalf("Stat size = %d (err=%v), want %d", size, sErr, len(payload))
	}

	if err := st.Delete(ctx, "2026/12/sess-1.cast.gz"); err != nil {
		t.Fatalf("Delete: %v", err)
	}
	if _, err := st.OpenReader(ctx, "2026/12/sess-1.cast.gz"); err == nil {
		t.Fatalf("expected 404 after delete")
	}
}
