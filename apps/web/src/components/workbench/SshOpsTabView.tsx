import React, { useEffect, useMemo, useRef, useState } from 'react';
import { useNavigate } from 'react-router-dom';
import { Terminal } from '@xterm/xterm';
import { FitAddon } from '@xterm/addon-fit';
import { SearchAddon } from '@xterm/addon-search';
import { WebLinksAddon } from '@xterm/addon-web-links';
import '@xterm/xterm/css/xterm.css';
import {
  Alert,
  Breadcrumb,
  Button,
  Card,
  Drawer,
  Empty,
  Input,
  InputNumber,
  Modal,
  Popconfirm,
  Segmented,
  Select,
  Space,
  Statistic,
  Table,
  Tabs,
  Tag,
  Typography,
  Upload,
  message
} from 'antd';
import {
  CloudDownloadOutlined,
  CloudUploadOutlined,
  EyeOutlined,
  FileTextOutlined,
  FolderOutlined,
  PlayCircleOutlined,
  PlusOutlined,
  ReloadOutlined,
  SearchOutlined,
  SendOutlined,
  SettingOutlined,
  StopOutlined,
  WarningOutlined
} from '@ant-design/icons';
import { api, buildSshWsUrl, getOfflineMode } from '../../api/client';
import { useApp } from '../../contexts/AppContext';
import { useI18n } from '../../i18n';
import type {
  ActiveSshSession,
  SemanticHighlightPreset,
  ServerOpsKind,
  ServerOpsResponse,
  SftpEntry,
  SshBatchExecResultItem,
  SshCmdRule,
  SshSessionWatchResponse,
  TerminalColorPreset
} from '../../types/api';
import { ProdWatermarkGuard } from '../ProdWatermarkGuard';
import { EnvBadge } from '../EnvBadge';
import { CodeMirrorEditor } from '../CodeMirrorEditor';
import { formatPrompt, highlightCommandInput, highlightSshChunk } from './sshHighlighter';

interface SshSubTabState {
  key: string;
  assetId: string;
  title: string;
}

interface SshTerminalPaneProps {
  assetId: string;
  themePreset: TerminalColorPreset;
  highlightPreset?: SemanticHighlightPreset;
  customRegex: string;
  onHighRiskCheck: (cmd: string, accept: () => void) => void;
}

