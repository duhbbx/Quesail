package main

import (
	"testing"

	"go.mongodb.org/mongo-driver/v2/bson"
)

func TestBoundedUTF8PreservesRunes(t *testing.T) {
	s := "你好Mongo"
	clipped, truncated := boundedUTF8(s, 4)
	if !truncated {
		t.Fatalf("expected truncation")
	}
	if clipped != "你" {
		t.Fatalf("unexpected clipped string: %q", clipped)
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
}

func TestEnsureCommandFirstPromotesCommandKey(t *testing.T) {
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
}
