package wireproxy

import (
	"bufio"
	"bytes"
	"context"
	"encoding/binary"
	"net"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/audit"
	"github.com/quesail/quesail/services/web-api/internal/crypto"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/edgeagent"
)

func setupWireProxyFixture(t *testing.T, driver, accessMode string, upPort int, upPass string) (*db.Store, *Service, string, func()) {
	t.Helper()
	ctx := context.Background()
	st, err := db.Open(ctx, "sqlite", filepath.Join(t.TempDir(), "wireproxy.db"))
	if err != nil {
		t.Fatalf("open db: %v", err)
	}
	vault, err := crypto.NewVault([]byte("01234567890123456789012345678901"))
	if err != nil {
		t.Fatalf("new vault: %v", err)
	}
	blob, err := vault.EncryptJSON(crypto.SecretBlob{Password: upPass})
	if err != nil {
		t.Fatalf("encrypt secret: %v", err)
	}

	asset, err := st.CreateAsset(ctx, db.Asset{
		ProjectID:  "proj-default",
		AssetName:  "Mock Target " + driver,
		AssetKind:  "database",
		DriverKey:  driver,
		EnvTier:    "dev",
		Host:       "127.0.0.1",
		Port:       upPort,
		DBName:     "appdb",
		Username:   "real_admin",
		SecretBlob: blob,
	})
	if err != nil {
		t.Fatalf("create asset: %v", err)
	}

	rawTok, _ := edgeagent.GenerateRandomToken("qsp_")
	_, err = st.CreateWireProxyToken(ctx, db.WireProxyToken{
		TokenPrefix:  rawTok[:12],
		TokenHash:    edgeagent.HashToken(rawTok),
		UserID:       "user-1",
		Username:     "alice",
		AssetID:      asset.ID,
		DatabaseName: "appdb",
		AccessMode:   accessMode,
		ProtocolKind: driver,
		TokenState:   "active",
		ExpireMs:     time.Now().Add(time.Hour).UnixMilli(),
	})
	if err != nil {
		t.Fatalf("create proxy token: %v", err)
	}

	svc := NewService(st, vault, audit.NewService(st), nil)
	return st, svc, rawTok, func() {
		svc.Close()
		_ = st.Close()
	}
}

func TestRedisWireProxyAuthRelayAndReadOnlyBlock(t *testing.T) {
	// Mock upstream Redis server expecting "AUTH real-redis-secret"
	upLn, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("listen mock redis: %v", err)
	}
	defer upLn.Close()
	_, pStr, _ := net.SplitHostPort(upLn.Addr().String())
	upPort, _ := strconv.Atoi(pStr)

	var upMu sync.Mutex
	var upstreamCmds []string
	go func() {
		c, aErr := upLn.Accept()
		if aErr != nil {
			return
		}
		defer c.Close()
		br := bufio.NewReader(c)
		for {
			args, _, rErr := readRESPCommand(br)
			if rErr != nil {
				return
			}
			upMu.Lock()
			upstreamCmds = append(upstreamCmds, strings.Join(args, " "))
			upMu.Unlock()
			switch strings.ToUpper(args[0]) {
			case "AUTH":
				if len(args) > 1 && args[len(args)-1] == "real-redis-secret" {
					_, _ = c.Write([]byte("+OK\r\n"))
				} else {
					_, _ = c.Write([]byte("-WRONGPASS invalid upstream\r\n"))
				}
			case "GET":
				_, _ = c.Write([]byte("$3\r\nbar\r\n"))
			default:
				_, _ = c.Write([]byte("+OK\r\n"))
			}
		}
	}()

	st, svc, rawTok, cleanup := setupWireProxyFixture(t, "redis", "read", upPort, "real-redis-secret")
	defer cleanup()
	svc.Start(context.Background(), Config{RedisAddr: "127.0.0.1:0"})
	proxyAddr := svc.Addr("redis")

	cli, err := net.DialTimeout("tcp", proxyAddr, 2*time.Second)
	if err != nil {
		t.Fatalf("dial redis proxy: %v", err)
	}
	defer cli.Close()
	cbr := bufio.NewReader(cli)

	// Authenticate using ephemeral proxy token (never knows real-redis-secret!)
	_, _ = cli.Write(encodeRESPArray([]string{"AUTH", rawTok}))
	line, _ := cbr.ReadString('\n')
	if !strings.HasPrefix(line, "+OK") {
		t.Fatalf("expected +OK from proxy auth, got %q", line)
	}

	// Read command succeeds and forwards
	_, _ = cli.Write(encodeRESPArray([]string{"GET", "foo"}))
	l1, _ := cbr.ReadString('\n')
	l2, _ := cbr.ReadString('\n')
	if l1 != "$3\r\n" || l2 != "bar\r\n" {
		t.Fatalf("unexpected GET reply: %q %q", l1, l2)
	}

	// Write command MUST be blocked by proxy and NEVER reach upstream
	_, _ = cli.Write(encodeRESPArray([]string{"SET", "foo", "baz"}))
	errReply, _ := cbr.ReadString('\n')
	if !strings.HasPrefix(errReply, "-ERR READONLY") {
		t.Fatalf("expected -ERR READONLY block, got %q", errReply)
	}

	upMu.Lock()
	joined := strings.Join(upstreamCmds, "|")
	upMu.Unlock()
	if strings.Contains(joined, "SET foo baz") {
		t.Fatalf("blocked SET reached upstream: %s", joined)
	}
	if !strings.Contains(joined, "AUTH real_admin real-redis-secret") && !strings.Contains(joined, "AUTH real-redis-secret") {
		t.Fatalf("expected upstream vault password injection, got: %s", joined)
	}

	logs, _ := st.ListAuditLogs(context.Background(), db.AuditFilter{OpKind: "wire_proxy", Limit: 20})
	if len(logs) < 2 {
		t.Fatalf("expected wire_proxy audit logs, got %d", len(logs))
	}
}

