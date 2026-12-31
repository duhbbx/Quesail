package worker

import "context"

// SemanticGraphClient exposes Unified Semantic Graph queries generated from schemas/rpc/semantic_graph.json.
type SemanticGraphClient interface {
	GraphStats(ctx context.Context, p GraphStatsRequest) (GraphStatsResponse, error)
	SemanticImpact(ctx context.Context, p SemanticImpactRequest) (SemanticImpactResponse, error)
	SummarizeEntity(ctx context.Context, p SummarizeEntityRequest) (SummarizeEntityResponse, error)
	ColumnLineage(ctx context.Context, p ColumnLineageRequest) (ColumnLineageResponse, error)
}
