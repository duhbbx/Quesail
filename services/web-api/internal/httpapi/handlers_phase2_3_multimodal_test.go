package httpapi

import (
	"context"
	"encoding/json"
	"io"
	"net/http"
	"net/http/httptest"
	"net/url"
	"strconv"
	"strings"
	"sync"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestPhase2And3CommandClassifiers(t *testing.T) {
	if fam := engineFamilyForDriver("elasticsearch"); fam != "search" {
		t.Fatalf("expected search, got %s", fam)
	}
	if fam := engineFamilyForDriver("rabbitmq"); fam != "mq" {
		t.Fatalf("expected mq, got %s", fam)
	}
	if fam := engineFamilyForDriver("etcd"); fam != "config" {
		t.Fatalf("expected config, got %s", fam)
	}
	if fam := engineFamilyForDriver("nebula"); fam != "graph" {
		t.Fatalf("expected graph, got %s", fam)
	}
	if fam := engineFamilyForDriver("prometheus"); fam != "timeseries" {
		t.Fatalf("expected timeseries, got %s", fam)
	}

	// Search
	if cmd, w, d := classifySearchCommand(`{"operation":"rest","method":"POST","path":"/orders/_search","body":{}}`); cmd != "rest" || w || d {
		t.Fatalf("ES _search rest should be read-only, got (%s,%v,%v)", cmd, w, d)
	}
	if cmd, w, d := classifySearchCommand(`{"operation":"deleteIndex","index":"orders"}`); cmd != "deleteIndex" || !w || !d {
		t.Fatalf("ES deleteIndex should be write+ddl, got (%s,%v,%v)", cmd, w, d)
	}
	if cmd, w, d := classifySearchCommand(`{"operation":"indexDocument","index":"orders","docId":"1","body":{}}`); cmd != "indexDocument" || !w || d {
		t.Fatalf("ES indexDocument should be write, got (%s,%v,%v)", cmd, w, d)
	}

	// MQ
	if cmd, w, d := classifyMQCommand("kafka", `{"operation":"preview","topic":"orders","latest":true}`); cmd != "preview" || w || d {
		t.Fatalf("Kafka preview should be read, got (%s,%v,%v)", cmd, w, d)
	}
	if cmd, w, d := classifyMQCommand("kafka", `{"operation":"publish","topic":"orders","value":"hi"}`); cmd != "publish" || !w || d {
		t.Fatalf("Kafka publish should be write, got (%s,%v,%v)", cmd, w, d)
	}
	if cmd, w, d := classifyMQCommand("kafka", `{"operation":"create_topic","topic":"t1","confirm":"t1"}`); cmd != "create_topic" || !w || !d {
		t.Fatalf("Kafka create_topic should be write+ddl, got (%s,%v,%v)", cmd, w, d)
	}
	if cmd, w, d := classifyMQCommand("rabbitmq", `{"resource":"queues","vhost":"/"}`); cmd != "queues" || w || d {
		t.Fatalf("RabbitMQ queues should be read, got (%s,%v,%v)", cmd, w, d)
	}
	if cmd, w, d := classifyMQCommand("rabbitmq", `{"resource":"publish","vhost":"/","name":"ex","key":"rk","confirm":"ex","payload":"x"}`); cmd != "publish" || !w || d {
		t.Fatalf("RabbitMQ publish should be write, got (%s,%v,%v)", cmd, w, d)
	}

	// Config
	if cmd, w, _ := classifyConfigCommand("etcd", `{"operation":"prefix","prefix":"/app/"}`); cmd != "prefix" || w {
		t.Fatalf("etcd prefix should be read, got (%s,%v)", cmd, w)
	}
	if cmd, w, _ := classifyConfigCommand("etcd", `{"operation":"update","key":"/app/a","value":"1"}`); cmd != "update" || !w {
		t.Fatalf("etcd update should be write, got (%s,%v)", cmd, w)
	}
	if cmd, w, _ := classifyConfigCommand("zookeeper", `{"operation":"children","path":"/"}`); cmd != "children" || w {
		t.Fatalf("zk children should be read, got (%s,%v)", cmd, w)
	}
	if cmd, w, _ := classifyConfigCommand("zookeeper", `{"operation":"set","path":"/a","version":0,"data":"v"}`); cmd != "set" || !w {
		t.Fatalf("zk set should be write, got (%s,%v)", cmd, w)
	}

	// Graph
	if _, w, d := classifyGraphCommand("neo4j", `MATCH (n:User {name: 'CREATE'}) RETURN n LIMIT 10`); w || d {
		t.Fatalf("Cypher MATCH with quoted CREATE should be read, got (%v,%v)", w, d)
	}
	if _, w, d := classifyGraphCommand("neo4j", `CREATE (n:User {name: 'alice'}) RETURN n`); !w || d {
		t.Fatalf("Cypher CREATE node should be write (not ddl), got (%v,%v)", w, d)
	}
	if _, w, d := classifyGraphCommand("nebula", `CREATE SPACE IF NOT EXISTS demo(vid_type=FIXED_STRING(32));`); !w || !d {
		t.Fatalf("Nebula CREATE SPACE should be write+ddl, got (%v,%v)", w, d)
	}

	// TimeSeries
	if _, w, _ := classifyTimeSeriesCommand("prometheus", `rate(http_requests_total[5m])`); w {
		t.Fatalf("PromQL should be read")
	}
	if _, w, d := classifyTimeSeriesCommand("tdengine", `SELECT * FROM meters LIMIT 10`); w || d {
		t.Fatalf("TDengine SELECT should be read, got (%v,%v)", w, d)
	}
	if _, w, d := classifyTimeSeriesCommand("tdengine", `CREATE STABLE meters (ts TIMESTAMP, val FLOAT) TAGS (loc BINARY(32))`); !w || !d {
		t.Fatalf("TDengine CREATE STABLE should be write+ddl, got (%v,%v)", w, d)
	}
}

func TestPhase2And3HttpInfraAndTickets(t *testing.T) {
	var (
		mu             sync.Mutex
		esDocs         = map[string]string{"1": `{"status":"INIT"}`}
		nacosCfg       = "server:\n  port: 8080\n"
		consulKV       = map[string]string{"app/mode": "dev"}
		consulTokenSaw string
	)

	esMock := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		body, _ := io.ReadAll(r.Body)
		w.Header().Set("Content-Type", "application/json")
		switch {
		case r.URL.Path == "/_cluster/health":
			_, _ = w.Write([]byte(`{"cluster_name":"es-mock","status":"green","number_of_nodes":2,"active_shards":6}`))
		case r.URL.Path == "/_cat/indices":
			_, _ = w.Write([]byte(`[{"index":"orders","health":"green","docs.count":"42","store.size":"12kb","pri":"1","rep":"0"}]`))
		case r.URL.Path == "/_cat/nodes":
			_, _ = w.Write([]byte(`[{"name":"node-1","ip":"127.0.0.1","node.role":"cdfhimrstw"}]`))
		case r.URL.Path == "/_cat/aliases":
			_, _ = w.Write([]byte(`[{"alias":"orders_read","index":"orders"}]`))
		case r.URL.Path == "/orders/_mapping":
			_, _ = w.Write([]byte(`{"orders":{"mappings":{"properties":{"status":{"type":"keyword"}}}}}`))
		case r.URL.Path == "/orders/_settings":
			_, _ = w.Write([]byte(`{"orders":{"settings":{"index":{"number_of_shards":"1"}}}}`))
		case strings.HasSuffix(r.URL.Path, "/_search"):
			_, _ = w.Write([]byte(`{"took":2,"hits":{"total":{"value":1},"hits":[{"_index":"orders","_id":"1","_score":1.0,"_source":{"status":"PAID"}}]}}`))
		case r.Method == http.MethodPut && strings.HasPrefix(r.URL.Path, "/orders/_doc/"):
			id := strings.TrimPrefix(r.URL.Path, "/orders/_doc/")
			mu.Lock()
			esDocs[id] = string(body)
			mu.Unlock()
			_, _ = w.Write([]byte(`{"_index":"orders","_id":"` + id + `","result":"updated"}`))
		case r.Method == http.MethodDelete && strings.HasPrefix(r.URL.Path, "/orders/_doc/"):
			id := strings.TrimPrefix(r.URL.Path, "/orders/_doc/")
			mu.Lock()
			delete(esDocs, id)
			mu.Unlock()
			_, _ = w.Write([]byte(`{"result":"deleted"}`))
		default:
			_, _ = w.Write([]byte(`{"acknowledged":true}`))
		}
	}))
	defer esMock.Close()

	nacosMock := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/nacos/v1/auth/login":
			w.Header().Set("Content-Type", "application/json")
			_, _ = w.Write([]byte(`{"accessToken":"tok-nacos-1"}`))
		case "/nacos/v1/console/namespaces":
			w.Header().Set("Content-Type", "application/json")
			_, _ = w.Write([]byte(`{"data":[{"namespace":"","namespaceShowName":"public"}]}`))
		case "/nacos/v1/ns/service/list":
			w.Header().Set("Content-Type", "application/json")
			_, _ = w.Write([]byte(`{"doms":["order-service"]}`))
		case "/nacos/v1/cs/history":
			w.Header().Set("Content-Type", "application/json")
			_, _ = w.Write([]byte(`{"pageItems":[{"id":"101","dataId":"app.yaml","group":"DEFAULT_GROUP","opType":"U"}]}`))
		case "/nacos/v1/cs/configs":
			if r.URL.Query().Get("search") == "blur" {
				w.Header().Set("Content-Type", "application/json")
				_, _ = w.Write([]byte(`{"pageItems":[{"id":"1","dataId":"app.yaml","group":"DEFAULT_GROUP","type":"yaml"}]}`))
				return
			}
			switch r.Method {
			case http.MethodGet:
				mu.Lock()
				cur := nacosCfg
				mu.Unlock()
				_, _ = w.Write([]byte(cur))
			case http.MethodPost:
				_ = r.ParseForm()
				mu.Lock()
				nacosCfg = r.FormValue("content")
				mu.Unlock()
				_, _ = w.Write([]byte("true"))
			case http.MethodDelete:
				_, _ = w.Write([]byte("true"))
			}
		}
	}))
	defer nacosMock.Close()

	consulMock := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		mu.Lock()
		if tok := r.Header.Get("X-Consul-Token"); tok != "" {
			consulTokenSaw = tok
		}
		mu.Unlock()
		switch r.URL.Path {
		case "/v1/kv/":
			w.Header().Set("Content-Type", "application/json")
			_, _ = w.Write([]byte(`["app/mode"]`))
		case "/v1/agent/services":
			w.Header().Set("Content-Type", "application/json")
			_, _ = w.Write([]byte(`{"svc1":{"Service":"order-api","Port":8080}}`))
		case "/v1/catalog/nodes":
			w.Header().Set("Content-Type", "application/json")
			_, _ = w.Write([]byte(`[{"Node":"consul-1","Address":"127.0.0.1"}]`))
		case "/v1/status/leader":
			_, _ = w.Write([]byte(`"127.0.0.1:8300"`))
		default:
			if strings.HasPrefix(r.URL.Path, "/v1/kv/") {
				k := strings.TrimPrefix(r.URL.Path, "/v1/kv/")
				switch r.Method {
				case http.MethodGet:
					mu.Lock()
					v := consulKV[k]
					mu.Unlock()
					_, _ = w.Write([]byte(v))
				case http.MethodPut:
					b, _ := io.ReadAll(r.Body)
					mu.Lock()
					consulKV[k] = string(b)
					mu.Unlock()
					_, _ = w.Write([]byte("true"))
				case http.MethodDelete:
					mu.Lock()
					delete(consulKV, k)
					mu.Unlock()
					_, _ = w.Write([]byte("true"))
				}
			}
		}
	}))
	defer consulMock.Close()

	promMock := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		switch r.URL.Path {
		case "/api/v1/status/runtimeinfo":
			_, _ = w.Write([]byte(`{"status":"success","data":{"storageRetention":"15d"}}`))
		case "/api/v1/label/__name__/values":
			_, _ = w.Write([]byte(`{"status":"success","data":["up","http_requests_total"]}`))
		case "/api/v1/query_range":
			_, _ = w.Write([]byte(`{"status":"success","data":{"resultType":"matrix","result":[{"metric":{"__name__":"up","instance":"localhost:9090"},"values":[[1700000000,"1"],[1700000060,"1"]]}]}}`))
		case "/api/v1/query":
			_, _ = w.Write([]byte(`{"status":"success","data":{"resultType":"vector","result":[]}}`))
		}
	}))
	defer promMock.Close()

	var (
		workerMu      sync.Mutex
		workerQueries []worker.QueryParams
	)
	mockW := &worker.MockClient{
		QueryFn: func(_ context.Context, p worker.QueryParams) (worker.QueryResult, error) {
			workerMu.Lock()
			workerQueries = append(workerQueries, p)
			workerMu.Unlock()
			return worker.QueryResult{
				Columns:     []string{"status"},
				ColumnTypes: []string{"TEXT"},
				Rows:        [][]any{{"ok"}},
				ElapsedMs:   4,
			}, nil
		},
	}

	ts, st, _ := setupTestServerWithMock(t, mockW)
	client := ts.Client()

	resp, raw := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/bootstrap", "", map[string]any{
		"username": "admin", "displayName": "Admin", "email": "admin@quesail.io", "password": "AdminPass123!",
	})
	if resp.StatusCode != 201 {
		t.Fatalf("bootstrap failed (%d): %s", resp.StatusCode, string(raw))
	}
	var boot struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &boot)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/roles", boot.AccessToken, map[string]any{
		"roleCode": "dev_multimodal",
		"roleName": "Dev Multimodal",
		"perms": map[string]any{
			"menus":        []string{"workbench", "tickets"},
			"capabilities": []string{"query:read", "query:write_direct", "ticket:submit_sql"},
		},
	})
	var roleOut struct {
		Role db.Role `json:"role"`
	}
	_ = json.Unmarshal(raw, &roleOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users", boot.AccessToken, map[string]any{
		"username": "devm", "displayName": "Dev M", "email": "devm@quesail.io",
		"password": "DevStrong!2026", "mustResetPw": false, "roleIds": []string{roleOut.Role.ID},
	})
	var userOut struct {
		User db.User `json:"user"`
	}
	_ = json.Unmarshal(raw, &userOut)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/auth/login", "", map[string]any{
		"mode": "local", "username": "devm", "password": "DevStrong!2026",
	})
	var devTok struct {
		AccessToken string `json:"accessToken"`
	}
	_ = json.Unmarshal(raw, &devTok)

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/projects", boot.AccessToken, map[string]any{
		"projCode": "pmm", "projName": "Multimodal Project",
	})
	var projOut struct {
		Project db.Project `json:"project"`
	}
	_ = json.Unmarshal(raw, &projOut)

	parseHostPort := func(rawURL string) (string, int) {
		u, _ := url.Parse(rawURL)
		port, _ := strconv.Atoi(u.Port())
		return u.Hostname(), port
	}
	createAsset := func(name, driver, env, host string, port int, dbName, user, pass string) db.Asset {
		r, b := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/assets", boot.AccessToken, map[string]any{
			"projectId": projOut.Project.ID, "assetName": name, "assetKind": "database",
			"driverKey": driver, "envTier": env, "host": host, "port": port,
			"dbName": dbName, "username": user, "password": pass,
		})
		if r.StatusCode != 201 {
			t.Fatalf("create asset %s failed (%d): %s", name, r.StatusCode, string(b))
		}
		var out struct {
			Asset db.Asset `json:"asset"`
		}
		_ = json.Unmarshal(b, &out)
		return out.Asset
	}

	esH, esP := parseHostPort(esMock.URL)
	nacH, nacP := parseHostPort(nacosMock.URL)
	conH, conP := parseHostPort(consulMock.URL)
	promH, promP := parseHostPort(promMock.URL)

	esDev := createAsset("es-dev", "elasticsearch", "dev", esH, esP, "", "", "")
	esProd := createAsset("es-prod", "elasticsearch", "prod", esH, esP, "", "", "")
	nacosDev := createAsset("nacos-dev", "nacos", "dev", nacH, nacP, "public", "nacos", "nacos")
	nacosProd := createAsset("nacos-prod", "nacos", "prod", nacH, nacP, "public", "nacos", "nacos")
	consulDev := createAsset("consul-dev", "consul", "dev", conH, conP, "", "", "secret-consul-token")
	promDev := createAsset("prom-dev", "prometheus", "dev", promH, promP, "", "", "")
	kafkaDev := createAsset("kafka-dev", "kafka", "dev", "127.0.0.1", 9092, "", "", "")
	kafkaProd := createAsset("kafka-prod", "kafka", "prod", "127.0.0.1", 9092, "", "", "")
	zkDev := createAsset("zk-dev", "zookeeper", "dev", "127.0.0.1", 2181, "/", "", "")
	neoDev := createAsset("neo-dev", "neo4j", "dev", "127.0.0.1", 7687, "neo4j", "", "")

	for _, a := range []db.Asset{esDev, esProd, nacosDev, nacosProd, consulDev, promDev, kafkaDev, kafkaProd, zkDev, neoDev} {
		r, b := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/users/"+userOut.User.ID+"/grants", boot.AccessToken, map[string]any{
			"assetId": a.ID, "databaseName": "*", "schemaName": "*", "accessMode": "write",
		})
		if r.StatusCode != 201 {
			t.Fatalf("grant failed (%d): %s", r.StatusCode, string(b))
		}
	}

	// 1. ES overview, mapping, search, dev doc_upsert + prod block + SSRF guard
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+esDev.ID+"/infra/inspect", devTok.AccessToken, map[string]any{"action": "overview"})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "es-mock") {
		t.Fatalf("ES overview failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+esDev.ID+"/infra/inspect", devTok.AccessToken, map[string]any{"action": "mapping", "index": "orders"})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "keyword") {
		t.Fatalf("ES mapping failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+esDev.ID+"/infra/inspect", devTok.AccessToken, map[string]any{
		"action": "rest", "method": "GET", "path": "http://169.254.169.254/latest",
	})
	if resp.StatusCode != 400 {
		t.Fatalf("expected 400 for SSRF REST path, got %d: %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+esProd.ID+"/infra/inspect", devTok.AccessToken, map[string]any{
		"action": "doc_upsert", "index": "orders", "docId": "1", "body": `{"status":"PAID"}`,
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 blocking ES prod write, got %d: %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+esDev.ID+"/infra/inspect", devTok.AccessToken, map[string]any{
		"action": "doc_upsert", "index": "orders", "docId": "99", "body": `{"status":"CREATED"}`,
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "updated") {
		t.Fatalf("ES dev doc_upsert failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 2. Nacos overview, history, dev publish + prod block
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+nacosDev.ID+"/infra/inspect", devTok.AccessToken, map[string]any{"action": "overview"})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "app.yaml") {
		t.Fatalf("Nacos overview failed (%d): %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+nacosProd.ID+"/infra/inspect", devTok.AccessToken, map[string]any{
		"action": "publish", "dataId": "app.yaml", "group": "DEFAULT_GROUP", "content": "x: 1",
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 blocking Nacos prod publish, got %d: %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+nacosDev.ID+"/infra/inspect", devTok.AccessToken, map[string]any{
		"action": "publish", "dataId": "app.yaml", "group": "DEFAULT_GROUP", "content": "server:\n  port: 9090\n", "configType": "yaml",
	})
	if resp.StatusCode != 200 {
		t.Fatalf("Nacos dev publish failed (%d): %s", resp.StatusCode, string(raw))
	}
	if !strings.Contains(nacosCfg, "9090") {
		t.Fatalf("expected Nacos mock config updated, got %q", nacosCfg)
	}

	// 3. Consul KV put & token header propagation
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+consulDev.ID+"/infra/inspect", devTok.AccessToken, map[string]any{
		"action": "put", "key": "app/flag", "value": "enabled",
	})
	if resp.StatusCode != 200 || consulTokenSaw != "secret-consul-token" || consulKV["app/flag"] != "enabled" {
		t.Fatalf("Consul put failed (%d) token=%q val=%q: %s", resp.StatusCode, consulTokenSaw, consulKV["app/flag"], string(raw))
	}

	// 4. Prometheus query_range
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/multimodal/"+promDev.ID+"/infra/inspect", devTok.AccessToken, map[string]any{
		"action": "query_range", "query": "up", "step": "60s",
	})
	if resp.StatusCode != 200 || !strings.Contains(string(raw), "matrix") {
		t.Fatalf("Prometheus query_range failed (%d): %s", resp.StatusCode, string(raw))
	}

	// 5. Worker-backed Kafka / ZooKeeper / Neo4j workbench queries & prod block
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+kafkaProd.ID+"/query", devTok.AccessToken, map[string]any{
		"sql": `{"operation":"publish","topic":"orders","value":"hello"}`,
	})
	if resp.StatusCode != 403 {
		t.Fatalf("expected 403 on prod Kafka publish, got %d: %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+kafkaDev.ID+"/query", devTok.AccessToken, map[string]any{
		"sql": `{"operation":"publish","topic":"orders","value":"hello;world"}`,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("expected 200 on dev Kafka publish, got %d: %s", resp.StatusCode, string(raw))
	}
	kafkaLogs, _ := st.ListAuditLogs(context.Background(), db.AuditFilter{AssetID: kafkaDev.ID, Limit: 5})
	if len(kafkaLogs) == 0 || kafkaLogs[0].OpKind != "mq" || kafkaLogs[0].OpAction != "mq_publish" {
		t.Fatalf("expected mq_publish audit log, got %+v", kafkaLogs)
	}

	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+neoDev.ID+"/query", devTok.AccessToken, map[string]any{
		"database": "neo4j",
		"sql":      `CREATE (n:Order {id: 1}) RETURN n`,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("expected 200 on dev Neo4j write, got %d: %s", resp.StatusCode, string(raw))
	}
	resp, raw = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/workbench/"+zkDev.ID+"/query", devTok.AccessToken, map[string]any{
		"database": "/",
		"sql":      `{"operation":"children","path":"/"}`,
	})
	if resp.StatusCode != 200 {
		t.Fatalf("expected 200 on ZK children read, got %d: %s", resp.StatusCode, string(raw))
	}

	// 6. End-to-end non-SQL ticket Submit -> Approve -> Execute (both Kafka worker & ES HTTP action)
	submitApproveExecute := func(asset db.Asset, title, payloadCmd string) {
		r, b := doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets", devTok.AccessToken, map[string]any{
			"ticketKind": "sql_change",
			"projectId":  projOut.Project.ID,
			"assetId":    asset.ID,
			"title":      title,
			"payload": map[string]any{
				"database": asset.DBName,
				"sql":      payloadCmd,
			},
		})
		if r.StatusCode != 201 {
			t.Fatalf("submit ticket %s failed (%d): %s", title, r.StatusCode, string(b))
		}
		var subOut struct {
			Ticket db.Ticket `json:"ticket"`
		}
		_ = json.Unmarshal(b, &subOut)
		r, b = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+subOut.Ticket.ID+"/approve", boot.AccessToken, map[string]any{
			"decision": "approve", "remark": "ok",
		})
		if r.StatusCode != 200 {
			t.Fatalf("approve ticket %s failed (%d): %s", title, r.StatusCode, string(b))
		}
		r, b = doJSON(t, client, http.MethodPost, ts.URL+"/api/v1/tickets/"+subOut.Ticket.ID+"/execute", boot.AccessToken, map[string]any{})
		if r.StatusCode != 200 {
			t.Fatalf("execute ticket %s failed (%d): %s", title, r.StatusCode, string(b))
		}
		var execOut struct {
			Ticket db.Ticket `json:"ticket"`
		}
		_ = json.Unmarshal(b, &execOut)
		if execOut.Ticket.TicketState != "succeeded" {
			t.Fatalf("expected ticket %s succeeded, got %s (%s)", title, execOut.Ticket.TicketState, string(execOut.Ticket.ExecLogJSON))
		}
	}

	submitApproveExecute(kafkaProd, "Kafka prod publish", `{"operation":"publish","topic":"orders","value":"a;b;c"}`)
	workerMu.Lock()
	lastQuery := workerQueries[len(workerQueries)-1]
	workerMu.Unlock()
	if !lastQuery.TicketExec || lastQuery.SQL != `{"operation":"publish","topic":"orders","value":"a;b;c"}` {
		t.Fatalf("Kafka ticket command must not split on semicolons and must run with TicketExec=true, got %+v", lastQuery)
	}

	submitApproveExecute(esProd, "ES prod doc upsert", `{"__quesailAction":"es_doc_upsert","index":"orders","docId":"77","body":{"status":"APPROVED"}}`)
	mu.Lock()
	savedDoc := esDocs["77"]
	mu.Unlock()
	if !strings.Contains(savedDoc, "APPROVED") {
		t.Fatalf("expected ES mock doc 77 updated by ticket execution, got %q", savedDoc)
	}
}
