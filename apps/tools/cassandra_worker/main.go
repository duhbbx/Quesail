package main

import (
	"bufio"
	"context"
	"crypto/tls"
	"crypto/x509"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"math/big"
	"net"
	"os"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"time"
	"unicode/utf8"

	"github.com/gocql/gocql"
	"gopkg.in/inf.v0"
)

const maxLineBytes = 16 << 20

type openSpec struct {
	host             string
	port             int
	user             string
	password         string
	keyspace         string
	consistency      string
	tls              bool
	ca               string
	verifyPeer       bool
	scylla           bool
	connectTimeoutMs int
	readTimeoutMs    int
}

type request struct {
	Operation        string `json:"operation"`
	Host             string `json:"host"`
	Port             int    `json:"port"`
	User             string `json:"user"`
	Password         string `json:"password"`
	Keyspace         string `json:"keyspace"`
	Consistency      string `json:"consistency"`
	TLS              bool   `json:"tls"`
	CA               string `json:"ca"`
	VerifyPeer       bool   `json:"verifyPeer"`
	Scylla           bool   `json:"scylla"`
	ConnectTimeoutMs int    `json:"connectTimeoutMs"`
	ReadTimeoutMs    int    `json:"readTimeoutMs"`

	Query     string `json:"query"`
	Params    []any  `json:"params"`
	MaxRows   int    `json:"maxRows"`
	MaxCell   int    `json:"maxCell"`
	MaxBytes  int    `json:"maxBytes"`
	Paged     bool   `json:"paged"`
	PageState string `json:"pageState"`
}

var workerVersion = "dev"

const protocolVersion = 1

var workerCapabilities = []string{"query", "paging", "tls", "soft_cancel"}

type response struct {
	Error           string   `json:"error,omitempty"`
	Cancelled       bool     `json:"cancelled,omitempty"`
	Version         string   `json:"version,omitempty"`
	ProtocolVersion int      `json:"protocolVersion,omitempty"`
	WorkerVersion   string   `json:"workerVersion,omitempty"`
	Capabilities    []string `json:"capabilities,omitempty"`
	Columns         []string `json:"columns,omitempty"`
	Types           []string `json:"types,omitempty"`
	Rows            [][]any  `json:"rows,omitempty"`
	NextState       string   `json:"nextState,omitempty"`
	Truncated       bool     `json:"truncated,omitempty"`
	CellTruncated   bool     `json:"cellTruncated,omitempty"`
}

var useKeyspaceRe = regexp.MustCompile(`(?is)^\s*USE\s+("([^"]|"")+"|[A-Za-z_][A-Za-z0-9_]*)\s*;?\s*$`)

func parseConsistency(name string) (gocql.Consistency, error) {
	switch strings.ToUpper(name) {
	case "", "LOCAL_ONE":
		return gocql.LocalOne, nil
	case "ONE":
		return gocql.One, nil
	case "QUORUM":
		return gocql.Quorum, nil
	case "LOCAL_QUORUM":
		return gocql.LocalQuorum, nil
	case "ALL":
		return gocql.All, nil
	default:
		return gocql.LocalOne, fmt.Errorf("Cassandra 一致性级别无效: %s", name)
	}
}

func connectCluster(spec openSpec) (*gocql.Session, error) {
	port := spec.port
	if port <= 0 {
		port = 9042
	}
	cluster := gocql.NewCluster(spec.host)
	cluster.Port = port
	cluster.DisableInitialHostLookup = true
	cluster.ConnectTimeout = time.Duration(max(1000, spec.connectTimeoutMs)) * time.Millisecond
	cluster.Timeout = time.Duration(max(1000, spec.readTimeoutMs)) * time.Millisecond
	cons, err := parseConsistency(spec.consistency)
	if err != nil {
		return nil, err
	}
	cluster.Consistency = cons
	if spec.keyspace != "" {
		cluster.Keyspace = spec.keyspace
	}
	if spec.user != "" {
		cluster.Authenticator = gocql.PasswordAuthenticator{
			Username: spec.user,
			Password: spec.password,
		}
	}
	if spec.tls {
		tlsCfg := &tls.Config{
			MinVersion:         tls.VersionTLS12,
			InsecureSkipVerify: !spec.verifyPeer,
		}
		if spec.ca != "" {
			pool := x509.NewCertPool()
			if !pool.AppendCertsFromPEM([]byte(spec.ca)) {
				return nil, fmt.Errorf("无法读取 Cassandra CA 证书")
			}
			tlsCfg.RootCAs = pool
		}
		cluster.SslOpts = &gocql.SslOptions{
			Config:                 tlsCfg,
			EnableHostVerification: spec.verifyPeer,
		}
	}
	return cluster.CreateSession()
}

