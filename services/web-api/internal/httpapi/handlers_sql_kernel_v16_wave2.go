package httpapi

import (
	"net/http"

	"github.com/quesail/quesail/services/web-api/internal/sqlkernel"
)

func (s *Server) handleSQLKernelWorkloadIndexes(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.WorkloadIndexPlanRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.WorkloadIndexPlan(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) handleSQLKernelSemanticOptimize(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.SemanticOptimizeRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.SemanticOptimize(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) handleSQLKernelMultiDialectExtract(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.MultiDialectExtractRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.MultiDialectExtract(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) handleSQLKernelProceduralLower(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.ProceduralDeepLowerRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.ProceduralDeepLower(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) handleSQLKernelDiffTestSynth(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.DiffTestSynthRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.DiffTestSynth(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) handleSQLKernelMigrationSafety(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.MigrationSafetyRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.ProveMigrationSafety(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}
