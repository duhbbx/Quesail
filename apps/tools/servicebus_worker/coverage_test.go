package main

import (
	"bytes"
	"encoding/base64"
	"encoding/json"
	"os"
	"strings"
	"testing"
)

func runMainWithIO(t *testing.T, args []string, stdin string) []string {
	t.Helper()
	origArgs, origIn, origOut := os.Args, os.Stdin, os.Stdout
	defer func() {
		os.Args, os.Stdin, os.Stdout = origArgs, origIn, origOut
	}()

	inR, inW, err := os.Pipe()
	if err != nil {
		t.Fatal(err)
	}
	outR, outW, err := os.Pipe()
	if err != nil {
		_ = inR.Close()
		_ = inW.Close()
		t.Fatal(err)
	}

	if _, err := inW.WriteString(stdin); err != nil {
		t.Fatal(err)
	}
	_ = inW.Close()

	os.Args = args
	os.Stdin = inR
	os.Stdout = outW

	done := make(chan []byte, 1)
	go func() {
		var buf bytes.Buffer
		_, _ = buf.ReadFrom(outR)
		done <- buf.Bytes()
	}()

	main()
	_ = outW.Close()
	_ = inR.Close()
	raw := <-done
	_ = outR.Close()

	trimmed := strings.TrimSpace(string(raw))
	if trimmed == "" {
		return nil
	}
	return strings.Split(trimmed, "\n")
}

func TestTokenCredentialScopeErrors(t *testing.T) {
	cred := tokenCredential{value: "tok"}
	if _, err := cred.GetToken(t.Context(), policyRequestOptions("https://servicebus.azure.net/.default")); err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	emptyScopes := policyRequestOptions("")
	emptyScopes.Scopes = nil
	if _, err := cred.GetToken(t.Context(), emptyScopes); err == nil {
		t.Fatalf("expected empty scopes error")
	}
	twoScopes := policyRequestOptions("")
	twoScopes.Scopes = []string{
		"https://servicebus.azure.net/.default",
		"https://servicebus.azure.net//.default",
	}
	if _, err := cred.GetToken(t.Context(), twoScopes); err == nil {
		t.Fatalf("expected multi-scope rejection")
	}
}

func TestValidateBoundariesAndAllClouds(t *testing.T) {
	validClouds := []string{
		"my-bus-1.servicebus.windows.net",
		"my-bus-1.servicebus.chinacloudapi.cn",
		"my-bus-1.servicebus.usgovcloudapi.net",
	}
	for _, host := range validClouds {
		c := command{
			Operation: "publish",
			Host:      host,
			Token:     "tok",
			Topic:     strings.Repeat("t", 260),
			MessageID: strings.Repeat("m", 128),
			SessionID: strings.Repeat("s", 128),
			Count:     100,
			MaxCell:   1048576,
			Seconds:   60,
		}
		if err := validate(c); err != nil {
			t.Fatalf("expected valid cloud %q boundary command, got %v", host, err)
		}
	}

	base := command{
		Operation:    "peek",
		Host:         "my-bus-1.servicebus.windows.net",
		Token:        "tok",
		Queue:        "orders",
		MessageID:    "m1",
		FromSequence: "0",
		Count:        1,
		MaxCell:      1024,
		Seconds:      1,
	}
	if err := validate(base); err != nil {
		t.Fatalf("expected valid queue peek, got %v", err)
	}
	followQ := base
	followQ.Operation = "follow"
	if err := validate(followQ); err != nil {
		t.Fatalf("expected valid queue follow, got %v", err)
	}

	invalid := []struct {
		name string
		mut  func(*command)
	}{
		{"hostTooShort", func(c *command) { c.Host = "abcd.servicebus.windows.net" }},
		{"hostLeadingDash", func(c *command) { c.Host = "-abcde.servicebus.windows.net" }},
		{"hostUppercase", func(c *command) { c.Host = "My-Bus-1.servicebus.windows.net" }},
		{"tokenTooLong", func(c *command) { c.Token = strings.Repeat("t", 16385) }},
		{"countZero", func(c *command) { c.Count = 0 }},
		{"maxCellTooLarge", func(c *command) { c.MaxCell = 1048577 }},
		{"secondsZero", func(c *command) { c.Seconds = 0 }},
		{"publishBadQueue", func(c *command) { c.Operation = "publish"; c.Queue = ".bad" }},
		{"publishBadTopic", func(c *command) { c.Operation = "publish"; c.Queue = ""; c.Topic = "-bad" }},
		{"publishWithSub", func(c *command) { c.Operation = "publish"; c.Subscription = "sub" }},
		{"publishMsgIdTooLong", func(c *command) { c.Operation = "publish"; c.MessageID = strings.Repeat("m", 129) }},
		{"publishSessionTooLong", func(c *command) { c.Operation = "publish"; c.SessionID = strings.Repeat("s", 129) }},
		{"peekBadQueue", func(c *command) { c.Queue = strings.Repeat("q", 261) }},
		{"peekQueueAndTopic", func(c *command) { c.Topic = "events" }},
		{"peekBadTopic", func(c *command) { c.Queue = ""; c.Topic = ".t"; c.Subscription = "s" }},
		{"peekBadSub", func(c *command) { c.Queue = ""; c.Topic = "t"; c.Subscription = "-s" }},
	}
	for _, tc := range invalid {
		c := base
		tc.mut(&c)
		if err := validate(c); err == nil {
			t.Fatalf("case %s: expected validation error", tc.name)
		}
	}
}

