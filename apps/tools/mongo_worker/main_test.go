package main

import (
	"strings"
	"testing"

	"go.mongodb.org/mongo-driver/v2/bson"
)

func TestBoundedUTF8AndFormatExtJSON(t *testing.T) {
	if got, trunc := boundedUTF8("abc", 0); got != "abc" || trunc {
		t.Fatalf("unexpected non-truncated result: %q %v", got, trunc)
	}
	clipped, truncated := boundedUTF8("你好Mongo", 4)
	if !truncated || clipped != "你" {
		t.Fatalf("unexpected clipped string: %q trunc=%v", clipped, truncated)
	}

	raw, err := bson.Marshal(bson.D{{Key: "hello", Value: "world"}, {Key: "n", Value: int32(42)}})
	if err != nil {
		t.Fatal(err)
	}
	txt, trunc, err := formatBsonExtJSON(raw, 256)
	if err != nil || trunc || !strings.Contains(txt, "world") {
		t.Fatalf("unexpected ExtJSON: %q trunc=%v err=%v", txt, trunc, err)
	}
	txt, trunc, err = formatBsonExtJSON(raw, 6)
	if err != nil || !trunc || len(txt) > 6 {
		t.Fatalf("expected clipped ExtJSON: %q trunc=%v err=%v", txt, trunc, err)
	}
}

func TestExtractWriteError(t *testing.T) {
	doc := bson.D{{Key: "writeErrors", Value: bson.A{bson.D{{Key: "errmsg", Value: "duplicate key"}}}}}
	raw, err := bson.Marshal(doc)
	if err != nil {
		t.Fatal(err)
	}
	if got := extractWriteError(raw); got != "duplicate key" {
		t.Fatalf("expected 'duplicate key', got %q", got)
	}

	wceDoc := bson.D{{Key: "writeConcernError", Value: bson.D{{Key: "errmsg", Value: "majority timeout"}}}}
	rawWce, err := bson.Marshal(wceDoc)
	if err != nil {
		t.Fatal(err)
	}
	if got := extractWriteError(rawWce); got != "majority timeout" {
		t.Fatalf("expected 'majority timeout', got %q", got)
	}

	emptyRaw, _ := bson.Marshal(bson.D{{Key: "ok", Value: 1}})
	if got := extractWriteError(emptyRaw); got != "" {
		t.Fatalf("expected empty write error, got %q", got)
	}
}

func TestEnsureCommandFirstPromotesCommandKey(t *testing.T) {
	if out := ensureCommandFirst(nil, "insert"); out != nil {
		t.Fatalf("expected nil on empty doc")
	}
	in := bson.D{
		{Key: "bypassDocumentValidation", Value: false},
		{Key: "documents", Value: bson.A{bson.D{{Key: "name", Value: "a"}}}},
		{Key: "insert", Value: "orders"},
		{Key: "ordered", Value: true},
	}
	out := ensureCommandFirst(in, "insert")
	if len(out) != 4 || out[0].Key != "insert" || out[1].Key != "bypassDocumentValidation" ||
		out[2].Key != "documents" || out[3].Key != "ordered" {
		t.Fatalf("unexpected key order: %+v", out)
	}
	// Already first or missing key preserves order
	if same := ensureCommandFirst(out, "insert"); same[0].Key != "insert" {
		t.Fatalf("expected already-first unchanged")
	}
	if missing := ensureCommandFirst(in, "find"); missing[0].Key != "bypassDocumentValidation" {
		t.Fatalf("expected unchanged order when command key missing")
	}
}

func TestHandleOpenAndCommandOfflineErrors(t *testing.T) {
	if _, res := handleOpen(request{Host: "127.0.0.1", TLS: true, CA: "invalid-pem"}); res.Error == "" {
		t.Fatalf("expected invalid CA error")
	}
	if res := handleCommand(nil, request{Command: "{not valid json"}); res.Error == "" {
		t.Fatalf("expected invalid ExtJSON error")
	}
}

func TestBuildMongoClientOptionsCluster(t *testing.T) {
	opts, err := buildMongoClientOptions(request{
		URI:            "mongodb://mongo1:27017,mongo2:27018/?replicaSet=rs0&readPreference=secondaryPreferred",
		ReplicaSet:     "rs0",
		ReadPreference: "secondaryPreferred",
	})
	if err != nil {
		t.Fatalf("unexpected error for multi-host URI: %v", err)
	}
	if len(opts.Hosts) != 2 || opts.Hosts[0] != "mongo1:27017" || opts.Hosts[1] != "mongo2:27018" {
		t.Fatalf("unexpected hosts: %+v", opts.Hosts)
	}
	if opts.ReplicaSet == nil || *opts.ReplicaSet != "rs0" {
		t.Fatalf("expected replicaSet rs0, got %+v", opts.ReplicaSet)
	}
	if opts.ReadPreference == nil || opts.ReadPreference.Mode().String() != "secondaryPreferred" {
		t.Fatalf("expected secondaryPreferred, got %+v", opts.ReadPreference)
	}

	optsSingle, err := buildMongoClientOptions(request{
		Host:           "127.0.0.1",
		Port:           27017,
		ReplicaSet:     "rs1",
		ReadPreference: "nearest",
	})
	if err != nil {
		t.Fatalf("unexpected error for host+rs: %v", err)
	}
	if optsSingle.ReplicaSet == nil || *optsSingle.ReplicaSet != "rs1" {
		t.Fatalf("expected replicaSet rs1")
	}
	if optsSingle.ReadPreference == nil || optsSingle.ReadPreference.Mode().String() != "nearest" {
		t.Fatalf("expected nearest readPreference")
	}

	if _, err := buildMongoClientOptions(request{Host: "127.0.0.1", ReadPreference: "bogus"}); err == nil {
		t.Fatalf("expected error for invalid readPreference")
	}
}
