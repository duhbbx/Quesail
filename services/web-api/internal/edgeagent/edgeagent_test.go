package edgeagent

import (
	"context"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"

	"github.com/gorilla/websocket"
	"github.com/quesail/quesail/services/web-api/internal/db"
)

func TestEdgeAgentReverseTunnelEchoAndProbe(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	st, err := db.Open(ctx, "sqlite", filepath.Join(t.TempDir(), "edge.db"))
	if err != nil {
		t.Fatalf("open db: %v", err)
	}
	defer st.Close()

	rawTok, err := GenerateRandomToken("qsa_")
	if err != nil {
		t.Fatalf("generate token: %v", err)
	}
	agent, err := st.CreateEdgeAgent(ctx, db.EdgeAgent{
		AgentName: "prod-vpc-agent-1",
		ZoneID:    "zone-prod-bj",
		TokenHash: HashToken(rawTok),
	})
	if err != nil {
		t.Fatalf("create edge agent: %v", err)
	}

	// Start a mock intranet TCP echo server that the hub will reach through the agent tunnel.
	echoLn, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("listen echo: %v", err)
	}
	defer echoLn.Close()
	go func() {
		for {
			c, aErr := echoLn.Accept()
			if aErr != nil {
				return
			}
			go func(conn net.Conn) {
				defer conn.Close()
				_, _ = io.Copy(conn, conn)
			}(c)
		}
	}()
	echoHost, echoPortStr, _ := net.SplitHostPort(echoLn.Addr().String())
	echoPort, _ := strconv.Atoi(echoPortStr)

	hub := NewHub(st, nil)
	upgrader := websocket.Upgrader{CheckOrigin: func(r *http.Request) bool { return true }}
	wsSrv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		authHdr := strings.TrimPrefix(r.Header.Get("Authorization"), "Bearer ")
		ag, gErr := st.GetEdgeAgentByTokenHash(r.Context(), HashToken(authHdr))
		if gErr != nil {
			w.WriteHeader(http.StatusUnauthorized)
			return
		}
		ws, uErr := upgrader.Upgrade(w, r, nil)
		if uErr != nil {
			return
		}
		hub.ServeAgent(ctx, ag, ws, r.RemoteAddr)
	}))
	defer wsSrv.Close()

	wsURL := "ws" + strings.TrimPrefix(wsSrv.URL, "http")
	client := &Client{
		ServerWSURL: wsURL,
		Token:       rawTok,
		ZoneID:      "zone-prod-bj",
		AgentVer:    "0.62.0-test",
	}
	go func() {
		_ = client.ConnectOnce(ctx)
	}()

	// Wait until agent registers as online in hub.
	deadline := time.Now().Add(3 * time.Second)
	for time.Now().Before(deadline) {
		if snap := hub.SnapshotByAgent(); snap[agent.ID].Online {
			break
		}
		time.Sleep(25 * time.Millisecond)
	}
	if !hub.SnapshotByAgent()[agent.ID].Online {
		t.Fatalf("agent did not register online within timeout")
	}

	ok, _, probeErr := hub.ProbeZone(ctx, "zone-prod-bj", echoHost, echoPort)
	if !ok {
		t.Fatalf("ProbeZone failed: %s", probeErr)
	}

	tunConn, err := hub.DialZone(ctx, "zone-prod-bj", echoHost, echoPort)
	if err != nil {
		t.Fatalf("DialZone failed: %v", err)
	}
	defer tunConn.Close()

	payload := []byte("HELLO_EDGE_TUNNEL_FRAME")
	if _, err := tunConn.Write(payload); err != nil {
		t.Fatalf("tunnel write: %v", err)
	}
	_ = tunConn.SetReadDeadline(time.Now().Add(2 * time.Second))
	buf := make([]byte, len(payload))
	if _, err := io.ReadFull(tunConn, buf); err != nil {
		t.Fatalf("tunnel read: %v", err)
	}
	if string(buf) != string(payload) {
		t.Fatalf("echo mismatch: got %q want %q", string(buf), string(payload))
	}
}
