package httpapi

import (
	"net/http"
	"strings"

	"github.com/quesail/quesail/services/web-api/internal/worker"
)

func (s *Server) registerSemanticGraphRoutes(mux *http.ServeMux) {
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/semantic-graph/stats", s.rbac.Middleware("query:read", s.handleSemanticGraphStats))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/semantic-graph/impact", s.rbac.Middleware("query:read", s.handleSemanticGraphImpact))
	mux.HandleFunc("POST /api/v1/workbench/{assetId}/semantic-graph/summarize", s.rbac.Middleware("query:read", s.handleSemanticGraphSummarize))
}

func (s *Server) semanticGraphWorker(w http.ResponseWriter) (worker.SemanticGraphClient, bool) {
	client, ok := s.worker.(worker.SemanticGraphClient)
	if !ok || client == nil {
		writeError(w, http.StatusNotImplemented, "not_implemented", "worker does not support semantic graph queries")
		return nil, false
	}
	return client, true
}

func (s *Server) handleSemanticGraphStats(w http.ResponseWriter, r *http.Request) {
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	client, ok := s.semanticGraphWorker(w)
	if !ok {
		return
	}
	var req worker.GraphStatsRequest
	if r.ContentLength > 0 {
		if err := decodeJSON(r, &req); err != nil {
			writeError(w, http.StatusBadRequest, "bad_request", err.Error())
			return
		}
	}
	if strings.TrimSpace(req.ProfileID) == "" {
		req.ProfileID = asset.ID
	}
	res, err := client.GraphStats(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleSemanticGraphImpact(w http.ResponseWriter, r *http.Request) {
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	client, ok := s.semanticGraphWorker(w)
	if !ok {
		return
	}
	var req worker.SemanticImpactRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Name) == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "name is required")
		return
	}
	if strings.TrimSpace(req.ProfileID) == "" {
		req.ProfileID = asset.ID
	}
	if strings.TrimSpace(req.Kind) == "" {
		req.Kind = "table"
	}
	if req.MaxDepth <= 0 {
		req.MaxDepth = 3
	}
	if req.MaxNodes <= 0 {
		req.MaxNodes = 128
	}
	res, err := client.SemanticImpact(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}

func (s *Server) handleSemanticGraphSummarize(w http.ResponseWriter, r *http.Request) {
	asset, ok := s.loadAuthorizedAsset(w, r, r.PathValue("assetId"), "", "")
	if !ok {
		return
	}
	client, ok := s.semanticGraphWorker(w)
	if !ok {
		return
	}
	var req worker.SummarizeEntityRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}
	if strings.TrimSpace(req.Name) == "" {
		writeError(w, http.StatusBadRequest, "bad_request", "name is required")
		return
	}
	if strings.TrimSpace(req.ProfileID) == "" {
		req.ProfileID = asset.ID
	}
	if strings.TrimSpace(req.Kind) == "" {
		req.Kind = "table"
	}
	res, err := client.SummarizeEntity(r.Context(), req)
	if err != nil {
		writeError(w, http.StatusBadGateway, "worker_error", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, res)
}
