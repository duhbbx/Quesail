package worker

import (
	"context"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"sync"
	"sync/atomic"
	"time"
)

type rpcRequest struct {
	JSONRPC string `json:"jsonrpc"`
	ID      uint64 `json:"id"`
	Method  string `json:"method"`
	Params  any    `json:"params"`
}

type rpcResponse struct {
	JSONRPC string          `json:"jsonrpc"`
	ID      uint64          `json:"id"`
	Result  json.RawMessage `json:"result,omitempty"`
	Error   *RPCError       `json:"error,omitempty"`
}

type rpcCallOutcome struct {
	resp rpcResponse
	err  error
}

type udsMuxLane struct {
	name        string
	socketPath  string
	dialTimeout time.Duration
	seq         *atomic.Uint64

	totalCalls  atomic.Uint64
	totalErrors atomic.Uint64
	reconnects  atomic.Uint64

	writeMu sync.Mutex
	dialMu  sync.Mutex
	mu      sync.Mutex
	conn    net.Conn
	pending map[uint64]chan rpcCallOutcome
	closed  bool
}

// LaneStats describes real-time multiplexing telemetry for one UDS lane.
type LaneStats struct {
	Name        string `json:"name"`
	Connected   bool   `json:"connected"`
	InFlight    int    `json:"inFlight"`
	TotalCalls  uint64 `json:"totalCalls"`
	TotalErrors uint64 `json:"totalErrors"`
	Reconnects  uint64 `json:"reconnects"`
}

// PoolStats aggregates worker UDS persistent lane statistics.
type PoolStats struct {
	SocketPath string      `json:"socketPath"`
	Lanes      []LaneStats `json:"lanes"`
}

// StatsProvider is implemented by worker clients exposing mux telemetry.
type StatsProvider interface {
	Stats() PoolStats
}

func newUDSMuxLane(name, socketPath string, dialTimeout time.Duration, seq *atomic.Uint64) *udsMuxLane {
	return &udsMuxLane{
		name:        name,
		socketPath:  socketPath,
		dialTimeout: dialTimeout,
		seq:         seq,
		pending:     make(map[uint64]chan rpcCallOutcome),
	}
}

func (l *udsMuxLane) ensureConn(ctx context.Context) (net.Conn, bool, error) {
	l.mu.Lock()
	if l.closed {
		l.mu.Unlock()
		return nil, false, errors.New("worker client closed")
	}
	if l.conn != nil {
		c := l.conn
		l.mu.Unlock()
		return c, false, nil
	}
	l.mu.Unlock()

	l.dialMu.Lock()
	defer l.dialMu.Unlock()

	l.mu.Lock()
	if l.closed {
		l.mu.Unlock()
		return nil, false, errors.New("worker client closed")
	}
	if l.conn != nil {
		c := l.conn
		l.mu.Unlock()
		return c, false, nil
	}
	l.mu.Unlock()

	dialer := net.Dialer{Timeout: l.dialTimeout}
	newConn, err := dialer.DialContext(ctx, "unix", l.socketPath)
	if err != nil {
		return nil, false, fmt.Errorf("dial worker socket %s: %w", l.socketPath, err)
	}

	l.mu.Lock()
	if l.closed {
		l.mu.Unlock()
		_ = newConn.Close()
		return nil, false, errors.New("worker client closed")
	}
	if l.conn != nil {
		existing := l.conn
		l.mu.Unlock()
		_ = newConn.Close()
		return existing, false, nil
	}
	l.conn = newConn
	l.reconnects.Add(1)
	l.mu.Unlock()

	go l.readLoop(newConn)
	return newConn, true, nil
}

func (l *udsMuxLane) dropConn(c net.Conn, failErr error) {
	l.mu.Lock()
	matched := l.conn == c
	if matched {
		l.conn = nil
	}
	var waiters []chan rpcCallOutcome
	if matched && len(l.pending) > 0 {
		waiters = make([]chan rpcCallOutcome, 0, len(l.pending))
		for id, ch := range l.pending {
			waiters = append(waiters, ch)
			delete(l.pending, id)
		}
	}
	l.mu.Unlock()

	_ = c.Close()
	for _, ch := range waiters {
		select {
		case ch <- rpcCallOutcome{err: failErr}:
		default:
		}
	}
}