func boundedUTF8(s string, maxBytes int) (string, bool) {
	if maxBytes <= 0 || len(s) <= maxBytes {
		return s, false
	}
	n := maxBytes
	for n > 0 && !utf8.RuneStart(s[n]) {
		n--
	}
	return s[:n], true
}

func decodeParam(v any) (any, error) {
	if v == nil {
		return nil, nil
	}
	switch t := v.(type) {
	case bool, float64, string:
		return t, nil
	case map[string]any:
		if s, ok := t["integer"].(string); ok {
			n, err := strconv.ParseInt(s, 10, 64)
			return n, err
		}
		if s, ok := t["uinteger"].(string); ok {
			n, err := strconv.ParseUint(s, 10, 64)
			return int64(n), err
		}
		if s, ok := t["bytes"].(string); ok {
			return base64.StdEncoding.DecodeString(s)
		}
	}
	return v, nil
}

func encodeCell(v any, maxCell int) (any, bool, int) {
	if v == nil {
		return nil, false, 0
	}
	switch x := v.(type) {
	case bool:
		return x, false, 1
	case int8:
		return int(x), false, 4
	case int16:
		return int(x), false, 4
	case int:
		return x, false, 4
	case int32:
		return int(x), false, 4
	case int64:
		s := strconv.FormatInt(x, 10)
		return map[string]string{"integer": s}, false, 8
	case uint64:
		s := strconv.FormatUint(x, 10)
		return map[string]string{"uinteger": s}, false, 8
	case float32:
		return float64(x), false, 8
	case float64:
		return x, false, 8
	case string:
		s, trunc := boundedUTF8(x, maxCell)
		return s, trunc, len(s) * 2
	case []byte:
		trunc := len(x) > maxCell
		if trunc {
			x = x[:maxCell]
		}
		return map[string]string{"bytes": base64.StdEncoding.EncodeToString(x)}, trunc, len(x)
	case gocql.UUID:
		return x.String(), false, 72
	case net.IP:
		return x.String(), false, 32
	case time.Time:
		return x.UTC().Format("2006-01-02T15:04:05.000Z"), false, 48
	case *big.Int:
		if x == nil {
			return nil, false, 0
		}
		s, trunc := boundedUTF8(x.String(), maxCell)
		return s, trunc, len(s) * 2
	case *inf.Dec:
		if x == nil {
			return nil, false, 0
		}
		s, trunc := boundedUTF8(x.String(), maxCell)
		return s, trunc, len(s) * 2
	case gocql.Duration:
		s := fmt.Sprintf("%dmo%dd%dns", x.Months, x.Days, x.Nanoseconds)
		return s, false, len(s) * 2
	default:
		b, err := json.Marshal(x)
		raw := string(b)
		if err != nil {
			raw = fmt.Sprintf("%v", x)
		}
		s, trunc := boundedUTF8(raw, maxCell)
		return s, trunc, len(s) * 2
	}
}

func runQuery(session **gocql.Session, spec *openSpec, req request) response {
	return runQueryWithContext(context.Background(), session, spec, req)
}

