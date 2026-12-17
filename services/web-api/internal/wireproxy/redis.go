package wireproxy

import (
	"bufio"
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"strconv"
	"strings"
)

var mutatingRedisCmds = map[string]bool{
	"SET": true, "SETEX": true, "PSETEX": true, "SETNX": true, "MSET": true, "MSETNX": true, "APPEND": true,
	"INCR": true, "INCRBY": true, "INCRBYFLOAT": true, "DECR": true, "DECRBY": true,
	"DEL": true, "UNLINK": true, "EXPIRE": true, "EXPIREAT": true, "PEXPIRE": true, "PERSIST": true,
	"RENAME": true, "RENAMENX": true, "COPY": true, "RESTORE": true, "MOVE": true,
	"HSET": true, "HSETNX": true, "HMSET": true, "HDEL": true, "HINCRBY": true,
	"LPUSH": true, "RPUSH": true, "LPOP": true, "RPOP": true, "LSET": true, "LREM": true, "LTRIM": true,
	"SADD": true, "SREM": true, "SPOP": true,
	"ZADD": true, "ZREM": true, "ZINCRBY": true, "ZPOPMIN": true, "ZPOPMAX": true,
	"XADD": true, "XDEL": true, "XTRIM": true,
	"FLUSHDB": true, "FLUSHALL": true, "SWAPDB": true,
	"EVAL": true, "EVALSHA": true, "FUNCTION": true,
	"CONFIG": true, "SHUTDOWN": true, "SLAVEOF": true, "REPLICAOF": true, "BGSAVE": true, "SAVE": true, "ACL": true,
}

// IsMutatingRedisCommand reports whether a Redis command modifies data or server configuration.
func IsMutatingRedisCommand(cmd string) bool {
	return mutatingRedisCmds[strings.ToUpper(strings.TrimSpace(cmd))]
}

func (s *Service) serveRedisConn(ctx context.Context, clientConn net.Conn) {
	br := bufio.NewReader(clientConn)

	var authSess *authorizedSession
	var upstream net.Conn
	defer func() {
		if authSess != nil {
			s.closeLiveSession(authSess, upstream)
		}
	}()

	// Pre-authentication handshake loop (handles PING / QUIT / AUTH / HELLO AUTH).
	for authSess == nil {
		args, rawCmd, err := readRESPCommand(br)
		if err != nil {
			return
		}
		if len(args) == 0 {
			continue
		}
		cmd := strings.ToUpper(args[0])
		switch cmd {
		case "PING":
			_, _ = clientConn.Write([]byte("+PONG\r\n"))
		case "QUIT":
			_, _ = clientConn.Write([]byte("+OK\r\n"))
			return
		case "AUTH":
			if len(args) < 2 {
				_, _ = clientConn.Write([]byte("-ERR wrong number of arguments for 'auth' command\r\n"))
				continue
			}
			tok := args[len(args)-1]
			sess, up, aErr := s.authenticateAndDial(ctx, tok, "redis", clientConn)
			if aErr != nil {
				_, _ = fmt.Fprintf(clientConn, "-WRONGPASS %s\r\n", sanitizeRESPLine(aErr.Error()))
				continue
			}
			if uErr := redisAuthUpstream(up, sess.asset.Username, sess.secret.Password); uErr != nil {
				s.closeLiveSession(sess, up)
				_, _ = fmt.Fprintf(clientConn, "-ERR %s\r\n", sanitizeRESPLine(uErr.Error()))
				continue
			}
			authSess = sess
			upstream = up
			_, _ = clientConn.Write([]byte("+OK\r\n"))
		case "HELLO":
			tok := extractHelloAuthToken(args)
			if tok == "" {
				_, _ = clientConn.Write([]byte("-NOAUTH Authentication required. Use AUTH <proxy-token> or HELLO 2 AUTH default <proxy-token>\r\n"))
				continue
			}
			sess, up, aErr := s.authenticateAndDial(ctx, tok, "redis", clientConn)
			if aErr != nil {
				_, _ = fmt.Fprintf(clientConn, "-WRONGPASS %s\r\n", sanitizeRESPLine(aErr.Error()))
				continue
			}
			if uErr := redisAuthUpstream(up, sess.asset.Username, sess.secret.Password); uErr != nil {
				s.closeLiveSession(sess, up)
				_, _ = fmt.Fprintf(clientConn, "-ERR %s\r\n", sanitizeRESPLine(uErr.Error()))
				continue
			}
			authSess = sess
			upstream = up
			// Replay sanitized HELLO without user's proxy token or return simple RESP2 greeting map
			_ = rawCmd
			_, _ = clientConn.Write([]byte("%2\r\n$6\r\nserver\r\n$13\r\nquesail-proxy\r\n$5\r\nproto\r\n:2\r\n"))
		default:
			_, _ = clientConn.Write([]byte("-NOAUTH Authentication required. Run AUTH <proxy-token> first.\r\n"))
		}
	}

	// Authenticated relay loop: upstream->client passthrough + client->upstream command guard.
	errCh := make(chan error, 2)
	go func() {
		_, cErr := io.Copy(clientConn, upstream)
		errCh <- cErr
	}()

	go func() {
		for {
			args, rawCmd, err := readRESPCommand(br)
			if err != nil {
				errCh <- err
				return
			}
			if len(args) == 0 {
				continue
			}
			cmd := strings.ToUpper(args[0])
			if cmd == "PING" {
				// Forward cleanly
			}
			blocked := authSess.readOnly && IsMutatingRedisCommand(cmd)
			s.auditCommand(authSess, clientConn, strings.Join(args, " "), blocked)
			if blocked {
				_, _ = fmt.Fprintf(clientConn, "-ERR READONLY Quesail Wire Proxy: 当前零密码代理仅允许只读命令，已拦截 %s\r\n", cmd)
				continue
			}
			if _, wErr := upstream.Write(rawCmd); wErr != nil {
				errCh <- wErr
				return
			}
		}
	}()

	<-errCh
}

