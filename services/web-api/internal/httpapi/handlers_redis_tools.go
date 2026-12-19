package httpapi

import (
	"encoding/json"
	"fmt"
	"net/http"
	"sort"
	"strconv"
	"strings"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

func (s *Server) registerRedisToolRoutes(mux *http.ServeMux) {
	mux.HandleFunc("POST /api/v1/multimodal/{assetId}/redis/prefix-analyze", s.rbac.Middleware("query:read", s.handleRedisPrefixAnalyze))
	mux.HandleFunc("POST /api/v1/multimodal/{assetId}/redis/prefix-delete", s.rbac.Middleware("query:read", s.handleRedisPrefixDelete))
	mux.HandleFunc("POST /api/v1/multimodal/{assetId}/redis/slowlog", s.rbac.Middleware("query:read", s.handleRedisSlowlog))
	mux.HandleFunc("GET /api/v1/multimodal/{assetId}/redis/pubsub", s.rbac.Middleware("query:read", s.handleRedisPubSubSSE))
}

func redisPrefixBucket(key string) string {
	parts := strings.Split(key, ":")
	if len(parts) <= 1 {
		return "(root)"
	}
	if len(parts) == 2 {
		return parts[0] + ":*"
	}
	return parts[0] + ":" + parts[1] + ":*"
}

func (s *Server) handleRedisPrefixAnalyze(w http.ResponseWriter, r *http.Request) {
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	var req struct {
		DB      int    `json:"db"`
		Pattern string `json:"pattern"`
		MaxKeys int    `json:"maxKeys"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	pattern := strings.TrimSpace(req.Pattern)
	if pattern == "" {
		pattern = "*"
	}
	maxKeys := req.MaxKeys
	if maxKeys <= 0 {
		maxKeys = 200
	}
	if maxKeys > 500 {
		maxKeys = 500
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

	keys := make([]string, 0, maxKeys)
	seen := make(map[string]struct{}, maxKeys)
	cursor := "0"
	truncated := false
	for iter := 0; iter < 10 && len(keys) < maxKeys; iter++ {
		scanRes, err := exec("SCAN", cursor, "MATCH", pattern, "COUNT", "100")
		if err != nil {
			writeError(w, http.StatusBadGateway, "redis_scan_failed", err.Error())
			return
		}
		pair, ok := scanRes.([]any)
		if !ok || len(pair) < 2 {
			break
		}
		nextCursor := fmt.Sprintf("%v", pair[0])
		if rawKeys, ok := pair[1].([]any); ok {
			for _, rk := range rawKeys {
				k := fmt.Sprintf("%v", rk)
				if _, dup := seen[k]; dup {
					continue
				}
				seen[k] = struct{}{}
				keys = append(keys, k)
				if len(keys) >= maxKeys {
					truncated = nextCursor != "0"
					break
				}
			}
		}
		cursor = nextCursor
		if cursor == "0" {
			break
		}
	}
	if cursor != "0" {
		truncated = true
	}

	type bigKeyRow struct {
		Key   string `json:"key"`
		Type  string `json:"type"`
		TTL   int64  `json:"ttl"`
		Bytes int64  `json:"bytes"`
		Size  int64  `json:"size"`
	}
	type prefixAgg struct {
		Prefix string `json:"prefix"`
		Count  int    `json:"count"`
		Bytes  int64  `json:"bytes"`
	}

	allRows := make([]bigKeyRow, 0, len(keys))
	prefixMap := make(map[string]*prefixAgg)
	typeCounts := make(map[string]int)
	var totalBytes int64

	for _, k := range keys {
		typVal, _ := exec("TYPE", k)
		typ := strings.ToLower(fmt.Sprintf("%v", typVal))
		if typ == "" || typ == "none" {
			continue
		}
		ttlVal, _ := exec("TTL", k)
		ttl, _ := ttlVal.(int64)

		var bytesVal int64
		if memVal, memErr := exec("MEMORY", "USAGE", k, "SAMPLES", "5"); memErr == nil {
			if n, ok := memVal.(int64); ok && n > 0 {
				bytesVal = n
			}
		}
		var sizeVal int64
		switch typ {
		case "string":
			if v, e := exec("STRLEN", k); e == nil {
				sizeVal, _ = v.(int64)
			}
		case "hash":
			if v, e := exec("HLEN", k); e == nil {
				sizeVal, _ = v.(int64)
			}
		case "list":
			if v, e := exec("LLEN", k); e == nil {
				sizeVal, _ = v.(int64)
			}
		case "set":
			if v, e := exec("SCARD", k); e == nil {
				sizeVal, _ = v.(int64)
			}
		case "zset":
			if v, e := exec("ZCARD", k); e == nil {
				sizeVal, _ = v.(int64)
			}
		}
		if bytesVal == 0 {
			bytesVal = sizeVal
		}
		totalBytes += bytesVal
		typeCounts[typ]++

		pKey := redisPrefixBucket(k)
		agg := prefixMap[pKey]
		if agg == nil {
			agg = &prefixAgg{Prefix: pKey}
			prefixMap[pKey] = agg
		}
		agg.Count++
		agg.Bytes += bytesVal

		allRows = append(allRows, bigKeyRow{Key: k, Type: typ, TTL: ttl, Bytes: bytesVal, Size: sizeVal})
	}

	sort.Slice(allRows, func(i, j int) bool {
		if allRows[i].Bytes != allRows[j].Bytes {
			return allRows[i].Bytes > allRows[j].Bytes
		}
		return allRows[i].Size > allRows[j].Size
	})
	if len(allRows) > 20 {
		allRows = allRows[:20]
	}

	prefixList := make([]prefixAgg, 0, len(prefixMap))
	for _, v := range prefixMap {
		prefixList = append(prefixList, *v)
	}
	sort.Slice(prefixList, func(i, j int) bool {
		if prefixList[i].Bytes != prefixList[j].Bytes {
			return prefixList[i].Bytes > prefixList[j].Bytes
		}
		return prefixList[i].Count > prefixList[j].Count
	})
	if len(prefixList) > 20 {
		prefixList = prefixList[:20]
	}

	writeJSON(w, http.StatusOK, map[string]any{
		"db":              req.DB,
		"scannedKeys":     len(keys),
		"totalBytes":      totalBytes,
		"truncated":       truncated,
		"typeBreakdown":   typeCounts,
		"prefixBreakdown": prefixList,
		"bigKeys":         allRows,
	})
}

func (s *Server) handleRedisPrefixDelete(w http.ResponseWriter, r *http.Request) {
	actor, _ := rbac.FromContext(r.Context())
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	var req struct {
		DB        int    `json:"db"`
		Prefix    string `json:"prefix"`
		Confirm   bool   `json:"confirm"`
		DryRun    bool   `json:"dryRun"`
		MaxDelete int    `json:"maxDelete"`
		BatchSize int    `json:"batchSize"`
	}
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	prefix := strings.TrimSpace(req.Prefix)
	if strings.Trim(prefix, "*? ") == "" {
		writeError(w, http.StatusBadRequest, "invalid_prefix", "请指定具体的键前缀（禁止空前缀或纯通配符 * 全库清理）")
		return
	}
	if !req.DryRun {
		if strings.EqualFold(asset.EnvTier, "prod") || asset.ReadOnly {
			writeError(w, http.StatusForbidden, "redis_ticket_required", "生产环境或只读 Redis 禁止直接批量清理键，请提交变更工单审批执行")
			return
		}
		if !req.Confirm {
			writeError(w, http.StatusBadRequest, "confirm_required", "批量删除需要明确勾选确认后再执行")
			return
		}
	}
	maxDel := req.MaxDelete
	if maxDel <= 0 {
		maxDel = 200
	}
	if maxDel > 500 {
		maxDel = 500
	}
	batchSize := req.BatchSize
	if batchSize < 10 {
		batchSize = 50
	}
	if batchSize > 100 {
		batchSize = 100
	}
	matchPattern := prefix
	if !strings.Contains(matchPattern, "*") && !strings.Contains(matchPattern, "?") {
		matchPattern += "*"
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

	matched := make([]string, 0, maxDel)
	seen := make(map[string]struct{}, maxDel)
	cursor := "0"
	truncated := false
	for iter := 0; iter < 15 && len(matched) < maxDel; iter++ {
		scanRes, err := exec("SCAN", cursor, "MATCH", matchPattern, "COUNT", strconv.Itoa(batchSize))
		if err != nil {
			writeError(w, http.StatusBadGateway, "redis_scan_failed", err.Error())
			return
		}
		pair, ok := scanRes.([]any)
		if !ok || len(pair) < 2 {
			break
		}
		nextCursor := fmt.Sprintf("%v", pair[0])
		if rawKeys, ok := pair[1].([]any); ok {
			for _, rk := range rawKeys {
				k := fmt.Sprintf("%v", rk)
				if _, dup := seen[k]; dup {
					continue
				}
				seen[k] = struct{}{}
				matched = append(matched, k)
				if len(matched) >= maxDel {
					truncated = nextCursor != "0"
					break
				}
			}
		}
		cursor = nextCursor
		if cursor == "0" {
			break
		}
	}
	if cursor != "0" {
		truncated = true
	}

	if req.DryRun {
		sample := matched
		if len(sample) > 50 {
			sample = sample[:50]
		}
		writeJSON(w, http.StatusOK, map[string]any{
			"dryRun":     true,
			"pattern":    matchPattern,
			"matched":    len(matched),
			"sampleKeys": sample,
			"truncated":  truncated,
		})
		return
	}

	var deleted int64
	for i := 0; i < len(matched); i += batchSize {
		end := i + batchSize
		if end > len(matched) {
			end = len(matched)
		}
		chunk := matched[i:end]
		args := append([]string{"UNLINK"}, chunk...)
		res, err := exec(args...)
		if err != nil {
			args[0] = "DEL"
			res, err = exec(args...)
			if err != nil {
				writeError(w, http.StatusBadGateway, "redis_delete_failed", err.Error())
				return
			}
		}
		if n, ok := res.(int64); ok {
			deleted += n
		}
		if end < len(matched) {
			time.Sleep(20 * time.Millisecond)
		}
	}

	_ = s.audit.Record(r.Context(), actor.User.ID, actor.User.Username, asset.ID, asset.EnvTier, "redis", "redis_prefix_delete", "high", clientIP(r), map[string]any{
		"db":      req.DB,
		"pattern": matchPattern,
		"scanned": len(matched),
		"deleted": deleted,
	})
	writeJSON(w, http.StatusOK, map[string]any{
		"dryRun":    false,
		"pattern":   matchPattern,
		"scanned":   len(matched),
		"deleted":   deleted,
		"truncated": truncated,
	})
}

type redisSlowlogEntry struct {
	ID         int64  `json:"id"`
	Timestamp  int64  `json:"timestamp"`
	DurationUs int64  `json:"durationUs"`
	Command    string `json:"command"`
	ClientAddr string `json:"clientAddr,omitempty"`
	ClientName string `json:"clientName,omitempty"`
}

func respInt64(v any) int64 {
	switch x := v.(type) {
	case int64:
		return x
	case int:
		return int64(x)
	case string:
		n, _ := strconv.ParseInt(x, 10, 64)
		return n
	default:
		return 0
	}
}

func parseRedisSlowlogEntries(raw any) []redisSlowlogEntry {
	rows, ok := raw.([]any)
	if !ok {
		return []redisSlowlogEntry{}
	}
	items := make([]redisSlowlogEntry, 0, len(rows))
	for _, r := range rows {
		arr, ok := r.([]any)
		if !ok || len(arr) < 4 {
			continue
		}
		entry := redisSlowlogEntry{
			ID:         respInt64(arr[0]),
			Timestamp:  respInt64(arr[1]),
			DurationUs: respInt64(arr[2]),
		}
		if args, ok := arr[3].([]any); ok {
			parts := make([]string, 0, len(args))
			for _, a := range args {
				parts = append(parts, fmt.Sprintf("%v", a))
			}
			cmd := strings.Join(parts, " ")
			if len(cmd) > 512 {
				cmd = cmd[:512] + "…"
			}
			entry.Command = cmd
		}
		if len(arr) > 4 && arr[4] != nil {
			entry.ClientAddr = fmt.Sprintf("%v", arr[4])
		}
		if len(arr) > 5 && arr[5] != nil {
			entry.ClientName = fmt.Sprintf("%v", arr[5])
		}
		items = append(items, entry)
	}
	return items
}

func (s *Server) handleRedisSlowlog(w http.ResponseWriter, r *http.Request) {
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	var req struct {
		Count int `json:"count"`
	}
	_ = decodeJSON(r, &req)
	count := req.Count
	if count <= 0 {
		count = 50
	}
	if count > 128 {
		count = 128
	}
	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	conn, rd, err := dialRedis(r.Context(), prof.Host, prof.Port, prof.User, prof.Password, 0, prof.TLSEnabled)
	if err != nil {
		writeError(w, http.StatusBadGateway, "redis_connect_failed", err.Error())
		return
	}
	defer conn.Close()

	if _, err := conn.Write(encodeRESPCommand("SLOWLOG", "GET", strconv.Itoa(count))); err != nil {
		writeError(w, http.StatusBadGateway, "redis_slowlog_failed", err.Error())
		return
	}
	raw, err := readRESPValue(rd, 0)
	if err != nil {
		writeError(w, http.StatusBadGateway, "redis_slowlog_failed", err.Error())
		return
	}
	items := parseRedisSlowlogEntries(raw)
	writeJSON(w, http.StatusOK, map[string]any{
		"count": len(items),
		"items": items,
	})
}

func (s *Server) handleRedisPubSubSSE(w http.ResponseWriter, r *http.Request) {
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	pattern := strings.TrimSpace(r.URL.Query().Get("pattern"))
	if pattern == "" {
		pattern = "*"
	}
	durationSec := 30
	if d, err := strconv.Atoi(r.URL.Query().Get("durationSec")); err == nil {
		if d < 5 {
			d = 5
		} else if d > 60 {
			d = 60
		}
		durationSec = d
	}

	prof, err := s.inspection.BuildWorkerProfile(asset)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "decrypt_failed", err.Error())
		return
	}
	conn, rd, err := dialRedis(r.Context(), prof.Host, prof.Port, prof.User, prof.Password, 0, prof.TLSEnabled)
	if err != nil {
		writeError(w, http.StatusBadGateway, "redis_connect_failed", err.Error())
		return
	}
	defer conn.Close()

	if _, err := conn.Write(encodeRESPCommand("PSUBSCRIBE", pattern)); err != nil {
		writeError(w, http.StatusBadGateway, "redis_psubscribe_failed", err.Error())
		return
	}

	flusher, ok := w.(http.Flusher)
	if !ok {
		writeError(w, http.StatusInternalServerError, "streaming_unsupported", "当前连接不支持 SSE 流式推送")
		return
	}
	w.Header().Set("Content-Type", "text/event-stream; charset=utf-8")
	w.Header().Set("Cache-Control", "no-cache")
	w.Header().Set("Connection", "keep-alive")
	w.Header().Set("X-Accel-Buffering", "no")

	deadline := time.Now().Add(time.Duration(durationSec) * time.Second)
	_ = conn.SetReadDeadline(deadline)

	go func() {
		<-r.Context().Done()
		_ = conn.Close()
	}()

	sendSSE := func(event string, payload any) {
		raw, _ := json.Marshal(payload)
		_, _ = fmt.Fprintf(w, "event: %s\ndata: %s\n\n", event, raw)
		flusher.Flush()
	}
	sendSSE("ready", map[string]any{"pattern": pattern, "durationSec": durationSec})

	const maxMessages = 200
	sent := 0
	for sent < maxMessages && time.Now().Before(deadline) {
		select {
		case <-r.Context().Done():
			return
		default:
		}
		val, err := readRESPValue(rd, 0)
		if err != nil {
			sendSSE("done", map[string]any{"reason": "timeout_or_closed", "received": sent})
			return
		}
		arr, ok := val.([]any)
		if !ok || len(arr) < 4 {
			continue
		}
		kind := strings.ToLower(fmt.Sprintf("%v", arr[0]))
		if kind != "pmessage" {
			continue
		}
		payloadStr := fmt.Sprintf("%v", arr[3])
		if len(payloadStr) > 4096 {
			payloadStr = payloadStr[:4096] + "…"
		}
		sendSSE("message", map[string]any{
			"pattern": fmt.Sprintf("%v", arr[1]),
			"channel": fmt.Sprintf("%v", arr[2]),
			"payload": payloadStr,
			"ts":      time.Now().UnixMilli(),
		})
		sent++
	}
	sendSSE("done", map[string]any{"reason": "limit_reached", "received": sent})
}