func TestPGWireProxyAuthAndReadOnlyGuard(t *testing.T) {
	upLn, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("listen mock pg: %v", err)
	}
	defer upLn.Close()
	_, pStr, _ := net.SplitHostPort(upLn.Addr().String())
	upPort, _ := strconv.Atoi(pStr)

	go func() {
		c, aErr := upLn.Accept()
		if aErr != nil {
			return
		}
		defer c.Close()
		_, _ = pgReadStartup(c)
		_ = pgWriteAuthCleartext(c)
		pw, _ := pgReadPasswordMessage(c)
		if pw != "real-pg-secret" {
			_ = pgWriteErrorAndReady(c, "28P01", "bad password", false)
			return
		}
		var okAuth [9]byte
		okAuth[0] = 'R'
		binary.BigEndian.PutUint32(okAuth[1:5], 8)
		_, _ = c.Write(okAuth[:])
		_ = pgWriteTypedMsg(c, 'Z', []byte{'I'})

		for {
			mType, _, rErr := pgReadTypedMsg(c)
			if rErr != nil {
				return
			}
			if mType == 'Q' {
				_ = pgWriteTypedMsg(c, 'C', append([]byte("SELECT 1"), 0))
				_ = pgWriteTypedMsg(c, 'Z', []byte{'I'})
			}
		}
	}()

	_, svc, rawTok, cleanup := setupWireProxyFixture(t, "postgresql", "read", upPort, "real-pg-secret")
	defer cleanup()
	svc.Start(context.Background(), Config{PGAddr: "127.0.0.1:0"})
	proxyAddr := svc.Addr("postgresql")

	cli, err := net.DialTimeout("tcp", proxyAddr, 2*time.Second)
	if err != nil {
		t.Fatalf("dial pg proxy: %v", err)
	}
	defer cli.Close()

	// Send StartupMessage
	_ = pgWriteStartup(cli, "alice", "appdb")
	// Expect AuthCleartextPassword
	rType, rBody, _ := pgReadTypedMsg(cli)
	if rType != 'R' || binary.BigEndian.Uint32(rBody[:4]) != 3 {
		t.Fatalf("expected AuthCleartextPassword, got %c %v", rType, rBody)
	}
	// Send ephemeral proxy token
	_ = pgWriteTypedMsg(cli, 'p', append([]byte(rawTok), 0))
	// Expect AuthOK then ReadyForQuery
	for {
		mt, _, rErr := pgReadTypedMsg(cli)
		if rErr != nil {
			t.Fatalf("pg handshake read failed: %v", rErr)
		}
		if mt == 'Z' {
			break
		}
	}

	// SELECT succeeds
	_ = pgWriteTypedMsg(cli, 'Q', append([]byte("SELECT 1"), 0))
	mt, _, _ := pgReadTypedMsg(cli)
	if mt != 'C' {
		t.Fatalf("expected CommandComplete on SELECT, got %c", mt)
	}
	_, _, _ = pgReadTypedMsg(cli) // Z

	// DELETE blocked by proxy
	_ = pgWriteTypedMsg(cli, 'Q', append([]byte("DELETE FROM orders WHERE id = 1"), 0))
	et, eb, _ := pgReadTypedMsg(cli)
	if et != 'E' || !bytes.Contains(eb, []byte("42501")) {
		t.Fatalf("expected PG ErrorResponse 42501 on DELETE, got %c %q", et, string(eb))
	}
}

