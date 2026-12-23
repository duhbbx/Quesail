package main

import (
	"bufio"
	"crypto/tls"
	"crypto/x509"
	"encoding/base64"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"os"
	"runtime/debug"
	"strconv"
	"strings"
	"sync"
	"time"
	"unicode"
	"unicode/utf8"

	"github.com/vesoft-inc/fbthrift/thrift/lib/go/thrift"
	nebula "github.com/vesoft-inc/nebula-go/v3"
	"github.com/vesoft-inc/nebula-go/v3/nebula/graph"
)

const (
	maxRequestBytes = 4 << 20
	maxResultBytes  = 6 << 20
	maxColumns      = 1024
	maxGraphItems   = 128
	maxReplyFrame   = 16 << 20
)

type request struct {
	Operation, Host, User, Password, Space, CA, Query string
	Port, TimeoutMs, MaxRows, MaxBytes, MaxCell       int
	TLS                                               bool
}

var workerVersion = "dev"

const protocolVersion = 1

var workerCapabilities = []string{"query", "tls", "soft_cancel"}

type response struct {
	Error           string   `json:"error,omitempty"`
	Cancelled       bool     `json:"cancelled,omitempty"`
	Version         string   `json:"version,omitempty"`
	ProtocolVersion int      `json:"protocolVersion,omitempty"`
	WorkerVersion   string   `json:"workerVersion,omitempty"`
	Capabilities    []string `json:"capabilities,omitempty"`
	Session         string   `json:"session,omitempty"`
	Columns         []string `json:"columns,omitempty"`
	Types           []string `json:"types,omitempty"`
	Rows            [][]any  `json:"rows,omitempty"`
	Truncated       bool     `json:"truncated,omitempty"`
	CellTruncated   bool     `json:"cellTruncated,omitempty"`
	Disconnected    bool     `json:"disconnected,omitempty"`
}

type worker struct {
	session *session
	profile request
}

type session struct {
	client *graph.GraphServiceClient
	id     int64
}

// Inspect the frame size before handing the response to the generated decoder.
type framedConn struct {
	net.Conn
	header    [4]byte
	offset    int
	remaining int
}

func (c *framedConn) Read(dst []byte) (int, error) {
	if len(dst) == 0 {
		return 0, nil
	}
	if c.offset == 0 && c.remaining == 0 {
		if _, err := io.ReadFull(c.Conn, c.header[:]); err != nil {
			return 0, err
		}
		size := binary.BigEndian.Uint32(c.header[:])
		if size < 4 || size > maxReplyFrame {
			return 0, fmt.Errorf("invalid or oversized NebulaGraph response frame")
		}
		c.remaining = int(size)
		c.offset = len(c.header)
	}
	if c.offset > 0 {
		n := copy(dst, c.header[len(c.header)-c.offset:])
		c.offset -= n
		return n, nil
	}
	n, err := c.Conn.Read(dst[:min(len(dst), c.remaining)])
	c.remaining -= n
	return n, err
}

func bounded(text string, size int) string {
	if len(text) <= size {
		return text
	}
	for size > 0 && !utf8.RuneStart(text[size]) {
		size--
	}
	return text[:size]
}

func useSpace(session *session, name string) error {
	if name == "" {
		return nil
	}
	if len(name) > 256 || strings.ContainsRune(name, '`') || strings.ContainsFunc(name, unicode.IsControl) {
		return fmt.Errorf("invalid graph space")
	}
	_, err := session.execute("USE `" + name + "`")
	return err
}

func (s *session) close() {
	if s.id != 0 {
		_ = s.client.Signout(s.id)
	}
	_ = s.client.Close()
}

func (s *session) execute(query string) (*nebula.ResultSet, error) {
	reply, err := s.client.Execute(s.id, []byte(query))
	if err != nil {
		// The server may have executed the statement before transport failed.
		_ = s.client.Close()
		return nil, err
	}
	rs, err := nebula.GenResultSet(reply)
	if err != nil {
		return nil, err
	}
	if !rs.IsSucceed() {
		return nil, fmt.Errorf("%s", rs.GetErrorMsg())
	}
	return rs, nil
}

