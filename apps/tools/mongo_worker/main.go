package main

import (
	"bufio"
	"context"
	"crypto/tls"
	"crypto/x509"
	"encoding/json"
	"fmt"
	"net"
	"os"
	"strconv"
	"strings"
	"sync"
	"time"
	"unicode/utf8"

	"go.mongodb.org/mongo-driver/v2/bson"
	"go.mongodb.org/mongo-driver/v2/mongo"
	"go.mongodb.org/mongo-driver/v2/mongo/options"
	"go.mongodb.org/mongo-driver/v2/mongo/readpref"
)

const maxLineBytes = 16 << 20

type request struct {
	Operation        string `json:"operation"`
	Host             string `json:"host"`
	Port             int    `json:"port"`
	URI              string `json:"uri"`
	ReplicaSet       string `json:"replicaSet"`
	ReadPreference   string `json:"readPreference"`
	User             string `json:"user"`
	Password         string `json:"password"`
	AuthSource       string `json:"authSource"`
	Database         string `json:"database"`
	TLS              bool   `json:"tls"`
	CA               string `json:"ca"`
	VerifyPeer       bool   `json:"verifyPeer"`
	DocumentDB       bool   `json:"documentDb"`
	ConnectTimeoutMs int    `json:"connectTimeoutMs"`
	SocketTimeoutMs  int    `json:"socketTimeoutMs"`

	Command  string `json:"command"`
	Name     string `json:"name"`
	MaxRows  int    `json:"maxRows"`
	MaxCell  int    `json:"maxCell"`
	MaxBytes int    `json:"maxBytes"`
}

var workerVersion = "dev"

const protocolVersion = 1

var workerCapabilities = []string{"command", "tls", "soft_cancel"}

