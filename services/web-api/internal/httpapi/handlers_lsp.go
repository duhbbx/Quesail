package httpapi

import (
	"context"
	"encoding/json"
	"net/http"
	"strings"
	"sync"
	"time"

	"github.com/gorilla/websocket"
	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/rbac"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

var lspWSUpgrader = websocket.Upgrader{
	ReadBufferSize:  32 * 1024,
	WriteBufferSize: 32 * 1024,
	CheckOrigin: func(r *http.Request) bool {
		return true
	},
}

type lspClientMsg struct {
	Type      string `json:"type"` // doc.open | doc.change | doc.close | completion.req | hover.req | ping
	ReqID     string `json:"reqId,omitempty"`
	TabID     string `json:"tabId,omitempty"`
	AssetID   string `json:"assetId,omitempty"`
	Database  string `json:"database,omitempty"`
	Schema    string `json:"schema,omitempty"`
	Version   int64  `json:"version,omitempty"`
	SQL       string `json:"sql,omitempty"`
	Cursor    int    `json:"cursor,omitempty"`
	MaxItems  int    `json:"maxItems,omitempty"`
	Automatic bool   `json:"automatic,omitempty"`
	Symbol    string `json:"symbol,omitempty"`
}

type lspServerMsg struct {
	Type    string `json:"type"` // doc.diagnostics | completion.res | hover.res | error | pong
	ReqID   string `json:"reqId,omitempty"`
	TabID   string `json:"tabId,omitempty"`
	Version int64  `json:"version,omitempty"`
	Data    any    `json:"data,omitempty"`
	Error   string `json:"error,omitempty"`
}

type cachedAssetProfile struct {
	asset    db.Asset
	profile  worker.Profile
	loadedAt time.Time
}

type lspTabState struct {
	assetID   string
	database  string
	schema    string
	version   int64
	sql       string
	diagTimer *time.Timer
	diagCancel context.CancelFunc
	compCancel context.CancelFunc
}

func (s *Server) handleWorkbenchLSP(w http.ResponseWriter, r *http.Request) {
	p, ok := rbac.FromContext(r.Context())
	if !ok {
		writeError(w, http.StatusUnauthorized, "unauthorized", "未登录或登录已过期")
		return
	}

	wsConn, err := lspWSUpgrader.Upgrade(w, r, nil)
	if err != nil {
		return
	}
	defer wsConn.Close()

	connCtx, connCancel := context.WithCancel(context.Background())
	defer connCancel()

	var writeMu sync.Mutex
	var closed bool
	sendJSON := func(msg lspServerMsg) {
		raw, err := json.Marshal(msg)
		if err != nil {
			return
		}
		writeMu.Lock()
		defer writeMu.Unlock()
		if closed {
			return
		}
		_ = wsConn.SetWriteDeadline(time.Now().Add(10 * time.Second))
		_ = wsConn.WriteMessage(websocket.TextMessage, raw)
	}

	var assetMu sync.Mutex
	assetCache := make(map[string]cachedAssetProfile)
	resolveAsset := func(ctx context.Context, assetID, database, schema string) (db.Asset, worker.Profile, string, bool) {
		if strings.TrimSpace(assetID) == "" {
			return db.Asset{}, worker.Profile{}, "缺少数据源标识", false
		}
		assetMu.Lock()
		cached, hit := assetCache[assetID]
		assetMu.Unlock()
		if !hit || time.Since(cached.loadedAt) > 60*time.Second {
			asset, err := s.store.GetAssetByID(ctx, assetID)
			if err != nil {
				return db.Asset{}, worker.Profile{}, "目标数据源不存在", false
			}
			prof, err := s.inspection.BuildWorkerProfile(asset)
			if err != nil {
				return db.Asset{}, worker.Profile{}, "解密数据源凭据失败", false
			}
			prof.ReadOnly = true
			cached = cachedAssetProfile{
				asset:    asset,
				profile:  prof,
				loadedAt: time.Now(),
			}
			assetMu.Lock()
			assetCache[assetID] = cached
			assetMu.Unlock()
		}

		targetDB := firstString(database, cached.asset.DBName)
		allowed, err := s.rbac.CanAccessAssetScope(ctx, p, cached.asset, targetDB, schema, "")
		if err != nil || !allowed {
			return db.Asset{}, worker.Profile{}, "无权访问目标数据库", false
		}
		prof := cached.profile
		if targetDB != "" {
			prof.Database = targetDB
		}
		return cached.asset, prof, "", true
	}

	var tabMu sync.Mutex
	tabs := make(map[string]*lspTabState)
	var wg sync.WaitGroup

	defer func() {
		writeMu.Lock()
		closed = true
		writeMu.Unlock()

		tabMu.Lock()
		for _, st := range tabs {
			if st.diagTimer != nil {
				st.diagTimer.Stop()
			}
			if st.diagCancel != nil {
				st.diagCancel()
			}
			if st.compCancel != nil {
				st.compCancel()
			}
		}
		tabs = map[string]*lspTabState{}
		tabMu.Unlock()

		connCancel()
		wg.Wait()
	}()

	runDiagnose := func(tabID string, assetID, database, schema, sqlText string, version int64) {
		defer wg.Done()
		if strings.TrimSpace(sqlText) == "" {
			sendJSON(lspServerMsg{
				Type:    "doc.diagnostics",
				TabID:   tabID,
				Version: version,
				Data: worker.DiagnoseSQLResult{
					Diagnostics: []worker.SQLDiagnostic{},
					Statements:  []worker.SQLStatementSummary{},
				},
			})
			return
		}

		tabMu.Lock()
		st := tabs[tabID]
		if st == nil || st.version != version {
			tabMu.Unlock()
			return
		}
		if st.diagCancel != nil {
			st.diagCancel()
		}
		dCtx, dCancel := context.WithTimeout(connCtx, 10*time.Second)
		st.diagCancel = dCancel
		tabMu.Unlock()
		defer dCancel()

		asset, prof, errMsg, okAsset := resolveAsset(dCtx, assetID, database, schema)
		if !okAsset {
			if dCtx.Err() == nil && errMsg != "" {
				sendJSON(lspServerMsg{Type: "error", TabID: tabID, Version: version, Error: errMsg})
			}
			return
		}
		targetDB := firstString(database, asset.DBName)
		res, err := s.worker.DiagnoseSQL(dCtx, worker.DiagnoseSQLParams{
			Driver:       asset.DriverKey,
			Database:     targetDB,
			Schema:       schema,
			SQL:          sqlText,
			TenantUserID: p.User.ID,
			ConnectionID: asset.ID,
			Profile:      &prof,
		})
		if err != nil {
			return
		}
		if lintDiags := s.sqllintDiagnostics(dCtx, sqlText, asset.EnvTier); len(lintDiags) > 0 {
			res.Diagnostics = append(res.Diagnostics, lintDiags...)
		}
		if !res.MetadataFresh {
			s.triggerAsyncMetadataWarm(p.User.ID, asset, targetDB, schema)
		}

		tabMu.Lock()
		cur := tabs[tabID]
		stillCurrent := cur != nil && cur.version == version
		tabMu.Unlock()
		if !stillCurrent {
			return
		}
		sendJSON(lspServerMsg{
			Type:    "doc.diagnostics",
			TabID:   tabID,
			Version: version,
			Data:    res,
		})
	}

	_ = wsConn.SetReadDeadline(time.Now().Add(90 * time.Second))
	wsConn.SetPongHandler(func(string) error {
		return wsConn.SetReadDeadline(time.Now().Add(90 * time.Second))
	})

	for {
		_, raw, err := wsConn.ReadMessage()
		if err != nil {
			return
		}
		_ = wsConn.SetReadDeadline(time.Now().Add(90 * time.Second))

		var msg lspClientMsg
		if err := json.Unmarshal(raw, &msg); err != nil {
			continue
		}

		switch msg.Type {
		case "ping":
			sendJSON(lspServerMsg{Type: "pong", ReqID: msg.ReqID})

		case "doc.close":
			if msg.TabID == "" {
				continue
			}
			tabMu.Lock()
			if st := tabs[msg.TabID]; st != nil {
				if st.diagTimer != nil {
					st.diagTimer.Stop()
				}
				if st.diagCancel != nil {
					st.diagCancel()
				}
				if st.compCancel != nil {
					st.compCancel()
				}
				delete(tabs, msg.TabID)
			}
			tabMu.Unlock()

		case "doc.open", "doc.change":
			if msg.TabID == "" {
				continue
			}
			delay := 250 * time.Millisecond
			if msg.Type == "doc.open" || strings.TrimSpace(msg.SQL) == "" {
				delay = 40 * time.Millisecond
			}
			tabMu.Lock()
			st := tabs[msg.TabID]
			if st == nil {
				st = &lspTabState{}
				tabs[msg.TabID] = st
			}
			if st.diagTimer != nil {
				st.diagTimer.Stop()
			}
			if st.diagCancel != nil {
				st.diagCancel()
				st.diagCancel = nil
			}
			st.assetID = msg.AssetID
			st.database = msg.Database
			st.schema = msg.Schema
			st.version = msg.Version
			st.sql = msg.SQL

			capTabID := msg.TabID
			capAsset := msg.AssetID
			capDB := msg.Database
			capSchema := msg.Schema
			capSQL := msg.SQL
			capVer := msg.Version
			st.diagTimer = time.AfterFunc(delay, func() {
				if connCtx.Err() != nil {
					return
				}
				wg.Add(1)
				go runDiagnose(capTabID, capAsset, capDB, capSchema, capSQL, capVer)
			})
			tabMu.Unlock()

		case "completion.req":
			tabID := msg.TabID
			if tabID == "" {
				tabID = "_default"
			}
			tabMu.Lock()
			st := tabs[tabID]
			if st == nil {
				st = &lspTabState{}
				tabs[tabID] = st
			}
			if st.compCancel != nil {
				st.compCancel()
			}
			cCtx, cCancel := context.WithTimeout(connCtx, 8*time.Second)
			st.compCancel = cCancel
			tabMu.Unlock()

			wg.Add(1)
			go func(m lspClientMsg, ctx context.Context, cancel context.CancelFunc) {
				defer wg.Done()
				defer cancel()

				asset, prof, errMsg, okAsset := resolveAsset(ctx, m.AssetID, m.Database, m.Schema)
				if !okAsset {
					sendJSON(lspServerMsg{
						Type:    "completion.res",
						ReqID:   m.ReqID,
						TabID:   m.TabID,
						Version: m.Version,
						Error:   errMsg,
					})
					return
				}
				targetDB := firstString(m.Database, asset.DBName)
				res, err := s.worker.CompleteSQL(ctx, worker.CompleteSQLParams{
					Driver:       asset.DriverKey,
					Database:     targetDB,
					Schema:       m.Schema,
					SQL:          m.SQL,
					Cursor:       m.Cursor,
					MaxItems:     m.MaxItems,
					Automatic:    m.Automatic,
					TenantUserID: p.User.ID,
					ConnectionID: asset.ID,
					Profile:      &prof,
				})
				if err != nil {
					if ctx.Err() == nil {
						sendJSON(lspServerMsg{
							Type:    "completion.res",
							ReqID:   m.ReqID,
							TabID:   m.TabID,
							Version: m.Version,
							Error:   err.Error(),
						})
					}
					return
				}
				if !rbac.CanManageAllAssets(p) && len(res.Items) > 0 {
					filtered := make([]worker.CompletionItem, 0, len(res.Items))
					for _, item := range res.Items {
						if item.Kind == "table" || item.Kind == "view" || item.Kind == "materializedView" {
							objName := item.Label
							objSchema := m.Schema
							if idx := strings.LastIndex(objName, "."); idx >= 0 && idx+1 < len(objName) {
								objSchema = firstString(objName[:idx], objSchema)
								objName = objName[idx+1:]
							}
							allowed, _ := s.rbac.CanAccessAssetScope(ctx, p, asset, targetDB, objSchema, objName)
							if !allowed {
								continue
							}
						}
						filtered = append(filtered, item)
					}
					res.Items = filtered
				}
				if !res.MetadataFresh {
					s.triggerAsyncMetadataWarm(p.User.ID, asset, targetDB, m.Schema)
				}
				sendJSON(lspServerMsg{
					Type:    "completion.res",
					ReqID:   m.ReqID,
					TabID:   m.TabID,
					Version: m.Version,
					Data:    res,
				})
			}(msg, cCtx, cCancel)

		case "hover.req":
			wg.Add(1)
			go func(m lspClientMsg) {
				defer wg.Done()
				hCtx, hCancel := context.WithTimeout(connCtx, 8*time.Second)
				defer hCancel()

				asset, prof, errMsg, okAsset := resolveAsset(hCtx, m.AssetID, m.Database, m.Schema)
				if !okAsset {
					sendJSON(lspServerMsg{
						Type:    "hover.res",
						ReqID:   m.ReqID,
						TabID:   m.TabID,
						Version: m.Version,
						Error:   errMsg,
					})
					return
				}
				targetDB := firstString(m.Database, asset.DBName)
				res, err := s.worker.SymbolInfo(hCtx, worker.SymbolInfoParams{
					Driver:           asset.DriverKey,
					Database:         targetDB,
					Schema:           m.Schema,
					SQL:              m.SQL,
					Cursor:           m.Cursor,
					Symbol:           m.Symbol,
					TenantUserID:     p.User.ID,
					ConnectionID:     asset.ID,
					Profile:          &prof,
					CollectIfMissing: false,
				})
				if err != nil {
					if hCtx.Err() == nil {
						sendJSON(lspServerMsg{
							Type:    "hover.res",
							ReqID:   m.ReqID,
							TabID:   m.TabID,
							Version: m.Version,
							Error:   err.Error(),
						})
					}
					return
				}
				if !rbac.CanManageAllAssets(p) && res.Found && res.TableName != "" {
					allowed, _ := s.rbac.CanAccessAssetScope(hCtx, p, asset, targetDB, m.Schema, res.TableName)
					if !allowed {
						res = worker.SymbolInfoResult{Found: false, Name: res.Name, From: res.From, To: res.To}
					}
				}
				sendJSON(lspServerMsg{
					Type:    "hover.res",
					ReqID:   m.ReqID,
					TabID:   m.TabID,
					Version: m.Version,
					Data:    res,
				})
			}(msg)
		}
	}
}