func connect(p request) (*session, error) {
	address := net.JoinHostPort(p.Host, strconv.Itoa(p.Port))
	dialer := net.Dialer{Timeout: time.Duration(p.TimeoutMs) * time.Millisecond}
	var conn net.Conn
	var err error
	if p.TLS {
		config := &tls.Config{MinVersion: tls.VersionTLS12, ServerName: p.Host}
		if p.CA != "" {
			roots := x509.NewCertPool()
			if !roots.AppendCertsFromPEM([]byte(p.CA)) {
				return nil, fmt.Errorf("invalid server CA certificate")
			}
			config.RootCAs = roots
		}
		conn, err = tls.DialWithDialer(&dialer, "tcp", address, config)
	} else {
		conn, err = dialer.Dial("tcp", address)
	}
	if err != nil {
		return nil, err
	}
	sock, err := thrift.NewSocket(thrift.SocketConn(&framedConn{Conn: conn}), thrift.SocketTimeout(dialer.Timeout))
	if err != nil {
		_ = conn.Close()
		return nil, err
	}
	transport := thrift.NewHeaderTransport(thrift.NewBufferedTransportFactory(128 << 10).GetTransport(sock))
	client := graph.NewGraphServiceClientFactory(transport, thrift.NewHeaderProtocolFactory())
	success := false
	defer func() {
		if !success {
			_ = client.Close()
		}
	}()
	hello, err := client.VerifyClientVersion(graph.NewVerifyClientVersionReq())
	if err != nil {
		return nil, err
	}
	if int32(hello.GetErrorCode()) != 0 {
		return nil, fmt.Errorf("NebulaGraph protocol handshake rejected: %d", hello.GetErrorCode())
	}
	auth, err := client.Authenticate([]byte(p.User), []byte(p.Password))
	if err != nil {
		return nil, err
	}
	if int32(auth.GetErrorCode()) != 0 || auth.GetSessionID() == 0 {
		return nil, fmt.Errorf("NebulaGraph authentication rejected: %d", auth.GetErrorCode())
	}
	session := &session{client: client, id: auth.GetSessionID()}
	if err := useSpace(session, p.Space); err != nil {
		session.close()
		return nil, err
	}
	success = true
	return session, nil
}

func (w *worker) close() {
	if w.session != nil {
		w.session.close()
	}
}

func (w *worker) open(p request) (response, error) {
	if w.session != nil || p.Host == "" || p.User == "" || p.Port < 1 || p.Port > 65535 ||
		p.TimeoutMs < 1000 || p.TimeoutMs > 600000 {
		return response{}, fmt.Errorf("invalid connection options")
	}
	var err error
	w.session, err = connect(p)
	if err != nil {
		return response{}, err
	}
	w.profile = p
	var version string
	if hosts, err := w.session.execute("SHOW HOSTS GRAPH"); err == nil && hosts.GetRowSize() > 0 {
		if row, err := hosts.GetRowValuesByIndex(0); err == nil {
			if value, err := row.GetValueByColName("Version"); err == nil {
				version, _ = value.AsString()
			}
		}
	}
	return response{
		Version:         bounded(version, 128),
		ProtocolVersion: protocolVersion,
		WorkerVersion:   workerVersion,
		Capabilities:    workerCapabilities,
		Session:         strconv.FormatInt(w.session.id, 10),
	}, nil
}

func properties(values map[string]*nebula.ValueWrapper) map[string]any {
	out := map[string]any{}
	for name, value := range values {
		if len(out) >= 32 {
			break
		}
		if value != nil {
			out[bounded(name, 128)] = bounded(cellText(value), 512)
		}
	}
	return out
}

func cellText(value *nebula.ValueWrapper) string {
	if value.IsString() {
		text, _ := value.AsString()
		return text
	}
	if value.IsList() || value.IsSet() || value.IsMap() {
		return value.GetType()
	}
	return value.String()
}

func vertex(node *nebula.Node) map[string]any {
	id := node.GetID()
	tags := node.GetTags()
	if len(tags) > 16 {
		tags = tags[:16]
	}
	details := map[string]any{}
	for _, tag := range tags {
		values, _ := node.Properties(tag)
		details[bounded(tag, 128)] = properties(values)
	}
	return map[string]any{"kind": "node", "id": bounded(cellText(&id), 512),
		"labels": tags, "properties": details}
}