func extractHelloAuthToken(args []string) string {
	for i := 0; i < len(args); i++ {
		if strings.EqualFold(args[i], "AUTH") {
			if i+2 < len(args) {
				return args[i+2]
			}
			if i+1 < len(args) {
				return args[i+1]
			}
		}
	}
	return ""
}

func redisAuthUpstream(upstream net.Conn, user, password string) error {
	if strings.TrimSpace(password) == "" {
		return nil
	}
	var cmd []string
	if strings.TrimSpace(user) != "" && !strings.EqualFold(strings.TrimSpace(user), "default") {
		cmd = []string{"AUTH", user, password}
	} else {
		cmd = []string{"AUTH", password}
	}
	if _, err := upstream.Write(encodeRESPArray(cmd)); err != nil {
		return err
	}
	br := bufio.NewReader(upstream)
	line, err := br.ReadString('\n')
	if err != nil {
		return err
	}
	if strings.HasPrefix(line, "-") {
		return errors.New(strings.TrimSpace(strings.TrimPrefix(line, "-")))
	}
	return nil
}

func encodeRESPArray(args []string) []byte {
	var sb strings.Builder
	fmt.Fprintf(&sb, "*%d\r\n", len(args))
	for _, a := range args {
		fmt.Fprintf(&sb, "$%d\r\n%s\r\n", len(a), a)
	}
	return []byte(sb.String())
}

func readRESPCommand(br *bufio.Reader) ([]string, []byte, error) {
	line, err := br.ReadString('\n')
	if err != nil {
		return nil, nil, err
	}
	trimmed := strings.TrimRight(line, "\r\n")
	if !strings.HasPrefix(trimmed, "*") {
		// Inline command fallback
		fields := strings.Fields(trimmed)
		return fields, []byte(line), nil
	}
	cnt, err := strconv.Atoi(strings.TrimPrefix(trimmed, "*"))
	if err != nil || cnt < 0 || cnt > 10000 {
		return nil, nil, errors.New("invalid RESP array header")
	}
	var rawBuf strings.Builder
	rawBuf.WriteString(line)
	args := make([]string, 0, cnt)
	for i := 0; i < cnt; i++ {
		lenLine, lErr := br.ReadString('\n')
		if lErr != nil {
			return nil, nil, lErr
		}
		rawBuf.WriteString(lenLine)
		trimmedLen := strings.TrimRight(lenLine, "\r\n")
		if !strings.HasPrefix(trimmedLen, "$") {
			return nil, nil, errors.New("expected RESP bulk string header")
		}
		bLen, pErr := strconv.Atoi(strings.TrimPrefix(trimmedLen, "$"))
		if pErr != nil || bLen < 0 || bLen > 16*1024*1024 {
			return nil, nil, errors.New("invalid RESP bulk string length")
		}
		buf := make([]byte, bLen+2)
		if _, rErr := io.ReadFull(br, buf); rErr != nil {
			return nil, nil, rErr
		}
		rawBuf.Write(buf)
		args = append(args, string(buf[:bLen]))
	}
	return args, []byte(rawBuf.String()), nil
}

func sanitizeRESPLine(s string) string {
	return strings.ReplaceAll(strings.ReplaceAll(s, "\r", " "), "\n", " ")
}
