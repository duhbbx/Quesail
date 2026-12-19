package worker

import "context"

// OutlineSQLParams configures worker.outline_sql.
type OutlineSQLParams struct {
	Driver string `json:"driver,omitempty"`
	SQL    string `json:"sql"`
}

// OutlineSQLNode represents one node in the hierarchical C++ SQL outline tree.
type OutlineSQLNode struct {
	Label     string           `json:"label"`
	Begin     int              `json:"begin"`
	End       int              `json:"end"`
	Line      int              `json:"line"`
	EndLine   int              `json:"endLine"`
	Recovered bool             `json:"recovered,omitempty"`
	Children  []OutlineSQLNode `json:"children,omitempty"`
}

// OutlineSQLFold represents one 1-based foldable SQL region computed by C++ sql_folding.
type OutlineSQLFold struct {
	StartLine int    `json:"startLine"`
	EndLine   int    `json:"endLine"`
	Kind      string `json:"kind"`
	Label     string `json:"label,omitempty"`
}

// OutlineSQLResult is returned by worker.outline_sql.
type OutlineSQLResult struct {
	Roots     []OutlineSQLNode `json:"roots"`
	Folds     []OutlineSQLFold `json:"folds,omitempty"`
	Partial   bool             `json:"partial,omitempty"`
	Truncated bool             `json:"truncated,omitempty"`
}

// OutlineSQL asks C++ quesail-worker for a hierarchical source outline and fold regions of sql.
func (c *UDSClient) OutlineSQL(ctx context.Context, p OutlineSQLParams) (OutlineSQLResult, error) {
	var res OutlineSQLResult
	err := c.call(ctx, "worker.outline_sql", p, &res, "")
	if res.Roots == nil {
		res.Roots = []OutlineSQLNode{}
	}
	if res.Folds == nil {
		res.Folds = []OutlineSQLFold{}
	}
	return res, err
}
