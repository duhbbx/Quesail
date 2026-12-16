// Package ui serves built React SPA static assets from -web-dir or -tags embed_ui.
package ui

import (
	"io"
	"io/fs"
	"net/http"
	"os"
	"path"
	"strings"
)

// NewSPAHandler returns an HTTP handler serving static files with index.html SPA fallback.
func NewSPAHandler(webDir string, useEmbed bool) http.Handler {
	var root fs.FS
	if webDir != "" {
		if info, err := os.Stat(webDir); err == nil && info.IsDir() {
			root = os.DirFS(webDir)
		}
	}
	if root == nil && useEmbed {
		root = EmbeddedFS()
	}
	if root == nil {
		return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			http.NotFound(w, r)
		})
	}

	fileServer := http.FileServer(http.FS(root))
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if strings.HasPrefix(r.URL.Path, "/api/") {
			http.NotFound(w, r)
			return
		}
		clean := strings.TrimPrefix(path.Clean("/"+r.URL.Path), "/")
		if clean == "" {
			clean = "index.html"
		}
		if f, err := root.Open(clean); err == nil {
			_ = f.Close()
			fileServer.ServeHTTP(w, r)
			return
		}
		// Fallback to index.html for client-side React Router routes.
		idx, err := root.Open("index.html")
		if err != nil {
			http.NotFound(w, r)
			return
		}
		defer idx.Close()
		w.Header().Set("Content-Type", "text/html; charset=utf-8")
		_, _ = io.Copy(w, idx)
	})
}
