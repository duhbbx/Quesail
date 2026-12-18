package recording

import (
	"bytes"
	"context"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"path"
	"sort"
	"strconv"
	"strings"
	"time"
)

// S3Config configures S3 / MinIO / Aliyun OSS compatible object storage via pure-Go AWS SigV4.
type S3Config struct {
	Endpoint  string
	Region    string
	Bucket    string
	AccessKey string
	SecretKey string
	Prefix    string
	PathStyle bool
}

// S3Storage persists SSH recordings and exported artifacts in S3-compatible object storage.
type S3Storage struct {
	cfg        S3Config
	baseURL    *url.URL
	httpClient *http.Client
}

// NewS3Storage validates config and builds a pure-Go SigV4 S3Storage adapter.
func NewS3Storage(cfg S3Config) (*S3Storage, error) {
	if strings.TrimSpace(cfg.Endpoint) == "" {
		return nil, errors.New("S3 endpoint is required")
	}
	if strings.TrimSpace(cfg.Bucket) == "" {
		return nil, errors.New("S3 bucket is required")
	}
	u, err := url.Parse(strings.TrimRight(strings.TrimSpace(cfg.Endpoint), "/"))
	if err != nil {
		return nil, fmt.Errorf("parse s3 endpoint: %w", err)
	}
	if cfg.Region == "" {
		cfg.Region = "us-east-1"
	}
	cfg.Prefix = strings.Trim(strings.TrimSpace(cfg.Prefix), "/")
	return &S3Storage{
		cfg:        cfg,
		baseURL:    u,
		httpClient: &http.Client{Timeout: 60 * time.Second},
	}, nil
}

func (s *S3Storage) objectURL(key string) (string, string, error) {
	clean := strings.TrimLeft(path.Clean("/"+strings.ReplaceAll(key, "\\", "/")), "/")
	if clean == "" || clean == "." || strings.HasPrefix(clean, "..") {
		return "", "", errors.New("invalid S3 object key")
	}
	objKey := clean
	if s.cfg.Prefix != "" {
		objKey = s.cfg.Prefix + "/" + clean
	}
	u := *s.baseURL
	if s.cfg.PathStyle {
		u.Path = strings.TrimRight(u.Path, "/") + "/" + s.cfg.Bucket + "/" + objKey
	} else {
		u.Host = s.cfg.Bucket + "." + u.Host
		u.Path = strings.TrimRight(u.Path, "/") + "/" + objKey
	}
	return u.String(), u.EscapedPath(), nil
}

func (s *S3Storage) signRequest(req *http.Request, canonicalURI string, payloadHash string) {
	if s.cfg.AccessKey == "" || s.cfg.SecretKey == "" {
		return
	}
	now := time.Now().UTC()
	amzDate := now.Format("20060102T150405Z")
	dateStamp := now.Format("20060102")
	if payloadHash == "" {
		sum := sha256.Sum256(nil)
		payloadHash = hex.EncodeToString(sum[:])
	}
	req.Header.Set("x-amz-date", amzDate)
	req.Header.Set("x-amz-content-sha256", payloadHash)
	req.Header.Set("Host", req.URL.Host)

	headerMap := map[string]string{
		"host":                 req.URL.Host,
		"x-amz-content-sha256": payloadHash,
		"x-amz-date":           amzDate,
	}
	keys := make([]string, 0, len(headerMap))
	for k := range headerMap {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	var canonHeaders strings.Builder
	for _, k := range keys {
		canonHeaders.WriteString(k + ":" + strings.TrimSpace(headerMap[k]) + "\n")
	}
	signedHeaders := strings.Join(keys, ";")

	canonicalRequest := strings.Join([]string{
		req.Method,
		canonicalURI,
		req.URL.RawQuery,
		canonHeaders.String(),
		signedHeaders,
		payloadHash,
	}, "\n")

	crSum := sha256.Sum256([]byte(canonicalRequest))
	scope := dateStamp + "/" + s.cfg.Region + "/s3/aws4_request"
	stringToSign := "AWS4-HMAC-SHA256\n" + amzDate + "\n" + scope + "\n" + hex.EncodeToString(crSum[:])

	kDate := hmacSHA256([]byte("AWS4"+s.cfg.SecretKey), dateStamp)
	kRegion := hmacSHA256(kDate, s.cfg.Region)
	kService := hmacSHA256(kRegion, "s3")
	kSigning := hmacSHA256(kService, "aws4_request")
	sig := hex.EncodeToString(hmacSHA256(kSigning, stringToSign))

	auth := fmt.Sprintf("AWS4-HMAC-SHA256 Credential=%s/%s, SignedHeaders=%s, Signature=%s",
		s.cfg.AccessKey, scope, signedHeaders, sig)
	req.Header.Set("Authorization", auth)
}

func hmacSHA256(key []byte, data string) []byte {
	mac := hmac.New(sha256.New, key)
	_, _ = mac.Write([]byte(data))
	return mac.Sum(nil)
}

type s3TempWriter struct {
	ctx     context.Context
	storage *S3Storage
	key     string
	tmp     *os.File
	closed  bool
}

func (w *s3TempWriter) Write(p []byte) (int, error) {
	return w.tmp.Write(p)
}

func (w *s3TempWriter) Close() error {
	if w.closed {
		return nil
	}
	w.closed = true
	tmpName := w.tmp.Name()
	defer os.Remove(tmpName)

	if err := w.tmp.Sync(); err != nil {
		_ = w.tmp.Close()
		return err
	}
	if err := w.tmp.Close(); err != nil {
		return err
	}
	data, err := os.ReadFile(tmpName)
	if err != nil {
		return err
	}
	sum := sha256.Sum256(data)
	payloadHash := hex.EncodeToString(sum[:])

	targetURL, canonPath, err := w.storage.objectURL(w.key)
	if err != nil {
		return err
	}
	req, err := http.NewRequestWithContext(w.ctx, http.MethodPut, targetURL, bytes.NewReader(data))
	if err != nil {
		return err
	}
	req.ContentLength = int64(len(data))
	req.Header.Set("Content-Type", "application/octet-stream")
	w.storage.signRequest(req, canonPath, payloadHash)

	resp, err := w.storage.httpClient.Do(req)
	if err != nil {
		return err
	}
	defer resp.Body.Close()
	_, _ = io.Copy(io.Discard, io.LimitReader(resp.Body, 4096))
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		return fmt.Errorf("s3 PUT %s returned HTTP %d", w.key, resp.StatusCode)
	}
	return nil
}

