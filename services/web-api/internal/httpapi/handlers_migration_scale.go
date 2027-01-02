package httpapi

import (
	"errors"
	"net/http"

	"github.com/quesail/quesail/services/web-api/internal/migrationcoord"
)

func (s *Server) ensureMigrationCoord() *migrationcoord.Coordinator {
	if s.migCoord == nil {
		s.migCoord = migrationcoord.NewCoordinator()
	}
	return s.migCoord
}

func (s *Server) handleCreateDistributedMigrationJob(w http.ResponseWriter, r *http.Request) {
	var req migrationcoord.CreateJobRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", "请求体 JSON 格式错误")
		return
	}
	job, err := s.ensureMigrationCoord().CreateJob(req)
	if err != nil {
		writeError(w, http.StatusBadRequest, "create_job_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusCreated, job)
}

func (s *Server) handleGetDistributedMigrationJob(w http.ResponseWriter, r *http.Request) {
	jobID := r.PathValue("jobId")
	job, shards, err := s.ensureMigrationCoord().GetJobStatus(jobID)
	if err != nil {
		if errors.Is(err, migrationcoord.ErrJobNotFound) {
			writeError(w, http.StatusNotFound, "not_found", err.Error())
			return
		}
		writeError(w, http.StatusInternalServerError, "status_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"job":    job,
		"shards": shards,
	})
}

func (s *Server) handleClaimDistributedMigrationShard(w http.ResponseWriter, r *http.Request) {
	var req migrationcoord.ClaimRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", "请求体 JSON 格式错误")
		return
	}
	shard, err := s.ensureMigrationCoord().ClaimShard(req)
	if err != nil {
		if errors.Is(err, migrationcoord.ErrJobNotFound) {
			writeError(w, http.StatusNotFound, "not_found", err.Error())
			return
		}
		writeError(w, http.StatusBadRequest, "claim_failed", err.Error())
		return
	}
	if shard == nil {
		writeJSON(w, http.StatusOK, map[string]any{"shard": nil})
		return
	}
	writeJSON(w, http.StatusOK, map[string]any{"shard": shard})
}

func (s *Server) handleReportDistributedMigrationShard(w http.ResponseWriter, r *http.Request) {
	var req migrationcoord.ReportRequest
	if err := decodeJSON(r, &req); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", "请求体 JSON 格式错误")
		return
	}
	job, err := s.ensureMigrationCoord().Report(req)
	if err != nil {
		if errors.Is(err, migrationcoord.ErrJobNotFound) || errors.Is(err, migrationcoord.ErrShardNotFound) {
			writeError(w, http.StatusNotFound, "not_found", err.Error())
			return
		}
		writeError(w, http.StatusBadRequest, "report_failed", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, job)
}

func (s *Server) handleTriggerDistributedMigrationCutover(w http.ResponseWriter, r *http.Request) {
	jobID := r.PathValue("jobId")
	job, err := s.ensureMigrationCoord().TriggerCutover(jobID)
	if err != nil {
		if errors.Is(err, migrationcoord.ErrJobNotFound) {
			writeError(w, http.StatusNotFound, "not_found", err.Error())
			return
		}
		writeError(w, http.StatusConflict, "cutover_rejected", err.Error())
		return
	}
	writeJSON(w, http.StatusOK, job)
}
