package httpapi

import (
	"context"
	"crypto/hmac"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"encoding/xml"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"path"
	"sort"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
)

const dataLakeConnectionsKey = "datalake_connections_v1"

// DataLakeConnection configures an S3/OSS/MinIO bucket for zero-import querying.
type DataLakeConnection struct {
	ID           string `json:"id"`
	Name         string `json:"name"`
	Endpoint     string `json:"endpoint"`
	Region       string `json:"region"`
	Bucket       string `json:"bucket"`
	AccessKey    string `json:"accessKey"`
	SecretKeyEnc string `json:"secretKeyEnc,omitempty"`
	HasSecret    bool   `json:"hasSecret"`
	UsePathStyle bool   `json:"usePathStyle"`
	CreatedMs    int64  `json:"createdMs"`
}

func (s *Server) registerDataLakeRoutes(mux *http.ServeMux) {
	mux.HandleFunc("GET /api/v1/datalake/connections", s.rbac.Middleware("query:read", s.handleListDataLakeConns))
	mux.HandleFunc("POST /api/v1/datalake/connections", s.rbac.Middleware("assets:manage", s.handleSaveDataLakeConn))
	mux.HandleFunc("DELETE /api/v1/datalake/connections/{id}", s.rbac.Middleware("assets:manage", s.handleDeleteDataLakeConn))
	mux.HandleFunc("POST /api/v1/datalake/{id}/list", s.rbac.Middleware("query:read", s.handleDataLakeListObjects))
	mux.HandleFunc("POST /api/v1/datalake/{id}/query", s.rbac.Middleware("query:read", s.handleDataLakeQuery))
}

func (s *Server) loadDataLakeConns(ctx context.Context) []DataLakeConnection {
	raw, err := s.store.GetSetting(ctx, dataLakeConnectionsKey)
	if err != nil || strings.TrimSpace(raw) == "" {
		return []DataLakeConnection{}
	}
	var out []DataLakeConnection
	if err := json.Unmarshal([]byte(raw), &out); err != nil {
		return []DataLakeConnection{}
	}
	return out
}

func (s *Server) handleListDataLakeConns(w http.ResponseWriter, r *http.Request) {
	conns := s.loadDataLakeConns(r.Context())
	sanitized := make([]DataLakeConnection, len(conns))
	for i, c := range conns {
		c.HasSecret = c.SecretKeyEnc != ""
		c.SecretKeyEnc = ""
		sanitized[i] = c
	}
	writeJSON(w, http.StatusOK, map[string]any{"items": sanitized})
}