func (l *udsMuxLane) readLoop(c net.Conn) {
	for {
		rawResp, err := ReadFrame(c)
		if err != nil {
			l.dropConn(c, err)
			return
		}
		var resp rpcResponse
		if uErr := json.Unmarshal(rawResp, &resp); uErr != nil {
			l.dropConn(c, fmt.Errorf("decode worker response: %w", uErr))
			return
		}
		l.mu.Lock()
		ch, ok := l.pending[resp.ID]
		if ok {
			delete(l.pending, resp.ID)
		}
		l.mu.Unlock()
		if ok {
			select {
			case ch <- rpcCallOutcome{resp: resp}:
			default:
			}
		}
	}
}

func (l *udsMuxLane) close() error {
	l.mu.Lock()
	l.closed = true
	c := l.conn
	l.conn = nil
	waiters := make([]chan rpcCallOutcome, 0, len(l.pending))
	for id, ch := range l.pending {
		waiters = append(waiters, ch)
		delete(l.pending, id)
	}
	l.mu.Unlock()

	var err error
	if c != nil {
		err = c.Close()
	}
	closeErr := errors.New("worker client closed")
	for _, ch := range waiters {
		select {
		case ch <- rpcCallOutcome{err: closeErr}:
		default:
		}
	}
	return err
}

func (l *udsMuxLane) roundTripOnce(ctx context.Context, method string, params any) (rpcResponse, bool, error) {
	conn, isFresh, err := l.ensureConn(ctx)
	if err != nil {
		return rpcResponse{}, isFresh, err
	}

	reqID := l.seq.Add(1)
	if params == nil {
		params = struct{}{}
	}
	rawReq, err := json.Marshal(rpcRequest{
		JSONRPC: "2.0",
		ID:      reqID,
		Method:  method,
		Params:  params,
	})
	if err != nil {
		return rpcResponse{}, isFresh, err
	}

	respCh := make(chan rpcCallOutcome, 1)
	l.mu.Lock()
	if l.closed || l.conn != conn {
		l.mu.Unlock()
		return rpcResponse{}, false, errors.New("stale worker lane connection")
	}
	l.pending[reqID] = respCh
	l.mu.Unlock()

	l.writeMu.Lock()
	writeErr := WriteFrame(conn, rawReq)
	l.writeMu.Unlock()
	if writeErr != nil {
		l.mu.Lock()
		delete(l.pending, reqID)
		l.mu.Unlock()
		l.dropConn(conn, writeErr)
		return rpcResponse{}, isFresh, writeErr
	}

	select {
	case outcome := <-respCh:
		if outcome.err != nil {
			return rpcResponse{}, isFresh, outcome.err
		}
		return outcome.resp, isFresh, nil
	case <-ctx.Done():
		l.mu.Lock()
		delete(l.pending, reqID)
		l.mu.Unlock()
		return rpcResponse{}, isFresh, ctx.Err()
	}
}

// UDSClient communicates with C++ quesail-worker over a Unix Domain Socket using
// persistent multiplexed connections (separated into Fast-lane and Query-lane)
// with 4-byte big-endian uint32 length-prefixed JSON-RPC 2.0 frames.
type UDSClient struct {
	socketPath  string
	dialTimeout time.Duration
	callTimeout time.Duration
	seq         atomic.Uint64
	fastLane    *udsMuxLane
	queryLane   *udsMuxLane
}

// NewUDSClient constructs a worker client targeting the given Unix Domain Socket path.
func NewUDSClient(socketPath string) *UDSClient {
	c := &UDSClient{
		socketPath:  socketPath,
		dialTimeout: 3 * time.Second,
		callTimeout: 60 * time.Second,
	}
	c.fastLane = newUDSMuxLane("fast", socketPath, c.dialTimeout, &c.seq)
	c.queryLane = newUDSMuxLane("query", socketPath, c.dialTimeout, &c.seq)
	return c
}

