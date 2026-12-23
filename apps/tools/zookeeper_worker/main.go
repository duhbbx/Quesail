package main

import (
	"bufio"
	"context"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"net"
	"os"
	"strconv"
	"strings"
	"sync"
	"time"
	"unicode/utf8"

	"github.com/go-zookeeper/zk"
)

const maxLineBytes = 8 << 20

type aclSpec struct {
	Scheme   string `json:"scheme"`
	Identity string `json:"identity"`
	Perms    int32  `json:"perms"`
}

type request struct {
	Operation        string    `json:"operation"`
	Host             string    `json:"host"`
	Port             int       `json:"port"`
	User             string    `json:"user"`
	Password         string    `json:"password"`
	RootPath         string    `json:"rootPath"`
	ConnectTimeoutMs int       `json:"connectTimeoutMs"`
	Path             string    `json:"path"`
	Mode             string    `json:"mode"`
	DataB64          string    `json:"dataB64"`
	NullData         bool      `json:"nullData"`
	ACL              []aclSpec `json:"acl"`
	Version          int32     `json:"version"`
	CreationZxid     string    `json:"creationZxid"`
	Writes           bool      `json:"writes"`
	TimeoutMs        int       `json:"timeoutMs"`
	MaxRows          int       `json:"maxRows"`
	MaxCell          int       `json:"maxCell"`
	MaxBytes         int       `json:"maxBytes"`
}

var workerVersion = "dev"

const protocolVersion = 1

var workerCapabilities = []string{"command", "digest_auth", "soft_cancel"}

type response struct {
	Error            string   `json:"error,omitempty"`
	Cancelled        bool     `json:"cancelled,omitempty"`
	ProtocolVersion  int      `json:"protocolVersion,omitempty"`
	WorkerVersion    string   `json:"workerVersion,omitempty"`
	Capabilities     []string `json:"capabilities,omitempty"`
	Columns          []string `json:"columns,omitempty"`
	Types            []string `json:"types,omitempty"`
	Rows             [][]any  `json:"rows,omitempty"`
	AffectedRows     *int64   `json:"affectedRows,omitempty"`
	Truncated        bool     `json:"truncated,omitempty"`
	CellTruncated    bool     `json:"cellTruncated,omitempty"`
	ExecutionUnknown bool     `json:"executionUnknown,omitempty"`
}

type noopLogger struct{}

func (noopLogger) Printf(string, ...any) {}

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

func int64Cell(v int64) map[string]string {
	return map[string]string{"integer": strconv.FormatInt(v, 10)}
}

func bytesCell(b []byte, maxCell int) (any, bool) {
	if b == nil {
		return nil, false
	}
	trunc := len(b) > maxCell
	if trunc {
		b = b[:maxCell]
	}
	return map[string]string{"bytes": base64.StdEncoding.EncodeToString(b)}, trunc
}

func eventLabel(t zk.EventType) string {
	switch t {
	case zk.EventNodeCreated:
		return "CREATED"
	case zk.EventNodeDataChanged:
		return "CHANGED"
	case zk.EventNodeDeleted:
		return "DELETED"
	case zk.EventNodeChildrenChanged:
		return "CHILDREN"
	default:
		return "DISCONNECTED"
	}
}

func toZkACLs(specs []aclSpec, hasUser bool) []zk.ACL {
	if len(specs) == 0 {
		if hasUser {
			return zk.WorldACL(zk.PermAll) // auth fallback handled below via creator/digest when supported
		}
		return zk.WorldACL(zk.PermAll)
	}
	out := make([]zk.ACL, 0, len(specs))
	for _, s := range specs {
		out = append(out, zk.ACL{
			Perms:  s.Perms,
			Scheme: s.Scheme,
			ID:     s.Identity,
		})
	}
	return out
}

func handleCommand(conn *zk.Conn, endpoint string, hasUser bool, req request) response {
	return handleCommandWithContext(context.Background(), conn, endpoint, hasUser, req)
}

