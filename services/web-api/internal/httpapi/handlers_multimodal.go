package httpapi

import (
	"bufio"
	"bytes"
	"context"
	"crypto/tls"
	"encoding/json"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"strconv"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

const maxMultimodalBodyBytes = 1024 * 1024

// --------------- Pure-Go RESP2 Redis Client ---------------

func encodeRESPCommand(args ...string) []byte {
	var buf bytes.Buffer
	buf.WriteString(fmt.Sprintf("*%d\r\n", len(args)))
	for _, a := range args {
		buf.WriteString(fmt.Sprintf("$%d\r\n%s\r\n", len(a), a))
	}
	return buf.Bytes()
}

func readRESPValue(r *bufio.Reader, depth int) (any, error) {
	if depth > 6 {
		return nil, fmt.Errorf("RESP nesting limit exceeded")
	}
	line, err := r.ReadString('\n')
	if err != nil {
		return nil, err
	}
	line = strings.TrimRight(line, "\r\n")
	if len(line) == 0 {
		return nil, fmt.Errorf("empty RESP line")
	}
	prefix := line[0]
	rest := line[1:]
	switch prefix {
	case '+':
		return rest, nil
	case '-':
		return nil, fmt.Errorf("%s", rest)
	case ':':
		v, _ := strconv.ParseInt(rest, 10, 64)
		return v, nil
	case '$':
		n, err := strconv.Atoi(rest)
		if err != nil || n < 0 {
			return nil, nil
		}
		if n > maxMultimodalBodyBytes {
			return nil, fmt.Errorf("redis bulk value exceeds 1MB bound (%d bytes)", n)
		}
		buf := make([]byte, n+2)
		if _, err := io.ReadFull(r, buf); err != nil {
			return nil, err
		}
		return string(buf[:n]), nil
	case '*':
		n, err := strconv.Atoi(rest)
		if err != nil || n < 0 {
			return []any{}, nil
		}
		if n > 2000 {
			n = 2000
		}
		arr := make([]any, 0, n)
		for i := 0; i < n; i++ {
			item, err := readRESPValue(r, depth+1)
			if err != nil {
				return arr, err
			}
			arr = append(arr, item)
		}
		return arr, nil
	default:
		return line, nil
	}
}

func dialRedis(ctx context.Context, host string, port int, user, password string, dbIdx int, useTLS bool) (net.Conn, *bufio.Reader, error) {
	if port <= 0 {
		port = 6379
	}
	addr := net.JoinHostPort(host, strconv.Itoa(port))
	dialer := &net.Dialer{Timeout: 4 * time.Second}
	var conn net.Conn
	var err error
	if useTLS {
		conn, err = tls.DialWithDialer(dialer, "tcp", addr, &tls.Config{MinVersion: tls.VersionTLS12})
	} else {
		conn, err = dialer.DialContext(ctx, "tcp", addr)
	}
	if err != nil {
		return nil, nil, fmt.Errorf("连接 Redis %s 失败: %w", addr, err)
	}
	_ = conn.SetDeadline(time.Now().Add(5 * time.Second))
	rd := bufio.NewReader(conn)

	exec := func(args ...string) (any, error) {
		if _, err := conn.Write(encodeRESPCommand(args...)); err != nil {
			return nil, err
		}
		return readRESPValue(rd, 0)
	}

	if password != "" {
		if user != "" && strings.ToLower(user) != "default" {
			if _, err := exec("AUTH", user, password); err != nil {
				_ = conn.Close()
				return nil, nil, fmt.Errorf("Redis ACL AUTH 失败: %w", err)
			}
		} else {
			if _, err := exec("AUTH", password); err != nil {
				_ = conn.Close()
				return nil, nil, fmt.Errorf("Redis AUTH 失败: %w", err)
			}
		}
	}
	if dbIdx > 0 {
		if _, err := exec("SELECT", strconv.Itoa(dbIdx)); err != nil {
			_ = conn.Close()
			return nil, nil, fmt.Errorf("Redis SELECT %d 失败: %w", dbIdx, err)
		}
	}
	return conn, rd, nil
}

func redisExecSingle(ctx context.Context, host string, port int, user, password string, dbIdx int, useTLS bool, args ...string) (any, error) {
	conn, rd, err := dialRedis(ctx, host, port, user, password, dbIdx, useTLS)
	if err != nil {
		return nil, err
	}
	defer conn.Close()
	if _, err := conn.Write(encodeRESPCommand(args...)); err != nil {
		return nil, err
	}
	return readRESPValue(rd, 0)
}

func formatRESPValue(v any) string {
	switch val := v.(type) {
	case nil:
		return "(nil)"
	case string:
		return val
	case int64:
		return strconv.FormatInt(val, 10)
	case []any:
		b, _ := json.MarshalIndent(val, "", "  ")
		return string(b)
	default:
		return fmt.Sprintf("%v", val)
	}
}

func tokenizeShellArgs(line string) []string {
	var args []string
	var cur strings.Builder
	var quote byte
	for i := 0; i < len(line); i++ {
		ch := line[i]
		if quote != 0 {
			if ch == '\\' && i+1 < len(line) {
				i++
				cur.WriteByte(line[i])
			} else if ch == quote {
				quote = 0
			} else {
				cur.WriteByte(ch)
			}
			continue
		}
		if ch == '"' || ch == '\'' {
			quote = ch
		} else if ch == ' ' || ch == '\t' {
			if cur.Len() > 0 {
				args = append(args, cur.String())
				cur.Reset()
			}
		} else {
			cur.WriteByte(ch)
		}
	}
	if cur.Len() > 0 {
		args = append(args, cur.String())
	}
	return args
}

func (s *Server) handleRedisListKeys(w http.ResponseWriter, r *http.Request) {
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	var req struct {
		DB      int    `json:"db"`
		Pattern string `json:"pattern"`
		Limit   int    `json:"limit"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Pattern) == "" {
		req.Pattern = "*"
	}
	if req.Limit <= 0 || req.Limit > 150 {
		req.Limit = 100
	}

	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}

	conn, rd, err := dialRedis(r.Context(), prof.Host, prof.Port, prof.User, prof.Password, req.DB, prof.TLSEnabled)
	if err != nil {
		writeError(w, http.StatusBadGateway, "redis_connect_failed", err.Error())
		return
	}
	defer conn.Close()

	exec := func(args ...string) (any, error) {
		if _, err := conn.Write(encodeRESPCommand(args...)); err != nil {
			return nil, err
		}
		return readRESPValue(rd, 0)
	}

	scanRes, err := exec("SCAN", "0", "MATCH", req.Pattern, "COUNT", strconv.Itoa(req.Limit))
	if err != nil {
		writeError(w, http.StatusBadGateway, "redis_scan_failed", err.Error())
		return
	}
	type redisKeyRow struct {
		Key  string `json:"key"`
		Type string `json:"type"`
		TTL  int64  `json:"ttl"`
	}
	keysOut := make([]redisKeyRow, 0)
	if pair, ok := scanRes.([]any); ok && len(pair) >= 2 {
		if rawKeys, ok := pair[1].([]any); ok {
			for i, rk := range rawKeys {
				if i >= req.Limit {
					break
				}
				k := fmt.Sprintf("%v", rk)
				typVal, _ := exec("TYPE", k)
				ttlVal, _ := exec("TTL", k)
				ttlInt, _ := ttlVal.(int64)
				keysOut = append(keysOut, redisKeyRow{
					Key:  k,
					Type: fmt.Sprintf("%v", typVal),
					TTL:  ttlInt,
				})
			}
		}
	}

	writeJSON(w, http.StatusOK, map[string]any{
		"db":   req.DB,
		"keys": keysOut,
	})
}

func (s *Server) handleRedisGetKey(w http.ResponseWriter, r *http.Request) {
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	var req struct {
		DB  int    `json:"db"`
		Key string `json:"key"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if req.Key == "" {
		writeError(w, http.StatusBadRequest, "missing_key", "key 不能为空")
		return
	}

	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	conn, rd, err := dialRedis(r.Context(), prof.Host, prof.Port, prof.User, prof.Password, req.DB, prof.TLSEnabled)
	if err != nil {
		writeError(w, http.StatusBadGateway, "redis_connect_failed", err.Error())
		return
	}
	defer conn.Close()

	exec := func(args ...string) (any, error) {
		if _, err := conn.Write(encodeRESPCommand(args...)); err != nil {
			return nil, err
		}
		return readRESPValue(rd, 0)
	}

	typRaw, err := exec("TYPE", req.Key)
	if err != nil {
		writeError(w, http.StatusBadGateway, "redis_get_failed", err.Error())
		return
	}
	keyType := fmt.Sprintf("%v", typRaw)
	ttlRaw, _ := exec("TTL", req.Key)
	ttlInt, _ := ttlRaw.(int64)

	var val any
	switch keyType {
	case "string":
		val, err = exec("GET", req.Key)
	case "hash":
		rawArr, e := exec("HGETALL", req.Key)
		err = e
		if arr, ok := rawArr.([]any); ok {
			m := make(map[string]any, len(arr)/2)
			for i := 0; i+1 < len(arr); i += 2 {
				m[fmt.Sprintf("%v", arr[i])] = arr[i+1]
			}
			val = m
		}
	case "list":
		val, err = exec("LRANGE", req.Key, "0", "199")
	case "set":
		val, err = exec("SMEMBERS", req.Key)
	case "zset":
		rawArr, e := exec("ZRANGE", req.Key, "0", "199", "WITHSCORES")
		err = e
		if arr, ok := rawArr.([]any); ok {
			items := make([]map[string]any, 0, len(arr)/2)
			for i := 0; i+1 < len(arr); i += 2 {
				items = append(items, map[string]any{"member": arr[i], "score": arr[i+1]})
			}
			val = items
		}
	case "stream":
		val, err = exec("XRANGE", req.Key, "-", "+", "COUNT", "100")
	default:
		val = nil
	}
	if err != nil {
		writeError(w, http.StatusBadGateway, "redis_read_failed", err.Error())
		return
	}
	var memoryBytes int64
	if memRaw, memErr := exec("MEMORY", "USAGE", req.Key); memErr == nil {
		if memInt, ok := memRaw.(int64); ok && memInt > 0 {
			memoryBytes = memInt
		}
	}
	resp := map[string]any{
		"key":   req.Key,
		"type":  keyType,
		"ttl":   ttlInt,
		"value": val,
	}
	if memoryBytes > 0 {
		resp["memoryBytes"] = memoryBytes
	}
	writeJSON(w, http.StatusOK, resp)
}

func isRedisAlwaysBlockedCommand(tokens []string) bool {
	if len(tokens) == 0 {
		return false
	}
	verb := strings.ToUpper(strings.TrimSpace(tokens[0]))
	switch verb {
	case "FLUSHALL", "FLUSHDB", "SHUTDOWN", "DEBUG", "SLAVEOF", "REPLICAOF", "SAVE", "BGSAVE", "BGREWRITEAOF", "MODULE", "ACL":
		return true
	case "CONFIG":
		if len(tokens) >= 2 && strings.ToUpper(strings.TrimSpace(tokens[1])) == "GET" {
			return false
		}
		return true
	default:
		return false
	}
}

func isRedisReadOnlyCommand(tokens []string) bool {
	if len(tokens) == 0 {
		return false
	}
	verb := strings.ToUpper(strings.TrimSpace(tokens[0]))
	switch verb {
	case "PING", "ECHO", "INFO", "DBSIZE", "TIME", "TYPE", "TTL", "PTTL", "EXISTS",
		"GET", "MGET", "STRLEN", "GETRANGE", "SUBSTR",
		"HGET", "HMGET", "HGETALL", "HKEYS", "HVALS", "HLEN", "HEXISTS", "HSCAN",
		"LLEN", "LRANGE", "LINDEX",
		"SMEMBERS", "SCARD", "SISMEMBER", "SMISMEMBER", "SSCAN",
		"ZRANGE", "ZREVRANGE", "ZRANGEBYSCORE", "ZREVRANGEBYSCORE", "ZCARD", "ZSCORE", "ZRANK", "ZREVRANK", "ZCOUNT", "ZSCAN",
		"SCAN", "XRANGE", "XREVRANGE", "XLEN", "XINFO", "XPENDING",
		"MEMORY", "OBJECT", "ROLE", "LASTSAVE":
		return true
	case "CONFIG":
		return len(tokens) >= 2 && strings.ToUpper(strings.TrimSpace(tokens[1])) == "GET"
	case "CLIENT":
		if len(tokens) < 2 {
			return false
		}
		sub := strings.ToUpper(strings.TrimSpace(tokens[1]))
		return sub == "LIST" || sub == "GETNAME" || sub == "ID"
	case "CLUSTER":
		if len(tokens) < 2 {
			return false
		}
		sub := strings.ToUpper(strings.TrimSpace(tokens[1]))
		return sub == "INFO" || sub == "NODES" || sub == "SLOTS"
	case "SLOWLOG":
		if len(tokens) < 2 {
			return false
		}
		sub := strings.ToUpper(strings.TrimSpace(tokens[1]))
		return sub == "GET" || sub == "LEN"
	default:
		return false
	}
}

func (s *Server) handleRedisCommand(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	var req struct {
		DB      int    `json:"db"`
		Command string `json:"command"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	tokens := tokenizeShellArgs(strings.TrimSpace(req.Command))
	if len(tokens) == 0 {
		writeError(w, http.StatusBadRequest, "empty_command", "Redis 命令不能为空")
		return
	}
	verb := strings.ToUpper(tokens[0])
	if isRedisAlwaysBlockedCommand(tokens) {
		writeError(w, http.StatusForbidden, "redis_cmd_blocked", "安全护栏已拦截高危系统级 Redis 命令 ("+verb+")")
		return
	}
	isWrite := !isRedisReadOnlyCommand(tokens)
	if isWrite {
		envPol, _ := s.store.GetEnvPolicy(r.Context(), asset.EnvTier)
		if asset.EnvTier == "prod" || asset.ReadOnly || envPol.RequireTicket {
			writeError(w, http.StatusForbidden, "redis_ticket_required", "生产环境或只读 Redis 禁止直接写入/删除命令 ("+verb+")，请提交变更工单审批执行")
			return
		}
		canWriteScope, _ := s.rbac.CanWriteAssetScope(r.Context(), actor, asset, fmt.Sprintf("db%d", req.DB), "")
		if !canWriteScope {
			writeError(w, http.StatusForbidden, "grant_read_only", "当前授权范围仅允许只读访问，禁止直接执行写入命令")
			return
		}
		if !actor.HasCapability("query:write_direct") {
			writeError(w, http.StatusForbidden, "write_forbidden", "当前角色无权直接执行写入命令，请提交变更工单")
			return
		}
	}

	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	start := time.Now()
	reply, err := redisExecSingle(r.Context(), prof.Host, prof.Port, prof.User, prof.Password, req.DB, prof.TLSEnabled, tokens...)
	if err != nil {
		writeError(w, http.StatusBadGateway, "redis_command_failed", err.Error())
		return
	}
	elapsedMs := time.Since(start).Milliseconds()
	risk := "low"
	if isWrite {
		risk = "high"
	}
	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, asset.ID, asset.EnvTier, "redis", "redis_"+strings.ToLower(verb), risk, clientIP(r), map[string]any{
		"db":        req.DB,
		"verb":      verb,
		"isWrite":   isWrite,
		"command":   truncateStr(req.Command, 500),
		"elapsedMs": elapsedMs,
	})

	writeJSON(w, http.StatusOK, map[string]any{
		"command":   req.Command,
		"reply":     formatRESPValue(reply),
		"elapsedMs": elapsedMs,
	})
}

// --------------- ES / OpenSearch / Nacos / Consul HTTP Inspector ---------------

func httpGetBounded(ctx context.Context, targetURL, user, password string, method string, body []byte) (int, []byte, error) {
	if method == "" {
		method = http.MethodGet
	}
	var bodyReader io.Reader
	if len(body) > 0 {
		bodyReader = bytes.NewReader(body)
	}
	req, err := http.NewRequestWithContext(ctx, method, targetURL, bodyReader)
	if err != nil {
		return 0, nil, err
	}
	if len(body) > 0 {
		req.Header.Set("Content-Type", "application/json")
	}
	if user != "" || password != "" {
		req.SetBasicAuth(user, password)
	}
	client := &http.Client{
		Timeout: 5 * time.Second,
		Transport: &http.Transport{
			TLSClientConfig: &tls.Config{InsecureSkipVerify: true}, // common self-signed internal clusters
		},
	}
	resp, err := client.Do(req)
	if err != nil {
		return 0, nil, err
	}
	defer resp.Body.Close()
	raw, err := io.ReadAll(io.LimitReader(resp.Body, maxMultimodalBodyBytes))
	return resp.StatusCode, raw, err
}

func (s *Server) handleInfraInspect(w http.ResponseWriter, r *http.Request) {
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	var req struct {
		Action string `json:"action"` // overview | search | get
		Index  string `json:"index"`
		Query  string `json:"query"`
		DataID string `json:"dataId"`
		Group  string `json:"group"`
		Key    string `json:"key"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if req.Action == "" {
		req.Action = "overview"
	}

	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	scheme := "http"
	if prof.TLSEnabled {
		scheme = "https"
	}
	baseURL := fmt.Sprintf("%s://%s:%d", scheme, prof.Host, prof.Port)
	drv := strings.ToLower(asset.DriverKey)

	switch {
	case strings.Contains(drv, "elastic") || strings.Contains(drv, "opensearch"):
		if req.Action == "search" {
			idx := url.PathEscape(firstString(req.Index, "_all"))
			qBody := req.Query
			if strings.TrimSpace(qBody) == "" {
				qBody = `{"query":{"match_all":{}},"size":20}`
			}
			code, raw, err := httpGetBounded(r.Context(), baseURL+"/"+idx+"/_search", prof.User, prof.Password, http.MethodPost, []byte(qBody))
			if err != nil {
				writeError(w, http.StatusBadGateway, "infra_search_failed", err.Error())
				return
			}
			writeJSON(w, http.StatusOK, map[string]any{"kind": "elasticsearch", "status": code, "raw": string(raw)})
			return
		}
		_, healthRaw, err := httpGetBounded(r.Context(), baseURL+"/_cluster/health", prof.User, prof.Password, http.MethodGet, nil)
		if err != nil {
			writeError(w, http.StatusBadGateway, "infra_connect_failed", err.Error())
			return
		}
		_, indicesRaw, _ := httpGetBounded(r.Context(), baseURL+"/_cat/indices?format=json&bytes=mb", prof.User, prof.Password, http.MethodGet, nil)
		var healthObj any
		var indicesArr any
		_ = json.Unmarshal(healthRaw, &healthObj)
		_ = json.Unmarshal(indicesRaw, &indicesArr)
		if indicesArr == nil {
			indicesArr = []any{}
		}
		writeJSON(w, http.StatusOK, map[string]any{
			"kind":    "elasticsearch",
			"summary": healthObj,
			"items":   indicesArr,
		})

	case strings.Contains(drv, "nacos"):
		if req.Action == "get" && req.DataID != "" {
			grp := firstString(req.Group, "DEFAULT_GROUP")
			u := fmt.Sprintf("%s/nacos/v1/cs/configs?dataId=%s&group=%s", baseURL, url.QueryEscape(req.DataID), url.QueryEscape(grp))
			code, raw, err := httpGetBounded(r.Context(), u, prof.User, prof.Password, http.MethodGet, nil)
			if err != nil {
				writeError(w, http.StatusBadGateway, "nacos_get_failed", err.Error())
				return
			}
			writeJSON(w, http.StatusOK, map[string]any{"kind": "nacos", "status": code, "raw": string(raw)})
			return
		}
		_, cfgRaw, err := httpGetBounded(r.Context(), baseURL+"/nacos/v1/cs/configs?dataId=&group=&search=blur&pageNo=1&pageSize=50", prof.User, prof.Password, http.MethodGet, nil)
		if err != nil {
			writeError(w, http.StatusBadGateway, "nacos_connect_failed", err.Error())
			return
		}
		_, svcRaw, _ := httpGetBounded(r.Context(), baseURL+"/nacos/v1/ns/service/list?pageNo=1&pageSize=50", prof.User, prof.Password, http.MethodGet, nil)
		var cfgObj map[string]any
		var svcObj map[string]any
		_ = json.Unmarshal(cfgRaw, &cfgObj)
		_ = json.Unmarshal(svcRaw, &svcObj)
		items := any([]any{})
		if pageItems, ok := cfgObj["pageItems"]; ok {
			items = pageItems
		}
		services := any([]any{})
		if doms, ok := svcObj["doms"]; ok {
			services = doms
		}
		writeJSON(w, http.StatusOK, map[string]any{
			"kind":     "nacos",
			"items":    items,
			"services": services,
		})

	case strings.Contains(drv, "consul"):
		if req.Action == "get" && req.Key != "" {
			u := fmt.Sprintf("%s/v1/kv/%s?raw=true", baseURL, strings.TrimLeft(req.Key, "/"))
			code, raw, err := httpGetBounded(r.Context(), u, prof.User, prof.Password, http.MethodGet, nil)
			if err != nil {
				writeError(w, http.StatusBadGateway, "consul_get_failed", err.Error())
				return
			}
			writeJSON(w, http.StatusOK, map[string]any{"kind": "consul", "status": code, "raw": string(raw)})
			return
		}
		_, kvRaw, err := httpGetBounded(r.Context(), baseURL+"/v1/kv/?keys", prof.User, prof.Password, http.MethodGet, nil)
		if err != nil {
			writeError(w, http.StatusBadGateway, "consul_connect_failed", err.Error())
			return
		}
		_, svcRaw, _ := httpGetBounded(r.Context(), baseURL+"/v1/agent/services", prof.User, prof.Password, http.MethodGet, nil)
		var kvList []string
		var svcMap map[string]any
		_ = json.Unmarshal(kvRaw, &kvList)
		_ = json.Unmarshal(svcRaw, &svcMap)
		if kvList == nil {
			kvList = []string{}
		}
		writeJSON(w, http.StatusOK, map[string]any{
			"kind":     "consul",
			"items":    kvList,
			"services": svcMap,
		})

	default:
		writeJSON(w, http.StatusOK, map[string]any{
			"kind":    drv,
			"summary": map[string]any{"host": prof.Host, "port": prof.Port, "driver": asset.DriverKey},
			"items":   []any{},
			"message": "该连接类型为专用基础设施组件，当前可通过测试连通性及运维/HTTP 检视接入。",
		})
	}
}
