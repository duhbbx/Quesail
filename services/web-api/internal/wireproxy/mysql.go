package wireproxy

import (
	"bytes"
	"context"
	"crypto/rand"
	"crypto/sha1"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"strings"
)

const (
	mysqlCapProtocol41   uint32 = 0x00000200
	mysqlCapSecureConn   uint32 = 0x00008000
	mysqlCapPluginAuth   uint32 = 0x00080000
	mysqlCapConnectWithD uint32 = 0x00000008
)

func (s *Service) serveMySQLConn(ctx context.Context, clientConn net.Conn) {
	var challenge [20]byte
	_, _ = rand.Read(challenge[:])

	if err := mysqlWriteInitialHandshake(clientConn, challenge[:]); err != nil {
		return
	}

	seq, payload, err := mysqlReadPacket(clientConn)
	if err != nil {
		return
	}
	user, authResp, dbName, clientCaps, pluginName, err := mysqlParseHandshakeResponse(payload)
	if err != nil {
		_ = mysqlWriteErrPacket(clientConn, seq+1, 1043, "08S01", err.Error())
		return
	}

	rawToken := ""
	if strings.HasPrefix(user, "qsp_") {
		rawToken = user
	} else if pluginName == "mysql_clear_password" && len(authResp) > 0 {
		rawToken = strings.TrimRight(string(authResp), "\x00")
	} else if len(authResp) > 0 && isPrintableToken(authResp) {
		rawToken = string(bytes.TrimRight(authResp, "\x00"))
	} else if (clientCaps & mysqlCapPluginAuth) != 0 {
		// Ask supporting clients for mysql_clear_password so `-p <token>` works cleanly.
		_ = mysqlWriteAuthSwitch(clientConn, seq+1, "mysql_clear_password")
		swSeq, swPayload, sErr := mysqlReadPacket(clientConn)
		if sErr != nil {
			return
		}
		seq = swSeq
		rawToken = strings.TrimRight(string(swPayload), "\x00")
	}

	authSess, upstream, err := s.authenticateAndDial(ctx, rawToken, "mysql", clientConn)
	if err != nil {
		_ = mysqlWriteErrPacket(clientConn, seq+1, 1045, "28000", err.Error())
		return
	}
	defer s.closeLiveSession(authSess, upstream)

	upstreamDB := firstNonEmpty(authSess.targetDB, dbName, authSess.asset.DBName)
	if err := mysqlCompleteUpstreamAuth(upstream, firstNonEmpty(authSess.asset.Username, "root"), authSess.secret.Password, upstreamDB); err != nil {
		_ = mysqlWriteErrPacket(clientConn, seq+1, 1045, "28000", err.Error())
		return
	}

	// Tell client authentication succeeded.
	if err := mysqlWriteOKPacket(clientConn, seq+1); err != nil {
		return
	}

	errCh := make(chan error, 2)
	// Upstream -> Client passthrough
	go func() {
		_, cErr := io.Copy(clientConn, upstream)
		errCh <- cErr
	}()

	// Client -> Upstream inspector (COM_QUERY 0x03)
	go func() {
		for {
			pktSeq, pktBody, rErr := mysqlReadPacket(clientConn)
			if rErr != nil {
				errCh <- rErr
				return
			}
			if len(pktBody) > 0 && pktBody[0] == 0x03 { // COM_QUERY
				sqlText := string(pktBody[1:])
				blocked := authSess.readOnly && IsMutatingSQL(sqlText)
				s.auditCommand(authSess, clientConn, sqlText, blocked)
				if blocked {
					_ = mysqlWriteErrPacket(clientConn, pktSeq+1, 1290, "HY000", "Quesail Wire Proxy: 当前零密码连接为只读模式，禁止执行写操作/DDL")
					continue
				}
			}
			if err := mysqlWritePacket(upstream, pktSeq, pktBody); err != nil {
				errCh <- err
				return
			}
		}
	}()

	<-errCh
}

func isPrintableToken(b []byte) bool {
	s := strings.TrimRight(string(b), "\x00")
	return strings.HasPrefix(s, "qsp_")
}