type response struct {
	Error           string     `json:"error,omitempty"`
	Cancelled       bool       `json:"cancelled,omitempty"`
	Version         string     `json:"version,omitempty"`
	ProtocolVersion int        `json:"protocolVersion,omitempty"`
	WorkerVersion   string     `json:"workerVersion,omitempty"`
	Capabilities    []string   `json:"capabilities,omitempty"`
	Rows            [][]string `json:"rows,omitempty"`
	AffectedRows    *int64     `json:"affectedRows,omitempty"`
	Truncated       bool       `json:"truncated,omitempty"`
	CellTruncated   bool       `json:"cellTruncated,omitempty"`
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

func formatBsonExtJSON(raw bson.Raw, maxCell int) (string, bool, error) {
	textBytes, err := bson.MarshalExtJSON(raw, false, false)
	if err != nil {
		return "", false, err
	}
	clipped, trunc := boundedUTF8(string(textBytes), maxCell)
	return clipped, trunc, nil
}

func extractWriteError(raw bson.Raw) string {
	if arr, err := raw.LookupErr("writeErrors"); err == nil && arr.Type == bson.TypeArray {
		vals, _ := arr.Array().Values()
		if len(vals) > 0 && vals[0].Type == bson.TypeEmbeddedDocument {
			if msg, err := vals[0].Document().LookupErr("errmsg"); err == nil {
				if s, ok := msg.StringValueOK(); ok {
					out, _ := boundedUTF8(s, 2048)
					return out
				}
			}
		}
	}
	if wce, err := raw.LookupErr("writeConcernError"); err == nil && wce.Type == bson.TypeEmbeddedDocument {
		if msg, err := wce.Document().LookupErr("errmsg"); err == nil {
			if s, ok := msg.StringValueOK(); ok {
				out, _ := boundedUTF8(s, 2048)
				return out
			}
		}
	}
	return ""
}

func parseReadPreference(raw string) (*readpref.ReadPref, error) {
	switch strings.ToLower(strings.TrimSpace(raw)) {
	case "":
		return nil, nil
	case "primary":
		return readpref.Primary(), nil
	case "primarypreferred":
		return readpref.PrimaryPreferred(), nil
	case "secondary":
		return readpref.Secondary(), nil
	case "secondarypreferred":
		return readpref.SecondaryPreferred(), nil
	case "nearest":
		return readpref.Nearest(), nil
	default:
		return nil, fmt.Errorf("不支持的 MongoDB readPreference: %s", raw)
	}
}

func buildMongoClientOptions(req request) (*options.ClientOptions, error) {
	connectTimeout := time.Duration(max(1000, req.ConnectTimeoutMs)) * time.Millisecond
	socketTimeout := time.Duration(max(1000, req.SocketTimeoutMs)) * time.Millisecond

	var opts *options.ClientOptions
	if uri := strings.TrimSpace(req.URI); uri != "" {
		opts = options.Client().ApplyURI(uri)
		if err := opts.Validate(); err != nil {
			return nil, fmt.Errorf("MongoDB 连接 URI 无效: %w", err)
		}
	} else {
		port := req.Port
		if port <= 0 {
			port = 27017
		}
		addr := net.JoinHostPort(req.Host, strconv.Itoa(port))
		opts = options.Client().SetHosts([]string{addr})
	}

	if rs := strings.TrimSpace(req.ReplicaSet); rs != "" {
		opts.SetReplicaSet(rs)
	}
	if rp, err := parseReadPreference(req.ReadPreference); err != nil {
		return nil, err
	} else if rp != nil {
		opts.SetReadPreference(rp)
	}

	opts.SetAppName("Quesail").
		SetConnectTimeout(connectTimeout).
		SetServerSelectionTimeout(connectTimeout).
		SetTimeout(socketTimeout)

	if req.DocumentDB {
		opts.SetRetryWrites(false)
	}
	if req.User != "" {
		authSrc := req.AuthSource
		if authSrc == "" {
			authSrc = "admin"
		}
		opts.SetAuth(options.Credential{
			AuthSource: authSrc,
			Username:   req.User,
			Password:   req.Password,
		})
	}
	if req.TLS {
		tlsCfg := &tls.Config{
			MinVersion:         tls.VersionTLS12,
			InsecureSkipVerify: !req.VerifyPeer,
		}
		if req.CA != "" {
			pool := x509.NewCertPool()
			if !pool.AppendCertsFromPEM([]byte(req.CA)) {
				return nil, fmt.Errorf("无法解析 MongoDB CA 证书")
			}
			tlsCfg.RootCAs = pool
		}
		opts.SetTLSConfig(tlsCfg)
	}
	return opts, nil
}

func handleOpen(req request) (*mongo.Client, response) {
	connectTimeout := time.Duration(max(1000, req.ConnectTimeoutMs)) * time.Millisecond
	opts, err := buildMongoClientOptions(req)
	if err != nil {
		return nil, response{Error: err.Error()}
	}

	client, err := mongo.Connect(opts)
	if err != nil {
		return nil, response{Error: err.Error()}
	}
	ctx, cancel := context.WithTimeout(context.Background(), connectTimeout)
	defer cancel()

	var pingRes bson.M
	if err := client.Database("admin").RunCommand(ctx, bson.D{{Key: "ping", Value: 1}}).Decode(&pingRes); err != nil {
		_ = client.Disconnect(context.Background())
		return nil, response{Error: err.Error()}
	}
	var buildInfo bson.M
	version := "MongoDB"
	if err := client.Database("admin").RunCommand(ctx, bson.D{{Key: "buildInfo", Value: 1}}).Decode(&buildInfo); err == nil {
		if v, ok := buildInfo["version"].(string); ok && v != "" {
			version = v
		}
	}
	return client, response{
		Version:         version,
		ProtocolVersion: protocolVersion,
		WorkerVersion:   workerVersion,
		Capabilities:    workerCapabilities,
	}
}

func ensureCommandFirst(cmdDoc bson.D, commandName string) bson.D {
	if commandName == "" || len(cmdDoc) == 0 || cmdDoc[0].Key == commandName {
		return cmdDoc
	}
	idx := -1
	for i, elem := range cmdDoc {
		if elem.Key == commandName {
			idx = i
			break
		}
	}
	if idx < 0 {
		return cmdDoc
	}
	reordered := make(bson.D, 0, len(cmdDoc))
	reordered = append(reordered, cmdDoc[idx])
	for i, elem := range cmdDoc {
		if i != idx {
			reordered = append(reordered, elem)
		}
	}
	return reordered
}

func handleCommand(client *mongo.Client, req request) response {
	return handleCommandWithContext(context.Background(), client, req)
}

func handleCommandWithContext(baseCtx context.Context, client *mongo.Client, req request) response {
	var cmdDoc bson.D
	if err := bson.UnmarshalExtJSON([]byte(req.Command), false, &cmdDoc); err != nil {
		return response{Error: fmt.Sprintf("命令 JSON 无效: %v", err)}
	}
	cmdDoc = ensureCommandFirst(cmdDoc, req.Name)
	dbName := req.Database
	if dbName == "" {
		dbName = "admin"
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
	timeout := time.Duration(max(3000, req.SocketTimeoutMs)) * time.Millisecond
	ctx, cancel := context.WithTimeout(baseCtx, timeout)
	defer cancel()

	db := client.Database(dbName)
	rawReply, err := db.RunCommand(ctx, cmdDoc).Raw()
	if err != nil {
		if baseCtx.Err() == context.Canceled {
			return response{Cancelled: true}
		}
		return response{Error: err.Error()}
	}

	var out response
	cached := 0
	appendDoc := func(doc bson.Raw) bool {
		if len(out.Rows) >= maxRows {
			out.Truncated = true
			return false
		}
		text, ct, err := formatBsonExtJSON(doc, maxCell)
		if err != nil {
			out.Error = err.Error()
			return false
		}
		out.CellTruncated = out.CellTruncated || ct
		rowBytes := 112 + len(text)*2
		if cached+rowBytes > maxBytes {
			out.Truncated = true
			return false
		}
		cached += rowBytes
		out.Rows = append(out.Rows, []string{text})
		return true
	}

	if curVal, err := rawReply.LookupErr("cursor"); err == nil && curVal.Type == bson.TypeEmbeddedDocument {
		curDoc := curVal.Document()
		ns := curDoc.Lookup("ns").StringValue()
		coll := ""
		if idx := strings.IndexByte(ns, '.'); idx >= 0 && idx+1 < len(ns) {
			coll = ns[idx+1:]
		}
		batchVal := curDoc.Lookup("firstBatch")
		if batchVal.Type == bson.TypeArray {
			vals, _ := batchVal.Array().Values()
			for _, elem := range vals {
				if elem.Type == bson.TypeEmbeddedDocument {
					if !appendDoc(elem.Document()) {
						break
					}
				}
			}
		}
		var cursorID int64
		if idVal, err := curDoc.LookupErr("id"); err == nil {
			cursorID, _ = idVal.AsInt64OK()
		}
		for cursorID != 0 && !out.Truncated && coll != "" {
			nextReply, err := db.RunCommand(ctx, bson.D{
				{Key: "getMore", Value: cursorID},
				{Key: "collection", Value: coll},
			}).Raw()
			if err != nil {
				out.Error = err.Error()
				break
			}
			nc, err := nextReply.LookupErr("cursor")
			if err != nil || nc.Type != bson.TypeEmbeddedDocument {
				break
			}
			ncDoc := nc.Document()
			nb := ncDoc.Lookup("nextBatch")
			if nb.Type == bson.TypeArray {
				vals, _ := nb.Array().Values()
				for _, elem := range vals {
					if elem.Type == bson.TypeEmbeddedDocument {
						if !appendDoc(elem.Document()) {
							break
						}
					}
				}
			}
			cursorID = 0
			if idVal, err := ncDoc.LookupErr("id"); err == nil {
				cursorID, _ = idVal.AsInt64OK()
			}
		}
		if cursorID != 0 && coll != "" {
			_, _ = db.RunCommand(ctx, bson.D{
				{Key: "killCursors", Value: coll},
				{Key: "cursors", Value: bson.A{cursorID}},
			}).Raw()
		}
		return out
	}

	if req.Name == "listDatabases" {
		if dbsVal, err := rawReply.LookupErr("databases"); err == nil && dbsVal.Type == bson.TypeArray {
			vals, _ := dbsVal.Array().Values()
			for _, elem := range vals {
				if elem.Type == bson.TypeEmbeddedDocument {
					if !appendDoc(elem.Document()) {
						break
					}
				}
			}
			return out
		}
	}

	appendDoc(rawReply)
	if req.Name == "insert" || req.Name == "update" || req.Name == "delete" {
		field := "n"
		if req.Name == "update" {
			field = "nModified"
		}
		if v, err := rawReply.LookupErr(field); err == nil {
			if n, ok := v.AsInt64OK(); ok {
				out.AffectedRows = &n
			}
		}
	}
	out.Error = extractWriteError(rawReply)
	return out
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
			"worker":          "mongo",
			"protocolVersion": protocolVersion,
			"workerVersion":   workerVersion,
			"capabilities":    workerCapabilities,
		})
		return
	}
	scanner := bufio.NewScanner(os.Stdin)
	scanner.Buffer(make([]byte, 64*1024), maxLineBytes)
	var client *mongo.Client
	var socketTimeoutMs int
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
		if client != nil {
			_ = client.Disconnect(context.Background())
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
			if client != nil {
				_ = client.Disconnect(context.Background())
				client = nil
			}
			socketTimeoutMs = req.SocketTimeoutMs
			c, res := handleOpen(req)
			client = c
			writeResponse(res)
		case "command":
			if client == nil {
				writeResponse(response{Error: "MongoDB 会话尚未建立"})
				continue
			}
			if activeDone != nil {
				writeResponse(response{Error: "MongoDB 正在执行上一条命令"})
				continue
			}
			req.SocketTimeoutMs = socketTimeoutMs
			ctx, cancel := context.WithCancel(context.Background())
			done := make(chan struct{})
			activeCancel = cancel
			activeDone = done
			curClient := client
			go func(r request) {
				defer close(done)
				defer cancel()
				res := handleCommandWithContext(ctx, curClient, r)
				if ctx.Err() == context.Canceled && res.Error != "" {
					res = response{Cancelled: true}
				}
				writeResponse(res)
			}(req)
		default:
			writeResponse(response{Error: "未知的 MongoDB Worker 操作"})
		}
	}
}
