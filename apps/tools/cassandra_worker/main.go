package main

import (
	"bufio"
	"context"
	"encoding/base64"
	"encoding/binary"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"math"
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
	contactPoints    []string
	port             int
	user             string
	password         string
	keyspace         string
	consistency      string
	localDc          string
	tls              bool
	ca               string
	clientCert       string
	clientKey        string
	serverName       string
	secureBundle     string
	tracing          bool
	verifyPeer       bool
	scylla           bool
	connectTimeoutMs int
	readTimeoutMs    int
}

type request struct {
	Operation        string   `json:"operation"`
	Host             string   `json:"host"`
	ContactPoints    []string `json:"contactPoints"`
	Port             int      `json:"port"`
	User             string   `json:"user"`
	Password         string   `json:"password"`
	Keyspace         string   `json:"keyspace"`
	Consistency      string   `json:"consistency"`
	LocalDc          string   `json:"localDc"`
	TLS              bool     `json:"tls"`
	CA               string   `json:"ca"`
	ClientCert       string   `json:"clientCert"`
	ClientKey        string   `json:"clientKey"`
	ServerName       string   `json:"serverName"`
	SecureBundle     string   `json:"secureBundle"`
	VerifyPeer       bool     `json:"verifyPeer"`
	Scylla           bool     `json:"scylla"`
	ConnectTimeoutMs int      `json:"connectTimeoutMs"`
	ReadTimeoutMs    int      `json:"readTimeoutMs"`

	Query     string `json:"query"`
	Params    []any  `json:"params"`
	MaxRows   int    `json:"maxRows"`
	MaxCell   int    `json:"maxCell"`
	MaxBytes  int    `json:"maxBytes"`
	Paged     bool   `json:"paged"`
	PageState string `json:"pageState"`
	Trace     bool   `json:"trace"`
}

var workerVersion = "dev"

const protocolVersion = 1

var workerCapabilities = []string{
	"query",
	"paging",
	"tls",
	"soft_cancel",
	"tracing",
	"per_query_consistency",
	"multi_host",
	"mtls",
	"secure_bundle",
	"session_directives",
}

type response struct {
	Error           string           `json:"error,omitempty"`
	Cancelled       bool             `json:"cancelled,omitempty"`
	Version         string           `json:"version,omitempty"`
	ProtocolVersion int              `json:"protocolVersion,omitempty"`
	WorkerVersion   string           `json:"workerVersion,omitempty"`
	Capabilities    []string         `json:"capabilities,omitempty"`
	Columns         []string         `json:"columns,omitempty"`
	Types           []string         `json:"types,omitempty"`
	Rows            [][]any          `json:"rows,omitempty"`
	NextState       string           `json:"nextState,omitempty"`
	Truncated       bool             `json:"truncated,omitempty"`
	CellTruncated   bool             `json:"cellTruncated,omitempty"`
	TraceID         string           `json:"traceId,omitempty"`
	TraceSession    map[string]any   `json:"traceSession,omitempty"`
	TraceEvents     []map[string]any `json:"traceEvents,omitempty"`
}

var useKeyspaceRe = regexp.MustCompile(`(?is)^\s*USE\s+("([^"]|"")+"|[A-Za-z_][A-Za-z0-9_]*)\s*;?\s*$`)

func parseConsistency(name string) (gocql.Consistency, error) {
	switch strings.ToUpper(strings.TrimSpace(name)) {
	case "", "LOCAL_ONE":
		return gocql.LocalOne, nil
	case "ANY":
		return gocql.Any, nil
	case "ONE":
		return gocql.One, nil
	case "TWO":
		return gocql.Two, nil
	case "THREE":
		return gocql.Three, nil
	case "QUORUM":
		return gocql.Quorum, nil
	case "ALL":
		return gocql.All, nil
	case "LOCAL_QUORUM":
		return gocql.LocalQuorum, nil
	case "EACH_QUORUM":
		return gocql.EachQuorum, nil
	case "SERIAL", "LOCAL_SERIAL":
		// Applied via SerialConsistency for LWT queries; keep base Consistency valid.
		return gocql.LocalQuorum, nil
	default:
		return gocql.LocalOne, fmt.Errorf("Cassandra 一致性级别无效: %s", name)
	}
}

