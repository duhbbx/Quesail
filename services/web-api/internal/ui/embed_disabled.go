//go:build !embed_ui

package ui

import "io/fs"

// EmbeddedFS returns nil when built without -tags embed_ui.
func EmbeddedFS() fs.FS {
	return nil
}
