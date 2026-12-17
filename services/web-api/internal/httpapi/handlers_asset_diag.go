package httpapi

import (
	"context"
	"fmt"
	"net"
	"net/http"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/drivers"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

// AssetDiagnosticResult captures unified driver, DNS, TCP ping, and live connection checks for an asset.
type AssetDiagnosticResult struct {
	AssetID       string                  `json:"assetId"`
	CheckedAtMs   int64                   `json:"checkedAtMs"`
	Driver        drivers.AssetDriverInfo `json:"driver"`
	DNSStatus     string                  `json:"dnsStatus"` // ok | ip_literal | local | failed
	DNSResolved   []string                `json:"dnsResolved,omitempty"`
	DNSLatencyMs  int64                   `json:"dnsLatencyMs,omitempty"`
	DNSError      string                  `json:"dnsError,omitempty"`
	PingOK        bool                    `json:"pingOk"`
	PingMethod    string                  `json:"pingMethod"` // tcp | local | skipped
	PingLatencyMs int64                   `json:"pingLatencyMs,omitempty"`
	PingError     string                  `json:"pingError,omitempty"`
	ConnTested    bool                    `json:"connTested"`
	ConnOK        bool                    `json:"connOk"`
	ConnLatencyMs int64                   `json:"connLatencyMs,omitempty"`
	ConnMessage   string                  `json:"connMessage,omitempty"`
	ServerVersion string                  `json:"serverVersion,omitempty"`

	// Backward-compatible summary fields used by existing clients
	OK        bool   `json:"ok"`
	Message   string `json:"message"`
	LatencyMs int64  `json:"latencyMs,omitempty"`
}

func defaultPortForAsset(assetKind, driverKey string) int {
	if strings.EqualFold(assetKind, "ssh") || strings.EqualFold(driverKey, "ssh") {
		return 22
	}
	switch drivers.NormalizeDriverKey(driverKey) {
	case "postgresql", "vastbase", "highgo", "opengauss", "gaussdb", "kingbase":
		return 5432
	case "mysql", "mariadb", "tidb", "doris", "starrocks":
		return 3306
	case "oceanbase", "oceanbase-oracle":
		return 2881
	case "oracle":
		return 1521
	case "sqlserver":
		return 1433
	case "dameng":
		return 5236
	case "redis":
		return 6379
	case "mongodb":
		return 27017
	case "elasticsearch":
		return 9200
	case "clickhouse":
		return 8123
	case "db2":
		return 50000
	case "yashandb":
		return 1688
	case "kafka":
		return 9092
	case "zookeeper":
		return 2181
	case "nacos":
		return 8848
	case "consul":
		return 8500
	default:
		return 0
	}
}

func isLocalFileAsset(asset db.Asset) bool {
	norm := drivers.NormalizeDriverKey(asset.DriverKey)
	if norm == "sqlite" || norm == "duckdb" || norm == "access" {
		return true
	}
	host := strings.TrimSpace(asset.Host)
	return asset.AssetKind == "database" && host == "" && strings.TrimSpace(asset.DBName) != ""
}

func (s *Server) runAssetDiagnostics(ctx context.Context, asset db.Asset, p *rbac.Principal, includeConnTest bool) AssetDiagnosticResult {
	res := AssetDiagnosticResult{
		AssetID:     asset.ID,
		CheckedAtMs: time.Now().UnixMilli(),
		Driver:      drivers.InspectDriverForAsset(s.cfg.DriversDir, asset.AssetKind, asset.DriverKey),
		ConnTested:  includeConnTest,
	}
	hideEndpoint := asset.HideEndpoint && !rbac.CanManageAllAssets(p)

	if isLocalFileAsset(asset) {
		res.DNSStatus = "local"
		res.PingMethod = "local"
		res.PingOK = true
	} else {
		host := strings.TrimSpace(asset.Host)
		if host == "" {
			res.DNSStatus = "failed"
			res.DNSError = "未配置主机地址"
			res.PingMethod = "tcp"
			res.PingOK = false
			res.PingError = "未配置主机地址"
		} else {
			var dialTargets []string
			if ip := net.ParseIP(host); ip != nil {
				res.DNSStatus = "ip_literal"
				if !hideEndpoint {
					res.DNSResolved = []string{ip.String()}
				}
				dialTargets = []string{ip.String()}
			} else {
				dnsStart := time.Now()
				dnsCtx, dnsCancel := context.WithTimeout(ctx, 3*time.Second)
				addrs, err := net.DefaultResolver.LookupHost(dnsCtx, host)
				dnsCancel()
				res.DNSLatencyMs = time.Since(dnsStart).Milliseconds()
				if err != nil || len(addrs) == 0 {
					res.DNSStatus = "failed"
					if err != nil {
						res.DNSError = err.Error()
					} else {
						res.DNSError = "DNS 解析未返回任何 IP 地址"
					}
					if hideEndpoint {
						res.DNSError = "主机域名解析失败"
					}
					res.PingMethod = "tcp"
					res.PingOK = false
					res.PingError = "因 DNS 解析失败跳过端口探测"
				} else {
					res.DNSStatus = "ok"
					if !hideEndpoint {
						res.DNSResolved = addrs
					}
					dialTargets = addrs
				}
			}

			if len(dialTargets) > 0 {
				port := asset.Port
				if port <= 0 {
					port = defaultPortForAsset(asset.AssetKind, asset.DriverKey)
				}
				res.PingMethod = "tcp"
				if port <= 0 {
					res.PingMethod = "skipped"
					res.PingOK = false
					res.PingError = "未配置有效端口，无法执行 TCP 连通性探测"
				} else if strings.TrimSpace(asset.NetworkZoneID) != "" && s.edgeHub != nil {
					res.PingMethod = "edge_tunnel:" + strings.TrimSpace(asset.NetworkZoneID)
					edgeOK, edgeLat, edgeErr := s.edgeHub.ProbeZone(ctx, strings.TrimSpace(asset.NetworkZoneID), host, port)
					res.PingOK = edgeOK
					res.PingLatencyMs = edgeLat
					if !edgeOK {
						res.PingError = edgeErr
						if hideEndpoint {
							res.PingError = "通过 Edge Agent 探测目标网络不可达"
						}
					}
				} else {
					pingStart := time.Now()
					dialer := net.Dialer{Timeout: 3 * time.Second}
					var lastErr error
					for i, targetIP := range dialTargets {
						if i >= 4 {
							break
						}
						attemptStart := time.Now()
						conn, err := dialer.DialContext(ctx, "tcp", net.JoinHostPort(targetIP, strconv.Itoa(port)))
						if err == nil {
							_ = conn.Close()
							res.PingOK = true
							res.PingLatencyMs = time.Since(attemptStart).Milliseconds()
							lastErr = nil
							break
						}
						lastErr = err
					}
					if !res.PingOK && lastErr != nil {
						res.PingLatencyMs = time.Since(pingStart).Milliseconds()
						res.PingError = lastErr.Error()
						if hideEndpoint {
							res.PingError = "目标网络端口不可达"
						}
					}
				}
			}
		}
	}

	if !includeConnTest {
		res.OK = res.Driver.HasDriver && res.PingOK && res.DNSStatus != "failed"
		switch {
		case !res.Driver.HasDriver:
			res.Message = firstString(res.Driver.Message, "缺少所需数据库驱动")
		case res.DNSStatus == "failed":
			res.Message = firstString(res.DNSError, "DNS 解析失败")
		case !res.PingOK:
			res.Message = firstString(res.PingError, "网络端口 Ping 不通")
		default:
			res.Message = fmt.Sprintf("驱动就绪 · 网络探测可达 (%dms)", res.PingLatencyMs)
		}
		res.LatencyMs = res.PingLatencyMs
		s.assetDiagCache.Store(asset.ID, res)
		return res
	}

	// Live connection test
	connStart := time.Now()
	if asset.AssetKind == "ssh" || drivers.NormalizeDriverKey(asset.DriverKey) == "ssh" {
		if s.ssh == nil {
			res.ConnOK = false
			res.ConnMessage = "SSH 服务未初始化"
		} else {
			client, err := s.ssh.DialSSH(asset)
			res.ConnLatencyMs = time.Since(connStart).Milliseconds()
			if err != nil {
				res.ConnOK = false
				if hideEndpoint {
					if !asset.HasSecret {
						res.ConnMessage = "该 SSH 主机尚未配置密码或私钥，请联系管理员在资产管理中补充凭据"
					} else {
						res.ConnMessage = "SSH 握手或鉴权失败"
					}
				} else {
					res.ConnMessage = err.Error()
				}
			} else {
				res.ServerVersion = string(client.ServerVersion())
				_ = client.Close()
				res.ConnOK = true
				res.ConnMessage = "SSH 连通性验证成功"
			}
		}
	} else if !res.Driver.HasDriver {
		res.ConnOK = false
		res.ConnMessage = firstString(res.Driver.Message, "未检测到可用数据库驱动，请先在驱动管理中安装或上传驱动")
	} else if s.worker == nil {
		res.ConnOK = false
		res.ConnMessage = "C++ Worker 实例未连接"
	} else {
		prof, err := s.inspection.BuildWorkerProfile(asset)
		if err != nil {
			res.ConnOK = false
			res.ConnMessage = "解密数据源凭据失败: " + err.Error()
		} else {
			testCtx, testCancel := context.WithTimeout(ctx, 12*time.Second)
			_, err = s.worker.Schema(testCtx, worker.SchemaParams{
				RequestID:    db.NewUUIDv7(),
				TenantUserID: p.User.ID,
				Profile:      prof,
				Database:     asset.DBName,
			})
			testCancel()
			res.ConnLatencyMs = time.Since(connStart).Milliseconds()
			if err != nil {
				res.ConnOK = false
				if hideEndpoint {
					if !asset.HasSecret && !isLocalFileAsset(asset) {
						res.ConnMessage = "该连接尚未保存数据库密码，请联系管理员在资产管理中补充密码"
					} else {
						res.ConnMessage = "数据库连接验证失败（详情已受隐私保护）"
					}
				} else {
					res.ConnMessage = enrichWorkerError(asset, err)
				}
			} else {
				res.ConnOK = true
				res.ConnMessage = "数据库连通性验证成功"
			}
		}
	}

	res.OK = res.ConnOK
	res.Message = res.ConnMessage
	res.LatencyMs = res.ConnLatencyMs
	if res.LatencyMs == 0 {
		res.LatencyMs = res.PingLatencyMs
	}
	s.assetDiagCache.Store(asset.ID, res)
	return res
}

func (s *Server) handleTestAsset(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	res := s.runAssetDiagnostics(r.Context(), asset, p, true)
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleProbeAsset(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	res := s.runAssetDiagnostics(r.Context(), asset, p, false)
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleBatchProbeAssets(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	var req struct {
		AssetIDs        []string `json:"assetIds"`
		IncludeConnTest bool     `json:"includeConnTest"`
	}
	_ = decodeJSON(r, &req)

	var assets []db.Asset
	var err error
	if len(req.AssetIDs) > 0 {
		assets, err = s.store.ListAssetsByIDs(r.Context(), req.AssetIDs, "")
	} else {
		assets, err = s.store.ListAssets(r.Context(), nil, "")
	}
	if err != nil {
		writeError(w, http.StatusInternalServerError, "query_failed", err.Error())
		return
	}
	if len(assets) > 200 {
		assets = assets[:200]
	}

	results := make(map[string]AssetDiagnosticResult, len(assets))
	var mu sync.Mutex
	var wg sync.WaitGroup
	sem := make(chan struct{}, 8)

	for _, asset := range assets {
		a := asset
		wg.Add(1)
		sem <- struct{}{}
		go func() {
			defer wg.Done()
			defer func() { <-sem }()
			diag := s.runAssetDiagnostics(r.Context(), a, p, req.IncludeConnTest)
			mu.Lock()
			results[a.ID] = diag
			mu.Unlock()
		}()
	}
	wg.Wait()

	writeJSON(w, http.StatusOK, map[string]any{
		"items": results,
	})
}
