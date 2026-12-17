package onlineddl

import (
	"bufio"
	"context"
	"errors"
	"fmt"
	"io"
	"net"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/quesail/quesail/services/web-api/internal/db"
	"github.com/quesail/quesail/services/web-api/internal/events"
	"github.com/quesail/quesail/services/web-api/internal/notify"
	"github.com/quesail/quesail/services/web-api/internal/worker"
)

const maxJobLogLines = 200

type activeJob struct {
	id         string
	tool       string
	socketPath string
	flagFile   string
	cancel     context.CancelFunc
}

// StartRequest defines the parameters to launch an online schema migration job.
type StartRequest struct {
	TicketID  string
	Asset     db.Asset
	Profile   worker.Profile
	Database  string
	AlterSQL  string
	DDLTool   string // gh-ost | pt-osc | native_online
	Options   Options
	ActorName string
	ActorID   string
}

// Manager orchestrates online DDL jobs, UNIX socket control, SSE broadcasting, and notifications.
type Manager struct {
	store  *db.Store
	worker worker.Client
	events *events.Hub

	mu     sync.Mutex
	active map[string]*activeJob
}

// NewManager creates an Online DDL runtime manager.
func NewManager(store *db.Store, workerClient worker.Client, hub *events.Hub) *Manager {
	return &Manager{
		store:  store,
		worker: workerClient,
		events: hub,
		active: make(map[string]*activeJob),
	}
}

// StartJob validates the DDL statement and tool availability, persists the job, and runs it asynchronously.
func (m *Manager) StartJob(ctx context.Context, req StartRequest) (db.OnlineDDLJob, error) {
	parsed, err := ParseAlterSQL(req.AlterSQL)
	if err != nil {
		return db.OnlineDDLJob{}, err
	}
	targetDB := firstNonEmpty(req.Database, parsed.Database, req.Asset.DBName)
	parsed.Database = targetDB
	tool := strings.ToLower(strings.TrimSpace(req.DDLTool))
	if tool == "" {
		tool = "native_online"
	}
	opts := NormalizeOptions(req.Options)

	avail := DetectTools("", "")
	var cmdArgs []string
	var preview string
	var socketPath string
	var flagFile string

	jobID := db.NewUUIDv7()

	switch tool {
	case "gh-ost":
		if !avail.GhostInstalled {
			return db.OnlineDDLJob{}, errors.New("服务器未安装 gh-ost 二进制 (请安装 gh-ost 或设置环境变量 QUESAIL_GHOST_BIN，或切换「原生在线 DDL」)")
		}
		socketPath = filepath.Join(os.TempDir(), fmt.Sprintf("quesail-ghost-%s.sock", jobID[:8]))
		opts.SocketPath = socketPath
		if opts.CutoverMode == "manual" {
			flagFile = filepath.Join(os.TempDir(), fmt.Sprintf("quesail-ghost-cutover-%s.flag", jobID[:8]))
			_ = os.WriteFile(flagFile, []byte("hold\n"), 0o644)
			opts.FlagFile = flagFile
		}
		cmdArgs, preview = BuildCommandPreview("gh-ost", avail.GhostPath, req.Profile.Host, req.Profile.Port, req.Profile.User, req.Profile.Password, targetDB, parsed.Table, parsed.AlterSpec, opts)
	case "pt-osc":
		if !avail.PtoscInstalled {
			return db.OnlineDDLJob{}, errors.New("服务器未安装 pt-online-schema-change 二进制 (请安装 Percona Toolkit 或设置 QUESAIL_PTOSC_BIN，或切换「原生在线 DDL」)")
		}
		cmdArgs, preview = BuildCommandPreview("pt-osc", avail.PtoscPath, req.Profile.Host, req.Profile.Port, req.Profile.User, req.Profile.Password, targetDB, parsed.Table, parsed.AlterSpec, opts)
	case "native_online":
		preview = BuildNativeOnlineSQL(req.Asset.DriverKey, parsed)
	default:
		return db.OnlineDDLJob{}, fmt.Errorf("不支持的 Online DDL 工具: %s", tool)
	}

	job := db.OnlineDDLJob{
		ID:           jobID,
		TicketID:     req.TicketID,
		AssetID:      req.Asset.ID,
		AssetName:    req.Asset.AssetName,
		DatabaseName: targetDB,
		TableName:    parsed.Table,
		AlterSQL:     req.AlterSQL,
		DDLTool:      tool,
		JobState:     "running",
		ProgressPct:  0,
		MaxLoad:      opts.MaxLoad,
		CriticalLoad: opts.CriticalLoad,
		ChunkSize:    opts.ChunkSize,
		CutoverMode:  opts.CutoverMode,
		SocketPath:   socketPath,
		CmdPreview:   preview,
		Logs:         []string{fmt.Sprintf("[%s] 初始化无锁 DDL 任务 (%s): %s.%s", time.Now().Format("15:04:05"), tool, targetDB, parsed.Table)},
		CreatedBy:    req.ActorName,
	}
	saved, err := m.store.UpsertOnlineDDLJob(ctx, job)
	if err != nil {
		cleanupTempFile(flagFile)
		return db.OnlineDDLJob{}, err
	}

	runCtx, cancel := context.WithCancel(context.Background())
	aj := &activeJob{
		id:         saved.ID,
		tool:       tool,
		socketPath: socketPath,
		flagFile:   flagFile,
		cancel:     cancel,
	}
	m.mu.Lock()
	m.active[saved.ID] = aj
	m.mu.Unlock()

	m.broadcastJob(saved)

	if tool == "native_online" {
		go m.runNativeOnline(runCtx, saved, req, preview)
	} else {
		go m.runExternalTool(runCtx, saved, cmdArgs, socketPath, flagFile)
	}
	return saved, nil
}