func parseSerialConsistency(name string) (gocql.SerialConsistency, bool) {
	switch strings.ToUpper(strings.TrimSpace(name)) {
	case "SERIAL":
		return gocql.Serial, true
	case "LOCAL_SERIAL":
		return gocql.LocalSerial, true
	default:
		return 0, false
	}
}

func resolveContactPoints(host string, extra []string) []string {
	seen := make(map[string]struct{})
	var out []string
	add := func(raw string) {
		for _, part := range strings.Split(raw, ",") {
			h := strings.TrimSpace(part)
			if h == "" {
				continue
			}
			if _, ok := seen[h]; ok {
				continue
			}
			seen[h] = struct{}{}
			out = append(out, h)
		}
	}
	add(host)
	for _, item := range extra {
		add(item)
	}
	return out
}

func connectCluster(spec openSpec) (*gocql.Session, error) {
	port := spec.port
	if port <= 0 {
		port = 9042
	}
	var bundleTLS *gocql.SslOptions
	hosts := resolveContactPoints(spec.host, spec.contactPoints)
	if strings.TrimSpace(spec.secureBundle) != "" {
		bHost, bPort, tlsCfg, err := loadSecureConnectBundle(strings.TrimSpace(spec.secureBundle))
		if err != nil {
			return nil, err
		}
		hosts = []string{bHost}
		port = bPort
		bundleTLS = &gocql.SslOptions{
			Config:                 tlsCfg,
			EnableHostVerification: true,
		}
	}
	if len(hosts) == 0 {
		return nil, fmt.Errorf("Cassandra 主机地址不能为空")
	}
	cluster := gocql.NewCluster(hosts...)
	cluster.Port = port
	localDc := strings.TrimSpace(spec.localDc)
	if localDc != "" {
		cluster.DisableInitialHostLookup = false
		cluster.PoolConfig.HostSelectionPolicy = gocql.TokenAwareHostPolicy(gocql.DCAwareRoundRobinPolicy(localDc))
	} else if len(hosts) > 1 {
		cluster.DisableInitialHostLookup = false
	} else {
		cluster.DisableInitialHostLookup = true
	}
	cluster.ConnectTimeout = time.Duration(max(1000, spec.connectTimeoutMs)) * time.Millisecond
	cluster.Timeout = time.Duration(max(1000, spec.readTimeoutMs)) * time.Millisecond
	cons, err := parseConsistency(spec.consistency)
	if err != nil {
		return nil, err
	}
	cluster.Consistency = cons
	if sc, ok := parseSerialConsistency(spec.consistency); ok {
		cluster.SerialConsistency = sc
	}
	if spec.keyspace != "" {
		cluster.Keyspace = spec.keyspace
	}
	if spec.user != "" {
		cluster.Authenticator = gocql.PasswordAuthenticator{
			Username: spec.user,
			Password: spec.password,
		}
	}
	if bundleTLS != nil {
		cluster.SslOpts = bundleTLS
	} else if spec.tls {
		tlsCfg, err := buildTLSConfig(spec)
		if err != nil {
			return nil, err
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

// customCellDecoder handles CQL TypeCustom columns (including Cassandra 5.0 VECTOR<type, N>)
// because gocql v1.7.0 does not create a Go type for TypeCustom in Iter.RowData().
type customCellDecoder struct {
	customSpec string
	value      any
	isNull     bool
}

func decodeVectorBytes(customSpec string, data []byte) (any, bool) {
	if len(data) == 0 {
		return []float32{}, true
	}
	lower := strings.ToLower(customSpec)
	if !strings.Contains(lower, "vectortype(") {
		return nil, false
	}
	if strings.Contains(lower, "floattype") && len(data)%4 == 0 {
		n := len(data) / 4
		out := make([]float32, n)
		for i := 0; i < n; i++ {
			bits := binary.BigEndian.Uint32(data[i*4 : (i+1)*4])
			out[i] = math.Float32frombits(bits)
		}
		return out, true
	}
	if strings.Contains(lower, "doubletype") && len(data)%8 == 0 {
		n := len(data) / 8
		out := make([]float64, n)
		for i := 0; i < n; i++ {
			bits := binary.BigEndian.Uint64(data[i*8 : (i+1)*8])
			out[i] = math.Float64frombits(bits)
		}
		return out, true
	}
	if strings.Contains(lower, "int32type") && len(data)%4 == 0 {
		n := len(data) / 4
		out := make([]int32, n)
		for i := 0; i < n; i++ {
			out[i] = int32(binary.BigEndian.Uint32(data[i*4 : (i+1)*4]))
		}
		return out, true
	}
	if strings.Contains(lower, "longtype") && len(data)%8 == 0 {
		n := len(data) / 8
		out := make([]int64, n)
		for i := 0; i < n; i++ {
			out[i] = int64(binary.BigEndian.Uint64(data[i*8 : (i+1)*8]))
		}
		return out, true
	}
	return nil, false
}

func (d *customCellDecoder) UnmarshalCQL(info gocql.TypeInfo, data []byte) error {
	if data == nil {
		d.isNull = true
		d.value = nil
		return nil
	}
	d.isNull = false
	spec := d.customSpec
	if spec == "" {
		spec = info.Custom()
	}
	if vec, ok := decodeVectorBytes(spec, data); ok {
		d.value = vec
		return nil
	}
	d.value = "0x" + hex.EncodeToString(data)
	return nil
}

func formatFloatSlice(vals []float64, maxCell int) (string, bool) {
	var b strings.Builder
	b.WriteByte('[')
	for i, v := range vals {
		if i > 0 {
			b.WriteString(", ")
		}
		if maxCell > 0 && b.Len() > maxCell {
			b.WriteByte(']')
			return boundedUTF8(b.String(), maxCell)
		}
		b.WriteString(strconv.FormatFloat(v, 'g', -1, 64))
	}
	b.WriteByte(']')
	return boundedUTF8(b.String(), maxCell)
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
	case []float32:
		var b strings.Builder
		b.WriteByte('[')
		for i, item := range x {
			if i > 0 {
				b.WriteString(", ")
			}
			if maxCell > 0 && b.Len() > maxCell {
				b.WriteByte(']')
				s, trunc := boundedUTF8(b.String(), maxCell)
				return s, trunc, len(s) * 2
			}
			b.WriteString(strconv.FormatFloat(float64(item), 'g', 7, 32))
		}
		b.WriteByte(']')
		s, trunc := boundedUTF8(b.String(), maxCell)
		return s, trunc, len(s) * 2
	case []float64:
		s, trunc := formatFloatSlice(x, maxCell)
		return s, trunc, len(s) * 2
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

type memTracer struct {
	mu      sync.Mutex
	traceID []byte
}

func (m *memTracer) Trace(traceID []byte) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if len(m.traceID) == 0 && len(traceID) > 0 {
		m.traceID = append([]byte(nil), traceID...)
	}
}

func (m *memTracer) uuid() (gocql.UUID, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if len(m.traceID) != 16 {
		return gocql.UUID{}, false
	}
	u, err := gocql.UUIDFromBytes(m.traceID)
	if err != nil {
		return gocql.UUID{}, false
	}
	return u, true
}

func fetchTraceDetails(ctx context.Context, session *gocql.Session, id gocql.UUID) (map[string]any, []map[string]any) {
	var sess map[string]any
	var events []map[string]any
	for attempt := 0; attempt < 5; attempt++ {
		if ctx.Err() != nil {
			break
		}
		sMap := make(map[string]any)
		err := session.Query(
			`SELECT session_id, command, coordinator, duration, request, started_at, parameters FROM system_traces.sessions WHERE session_id = ?`,
			id,
		).WithContext(ctx).Consistency(gocql.One).MapScan(sMap)
		if err == nil && len(sMap) > 0 {
			sess = normalizeTraceMap(sMap)
		}

		eIter := session.Query(
			`SELECT event_id, activity, source, source_elapsed, thread FROM system_traces.events WHERE session_id = ?`,
			id,
		).WithContext(ctx).Consistency(gocql.One).Iter()
		var collected []map[string]any
		for {
			row := make(map[string]any)
			if !eIter.MapScan(row) {
				break
			}
			collected = append(collected, normalizeTraceMap(row))
			if len(collected) >= 1000 {
				break
			}
		}
		_ = eIter.Close()
		if len(collected) > 0 {
			events = collected
		}
		if sess != nil {
			if dur, ok := sess["duration"].(int); ok && dur > 0 && len(events) > 0 {
				break
			}
		}
		if attempt < 4 {
			select {
			case <-ctx.Done():
				return sess, events
			case <-time.After(100 * time.Millisecond):
			}
		}
	}
	return sess, events
}

func normalizeTraceMap(in map[string]any) map[string]any {
	out := make(map[string]any, len(in))
	for k, v := range in {
		switch x := v.(type) {
		case gocql.UUID:
			out[k] = x.String()
		case net.IP:
			out[k] = x.String()
		case time.Time:
			out[k] = x.UTC().Format("2006-01-02T15:04:05.000Z")
		default:
			out[k] = v
		}
	}
	return out
}

func runQuery(session **gocql.Session, spec *openSpec, req request) response {
	return runQueryWithContext(context.Background(), session, spec, req)
}

func allocateRowHolders(colInfos []gocql.ColumnInfo) ([]any, error) {
	values := make([]any, len(colInfos))
	for i, ci := range colInfos {
		if ci.TypeInfo == nil {
			return nil, fmt.Errorf("CQL 列类型信息为空: %s", ci.Name)
		}
		if ci.TypeInfo.Type() == gocql.TypeCustom {
			values[i] = &customCellDecoder{customSpec: ci.TypeInfo.Custom()}
			continue
		}
		holder, err := ci.TypeInfo.NewWithError()
		if err != nil {
			return nil, err
		}
		values[i] = holder
	}
	return values, nil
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

	if kind, arg, ok := parseSessionDirective(req.Query); ok {
		if kind == "consistency" {
			if _, err := parseConsistency(arg); err != nil {
				return response{Error: err.Error()}
			}
			spec.consistency = arg
			return response{
				Columns: []string{"consistency"},
				Types:   []string{"text"},
				Rows:    [][]any{{arg}},
			}
		}
		if kind == "tracing" {
			spec.tracing = arg == "ON"
			return response{
				Columns: []string{"tracing"},
				Types:   []string{"text"},
				Rows:    [][]any{{arg}},
			}
		}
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
	if strings.TrimSpace(req.Consistency) != "" {
		if sc, ok := parseSerialConsistency(req.Consistency); ok {
			q = q.SerialConsistency(sc)
		} else {
			cons, err := parseConsistency(req.Consistency)
			if err != nil {
				return response{Error: err.Error()}
			}
			q = q.Consistency(cons)
		}
	} else if strings.TrimSpace(spec.consistency) != "" {
		if sc, ok := parseSerialConsistency(spec.consistency); ok {
			q = q.SerialConsistency(sc)
		} else if cons, err := parseConsistency(spec.consistency); err == nil {
			q = q.Consistency(cons)
		}
	}
	var tracer *memTracer
	if req.Trace || spec.tracing {
		tracer = &memTracer{}
		q = q.Trace(tracer)
	}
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
		values, err := allocateRowHolders(colInfos)
		if err != nil {
			_ = iter.Close()
			return response{Error: err.Error()}
		}
		if !iter.Scan(values...) {
			break
		}
		row := make([]any, len(cols))
		rowBytes := 64 + len(cols)*48
		for i := range cols {
			val := values[i]
			switch ptr := val.(type) {
			case *customCellDecoder:
				if ptr.isNull {
					val = nil
				} else {
					val = ptr.value
				}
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
	res := response{
		Columns:       cols,
		Types:         types,
		Rows:          rows,
		NextState:     nextState,
		Truncated:     truncated,
		CellTruncated: cellTruncated,
	}
	if tracer != nil {
		if id, ok := tracer.uuid(); ok {
			res.TraceID = id.String()
			res.TraceSession, res.TraceEvents = fetchTraceDetails(ctx, *session, id)
		}
	}
	return res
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
				contactPoints:    req.ContactPoints,
				port:             req.Port,
				user:             req.User,
				password:         req.Password,
				keyspace:         req.Keyspace,
				consistency:      req.Consistency,
				localDc:          req.LocalDc,
				tls:              req.TLS,
				ca:               req.CA,
				clientCert:       req.ClientCert,
				clientKey:        req.ClientKey,
				serverName:       req.ServerName,
				secureBundle:     req.SecureBundle,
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