func (s *Server) handleSaveDataLakeConn(w http.ResponseWriter, r *http.Request) {
	var req struct {
		ID           string `json:"id"`
		Name         string `json:"name"`
		Endpoint     string `json:"endpoint"`
		Region       string `json:"region"`
		Bucket       string `json:"bucket"`
		AccessKey    string `json:"accessKey"`
		SecretKey    string `json:"secretKey"`
		UsePathStyle bool   `json:"usePathStyle"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Name) == "" || strings.TrimSpace(req.Endpoint) == "" || strings.TrimSpace(req.Bucket) == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "名称、Endpoint 和 Bucket 均为必填")
		return
	}
	conns := s.loadDataLakeConns(r.Context())
	item := DataLakeConnection{
		ID:           firstString(req.ID, db.NewUUIDv7()),
		Name:         strings.TrimSpace(req.Name),
		Endpoint:     strings.TrimRight(strings.TrimSpace(req.Endpoint), "/"),
		Region:       firstString(strings.TrimSpace(req.Region), "us-east-1"),
		Bucket:       strings.Trim(strings.TrimSpace(req.Bucket), "/"),
		AccessKey:    strings.TrimSpace(req.AccessKey),
		UsePathStyle: req.UsePathStyle,
		CreatedMs:    time.Now().UnixMilli(),
	}
	if req.SecretKey != "" && s.vault != nil {
		enc, err := s.vault.Encrypt([]byte(req.SecretKey))
		if err != nil {
			writeError(w, http.StatusInternalServerError, "encrypt_failed", err.Error())
			return
		}
		item.SecretKeyEnc = enc
	}
	replaced := false
	for i := range conns {
		if conns[i].ID == item.ID {
			if item.SecretKeyEnc == "" {
				item.SecretKeyEnc = conns[i].SecretKeyEnc
			}
			conns[i] = item
			replaced = true
			break
		}
	}
	if !replaced {
		conns = append([]DataLakeConnection{item}, conns...)
	}
	raw, _ := json.Marshal(conns)
	if err := s.store.SetSetting(r.Context(), dataLakeConnectionsKey, string(raw)); err != nil {
		writeError(w, http.StatusInternalServerError, "save_failed", err.Error())
		return
	}
	item.HasSecret = item.SecretKeyEnc != ""
	item.SecretKeyEnc = ""
	writeJSON(w, http.StatusOK, map[string]any{"item": item})
}

func (s *Server) handleDeleteDataLakeConn(w http.ResponseWriter, r *http.Request) {
	id := strings.TrimSpace(r.PathValue("id"))
	conns := s.loadDataLakeConns(r.Context())
	next := make([]DataLakeConnection, 0, len(conns))
	for _, c := range conns {
		if c.ID != id {
			next = append(next, c)
		}
	}
	raw, _ := json.Marshal(next)
	_ = s.store.SetSetting(r.Context(), dataLakeConnectionsKey, string(raw))
	writeJSON(w, http.StatusOK, map[string]any{"deleted": true})
}

func hmacSHA256(key []byte, msg string) []byte {
	mac := hmac.New(sha256.New, key)
	mac.Write([]byte(msg))
	return mac.Sum(nil)
}

func signS3V4(req *http.Request, accessKey, secretKey, region string, now time.Time) {
	amzDate := now.UTC().Format("20060102T150405Z")
	dateStamp := now.UTC().Format("20060102")
	emptyHash := sha256.Sum256(nil)
	payloadHash := hex.EncodeToString(emptyHash[:])
	req.Header.Set("x-amz-date", amzDate)
	req.Header.Set("x-amz-content-sha256", payloadHash)

	q := req.URL.Query()
	keys := make([]string, 0, len(q))
	for k := range q {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	parts := make([]string, 0, len(keys))
	for _, k := range keys {
		vals := q[k]
		sort.Strings(vals)
		for _, v := range vals {
			parts = append(parts, url.QueryEscape(k)+"="+url.QueryEscape(v))
		}
	}
	canonQuery := strings.Join(parts, "&")
	canonURI := req.URL.EscapedPath()
	if canonURI == "" {
		canonURI = "/"
	}
	canonHeaders := fmt.Sprintf("host:%s\nx-amz-content-sha256:%s\nx-amz-date:%s\n", req.Host, payloadHash, amzDate)
	signedHeaders := "host;x-amz-content-sha256;x-amz-date"
	canonReq := strings.Join([]string{req.Method, canonURI, canonQuery, canonHeaders, signedHeaders, payloadHash}, "\n")
	crHash := sha256.Sum256([]byte(canonReq))
	scope := fmt.Sprintf("%s/%s/s3/aws4_request", dateStamp, region)
	stringToSign := fmt.Sprintf("AWS4-HMAC-SHA256\n%s\n%s\n%s", amzDate, scope, hex.EncodeToString(crHash[:]))

	kDate := hmacSHA256([]byte("AWS4"+secretKey), dateStamp)
	kRegion := hmacSHA256(kDate, region)
	kService := hmacSHA256(kRegion, "s3")
	kSigning := hmacSHA256(kService, "aws4_request")
	sig := hex.EncodeToString(hmacSHA256(kSigning, stringToSign))
	req.Header.Set("Authorization", fmt.Sprintf("AWS4-HMAC-SHA256 Credential=%s/%s, SignedHeaders=%s, Signature=%s", accessKey, scope, signedHeaders, sig))
}

func (s *Server) findDataLakeConn(ctx context.Context, id string) (DataLakeConnection, bool) {
	for _, c := range s.loadDataLakeConns(ctx) {
		if c.ID == id {
			return c, true
		}
	}
	return DataLakeConnection{}, false
}

func (s *Server) handleDataLakeListObjects(w http.ResponseWriter, r *http.Request) {
	conn, ok := s.findDataLakeConn(r.Context(), r.PathValue("id"))
	if !ok {
		writeError(w, http.StatusNotFound, "not_found", "数据湖连接不存在")
		return
	}
	var req struct {
		Prefix string `json:"prefix"`
	}
	_ = decodeJSON(r, &req)
	u, err := url.Parse(conn.Endpoint)
	if err != nil {
		writeError(w, http.StatusBadRequest, "bad_endpoint", err.Error())
		return
	}
	if conn.UsePathStyle {
		u.Path = "/" + conn.Bucket
	} else {
		u.Host = conn.Bucket + "." + u.Host
		u.Path = "/"
	}
	q := u.Query()
	q.Set("list-type", "2")
	q.Set("max-keys", "200")
	if p := strings.TrimSpace(req.Prefix); p != "" {
		q.Set("prefix", p)
	}
	u.RawQuery = q.Encode()

	hReq, err := http.NewRequestWithContext(r.Context(), http.MethodGet, u.String(), nil)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "req_error", err.Error())
		return
	}
	if conn.AccessKey != "" && conn.SecretKeyEnc != "" && s.vault != nil {
		if dec, err := s.vault.Decrypt(conn.SecretKeyEnc); err == nil {
			signS3V4(hReq, conn.AccessKey, string(dec), firstString(conn.Region, "us-east-1"), time.Now())
		}
	}
	resp, err := (&http.Client{Timeout: 12 * time.Second}).Do(hReq)
	if err != nil {
		writeError(w, http.StatusBadGateway, "datalake_unreachable", err.Error())
		return
	}
	defer resp.Body.Close()
	body, _ := io.ReadAll(io.LimitReader(resp.Body, 4*1024*1024))
	if resp.StatusCode >= 400 {
		writeError(w, http.StatusBadGateway, "datalake_error", fmt.Sprintf("S3 HTTP %d: %s", resp.StatusCode, string(body)))
		return
	}
	var parsed struct {
		Contents []struct {
			Key          string `xml:"Key"`
			Size         int64  `xml:"Size"`
			LastModified string `xml:"LastModified"`
		} `xml:"Contents"`
	}
	if err := xml.Unmarshal(body, &parsed); err != nil {
		writeError(w, http.StatusBadGateway, "xml_parse_error", err.Error())
		return
	}
	type lakeObject struct {
		Key          string `json:"key"`
		Size         int64  `json:"size"`
		LastModified string `json:"lastModified"`
		Format       string `json:"format"`
		S3URI        string `json:"s3Uri"`
	}
	items := make([]lakeObject, 0, len(parsed.Contents))
	for _, o := range parsed.Contents {
		ext := strings.TrimPrefix(strings.ToLower(path.Ext(o.Key)), ".")
		if ext == "" {
			ext = "binary"
		}
		items = append(items, lakeObject{
			Key:          o.Key,
			Size:         o.Size,
			LastModified: o.LastModified,
			Format:       ext,
			S3URI:        fmt.Sprintf("s3://%s/%s", conn.Bucket, o.Key),
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{"bucket": conn.Bucket, "prefix": req.Prefix, "objects": items})
}

func (s *Server) handleDataLakeQuery(w http.ResponseWriter, r *http.Request) {
	conn, ok := s.findDataLakeConn(r.Context(), r.PathValue("id"))
	if !ok {
		writeError(w, http.StatusNotFound, "not_found", "数据湖连接不存在")
		return
	}
	var req struct {
		SQL string `json:"sql"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if err := validateReadOnlyAnalyticsSQL(req.SQL); err != nil {
		writeError(w, http.StatusBadRequest, "readonly_violation", err.Error())
		return
	}
	// Return DuckDB execution plan & SQL snippet hint cleanly if no DuckDB worker is directly attached.
	writeJSON(w, http.StatusOK, map[string]any{
		"engine":      "duckdb_sql_ready",
		"bucket":      conn.Bucket,
		"endpoint":    conn.Endpoint,
		"duckdbSql":   fmt.Sprintf("SET s3_endpoint='%s';\nSET s3_url_style='%s';\n%s", strings.TrimPrefix(strings.TrimPrefix(conn.Endpoint, "https://"), "http://"), map[bool]string{true: "path", false: "vhost"}[conn.UsePathStyle], req.SQL),
		"columns":     []string{"status", "bucket", "hint"},
		"rows":        [][]any{{"ready", conn.Bucket, "已生成 DuckDB httpfs S3 查询语句，请在 DuckDB 数据源或本地文件分析沙箱中执行"}},
		"rowCount":    1,
		"truncated":   false,
		"durationMs":  1,
	})
}