func runQueryWithContext(ctx context.Context, session **gocql.Session, spec *openSpec, req request) response {
	if matches := useKeyspaceRe.FindStringSubmatch(req.Query); len(matches) > 1 {
		target := matches[1]
		if strings.HasPrefix(target, `"`) && strings.HasSuffix(target, `"`) && len(target) >= 2 {
			target = strings.ReplaceAll(target[1:len(target)-1], `""`, `"`)
		}
		nextSpec := *spec
		nextSpec.keyspace = target
		nextSess, err := connectCluster(nextSpec)
		if err != nil {
			return response{Error: err.Error()}
		}
		(*session).Close()
		*session = nextSess
		*spec = nextSpec
		return response{}
	}

	args := make([]any, 0, len(req.Params))
	for _, p := range req.Params {
		dp, err := decodeParam(p)
		if err != nil {
			return response{Error: err.Error()}
		}
		args = append(args, dp)
	}

	maxRows := req.MaxRows
	if maxRows <= 0 {
		maxRows = 1000
	}
	maxCell := req.MaxCell
	if maxCell <= 0 {
		maxCell = 65536
	}
	maxBytes := req.MaxBytes
	if maxBytes <= 0 {
		maxBytes = 16 << 20
	}

	q := (*session).Query(req.Query, args...).WithContext(ctx)
	if req.Paged {
		q = q.PageSize(maxRows)
		if req.PageState != "" {
			state, err := base64.StdEncoding.DecodeString(req.PageState)
			if err != nil {
				return response{Error: "CQL 分页状态无效"}
			}
			q = q.PageState(state)
		}
	} else {
		q = q.PageSize(min(256, maxRows+1))
	}

	iter := q.Iter()
	colInfos := iter.Columns()
	if len(colInfos) > 1024 {
		_ = iter.Close()
		return response{Error: "CQL 结果列数超出限制"}
	}
	cols := make([]string, len(colInfos))
	types := make([]string, len(colInfos))
	for i, ci := range colInfos {
		cols[i] = ci.Name
		if ci.TypeInfo != nil {
			types[i] = strings.ToLower(ci.TypeInfo.Type().String())
		}
	}

	var rows [][]any
	var truncated, cellTruncated bool
	cachedBytes := 0

	for {
		if ctx.Err() == context.Canceled {
			_ = iter.Close()
			return response{Cancelled: true}
		}
		if len(rows) >= maxRows {
			truncated = true
			break
		}
		rd, err := iter.RowData()
		if err != nil {
			_ = iter.Close()
			if ctx.Err() == context.Canceled {
				return response{Cancelled: true}
			}
			return response{Error: err.Error()}
		}
		if !iter.Scan(rd.Values...) {
			break
		}
		row := make([]any, len(cols))
		rowBytes := 64 + len(cols)*48
		for i := range cols {
			val := rd.Values[i]
			// RowData allocates pointers to column value holders; dereference cleanly where appropriate.
			switch ptr := val.(type) {
			case *string:
				val = *ptr
			case *bool:
				val = *ptr
			case *int8:
				val = *ptr
			case *int16:
				val = *ptr
			case *int:
				val = *ptr
			case *int32:
				val = *ptr
			case *int64:
				val = *ptr
			case *float32:
				val = *ptr
			case *float64:
				val = *ptr
			case *[]byte:
				val = *ptr
			case *gocql.UUID:
				val = *ptr
			case *net.IP:
				val = *ptr
			case *time.Time:
				val = *ptr
			case **big.Int:
				val = *ptr
			case **inf.Dec:
				val = *ptr
			case *gocql.Duration:
				val = *ptr
			}
			cell, ct, cb := encodeCell(val, maxCell)
			cellTruncated = cellTruncated || ct
			rowBytes += cb
			row[i] = cell
		}
		if cachedBytes+rowBytes > maxBytes {
			truncated = true
			break
		}
		cachedBytes += rowBytes
		rows = append(rows, row)
	}

	var nextState string
	if req.Paged && len(iter.PageState()) > 0 {
		nextState = base64.StdEncoding.EncodeToString(iter.PageState())
	}
	if err := iter.Close(); err != nil {
		return response{Error: err.Error()}
	}
	return response{
		Columns:       cols,
		Types:         types,
		Rows:          rows,
		NextState:     nextState,
		Truncated:     truncated,
		CellTruncated: cellTruncated,
	}
}

