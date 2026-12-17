package worker

import (
	"context"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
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

// UDSClient communicates with C++ quesail-worker over a Unix Domain Socket using
// 4-byte big-endian uint32 length-prefixed JSON-RPC 2.0 frames.
type UDSClient struct {
	socketPath  string
	dialTimeout time.Duration
	callTimeout time.Duration
	seq         atomic.Uint64
}

// NewUDSClient constructs a worker client targeting the given Unix Domain Socket path.
func NewUDSClient(socketPath string) *UDSClient {
	return &UDSClient{
		socketPath:  socketPath,
		dialTimeout: 3 * time.Second,
		callTimeout: 60 * time.Second,
	}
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

func (c *UDSClient) call(ctx context.Context, method string, params any, out any, cancellableReqID string) error {
	if c.socketPath == "" {
		return errors.New("worker socket path not configured")
	}
	dialer := net.Dialer{Timeout: c.dialTimeout}
	conn, err := dialer.DialContext(ctx, "unix", c.socketPath)
	if err != nil {
		return fmt.Errorf("dial worker socket %s: %w", c.socketPath, err)
	}
	defer conn.Close()

	if deadline, ok := ctx.Deadline(); ok {
		_ = conn.SetDeadline(deadline)
	} else {
		_ = conn.SetDeadline(time.Now().Add(c.callTimeout))
	}

	// Propagate context cancellation via worker.cancel and close socket cleanly.
	done := make(chan struct{})
	defer close(done)
	if cancellableReqID != "" {
		go func() {
			select {
			case <-ctx.Done():
				cancelCtx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
				defer cancel()
				_, _ = c.Cancel(cancelCtx, cancellableReqID)
				_ = conn.Close()
			case <-done:
			}
		}()
	}

	reqID := c.seq.Add(1)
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
		return err
	}
	if err := WriteFrame(conn, rawReq); err != nil {
		return err
	}
	rawResp, err := ReadFrame(conn)
	if err != nil {
		return err
	}
	var resp rpcResponse
	if err := json.Unmarshal(rawResp, &resp); err != nil {
		return fmt.Errorf("decode worker response: %w", err)
	}
	if resp.Error != nil {
		return resp.Error
	}
	if out != nil && len(resp.Result) > 0 {
		if err := json.Unmarshal(resp.Result, out); err != nil {
			return fmt.Errorf("decode worker result for %s: %w", method, err)
		}
	}
	return nil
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

func (c *UDSClient) Cancel(ctx context.Context, requestID string) (bool, error) {
	var res struct {
		Cancelled bool `json:"cancelled"`
	}
	err := c.call(ctx, "worker.cancel", map[string]string{"requestId": requestID}, &res, "")
	return res.Cancelled, err
}