func relationship(edge *nebula.Relationship) map[string]any {
	sourceID, targetID := edge.GetSrcVertexID(), edge.GetDstVertexID()
	source, target := bounded(cellText(&sourceID), 512), bounded(cellText(&targetID), 512)
	name := bounded(edge.GetEdgeName(), 128)
	rank := strconv.FormatInt(edge.GetRanking(), 10)
	id, _ := json.Marshal([]string{source, name, rank, target})
	return map[string]any{"kind": "relationship", "id": string(id), "source": source,
		"target": target, "type": name, "properties": properties(edge.Properties())}
}

func graphCell(graph any, maxBytes int) (any, bool) {
	data, err := json.Marshal(graph)
	if err == nil && len(data) <= maxBytes {
		return string(data), false
	}
	return nil, true
}

func cell(value *nebula.ValueWrapper, maxBytes int) (any, string, bool) {
	switch value.GetType() {
	case "null", "empty":
		return nil, "", false
	case "bool":
		b, _ := value.AsBool()
		return b, "BOOL", false
	case "int":
		n, _ := value.AsInt()
		return map[string]string{"integer": strconv.FormatInt(n, 10)}, "INT64", false
	case "float":
		f, _ := value.AsFloat()
		return map[string]string{"real": strconv.FormatFloat(f, 'g', -1, 64)}, "DOUBLE", false
	case "vertex":
		node, _ := value.AsNode()
		data, clipped := graphCell(vertex(node), maxBytes)
		return data, "NODE", clipped
	case "edge":
		edge, _ := value.AsRelationship()
		data, clipped := graphCell(relationship(edge), maxBytes)
		return data, "RELATIONSHIP", clipped
	case "path":
		path, _ := value.AsPath()
		nodes, edges := path.GetNodes(), path.GetRelationships()
		if len(nodes) > maxGraphItems || len(edges) > maxGraphItems {
			return nil, "PATH", true
		}
		vertices, relationships := make([]any, 0, len(nodes)), make([]any, 0, len(edges))
		for _, node := range nodes {
			vertices = append(vertices, vertex(node))
		}
		for _, edge := range edges {
			relationships = append(relationships, relationship(edge))
		}
		data, clipped := graphCell(map[string]any{"kind": "path", "nodes": vertices,
			"relationships": relationships}, maxBytes)
		return data, "PATH", clipped
	case "string":
		text, _ := value.AsString()
		if !utf8.ValidString(text) {
			n := min(len(text), maxBytes)
			return map[string]string{"bytes": base64.StdEncoding.EncodeToString([]byte(text[:n]))},
				"BYTES", n < len(text)
		}
		return bounded(text, maxBytes), "STRING", len(text) > maxBytes
	default:
		text := cellText(value)
		return bounded(text, maxBytes), strings.ToUpper(value.GetType()), len(text) > maxBytes
	}
}

func (w *worker) query(p request) (response, error) {
	if w.session == nil || p.Query == "" || p.MaxRows < 1 || p.MaxRows > 100000 ||
		p.MaxCell < 1 || p.MaxCell > 1<<20 || p.MaxBytes < 128 || p.MaxBytes > maxResultBytes {
		return response{}, fmt.Errorf("invalid query options")
	}
	session := w.session
	if p.Space != "" {
		// Catalog browsing must not change the editor's graph space.
		profile := w.profile
		profile.Space = p.Space
		var err error
		session, err = connect(profile)
		if err != nil {
			return response{}, err
		}
		defer session.close()
	}
	result, err := session.execute(p.Query)
	if err != nil {
		return response{}, err
	}
	cols := result.GetColNames()
	if len(cols) > maxColumns {
		return response{}, fmt.Errorf("result column limit exceeded")
	}
	reply := response{Columns: make([]string, len(cols)), Types: make([]string, len(cols))}
	for i, name := range cols {
		reply.Columns[i] = bounded(name, 512)
	}
	used := 0
	for i := 0; i < min(p.MaxRows, result.GetRowSize()); i++ {
		record, err := result.GetRowValuesByIndex(i)
		if err != nil {
			return response{}, err
		}
		row := make([]any, 0, len(cols))
		rowSize := 64 + 48*len(cols)
		for j := range cols {
			value, err := record.GetValueByIndex(j)
			if err != nil {
				return response{}, err
			}
			data, kind, clipped := cell(value, min(p.MaxCell, p.MaxBytes))
			if reply.Types[j] == "" || kind == "NODE" || kind == "RELATIONSHIP" || kind == "PATH" {
				reply.Types[j] = kind
			}
			reply.CellTruncated = reply.CellTruncated || clipped
			encoded, err := json.Marshal(data)
			if err != nil {
				return response{}, err
			}
			rowSize += len(encoded)
			if used+rowSize > p.MaxBytes {
				break
			}
			row = append(row, data)
		}
		if len(row) != len(cols) || used+rowSize > p.MaxBytes {
			break
		}
		used += rowSize
		reply.Rows = append(reply.Rows, row)
	}
	reply.Truncated = len(reply.Rows) < result.GetRowSize()
	return reply, nil
}