func mysqlWriteInitialHandshake(w io.Writer, salt []byte) error {
	var b bytes.Buffer
	b.WriteByte(10) // protocol version 10
	b.WriteString("8.0.36-quesail-proxy")
	b.WriteByte(0)
	_ = binary.Write(&b, binary.LittleEndian, uint32(1)) // connection id
	b.Write(salt[:8])
	b.WriteByte(0)
	caps := mysqlCapProtocol41 | mysqlCapSecureConn | mysqlCapPluginAuth | mysqlCapConnectWithD
	_ = binary.Write(&b, binary.LittleEndian, uint16(caps&0xffff))
	b.WriteByte(45)                                      // utf8mb4_general_ci
	_ = binary.Write(&b, binary.LittleEndian, uint16(2)) // STATUS_AUTOCOMMIT
	_ = binary.Write(&b, binary.LittleEndian, uint16((caps>>16)&0xffff))
	b.WriteByte(21) // auth-plugin-data-len
	b.Write(make([]byte, 10))
	b.Write(salt[8:20])
	b.WriteByte(0)
	b.WriteString("mysql_clear_password")
	b.WriteByte(0)
	return mysqlWritePacket(w, 0, b.Bytes())
}

func mysqlWriteAuthSwitch(w io.Writer, seq byte, plugin string) error {
	var b bytes.Buffer
	b.WriteByte(0xfe)
	b.WriteString(plugin)
	b.WriteByte(0)
	return mysqlWritePacket(w, seq, b.Bytes())
}

func mysqlParseHandshakeResponse(payload []byte) (user string, authResp []byte, dbName string, caps uint32, plugin string, err error) {
	if len(payload) < 32 {
		return "", nil, "", 0, "", errors.New("short MySQL handshake response")
	}
	caps = binary.LittleEndian.Uint32(payload[:4])
	pos := 32
	endUser := bytes.IndexByte(payload[pos:], 0)
	if endUser < 0 {
		return "", nil, "", caps, "", errors.New("missing username in handshake")
	}
	user = string(payload[pos : pos+endUser])
	pos += endUser + 1

	if pos < len(payload) {
		if (caps & mysqlCapSecureConn) != 0 {
			authLen := int(payload[pos])
			pos++
			if pos+authLen <= len(payload) {
				authResp = payload[pos : pos+authLen]
				pos += authLen
			}
		} else {
			endAuth := bytes.IndexByte(payload[pos:], 0)
			if endAuth >= 0 {
				authResp = payload[pos : pos+endAuth]
				pos += endAuth + 1
			}
		}
	}
	if (caps&mysqlCapConnectWithD) != 0 && pos < len(payload) {
		if endDB := bytes.IndexByte(payload[pos:], 0); endDB >= 0 {
			dbName = string(payload[pos : pos+endDB])
			pos += endDB + 1
		}
	}
	if (caps&mysqlCapPluginAuth) != 0 && pos < len(payload) {
		if endPlug := bytes.IndexByte(payload[pos:], 0); endPlug >= 0 {
			plugin = string(payload[pos : pos+endPlug])
		}
	}
	return user, authResp, dbName, caps, plugin, nil
}

