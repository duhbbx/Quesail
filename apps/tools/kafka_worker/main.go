package main

import (
	"bufio"
	"context"
	"crypto/tls"
	"crypto/x509"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"net"
	"os"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/twmb/franz-go/pkg/kadm"
	"github.com/twmb/franz-go/pkg/kgo"
	"github.com/twmb/franz-go/pkg/sasl/plain"
	"github.com/twmb/franz-go/pkg/sasl/scram"
)

const maxLineBytes = 16 << 20

type openConfig struct {
	broker           string
	user             string
	password         string
	sasl             string
	tls              bool
	verifyPeer       bool
	ca               string
	cert             string
	key              string
	connectTimeoutMs int
}

type request struct {
	Operation        string `json:"operation"`
	Host             string `json:"host"`
	Port             int    `json:"port"`
	User             string `json:"user"`
	Password         string `json:"password"`
	SASL             string `json:"sasl"`
	TLS              bool   `json:"tls"`
	VerifyPeer       bool   `json:"verifyPeer"`
	CA               string `json:"ca"`
	Cert             string `json:"cert"`
	Key              string `json:"key"`
	ConnectTimeoutMs int    `json:"connectTimeoutMs"`

	Topic             string            `json:"topic"`
	Group             string            `json:"group"`
	Partition         int32             `json:"partition"`
	Partitions        int32             `json:"partitions"`
	ReplicationFactor int16             `json:"replicationFactor"`
	Configs           map[string]string `json:"configs"`
	Offset            int64             `json:"offset"`
	Seconds           int               `json:"seconds"`
	Latest            bool              `json:"latest"`
	KeyB64            string            `json:"keyB64"`
	ValueB64          string            `json:"valueB64"`
	TimeoutMs         int               `json:"timeoutMs"`
	MaxRows           int               `json:"maxRows"`
	MaxCell           int               `json:"maxCell"`
	MaxBytes          int               `json:"maxBytes"`
}

var workerVersion = "dev"

const protocolVersion = 1

var workerCapabilities = []string{"command", "tls", "sasl", "soft_cancel"}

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

func baseClientOpts(cfg openConfig) ([]kgo.Opt, error) {
	opts := []kgo.Opt{
		kgo.SeedBrokers(cfg.broker),
		kgo.ClientID("Quesail"),
		kgo.DialTimeout(time.Duration(max(1000, cfg.connectTimeoutMs)) * time.Millisecond),
		kgo.FetchMaxBytes(8 * 1024 * 1024),
	}
	if cfg.user != "" {
		switch strings.ToUpper(cfg.sasl) {
		case "", "PLAIN":
			opts = append(opts, kgo.SASL(plain.Auth{User: cfg.user, Pass: cfg.password}.AsMechanism()))
		case "SCRAM-SHA-256":
			opts = append(opts, kgo.SASL(scram.Auth{User: cfg.user, Pass: cfg.password}.AsSha256Mechanism()))
		case "SCRAM-SHA-512":
			opts = append(opts, kgo.SASL(scram.Auth{User: cfg.user, Pass: cfg.password}.AsSha512Mechanism()))
		default:
			return nil, fmt.Errorf("Kafka 暂不支持此 SASL 机制：%s", cfg.sasl)
		}
	}
	if cfg.tls {
		tlsCfg := &tls.Config{
			MinVersion:         tls.VersionTLS12,
			InsecureSkipVerify: !cfg.verifyPeer,
		}
		if cfg.ca != "" {
			pool := x509.NewCertPool()
			if !pool.AppendCertsFromPEM([]byte(cfg.ca)) {
				return nil, fmt.Errorf("无法解析 Kafka CA 证书")
			}
			tlsCfg.RootCAs = pool
		}
		if cfg.cert != "" || cfg.key != "" {
			pair, err := tls.X509KeyPair([]byte(cfg.cert), []byte(cfg.key))
			if err != nil {
				return nil, fmt.Errorf("无法解析 Kafka 客户端证书或私钥：%v", err)
			}
			tlsCfg.Certificates = []tls.Certificate{pair}
		}
		opts = append(opts, kgo.DialTLSConfig(tlsCfg))
	}
	return opts, nil
}

