package wireproxy

import (
	"bytes"
	"context"
	"crypto/hmac"
	"crypto/md5"
	"crypto/rand"
	"crypto/sha256"
	"encoding/base64"
	"encoding/binary"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"net"
	"strconv"
	"strings"
)

func (s *Service) servePGConn(ctx context.Context, clientConn net.Conn) {
	startupParams, err := pgReadStartup(clientConn)
	if err != nil {
		return
	}

	// Ask client for cleartext password (contains ephemeral wire proxy token).
	if err := pgWriteAuthCleartext(clientConn); err != nil {
		return
	}
	rawToken, err := pgReadPasswordMessage(clientConn)
	if err != nil {
		return
	}
	if rawToken == "" && strings.HasPrefix(startupParams["user"], "qsp_") {
		rawToken = startupParams["user"]
	}

	authSess, upstream, err := s.authenticateAndDial(ctx, rawToken, "postgresql", clientConn)
	if err != nil {
		_ = pgWriteErrorAndReady(clientConn, "28P01", err.Error(), false)
		return
	}
	defer s.closeLiveSession(authSess, upstream)

	upstreamUser := firstNonEmpty(authSess.asset.Username, "postgres")
	upstreamDB := firstNonEmpty(authSess.targetDB, startupParams["database"], upstreamUser)
	if err := pgWriteStartup(upstream, upstreamUser, upstreamDB); err != nil {
		_ = pgWriteErrorAndReady(clientConn, "08006", err.Error(), false)
		return
	}

	if err := pgCompleteUpstreamAuth(upstream, upstreamUser, authSess.secret.Password, clientConn); err != nil {
		_ = pgWriteErrorAndReady(clientConn, "28P01", err.Error(), false)
		return
	}

	errCh := make(chan error, 2)
	// Upstream -> Client passthrough
	go func() {
		_, cErr := io.Copy(clientConn, upstream)
		errCh <- cErr
	}()

	// Client -> Upstream inspector (Q SimpleQuery / P Parse)
	go func() {
		skipUntilSync := false
		for {
			msgType, body, rErr := pgReadTypedMsg(clientConn)
			if rErr != nil {
				errCh <- rErr
				return
			}
			if skipUntilSync {
				if msgType == 'S' {
					skipUntilSync = false
					_ = pgWriteErrorAndReady(clientConn, "42501", "Quesail Wire Proxy: 当前零密码连接为只读模式，禁止执行写操作/DDL", true)
				}
				continue
			}

			if msgType == 'Q' || msgType == 'P' {
				sqlText := extractPGQueryText(msgType, body)
				blocked := authSess.readOnly && IsMutatingSQL(sqlText)
				s.auditCommand(authSess, clientConn, sqlText, blocked)
				if blocked {
					if msgType == 'Q' {
						_ = pgWriteErrorAndReady(clientConn, "42501", "Quesail Wire Proxy: 当前零密码连接为只读模式，禁止执行写操作/DDL", true)
					} else {
						skipUntilSync = true
					}
					continue
				}
			}

			if err := pgWriteTypedMsg(upstream, msgType, body); err != nil {
				errCh <- err
				return
			}
		}
	}()

	<-errCh
}

func pgReadStartup(conn net.Conn) (map[string]string, error) {
	for {
		var lenBuf [4]byte
		if _, err := io.ReadFull(conn, lenBuf[:]); err != nil {
			return nil, err
		}
		totalLen := int(binary.BigEndian.Uint32(lenBuf[:]))
		if totalLen < 8 || totalLen > 65536 {
			return nil, errors.New("invalid PostgreSQL startup packet")
		}
		body := make([]byte, totalLen-4)
		if _, err := io.ReadFull(conn, body); err != nil {
			return nil, err
		}
		proto := binary.BigEndian.Uint32(body[:4])
		if proto == 80877103 { // SSLRequest
			if _, err := conn.Write([]byte{'N'}); err != nil {
				return nil, err
			}
			continue
		}
		if proto == 80877102 { // CancelRequest
			return nil, errors.New("cancel request unsupported")
		}
		params := map[string]string{}
		parts := bytes.Split(body[4:], []byte{0})
		for i := 0; i+1 < len(parts); i += 2 {
			k := string(parts[i])
			if k == "" {
				break
			}
			params[k] = string(parts[i+1])
		}
		return params, nil
	}
}