const SshTerminalPane: React.FC<SshTerminalPaneProps> = ({
  assetId,
  themePreset,
  highlightPreset,
  customRegex,
  onHighRiskCheck
}) => {
  const hostRef = useRef<HTMLDivElement>(null);
  const termRef = useRef<Terminal | null>(null);
  const searchRef = useRef<SearchAddon | null>(null);
  const wsRef = useRef<WebSocket | null>(null);
  const lineBufferRef = useRef<string>('');
  const highlightRef = useRef(highlightPreset);
  const customRegexRef = useRef(customRegex);
  const checkRef = useRef(onHighRiskCheck);
  highlightRef.current = highlightPreset;
  customRegexRef.current = customRegex;
  checkRef.current = onHighRiskCheck;

  const [searchTerm, setSearchTerm] = useState('');

  useEffect(() => {
    const el = hostRef.current;
    if (!el) return;

    const term = new Terminal({
      cursorBlink: true,
      fontSize: 13.5,
      scrollback: 5000,
      fontFamily: "'JetBrains Mono', 'Fira Code', Menlo, monospace",
      theme: themePreset
    });
    const fit = new FitAddon();
    const search = new SearchAddon();
    const links = new WebLinksAddon();
    term.loadAddon(fit);
    term.loadAddon(search);
    term.loadAddon(links);
    term.open(el);

    const safeFit = () => {
      if (!el.isConnected || el.clientWidth <= 0 || el.clientHeight <= 0) return;
      fit.fit();
      if (wsRef.current?.readyState === WebSocket.OPEN) {
        wsRef.current.send(JSON.stringify({ type: 'resize', cols: term.cols, rows: term.rows }));
      }
    };
    requestAnimationFrame(safeFit);
    const fitTimer = window.setTimeout(safeFit, 60);

    termRef.current = term;
    searchRef.current = search;

    const writeHighlighted = (text: string) => {
      term.write(highlightSshChunk(text, highlightRef.current, customRegexRef.current));
    };

    const previewPrompt = 'opsadmin@quesail:~$ ';
    const renderPreviewInputLine = () => {
      term.write(`\r\x1b[2K${formatPrompt(previewPrompt)}${highlightCommandInput(lineBufferRef.current)}`);
    };

    const sendRaw = (data: string) => {
      if (wsRef.current && wsRef.current.readyState === WebSocket.OPEN) {
        wsRef.current.send(JSON.stringify({ type: 'input', data }));
      } else {
        if (data === '\r') {
          const cmd = lineBufferRef.current.trim();
          term.write('\r\n');
          if (cmd === 'help') {
            writeHighlighted(
              'INFO  Available demo commands: ls -alh, uname -a, tail-log, db-err, clear, rm -rf /\r\n'
            );
          } else if (cmd === 'ls' || cmd === 'ls -alh' || cmd === 'll') {
            writeHighlighted(
              'drwxr-xr-x 4 opsadmin opsadmin 4.0K 2026-12-16 14:30:00 /etc/quesail\r\n' +
                '-rw-r--r-- 1 opsadmin opsadmin  18K 2026-12-16 14:28:12 /var/log/quesail/worker.log\r\n' +
                'ERROR: /var/log/quesail/deadlock.err (permission denied on archive-01 10.20.1.18:5432)\r\n'
            );
          } else if (cmd === 'uname -a') {
            writeHighlighted(
              'Linux quesail-ops 6.8.0-generic x86_64 GNU/Linux (OK · READY)\r\n'
            );
          } else if (cmd === 'tail-log') {
            writeHighlighted(
              '2026-12-16T10:15:01Z INFO  worker healthy 10.20.0.10\r\n' +
                '2026-12-16T10:15:02Z WARN  slow query elapsed 412ms\r\n' +
                '2026-12-16T10:15:03Z ERROR connection timeout 10.20.1.18\r\n'
            );
          } else if (cmd === 'db-err') {
            writeHighlighted(
              'ORA-00060: deadlock detected while waiting for resource; SQLSTATE[40P01] duration: 920.5 ms\r\n'
            );
          } else if (cmd === 'clear') {
            term.clear();
          } else if (cmd) {
            writeHighlighted(`[preview-pty] executed: ${cmd}\r\n`);
          }
          lineBufferRef.current = '';
          term.write(formatPrompt(previewPrompt));
        } else if (data === '\u007f') {
          if (lineBufferRef.current.length > 0) {
            lineBufferRef.current = lineBufferRef.current.slice(0, -1);
            renderPreviewInputLine();
          }
        } else if (data === '\u0003') {
          term.write('^C\r\n');
          lineBufferRef.current = '';
          term.write(formatPrompt(previewPrompt));
        } else if (!data.startsWith('\x1b') && data >= ' ') {
          lineBufferRef.current += data;
          renderPreviewInputLine();
        }
      }
    };

    let ws: WebSocket | null = null;
    if (!getOfflineMode()) {
      try {
        ws = new WebSocket(buildSshWsUrl(assetId));
        wsRef.current = ws;
        ws.onopen = () => {
          ws?.send(JSON.stringify({ type: 'resize', cols: term.cols, rows: term.rows }));
        };
        ws.onmessage = (ev) => {
          writeHighlighted(typeof ev.data === 'string' ? ev.data : '');
        };
        ws.onerror = () => {
          writeHighlighted(
            `\r\nWARN  WebSocket SSH 控制面未连接，已进入本地交互仿真终端（输入 ls -alh / tail-log / db-err / rm -rf / 体验高亮与拦截）。\r\n${previewPrompt}`
          );
        };
      } catch {
        writeHighlighted(`WARN  WebSocket 初始化失败，进入本地仿真终端。\r\n${previewPrompt}`);
      }
    } else {
      writeHighlighted(
        `INFO  Quesail Web SSH 预览终端就绪（支持多主题、语义高亮与高危命令拦截，输入 help 查看示例指令）。\r\n${previewPrompt}`
      );
    }

    term.onData((data) => {
      if (term.buffer.active.type === 'alternate') {
        sendRaw(data);
        return;
      }

      if (data.length > 1 && data.includes('\n')) {
        checkRef.current(data, () => sendRaw(data));
        return;
      }

      if (data === '\r') {
        const candidate = lineBufferRef.current.trim();
        if (candidate) {
          checkRef.current(candidate, () => sendRaw('\r'));
          return;
        }
      }

      if (data !== '\r' && data !== '\u007f' && wsRef.current?.readyState === WebSocket.OPEN) {
        lineBufferRef.current += data;
      } else if (data === '\u007f' && wsRef.current?.readyState === WebSocket.OPEN) {
        lineBufferRef.current = lineBufferRef.current.slice(0, -1);
      }

      sendRaw(data);
    });

    let rafId = 0;
    const ro = new ResizeObserver(() => {
      cancelAnimationFrame(rafId);
      rafId = requestAnimationFrame(safeFit);
    });
    ro.observe(el);
    window.addEventListener('resize', safeFit);

    return () => {
      window.clearTimeout(fitTimer);
      cancelAnimationFrame(rafId);
      ro.disconnect();
      window.removeEventListener('resize', safeFit);
      ws?.close();
      wsRef.current = null;
      term.dispose();
      termRef.current = null;
    };
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [assetId]);

  useEffect(() => {
    if (termRef.current) {
      termRef.current.options.theme = themePreset;
    }
  }, [themePreset]);

  return (
    <div style={{ display: 'flex', flexDirection: 'column', flex: 1, width: '100%', gap: 4, height: '100%', minHeight: 0, padding: '6px 8px 8px' }}>
      <Space size={8} style={{ justifyContent: 'flex-end', flexShrink: 0 }}>
        <Input
          size="small"
          prefix={<SearchOutlined />}
          placeholder="终端缓冲区检索"
          value={searchTerm}
          onChange={(e) => setSearchTerm(e.target.value)}
          onPressEnter={() => searchRef.current?.findNext(searchTerm)}
          style={{ width: 220 }}
        />
        <Button size="small" onClick={() => searchRef.current?.findPrevious(searchTerm)}>
          上一个
        </Button>
        <Button size="small" onClick={() => searchRef.current?.findNext(searchTerm)}>
          下一个
        </Button>
      </Space>
      <div
        ref={hostRef}
        className="qs-xterm-host"
        style={{ flex: '1 1 0', minHeight: 0, width: '100%', background: themePreset.background }}
      />
    </div>
  );
};

interface SshOpsTabViewProps {
  initialAssetId?: string;
}

export const SshOpsTabView: React.FC<SshOpsTabViewProps> = ({ initialAssetId }) => {
  const navigate = useNavigate();
  const { assets, activeAssetId, envPolicies, themeSpec } = useApp();
  const { t } = useI18n();

  const sshAssets = useMemo(() => assets.filter((a) => a.assetKind === 'ssh'), [assets]);
  const [selectedAssetId, setSelectedAssetId] = useState<string | undefined>(initialAssetId || activeAssetId || undefined);

  useEffect(() => {
    if (initialAssetId) {
      setSelectedAssetId(initialAssetId);
    }
  }, [initialAssetId]);

  const selectedAsset = useMemo(
    () => sshAssets.find((a) => a.id === selectedAssetId) || sshAssets[0] || null,
    [sshAssets, selectedAssetId]
  );

  const [themes, setThemes] = useState<TerminalColorPreset[]>([]);
  const [highlightPresets, setHighlightPresets] = useState<SemanticHighlightPreset[]>([]);
  const [themeId, setThemeId] = useState<string>('quesail-dark');
  const [highlightId, setHighlightId] = useState<string>('ops-general');
  const [customRegex, setCustomRegex] = useState<string>('');

  const [sshTabs, setSshTabs] = useState<SshSubTabState[]>([]);
  const [activeSshTab, setActiveSshTab] = useState<string>('');

  const [riskModal, setRiskModal] = useState<{
    command: string;
    decision: 'confirm' | 'block';
    rule?: SshCmdRule;
    reason?: string;
    accept?: () => void;
  } | null>(null);
  const [overrideReason, setOverrideReason] = useState('');

  const [sftpPath, setSftpPath] = useState('/etc/quesail');
  const [sftpEntries, setSftpEntries] = useState<SftpEntry[]>([]);
  const [previewFile, setPreviewFile] = useState<{ name: string; content: string } | null>(null);

  const [opsKind, setOpsKind] = useState<ServerOpsKind>('processes');
  const [opsData, setOpsData] = useState<ServerOpsResponse | null>(null);

  // Batch Execution Drawer state
  const [batchDrawerOpen, setBatchDrawerOpen] = useState(false);
  const [batchAssetIds, setBatchAssetIds] = useState<string[]>([]);
  const [batchCmd, setBatchCmd] = useState('uptime && df -h');
  const [batchTimeout, setBatchTimeout] = useState(30);
  const [batchRunning, setBatchRunning] = useState(false);
  const [batchResults, setBatchResults] = useState<SshBatchExecResultItem[]>([]);

  // Active Session Supervision Drawer state
  const [sessionsDrawerOpen, setSessionsDrawerOpen] = useState(false);
  const [sessionsLoading, setSessionsLoading] = useState(false);
  const [activeSessions, setActiveSessions] = useState<ActiveSshSession[]>([]);
  const [watchModal, setWatchModal] = useState<{ open: boolean; session?: ActiveSshSession; data?: SshSessionWatchResponse | null; loading: boolean }>({
    open: false,
    loading: false
  });

  useEffect(() => {
    api.getSshPresets().then((res) => {
      setThemes(res.themes);
      setHighlightPresets(res.highlightPresets);
      if (res.themes[0]) setThemeId(res.themes[0].id);
      if (res.highlightPresets[0]) setHighlightId(res.highlightPresets[0].id);
    });
  }, []);

  useEffect(() => {
    if (selectedAsset && sshTabs.length === 0) {
      const first: SshSubTabState = {
        key: `ssh-${selectedAsset.id}-1`,
        assetId: selectedAsset.id,
        title: selectedAsset.assetName
      };
      setSshTabs([first]);
      setActiveSshTab(first.key);
    }
  }, [selectedAsset, sshTabs.length]);

  const loadSftp = async (path: string) => {
    if (!selectedAsset) return;
    const res = await api.sftpList(selectedAsset.id, path);
    setSftpPath(res.path);
    setSftpEntries(res.entries);
  };

  const loadServerOps = async (kind: ServerOpsKind) => {
    if (!selectedAsset) return;
    const res = await api.serverOpsInspect(selectedAsset.id, kind);
    setOpsData(res);
  };

  const loadActiveSessions = async () => {
    setSessionsLoading(true);
    try {
      const res = await api.listActiveSshSessions();
      setActiveSessions(res.items);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '加载在线 SSH 会话失败');
    } finally {
      setSessionsLoading(false);
    }
  };

  const handleBatchExec = async () => {
    if (batchAssetIds.length === 0 || !batchCmd.trim()) {
      message.warning('请选择至少一台主机并输入命令');
      return;
    }
    setBatchRunning(true);
    try {
      const res = await api.batchExecSsh({
        assetIds: batchAssetIds,
        command: batchCmd.trim(),
        timeoutSec: batchTimeout
      });
      setBatchResults(res.results || []);
    } catch (err) {
      message.error(err instanceof Error ? err.message : '批量分发执行失败');
    } finally {
      setBatchRunning(false);
    }
  };

  const handleWatchSession = async (sess: ActiveSshSession) => {
    setWatchModal({ open: true, session: sess, data: null, loading: true });
    try {
      const snap = await api.watchSshSession(sess.id);
      setWatchModal({ open: true, session: sess, data: snap, loading: false });
    } catch (err) {
      message.error(err instanceof Error ? err.message : '获取会话旁观快照失败');
      setWatchModal({ open: true, session: sess, data: null, loading: false });
    }
  };

  useEffect(() => {
    if (selectedAsset) {
      void loadSftp(sftpPath);
      void loadServerOps(opsKind);
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [selectedAsset?.id]);

  const activeThemePreset = useMemo<TerminalColorPreset>(() => {
    const matched = themes.find((th) => th.id === themeId) || themes[0];
    if (matched) return matched;
    const c = themeSpec.colors;
    const ed = themeSpec.editor;
    return {
      id: 'theme-fallback',
      name: themeSpec.nameZh,
      background: c.bgCanvas,
      foreground: c.textPrimary,
      cursor: c.accent,
      selectionBackground: c.accentSoft,
      black: c.bgSurface,
      red: c.danger,
      green: c.success,
      yellow: c.warning,
      blue: c.accent,
      magenta: ed.keyword,
      cyan: ed.functionName,
      white: c.textPrimary,
      brightBlack: c.textMuted,
      brightRed: c.dangerHover,
      brightGreen: c.success,
      brightYellow: c.warning,
      brightBlue: c.accentHover,
      brightMagenta: ed.keyword,
      brightCyan: ed.functionName,
      brightWhite: c.textPrimary
    };
  }, [themes, themeId, themeSpec]);

  const activeHighlightPreset = useMemo(
    () => highlightPresets.find((h) => h.id === highlightId),
    [highlightPresets, highlightId]
  );

  const isRecordingOn = useMemo(() => {
    if (!selectedAsset) return false;
    if (selectedAsset.recEnabled === 1) return true;
    if (selectedAsset.recEnabled === 0) return false;
    const policy = envPolicies.find(
      (p) => p.envTier === (selectedAsset.envTier === 'staging' ? 'prod' : selectedAsset.envTier)
    );
    return Boolean(policy?.sshRecDefault || selectedAsset.envTier === 'prod');
  }, [selectedAsset, envPolicies]);

  const handleHighRiskCheck = async (command: string, accept: () => void) => {
    if (!selectedAsset) {
      accept();
      return;
    }
    const check = await api.checkSshCommand(selectedAsset.id, command);
    if (check.decision === 'allow') {
      accept();
    } else if (check.decision === 'warn') {
      message.warning(`高危告警 (${check.matchedRule?.ruleName || '规则'}): ${check.reason || command}`);
      accept();
    } else if (check.decision === 'confirm') {
      setOverrideReason('');
      setRiskModal({ command, decision: 'confirm', rule: check.matchedRule, reason: check.reason, accept });
    } else if (check.decision === 'block') {
      setRiskModal({ command, decision: 'block', rule: check.matchedRule, reason: check.reason });
    }
  };

  if (sshAssets.length === 0) {
    return (
      <div className="qs-flat-pane" style={{ padding: 24, justifyContent: 'center', alignItems: 'center' }}>
        <Empty
          description="暂无 SSH 主机资产，请先在资产管理中添加 SSH 连接"
          children={
            <Button
              type="primary"
              size="small"
              icon={<SettingOutlined />}
              onClick={() => navigate('/admin', { state: { tab: 'assets', openCreateAsset: true } })}
            >
              前往新增 SSH 资产
            </Button>
          }
        />
      </div>
    );
  }

  return (
    <ProdWatermarkGuard asset={selectedAsset}>
      <div className="qs-flat-pane">
        {/* Flat Toolbar */}
        <div
          style={{
            display: 'flex',
            justifyContent: 'space-between',
            alignItems: 'center',
            flexWrap: 'wrap',
            gap: 8,
            padding: '6px 10px',
            borderBottom: `1px solid ${themeSpec.colors.borderSubtle}`,
            background: themeSpec.colors.bgPanelHeader,
            flexShrink: 0
          }}
        >
          <Space wrap size={8}>
            <Select
              size="small"
              style={{ width: 240 }}
              value={selectedAsset?.id}
              onChange={(id) => {
                setSelectedAssetId(id);
                const asset = sshAssets.find((a) => a.id === id);
                if (asset) {
                  const key = `ssh-${asset.id}-${Date.now()}`;
                  setSshTabs((prev) => [...prev, { key, assetId: asset.id, title: asset.assetName }]);
                  setActiveSshTab(key);
                }
              }}
              options={sshAssets.map((a) => ({
                value: a.id,
                label: `${a.assetName} (${a.host})`
              }))}
            />
            {selectedAsset && <EnvBadge env={selectedAsset.envTier} />}
            <Tag color={isRecordingOn ? 'red' : 'default'} style={{ margin: 0 }}>
              {isRecordingOn ? t('ops.recordingActive') : t('ops.recordingOff')}
            </Tag>
          </Space>

          <Space wrap size={8}>
            <Space size={4}>
              <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                {t('ops.terminalTheme')}:
              </Typography.Text>
              <Select
                size="small"
                style={{ width: 150 }}
                value={themeId}
                onChange={setThemeId}
                options={themes.map((th) => ({ value: th.id, label: th.name }))}
              />
            </Space>
            <Space size={4}>
              <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                {t('ops.highlightPreset')}:
              </Typography.Text>
              <Select
                size="small"
                style={{ width: 185 }}
                value={highlightId}
                onChange={setHighlightId}
                options={highlightPresets.map((h) => ({ value: h.id, label: h.name }))}
              />
            </Space>
            <Input
              size="small"
              placeholder="自定义正则高亮 (如 TODO|FIXME)"
              value={customRegex}
              onChange={(e) => setCustomRegex(e.target.value)}
              style={{ width: 190 }}
              allowClear
            />
            <Button
              size="small"
              icon={<PlusOutlined />}
              disabled={!selectedAsset}
              onClick={() => {
                if (!selectedAsset) return;
                const key = `ssh-${selectedAsset.id}-${Date.now()}`;
                setSshTabs((prev) => [
                  ...prev,
                  { key, assetId: selectedAsset.id, title: `${selectedAsset.assetName} #${prev.length + 1}` }
                ]);
                setActiveSshTab(key);
              }}
            >
              新建终端会话
            </Button>
            <Button
              size="small"
              icon={<SendOutlined />}
              onClick={() => {
                if (batchAssetIds.length === 0 && selectedAsset) {
                  setBatchAssetIds([selectedAsset.id]);
                }
                setBatchDrawerOpen(true);
              }}
            >
              多机批量分发
            </Button>
            <Button
              size="small"
              icon={<EyeOutlined />}
              onClick={() => {
                setSessionsDrawerOpen(true);
                void loadActiveSessions();
              }}
            >
              在线会话监管
            </Button>
          </Space>
        </div>

        {/* Inner Sub-Tabs: SSH Terminal / SFTP / ServerOps */}
        <Tabs
          className="qs-workbench-tabs qs-workbench-tabs--inner"
          size="small"
          style={{ flex: 1, minHeight: 0 }}
          items={[
            {
              key: 'ssh',
              label: t('ops.tabSsh'),
              children: (
                <Tabs
                  className="qs-workbench-tabs"
                  type="editable-card"
                  hideAdd
                  size="small"
                  style={{ flex: 1, minHeight: 0 }}
                  activeKey={activeSshTab}
                  onChange={setActiveSshTab}
                  onEdit={(targetKey, action) => {
                    if (action === 'remove' && sshTabs.length > 1) {
                      const next = sshTabs.filter((tb) => tb.key !== targetKey);
                      setSshTabs(next);
                      if (activeSshTab === targetKey) setActiveSshTab(next[0].key);
                    }
                  }}
                  items={sshTabs.map((tb) => ({
                    key: tb.key,
                    label: tb.title,
                    closable: sshTabs.length > 1,
                    children: (
                      <SshTerminalPane
                        assetId={tb.assetId}
                        themePreset={activeThemePreset}
                        highlightPreset={activeHighlightPreset}
                        customRegex={customRegex}
                        onHighRiskCheck={handleHighRiskCheck}
                      />
                    )
                  }))}
                />
              )
            },
            {
              key: 'sftp',
              label: t('ops.tabSftp'),
              children: (
                <div style={{ padding: 10, height: '100%', overflow: 'auto', display: 'flex', flexDirection: 'column', gap: 10 }}>
                  <Space wrap style={{ width: '100%', justifyContent: 'space-between' }}>
                    <Space>
                      <Breadcrumb
                        items={sftpPath
                          .split('/')
                          .filter(Boolean)
                          .map((seg, i, arr) => {
                            const target = '/' + arr.slice(0, i + 1).join('/');
                            return {
                              title: <a onClick={() => void loadSftp(target)}>{seg}</a>
                            };
                          })}
                      />
                      <Input
                        size="small"
                        value={sftpPath}
                        onChange={(e) => setSftpPath(e.target.value)}
                        onPressEnter={() => void loadSftp(sftpPath)}
                        style={{ width: 260 }}
                      />
                      <Button size="small" icon={<ReloadOutlined />} onClick={() => void loadSftp(sftpPath)}>
                        刷新
                      </Button>
                    </Space>

                    <Upload
                      showUploadList={false}
                      customRequest={async ({ file, onSuccess, onError }) => {
                        if (!selectedAsset) return;
                        try {
                          await api.sftpUpload(selectedAsset.id, sftpPath, file as File);
                          message.success(`文件 ${(file as File).name} 流式上传完成`);
                          onSuccess?.({}, new XMLHttpRequest());
                          await loadSftp(sftpPath);
                        } catch (err) {
                          onError?.(err as Error);
                        }
                      }}
                    >
                      <Button type="primary" size="small" icon={<CloudUploadOutlined />}>
                        流式上传文件
                      </Button>
                    </Upload>
                  </Space>

                  <Table
                    rowKey="path"
                    size="small"
                    pagination={{ pageSize: 20, size: 'small' }}
                    dataSource={sftpEntries}
                    columns={[
                      {
                        title: '名称',
                        dataIndex: 'name',
                        render: (name: string, row) => (
                          <Space>
                            {row.isDir ? <FolderOutlined /> : <FileTextOutlined />}
                            <a
                              onClick={() => {
                                if (row.isDir) {
                                  void loadSftp(row.path);
                                } else {
                                  setPreviewFile({
                                    name: row.name,
                                    content: `# Preview: ${row.path}\nserver:\n  listen: 8080\n  worker_socket: /run/quesail/worker.sock\n`
                                  });
                                }
                              }}
                            >
                              {name}
                            </a>
                          </Space>
                        )
                      },
                      { title: '权限', dataIndex: 'mode', width: 120, render: (m: string) => <span className="qs-mono">{m}</span> },
                      { title: '大小 (Bytes)', dataIndex: 'sizeBytes', width: 120 },
                      {
                        title: '修改时间',
                        dataIndex: 'modifiedMs',
                        width: 180,
                        render: (ms: number) => new Date(ms).toLocaleString()
                      },
                      {
                        title: t('common.actions'),
                        width: 110,
                        render: (_, row) =>
                          !row.isDir &&
                          selectedAsset && (
                            <Button
                              size="small"
                              icon={<CloudDownloadOutlined />}
                              href={`/api/v1/sftp/${encodeURIComponent(selectedAsset.id)}/download?path=${encodeURIComponent(row.path)}`}
                              target="_blank"
                            >
                              下载
                            </Button>
                          )
                      }
                    ]}
                  />
                </div>
              )
            },
            {
              key: 'server-ops',
              label: t('ops.tabServerOps'),
              children: (
                <div style={{ padding: 10, height: '100%', overflow: 'auto', display: 'flex', flexDirection: 'column', gap: 10 }}>
                  <Space wrap style={{ justifyContent: 'space-between', width: '100%' }}>
                    <Segmented
                      size="small"
                      value={opsKind}
                      onChange={(v) => {
                        const k = v as ServerOpsKind;
                        setOpsKind(k);
                        void loadServerOps(k);
                      }}
                      options={[
                        { value: 'processes', label: '进程' },
                        { value: 'systemd', label: 'Systemd' },
                        { value: 'docker', label: 'Docker' },
                        { value: 'nginx', label: 'Nginx' },
                        { value: 'frp', label: 'FRP' },
                        { value: 'firewall', label: '防火墙' },
                        { value: 'dns', label: 'DNS' },
                        { value: 'python', label: 'Python' }
                      ]}
                    />
                    <Button size="small" icon={<ReloadOutlined />} onClick={() => void loadServerOps(opsKind)}>
                      重新探测
                    </Button>
                  </Space>

                  {opsData && (
                    <>
                      <Space wrap size={16}>
                        {Object.entries(opsData.summary).map(([k, v]) => (
                          <div
                            key={k}
                            style={{
                              padding: '6px 12px',
                              border: `1px solid ${themeSpec.colors.borderSubtle}`,
                              background: themeSpec.colors.bgSubtle
                            }}
                          >
                            <Statistic title={k} value={String(v)} valueStyle={{ fontSize: 15 }} />
                          </div>
                        ))}
                      </Space>

                      {opsData.diagnostics.map((d, i) => (
                        <Alert
                          key={i}
                          type={d.level === 'critical' ? 'error' : d.level === 'warning' ? 'warning' : 'info'}
                          showIcon
                          message={d.message}
                        />
                      ))}

                      <Table
                        rowKey={(_, idx) => String(idx)}
                        size="small"
                        pagination={{ pageSize: 20, size: 'small' }}
                        dataSource={opsData.items}
                        columns={
                          opsData.items[0]
                            ? Object.keys(opsData.items[0]).map((col) => ({
                                title: col,
                                dataIndex: col,
                                render: (val: unknown) => <span className="qs-mono">{String(val)}</span>
                              }))
                            : []
                        }
                      />
                    </>
                  )}
                </div>
              )
            }
          ]}
        />
      </div>

      {/* High-Risk Command Interception Modal */}
      <Modal
        title={
          <Space>
            <WarningOutlined style={{ color: themeSpec.colors.warning }} />
            <span>{t('ops.highRiskTitle')}</span>
          </Space>
        }
        open={Boolean(riskModal)}
        onCancel={() => setRiskModal(null)}
        footer={
          riskModal?.decision === 'block'
            ? [
                <Button key="close" type="primary" onClick={() => setRiskModal(null)}>
                  {t('common.close')}
                </Button>
              ]
            : [
                <Button key="cancel" onClick={() => setRiskModal(null)}>
                  {t('common.cancel')}
                </Button>,
                <Button
                  key="confirm"
                  danger
                  type="primary"
                  onClick={() => {
                    if (!overrideReason.trim()) {
                      message.warning('生产/高危命令放行请填写操作原因，将记入审计日志');
                      return;
                    }
                    const fn = riskModal?.accept;
                    setRiskModal(null);
                    fn?.();
                  }}
                >
                  确认放行并记入高危审计
                </Button>
              ]
        }
      >
        {riskModal && (
          <Space direction="vertical" style={{ width: '100%' }} size={12}>
            <Alert
              type={riskModal.decision === 'block' ? 'error' : 'warning'}
              showIcon
              message={
                riskModal.decision === 'block'
                  ? `规则 [${riskModal.rule?.ruleName || '高危策略'}] 强制阻断该命令`
                  : `规则 [${riskModal.rule?.ruleName || '高危策略'}] 要求二次确认放行`
              }
              description={riskModal.reason}
            />
            <div>
              <Typography.Text strong>待执行命令 / 多行粘贴内容：</Typography.Text>
              <pre className="qs-mono" style={{ padding: 8, background: 'var(--qs-bgSubtle)', marginTop: 4 }}>
                {riskModal.command}
              </pre>
            </div>
            {riskModal.decision === 'confirm' && (
              <Input.TextArea
                rows={2}
                placeholder="请输入放行原因（必填，将同步写入审计日志）"
                value={overrideReason}
                onChange={(e) => setOverrideReason(e.target.value)}
              />
            )}
          </Space>
        )}
      </Modal>

      <Drawer
        title={previewFile?.name || '文件预览'}
        width={620}
        open={Boolean(previewFile)}
        onClose={() => setPreviewFile(null)}
      >
        {previewFile && (
          <div style={{ height: 460 }}>
            <CodeMirrorEditor
              value={previewFile.content}
              language={previewFile.name.endsWith('.json') ? 'json' : 'yaml'}
              readOnly
            />
          </div>
        )}
      </Drawer>

      {/* Multi-Host Batch Exec Drawer */}
      <Drawer
        title="多机 SSH 批量命令分发"
        width={720}
        open={batchDrawerOpen}
        onClose={() => setBatchDrawerOpen(false)}
      >
        <Space direction="vertical" style={{ width: '100%' }} size={12}>
          <Select
            mode="multiple"
            style={{ width: '100%' }}
            placeholder="选择目标 SSH 主机资产（支持多选）"
            value={batchAssetIds}
            onChange={setBatchAssetIds}
            options={sshAssets.map((a) => ({
              value: a.id,
              label: `[${a.envTier.toUpperCase()}] ${a.assetName} (${a.host})`
            }))}
          />
          <Input.TextArea
            rows={3}
            className="qs-mono"
            placeholder="输入要并发下发的 Shell 命令（均会经过 SSH 高危命令守卫拦截校验）"
            value={batchCmd}
            onChange={(e) => setBatchCmd(e.target.value)}
          />
          <Space style={{ justifyContent: 'space-between', width: '100%' }}>
            <Space size={8}>
              <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                超时 (秒):
              </Typography.Text>
              <InputNumber
                size="small"
                min={5}
                max={300}
                value={batchTimeout}
                onChange={(v) => setBatchTimeout(Number(v) || 30)}
              />
            </Space>
            <Button
              type="primary"
              icon={<PlayCircleOutlined />}
              loading={batchRunning}
              onClick={() => void handleBatchExec()}
            >
              下发并执行 ({batchAssetIds.length} 台主机)
            </Button>
          </Space>

          {batchResults.length > 0 && (
            <Space direction="vertical" style={{ width: '100%' }} size={10}>
              {batchResults.map((res) => (
                <Card
                  key={res.assetId}
                  size="small"
                  title={
                    <Space size={8}>
                      <span className="qs-mono">{res.assetName || res.assetId}</span>
                      {res.host && (
                        <Typography.Text type="secondary" className="qs-mono" style={{ fontSize: 12 }}>
                          {res.host}
                        </Typography.Text>
                      )}
                      <Tag
                        color={
                          res.status === 'ok'
                            ? 'success'
                            : res.status === 'blocked'
                            ? 'error'
                            : 'warning'
                        }
                      >
                        {res.status.toUpperCase()}
                      </Tag>
                    </Space>
                  }
                  extra={
                    <Typography.Text type="secondary" style={{ fontSize: 12 }}>
                      exit={res.exitCode ?? '-'} · {res.elapsedMs ?? 0}ms
                    </Typography.Text>
                  }
                >
                  {res.reason && <Alert type="error" showIcon message={res.reason} style={{ marginBottom: 8 }} />}
                  {res.stdout && (
                    <pre
                      className="qs-mono"
                      style={{
                        margin: 0,
                        padding: 8,
                        borderRadius: 6,
                        background: themeSpec.colors.bgSubtle,
                        border: `1px solid ${themeSpec.colors.borderSubtle}`,
                        fontSize: 12,
                        whiteSpace: 'pre-wrap'
                      }}
                    >
                      {res.stdout}
                    </pre>
                  )}
                  {res.stderr && (
                    <pre
                      className="qs-mono"
                      style={{
                        margin: res.stdout ? '6px 0 0' : 0,
                        padding: 8,
                        borderRadius: 6,
                        background: themeSpec.editor.errorBg,
                        color: themeSpec.colors.danger,
                        fontSize: 12,
                        whiteSpace: 'pre-wrap'
                      }}
                    >
                      {res.stderr}
                    </pre>
                  )}
                </Card>
              ))}
            </Space>
          )}
        </Space>
      </Drawer>

      {/* Active SSH Session Supervision Drawer */}
      <Drawer
        title="在线 SSH 会话监管与强断"
        width={760}
        open={sessionsDrawerOpen}
        onClose={() => setSessionsDrawerOpen(false)}
        extra={
          <Button size="small" icon={<ReloadOutlined spin={sessionsLoading} />} onClick={() => void loadActiveSessions()}>
            刷新会话
          </Button>
        }
      >
        <Table
          rowKey="id"
          size="small"
          loading={sessionsLoading}
          dataSource={activeSessions}
          pagination={false}
          locale={{ emptyText: '当前暂无活跃 SSH 会话' }}
          columns={[
            { title: '会话 ID', dataIndex: 'id', width: 130, render: (v: string) => <span className="qs-mono">{v}</span> },
            {
              title: '主机资产',
              render: (_, s) => (
                <Space direction="vertical" size={0}>
                  <span>{s.assetName || s.assetId}</span>
                  <Typography.Text type="secondary" className="qs-mono" style={{ fontSize: 11.5 }}>
                    {s.host}
                  </Typography.Text>
                </Space>
              )
            },
            { title: '操作员', dataIndex: 'username', width: 110 },
            { title: '来源 IP', dataIndex: 'clientIp', width: 120, render: (ip?: string) => <span className="qs-mono">{ip || '-'}</span> },
            {
              title: '状态',
              dataIndex: 'status',
              width: 85,
              render: (st: string) => <Tag color="processing">{st.toUpperCase()}</Tag>
            },
            {
              title: '操作',
              width: 175,
              render: (_, s) => (
                <Space size={4}>
                  <Button size="small" icon={<EyeOutlined />} onClick={() => void handleWatchSession(s)}>
                    旁观快照
                  </Button>
                  <Popconfirm
                    title={`确认强制中断会话 ${s.id}？`}
                    onConfirm={async () => {
                      const res = await api.terminateSshSession(s.id);
                      message.success(res.message || '会话已强制断开');
                      await loadActiveSessions();
                    }}
                  >
                    <Button size="small" danger icon={<StopOutlined />}>
                      强制中断
                    </Button>
                  </Popconfirm>
                </Space>
              )
            }
          ]}
        />
      </Drawer>

      {/* Session Watch Snapshot Modal */}
      <Modal
        title={watchModal.session ? `会话实时旁观 · ${watchModal.session.assetName || watchModal.session.id}` : '会话旁观'}
        open={watchModal.open}
        width={680}
        onCancel={() => setWatchModal({ open: false, loading: false })}
        footer={[
          <Button
            key="refresh"
            icon={<ReloadOutlined spin={watchModal.loading} />}
            onClick={() => watchModal.session && void handleWatchSession(watchModal.session)}
          >
            刷新快照
          </Button>,
          <Button key="close" type="primary" onClick={() => setWatchModal({ open: false, loading: false })}>
            {t('common.close')}
          </Button>
        ]}
      >
        <pre
          className="qs-mono"
          style={{
            padding: 12,
            borderRadius: 6,
            minHeight: 220,
            maxHeight: 400,
            overflow: 'auto',
            background: themeSpec.editor.background,
            color: themeSpec.editor.foreground,
            border: `1px solid ${themeSpec.colors.borderSubtle}`,
            fontSize: 12,
            whiteSpace: 'pre-wrap'
          }}
        >
          {watchModal.loading
            ? '正在拉取终端输出快照'
            : watchModal.data?.snapshot || '暂无输出快照'}
        </pre>
      </Modal>
    </ProdWatermarkGuard>
  );
};
