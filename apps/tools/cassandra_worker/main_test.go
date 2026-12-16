package main

import (
	"testing"

	"github.com/gocql/gocql"
)

func TestParseConsistency(t *testing.T) {
	c, err := parseConsistency("LOCAL_QUORUM")
	if err != nil || c != gocql.LocalQuorum {
		t.Fatalf("unexpected consistency %v err=%v", c, err)
	}
	if _, err := parseConsistency("INVALID"); err == nil {
		t.Fatalf("expected error for invalid consistency")
	}
}

func TestEncodeCellAndUseRegex(t *testing.T) {
	if !useKeyspaceRe.MatchString(`USE "my_ks";`) {
		t.Fatalf("expected USE keyspace match")
	}
	v, trunc, _ := encodeCell(int64(9007199254740993), 64)
	if trunc {
		t.Fatalf("unexpected truncation")
	}
	if m, ok := v.(map[string]string); !ok || m["integer"] != "9007199254740993" {
		t.Fatalf("unexpected encoded int64: %#v", v)
	}
}