func pgWriteStartup(conn net.Conn, user, database string) error {
	var buf bytes.Buffer
	_ = binary.Write(&buf, binary.BigEndian, uint32(0))
	_ = binary.Write(&buf, binary.BigEndian, uint32(196608))
	buf.WriteString("user")
	buf.WriteByte(0)
	buf.WriteString(user)
	buf.WriteByte(0)
	if database != "" {
		buf.WriteString("database")
		buf.WriteByte(0)
		buf.WriteString(database)
		buf.WriteByte(0)
	}
	buf.WriteByte(0)
	b := buf.Bytes()
	binary.BigEndian.PutUint32(b[:4], uint32(len(b)))
	_, err := conn.Write(b)
	return err
}

func pgWriteAuthCleartext(conn net.Conn) error {
	var b [9]byte
	b[0] = 'R'
	binary.BigEndian.PutUint32(b[1:5], 8)
	binary.BigEndian.PutUint32(b[5:9], 3)
	_, err := conn.Write(b[:])
	return err
}

func pgReadPasswordMessage(conn net.Conn) (string, error) {
	msgType, body, err := pgReadTypedMsg(conn)
	if err != nil {
		return "", err
	}
	if msgType != 'p' {
		return "", errors.New("expected PostgreSQL password message")
	}
	return strings.TrimRight(string(body), "\x00"), nil
}

func pgReadTypedMsg(r io.Reader) (byte, []byte, error) {
	var hdr [5]byte
	if _, err := io.ReadFull(r, hdr[:]); err != nil {
		return 0, nil, err
	}
	msgLen := int(binary.BigEndian.Uint32(hdr[1:5]))
	if msgLen < 4 || msgLen > 32*1024*1024 {
		return 0, nil, fmt.Errorf("invalid pg frame length: %d", msgLen)
	}
	body := make([]byte, msgLen-4)
	if _, err := io.ReadFull(r, body); err != nil {
		return 0, nil, err
	}
	return hdr[0], body, nil
}

func pgWriteTypedMsg(w io.Writer, msgType byte, body []byte) error {
	var hdr [5]byte
	hdr[0] = msgType
	binary.BigEndian.PutUint32(hdr[1:5], uint32(4+len(body)))
	if _, err := w.Write(hdr[:]); err != nil {
		return err
	}
	if len(body) > 0 {
		_, err := w.Write(body)
		return err
	}
	return nil
}

func pgWriteErrorAndReady(w io.Writer, sqlState, msg string, ready bool) error {
	var b bytes.Buffer
	b.WriteByte('S')
	b.WriteString("ERROR")
	b.WriteByte(0)
	b.WriteByte('C')
	b.WriteString(sqlState)
	b.WriteByte(0)
	b.WriteByte('M')
	b.WriteString(msg)
	b.WriteByte(0)
	b.WriteByte(0)
	if err := pgWriteTypedMsg(w, 'E', b.Bytes()); err != nil {
		return err
	}
	if ready {
		return pgWriteTypedMsg(w, 'Z', []byte{'I'})
	}
	return nil
}

func extractPGQueryText(msgType byte, body []byte) string {
	if msgType == 'Q' {
		return strings.TrimRight(string(body), "\x00")
	}
	// Parse ('P'): stmtName\0 + query\0 + paramTypes...
	idx := bytes.IndexByte(body, 0)
	if idx < 0 || idx+1 >= len(body) {
		return ""
	}
	rest := body[idx+1:]
	if end := bytes.IndexByte(rest, 0); end >= 0 {
		return string(rest[:end])
	}
	return string(rest)
}

func pgCompleteUpstreamAuth(upstream net.Conn, user, password string, clientConn net.Conn) error {
	var scramState *pgScramClient
	for {
		msgType, body, err := pgReadTypedMsg(upstream)
		if err != nil {
			return err
		}
		switch msgType {
		case 'R':
			if len(body) < 4 {
				return errors.New("short pg auth frame")
			}
			authType := binary.BigEndian.Uint32(body[:4])
			switch authType {
			case 0: // AuthOK -> forward AuthOK to client and keep draining until ReadyForQuery
				if err := pgWriteTypedMsg(clientConn, 'R', body); err != nil {
					return err
				}
			case 3: // CleartextPassword
				pwMsg := append([]byte(password), 0)
				if err := pgWriteTypedMsg(upstream, 'p', pwMsg); err != nil {
					return err
				}
			case 5: // MD5Password
				if len(body) < 8 {
					return errors.New("short pg md5 salt")
				}
				cred := pgMD5(user, password, body[4:8])
				if err := pgWriteTypedMsg(upstream, 'p', append([]byte(cred), 0)); err != nil {
					return err
				}
			case 10: // AuthenticationSASL
				scramState = newPGScramClient(password)
				initial := scramState.clientFirstMessage()
				var payload bytes.Buffer
				payload.WriteString("SCRAM-SHA-256")
				payload.WriteByte(0)
				_ = binary.Write(&payload, binary.BigEndian, uint32(len(initial)))
				payload.WriteString(initial)
				if err := pgWriteTypedMsg(upstream, 'p', payload.Bytes()); err != nil {
					return err
				}
			case 11: // AuthenticationSASLContinue
				if scramState == nil {
					return errors.New("unexpected SASLContinue")
				}
				finalMsg, sErr := scramState.handleServerFirst(string(body[4:]))
				if sErr != nil {
					return sErr
				}
				if err := pgWriteTypedMsg(upstream, 'p', []byte(finalMsg)); err != nil {
					return err
				}
			case 12: // AuthenticationSASLFinal
				// Server signature verified optionally; AuthOK follows next.
			default:
				return fmt.Errorf("不支持的上游 PostgreSQL 认证方式: %d", authType)
			}
		case 'E':
			_ = pgWriteTypedMsg(clientConn, 'E', body)
			return errors.New("上游 PostgreSQL 认证被拒绝")
		case 'Z':
			return pgWriteTypedMsg(clientConn, 'Z', body)
		default:
			if err := pgWriteTypedMsg(clientConn, msgType, body); err != nil {
				return err
			}
		}
	}
}