func TestPerformOfflineSequenceAndBodyErrors(t *testing.T) {
	// Oversized decoded body (> 1 MiB) fails before any network dial
	oversized := base64.StdEncoding.EncodeToString(make([]byte, 1048577))
	res := perform(command{
		Operation: "publish",
		Host:      "my-bus-1.servicebus.windows.net",
		Token:     "tok",
		Queue:     "orders",
		MessageID: "m1",
		Body:      oversized,
		Count:     1,
		MaxCell:   1024,
		Seconds:   1,
	})
	if res.Error != "invalid message body" {
		t.Fatalf("expected invalid message body, got %#v", res)
	}

	// Peek/follow with invalid FromSequence fail cleanly after receiver creation (no dial)
	for _, seq := range []string{"", "not-num", "-1"} {
		r := perform(command{
			Operation:    "peek",
			Host:         "my-bus-1.servicebus.windows.net",
			Token:        "tok",
			Queue:        "orders",
			FromSequence: seq,
			Count:        1,
			MaxCell:      1024,
			Seconds:      1,
		})
		if r.Error != "invalid starting sequence number" {
			t.Fatalf("seq=%q expected invalid starting sequence number, got %#v", seq, r)
		}
	}

	rSub := perform(command{
		Operation:    "follow",
		Host:         "my-bus-1.servicebus.windows.net",
		Token:        "tok",
		Topic:        "events",
		Subscription: "sub-1",
		FromSequence: "-5",
		Count:        1,
		MaxCell:      1024,
		Seconds:      1,
	})
	if rSub.Error != "invalid starting sequence number" {
		t.Fatalf("subscription follow expected invalid starting sequence number, got %#v", rSub)
	}
}

func TestMainInfoAndOfflineProtocol(t *testing.T) {
	lines := runMainWithIO(t, []string{"servicebus_worker", "--info"}, "")
	if len(lines) != 1 {
		t.Fatalf("expected 1 info line, got %d: %#v", len(lines), lines)
	}
	var info map[string]any
	if err := json.Unmarshal([]byte(lines[0]), &info); err != nil {
		t.Fatalf("invalid info json: %v", err)
	}
	if info["worker"] != "servicebus" || info["protocolVersion"] != float64(1) {
		t.Fatalf("unexpected info payload: %#v", info)
	}
	if caps, ok := info["capabilities"].([]any); !ok || len(caps) != 3 {
		t.Fatalf("unexpected capabilities: %#v", info["capabilities"])
	}

	// Unknown JSON field rejected by DisallowUnknownFields
	bad := runMainWithIO(t, []string{"servicebus_worker"}, `{"operation":"peek","extraField":true}`)
	if len(bad) != 1 || !strings.Contains(bad[0], "invalid worker request") {
		t.Fatalf("expected unknown field rejection, got %#v", bad)
	}

	// Invalid JSON rejected
	badSyntax := runMainWithIO(t, []string{"servicebus_worker"}, `{bad`)
	if len(badSyntax) != 1 || !strings.Contains(badSyntax[0], "invalid worker request") {
		t.Fatalf("expected syntax error rejection, got %#v", badSyntax)
	}

	// Host lowercased before validate so error moves past namespace check to sequence check
	lowered := runMainWithIO(t, []string{"servicebus_worker"}, `{"Operation":"peek","Host":"MY-BUS-1.SERVICEBUS.WINDOWS.NET","Token":"tok","Queue":"orders","FromSequence":"bad","Count":1,"MaxCell":64,"Seconds":1}`)
	if len(lowered) != 1 || !strings.Contains(lowered[0], "invalid starting sequence number") {
		t.Fatalf("expected host lowercasing to pass validate, got %#v", lowered)
	}
}
