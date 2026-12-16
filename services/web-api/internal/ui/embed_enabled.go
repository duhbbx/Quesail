//go:build embed_ui

package ui

import (
	"embed"
	"io/fs"
)

//go:embed all:dist
var distFS embed.FS

// EmbeddedFS returns the embedded SPA dist filesystem when built with -tags embed_ui.
func EmbeddedFS() fs.FS {
	sub, err := fs.Sub(distFS, "dist")
	if err != nil {
		return nil
	}
	return sub
}
