package httpapi

import (
	"net/http"

	"github.com/quesail/quesail/services/web-api/internal/sqlkernel"
)

func (s *Server) handleSQLKernelValidateAI(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.ValidateAIRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.ValidateAiSQL(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) handleSQLKernelCheckEquivalence(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.CheckEquivalenceRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.CheckEquivalence(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) handleSQLKernelDeepLint(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.DeepLintRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.DeepLint(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) handleSQLKernelInferFormatStyle(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.InferFormatStyleRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.InferFormatStyle(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) handleSQLKernelFkJoins(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.FkJoinSuggestionsRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.FkJoinSuggestions(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}

func (s *Server) handleSQLKernelDirtyFormat(w http.ResponseWriter, r *http.Request) {
	var req sqlkernel.DirtyFormatRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	k := sqlkernel.Default()
	if !k.Available() {
		writeError(w, http.StatusServiceUnavailable, "sql_kernel_unavailable", sqlkernel.ErrUnavailable.Error())
		return
	}
	resp, err := k.DirtyFormat(req)
	if err != nil {
		writeError(w, http.StatusInternalServerError, "sql_kernel_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, resp)
}