var writeMu sync.Mutex

func writeResponse(res response) {
	b, _ := json.Marshal(res)
	writeMu.Lock()
	defer writeMu.Unlock()
	_, _ = os.Stdout.Write(append(b, '\n'))
}

func main() {
	if len(os.Args) > 1 && os.Args[1] == "--info" {
		_ = json.NewEncoder(os.Stdout).Encode(map[string]any{
			"worker":          "cassandra",
			"protocolVersion": protocolVersion,
			"workerVersion":   workerVersion,
			"capabilities":    workerCapabilities,
		})
		return
	}
	scanner := bufio.NewScanner(os.Stdin)
	scanner.Buffer(make([]byte, 64*1024), maxLineBytes)
	var session *gocql.Session
	var spec openSpec
	var activeCancel context.CancelFunc
	var activeDone chan struct{}
	waitActive := func(cancelFirst bool) {
		if activeDone == nil {
			return
		}
		if cancelFirst && activeCancel != nil {
			activeCancel()
		}
		<-activeDone
		activeDone = nil
		activeCancel = nil
	}
	defer func() {
		waitActive(true)
		if session != nil {
			session.Close()
		}
	}()

	for scanner.Scan() {
		line := strings.TrimSpace(scanner.Text())
		if line == "" {
			continue
		}
		var req request
		if err := json.Unmarshal([]byte(line), &req); err != nil {
			writeResponse(response{Error: "JSON 请求格式无效"})
			continue
		}
		if activeDone != nil {
			select {
			case <-activeDone:
				activeDone = nil
				activeCancel = nil
			default:
			}
		}
		switch req.Operation {
		case "cancel":
			if activeCancel != nil {
				activeCancel()
			}
		case "open":
			waitActive(true)
			if session != nil {
				session.Close()
				session = nil
			}
			spec = openSpec{
				host:             req.Host,
				port:             req.Port,
				user:             req.User,
				password:         req.Password,
				keyspace:         req.Keyspace,
				consistency:      req.Consistency,
				tls:              req.TLS,
				ca:               req.CA,
				verifyPeer:       req.VerifyPeer,
				scylla:           req.Scylla,
				connectTimeoutMs: req.ConnectTimeoutMs,
				readTimeoutMs:    req.ReadTimeoutMs,
			}
			sess, err := connectCluster(spec)
			if err != nil {
				writeResponse(response{Error: err.Error()})
				continue
			}
			versionQuery := "SELECT release_version FROM system.local"
			if spec.scylla {
				versionQuery = "SELECT version FROM system.versions"
			}
			var ver string
			if err := sess.Query(versionQuery).Scan(&ver); err != nil {
				var reqErr gocql.RequestError
				if !(spec.scylla && errors.As(err, &reqErr) && reqErr.Code() == gocql.ErrCodeUnauthorized) {
					sess.Close()
					writeResponse(response{Error: err.Error()})
					continue
				}
			}
			session = sess
			writeResponse(response{
				Version:         ver,
				ProtocolVersion: protocolVersion,
				WorkerVersion:   workerVersion,
				Capabilities:    workerCapabilities,
			})
		case "query":
			if session == nil {
				writeResponse(response{Error: "Cassandra 会话尚未建立"})
				continue
			}
			if activeDone != nil {
				writeResponse(response{Error: "Cassandra 正在执行上一条查询"})
				continue
			}
			ctx, cancel := context.WithCancel(context.Background())
			done := make(chan struct{})
			activeCancel = cancel
			activeDone = done
			go func(r request) {
				defer close(done)
				defer cancel()
				res := runQueryWithContext(ctx, &session, &spec, r)
				if ctx.Err() == context.Canceled && res.Error != "" {
					res = response{Cancelled: true}
				}
				writeResponse(res)
			}(req)
		default:
			writeResponse(response{Error: "未知的 Cassandra Worker 操作"})
		}
	}
}
