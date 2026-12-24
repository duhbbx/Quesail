package main

import (
	"archive/zip"
	"crypto/tls"
	"crypto/x509"
	"encoding/json"
	"fmt"
	"io"
	"path/filepath"
	"regexp"
	"strings"
)

const maxBundleEntryBytes = 4 << 20

var (
	consistencyDirectiveRe = regexp.MustCompile(`(?is)^\s*CONSISTENCY\s+([A-Za-z_]+)\s*;?\s*$`)
	tracingDirectiveRe     = regexp.MustCompile(`(?is)^\s*TRACING\s+(ON|OFF)\s*;?\s*$`)
)

func parseSessionDirective(query string) (kind string, arg string, ok bool) {
	if m := consistencyDirectiveRe.FindStringSubmatch(query); len(m) == 2 {
		return "consistency", strings.ToUpper(m[1]), true
	}
	if m := tracingDirectiveRe.FindStringSubmatch(query); len(m) == 2 {
		return "tracing", strings.ToUpper(m[1]), true
	}
	return "", "", false
}

func buildTLSConfig(spec openSpec) (*tls.Config, error) {
	tlsCfg := &tls.Config{
		MinVersion:         tls.VersionTLS12,
		InsecureSkipVerify: !spec.verifyPeer,
	}
	if strings.TrimSpace(spec.serverName) != "" {
		tlsCfg.ServerName = strings.TrimSpace(spec.serverName)
	}
	if spec.ca != "" {
		pool := x509.NewCertPool()
		if !pool.AppendCertsFromPEM([]byte(spec.ca)) {
			return nil, fmt.Errorf("无法读取 Cassandra CA 证书")
		}
		tlsCfg.RootCAs = pool
	}
	hasCert := strings.TrimSpace(spec.clientCert) != ""
	hasKey := strings.TrimSpace(spec.clientKey) != ""
	if hasCert != hasKey {
		return nil, fmt.Errorf("Cassandra mTLS 需要同时提供客户端证书和私钥")
	}
	if hasCert && hasKey {
		cert, err := tls.X509KeyPair([]byte(spec.clientCert), []byte(spec.clientKey))
		if err != nil {
			return nil, fmt.Errorf("无法解析 Cassandra 客户端证书或私钥: %w", err)
		}
		tlsCfg.Certificates = []tls.Certificate{cert}
	}
	return tlsCfg, nil
}

type bundleConfig struct {
	Host    string `json:"host"`
	Port    int    `json:"port"`
	CqlPort int    `json:"cql_port"`
}

func readZipEntryBounded(f *zip.File) ([]byte, error) {
	if f.UncompressedSize64 > maxBundleEntryBytes {
		return nil, fmt.Errorf("安全连接包文件过大: %s", f.Name)
	}
	rc, err := f.Open()
	if err != nil {
		return nil, err
	}
	defer rc.Close()
	data, err := io.ReadAll(io.LimitReader(rc, maxBundleEntryBytes+1))
	if err != nil {
		return nil, err
	}
	if len(data) > maxBundleEntryBytes {
		return nil, fmt.Errorf("安全连接包文件过大: %s", f.Name)
	}
	return data, nil
}

func loadSecureConnectBundle(zipPath string) (string, int, *tls.Config, error) {
	r, err := zip.OpenReader(zipPath)
	if err != nil {
		return "", 0, nil, fmt.Errorf("无法打开 Cassandra 安全连接包: %w", err)
	}
	defer r.Close()

	entries := make(map[string]*zip.File, len(r.File))
	for _, f := range r.File {
		base := strings.ToLower(filepath.Base(f.Name))
		if !f.FileInfo().IsDir() {
			entries[base] = f
		}
	}

	cfgFile, ok := entries["config.json"]
	if !ok {
		return "", 0, nil, fmt.Errorf("安全连接包缺少 config.json")
	}
	cfgBytes, err := readZipEntryBounded(cfgFile)
	if err != nil {
		return "", 0, nil, err
	}
	var cfg bundleConfig
	if err := json.Unmarshal(cfgBytes, &cfg); err != nil {
		return "", 0, nil, fmt.Errorf("安全连接包 config.json 格式无效: %w", err)
	}
	host := strings.TrimSpace(cfg.Host)
	if host == "" {
		return "", 0, nil, fmt.Errorf("安全连接包 config.json 缺少 host")
	}
	port := cfg.CqlPort
	if port <= 0 {
		port = cfg.Port
	}
	if port <= 0 {
		port = 29042
	}

	caFile, ok := entries["ca.crt"]
	if !ok {
		return "", 0, nil, fmt.Errorf("安全连接包缺少 ca.crt")
	}
	caPEM, err := readZipEntryBounded(caFile)
	if err != nil {
		return "", 0, nil, err
	}
	pool := x509.NewCertPool()
	if !pool.AppendCertsFromPEM(caPEM) {
		return "", 0, nil, fmt.Errorf("安全连接包 ca.crt 无法解析")
	}

	tlsCfg := &tls.Config{
		MinVersion: tls.VersionTLS12,
		RootCAs:    pool,
		ServerName: host,
	}

	certFile, hasCert := entries["cert"]
	keyFile, hasKey := entries["key"]
	if hasCert && hasKey {
		certPEM, err := readZipEntryBounded(certFile)
		if err != nil {
			return "", 0, nil, err
		}
		keyPEM, err := readZipEntryBounded(keyFile)
		if err != nil {
			return "", 0, nil, err
		}
		pair, err := tls.X509KeyPair(certPEM, keyPEM)
		if err != nil {
			return "", 0, nil, fmt.Errorf("安全连接包客户端证书/私钥无法解析: %w", err)
		}
		tlsCfg.Certificates = []tls.Certificate{pair}
	}
	return host, port, tlsCfg, nil
}
