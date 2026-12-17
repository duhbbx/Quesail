package httpapi

import (
	"errors"
	"io"
	"net/http"

	"github.com/quesail/quesail/services/web-api/internal/drivers"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
)

func (s *Server) handleListDrivers(w http.ResponseWriter, r *http.Request) {
	rt, items := drivers.ListDrivers(s.cfg.DriversDir)
	writeJSON(w, http.StatusOK, map[string]any{
		"runtime": rt,
		"drivers": items,
	})
}

func (s *Server) handleUploadDriverJar(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	driverKey := r.PathValue("driverKey")
	r.Body = http.MaxBytesReader(w, r.Body, drivers.MaxJarBytes+4*1024*1024)
	if err := r.ParseMultipartForm(32 << 20); err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", "解析上传表单失败: "+err.Error())
		return
	}
	if r.MultipartForm != nil {
		defer r.MultipartForm.RemoveAll()
	}

	file, header, err := r.FormFile("file")
	if err != nil {
		writeError(w, http.StatusBadRequest, "bad_request", "缺少上传文件字段 file")
		return
	}
	defer file.Close()

	item, err := drivers.InstallJarBytes(s.cfg.DriversDir, driverKey, header.Filename, file, drivers.MaxJarBytes)
	if err != nil {
		writeError(w, http.StatusBadRequest, "invalid_driver_jar", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "driver", "driver_jar_upload", "medium", clientIP(r), map[string]any{
		"driverKey": item.DriverKey,
		"jarName":   item.JarName,
		"sizeBytes": item.JarSizeBytes,
	})
	rt := drivers.InspectRuntime(s.cfg.DriversDir)
	if s.events != nil {
		s.events.Broadcast("driver.updated", map[string]any{
			"driverKey": item.DriverKey,
			"installed": item.Installed,
			"jarName":   item.JarName,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"runtime": rt,
		"driver":  item,
	})
}

func (s *Server) handleDownloadDriverJar(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	driverKey := r.PathValue("driverKey")
	var req struct {
		MirrorURL string `json:"mirrorUrl"`
	}
	if err := decodeJSON(r, &req); err != nil && !errors.Is(err, io.EOF) {
		writeError(w, http.StatusBadRequest, "bad_request", err.Error())
		return
	}

	item, err := drivers.DownloadMavenJar(r.Context(), s.cfg.DriversDir, driverKey, req.MirrorURL)
	if err != nil {
		writeError(w, http.StatusBadRequest, "download_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "driver", "driver_jar_download", "medium", clientIP(r), map[string]any{
		"driverKey": item.DriverKey,
		"jarName":   item.JarName,
		"sizeBytes": item.JarSizeBytes,
		"mirrorUrl": req.MirrorURL,
	})
	rt := drivers.InspectRuntime(s.cfg.DriversDir)
	if s.events != nil {
		s.events.Broadcast("driver.updated", map[string]any{
			"driverKey": item.DriverKey,
			"installed": item.Installed,
			"jarName":   item.JarName,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"runtime": rt,
		"driver":  item,
	})
}

func (s *Server) handleDeleteDriverJar(w http.ResponseWriter, r *http.Request) {
	p, _ := rbac.FromContext(r.Context())
	driverKey := r.PathValue("driverKey")
	item, err := drivers.DeleteJar(s.cfg.DriversDir, driverKey)
	if err != nil {
		writeError(w, http.StatusBadRequest, "delete_failed", err.Error())
		return
	}
	_ = s.audit.Record(r.Context(), p.User.ID, p.User.Username, "", "", "driver", "driver_jar_delete", "medium", clientIP(r), map[string]any{
		"driverKey": item.DriverKey,
	})
	rt := drivers.InspectRuntime(s.cfg.DriversDir)
	if s.events != nil {
		s.events.Broadcast("driver.updated", map[string]any{
			"driverKey": item.DriverKey,
			"installed": item.Installed,
		})
	}
	writeJSON(w, http.StatusOK, map[string]any{
		"runtime": rt,
		"driver":  item,
	})
}