func handleCommandWithContext(ctx context.Context, conn *zk.Conn, endpoint string, hasUser bool, req request) response {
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
		maxBytes = 8 << 20
	}
	timeout := time.Duration(max(1000, req.TimeoutMs)) * time.Millisecond

	if req.Writes {
		if req.CreationZxid != "" {
			expectedZxid, err := strconv.ParseInt(req.CreationZxid, 10, 64)
			if err != nil {
				return response{Error: "创建事务 ID 格式无效"}
			}
			exists, stat, err := conn.Exists(req.Path)
			if err != nil {
				return response{Error: err.Error()}
			}
			if !exists || stat == nil {
				return response{Error: "节点不存在"}
			}
			if stat.Czxid != expectedZxid {
				return response{Error: "节点已被重新创建，请重新读取后再提交。"}
			}
		}

		var data []byte
		if !req.NullData && req.DataB64 != "" {
			var err error
			data, err = base64.StdEncoding.DecodeString(req.DataB64)
			if err != nil {
				return response{Error: "ZooKeeper 节点数据 Base64 无效"}
			}
		}
		acls := toZkACLs(req.ACL, hasUser)

		var resultPath string
		var resultVer any
		switch req.Operation {
		case "create":
			flags := int32(0)
			if req.Mode == "persistentSequential" {
				flags = zk.FlagSequence
			}
			created, err := conn.Create(req.Path, data, flags, acls)
			if err != nil {
				unknown := err == zk.ErrConnectionClosed || err == zk.ErrSessionExpired
				return response{Error: fmt.Sprintf("ZooKeeper：%v", err), ExecutionUnknown: unknown}
			}
			resultPath = created
		case "set":
			stat, err := conn.Set(req.Path, data, req.Version)
			if err != nil {
				unknown := err == zk.ErrConnectionClosed || err == zk.ErrSessionExpired
				return response{Error: fmt.Sprintf("ZooKeeper：%v", err), ExecutionUnknown: unknown}
			}
			resultPath = req.Path
			resultVer = stat.Version
		case "delete":
			if err := conn.Delete(req.Path, req.Version); err != nil {
				unknown := err == zk.ErrConnectionClosed || err == zk.ErrSessionExpired
				return response{Error: fmt.Sprintf("ZooKeeper：%v", err), ExecutionUnknown: unknown}
			}
			resultPath = req.Path
		case "setAcl":
			if _, err := conn.SetACL(req.Path, acls, req.Version); err != nil {
				unknown := err == zk.ErrConnectionClosed || err == zk.ErrSessionExpired
				return response{Error: fmt.Sprintf("ZooKeeper：%v", err), ExecutionUnknown: unknown}
			}
			resultPath = req.Path
		default:
			return response{Error: "未知的 ZooKeeper 写入操作"}
		}
		one := int64(1)
		return response{
			Columns:      []string{"路径", "操作", "版本"},
			Types:        []string{"TEXT", "TEXT", "INTEGER"},
			Rows:         [][]any{{resultPath, req.Operation, resultVer}},
			AffectedRows: &one,
		}
	}

	switch req.Operation {
	case "watch", "watchChildren":
		var ch <-chan zk.Event
		var err error
		if req.Operation == "watchChildren" {
			_, _, ch, err = conn.ChildrenW(req.Path)
		} else {
			_, _, ch, err = conn.ExistsW(req.Path)
		}
		if err != nil {
			return response{Error: fmt.Sprintf("ZooKeeper：%v", err)}
		}
		select {
		case ev := <-ch:
			return response{
				Columns: []string{"路径", "事件"},
				Rows:    [][]any{{req.Path, eventLabel(ev.Type)}},
			}
		case <-ctx.Done():
			return response{Cancelled: true}
		case <-time.After(timeout):
			return response{Error: "ZooKeeper 请求超时"}
		}
	case "service", "sync":
		syncedPath, err := conn.Sync(req.Path)
		if err != nil {
			return response{Error: fmt.Sprintf("ZooKeeper：%v", err)}
		}
		rows := [][]any{{"同步路径", syncedPath}}
		if req.Operation == "service" {
			state := "其他"
			if conn.State() == zk.StateHasSession {
				state = "已连接"
			}
			rows = append(rows,
				[]any{"服务器", endpoint},
				[]any{"会话状态", state},
				[]any{"会话 ID", fmt.Sprintf("0x%x", conn.SessionID())},
			)
		}
		return response{
			Columns: []string{"属性", "值"},
			Types:   []string{"TEXT", "TEXT"},
			Rows:    rows,
		}
	case "children":
		children, _, err := conn.Children(req.Path)
		if err != nil {
			return response{Error: fmt.Sprintf("ZooKeeper：%v", err)}
		}
		rows := make([][]any, 0, min(len(children), maxRows))
		used := 0
		truncated := false
		for _, child := range children {
			if len(rows) >= maxRows {
				truncated = true
				break
			}
			c, ct := boundedUTF8(child, maxCell)
			used += len(c)*2 + 112
			if used > maxBytes {
				truncated = true
				break
			}
			_ = ct
			rows = append(rows, []any{c})
		}
		return response{Columns: []string{"节点"}, Rows: rows, Truncated: truncated}
	case "acl":
		acls, stat, err := conn.GetACL(req.Path)
		if err != nil {
			return response{Error: fmt.Sprintf("ZooKeeper：%v", err)}
		}
		rows := make([][]any, 0, min(len(acls), maxRows))
		truncated := len(acls) > maxRows
		limit := min(len(acls), maxRows)
		for i := 0; i < limit; i++ {
			a := acls[i]
			rows = append(rows, []any{a.Scheme, a.ID, a.Perms, stat.Aversion, int64Cell(stat.Czxid)})
		}
		return response{
			Columns:   []string{"方案", "主体", "权限位", "ACL 版本", "创建事务"},
			Types:     []string{"TEXT", "TEXT", "INTEGER", "INTEGER", "BIGINT"},
			Rows:      rows,
			Truncated: truncated,
		}
	case "get":
		data, stat, err := conn.Get(req.Path)
		if err != nil {
			return response{Error: fmt.Sprintf("ZooKeeper：%v", err)}
		}
		cell, clipped := bytesCell(data, maxCell)
		return response{
			Columns:       []string{"路径", "数据", "版本", "子节点数", "创建事务"},
			Types:         []string{"TEXT", "BLOB", "INTEGER", "INTEGER", "BIGINT"},
			Rows:          [][]any{{req.Path, cell, stat.Version, stat.NumChildren, int64Cell(stat.Czxid)}},
			CellTruncated: clipped,
		}
	default: // stat
		exists, stat, err := conn.Exists(req.Path)
		if err != nil {
			return response{Error: fmt.Sprintf("ZooKeeper：%v", err)}
		}
		if !exists || stat == nil {
			return response{Error: "ZooKeeper：节点不存在"}
		}
		return response{
			Columns: []string{"路径", "版本", "子节点数", "数据长度", "最后修改事务", "创建事务", "ACL 版本", "子节点版本", "临时节点所属会话"},
			Types:   []string{"TEXT", "INTEGER", "INTEGER", "INTEGER", "BIGINT", "BIGINT", "INTEGER", "INTEGER", "BIGINT"},
			Rows: [][]any{{
				req.Path,
				stat.Version,
				stat.NumChildren,
				stat.DataLength,
				int64Cell(stat.Mzxid),
				int64Cell(stat.Czxid),
				stat.Aversion,
				stat.Cversion,
				int64Cell(stat.EphemeralOwner),
			}},
		}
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
			"worker":          "zookeeper",
			"protocolVersion": protocolVersion,
			"workerVersion":   workerVersion,
			"capabilities":    workerCapabilities,
		})
		return
	}
	scanner := bufio.NewScanner(os.Stdin)
	scanner.Buffer(make([]byte, 64*1024), maxLineBytes)
	var conn *zk.Conn
	var endpoint string
	var hasUser bool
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
		if conn != nil {
			conn.Close()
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
		if req.Operation == "cancel" {
			if activeCancel != nil {
				activeCancel()
			}
			continue
		}
		if req.Operation == "open" {
			waitActive(true)
			if conn != nil {
				conn.Close()
				conn = nil
			}
			port := req.Port
			if port <= 0 {
				port = 2181
			}
			endpoint = net.JoinHostPort(req.Host, strconv.Itoa(port))
			timeout := time.Duration(max(3000, req.ConnectTimeoutMs)) * time.Millisecond
			c, events, err := zk.Connect([]string{endpoint}, timeout, zk.WithLogger(noopLogger{}))
			if err != nil {
				writeResponse(response{Error: fmt.Sprintf("无法连接 ZooKeeper：%v", err)})
				continue
			}
			deadline := time.After(timeout)
			connected := false
			for !connected {
				select {
				case ev, ok := <-events:
					if !ok {
						c.Close()
						writeResponse(response{Error: "ZooKeeper 会话事件通道已关闭"})
						goto nextReq
					}
					if ev.State == zk.StateHasSession {
						connected = true
					} else if ev.State == zk.StateAuthFailed || ev.State == zk.StateExpired {
						c.Close()
						writeResponse(response{Error: "ZooKeeper 会话认证或连接失败"})
						goto nextReq
					}
				case <-deadline:
					c.Close()
					writeResponse(response{Error: "ZooKeeper 连接超时"})
					goto nextReq
				}
			}
			hasUser = req.User != ""
			if hasUser {
				if err := c.AddAuth("digest", []byte(req.User+":"+req.Password)); err != nil {
					c.Close()
					writeResponse(response{Error: fmt.Sprintf("ZooKeeper 认证失败：%v", err)})
					continue
				}
			}
			rootPath := req.RootPath
			if rootPath == "" {
				rootPath = "/"
			}
			exists, _, err := c.Exists(rootPath)
			if err != nil {
				c.Close()
				writeResponse(response{Error: fmt.Sprintf("ZooKeeper：%v", err)})
				continue
			}
			if !exists {
				c.Close()
				writeResponse(response{Error: "ZooKeeper：指定根路径不存在"})
				continue
			}
			conn = c
			writeResponse(response{
				ProtocolVersion: protocolVersion,
				WorkerVersion:   workerVersion,
				Capabilities:    workerCapabilities,
			})
		} else {
			if conn == nil {
				writeResponse(response{Error: "ZooKeeper 会话尚未建立"})
				continue
			}
			if activeDone != nil {
				writeResponse(response{Error: "ZooKeeper 正在执行上一条命令"})
				continue
			}
			ctx, cancel := context.WithCancel(context.Background())
			done := make(chan struct{})
			activeCancel = cancel
			activeDone = done
			curConn, curEndpoint, curHasUser := conn, endpoint, hasUser
			go func(r request) {
				defer close(done)
				defer cancel()
				res := handleCommandWithContext(ctx, curConn, curEndpoint, curHasUser, r)
				if ctx.Err() == context.Canceled && res.Error != "" && !res.ExecutionUnknown {
					res = response{Cancelled: true}
				}
				writeResponse(res)
			}(req)
		}
	nextReq:
	}
}
