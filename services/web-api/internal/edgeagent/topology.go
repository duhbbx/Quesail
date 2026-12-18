package edgeagent

import (
	"context"
	"crypto/tls"
	"crypto/x509"
	"fmt"
	"net"
	"os"
	"strings"
	"sync"
	"time"
)

// ZoneNodeStatus summarizes real-time health and mTLS/multi-hop metadata for one Edge Agent node.
type ZoneNodeStatus struct {
	AgentID       string `json:"agentId"`
	AgentName     string `json:"agentName"`
	ZoneID        string `json:"zoneId"`
	ParentZone    string `json:"parentZone,omitempty"`
	MTLSEnabled   bool   `json:"mtlsEnabled"`
	HealthState   string `json:"healthState"` // healthy | degraded | unhealthy
	ActiveTunnels int    `json:"activeTunnels"`
	LastHeartbeat int64  `json:"lastHeartbeatMs"`
	Failures      int    `json:"failures"`
}

// FailoverHop describes one attempt during zone multi-node failover dialing.
type FailoverHop struct {
	ZoneID    string `json:"zoneId"`
	AgentID   string `json:"agentId,omitempty"`
	OK        bool   `json:"ok"`
	LatencyMs int64  `json:"latencyMs"`
	Error     string `json:"error,omitempty"`
}

var (
	failoverMu       sync.Mutex
	agentFailureMap  = make(map[string]int)
	agentLastHBMap   = make(map[string]int64)
	agentParentMap   = make(map[string]string)
	agentMTLSMap     = make(map[string]bool)
)

// RecordAgentMetadata updates optional mTLS / parent-zone / heartbeat metadata for topology rendering.
func RecordAgentMetadata(agentID, parentZone string, mtls bool) {
	failoverMu.Lock()
	defer failoverMu.Unlock()
	if parentZone != "" {
		agentParentMap[agentID] = parentZone
	}
	if mtls {
		agentMTLSMap[agentID] = true
	}
	agentLastHBMap[agentID] = time.Now().UnixMilli()
}

func recordDialOutcome(agentID string, ok bool) {
	failoverMu.Lock()
	defer failoverMu.Unlock()
	if ok {
		agentFailureMap[agentID] = 0
		agentLastHBMap[agentID] = time.Now().UnixMilli()
		return
	}
	agentFailureMap[agentID]++
}

// BuildClientMTLSConfig loads client cert+key and CA bundle for outbound WSS mTLS verification.
func BuildClientMTLSConfig(certFile, keyFile, caFile string) (*tls.Config, error) {
	cert, err := tls.LoadX509KeyPair(certFile, keyFile)
	if err != nil {
		return nil, fmt.Errorf("load mTLS client keypair: %w", err)
	}
	cfg := &tls.Config{
		Certificates: []tls.Certificate{cert},
		MinVersion:   tls.VersionTLS12,
	}
	if strings.TrimSpace(caFile) != "" {
		caPEM, rErr := os.ReadFile(caFile)
		if rErr != nil {
			return nil, fmt.Errorf("read mTLS CA bundle: %w", rErr)
		}
		pool := x509.NewCertPool()
		if !pool.AppendCertsFromPEM(caPEM) {
			return nil, fmt.Errorf("invalid CA PEM in %s", caFile)
		}
		cfg.RootCAs = pool
	}
	return cfg, nil
}

// TopologyNodes returns live connected nodes across all zones with health & failover metrics.
func (h *Hub) TopologyNodes() []ZoneNodeStatus {
	if h == nil {
		return nil
	}
	h.mu.RLock()
	defer h.mu.RUnlock()
	failoverMu.Lock()
	defer failoverMu.Unlock()

	out := make([]ZoneNodeStatus, 0, len(h.byAgent))
	for id, sess := range h.byAgent {
		fails := agentFailureMap[id]
		state := "healthy"
		if fails >= 3 {
			state = "unhealthy"
		} else if fails > 0 {
			state = "degraded"
		}
		out = append(out, ZoneNodeStatus{
			AgentID:       id,
			AgentName:     sess.agent.AgentName,
			ZoneID:        sess.agent.ZoneID,
			ParentZone:    agentParentMap[id],
			MTLSEnabled:   agentMTLSMap[id],
			HealthState:   state,
			ActiveTunnels: sess.activeTunnelCount(),
			LastHeartbeat: agentLastHBMap[id],
			Failures:      fails,
		})
	}
	return out
}

// DialZoneWithFailover tries healthy online agents in the primary zone, then optional fallback zones, recording hop traces.
func (h *Hub) DialZoneWithFailover(ctx context.Context, zones []string, targetHost string, targetPort int) (net.Conn, []FailoverHop, error) {
	if h == nil {
		return nil, nil, fmt.Errorf("edge hub unavailable")
	}
	var hops []FailoverHop
	var lastErr error
	for _, rawZone := range zones {
		z := strings.TrimSpace(rawZone)
		if z == "" {
			continue
		}
		h.mu.RLock()
		candidates := append([]*agentConnSession(nil), h.byZone[z]...)
		h.mu.RUnlock()
		if len(candidates) == 0 {
			hops = append(hops, FailoverHop{ZoneID: z, OK: false, Error: "网域内无在线节点"})
			continue
		}
		for _, sess := range candidates {
			t0 := time.Now()
			conn, err := h.dialThroughSession(ctx, sess, targetHost, targetPort)
			lat := time.Since(t0).Milliseconds()
			if err == nil {
				recordDialOutcome(sess.agent.ID, true)
				hops = append(hops, FailoverHop{ZoneID: z, AgentID: sess.agent.ID, OK: true, LatencyMs: lat})
				return conn, hops, nil
			}
			recordDialOutcome(sess.agent.ID, false)
			lastErr = err
			hops = append(hops, FailoverHop{ZoneID: z, AgentID: sess.agent.ID, OK: false, LatencyMs: lat, Error: err.Error()})
		}
	}
	if lastErr == nil {
		lastErr = fmt.Errorf("所有网域均未命中可用的 Edge Agent")
	}
	return nil, hops, lastErr
}
