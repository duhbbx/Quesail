package sshguard

// TerminalTheme defines an xterm.js-compatible color scheme shared with desktop SshTerminal.
type TerminalTheme struct {
	ID         string            `json:"id"`
	Name       string            `json:"name"`
	Background string            `json:"background"`
	Foreground string            `json:"foreground"`
	Cursor     string            `json:"cursor"`
	Selection  string            `json:"selectionBackground"`
	Palette    map[string]string `json:"palette"`
}

// HighlightRule defines a semantic output regex highlight rule.
type HighlightRule struct {
	Name    string `json:"name"`
	Pattern string `json:"pattern"`
	Color   string `json:"color"`
	Bold    bool   `json:"bold,omitempty"`
}

// HighlightPreset groups semantic log/output highlight rules by ops domain.
type HighlightPreset struct {
	ID    string          `json:"id"`
	Name  string          `json:"name"`
	Rules []HighlightRule `json:"rules"`
}

// PresetsResponse is returned by GET /api/v1/ssh/presets.
type PresetsResponse struct {
	Themes           []TerminalTheme   `json:"themes"`
	HighlightPresets []HighlightPreset `json:"highlightPresets"`
}

// BuiltinPresets returns 8 built-in terminal themes and 4 semantic highlight presets.
func BuiltinPresets() PresetsResponse {
	return PresetsResponse{
		Themes: []TerminalTheme{
			{
				ID: "quesail-dark", Name: "Quesail Dark", Background: "#0f1419", Foreground: "#e6edf3", Cursor: "#58a6ff", Selection: "#264f78",
				Palette: map[string]string{"red": "#f85149", "green": "#3fb950", "yellow": "#d29922", "blue": "#58a6ff", "magenta": "#bc8cff", "cyan": "#39c5cf"},
			},
			{
				ID: "quesail-light", Name: "Quesail Light", Background: "#ffffff", Foreground: "#1f2328", Cursor: "#0969da", Selection: "#b6e3ff",
				Palette: map[string]string{"red": "#cf222e", "green": "#116329", "yellow": "#9a6700", "blue": "#0969da", "magenta": "#8250df", "cyan": "#1b7c83"},
			},
			{
				ID: "dracula", Name: "Dracula", Background: "#282a36", Foreground: "#f8f8f2", Cursor: "#f8f8f2", Selection: "#44475a",
				Palette: map[string]string{"red": "#ff5555", "green": "#50fa7b", "yellow": "#f1fa8c", "blue": "#bd93f9", "magenta": "#ff79c6", "cyan": "#8be9fd"},
			},
			{
				ID: "solarized-dark", Name: "Solarized Dark", Background: "#002b36", Foreground: "#839496", Cursor: "#93a1a1", Selection: "#073642",
				Palette: map[string]string{"red": "#dc322f", "green": "#859900", "yellow": "#b58900", "blue": "#268bd2", "magenta": "#d33682", "cyan": "#2aa198"},
			},
			{
				ID: "solarized-light", Name: "Solarized Light", Background: "#fdf6e3", Foreground: "#657b83", Cursor: "#586e75", Selection: "#eee8d5",
				Palette: map[string]string{"red": "#dc322f", "green": "#859900", "yellow": "#b58900", "blue": "#268bd2", "magenta": "#d33682", "cyan": "#2aa198"},
			},
			{
				ID: "tokyo-night", Name: "Tokyo Night", Background: "#1a1b26", Foreground: "#a9b1d6", Cursor: "#c0caf5", Selection: "#33467c",
				Palette: map[string]string{"red": "#f7768e", "green": "#9ece6a", "yellow": "#e0af68", "blue": "#7aa2f7", "magenta": "#bb9af7", "cyan": "#7dcfff"},
			},
			{
				ID: "nord", Name: "Nord", Background: "#2e3440", Foreground: "#d8dee9", Cursor: "#d8dee9", Selection: "#434c5e",
				Palette: map[string]string{"red": "#bf616a", "green": "#a3be8c", "yellow": "#ebcb8b", "blue": "#81a1c1", "magenta": "#b48ead", "cyan": "#88c0d0"},
			},
			{
				ID: "gruvbox-dark", Name: "Gruvbox Dark", Background: "#282828", Foreground: "#ebdbb2", Cursor: "#ebdbb2", Selection: "#504945",
				Palette: map[string]string{"red": "#fb4934", "green": "#b8bb26", "yellow": "#fabd2f", "blue": "#83a598", "magenta": "#d3869b", "cyan": "#8ec07c"},
			},
		},
		HighlightPresets: []HighlightPreset{
			{
				ID: "ops-general", Name: "通用运维日志",
				Rules: []HighlightRule{
					{Name: "Error/Fatal", Pattern: `\b(ERROR|FATAL|CRITICAL|PANIC|FAILED|Exception)\b`, Color: "red", Bold: true},
					{Name: "Warning", Pattern: `\b(WARN|WARNING|DEPRECATED|RETRY)\b`, Color: "yellow", Bold: true},
					{Name: "Success/OK", Pattern: `\b(OK|READY|ACTIVE|RUNNING|SUCCEEDED|200)\b`, Color: "green"},
					{Name: "IPv4", Pattern: `\b(?:\d{1,3}\.){3}\d{1,3}(?::\d+)?\b`, Color: "cyan"},
					{Name: "ISO Timestamp", Pattern: `\b\d{4}-\d{2}-\d{2}[T ]\d{2}:\d{2}:\d{2}(?:\.\d+)?Z?\b`, Color: "blue"},
				},
			},
			{
				ID: "db-logs", Name: "数据库引擎日志",
				Rules: []HighlightRule{
					{Name: "DB Error Code", Pattern: `\b(ORA-\d{5}|ERROR\s+\d{4}|SQLSTATE\[[0-9A-Z]+\]|DEADLOCK)\b`, Color: "red", Bold: true},
					{Name: "Slow Query", Pattern: `\b(Query_time:\s*[\d.]+|duration:\s*[\d.]+\s*ms)\b`, Color: "yellow"},
					{Name: "SQL Keywords", Pattern: `\b(SELECT|INSERT|UPDATE|DELETE|ALTER|CREATE|DROP|COMMIT|ROLLBACK)\b`, Color: "blue", Bold: true},
				},
			},
			{
				ID: "container-k8s", Name: "容器与 K8s 日志",
				Rules: []HighlightRule{
					{Name: "Crash/Evict", Pattern: `\b(CrashLoopBackOff|OOMKilled|ImagePullBackOff|ErrImagePull|Evicted)\b`, Color: "red", Bold: true},
					{Name: "Pending/Terminating", Pattern: `\b(Pending|Terminating|ContainerCreating)\b`, Color: "yellow"},
					{Name: "Running/Healthy", Pattern: `\b(Running|Healthy|Up\s+\d+)\b`, Color: "green"},
				},
			},
			{
				ID: "network-diag", Name: "网络诊断日志",
				Rules: []HighlightRule{
					{Name: "Packet Loss / Timeout", Pattern: `\b(100(\.0+)?%\s+packet\s+loss|timed?\s*out|Connection\s+refused|UNREACHABLE)\b`, Color: "red", Bold: true},
					{Name: "Latency", Pattern: `\btime=[\d.]+\s*ms\b`, Color: "cyan"},
					{Name: "Listen State", Pattern: `\b(LISTEN|ESTABLISHED|SYN_SENT|TIME_WAIT)\b`, Color: "magenta"},
				},
			},
		},
	}
}