// Close closes the underlying persistent UDS lane connections.
func (c *UDSClient) Close() error {
	var firstErr error
	if c.fastLane != nil {
		if err := c.fastLane.close(); err != nil && firstErr == nil {
			firstErr = err
		}
	}
	if c.queryLane != nil {
		if err := c.queryLane.close(); err != nil && firstErr == nil {
			firstErr = err
		}
	}
	return firstErr
}

// WriteFrame writes a 4-byte big-endian length-prefixed frame to w.
func WriteFrame(w io.Writer, payload []byte) error {
	if len(payload) < 2 || len(payload) > MaxFrameBytes {
		return fmt.Errorf("invalid frame length %d (must be 2..%d)", len(payload), MaxFrameBytes)
	}
	var hdr [4]byte
	binary.BigEndian.PutUint32(hdr[:], uint32(len(payload)))
	if _, err := w.Write(hdr[:]); err != nil {
		return err
	}
	_, err := w.Write(payload)
	return err
}

// ReadFrame reads a 4-byte big-endian length-prefixed frame from r.
func ReadFrame(r io.Reader) ([]byte, error) {
	var hdr [4]byte
	if _, err := io.ReadFull(r, hdr[:]); err != nil {
		return nil, err
	}
	n := binary.BigEndian.Uint32(hdr[:])
	if n < 2 || n > MaxFrameBytes {
		return nil, fmt.Errorf("invalid frame length %d", n)
	}
	buf := make([]byte, n)
	if _, err := io.ReadFull(r, buf); err != nil {
		return nil, err
	}
	return buf, nil
}

func isFastLaneMethod(method string) bool {
	switch method {
	case "worker.ping",
		"worker.table_ddl_preview",
		"worker.diagnose_sql",
		"worker.complete_sql",
		"worker.symbol_info",
		"worker.optimize_sql",
		"worker.convert_sql",
		"worker.policy_check",
		"worker.rollback_plan",
		"worker.format_sql",
		"worker.server_ops_parse",
		"worker.sql_batch_assess",
		"worker.cancel":
		return true
	default:
		return false
	}
}

func (c *UDSClient) laneForMethod(method string) *udsMuxLane {
	if isFastLaneMethod(method) {
		return c.fastLane
	}
	return c.queryLane
}

func (c *UDSClient) call(ctx context.Context, method string, params any, out any, cancellableReqID string) error {
	if c.socketPath == "" {
		return errors.New("worker socket path not configured")
	}
	callCtx := ctx
	var cancelTimeout context.CancelFunc
	if _, hasDeadline := ctx.Deadline(); !hasDeadline {
		callCtx, cancelTimeout = context.WithTimeout(ctx, c.callTimeout)
		defer cancelTimeout()
	}

	if cancellableReqID != "" && method != "worker.cancel" {
		done := make(chan struct{})
		defer close(done)
		go func() {
			select {
			case <-callCtx.Done():
				cancelCtx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
				defer cancel()
				_, _ = c.Cancel(cancelCtx, cancellableReqID)
			case <-done:
			}
		}()
	}

	lane := c.laneForMethod(method)
	lane.totalCalls.Add(1)
	resp, isFresh, err := lane.roundTripOnce(callCtx, method, params)
	// Transparently redial once if an already-open idle socket hit EOF/write failure before completing.
	if err != nil && !isFresh && callCtx.Err() == nil {
		resp, _, err = lane.roundTripOnce(callCtx, method, params)
	}
	if err != nil {
		lane.totalErrors.Add(1)
		return err
	}
	if resp.Error != nil {
		lane.totalErrors.Add(1)
		return resp.Error
	}
	if out != nil && len(resp.Result) > 0 {
		if err := json.Unmarshal(resp.Result, out); err != nil {
			lane.totalErrors.Add(1)
			return fmt.Errorf("decode worker result for %s: %w", method, err)
		}
	}
	return nil
}

