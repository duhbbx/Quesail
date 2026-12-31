package ticket

import (
	"context"
	"sync"
)

// SemanticDiffDelegate allows delegating DDL semantic diffing to the C++ QuesailEngine / worker RPC.
type SemanticDiffDelegate func(ctx context.Context, driver, beforeDDL, afterDDL string) ([]ObjectSemanticChange, bool, error)

var semanticDiffDelegates sync.Map

// SetSemanticDiffDelegate registers an optional worker/engine semantic DDL diff delegate for this service.
func (s *Service) SetSemanticDiffDelegate(fn SemanticDiffDelegate) {
	if s == nil {
		return
	}
	if fn == nil {
		semanticDiffDelegates.Delete(s)
		return
	}
	semanticDiffDelegates.Store(s, fn)
}

// SemanticDiffDelegateFor returns the registered semantic diff delegate, if any.
func (s *Service) SemanticDiffDelegateFor() SemanticDiffDelegate {
	if s == nil {
		return nil
	}
	if v, ok := semanticDiffDelegates.Load(s); ok {
		if fn, ok := v.(SemanticDiffDelegate); ok {
			return fn
		}
	}
	return nil
}