func TestMySQLWireProxyAuthAndReadOnlyGuard(t *testing.T) {
	upLn, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		t.Fatalf("listen mock mysql: %v", err)
	}
	defer upLn.Close()
	_, pStr, _ := net.SplitHostPort(upLn.Addr().String())
	upPort, _ := strconv.Atoi(pStr)

	go func() {
		c, aErr := upLn.Accept()
		if aErr != nil {
			return
		}
		defer c.Close()
		var salt [20]byte
		copy(salt[:], []byte("12345678901234567890"))
		_ = mysqlWriteInitialHandshake(c, salt[:])
		seq, _, _ := mysqlReadPacket(c)
		_ = mysqlWriteOKPacket(c, seq+1)
		for {
			pSeq, body, rErr := mysqlReadPacket(c)
			if rErr != nil {
				return
			}
			if len(body) > 0 && body[0] == 0x03 {
				_ = mysqlWriteOKPacket(c, pSeq+1)
			}
		}
	}()

	_, svc, rawTok, cleanup := setupWireProxyFixture(t, "mysql", "read", upPort, "real-mysql-secret")
	defer cleanup()
	svc.Start(context.Background(), Config{MySQLAddr: "127.0.0.1:0"})
	proxyAddr := svc.Addr("mysql")

	cli, err := net.DialTimeout("tcp", proxyAddr, 2*time.Second)
	if err != nil {
		t.Fatalf("dial mysql proxy: %v", err)
	}
	defer cli.Close()

	// Read Initial Handshake
	_, _, err = mysqlReadPacket(cli)
	if err != nil {
		t.Fatalf("read mysql greeting: %v", err)
	}
	// Send HandshakeResponse41 passing token in username (works with stock mysql CLI)
	var hs bytes.Buffer
	_ = binary.Write(&hs, binary.LittleEndian, mysqlCapProtocol41|mysqlCapSecureConn|mysqlCapPluginAuth)
	_ = binary.Write(&hs, binary.LittleEndian, uint32(16*1024*1024))
	hs.WriteByte(45)
	hs.Write(make([]byte, 23))
	hs.WriteString(rawTok)
	hs.WriteByte(0)
	hs.WriteByte(0)
	hs.WriteString("mysql_clear_password")
	hs.WriteByte(0)
	_ = mysqlWritePacket(cli, 1, hs.Bytes())

	_, okPkt, err := mysqlReadPacket(cli)
	if err != nil || len(okPkt) == 0 || okPkt[0] != 0x00 {
		t.Fatalf("expected MySQL OK_Packet, got err=%v pkt=%x", err, okPkt)
	}

	// SELECT forwarded
	_ = mysqlWritePacket(cli, 0, append([]byte{0x03}, []byte("SELECT 1")...))
	_, selRes, _ := mysqlReadPacket(cli)
	if len(selRes) == 0 || selRes[0] != 0x00 {
		t.Fatalf("expected OK on SELECT, got %x", selRes)
	}

	// UPDATE blocked
	_ = mysqlWritePacket(cli, 0, append([]byte{0x03}, []byte("UPDATE orders SET a=1")...))
	_, updRes, _ := mysqlReadPacket(cli)
	if len(updRes) == 0 || updRes[0] != 0xff {
		t.Fatalf("expected ERR_Packet (0xff) on UPDATE, got %x", updRes)
	}
}