func (m *Manager) finishActive(jobID string) {
	m.mu.Lock()
	aj, ok := m.active[jobID]
	delete(m.active, jobID)
	m.mu.Unlock()
	if ok {
		aj.cancel()
		cleanupTempFile(aj.socketPath)
		cleanupTempFile(aj.flagFile)
	}
}

func cleanupTempFile(p string) {
	if p != "" {
		_ = os.Remove(p)
	}
}

func appendJobLog(job *db.OnlineDDLJob, line string) {
	if line == "" {
		return
	}
	job.Logs = append(job.Logs, line)
	if len(job.Logs) > maxJobLogLines {
		job.Logs = job.Logs[len(job.Logs)-maxJobLogLines:]
	}
}

func (m *Manager) broadcastJob(job db.OnlineDDLJob) {
	if m.events != nil {
		m.events.Broadcast("online_ddl.progress", map[string]any{
			"jobId":       job.ID,
			"assetId":     job.AssetID,
			"jobState":    job.JobState,
			"progressPct": job.ProgressPct,
			"throttled":   job.Throttled,
			"copiedRows":  job.CopiedRows,
			"totalRows":   job.TotalRows,
			"etaSec":      job.EtaSec,
		})
	}
}

func (m *Manager) notifyCompletion(job db.OnlineDDLJob) {
	ctx, cancel := context.WithTimeout(context.Background(), 6*time.Second)
	defer cancel()
	evKind := "online_ddl.completed"
	sev := "success"
	title := fmt.Sprintf("无锁 DDL 变更完成: %s.%s", job.DatabaseName, job.TableName)
	if job.JobState != "succeeded" {
		evKind = "online_ddl.failed"
		sev = "warning"
		title = fmt.Sprintf("无锁 DDL 变更%s: %s.%s", job.JobState, job.DatabaseName, job.TableName)
	}
	notify.DispatchEvent(ctx, m.store, notify.EventPayload{
		EventKind:  evKind,
		RefID:      job.ID,
		Title:      title,
		Summary:    firstNonEmpty(job.ErrorMsg, fmt.Sprintf("工具: %s，耗时进度: %d%%", job.DDLTool, job.ProgressPct)),
		Severity:   sev,
		SQLSnippet: job.AlterSQL,
		Fields: []notify.EventField{
			{Label: "数据源", Value: firstNonEmpty(job.AssetName, job.AssetID)},
			{Label: "状态", Value: job.JobState},
			{Label: "操作人", Value: job.CreatedBy},
		},
	})
}