func mysqlCompleteUpstreamAuth(upstream net.Conn, user, password, dbName string) error {
	seq, hs, err := mysqlReadPacket(upstream)
	if err != nil {
		return err
	}
	if len(hs) < 5 || hs[0] == 0xff {
		return errors.New("上游 MySQL 握手失败")
	}
	// Parse v10 Initial Handshake: [1B 0x0a][ver\0][4B connID][8B salt1][1B 0x00][2B capLo][1B cs][2B status][2B capHi][1B authLen][10B reserved][salt2\0][plugin\0]
	idx := bytes.IndexByte(hs[1:], 0)
	if idx < 0 {
		return errors.New("invalid upstream MySQL handshake")
	}
	pos := 1 + idx + 1 + 4
	if pos+8+1+2+1+2+2+1+10 > len(hs) {
		return errors.New("truncated upstream MySQL handshake")
	}
	salt1 := hs[pos : pos+8]
	pos += 8 + 1 // filler
	pos += 2 + 1 + 2 + 2
	authLen := int(hs[pos])
	pos += 1 + 10
	salt2Len := authLen - 8 - 1
	if salt2Len < 12 {
		salt2Len = 12
	}
	if pos+salt2Len > len(hs) {
		salt2Len = len(hs) - pos
	}
	salt2 := hs[pos : pos+salt2Len]
	salt := append(append([]byte(nil), salt1...), salt2...)
	if len(salt) > 20 {
		salt = salt[:20]
	}

	authToken := mysqlNativePassword(password, salt)

	var resp bytes.Buffer
	caps := mysqlCapProtocol41 | mysqlCapSecureConn | mysqlCapPluginAuth
	if dbName != "" {
		caps |= mysqlCapConnectWithD
	}
	_ = binary.Write(&resp, binary.LittleEndian, caps)
	_ = binary.Write(&resp, binary.LittleEndian, uint32(16*1024*1024))
	resp.WriteByte(45) // utf8mb4
	resp.Write(make([]byte, 23))
	resp.WriteString(user)
	resp.WriteByte(0)
	resp.WriteByte(byte(len(authToken)))
	resp.Write(authToken)
	if dbName != "" {
		resp.WriteString(dbName)
		resp.WriteByte(0)
	}
	resp.WriteString("mysql_native_password")
	resp.WriteByte(0)

	if err := mysqlWritePacket(upstream, seq+1, resp.Bytes()); err != nil {
		return err
	}

	for {
		rSeq, resPkt, rErr := mysqlReadPacket(upstream)
		if rErr != nil {
			return rErr
		}
		if len(resPkt) == 0 {
			return errors.New("empty upstream auth response")
		}
		switch resPkt[0] {
		case 0x00:
			return nil
		case 0xfe: // AuthSwitchRequest
			plugName := strings.Split(string(resPkt[1:]), "\x00")[0]
			var reply []byte
			if plugName == "mysql_clear_password" {
				reply = append([]byte(password), 0)
			} else {
				// Use remaining data after plugin\0 as scramble if present
				endP := bytes.IndexByte(resPkt[1:], 0)
				scr := salt
				if endP >= 0 && 1+endP+1 < len(resPkt) {
					scr = bytes.TrimRight(resPkt[1+endP+1:], "\x00")
				}
				reply = mysqlNativePassword(password, scr)
			}
			if err := mysqlWritePacket(upstream, rSeq+1, reply); err != nil {
				return err
			}
		case 0xff:
			msg := "上游 MySQL 认证失败"
			if len(resPkt) > 9 {
				msg = string(resPkt[9:])
			}
			return fmt.Errorf("%s", msg)
		default:
			return nil
		}
	}
}

func mysqlNativePassword(password string, salt []byte) []byte {
	if password == "" {
		return nil
	}
	h1 := sha1.Sum([]byte(password))
	h2 := sha1.Sum(h1[:])
	sc := sha1.New()
	_, _ = sc.Write(salt)
	_, _ = sc.Write(h2[:])
	h3 := sc.Sum(nil)
	out := make([]byte, len(h1))
	for i := range h1 {
		out[i] = h1[i] ^ h3[i]
	}
	return out
}

func mysqlReadPacket(r io.Reader) (byte, []byte, error) {
	var hdr [4]byte
	if _, err := io.ReadFull(r, hdr[:]); err != nil {
		return 0, nil, err
	}
	length := int(hdr[0]) | int(hdr[1])<<8 | int(hdr[2])<<16
	seq := hdr[3]
	body := make([]byte, length)
	if length > 0 {
		if _, err := io.ReadFull(r, body); err != nil {
			return seq, nil, err
		}
	}
	return seq, body, nil
}

func mysqlWritePacket(w io.Writer, seq byte, payload []byte) error {
	var hdr [4]byte
	l := len(payload)
	hdr[0] = byte(l & 0xff)
	hdr[1] = byte((l >> 8) & 0xff)
	hdr[2] = byte((l >> 16) & 0xff)
	hdr[3] = seq
	if _, err := w.Write(hdr[:]); err != nil {
		return err
	}
	if l > 0 {
		_, err := w.Write(payload)
		return err
	}
	return nil
}

func mysqlWriteOKPacket(w io.Writer, seq byte) error {
	return mysqlWritePacket(w, seq, []byte{0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00})
}

func mysqlWriteErrPacket(w io.Writer, seq byte, code uint16, sqlState, msg string) error {
	var b bytes.Buffer
	b.WriteByte(0xff)
	_ = binary.Write(&b, binary.LittleEndian, code)
	b.WriteByte('#')
	st := sqlState
	if len(st) != 5 {
		st = "HY000"
	}
	b.WriteString(st)
	b.WriteString(msg)
	return mysqlWritePacket(w, seq, b.Bytes())
}