func (s *S3Storage) OpenWriter(ctx context.Context, key string) (io.WriteCloser, error) {
	if _, _, err := s.objectURL(key); err != nil {
		return nil, err
	}
	tmp, err := os.CreateTemp("", "quesail-s3-*")
	if err != nil {
		return nil, err
	}
	return &s3TempWriter{ctx: ctx, storage: s, key: key, tmp: tmp}, nil
}

func (s *S3Storage) OpenReader(ctx context.Context, key string) (io.ReadCloser, error) {
	targetURL, canonPath, err := s.objectURL(key)
	if err != nil {
		return nil, err
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, targetURL, nil)
	if err != nil {
		return nil, err
	}
	s.signRequest(req, canonPath, "")
	resp, err := s.httpClient.Do(req)
	if err != nil {
		return nil, err
	}
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		_ = resp.Body.Close()
		return nil, fmt.Errorf("s3 GET %s returned HTTP %d", key, resp.StatusCode)
	}
	return resp.Body, nil
}

func (s *S3Storage) Delete(ctx context.Context, key string) error {
	targetURL, canonPath, err := s.objectURL(key)
	if err != nil {
		return err
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodDelete, targetURL, nil)
	if err != nil {
		return err
	}
	s.signRequest(req, canonPath, "")
	resp, err := s.httpClient.Do(req)
	if err != nil {
		return err
	}
	defer resp.Body.Close()
	_, _ = io.Copy(io.Discard, io.LimitReader(resp.Body, 1024))
	if resp.StatusCode == http.StatusNotFound || (resp.StatusCode >= 200 && resp.StatusCode < 300) {
		return nil
	}
	return fmt.Errorf("s3 DELETE %s returned HTTP %d", key, resp.StatusCode)
}

func (s *S3Storage) Stat(ctx context.Context, key string) (int64, error) {
	targetURL, canonPath, err := s.objectURL(key)
	if err != nil {
		return 0, err
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodHead, targetURL, nil)
	if err != nil {
		return 0, err
	}
	s.signRequest(req, canonPath, "")
	resp, err := s.httpClient.Do(req)
	if err != nil {
		return 0, err
	}
	defer resp.Body.Close()
	if resp.StatusCode < 200 || resp.StatusCode >= 300 {
		return 0, fmt.Errorf("s3 HEAD %s returned HTTP %d", key, resp.StatusCode)
	}
	if cl := resp.Header.Get("Content-Length"); cl != "" {
		if n, pErr := strconv.ParseInt(cl, 10, 64); pErr == nil {
			return n, nil
		}
	}
	return resp.ContentLength, nil
}
