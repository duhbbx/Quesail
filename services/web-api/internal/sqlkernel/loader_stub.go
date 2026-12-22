//go:build !unix || !cgo

package sqlkernel

func loadDefaultClient() *Client {
	return &Client{available: false}
}

func invokeNative(_, _ string) ([]byte, error) {
	return nil, ErrUnavailable
}

func registerDialectManifestNative(_ string) ([]byte, error) {
	return nil, ErrUnavailable
}

func applyRewritePackNative(_, _, _, _ string) ([]byte, error) {
	return nil, ErrUnavailable
}