func formatBrokerEndpoint(host string, port int32, nodeID int32) string {
	if host == "" {
		if nodeID >= 0 {
			return fmt.Sprintf("broker-%d", nodeID)
		}
		return ""
	}
	if port > 0 {
		return net.JoinHostPort(host, strconv.Itoa(int(port)))
	}
	return host
}

func handleCommand(cfg openConfig, req request) response {
	return handleCommandWithContext(context.Background(), cfg, req)
}

func handleCommandWithContext(baseCtx context.Context, cfg openConfig, req request) response {
	maxRows := req.MaxRows
	if maxRows <= 0 {
		maxRows = 1000
	}
	maxCell := req.MaxCell
	if maxCell <= 0 {
		maxCell = 65536
	}
	timeout := time.Duration(max(1000, req.TimeoutMs)) * time.Millisecond
	ctx, cancel := context.WithTimeout(baseCtx, timeout)
	defer cancel()

	opts, err := baseClientOpts(cfg)
	if err != nil {
		return response{Error: err.Error()}
	}

	switch req.Operation {
	case "status", "topics", "partitions":
		client, err := kgo.NewClient(opts...)
		if err != nil {
			return response{Error: err.Error()}
		}
		defer client.Close()
		adm := kadm.NewClient(client)
		meta, err := adm.Metadata(ctx)
		if err != nil {
			return response{Error: err.Error()}
		}
		if req.Operation == "status" {
			rows := make([][]any, 0, len(meta.Brokers))
			for _, b := range meta.Brokers {
				if len(rows) >= maxRows {
					return response{Columns: []string{"Broker", "主机", "端口"}, Rows: rows, Truncated: true}
				}
				rows = append(rows, []any{b.NodeID, b.Host, b.Port})
			}
			return response{Columns: []string{"Broker", "主机", "端口"}, Rows: rows}
		}
		if req.Operation == "topics" {
			topics := meta.Topics.Sorted()
			rows := make([][]any, 0, len(topics))
			for _, t := range topics {
				if t.Err != nil {
					continue
				}
				if len(rows) >= maxRows {
					return response{Columns: []string{"Topic", "Partition 数"}, Rows: rows, Truncated: true}
				}
				rows = append(rows, []any{t.Topic, len(t.Partitions)})
			}
			return response{Columns: []string{"Topic", "Partition 数"}, Rows: rows}
		}
		td, ok := meta.Topics[req.Topic]
		if !ok || td.Err != nil {
			return response{Error: "Kafka Topic 不存在或没有访问权限"}
		}
		parts := td.Partitions.Sorted()
		rows := make([][]any, 0, len(parts))
		for _, p := range parts {
			if len(rows) >= maxRows {
				return response{Columns: []string{"Partition", "Leader", "副本", "同步副本"}, Rows: rows, Truncated: true}
			}
			reps := make([]string, len(p.Replicas))
			for i, r := range p.Replicas {
				reps[i] = strconv.FormatInt(int64(r), 10)
			}
			isrs := make([]string, len(p.ISR))
			for i, r := range p.ISR {
				isrs[i] = strconv.FormatInt(int64(r), 10)
			}
			rows = append(rows, []any{p.Partition, p.Leader, strings.Join(reps, ","), strings.Join(isrs, ",")})
		}
		return response{Columns: []string{"Partition", "Leader", "副本", "同步副本"}, Rows: rows}

	case "groups":
		client, err := kgo.NewClient(opts...)
		if err != nil {
			return response{Error: err.Error()}
		}
		defer client.Close()
		adm := kadm.NewClient(client)
		listed, err := adm.ListGroups(ctx)
		if err != nil {
			return response{Error: err.Error()}
		}
		sorted := listed.Sorted()
		rows := make([][]any, 0, len(sorted))
		for _, g := range sorted {
			if len(rows) >= maxRows {
				return response{Columns: []string{"消费组", "状态"}, Rows: rows, Truncated: true}
			}
			rows = append(rows, []any{g.Group, g.State})
		}
		return response{Columns: []string{"消费组", "状态"}, Rows: rows}

	case "lag":
		client, err := kgo.NewClient(opts...)
		if err != nil {
			return response{Error: err.Error()}
		}
		defer client.Close()
		adm := kadm.NewClient(client)
		described, err := adm.Lag(ctx, req.Group)
		if err != nil {
			return response{Error: err.Error()}
		}
		gl, ok := described[req.Group]
		if !ok {
			return response{Error: "Kafka 未返回指定消费组"}
		}
		if gl.FetchErr != nil {
			return response{Error: gl.FetchErr.Error()}
		}
		meta, _ := adm.Metadata(ctx)
		brokerMap := map[int32]string{}
		leaderMap := map[string]int32{}
		for _, b := range meta.Brokers {
			brokerMap[b.NodeID] = formatBrokerEndpoint(b.Host, b.Port, b.NodeID)
		}
		for _, t := range meta.Topics {
			for _, p := range t.Partitions {
				leaderMap[fmt.Sprintf("%s:%d", t.Topic, p.Partition)] = p.Leader
			}
		}
		var rows [][]any
		for _, partLags := range gl.Lag {
			for _, l := range partLags {
				if len(rows) >= maxRows {
					return response{
						Columns:   []string{"Topic", "Partition", "Leader Broker", "已提交位点", "最新位点", "积压"},
						Rows:      rows,
						Truncated: true,
					}
				}
				leaderID := int32(-1)
				if lid, ok := leaderMap[fmt.Sprintf("%s:%d", l.Topic, l.Partition)]; ok {
					leaderID = lid
				}
				leaderEndpoint := ""
				if leaderID >= 0 {
					if ep, ok := brokerMap[leaderID]; ok {
						leaderEndpoint = ep
					} else {
						leaderEndpoint = formatBrokerEndpoint("", -1, leaderID)
					}
				}
				rows = append(rows, []any{
					l.Topic,
					l.Partition,
					leaderEndpoint,
					int64Cell(l.Commit.At),
					int64Cell(l.End.Offset),
					int64Cell(l.Lag),
				})
			}
		}
		return response{
			Columns: []string{"Topic", "Partition", "Leader Broker", "已提交位点", "最新位点", "积压"},
			Rows:    rows,
		}

	case "preview", "subscribe":
		subscribing := req.Operation == "subscribe"
		if subscribing {
			timeout = time.Duration(max(1, req.Seconds)) * time.Second
			ctx, cancel = context.WithTimeout(baseCtx, timeout)
			defer cancel()
		}
		adminClient, err := kgo.NewClient(opts...)
		if err != nil {
			return response{Error: err.Error()}
		}
		defer adminClient.Close()
		adm := kadm.NewClient(adminClient)

		startOffsets := map[int32]kgo.Offset{}
		endBounds := map[int32]int64{}

		if subscribing {
			meta, err := adm.Metadata(ctx, req.Topic)
			if err != nil {
				return response{Error: err.Error()}
			}
			td, ok := meta.Topics[req.Topic]
			if !ok || td.Err != nil {
				return response{Error: "Kafka Topic 不存在或没有访问权限。"}
			}
			if len(td.Partitions) > 256 {
				return response{Error: "订阅最多支持 256 个分区，请选择分区后按位点读取。"}
			}
			var ends kadm.ListedOffsets
			if req.Latest {
				ends, err = adm.ListEndOffsets(ctx, req.Topic)
			} else {
				ends, err = adm.ListStartOffsets(ctx, req.Topic)
			}
			if err != nil {
				return response{Error: err.Error()}
			}
			for _, lo := range ends[req.Topic] {
				startOffsets[lo.Partition] = kgo.NewOffset().At(lo.Offset)
			}
		} else {
			starts, err := adm.ListStartOffsets(ctx, req.Topic)
			if err != nil {
				return response{Error: err.Error()}
			}
			ends, err := adm.ListEndOffsets(ctx, req.Topic)
			if err != nil {
				return response{Error: err.Error()}
			}
			low := starts[req.Topic][req.Partition].Offset
			high := ends[req.Topic][req.Partition].Offset
			target := req.Offset
			if target < 0 {
				target = low
			}
			if target < low || target > high {
				return response{Error: "Kafka 位点超出当前分区保留范围。"}
			}
			if target == high {
				return response{Columns: []string{"Partition", "Offset", "时间戳（毫秒）", "键", "值"}}
			}
			startOffsets[req.Partition] = kgo.NewOffset().At(target)
			endBounds[req.Partition] = high
		}

		consumeOpts := append(opts, kgo.ConsumePartitions(map[string]map[int32]kgo.Offset{req.Topic: startOffsets}))
		consumer, err := kgo.NewClient(consumeOpts...)
		if err != nil {
			return response{Error: err.Error()}
		}
		defer consumer.Close()

		var filterKey []byte
		hasKeyFilter := req.KeyB64 != ""
		if hasKeyFilter {
			filterKey, _ = base64.StdEncoding.DecodeString(req.KeyB64)
		}

		var rows [][]any
		var truncated, cellTruncated bool
		for ctx.Err() == nil && len(rows) < maxRows {
			fetches := consumer.PollFetches(ctx)
			if fetches.IsClientClosed() {
				break
			}
			iter := fetches.RecordIter()
			donePreview := false
			for !iter.Done() {
				rec := iter.Next()
				if !subscribing {
					if high, ok := endBounds[rec.Partition]; ok && rec.Offset >= high {
						donePreview = true
						break
					}
				}
				matchesKey := !hasKeyFilter || string(rec.Key) == string(filterKey)
				if matchesKey {
					kCell, kt := bytesCell(rec.Key, maxCell)
					vCell, vt := bytesCell(rec.Value, maxCell)
					cellTruncated = cellTruncated || kt || vt
					var tsCell any
					if !rec.Timestamp.IsZero() {
						tsCell = int64Cell(rec.Timestamp.UnixMilli())
					}
					rows = append(rows, []any{
						rec.Partition,
						int64Cell(rec.Offset),
						tsCell,
						kCell,
						vCell,
					})
					if len(rows) >= maxRows {
						truncated = true
						donePreview = true
						break
					}
				}
				if !subscribing {
					if high, ok := endBounds[rec.Partition]; ok && rec.Offset+1 >= high {
						donePreview = true
					}
				}
			}
			if donePreview {
				break
			}
		}
		return response{
			Columns:       []string{"Partition", "Offset", "时间戳（毫秒）", "键", "值"},
			Rows:          rows,
			Truncated:     truncated,
			CellTruncated: cellTruncated,
		}

	case "publish":
		var keyBytes, valBytes []byte
		if req.KeyB64 != "" {
			keyBytes, _ = base64.StdEncoding.DecodeString(req.KeyB64)
		}
		if req.ValueB64 != "" {
			valBytes, _ = base64.StdEncoding.DecodeString(req.ValueB64)
		}
		prodOpts := append(opts, kgo.AllowAutoTopicCreation())
		if req.Partition >= 0 {
			prodOpts = append(prodOpts, kgo.RecordPartitioner(kgo.ManualPartitioner()))
		}
		producer, err := kgo.NewClient(prodOpts...)
		if err != nil {
			return response{Error: err.Error()}
		}
		defer producer.Close()
		rec := &kgo.Record{
			Topic:     req.Topic,
			Partition: req.Partition,
			Key:       keyBytes,
			Value:     valBytes,
		}
		res := producer.ProduceSync(ctx, rec)
		if err := res.FirstErr(); err != nil {
			return response{
				Error:            fmt.Sprintf("Kafka 投递结果未知，请核对后再尝试。%v", err),
				ExecutionUnknown: true,
			}
		}
		sentRec := res[0].Record
		one := int64(1)
		return response{
			Columns:      []string{"Topic", "Partition", "Offset"},
			Rows:         [][]any{{sentRec.Topic, sentRec.Partition, int64Cell(sentRec.Offset)}},
			AffectedRows: &one,
		}

	case "createTopic":
		client, err := kgo.NewClient(opts...)
		if err != nil {
			return response{Error: err.Error()}
		}
		defer client.Close()
		adm := kadm.NewClient(client)
		cfgs := make(map[string]*string, len(req.Configs))
		for k, v := range req.Configs {
			val := v
			cfgs[k] = &val
		}
		created, err := adm.CreateTopics(ctx, req.Partitions, req.ReplicationFactor, cfgs, req.Topic)
		if err != nil {
			return response{Error: err.Error()}
		}
		res, ok := created[req.Topic]
		if !ok {
			return response{Error: "Kafka 未返回创建结果"}
		}
		if res.Err != nil {
			return response{Error: res.Err.Error()}
		}
		one := int64(1)
		return response{
			Columns:      []string{"Topic", "Partition 数", "副本因子", "状态"},
			Rows:         [][]any{{req.Topic, req.Partitions, req.ReplicationFactor, "已创建"}},
			AffectedRows: &one,
		}

	default:
		return response{Error: "未知的 Kafka Worker 操作"}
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
			"worker":          "kafka",
			"protocolVersion": protocolVersion,
			"workerVersion":   workerVersion,
			"capabilities":    workerCapabilities,
		})
		return
	}
	scanner := bufio.NewScanner(os.Stdin)
	scanner.Buffer(make([]byte, 64*1024), maxLineBytes)
	var cfg openConfig
	opened := false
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
	defer waitActive(true)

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
			port := req.Port
			if port <= 0 {
				port = 9092
			}
			cfg = openConfig{
				broker:           net.JoinHostPort(req.Host, strconv.Itoa(port)),
				user:             req.User,
				password:         req.Password,
				sasl:             req.SASL,
				tls:              req.TLS,
				verifyPeer:       req.VerifyPeer,
				ca:               req.CA,
				cert:             req.Cert,
				key:              req.Key,
				connectTimeoutMs: req.ConnectTimeoutMs,
			}
			opts, err := baseClientOpts(cfg)
			if err != nil {
				writeResponse(response{Error: err.Error()})
				continue
			}
			client, err := kgo.NewClient(opts...)
			if err != nil {
				writeResponse(response{Error: err.Error()})
				continue
			}
			ctx, cancel := context.WithTimeout(context.Background(), time.Duration(max(2000, cfg.connectTimeoutMs))*time.Millisecond)
			_, metaErr := kadm.NewClient(client).Metadata(ctx)
			cancel()
			client.Close()
			if metaErr != nil {
				writeResponse(response{Error: metaErr.Error()})
				continue
			}
			opened = true
			writeResponse(response{
				ProtocolVersion: protocolVersion,
				WorkerVersion:   workerVersion,
				Capabilities:    workerCapabilities,
			})
		} else {
			if !opened {
				writeResponse(response{Error: "Kafka 会话尚未建立"})
				continue
			}
			if activeDone != nil {
				writeResponse(response{Error: "Kafka 正在执行上一条命令"})
				continue
			}
			// Keep sorted order deterministic when needed.
			_ = sort.StringsAreSorted
			ctx, cancel := context.WithCancel(context.Background())
			done := make(chan struct{})
			activeCancel = cancel
			activeDone = done
			curCfg := cfg
			go func(r request) {
				defer close(done)
				defer cancel()
				res := handleCommandWithContext(ctx, curCfg, r)
				if ctx.Err() == context.Canceled && res.Error != "" && !res.ExecutionUnknown {
					res = response{Cancelled: true}
				}
				writeResponse(res)
			}(req)
		}
	}
}
