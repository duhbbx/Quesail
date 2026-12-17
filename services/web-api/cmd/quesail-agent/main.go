// Command quesail-agent runs an outbound WebSocket reverse-tunnel daemon for intranet subnets
// so the Quesail control plane can reach private databases and SSH hosts without inbound firewall holes.
package main

import (
	"context"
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
	ver := flag.String("version", "0.62.0-agent", "Agent version reported to hub")
	flag.Parse()

	if strings.TrimSpace(*token) == "" {
		log.Fatal("missing required --token or QUESAIL_AGENT_TOKEN")
	}

	ctx, stop := signal.NotifyContext(context.Background(), syscall.SIGINT, syscall.SIGTERM)
	defer stop()

	log.Printf("starting quesail-agent connecting to %s (zone=%s)", *serverURL, *zoneID)
	client := &edgeagent.Client{
		ServerWSURL: *serverURL,
		Token:       strings.TrimSpace(*token),
		ZoneID:      strings.TrimSpace(*zoneID),
		AgentVer:    *ver,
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
