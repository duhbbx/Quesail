// Command quesail-agent runs an outbound WebSocket/mTLS reverse-tunnel daemon for intranet subnets
// so the Quesail control plane can reach private databases and SSH hosts without inbound firewall holes.
package main

import (
	"context"
	"crypto/tls"
	"flag"
	"log"
	"os"
	"os/signal"
	"strings"
	"syscall"

	"github.com/quesail/quesail/services/web-api/internal/edgeagent"
)

func main() {
	serverURL := flag.String("server", envOrDefault("QUESAIL_AGENT_SERVER", "ws://127.0.0.1:8080/api/v1/edge/connect"), "Quesail server WebSocket URL")
	token := flag.String("token", os.Getenv("QUESAIL_AGENT_TOKEN"), "Edge Agent bearer token")
	zoneID := flag.String("zone", os.Getenv("QUESAIL_AGENT_ZONE"), "Optional network zone label")
	parentZone := flag.String("parent-zone", os.Getenv("QUESAIL_AGENT_PARENT_ZONE"), "Optional upstream jump zone label")
	ver := flag.String("version", "0.62.0-agent", "Agent version reported to hub")
	hbSec := flag.Int("heartbeat-sec", 15, "Heartbeat interval in seconds")
	mtlsCert := flag.String("mtls-cert", os.Getenv("QUESAIL_AGENT_MTLS_CERT"), "Optional client mTLS certificate PEM path")
	mtlsKey := flag.String("mtls-key", os.Getenv("QUESAIL_AGENT_MTLS_KEY"), "Optional client mTLS private key PEM path")
	mtlsCA := flag.String("mtls-ca", os.Getenv("QUESAIL_AGENT_MTLS_CA"), "Optional custom CA PEM bundle path")
	flag.Parse()

	if strings.TrimSpace(*token) == "" {
		log.Fatal("missing required --token or QUESAIL_AGENT_TOKEN")
	}

	var tlsCfg *tls.Config
	if strings.TrimSpace(*mtlsCert) != "" && strings.TrimSpace(*mtlsKey) != "" {
		var err error
		tlsCfg, err = edgeagent.BuildClientMTLSConfig(strings.TrimSpace(*mtlsCert), strings.TrimSpace(*mtlsKey), strings.TrimSpace(*mtlsCA))
		if err != nil {
			log.Fatalf("mTLS configuration failed: %v", err)
		}
		log.Printf("edge-agent mTLS client certificate loaded")
	}

	ctx, stop := signal.NotifyContext(context.Background(), syscall.SIGINT, syscall.SIGTERM)
	defer stop()

	log.Printf("starting quesail-agent connecting to %s (zone=%s parentZone=%s)", *serverURL, *zoneID, *parentZone)
	client := &edgeagent.Client{
		ServerWSURL:  *serverURL,
		Token:        strings.TrimSpace(*token),
		ZoneID:       strings.TrimSpace(*zoneID),
		ParentZone:   strings.TrimSpace(*parentZone),
		AgentVer:     *ver,
		HeartbeatSec: *hbSec,
		TLSConfig:    tlsCfg,
	}
	client.Run(ctx)
	log.Println("quesail-agent exited cleanly")
}

func envOrDefault(k, def string) string {
	if v := strings.TrimSpace(os.Getenv(k)); v != "" {
		return v
	}
	return def
}