func main() {
	if len(os.Args) > 1 && os.Args[1] == "--info" {
		_ = json.NewEncoder(os.Stdout).Encode(map[string]any{
			"worker":          "nebula",
			"protocolVersion": protocolVersion,
			"workerVersion":   workerVersion,
			"capabilities":    workerCapabilities,
		})
		return
	}
	debug.SetMemoryLimit(128 << 20)
	input := bufio.NewScanner(os.Stdin)
	input.Buffer(make([]byte, 4096), maxRequestBytes)
	var outMu sync.Mutex
	output := json.NewEncoder(os.Stdout)
	encodeReply := func(rep response) error {
		outMu.Lock()
		defer outMu.Unlock()
		return output.Encode(rep)
	}
	w := &worker{}
	var activeMu sync.Mutex
	var activeDone chan struct{}
	var activeCancel chan struct{}
	defer func() {
		activeMu.Lock()
		cancelCh := activeCancel
		doneCh := activeDone
		activeMu.Unlock()
		if cancelCh != nil {
			close(cancelCh)
		}
		if doneCh != nil {
			<-doneCh
		}
		w.close()
	}()
	for input.Scan() {
		var p request
		err := json.Unmarshal(input.Bytes(), &p)
		if err != nil {
			if encodeReply(response{Error: bounded(err.Error(), 2048)}) != nil {
				return
			}
			continue
		}
		if p.Operation == "cancel" {
			activeMu.Lock()
			if activeCancel != nil {
				select {
				case <-activeCancel:
				default:
					close(activeCancel)
				}
			}
			activeMu.Unlock()
			w.close()
			continue
		}
		if p.Operation == "open" {
			activeMu.Lock()
			doneCh := activeDone
			activeMu.Unlock()
			if doneCh != nil {
				<-doneCh
			}
			reply, openErr := w.open(p)
			if openErr != nil {
				message := openErr.Error()
				if p.Password != "" {
					message = strings.ReplaceAll(message, p.Password, "[redacted]")
				}
				reply = response{Error: bounded(message, 2048)}
			}
			reply.Disconnected = w.session != nil && !w.session.client.IsOpen()
			if encodeReply(reply) != nil || reply.Disconnected || openErr != nil {
				return
			}
			continue
		}
		if p.Operation == "query" {
			activeMu.Lock()
			busy := activeDone != nil
			activeMu.Unlock()
			if busy {
				if encodeReply(response{Error: "query already running"}) != nil {
					return
				}
				continue
			}
			doneCh := make(chan struct{})
			cancelCh := make(chan struct{})
			activeMu.Lock()
			activeDone = doneCh
			activeCancel = cancelCh
			activeMu.Unlock()
			go func(req request, done, cancelled chan struct{}) {
				reply, qErr := w.query(req)
				select {
				case <-cancelled:
					reply = response{Cancelled: true, Disconnected: true}
				default:
					if qErr != nil {
						reply = response{Error: bounded(qErr.Error(), 2048)}
					}
					reply.Disconnected = w.session != nil && !w.session.client.IsOpen()
				}
				activeMu.Lock()
				activeDone = nil
				activeCancel = nil
				activeMu.Unlock()
				_ = encodeReply(reply)
				close(done)
			}(p, doneCh, cancelCh)
			continue
		}
		if encodeReply(response{Error: "unknown worker operation"}) != nil {
			return
		}
	}
}