func (m *Manager) runNativeOnline(ctx context.Context, job db.OnlineDDLJob, req StartRequest, nativeSQL string) {
	defer m.finishActive(job.ID)

	appendJobLog(&job, fmt.Sprintf("[%s] 执行原生在线 DDL: %s", time.Now().Format("15:04:05"), nativeSQL))
	job.ProgressPct = 20
	_, _ = m.store.UpsertOnlineDDLJob(context.Background(), job)
	m.broadcastJob(job)

	prof := req.Profile
	prof.ReadOnly = false
	res, err := m.worker.Query(ctx, worker.QueryParams{
		RequestID:    db.NewUUIDv7(),
		TenantUserID: req.ActorID,
		Profile:      prof,
		Database:     job.DatabaseName,
		SQL:          nativeSQL,
		TicketExec:   true,
	})

	if ctx.Err() != nil {
		job.JobState = "aborted"
		job.ErrorMsg = "用户手动中止"
		appendJobLog(&job, "[ABORTED] 任务已取消")
	} else if err != nil || res.Error != "" {
		job.JobState = "failed"
		if err != nil {
			job.ErrorMsg = err.Error()
		} else {
			job.ErrorMsg = res.Error
		}
		appendJobLog(&job, "[FAILED] "+job.ErrorMsg)
	} else {
		job.JobState = "succeeded"
		job.ProgressPct = 100
		appendJobLog(&job, fmt.Sprintf("[%s] 原生在线 DDL 执行成功，耗时 %dms", time.Now().Format("15:04:05"), res.ElapsedMs))
	}

	saved, _ := m.store.UpsertOnlineDDLJob(context.Background(), job)
	m.broadcastJob(saved)
	m.notifyCompletion(saved)
}

func (m *Manager) runExternalTool(ctx context.Context, job db.OnlineDDLJob, cmdArgs []string, socketPath, flagFile string) {
	defer m.finishActive(job.ID)

	cmd := exec.CommandContext(ctx, cmdArgs[0], cmdArgs[1:]...)
	pr, pw := io.Pipe()
	cmd.Stdout = pw
	cmd.Stderr = pw

	if err := cmd.Start(); err != nil {
		_ = pw.Close()
		job.JobState = "failed"
		job.ErrorMsg = err.Error()
		appendJobLog(&job, "[ERROR] 启动进程失败: "+err.Error())
		saved, _ := m.store.UpsertOnlineDDLJob(context.Background(), job)
		m.broadcastJob(saved)
		m.notifyCompletion(saved)
		return
	}

	doneScan := make(chan struct{})
	go func() {
		defer close(doneScan)
		scanner := bufio.NewScanner(pr)
		lastFlush := time.Now()
		for scanner.Scan() {
			line := scanner.Text()
			appendJobLog(&job, line)
			if pct, copied, tot, eta, ok := ParseProgressLine(line); ok {
				job.ProgressPct = pct
				if copied > 0 {
					job.CopiedRows = copied
				}
				if tot > 0 {
					job.TotalRows = tot
				}
				job.EtaSec = eta
			}
			if strings.Contains(line, "Postponing cut-over") || strings.Contains(line, "postpone-cut-over-flag-file") {
				job.JobState = "cutting_over"
			}
			if time.Since(lastFlush) >= 800*time.Millisecond {
				_, _ = m.store.UpsertOnlineDDLJob(context.Background(), job)
				m.broadcastJob(job)
				lastFlush = time.Now()
			}
		}
	}()

	waitErr := cmd.Wait()
	_ = pw.Close()
	<-doneScan

	if ctx.Err() != nil {
		job.JobState = "aborted"
		job.ErrorMsg = "任务已被操作人中止"
		appendJobLog(&job, "[ABORTED] 进程已停止")
	} else if waitErr != nil {
		job.JobState = "failed"
		job.ErrorMsg = waitErr.Error()
		appendJobLog(&job, "[FAILED] "+waitErr.Error())
	} else {
		job.JobState = "succeeded"
		job.ProgressPct = 100
		job.EtaSec = 0
		appendJobLog(&job, "[SUCCEEDED] 影子表切换并清理完成")
	}

	cleanupTempFile(socketPath)
	cleanupTempFile(flagFile)
	saved, _ := m.store.UpsertOnlineDDLJob(context.Background(), job)
	m.broadcastJob(saved)
	m.notifyCompletion(saved)
}

