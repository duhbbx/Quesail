package main

import (
	"bytes"
	"encoding/json"
	"io"
	"net"
	"os"
	"strings"
	"testing"

	nebula "github.com/vesoft-inc/nebula-go/v3"
	ng "github.com/vesoft-inc/nebula-go/v3/nebula"
	"github.com/vesoft-inc/nebula-go/v3/nebula/graph"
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

func wrapNebulaRow(t *testing.T, vals []*ng.Value) []nebula.ValueWrapper {
	t.Helper()
	cols := make([][]byte, len(vals))
	for i := range vals {
		cols[i] = []byte("c")
	}
	resp := &graph.ExecutionResponse{
		ErrorCode: ng.ErrorCode_SUCCEEDED,
		Data: &ng.DataSet{
			ColumnNames: cols,
			Rows:        []*ng.Row{{Values: vals}},
		},
	}
	rs, err := nebula.GenResultSet(resp)
	if err != nil {
		t.Fatalf("GenResultSet failed: %v", err)
	}
	rec, err := rs.GetRowValuesByIndex(0)
	if err != nil {
		t.Fatalf("GetRowValuesByIndex failed: %v", err)
	}
	out := make([]nebula.ValueWrapper, len(vals))
	for i := range vals {
		v, err := rec.GetValueByIndex(i)
		if err != nil {
			t.Fatalf("GetValueByIndex(%d) failed: %v", i, err)
		}
		out[i] = *v
	}
	return out
}

func TestCellAndGraphValueConversions(t *testing.T) {
	nullKind := ng.NullType___NULL__
	bTrue := true
	iVal := int64(42)
	fVal := 3.25
	vSrc := &ng.Vertex{
		Vid: &ng.Value{SVal: []byte("v1")},
		Tags: []*ng.Tag{{
			Name:  []byte("person"),
			Props: map[string]*ng.Value{"name": {SVal: []byte("Alice")}},
		}},
	}
	vDst := &ng.Vertex{Vid: &ng.Value{SVal: []byte("v2")}}
	edge := &ng.Edge{
		Src:     &ng.Value{SVal: []byte("v1")},
		Dst:     &ng.Value{SVal: []byte("v2")},
		Name:    []byte("knows"),
		Ranking: 7,
		Props:   map[string]*ng.Value{"since": {IVal: &iVal}},
	}
	path := &ng.Path{
		Src: vSrc,
		Steps: []*ng.Step{{
			Dst:     vDst,
			Type:    1,
			Name:    []byte("knows"),
			Ranking: 7,
			Props:   map[string]*ng.Value{"w": {FVal: &fVal}},
		}},
	}
	longSteps := make([]*ng.Step, maxGraphItems+1)
	for i := range longSteps {
		longSteps[i] = &ng.Step{Dst: vDst, Type: 1, Name: []byte("e")}
	}
	longPath := &ng.Path{Src: vSrc, Steps: longSteps}

	// Build vertex with > 16 tags and > 32 properties to verify caps
	manyTags := make([]*ng.Tag, 18)
	for i := range manyTags {
		manyTags[i] = &ng.Tag{Name: []byte("t" + string(rune('a'+i)))}
	}
	manyProps := make(map[string]*ng.Value, 35)
	for i := 0; i < 35; i++ {
		manyProps[strings.Repeat("p", i+1)] = &ng.Value{SVal: []byte("x")}
	}
	manyTags[0].Props = manyProps
	bigVertex := &ng.Vertex{Vid: &ng.Value{SVal: []byte("big")}, Tags: manyTags}

	vals := wrapNebulaRow(t, []*ng.Value{
		{},                                      // empty
		{NVal: &nullKind},                       // null
		{BVal: &bTrue},                          // bool
		{IVal: &iVal},                           // int
		{FVal: &fVal},                           // float
		{SVal: []byte("hello world")},           // utf8 string
		{SVal: []byte{0xff, 0xfe, 0x01, 0x02}},  // invalid utf8 -> base64
		{VVal: vSrc},                            // vertex
		{EVal: edge},                            // edge
		{PVal: path},                            // path
		{PVal: longPath},                        // path exceeding maxGraphItems
		{LVal: &ng.NList{Values: []*ng.Value{}}}, // list default branch
		{VVal: bigVertex},                       // tag/prop caps
	})

	if d, k, c := cell(&vals[0], 64); d != nil || k != "" || c {
		t.Fatalf("empty mismatch: %#v %q %v", d, k, c)
	}
	if d, k, c := cell(&vals[1], 64); d != nil || k != "" || c {
		t.Fatalf("null mismatch: %#v %q %v", d, k, c)
	}
	if d, k, c := cell(&vals[2], 64); d != true || k != "BOOL" || c {
		t.Fatalf("bool mismatch: %#v %q %v", d, k, c)
	}
	if d, k, c := cell(&vals[3], 64); k != "INT64" || c || d.(map[string]string)["integer"] != "42" {
		t.Fatalf("int mismatch: %#v %q %v", d, k, c)
	}
	if d, k, c := cell(&vals[4], 64); k != "DOUBLE" || c || d.(map[string]string)["real"] != "3.25" {
		t.Fatalf("float mismatch: %#v %q %v", d, k, c)
	}
	if d, k, c := cell(&vals[5], 5); d != "hello" || k != "STRING" || !c {
		t.Fatalf("string clipping mismatch: %#v %q %v", d, k, c)
	}
	if d, k, c := cell(&vals[6], 2); k != "BYTES" || !c || d.(map[string]string)["bytes"] == "" {
		t.Fatalf("invalid utf8 bytes mismatch: %#v %q %v", d, k, c)
	}
	if d, k, c := cell(&vals[7], 512); k != "NODE" || c || !strings.Contains(d.(string), `"person"`) {
		t.Fatalf("vertex mismatch: %#v %q %v", d, k, c)
	}
	if d, k, c := cell(&vals[8], 512); k != "RELATIONSHIP" || c || !strings.Contains(d.(string), `"knows"`) {
		t.Fatalf("edge mismatch: %#v %q %v", d, k, c)
	}
	if d, k, c := cell(&vals[9], 1024); k != "PATH" || c || !strings.Contains(d.(string), `"relationships"`) {
		t.Fatalf("path mismatch: %#v %q %v", d, k, c)
	}
	if d, k, c := cell(&vals[10], 1024); d != nil || k != "PATH" || !c {
		t.Fatalf("oversized path should clip to nil: %#v %q %v", d, k, c)
	}
	if d, k, c := cell(&vals[11], 64); d != "list" || k != "LIST" || c {
		t.Fatalf("list default mismatch: %#v %q %v", d, k, c)
	}
	if d, k, c := cell(&vals[12], 8192); k != "NODE" || c {
		t.Fatalf("bigVertex mismatch: %q %v", k, c)
	} else {
		var parsed map[string]any
		if err := json.Unmarshal([]byte(d.(string)), &parsed); err != nil {
			t.Fatalf("bigVertex json invalid: %v", err)
		}
		if labels := parsed["labels"].([]any); len(labels) != 16 {
			t.Fatalf("expected labels capped at 16, got %d", len(labels))
		}
		propsMap := parsed["properties"].(map[string]any)["ta"].(map[string]any)
		if len(propsMap) != 32 {
			t.Fatalf("expected properties capped at 32, got %d", len(propsMap))
		}
	}
}

func TestFramedConnAdditionalBoundaries(t *testing.T) {
	c1, c2 := net.Pipe()
	defer c1.Close()
	go func() {
		_, _ = c2.Write([]byte{0x00, 0x01}) // truncated 2-byte header
		_ = c2.Close()
	}()
	fc := &framedConn{Conn: c1}
	if _, err := fc.Read(make([]byte, 8)); err != io.ErrUnexpectedEOF {
		t.Fatalf("expected ErrUnexpectedEOF for short header, got %v", err)
	}

	c3, c4 := net.Pipe()
	defer c3.Close()
	go func() {
		_, _ = c4.Write([]byte{0, 0, 0, 0}) // zero-length frame
		_ = c4.Close()
	}()
	fc2 := &framedConn{Conn: c3}
	if _, err := fc2.Read(make([]byte, 8)); err == nil {
		t.Fatalf("expected zero-length frame error")
	}
}

func TestWorkerOpenAndQueryValidationLimits(t *testing.T) {
	busy := &worker{session: &session{}}
	if _, err := busy.open(request{Host: "127.0.0.1", User: "u", Port: 9669, TimeoutMs: 1000}); err == nil {
		t.Fatalf("expected error when session already open")
	}

	w := &worker{}
	openInvalid := []request{
		{Host: "127.0.0.1", User: "", Port: 9669, TimeoutMs: 1000},
		{Host: "127.0.0.1", User: "u", Port: 0, TimeoutMs: 1000},
		{Host: "127.0.0.1", User: "u", Port: 65536, TimeoutMs: 1000},
		{Host: "127.0.0.1", User: "u", Port: 9669, TimeoutMs: 999},
		{Host: "127.0.0.1", User: "u", Port: 9669, TimeoutMs: 600001},
	}
	for i, req := range openInvalid {
		if _, err := w.open(req); err == nil {
			t.Fatalf("openInvalid[%d] expected error", i)
		}
	}

	queryInvalid := []request{
		{Query: "", MaxRows: 10, MaxCell: 10, MaxBytes: 128},
		{Query: "SHOW SPACES", MaxRows: 0, MaxCell: 10, MaxBytes: 128},
		{Query: "SHOW SPACES", MaxRows: 100001, MaxCell: 10, MaxBytes: 128},
		{Query: "SHOW SPACES", MaxRows: 10, MaxCell: 0, MaxBytes: 128},
		{Query: "SHOW SPACES", MaxRows: 10, MaxCell: (1 << 20) + 1, MaxBytes: 128},
		{Query: "SHOW SPACES", MaxRows: 10, MaxCell: 10, MaxBytes: 127},
		{Query: "SHOW SPACES", MaxRows: 10, MaxCell: 10, MaxBytes: maxResultBytes + 1},
	}
	for i, req := range queryInvalid {
		if _, err := busy.query(req); err == nil {
			t.Fatalf("queryInvalid[%d] expected error", i)
		}
	}

	if got := bounded("你好", 1); got != "" {
		t.Fatalf("expected empty bounded string, got %q", got)
	}
	if got := bounded("abc", 3); got != "abc" {
		t.Fatalf("expected exact bounded string, got %q", got)
	}
}

func TestMainInfoAndOfflineProtocol(t *testing.T) {
	lines := runMainWithIO(t, []string{"nebula_worker", "--info"}, "")
	if len(lines) != 1 {
		t.Fatalf("expected 1 info line, got %d: %#v", len(lines), lines)
	}
	var info map[string]any
	if err := json.Unmarshal([]byte(lines[0]), &info); err != nil {
		t.Fatalf("invalid info json: %v", err)
	}
	if info["worker"] != "nebula" || info["protocolVersion"] != float64(protocolVersion) {
		t.Fatalf("unexpected info payload: %#v", info)
	}
	if caps, ok := info["capabilities"].([]any); !ok || len(caps) != len(workerCapabilities) {
		t.Fatalf("unexpected capabilities payload: %#v", info["capabilities"])
	}

	// Non-open commands loop cleanly before open fails and exits
	stdin := strings.Join([]string{
		"{bad-json",
		`{"operation":"cancel"}`,
		`{"operation":"bogus"}`,
		`{"operation":"open","host":"","user":"root","port":9669,"timeoutMs":1000}`,
	}, "\n") + "\n"
	replies := runMainWithIO(t, []string{"nebula_worker"}, stdin)
	if len(replies) != 3 {
		t.Fatalf("expected 3 replies, got %d: %#v", len(replies), replies)
	}
	for i, line := range replies {
		var r response
		if err := json.Unmarshal([]byte(line), &r); err != nil {
			t.Fatalf("reply[%d] invalid json %q: %v", i, line, err)
		}
		if r.Error == "" {
			t.Fatalf("reply[%d] expected error, got %#v", i, r)
		}
	}
}
