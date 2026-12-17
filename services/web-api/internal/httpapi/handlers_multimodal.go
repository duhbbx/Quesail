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

	"github.com/quesail/quesail/services/web-api/internal/db"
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

// --------------- ES / OpenSearch / Nacos / Consul / TimeSeries HTTP Inspector ---------------

func httpRequestBounded(ctx context.Context, targetURL, user, password, method, contentType string, extraHeaders map[string]string, body []byte) (int, []byte, error) {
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
		if contentType == "" {
			contentType = "application/json"
		}
		req.Header.Set("Content-Type", contentType)
	}
	for k, v := range extraHeaders {
		if k != "" && v != "" {
			req.Header.Set(k, v)
		}
	}
	if (user != "" || password != "") && req.Header.Get("Authorization") == "" {
		req.SetBasicAuth(user, password)
	}
	client := &http.Client{
		Timeout: 6 * time.Second,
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

func httpGetBounded(ctx context.Context, targetURL, user, password string, method string, body []byte) (int, []byte, error) {
	return httpRequestBounded(ctx, targetURL, user, password, method, "application/json", nil, body)
}

func (s *Server) checkMultimodalWriteGuard(w http.ResponseWriter, r *http.Request, actor *rbac.Principal, asset db.Asset, scopeDB, opDesc string) bool {
	envPol, _ := s.store.GetEnvPolicy(r.Context(), asset.EnvTier)
	if asset.EnvTier == "prod" || asset.ReadOnly || envPol.RequireTicket {
		writeError(w, http.StatusForbidden, "multimodal_ticket_required", "生产环境或只读资产禁止直接执行"+opDesc+"，请提交变更工单审批执行")
		return false
	}
	if actor == nil {
		writeError(w, http.StatusUnauthorized, "unauthorized", "未登录或会话已过期")
		return false
	}
	canWriteScope, _ := s.rbac.CanWriteAssetScope(r.Context(), actor, asset, scopeDB, "")
	if !canWriteScope {
		writeError(w, http.StatusForbidden, "grant_read_only", "当前授权范围仅允许只读访问，禁止直接执行写入操作")
		return false
	}
	if !actor.HasCapability("query:write_direct") {
		writeError(w, http.StatusForbidden, "write_forbidden", "当前角色无权直接执行写入操作，请提交变更工单")
		return false
	}
	return true
}

func validateInfraRestPath(rawPath string) (string, error) {
	p := strings.TrimSpace(rawPath)
	if p == "" || !strings.HasPrefix(p, "/") {
		return "", fmt.Errorf("REST 路径必须以 / 开头")
	}
	if strings.Contains(p, "://") || strings.ContainsAny(p, "\r\n") || strings.Contains(p, "..") {
		return "", fmt.Errorf("检测到非法 REST 路径")
	}
	return p, nil
}

func nacosLoginToken(ctx context.Context, baseURL, user, password string) string {
	if strings.TrimSpace(user) == "" || strings.TrimSpace(password) == "" {
		return ""
	}
	form := url.Values{}
	form.Set("username", user)
	form.Set("password", password)
	code, raw, err := httpRequestBounded(ctx, baseURL+"/nacos/v1/auth/login", "", "", http.MethodPost, "application/x-www-form-urlencoded", nil, []byte(form.Encode()))
	if err != nil || code >= 400 {
		return ""
	}
	var parsed struct {
		AccessToken string `json:"accessToken"`
	}
	if json.Unmarshal(raw, &parsed) == nil {
		return strings.TrimSpace(parsed.AccessToken)
	}
	return ""
}

func appendQueryParam(rawURL, key, val string) string {
	if val == "" {
		return rawURL
	}
	sep := "?"
	if strings.Contains(rawURL, "?") {
		sep = "&"
	}
	return rawURL + sep + url.QueryEscape(key) + "=" + url.QueryEscape(val)
}

func (s *Server) handleInfraInspect(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	var req struct {
		Action     string `json:"action"` // overview | search | get | mapping | doc_get | doc_upsert | doc_delete | index_create | index_delete | rest | history | publish | put | delete | query | query_range
		Index      string `json:"index"`
		DocID      string `json:"docId"`
		Method     string `json:"method"`
		Path       string `json:"path"`
		Body       string `json:"body"`
		Query      string `json:"query"`
		Namespace  string `json:"namespace"`
		DataID     string `json:"dataId"`
		Group      string `json:"group"`
		Content    string `json:"content"`
		ConfigType string `json:"configType"`
		Key        string `json:"key"`
		Value      string `json:"value"`
		Start      string `json:"start"`
		End        string `json:"end"`
		Step       string `json:"step"`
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
		switch req.Action {
		case "search":
			idx := url.PathEscape(firstString(req.Index, "_all"))
			qBody := firstString(req.Query, req.Body)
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

		case "mapping":
			idx := url.PathEscape(firstString(req.Index, "_all"))
			_, mapRaw, err := httpGetBounded(r.Context(), baseURL+"/"+idx+"/_mapping", prof.User, prof.Password, http.MethodGet, nil)
			if err != nil {
				writeError(w, http.StatusBadGateway, "infra_mapping_failed", err.Error())
				return
			}
			_, setRaw, _ := httpGetBounded(r.Context(), baseURL+"/"+idx+"/_settings", prof.User, prof.Password, http.MethodGet, nil)
			var mapObj, setObj any
			_ = json.Unmarshal(mapRaw, &mapObj)
			_ = json.Unmarshal(setRaw, &setObj)
			writeJSON(w, http.StatusOK, map[string]any{
				"kind":     "elasticsearch",
				"mapping":  mapObj,
				"settings": setObj,
				"raw":      string(mapRaw),
			})
			return

		case "doc_get":
			if strings.TrimSpace(req.Index) == "" || strings.TrimSpace(req.DocID) == "" {
				writeError(w, http.StatusBadRequest, "missing_fields", "索引名与文档 ID 不能为空")
				return
			}
			target := baseURL + "/" + url.PathEscape(req.Index) + "/_doc/" + url.PathEscape(req.DocID)
			code, raw, err := httpGetBounded(r.Context(), target, prof.User, prof.Password, http.MethodGet, nil)
			if err != nil {
				writeError(w, http.StatusBadGateway, "infra_doc_get_failed", err.Error())
				return
			}
			writeJSON(w, http.StatusOK, map[string]any{"kind": "elasticsearch", "status": code, "raw": string(raw)})
			return

		case "doc_upsert":
			if strings.TrimSpace(req.Index) == "" {
				writeError(w, http.StatusBadRequest, "missing_index", "索引名不能为空")
				return
			}
			if !s.checkMultimodalWriteGuard(w, r, actor, asset, req.Index, "写入或更新 ES 文档") {
				return
			}
			method := http.MethodPost
			target := baseURL + "/" + url.PathEscape(req.Index) + "/_doc"
			if strings.TrimSpace(req.DocID) != "" {
				method = http.MethodPut
				target += "/" + url.PathEscape(req.DocID)
			}
			start := time.Now()
			code, raw, err := httpGetBounded(r.Context(), target, prof.User, prof.Password, method, []byte(firstString(req.Body, "{}")))
			if err != nil {
				writeError(w, http.StatusBadGateway, "infra_doc_upsert_failed", err.Error())
				return
			}
			_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, asset.ID, asset.EnvTier, "elasticsearch", "es_doc_upsert", riskForSQL(true, asset.EnvTier), clientIP(r), map[string]any{
				"index":     req.Index,
				"docId":     req.DocID,
				"status":    code,
				"elapsedMs": time.Since(start).Milliseconds(),
			})
			writeJSON(w, http.StatusOK, map[string]any{"kind": "elasticsearch", "status": code, "raw": string(raw)})
			return

		case "doc_delete":
			if strings.TrimSpace(req.Index) == "" || strings.TrimSpace(req.DocID) == "" {
				writeError(w, http.StatusBadRequest, "missing_fields", "索引名与文档 ID 不能为空")
				return
			}
			if !s.checkMultimodalWriteGuard(w, r, actor, asset, req.Index, "删除 ES 文档") {
				return
			}
			start := time.Now()
			target := baseURL + "/" + url.PathEscape(req.Index) + "/_doc/" + url.PathEscape(req.DocID)
			code, raw, err := httpGetBounded(r.Context(), target, prof.User, prof.Password, http.MethodDelete, nil)
			if err != nil {
				writeError(w, http.StatusBadGateway, "infra_doc_delete_failed", err.Error())
				return
			}
			_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, asset.ID, asset.EnvTier, "elasticsearch", "es_doc_delete", riskForSQL(true, asset.EnvTier), clientIP(r), map[string]any{
				"index":     req.Index,
				"docId":     req.DocID,
				"status":    code,
				"elapsedMs": time.Since(start).Milliseconds(),
			})
			writeJSON(w, http.StatusOK, map[string]any{"kind": "elasticsearch", "status": code, "raw": string(raw)})
			return

		case "index_create":
			if strings.TrimSpace(req.Index) == "" {
				writeError(w, http.StatusBadRequest, "missing_index", "索引名不能为空")
				return
			}
			if !s.checkMultimodalWriteGuard(w, r, actor, asset, req.Index, "创建 ES 索引") {
				return
			}
			start := time.Now()
			var bodyBytes []byte
			if strings.TrimSpace(req.Body) != "" {
				bodyBytes = []byte(req.Body)
			}
			code, raw, err := httpGetBounded(r.Context(), baseURL+"/"+url.PathEscape(req.Index), prof.User, prof.Password, http.MethodPut, bodyBytes)
			if err != nil {
				writeError(w, http.StatusBadGateway, "infra_index_create_failed", err.Error())
				return
			}
			_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, asset.ID, asset.EnvTier, "elasticsearch", "es_index_create", riskForSQL(true, asset.EnvTier), clientIP(r), map[string]any{
				"index":     req.Index,
				"status":    code,
				"elapsedMs": time.Since(start).Milliseconds(),
			})
			writeJSON(w, http.StatusOK, map[string]any{"kind": "elasticsearch", "status": code, "raw": string(raw)})
			return

		case "index_delete":
			if strings.TrimSpace(req.Index) == "" {
				writeError(w, http.StatusBadRequest, "missing_index", "索引名不能为空")
				return
			}
			if !s.checkMultimodalWriteGuard(w, r, actor, asset, req.Index, "删除 ES 索引") {
				return
			}
			start := time.Now()
			code, raw, err := httpGetBounded(r.Context(), baseURL+"/"+url.PathEscape(req.Index), prof.User, prof.Password, http.MethodDelete, nil)
			if err != nil {
				writeError(w, http.StatusBadGateway, "infra_index_delete_failed", err.Error())
				return
			}
			_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, asset.ID, asset.EnvTier, "elasticsearch", "es_index_delete", riskForSQL(true, asset.EnvTier), clientIP(r), map[string]any{
				"index":     req.Index,
				"status":    code,
				"elapsedMs": time.Since(start).Milliseconds(),
			})
			writeJSON(w, http.StatusOK, map[string]any{"kind": "elasticsearch", "status": code, "raw": string(raw)})
			return

		case "rest":
			cleanPath, pathErr := validateInfraRestPath(req.Path)
			if pathErr != nil {
				writeError(w, http.StatusBadRequest, "invalid_rest_path", pathErr.Error())
				return
			}
			method := strings.ToUpper(firstString(strings.TrimSpace(req.Method), http.MethodGet))
			switch method {
			case http.MethodGet, http.MethodHead, http.MethodPost, http.MethodPut, http.MethodDelete:
			default:
				writeError(w, http.StatusBadRequest, "invalid_http_method", "不支持的 HTTP 方法: "+method)
				return
			}
			isWrite := !isSearchRestReadOnly(method, cleanPath)
			if isWrite {
				if !s.checkMultimodalWriteGuard(w, r, actor, asset, req.Index, "执行非只读 ES REST 请求 ("+method+" "+cleanPath+")") {
					return
				}
			}
			start := time.Now()
			var bodyBytes []byte
			if strings.TrimSpace(req.Body) != "" {
				bodyBytes = []byte(req.Body)
			}
			code, raw, err := httpGetBounded(r.Context(), baseURL+cleanPath, prof.User, prof.Password, method, bodyBytes)
			if err != nil {
				writeError(w, http.StatusBadGateway, "infra_rest_failed", err.Error())
				return
			}
			_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, asset.ID, asset.EnvTier, "elasticsearch", "es_rest", riskForSQL(isWrite, asset.EnvTier), clientIP(r), map[string]any{
				"method":    method,
				"path":      cleanPath,
				"isWrite":   isWrite,
				"status":    code,
				"elapsedMs": time.Since(start).Milliseconds(),
			})
			writeJSON(w, http.StatusOK, map[string]any{"kind": "elasticsearch", "status": code, "raw": string(raw)})
			return
		}

		_, healthRaw, err := httpGetBounded(r.Context(), baseURL+"/_cluster/health", prof.User, prof.Password, http.MethodGet, nil)
		if err != nil {
			writeError(w, http.StatusBadGateway, "infra_connect_failed", err.Error())
			return
		}
		_, indicesRaw, _ := httpGetBounded(r.Context(), baseURL+"/_cat/indices?format=json&bytes=mb", prof.User, prof.Password, http.MethodGet, nil)
		_, nodesRaw, _ := httpGetBounded(r.Context(), baseURL+"/_cat/nodes?format=json", prof.User, prof.Password, http.MethodGet, nil)
		_, aliasesRaw, _ := httpGetBounded(r.Context(), baseURL+"/_cat/aliases?format=json", prof.User, prof.Password, http.MethodGet, nil)
		var healthObj, indicesArr, nodesArr, aliasesArr any
		_ = json.Unmarshal(healthRaw, &healthObj)
		_ = json.Unmarshal(indicesRaw, &indicesArr)
		_ = json.Unmarshal(nodesRaw, &nodesArr)
		_ = json.Unmarshal(aliasesRaw, &aliasesArr)
		if indicesArr == nil {
			indicesArr = []any{}
		}
		if nodesArr == nil {
			nodesArr = []any{}
		}
		if aliasesArr == nil {
			aliasesArr = []any{}
		}
		writeJSON(w, http.StatusOK, map[string]any{
			"kind":    "elasticsearch",
			"summary": healthObj,
			"items":   indicesArr,
			"nodes":   nodesArr,
			"aliases": aliasesArr,
		})

	case strings.Contains(drv, "nacos"):
		nacosToken := nacosLoginToken(r.Context(), baseURL, prof.User, prof.Password)
		ns := strings.TrimSpace(firstString(req.Namespace, asset.DBName))
		switch req.Action {
		case "get":
			if strings.TrimSpace(req.DataID) == "" {
				writeError(w, http.StatusBadRequest, "missing_data_id", "dataId 不能为空")
				return
			}
			grp := firstString(req.Group, "DEFAULT_GROUP")
			u := fmt.Sprintf("%s/nacos/v1/cs/configs?dataId=%s&group=%s", baseURL, url.QueryEscape(req.DataID), url.QueryEscape(grp))
			if ns != "" && ns != "public" {
				u += "&tenant=" + url.QueryEscape(ns)
			}
			u = appendQueryParam(u, "accessToken", nacosToken)
			code, raw, err := httpGetBounded(r.Context(), u, prof.User, prof.Password, http.MethodGet, nil)
			if err != nil {
				writeError(w, http.StatusBadGateway, "nacos_get_failed", err.Error())
				return
			}
			writeJSON(w, http.StatusOK, map[string]any{"kind": "nacos", "status": code, "raw": string(raw)})
			return

		case "history":
			if strings.TrimSpace(req.DataID) == "" {
				writeError(w, http.StatusBadRequest, "missing_data_id", "dataId 不能为空")
				return
			}
			grp := firstString(req.Group, "DEFAULT_GROUP")
			u := fmt.Sprintf("%s/nacos/v1/cs/history?search=accurate&dataId=%s&group=%s&pageNo=1&pageSize=30", baseURL, url.QueryEscape(req.DataID), url.QueryEscape(grp))
			if ns != "" && ns != "public" {
				u += "&tenant=" + url.QueryEscape(ns)
			}
			u = appendQueryParam(u, "accessToken", nacosToken)
			code, raw, err := httpGetBounded(r.Context(), u, prof.User, prof.Password, http.MethodGet, nil)
			if err != nil {
				writeError(w, http.StatusBadGateway, "nacos_history_failed", err.Error())
				return
			}
			var histObj map[string]any
			_ = json.Unmarshal(raw, &histObj)
			items := any([]any{})
			if histObj != nil {
				if pageItems, ok := histObj["pageItems"]; ok {
					items = pageItems
				}
			}
			writeJSON(w, http.StatusOK, map[string]any{"kind": "nacos", "status": code, "items": items, "raw": string(raw)})
			return

		case "publish":
			if strings.TrimSpace(req.DataID) == "" {
				writeError(w, http.StatusBadRequest, "missing_data_id", "dataId 不能为空")
				return
			}
			if !s.checkMultimodalWriteGuard(w, r, actor, asset, firstString(ns, "public"), "发布 Nacos 配置") {
				return
			}
			grp := firstString(req.Group, "DEFAULT_GROUP")
			form := url.Values{}
			form.Set("dataId", req.DataID)
			form.Set("group", grp)
			form.Set("content", req.Content)
			if strings.TrimSpace(req.ConfigType) != "" {
				form.Set("type", strings.TrimSpace(req.ConfigType))
			}
			if ns != "" && ns != "public" {
				form.Set("tenant", ns)
			}
			u := appendQueryParam(baseURL+"/nacos/v1/cs/configs", "accessToken", nacosToken)
			start := time.Now()
			code, raw, err := httpRequestBounded(r.Context(), u, prof.User, prof.Password, http.MethodPost, "application/x-www-form-urlencoded", nil, []byte(form.Encode()))
			if err != nil {
				writeError(w, http.StatusBadGateway, "nacos_publish_failed", err.Error())
				return
			}
			_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, asset.ID, asset.EnvTier, "config", "nacos_publish", riskForSQL(true, asset.EnvTier), clientIP(r), map[string]any{
				"namespace": ns,
				"dataId":    req.DataID,
				"group":     grp,
				"status":    code,
				"elapsedMs": time.Since(start).Milliseconds(),
			})
			writeJSON(w, http.StatusOK, map[string]any{"kind": "nacos", "status": code, "raw": string(raw)})
			return

		case "delete":
			if strings.TrimSpace(req.DataID) == "" {
				writeError(w, http.StatusBadRequest, "missing_data_id", "dataId 不能为空")
				return
			}
			if !s.checkMultimodalWriteGuard(w, r, actor, asset, firstString(ns, "public"), "删除 Nacos 配置") {
				return
			}
			grp := firstString(req.Group, "DEFAULT_GROUP")
			u := fmt.Sprintf("%s/nacos/v1/cs/configs?dataId=%s&group=%s", baseURL, url.QueryEscape(req.DataID), url.QueryEscape(grp))
			if ns != "" && ns != "public" {
				u += "&tenant=" + url.QueryEscape(ns)
			}
			u = appendQueryParam(u, "accessToken", nacosToken)
			start := time.Now()
			code, raw, err := httpGetBounded(r.Context(), u, prof.User, prof.Password, http.MethodDelete, nil)
			if err != nil {
				writeError(w, http.StatusBadGateway, "nacos_delete_failed", err.Error())
				return
			}
			_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, asset.ID, asset.EnvTier, "config", "nacos_delete", riskForSQL(true, asset.EnvTier), clientIP(r), map[string]any{
				"namespace": ns,
				"dataId":    req.DataID,
				"group":     grp,
				"status":    code,
				"elapsedMs": time.Since(start).Milliseconds(),
			})
			writeJSON(w, http.StatusOK, map[string]any{"kind": "nacos", "status": code, "raw": string(raw)})
			return
		}

		cfgURL := baseURL + "/nacos/v1/cs/configs?dataId=&group=&search=blur&pageNo=1&pageSize=100"
		if ns != "" && ns != "public" {
			cfgURL += "&tenant=" + url.QueryEscape(ns)
		}
		cfgURL = appendQueryParam(cfgURL, "accessToken", nacosToken)
		_, cfgRaw, err := httpGetBounded(r.Context(), cfgURL, prof.User, prof.Password, http.MethodGet, nil)
		if err != nil {
			writeError(w, http.StatusBadGateway, "nacos_connect_failed", err.Error())
			return
		}
		svcURL := baseURL + "/nacos/v1/ns/service/list?pageNo=1&pageSize=100"
		if ns != "" && ns != "public" {
			svcURL += "&namespaceId=" + url.QueryEscape(ns)
		}
		svcURL = appendQueryParam(svcURL, "accessToken", nacosToken)
		_, svcRaw, _ := httpGetBounded(r.Context(), svcURL, prof.User, prof.Password, http.MethodGet, nil)
		nsURL := appendQueryParam(baseURL+"/nacos/v1/console/namespaces", "accessToken", nacosToken)
		_, nsRaw, _ := httpGetBounded(r.Context(), nsURL, prof.User, prof.Password, http.MethodGet, nil)

		var cfgObj, svcObj, nsObj map[string]any
		_ = json.Unmarshal(cfgRaw, &cfgObj)
		_ = json.Unmarshal(svcRaw, &svcObj)
		_ = json.Unmarshal(nsRaw, &nsObj)
		items := any([]any{})
		if cfgObj != nil {
			if pageItems, ok := cfgObj["pageItems"]; ok {
				items = pageItems
			}
		}
		services := any([]any{})
		if svcObj != nil {
			if doms, ok := svcObj["doms"]; ok {
				services = doms
			}
		}
		namespaces := any([]any{})
		if nsObj != nil {
			if nsData, ok := nsObj["data"]; ok {
				namespaces = nsData
			}
		}
		writeJSON(w, http.StatusOK, map[string]any{
			"kind":       "nacos",
			"items":      items,
			"services":   services,
			"namespaces": namespaces,
			"summary": map[string]any{
				"namespace": firstString(ns, "public"),
				"host":      prof.Host,
				"port":      prof.Port,
			},
		})

	case strings.Contains(drv, "consul"):
		consulHeaders := map[string]string{}
		if prof.Password != "" {
			consulHeaders["X-Consul-Token"] = prof.Password
		}
		consulPass := ""
		if prof.User != "" {
			consulPass = prof.Password
		}
		switch req.Action {
		case "get":
			if strings.TrimSpace(req.Key) == "" {
				writeError(w, http.StatusBadRequest, "missing_key", "key 不能为空")
				return
			}
			u := fmt.Sprintf("%s/v1/kv/%s?raw=true", baseURL, strings.TrimLeft(req.Key, "/"))
			code, raw, err := httpRequestBounded(r.Context(), u, prof.User, consulPass, http.MethodGet, "", consulHeaders, nil)
			if err != nil {
				writeError(w, http.StatusBadGateway, "consul_get_failed", err.Error())
				return
			}
			writeJSON(w, http.StatusOK, map[string]any{"kind": "consul", "status": code, "raw": string(raw)})
			return

		case "put":
			if strings.TrimSpace(req.Key) == "" {
				writeError(w, http.StatusBadRequest, "missing_key", "key 不能为空")
				return
			}
			if !s.checkMultimodalWriteGuard(w, r, actor, asset, "", "写入 Consul KV") {
				return
			}
			cleanKey := strings.TrimLeft(req.Key, "/")
			start := time.Now()
			code, raw, err := httpRequestBounded(r.Context(), baseURL+"/v1/kv/"+cleanKey, prof.User, consulPass, http.MethodPut, "text/plain; charset=utf-8", consulHeaders, []byte(req.Value))
			if err != nil {
				writeError(w, http.StatusBadGateway, "consul_put_failed", err.Error())
				return
			}
			_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, asset.ID, asset.EnvTier, "config", "consul_put", riskForSQL(true, asset.EnvTier), clientIP(r), map[string]any{
				"key":       cleanKey,
				"status":    code,
				"elapsedMs": time.Since(start).Milliseconds(),
			})
			writeJSON(w, http.StatusOK, map[string]any{"kind": "consul", "status": code, "raw": string(raw)})
			return

		case "delete":
			if strings.TrimSpace(req.Key) == "" {
				writeError(w, http.StatusBadRequest, "missing_key", "key 不能为空")
				return
			}
			if !s.checkMultimodalWriteGuard(w, r, actor, asset, "", "删除 Consul KV") {
				return
			}
			cleanKey := strings.TrimLeft(req.Key, "/")
			start := time.Now()
			code, raw, err := httpRequestBounded(r.Context(), baseURL+"/v1/kv/"+cleanKey, prof.User, consulPass, http.MethodDelete, "", consulHeaders, nil)
			if err != nil {
				writeError(w, http.StatusBadGateway, "consul_delete_failed", err.Error())
				return
			}
			_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, asset.ID, asset.EnvTier, "config", "consul_delete", riskForSQL(true, asset.EnvTier), clientIP(r), map[string]any{
				"key":       cleanKey,
				"status":    code,
				"elapsedMs": time.Since(start).Milliseconds(),
			})
			writeJSON(w, http.StatusOK, map[string]any{"kind": "consul", "status": code, "raw": string(raw)})
			return
		}

		_, kvRaw, err := httpRequestBounded(r.Context(), baseURL+"/v1/kv/?keys", prof.User, consulPass, http.MethodGet, "", consulHeaders, nil)
		if err != nil {
			writeError(w, http.StatusBadGateway, "consul_connect_failed", err.Error())
			return
		}
		_, svcRaw, _ := httpRequestBounded(r.Context(), baseURL+"/v1/agent/services", prof.User, consulPass, http.MethodGet, "", consulHeaders, nil)
		_, nodesRaw, _ := httpRequestBounded(r.Context(), baseURL+"/v1/catalog/nodes", prof.User, consulPass, http.MethodGet, "", consulHeaders, nil)
		_, leaderRaw, _ := httpRequestBounded(r.Context(), baseURL+"/v1/status/leader", prof.User, consulPass, http.MethodGet, "", consulHeaders, nil)
		var kvList []string
		var svcMap map[string]any
		var nodesArr any
		var leaderStr string
		_ = json.Unmarshal(kvRaw, &kvList)
		_ = json.Unmarshal(svcRaw, &svcMap)
		_ = json.Unmarshal(nodesRaw, &nodesArr)
		_ = json.Unmarshal(leaderRaw, &leaderStr)
		if kvList == nil {
			kvList = []string{}
		}
		if nodesArr == nil {
			nodesArr = []any{}
		}
		writeJSON(w, http.StatusOK, map[string]any{
			"kind":     "consul",
			"items":    kvList,
			"services": svcMap,
			"nodes":    nodesArr,
			"summary": map[string]any{
				"leader": leaderStr,
				"keys":   len(kvList),
			},
		})

	case strings.Contains(drv, "prometheus"):
		switch req.Action {
		case "query":
			if strings.TrimSpace(req.Query) == "" {
				writeError(w, http.StatusBadRequest, "missing_query", "PromQL 查询语句不能为空")
				return
			}
			u := baseURL + "/api/v1/query?query=" + url.QueryEscape(req.Query)
			code, raw, err := httpGetBounded(r.Context(), u, prof.User, prof.Password, http.MethodGet, nil)
			if err != nil {
				writeError(w, http.StatusBadGateway, "prometheus_query_failed", err.Error())
				return
			}
			writeJSON(w, http.StatusOK, map[string]any{"kind": "prometheus", "status": code, "raw": string(raw)})
			return

		case "query_range":
			if strings.TrimSpace(req.Query) == "" {
				writeError(w, http.StatusBadRequest, "missing_query", "PromQL 查询语句不能为空")
				return
			}
			now := time.Now().Unix()
			startParam := firstString(req.Start, strconv.FormatInt(now-3600, 10))
			endParam := firstString(req.End, strconv.FormatInt(now, 10))
			stepParam := firstString(req.Step, "60s")
			u := fmt.Sprintf("%s/api/v1/query_range?query=%s&start=%s&end=%s&step=%s",
				baseURL, url.QueryEscape(req.Query), url.QueryEscape(startParam), url.QueryEscape(endParam), url.QueryEscape(stepParam))
			code, raw, err := httpGetBounded(r.Context(), u, prof.User, prof.Password, http.MethodGet, nil)
			if err != nil {
				writeError(w, http.StatusBadGateway, "prometheus_query_range_failed", err.Error())
				return
			}
			writeJSON(w, http.StatusOK, map[string]any{"kind": "prometheus", "status": code, "raw": string(raw)})
			return
		}

		_, rtRaw, err := httpGetBounded(r.Context(), baseURL+"/api/v1/status/runtimeinfo", prof.User, prof.Password, http.MethodGet, nil)
		if err != nil {
			writeError(w, http.StatusBadGateway, "prometheus_connect_failed", err.Error())
			return
		}
		_, metricsRaw, _ := httpGetBounded(r.Context(), baseURL+"/api/v1/label/__name__/values", prof.User, prof.Password, http.MethodGet, nil)
		var rtObj, metricsObj map[string]any
		_ = json.Unmarshal(rtRaw, &rtObj)
		_ = json.Unmarshal(metricsRaw, &metricsObj)
		var summaryObj any
		if rtObj != nil {
			summaryObj = rtObj["data"]
		}
		items := any([]any{})
		if metricsObj != nil {
			if data, ok := metricsObj["data"]; ok {
				items = data
			}
		}
		writeJSON(w, http.StatusOK, map[string]any{
			"kind":    "prometheus",
			"summary": summaryObj,
			"items":   items,
		})

	case strings.Contains(drv, "influx"):
		influxHeaders := map[string]string{}
		if prof.User == "" && prof.Password != "" {
			influxHeaders["Authorization"] = "Token " + prof.Password
		}
		if req.Action == "query" {
			q := strings.TrimSpace(req.Query)
			if q == "" {
				writeError(w, http.StatusBadRequest, "missing_query", "Influx 查询语句不能为空")
				return
			}
			lowQ := strings.ToLower(q)
			if strings.HasPrefix(lowQ, "from(") || strings.HasPrefix(lowQ, "buckets(") {
				org := firstString(req.Index, asset.DBName)
				u := baseURL + "/api/v2/query"
				if org != "" {
					u += "?org=" + url.QueryEscape(org)
				}
				fluxHeaders := map[string]string{"Accept": "application/csv"}
				for k, v := range influxHeaders {
					fluxHeaders[k] = v
				}
				code, raw, err := httpRequestBounded(r.Context(), u, prof.User, prof.Password, http.MethodPost, "application/vnd.flux", fluxHeaders, []byte(q))
				if err != nil {
					writeError(w, http.StatusBadGateway, "influx_flux_failed", err.Error())
					return
				}
				writeJSON(w, http.StatusOK, map[string]any{"kind": "influxdb", "status": code, "raw": string(raw)})
				return
			}
			dbTarget := firstString(req.Index, asset.DBName)
			u := baseURL + "/query?q=" + url.QueryEscape(q)
			if dbTarget != "" {
				u += "&db=" + url.QueryEscape(dbTarget)
			}
			code, raw, err := httpRequestBounded(r.Context(), u, prof.User, prof.Password, http.MethodGet, "", influxHeaders, nil)
			if err != nil {
				writeError(w, http.StatusBadGateway, "influx_query_failed", err.Error())
				return
			}
			writeJSON(w, http.StatusOK, map[string]any{"kind": "influxdb", "status": code, "raw": string(raw)})
			return
		}

		_, healthRaw, err := httpRequestBounded(r.Context(), baseURL+"/health", prof.User, prof.Password, http.MethodGet, "", influxHeaders, nil)
		if err != nil {
			writeError(w, http.StatusBadGateway, "influx_connect_failed", err.Error())
			return
		}
		var healthObj any
		_ = json.Unmarshal(healthRaw, &healthObj)
		items := any([]any{})
		if bCode, bucketsRaw, bErr := httpRequestBounded(r.Context(), baseURL+"/api/v2/buckets?limit=100", prof.User, prof.Password, http.MethodGet, "", influxHeaders, nil); bErr == nil && bCode < 400 {
			var bObj map[string]any
			if json.Unmarshal(bucketsRaw, &bObj) == nil && bObj["buckets"] != nil {
				items = bObj["buckets"]
			}
		} else if qCode, qRaw, qErr := httpRequestBounded(r.Context(), baseURL+"/query?q=SHOW+DATABASES", prof.User, prof.Password, http.MethodGet, "", influxHeaders, nil); qErr == nil && qCode < 400 {
			items = []any{string(qRaw)}
		}
		writeJSON(w, http.StatusOK, map[string]any{
			"kind":    "influxdb",
			"summary": healthObj,
			"items":   items,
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
