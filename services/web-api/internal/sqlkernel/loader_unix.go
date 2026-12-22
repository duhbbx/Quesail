//go:build unix && cgo

package sqlkernel

/*
#cgo LDFLAGS: -ldl
#include <dlfcn.h>
#include <stdint.h>
#include <stdlib.h>

typedef uint32_t (*fn_abi_version_t)(void);
typedef void (*fn_free_t)(char *);
typedef char *(*fn_invoke_t)(const char *, const char *);
typedef int (*fn_register_dialect_t)(const char *, char **);
typedef int (*fn_apply_rewrite_t)(const char *, const char *, const char *, const char *, char **);

static void *quesail_dl_handle = NULL;
static fn_abi_version_t quesail_fn_abi = NULL;
static fn_free_t quesail_fn_free = NULL;
static fn_invoke_t quesail_fn_invoke = NULL;
static fn_register_dialect_t quesail_fn_register_dialect = NULL;
static fn_apply_rewrite_t quesail_fn_apply_rewrite = NULL;

static int quesail_dl_open(const char *path, uint32_t *abi_out) {
  if (quesail_dl_handle != NULL) {
    if (abi_out && quesail_fn_abi) *abi_out = quesail_fn_abi();
    return 1;
  }
  void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (!h) return 0;
  fn_abi_version_t abi = (fn_abi_version_t)dlsym(h, "quesail_sql_abi_version");
  fn_free_t fr = (fn_free_t)dlsym(h, "quesail_sql_free");
  fn_invoke_t inv = (fn_invoke_t)dlsym(h, "quesail_sql_invoke");
  if (!abi || !fr || !inv) {
    dlclose(h);
    return 0;
  }
  quesail_dl_handle = h;
  quesail_fn_abi = abi;
  quesail_fn_free = fr;
  quesail_fn_invoke = inv;
  quesail_fn_register_dialect = (fn_register_dialect_t)dlsym(h, "quesail_sql_register_dialect_manifest");
  quesail_fn_apply_rewrite = (fn_apply_rewrite_t)dlsym(h, "quesail_sql_apply_rewrite_pack");
  if (abi_out) *abi_out = abi();
  return 1;
}

static char *quesail_dl_invoke(const char *op, const char *req) {
  if (!quesail_fn_invoke) return NULL;
  return quesail_fn_invoke(op, req);
}

static void quesail_dl_free(char *p) {
  if (quesail_fn_free && p) quesail_fn_free(p);
}

static int quesail_dl_register_dialect(const char *manifest_json, char **out_json) {
  if (!quesail_fn_register_dialect) return -1;
  return quesail_fn_register_dialect(manifest_json, out_json);
}

static int quesail_dl_apply_rewrite(const char *src, const char *dst, const char *sql, const char *pack, char **out_json) {
  if (!quesail_fn_apply_rewrite) return -1;
  return quesail_fn_apply_rewrite(src, dst, sql, pack, out_json);
}
*/
import "C"

import (
	"os"
	"path/filepath"
	"runtime"
	"sync"
	"unsafe"
)

var loadMu sync.Mutex

func candidateLibraryPaths() []string {
	libName := "libquesail_sql_c.so"
	if runtime.GOOS == "darwin" {
		libName = "libquesail_sql_c.dylib"
	}
	var out []string
	if env := os.Getenv("QUESAIL_SQL_C_LIB"); env != "" {
		out = append(out, env)
	}
	if exe, err := os.Executable(); err == nil {
		dir := filepath.Dir(exe)
		out = append(out,
			filepath.Join(dir, libName),
			filepath.Join(dir, "..", "lib", libName),
		)
	}
	out = append(out,
		filepath.Join("build", libName),
		filepath.Join("..", "build", libName),
		filepath.Join("..", "..", "build", libName),
		filepath.Join("..", "..", "..", "build", libName),
		filepath.Join("..", "..", "..", "..", "build", libName),
		libName,
	)
	return out
}

func loadDefaultClient() *Client {
	loadMu.Lock()
	defer loadMu.Unlock()
	for _, p := range candidateLibraryPaths() {
		if filepath.IsAbs(p) || filepath.Dir(p) != "." {
			if _, err := os.Stat(p); err != nil {
				continue
			}
		}
		cp := C.CString(p)
		var abi C.uint32_t
		ok := C.quesail_dl_open(cp, &abi)
		C.free(unsafe.Pointer(cp))
		if ok != 0 {
			return &Client{
				available:  true,
				abiVersion: uint32(abi),
				libPath:    p,
			}
		}
	}
	return &Client{available: false}
}

func invokeNative(op, reqJSON string) ([]byte, error) {
	cop := C.CString(op)
	creq := C.CString(reqJSON)
	defer C.free(unsafe.Pointer(cop))
	defer C.free(unsafe.Pointer(creq))
	resp := C.quesail_dl_invoke(cop, creq)
	if resp == nil {
		return nil, ErrUnavailable
	}
	defer C.quesail_dl_free(resp)
	return []byte(C.GoString(resp)), nil
}

func registerDialectManifestNative(manifestJSON string) ([]byte, error) {
	cm := C.CString(manifestJSON)
	defer C.free(unsafe.Pointer(cm))
	var out *C.char
	rc := C.quesail_dl_register_dialect(cm, &out)
	if rc == -1 {
		return nil, ErrUnavailable
	}
	if out == nil {
		return nil, ErrUnavailable
	}
	defer C.quesail_dl_free(out)
	return []byte(C.GoString(out)), nil
}

func applyRewritePackNative(srcDialect, dstDialect, sql, rulePackJSON string) ([]byte, error) {
	cs := C.CString(srcDialect)
	cd := C.CString(dstDialect)
	cq := C.CString(sql)
	cp := C.CString(rulePackJSON)
	defer C.free(unsafe.Pointer(cs))
	defer C.free(unsafe.Pointer(cd))
	defer C.free(unsafe.Pointer(cq))
	defer C.free(unsafe.Pointer(cp))
	var out *C.char
	rc := C.quesail_dl_apply_rewrite(cs, cd, cq, cp, &out)
	if rc == -1 || out == nil {
		return nil, ErrUnavailable
	}
	defer C.quesail_dl_free(out)
	return []byte(C.GoString(out)), nil
}