// SendUnixSocketCommand sends one interactive control command to a running gh-ost socket and reads the response.
func SendUnixSocketCommand(socketPath, cmdLine string) (string, error) {
	if strings.TrimSpace(socketPath) == "" {
		return "", errors.New("当前任务未挂载 UNIX 控制套接字")
	}
	conn, err := net.DialTimeout("unix", socketPath, 2*time.Second)
	if err != nil {
		return "", err
	}
	defer conn.Close()
	_ = conn.SetDeadline(time.Now().Add(2 * time.Second))
	if !strings.HasSuffix(cmdLine, "\n") {
		cmdLine += "\n"
	}
	if _, err := conn.Write([]byte(cmdLine)); err != nil {
		return "", err
	}
	buf := make([]byte, 2048)
	n, _ := conn.Read(buf)
	return strings.TrimSpace(string(buf[:n])), nil
}

// ControlJob executes live throttle, resume, cut-over, chunk-size update, or abort controls.
func (m *Manager) ControlJob(ctx context.Context, jobID, action, value string) (db.OnlineDDLJob, error) {
	job, err := m.store.GetOnlineDDLJob(ctx, jobID)
	if err != nil {
		return db.OnlineDDLJob{}, err
	}

	m.mu.Lock()
	aj := m.active[jobID]
	m.mu.Unlock()

	act := strings.ToLower(strings.TrimSpace(action))
	switch act {
	case "throttle":
		if job.DDLTool == "gh-ost" && job.SocketPath != "" {
			if reply, sErr := SendUnixSocketCommand(job.SocketPath, "throttle"); sErr != nil {
				return db.OnlineDDLJob{}, sErr
			} else if reply != "" {
				appendJobLog(&job, "[SOCKET throttle] "+reply)
			}
		}
		job.Throttled = true
		job.JobState = "paused"
		appendJobLog(&job, "[CONTROL] 操作人手动开启限流暂停")
	case "no-throttle", "resume":
		if job.DDLTool == "gh-ost" && job.SocketPath != "" {
			if reply, sErr := SendUnixSocketCommand(job.SocketPath, "no-throttle"); sErr != nil {
				return db.OnlineDDLJob{}, sErr
			} else if reply != "" {
				appendJobLog(&job, "[SOCKET no-throttle] "+reply)
			}
		}
		job.Throttled = false
		job.JobState = "running"
		appendJobLog(&job, "[CONTROL] 操作人恢复副本迁移")
	case "update-chunk":
		chunkVal, cErr := strconv.Atoi(strings.TrimSpace(value))
		if cErr != nil || chunkVal < 50 || chunkVal > 50000 {
			return db.OnlineDDLJob{}, errors.New("chunkSize 需在 50~50000 之间")
		}
		if job.DDLTool == "gh-ost" && job.SocketPath != "" {
			if reply, sErr := SendUnixSocketCommand(job.SocketPath, fmt.Sprintf("chunk-size=%d", chunkVal)); sErr != nil {
				return db.OnlineDDLJob{}, sErr
			} else if reply != "" {
				appendJobLog(&job, "[SOCKET chunk-size] "+reply)
			}
		}
		job.ChunkSize = chunkVal
		appendJobLog(&job, fmt.Sprintf("[CONTROL] 调整批次大小 chunk-size=%d", chunkVal))
	case "cutover":
		if aj != nil && aj.flagFile != "" {
			cleanupTempFile(aj.flagFile)
		}
		if job.DDLTool == "gh-ost" && job.SocketPath != "" {
			if reply, sErr := SendUnixSocketCommand(job.SocketPath, "unpostpone"); sErr == nil && reply != "" {
				appendJobLog(&job, "[SOCKET unpostpone] "+reply)
			}
		}
		job.JobState = "cutting_over"
		appendJobLog(&job, "[CONTROL] 触发手动 Cut-Over 切换")
	case "abort":
		if job.DDLTool == "gh-ost" && job.SocketPath != "" {
			_, _ = SendUnixSocketCommand(job.SocketPath, "panic")
		}
		if aj != nil {
			aj.cancel()
		}
		job.JobState = "aborted"
		job.ErrorMsg = "用户手动中止"
		appendJobLog(&job, "[CONTROL] 操作人紧急中止任务")
	default:
		return db.OnlineDDLJob{}, fmt.Errorf("不支持的控制操作: %s", action)
	}

	saved, err := m.store.UpsertOnlineDDLJob(ctx, job)
	if err == nil {
		m.broadcastJob(saved)
	}
	return saved, err
}
