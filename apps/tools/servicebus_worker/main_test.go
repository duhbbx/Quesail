package main

import (
	"crypto/rand"
	"crypto/rsa"
	"crypto/x509"
	"encoding/pem"
	"math/big"
	"strings"
	"testing"
	"time"

	"github.com/Azure/azure-sdk-for-go/sdk/azcore/policy"
)

func policyRequestOptions(scope string) policy.TokenRequestOptions {
	return policy.TokenRequestOptions{Scopes: []string{scope}}
}

func TestTokenCredentialAndValidate(t *testing.T) {
	cred := tokenCredential{value: "tok-123"}
	tok, err := cred.GetToken(t.Context(), policyRequestOptions("https://servicebus.azure.net/.default"))
	if err != nil || tok.Token != "tok-123" {
		t.Fatalf("unexpected token result: %+v err=%v", tok, err)
	}
	if _, err := cred.GetToken(t.Context(), policyRequestOptions("https://servicebus.azure.net//.default")); err != nil {
		t.Fatalf("expected double-slash scope accepted: %v", err)
	}
	if _, err := cred.GetToken(t.Context(), policyRequestOptions("https://evil.example/.default")); err == nil {
		t.Fatalf("expected audience rejection")
	}

	validPublish := command{
		Operation: "publish",
		Host:      "my-bus-1.servicebus.windows.net",
		Token:     "tok",
		Queue:     "orders.q",
		MessageID: "msg-1",
		Count:     10,
		MaxCell:   1024,
		Seconds:   5,
	}
	if err := validate(validPublish); err != nil {
		t.Fatalf("unexpected publish validation error: %v", err)
	}
	validSub := command{
		Operation:    "peek",
		Host:         "my-bus-1.servicebus.chinacloudapi.cn",
		Token:        "tok",
		Topic:        "events",
		Subscription: "sub-1",
		Count:        1,
		MaxCell:      1,
		Seconds:      1,
	}
	if err := validate(validSub); err != nil {
		t.Fatalf("unexpected sub peek validation error: %v", err)
	}

	invalidCases := []struct {
		name string
		mut  func(c *command)
	}{
		{"badHost", func(c *command) { c.Host = "evil.com" }},
		{"emptyToken", func(c *command) { c.Token = "" }},
		{"badCount", func(c *command) { c.Count = 101 }},
		{"badMaxCell", func(c *command) { c.MaxCell = 0 }},
		{"badSeconds", func(c *command) { c.Seconds = 61 }},
		{"publishBoth", func(c *command) { c.Topic = "t" }},
		{"publishNeither", func(c *command) { c.Queue = "" }},
		{"publishNoMsgId", func(c *command) { c.MessageID = "" }},
		{"peekQueueWithSub", func(c *command) { c.Operation = "peek"; c.Subscription = "s" }},
		{"followMissingSub", func(c *command) { c.Operation = "follow"; c.Queue = ""; c.Topic = "t" }},
		{"unsupportedOp", func(c *command) { c.Operation = "purge" }},
	}
	for _, tc := range invalidCases {
		c := validPublish
		tc.mut(&c)
		if err := validate(c); err == nil {
			t.Fatalf("case %s: expected validation error", tc.name)
		}
	}
}

func TestPerformOfflineBranches(t *testing.T) {
	if res := perform(command{Operation: "nope"}); res.Error == "" {
		t.Fatalf("expected validation error from perform")
	}

	if res := perform(command{
		Operation: "publish",
		Host:      "my-bus-1.servicebus.windows.net",
		Token:     "tok",
		Queue:     "orders",
		MessageID: "m1",
		Count:     1,
		MaxCell:   1024,
		Seconds:   1,
		CA:        "not-a-cert",
	}); !strings.Contains(res.Error, "CA") {
		t.Fatalf("expected invalid CA error, got %q", res.Error)
	}

	key, err := rsa.GenerateKey(rand.Reader, 2048)
	if err != nil {
		t.Fatal(err)
	}
	tmpl := x509.Certificate{SerialNumber: big.NewInt(1), NotAfter: time.Now().Add(time.Hour)}
	der, err := x509.CreateCertificate(rand.Reader, &tmpl, &tmpl, &key.PublicKey, key)
	if err != nil {
		t.Fatal(err)
	}
	caPEM := string(pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: der}))

	res := perform(command{
		Operation: "publish",
		Host:      "my-bus-1.servicebus.windows.net",
		Token:     "tok",
		Queue:     "orders",
		MessageID: "m1",
		Body:      "!!!not-base64!!!",
		Count:     1,
		MaxCell:   1024,
		Seconds:   1,
		CA:        caPEM,
	})
	if res.Error == "" {
		t.Fatalf("expected invalid message body error")
	}
}
