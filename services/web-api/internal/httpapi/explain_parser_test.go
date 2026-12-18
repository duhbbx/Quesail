package httpapi

import (
	"testing"

	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func TestParseExplainPlanDialects(t *testing.T) {
	pgRaw := `Sort  (cost=45.20..48.70 rows=1400 width=64) (actual time=1.20..1.45 rows=120 loops=1)
  Sort Key: created_at DESC
  Sort Method: quicksort  Memory: 32kB
  ->  Hash Join  (cost=10.50..32.10 rows=1400 width=64) (actual time=0.25..0.95 rows=120 loops=1)
        Hash Cond: (o.customer_id = c.id)
        ->  Seq Scan on public.orders o  (cost=0.00..18.40 rows=1400 width=48)
              Filter: (status = 'PAID')
        ->  Hash  (cost=8.00..8.00 rows=200 width=24)
              ->  Index Scan using idx_customers_pk on public.customers c  (cost=0.15..8.00 rows=200 width=24)`

	pgRes := ParseExplainPlan("postgresql", "SELECT * FROM orders", worker.ExplainResult{
		PlanText:  pgRaw,
		ElapsedMs: 14,
	})
	if len(pgRes.PlanTree) != 1 || len(pgRes.PlanTree[0].Children) != 1 || len(pgRes.PlanTree[0].Children[0].Children) != 2 {
		t.Fatalf("unexpected PG explain tree structure: %+v", pgRes.PlanTree)
	}
	if pgRes.PlanTree[0].CostPercent != 100 || pgRes.PlanTree[0].ActualTimeMs == nil || *pgRes.PlanTree[0].ActualTimeMs != 1.45 {
		t.Fatalf("expected root costPercent=100 and actualTimeMs=1.45, got %+v", pgRes.PlanTree[0])
	}
	seqScan := pgRes.PlanTree[0].Children[0].Children[0]
	if seqScan.RiskLevel != "high" || seqScan.Object != "public.orders o" {
		t.Fatalf("expected high risk seq scan on public.orders o, got %+v", seqScan)
	}
	if len(pgRes.Warnings) == 0 {
		t.Fatalf("expected warnings for Seq Scan / Sort, got none")
	}

	myRes := ParseExplainPlan("mysql", "SELECT * FROM orders WHERE status='PAID' ORDER BY created_at", worker.ExplainResult{
		Columns: []string{"id", "select_type", "table", "type", "key", "rows", "filtered", "Extra"},
		Rows: [][]any{
			{int64(1), "SIMPLE", "orders", "ALL", nil, int64(25000), "10.00", "Using where; Using filesort"},
		},
		ElapsedMs: 8,
	})
	if len(myRes.PlanTree) != 1 || myRes.PlanTree[0].RiskLevel != "high" || myRes.PlanTree[0].Rows != 25000 {
		t.Fatalf("expected MySQL ALL scan flagged high risk, got %+v", myRes.PlanTree)
	}

	dmRes := ParseExplainPlan("dameng", "SELECT * FROM testaaa.orders", worker.ExplainResult{
		PlanText: "1   #NSET2: [1, 100, 48]\n2     #PRJT2: [1, 100, 48]; exp_num(3)\n3       #CSCN2: [1, 100, 48]; ORDERS(ORDERS)",
	})
	if len(dmRes.PlanTree) != 1 || len(dmRes.PlanTree[0].Children) != 1 || len(dmRes.PlanTree[0].Children[0].Children) != 1 {
		t.Fatalf("unexpected Dameng plan tree: %+v", dmRes.PlanTree)
	}
	if dmRes.PlanTree[0].Children[0].Children[0].RiskLevel != "high" {
		t.Fatalf("expected Dameng CSCN2 flagged high risk, got %+v", dmRes.PlanTree[0].Children[0].Children[0])
	}

	sqRes := ParseExplainPlan("sqlite", "SELECT * FROM orders", worker.ExplainResult{
		PlanText: "QUERY PLAN\n|--SCAN orders\n`--USE TEMP B-TREE FOR ORDER BY",
	})
	if len(sqRes.PlanTree) != 2 || sqRes.PlanTree[0].RiskLevel != "high" || sqRes.PlanTree[1].RiskLevel != "medium" {
		t.Fatalf("unexpected SQLite parsed nodes: %+v", sqRes.PlanTree)
	}
}
