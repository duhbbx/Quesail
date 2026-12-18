package edgeagent

import (
	"context"
	"crypto/tls"
	"encoding/json"
	"io"
	"log"
	"net"
	"net/http"
	"net/url"
	"os"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/gorilla/websocket"
)

// Client connects from an intranet subnet to Quesail Hub over WebSocket and forwards
// requested TCP streams to local database/SSH endpoints.
type Client struct {
	ServerWSURL  string
	Token        string
	ZoneID       string
	ParentZone   string
	AgentVer     string
	HeartbeatSec int
	TLSConfig    *tls.Config
}

// Run maintains a persistent WebSocket tunnel with exponential-backoff reconnection until ctx cancels.
func (c *Client) Run(ctx context.Context) {
	backoff := time.Second
	for {
		if ctx.Err() != nil {
			return
		}
		err := c.ConnectOnce(ctx)
		if ctx.Err() != nil {
			return
		}
		if err != nil {
			log.Printf("edge-agent disconnected (%v); reconnecting in %s", err, backoff)
		}
		select {
		case <-ctx.Done():
			return
		case <-time.After(backoff):
		}
		backoff *= 2
		if backoff > 30*time.Second {
			backoff = 30 * time.Second
		}
	}
}

// ConnectOnce establishes a single WebSocket tunnel session and handles multiplexed streams until closed.
func (c *Client) ConnectOnce(ctx context.Context) error {
	u, err := url.Parse(strings.TrimSpace(c.ServerWSURL))
	if err != nil {
		return err
	}
	q := u.Query()
	if c.ZoneID != "" && q.Get("zoneId") == "" {
		q.Set("zoneId", c.ZoneID)
	}
	u.RawQuery = q.Encode()

	hostName, _ := os.Hostname()
	headers := http.Header{}
	headers.Set("Authorization", "Bearer "+c.Token)
	headers.Set("X-Quesail-Agent-Version", c.AgentVer)
	headers.Set("X-Quesail-Host-Name", hostName)
	if c.ParentZone != "" {
		headers.Set("X-Quesail-Parent-Zone", c.ParentZone)
	}

	dialer := *websocket.DefaultDialer
	if c.TLSConfig != nil {
		dialer.TLSClientConfig = c.TLSConfig
	}
	ws, _, err := dialer.DialContext(ctx, u.String(), headers)
	if err != nil {
		return err
	}
	defer ws.Close()

	var writeMu sync.Mutex
	sendControl := func(msg ControlMsg) error {
		raw, _ := json.Marshal(msg)
		writeMu.Lock()
		defer writeMu.Unlock()
		_ = ws.SetWriteDeadline(time.Now().Add(10 * time.Second))
		return ws.WriteMessage(websocket.TextMessage, raw)
	}
	sendData := func(streamID string, payload []byte) error {
		frame := encodeDataFrame(streamID, payload)
		writeMu.Lock()
		defer writeMu.Unlock()
		_ = ws.SetWriteDeadline(time.Now().Add(10 * time.Second))
		return ws.WriteMessage(websocket.BinaryMessage, frame)
	}

	var mu sync.Mutex
	conns := make(map[string]net.Conn)
	closeAll := func() {
		mu.Lock()
		for id, tc := range conns {
			_ = tc.Close()
			delete(conns, id)
		}
		mu.Unlock()
	}
	defer closeAll()

	hbCtx, hbCancel := context.WithCancel(ctx)
	defer hbCancel()
	hbInterval := 15 * time.Second
	if c.HeartbeatSec > 0 && c.HeartbeatSec <= 120 {
		hbInterval = time.Duration(c.HeartbeatSec) * time.Second
	}
	go func() {
		ticker := time.NewTicker(hbInterval)
		defer ticker.Stop()
		sendHB := func() {
			mu.Lock()
			cnt := len(conns)
			mu.Unlock()
			_ = sendControl(ControlMsg{
				Type:          "hb",
				AgentVer:      c.AgentVer,
				HostName:      hostName,
				ActiveTunnels: cnt,
			})
		}
		sendHB()
		for {
			select {
			case <-hbCtx.Done():
				return
			case <-ticker.C:
				sendHB()
			}
		}
	}()

	for {
		select {
		case <-ctx.Done():
			return ctx.Err()
		default:
		}
		msgType, data, err := ws.ReadMessage()
		if err != nil {
			return err
		}

		switch msgType {
		case websocket.TextMessage:
			var ctrl ControlMsg
			if json.Unmarshal(data, &ctrl) != nil {
				continue
			}
			switch ctrl.Type {
			case "open":
				go func(req ControlMsg) {
					addr := net.JoinHostPort(req.TargetHost, strconv.Itoa(req.TargetPort))
					tc, dErr := net.DialTimeout("tcp", addr, 6*time.Second)
					if dErr != nil {
						_ = sendControl(ControlMsg{Type: "open_err", StreamID: req.StreamID, Error: dErr.Error()})
						return
					}
					mu.Lock()
					conns[req.StreamID] = tc
					mu.Unlock()
					if err := sendControl(ControlMsg{Type: "open_ok", StreamID: req.StreamID}); err != nil {
						_ = tc.Close()
						mu.Lock()
						delete(conns, req.StreamID)
						mu.Unlock()
						return
					}
					buf := make([]byte, 32*1024)
					for {
						n, rErr := tc.Read(buf)
						if n > 0 {
							if sErr := sendData(req.StreamID, buf[:n]); sErr != nil {
								break
							}
						}
						if rErr != nil {
							if rErr != io.EOF {
								_ = sendControl(ControlMsg{Type: "close", StreamID: req.StreamID, Error: rErr.Error()})
							} else {
								_ = sendControl(ControlMsg{Type: "close", StreamID: req.StreamID})
							}
							break
						}
					}
					_ = tc.Close()
					mu.Lock()
					delete(conns, req.StreamID)
					mu.Unlock()
				}(ctrl)
			case "close":
				mu.Lock()
				tc := conns[ctrl.StreamID]
				delete(conns, ctrl.StreamID)
				mu.Unlock()
				if tc != nil {
					_ = tc.Close()
				}
			}
		case websocket.BinaryMessage:
			streamID, payload, err := decodeDataFrame(data)
			if err != nil {
				continue
			}
			mu.Lock()
			tc := conns[streamID]
			mu.Unlock()
			if tc != nil && len(payload) > 0 {
				if _, wErr := tc.Write(payload); wErr != nil {
					_ = tc.Close()
					mu.Lock()
					delete(conns, streamID)
					mu.Unlock()
					_ = sendControl(ControlMsg{Type: "close", StreamID: streamID})
				}
			}
		}
	}
}
