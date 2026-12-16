package sshproxy

import (
	"context"
	"encoding/json"
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestServerProbeCommandsAndMockParse(t *testing.T) {
	kinds := []string{"processes", "systemd", "docker", "nginx", "frp", "dns", "firewall", "python"}
	for _, k := range kinds {
		cmd, err := serverProbeCommand(k)
		if err != nil || cmd == "" {
			t.Fatalf("expected valid probe command for %s, got err=%v", k, err)
		}
	}
	if _, err := serverProbeCommand("unknown"); err == nil {
		t.Fatalf("expected error on unknown server-ops kind")
	}

	mockW := &worker.MockClient{
		ServerOpsParseFn: func(_ context.Context, p worker.ServerOpsParseParams) (worker.ServerOpsParseResult, error) {
			return worker.ServerOpsParseResult{Kind: p.Kind, Items: json.RawMessage(`[{"pid":"1"}]`)}, nil
		},
	}
	res, err := mockW.ServerOpsParse(context.Background(), worker.ServerOpsParseParams{Kind: "processes", RawOutput: "root 1 ..."})
	if err != nil || res.Kind != "processes" {
		t.Fatalf("unexpected parse result: %+v err=%v", res, err)
	}
}