func (l *udsMuxLane) stats() LaneStats {
	l.mu.Lock()
	connected := l.conn != nil && !l.closed
	inFlight := len(l.pending)
	l.mu.Unlock()
	return LaneStats{
		Name:        l.name,
		Connected:   connected,
		InFlight:    inFlight,
		TotalCalls:  l.totalCalls.Load(),
		TotalErrors: l.totalErrors.Load(),
		Reconnects:  l.reconnects.Load(),
	}
}

// Stats returns live multiplexed UDS lane metrics.
func (c *UDSClient) Stats() PoolStats {
	var lanes []LaneStats
	if c.fastLane != nil {
		lanes = append(lanes, c.fastLane.stats())
	}
	if c.queryLane != nil {
		lanes = append(lanes, c.queryLane.stats())
	}
	return PoolStats{
		SocketPath: c.socketPath,
		Lanes:      lanes,
	}
}

func (c *UDSClient) Ping(ctx context.Context) (PingResult, error) {
	var res PingResult
	err := c.call(ctx, "worker.ping", struct{}{}, &res, "")
	return res, err
}

func (c *UDSClient) Query(ctx context.Context, p QueryParams) (QueryResult, error) {
	var res QueryResult
	err := c.call(ctx, "worker.query", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) Schema(ctx context.Context, p SchemaParams) (SchemaResult, error) {
	var res SchemaResult
	err := c.call(ctx, "worker.schema", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) Catalog(ctx context.Context, p CatalogParams) (CatalogResult, error) {
	var res CatalogResult
	err := c.call(ctx, "worker.catalog", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) TableDetail(ctx context.Context, p TableDetailParams) (TableDetailResult, error) {
	var res TableDetailResult
	err := c.call(ctx, "worker.table_detail", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) StatementTemplate(ctx context.Context, p StatementTemplateParams) (StatementTemplateResult, error) {
	var res StatementTemplateResult
	err := c.call(ctx, "worker.statement_template", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) TableActionSQL(ctx context.Context, p TableActionSQLParams) (TableActionSQLResult, error) {
	var res TableActionSQLResult
	err := c.call(ctx, "worker.table_action_sql", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) SchemaCompare(ctx context.Context, p SchemaCompareParams) (SchemaCompareResult, error) {
	var res SchemaCompareResult
	err := c.call(ctx, "worker.schema_compare", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) DataCompare(ctx context.Context, p DataCompareParams) (DataCompareResult, error) {
	var res DataCompareResult
	err := c.call(ctx, "worker.data_compare", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) ObjectDependencies(ctx context.Context, p ObjectDependenciesParams) (ObjectDependenciesResult, error) {
	var res ObjectDependenciesResult
	err := c.call(ctx, "worker.object_dependencies", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) ExportResult(ctx context.Context, p ExportResultParams) (ExportResultResult, error) {
	var res ExportResultResult
	err := c.call(ctx, "worker.export_result", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) TableDDLPreview(ctx context.Context, p TableDDLPreviewParams) (TableDDLPreviewResult, error) {
	var res TableDDLPreviewResult
	err := c.call(ctx, "worker.table_ddl_preview", p, &res, "")
	return res, err
}

func (c *UDSClient) ObjectSource(ctx context.Context, p ObjectSourceParams) (ObjectSourceResult, error) {
	var res ObjectSourceResult
	err := c.call(ctx, "worker.object_source", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) TableData(ctx context.Context, p TableDataParams) (TableDataResult, error) {
	var res TableDataResult
	err := c.call(ctx, "worker.table_data", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) DataCommit(ctx context.Context, p DataCommitParams) (DataCommitResult, error) {
	var res DataCommitResult
	err := c.call(ctx, "worker.data_commit", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) Explain(ctx context.Context, p ExplainParams) (ExplainResult, error) {
	var res ExplainResult
	err := c.call(ctx, "worker.explain", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) DiagnoseSQL(ctx context.Context, p DiagnoseSQLParams) (DiagnoseSQLResult, error) {
	var res DiagnoseSQLResult
	err := c.call(ctx, "worker.diagnose_sql", p, &res, "")
	return res, err
}

func (c *UDSClient) CompleteSQL(ctx context.Context, p CompleteSQLParams) (CompleteSQLResult, error) {
	var res CompleteSQLResult
	err := c.call(ctx, "worker.complete_sql", p, &res, "")
	return res, err
}

func (c *UDSClient) WarmMetadata(ctx context.Context, p WarmMetadataParams) (WarmMetadataResult, error) {
	var res WarmMetadataResult
	err := c.call(ctx, "worker.warm_metadata", p, &res, "")
	return res, err
}

func (c *UDSClient) InvalidateMetadata(ctx context.Context, p InvalidateMetadataParams) (InvalidateMetadataResult, error) {
	var res InvalidateMetadataResult
	err := c.call(ctx, "worker.invalidate_metadata", p, &res, "")
	return res, err
}

func (c *UDSClient) SymbolInfo(ctx context.Context, p SymbolInfoParams) (SymbolInfoResult, error) {
	var res SymbolInfoResult
	err := c.call(ctx, "worker.symbol_info", p, &res, "")
	return res, err
}

func (c *UDSClient) OptimizeSQL(ctx context.Context, p OptimizeSQLParams) (OptimizeSQLResult, error) {
	var res OptimizeSQLResult
	err := c.call(ctx, "worker.optimize_sql", p, &res, "")
	return res, err
}

func (c *UDSClient) ConvertSQL(ctx context.Context, p ConvertSQLParams) (ConvertSQLResult, error) {
	var res ConvertSQLResult
	err := c.call(ctx, "worker.convert_sql", p, &res, "")
	return res, err
}

func (c *UDSClient) PolicyCheck(ctx context.Context, p PolicyCheckParams) (PolicyCheckResult, error) {
	var res PolicyCheckResult
	err := c.call(ctx, "worker.policy_check", p, &res, "")
	return res, err
}

func (c *UDSClient) RollbackPlan(ctx context.Context, p RollbackPlanParams) (RollbackPlanResult, error) {
	var res RollbackPlanResult
	err := c.call(ctx, "worker.rollback_plan", p, &res, "")
	return res, err
}

func (c *UDSClient) FormatSQL(ctx context.Context, p FormatSQLParams) (FormatSQLResult, error) {
	var res FormatSQLResult
	err := c.call(ctx, "worker.format_sql", p, &res, "")
	return res, err
}

func (c *UDSClient) HealthInspect(ctx context.Context, p HealthInspectParams) (HealthInspectResult, error) {
	var res HealthInspectResult
	err := c.call(ctx, "worker.health_inspect", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) DBMonitor(ctx context.Context, p DBMonitorParams) (DBMonitorResult, error) {
	var res DBMonitorResult
	err := c.call(ctx, "worker.db_monitor", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) SlowSQL(ctx context.Context, p SlowSQLParams) (SlowSQLResult, error) {
	var res SlowSQLResult
	err := c.call(ctx, "worker.slow_sql", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) KillSession(ctx context.Context, p KillSessionParams) (KillSessionResult, error) {
	var res KillSessionResult
	err := c.call(ctx, "worker.kill_session", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) ServerOpsParse(ctx context.Context, p ServerOpsParseParams) (ServerOpsParseResult, error) {
	var res ServerOpsParseResult
	err := c.call(ctx, "worker.server_ops_parse", p, &res, "")
	return res, err
}

func (c *UDSClient) TableChildBatch(ctx context.Context, p TableChildBatchParams) (TableChildBatchResult, error) {
	var res TableChildBatchResult
	err := c.call(ctx, "worker.table_child_batch", p, &res, p.RequestID)
	return res, err
}

func (c *UDSClient) Cancel(ctx context.Context, requestID string) (bool, error) {
	var res struct {
		Cancelled bool `json:"cancelled"`
	}
	err := c.call(ctx, "worker.cancel", map[string]string{"requestId": requestID}, &res, "")
	return res.Cancelled, err
}