func pgMD5(user, password string, salt []byte) string {
	h1 := md5.Sum([]byte(password + user))
	s1 := hex.EncodeToString(h1[:])
	h2 := md5.New()
	_, _ = h2.Write([]byte(s1))
	_, _ = h2.Write(salt)
	return "md5" + hex.EncodeToString(h2.Sum(nil))
}

type pgScramClient struct {
	password    string
	clientNonce string
	firstBare   string
}

func newPGScramClient(password string) *pgScramClient {
	b := make([]byte, 18)
	_, _ = rand.Read(b)
	return &pgScramClient{
		password:    password,
		clientNonce: base64.StdEncoding.EncodeToString(b),
	}
}

func (c *pgScramClient) clientFirstMessage() string {
	c.firstBare = "n=,r=" + c.clientNonce
	return "n,," + c.firstBare
}

func (c *pgScramClient) handleServerFirst(serverFirst string) (string, error) {
	var srvNonce, saltB64 string
	var iters int
	for _, part := range strings.Split(serverFirst, ",") {
		switch {
		case strings.HasPrefix(part, "r="):
			srvNonce = strings.TrimPrefix(part, "r=")
		case strings.HasPrefix(part, "s="):
			saltB64 = strings.TrimPrefix(part, "s=")
		case strings.HasPrefix(part, "i="):
			iters, _ = strconv.Atoi(strings.TrimPrefix(part, "i="))
		}
	}
	if !strings.HasPrefix(srvNonce, c.clientNonce) || saltB64 == "" || iters <= 0 {
		return "", errors.New("invalid SCRAM-SHA-256 server challenge")
	}
	salt, err := base64.StdEncoding.DecodeString(saltB64)
	if err != nil {
		return "", err
	}
	saltedPW := pbkdf2HMACSHA256([]byte(c.password), salt, iters, 32)
	clientKey := hmacSHA256(saltedPW, []byte("Client Key"))
	storedKey := sha256.Sum256(clientKey)

	finalWithoutProof := "c=biws,r=" + srvNonce
	authMessage := c.firstBare + "," + serverFirst + "," + finalWithoutProof
	clientSig := hmacSHA256(storedKey[:], []byte(authMessage))
	proof := make([]byte, len(clientKey))
	for i := range clientKey {
		proof[i] = clientKey[i] ^ clientSig[i]
	}
	return finalWithoutProof + ",p=" + base64.StdEncoding.EncodeToString(proof), nil
}

func hmacSHA256(key, data []byte) []byte {
	m := hmac.New(sha256.New, key)
	_, _ = m.Write(data)
	return m.Sum(nil)
}

func pbkdf2HMACSHA256(password, salt []byte, iter, keyLen int) []byte {
	prf := func(data []byte) []byte { return hmacSHA256(password, data) }
	hashLen := 32
	numBlocks := (keyLen + hashLen - 1) / hashLen
	var dk []byte
	for block := 1; block <= numBlocks; block++ {
		var uInput [4]byte
		binary.BigEndian.PutUint32(uInput[:], uint32(block))
		u := prf(append(append([]byte(nil), salt...), uInput[:]...))
		t := append([]byte(nil), u...)
		for i := 2; i <= iter; i++ {
			u = prf(u)
			for j := range t {
				t[j] ^= u[j]
			}
		}
		dk = append(dk, t...)
	}
	return dk[:keyLen]
}

func firstNonEmpty(vals ...string) string {
	for _, v := range vals {
		if strings.TrimSpace(v) != "" {
			return v
		}
	}
	return ""
}
