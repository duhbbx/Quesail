import type { SemanticHighlightPreset } from '../../types/api';

const MAX_HIGHLIGHT_LINE_LEN = 4096;
const ANSI_RESET = '\x1b[0m';

interface Span {
  start: number;
  end: number;
  ansi: string;
  priority: number;
}

const DESTRUCTIVE_COMMANDS = new Set([
  'rm',
  'rmdir',
  'kill',
  'killall',
  'pkill',
  'reboot',
  'shutdown',
  'halt',
  'poweroff',
  'mkfs',
  'dd',
  'drop',
  'truncate'
]);

const KNOWN_COMMANDS = new Set([
  'ls',
  'll',
  'la',
  'cd',
  'pwd',
  'cat',
  'less',
  'more',
  'head',
  'tail',
  'grep',
  'egrep',
  'rg',
  'awk',
  'sed',
  'find',
  'which',
  'whereis',
  'ps',
  'top',
  'htop',
  'df',
  'du',
  'free',
  'uptime',
  'uname',
  'whoami',
  'id',
  'ss',
  'netstat',
  'lsof',
  'curl',
  'wget',
  'ping',
  'dig',
  'nslookup',
  'traceroute',
  'docker',
  'docker-compose',
  'kubectl',
  'helm',
  'systemctl',
  'journalctl',
  'service',
  'nginx',
  'git',
  'mysql',
  'mysqldump',
  'psql',
  'pg_dump',
  'sqlplus',
  'redis-cli',
  'ssh',
  'scp',
  'rsync',
  'tar',
  'gzip',
  'unzip',
  'chmod',
  'chown',
  'mkdir',
  'touch',
  'cp',
  'mv',
  'ln',
  'echo',
  'printf',
  'export',
  'env',
  'vim',
  'vi',
  'nano',
  'sudo',
  'su',
  'help',
  'clear',
  'exit',
  'tail-log',
  'db-err'
]);

const UNIVERSAL_OUTPUT_RULES: Array<{ pattern: string; flags: string; ansi: string; group?: number }> = [
  {
    pattern:
      '\\b(?:error|err|fatal|critical|panic|fail(?:ed|ure)?|exception|permission denied|access denied|command not found|no such file or directory|not found|connection refused|timed?\\s*out|timeout|unreachable|invalid|oomkilled|deadlock|ora-\\d{4,5}|sqlstate\\[[0-9a-z]+\\])\\b',
    flags: 'gi',
    ansi: '\x1b[1;91m'
  },
  {
    pattern: '\\b(?:warn(?:ing)?|deprecated|retry(?:ing)?|slow)\\b',
    flags: 'gi',
    ansi: '\x1b[1;93m'
  },
  {
    pattern: '\\b(?:info|ok|ready|active|running|healthy|succeeded|success|passed|connected|listening|established)\\b',
    flags: 'gi',
    ansi: '\x1b[1;92m'
  },
  {
    pattern: '\\b\\d{4}-\\d{2}-\\d{2}[T ]\\d{2}:\\d{2}:\\d{2}(?:\\.\\d+)?Z?\\b',
    flags: 'g',
    ansi: '\x1b[36m'
  },
  {
    pattern: '\\b(?:\\d{1,3}\\.){3}\\d{1,3}(?::\\d+)?\\b',
    flags: 'g',
    ansi: '\x1b[96m'
  },
  {
    pattern: '^[d\\-lcbps][rwxstST\\-]{9}\\b',
    flags: 'g',
    ansi: '\x1b[33m'
  },
  {
    pattern: '(^|\\s)((?:~|\\.{1,2})?/[A-Za-z0-9._/+:@-]+)',
    flags: 'g',
    ansi: '\x1b[94m',
    group: 2
  }
];

function applyNonOverlappingSpans(text: string, spans: Span[]): string {
  if (spans.length === 0) return text;

  // Higher priority wins; earlier start and longer span tie-break.
  const sorted = [...spans].sort((a, b) => {
    if (b.priority !== a.priority) return b.priority - a.priority;
    if (a.start !== b.start) return a.start - b.start;
    return b.end - a.end;
  });

  const accepted: Span[] = [];
  for (const s of sorted) {
    if (s.end <= s.start) continue;
    const overlaps = accepted.some((k) => s.start < k.end && s.end > k.start);
    if (!overlaps) accepted.push(s);
  }
  accepted.sort((a, b) => a.start - b.start);

  let out = '';
  let cursor = 0;
  for (const s of accepted) {
    if (s.start > cursor) out += text.slice(cursor, s.start);
    out += `${s.ansi}${text.slice(s.start, s.end)}${ANSI_RESET}`;
    cursor = s.end;
  }
  if (cursor < text.length) out += text.slice(cursor);
  return out;
}

function collectRegexSpans(
  text: string,
  pattern: string,
  flags: string,
  ansi: string,
  priority: number,
  targetGroup?: number
): Span[] {
  if (!pattern || !ansi) return [];
  const spans: Span[] = [];
  try {
    const re = new RegExp(pattern, flags.includes('g') ? flags : `${flags}g`);
    let m: RegExpExecArray | null;
    while ((m = re.exec(text)) !== null) {
      if (m[0].length === 0) {
        re.lastIndex += 1;
        continue;
      }
      if (targetGroup && m[targetGroup] !== undefined) {
        const prefixLen = m[1] ? m[1].length : 0;
        const start = m.index + prefixLen;
        const end = start + m[targetGroup].length;
        spans.push({ start, end, ansi, priority });
      } else {
        spans.push({ start: m.index, end: m.index + m[0].length, ansi, priority });
      }
    }
  } catch {
    // ignore invalid regex
  }
  return spans;
}

function renderColoredPrompt(user: string, host: string, pathPart: string, sigil: string, bracketed: boolean): string {
  const userAnsi = user === 'root' ? '\x1b[1;91m' : '\x1b[1;92m';
  const sigilAnsi = sigil === '#' ? '\x1b[1;91m' : '\x1b[1;93m';
  if (bracketed) {
    return (
      `\x1b[2m[\x1b[0m${userAnsi}${user}\x1b[0m\x1b[2m@\x1b[0m\x1b[1;96m${host}\x1b[0m ` +
      `\x1b[1;94m${pathPart}\x1b[0m\x1b[2m]\x1b[0m${sigilAnsi}${sigil}\x1b[0m`
    );
  }
  return (
    `${userAnsi}${user}\x1b[0m\x1b[2m@\x1b[0m\x1b[1;96m${host}\x1b[0m\x1b[2m:\x1b[0m` +
    `\x1b[1;94m${pathPart}\x1b[0m${sigilAnsi}${sigil}\x1b[0m`
  );
}

/**
 * Formats a shell prompt string such as "opsadmin@quesail:~$ " with ANSI colors.
 */
export function formatPrompt(promptText: string): string {
  const colonPrompt = promptText.match(/^([A-Za-z0-9._-]+)@([A-Za-z0-9._-]+):([^$#\r\n]*)([$#])(\s*)$/);
  if (colonPrompt) {
    const [, user, host, pathPart, sigil, ws] = colonPrompt;
    return `${renderColoredPrompt(user, host, pathPart, sigil, false)}${ws}`;
  }
  const bracketPrompt = promptText.match(/^\[([A-Za-z0-9._-]+)@([A-Za-z0-9._-]+)\s+([^\]]+)\]([$#])(\s*)$/);
  if (bracketPrompt) {
    const [, user, host, pathPart, sigil, ws] = bracketPrompt;
    return `${renderColoredPrompt(user, host, pathPart, sigil, true)}${ws}`;
  }
  return `\x1b[1;92m${promptText}${ANSI_RESET}`;
}

/**
 * Syntax-highlights typed shell command lines (command names, flags, paths, quotes, operators).
 */
export function highlightCommandInput(cmdLine: string): string {
  if (!cmdLine || cmdLine.length > MAX_HIGHLIGHT_LINE_LEN) return cmdLine;
  const spans: Span[] = [];

  // 1. Quotes (priority 40)
  spans.push(...collectRegexSpans(cmdLine, '"[^"]*"|\'[^\']*\'', 'g', '\x1b[92m', 40));

  // 2. Shell operators (priority 35)
  spans.push(...collectRegexSpans(cmdLine, '&&|\\|\\||>>|[|><;]', 'g', '\x1b[1;93m', 35));

  // 3. CLI flags (priority 30)
  spans.push(...collectRegexSpans(cmdLine, '(^|\\s)(--?[A-Za-z0-9][A-Za-z0-9_-]*)', 'g', '\x1b[95m', 30, 2));

  // 4. Command verbs at start or after pipe/chain or sudo (priority 28)
  const cmdVerbRe = /(^|(?:&&|\|\||[|;]|sudo)\s+)([A-Za-z0-9._-]+)/g;
  let m: RegExpExecArray | null;
  while ((m = cmdVerbRe.exec(cmdLine)) !== null) {
    const verb = m[2];
    const start = m.index + m[1].length;
    const end = start + verb.length;
    const lower = verb.toLowerCase();
    let ansi = '\x1b[96m';
    if (DESTRUCTIVE_COMMANDS.has(lower)) {
      ansi = '\x1b[1;91m';
    } else if (KNOWN_COMMANDS.has(lower)) {
      ansi = '\x1b[1;96m';
    }
    spans.push({ start, end, ansi, priority: 28 });
  }

  // 5. File paths (priority 20)
  spans.push(...collectRegexSpans(cmdLine, '(^|\\s)((?:~|\\.{1,2})?/[A-Za-z0-9._/+:@-]*)', 'g', '\x1b[94m', 20, 2));

  // 6. Numeric args (priority 12)
  spans.push(...collectRegexSpans(cmdLine, '\\b\\d+(?:\\.\\d+)?[KMGTPkmgtp]?\\b', 'g', '\x1b[93m', 12));

  return applyNonOverlappingSpans(cmdLine, spans);
}

function highlightPlainLine(
  line: string,
  preset: SemanticHighlightPreset | undefined,
  customRegex: string
): string {
  if (!line || line.length > MAX_HIGHLIGHT_LINE_LEN) return line;

  // Match classic bash/zsh prompt: user@host:path$ [optional command]
  const colonPrompt = line.match(/^([A-Za-z0-9._-]+)@([A-Za-z0-9._-]+):([^$#\r\n]*)([$#])(\s*)(.*)$/);
  if (colonPrompt) {
    const [, user, host, pathPart, sigil, ws, trailing] = colonPrompt;
    const prefix = renderColoredPrompt(user, host, pathPart, sigil, false) + ws;
    return trailing ? prefix + highlightCommandInput(trailing) : prefix;
  }

  // Match RHEL/CentOS prompt: [user@host dir]# [optional command]
  const bracketPrompt = line.match(/^\[([A-Za-z0-9._-]+)@([A-Za-z0-9._-]+)\s+([^\]]+)\]([$#])(\s*)(.*)$/);
  if (bracketPrompt) {
    const [, user, host, pathPart, sigil, ws, trailing] = bracketPrompt;
    const prefix = renderColoredPrompt(user, host, pathPart, sigil, true) + ws;
    return trailing ? prefix + highlightCommandInput(trailing) : prefix;
  }

  const spans: Span[] = [];

  // Highest priority: user custom regex
  if (customRegex.trim()) {
    spans.push(...collectRegexSpans(line, customRegex, 'g', '\x1b[1;95m', 100));
  }

  // Medium priority: active preset semantic rules
  if (preset) {
    for (let i = 0; i < preset.rules.length; i++) {
      const rule = preset.rules[i];
      spans.push(...collectRegexSpans(line, rule.pattern, 'g', rule.ansiColor, 60 - i));
    }
  }

  // Baseline priority: universal errors, warnings, info, timestamps, IPs, permissions, paths
  for (let i = 0; i < UNIVERSAL_OUTPUT_RULES.length; i++) {
    const rule = UNIVERSAL_OUTPUT_RULES[i];
    spans.push(
      ...collectRegexSpans(line, rule.pattern, rule.flags, rule.ansi, 30 - i, rule.group)
    );
  }

  return applyNonOverlappingSpans(line, spans);
}

function highlightPlainSegment(
  segment: string,
  preset: SemanticHighlightPreset | undefined,
  customRegex: string
): string {
  if (!segment) return segment;
  const parts = segment.split(/(\r\n|\n|\r)/);
  return parts
    .map((part) => {
      if (part === '\r\n' || part === '\n' || part === '\r') return part;
      return highlightPlainLine(part, preset, customRegex);
    })
    .join('');
}

function updateSgrColorState(csiSequence: string, currentlyColored: boolean): boolean {
  // Check SGR sequences ending with 'm'
  if (!csiSequence.startsWith('\x1b[') || !csiSequence.endsWith('m')) {
    return currentlyColored;
  }
  const inner = csiSequence.slice(2, -1);
  if (inner === '') return false;
  const codes = inner.split(';').map((c) => Number(c));
  let next = currentlyColored;
  for (let i = 0; i < codes.length; i++) {
    const code = codes[i];
    if (!Number.isFinite(code) || code === 0 || code === 39) {
      next = false;
    } else if ((code >= 30 && code <= 37) || (code >= 90 && code <= 97)) {
      next = true;
    } else if (code === 38) {
      next = true;
      break;
    }
  }
  return next;
}

/**
 * Highlights terminal output chunks while preserving ANSI escape sequences and existing colored text.
 */
export function highlightSshChunk(
  chunk: string,
  preset: SemanticHighlightPreset | undefined,
  customRegex: string
): string {
  if (!chunk) return chunk;
  if (!chunk.includes('\x1b')) {
    return highlightPlainSegment(chunk, preset, customRegex);
  }

  // Split around ANSI CSI (\x1b[...) and OSC (\x1b]...\x07 or \x1b]...\x1b\\) sequences
  const ansiTokenRe = /\x1b(?:\[[0-9;?]*[A-Za-z]|\][^\x07\x1b]*(?:\x07|\x1b\\))/g;
  let out = '';
  let lastIndex = 0;
  let hasActiveFgColor = false;
  let m: RegExpExecArray | null;

  while ((m = ansiTokenRe.exec(chunk)) !== null) {
    const plain = chunk.slice(lastIndex, m.index);
    if (plain) {
      out += hasActiveFgColor ? plain : highlightPlainSegment(plain, preset, customRegex);
    }
    const seq = m[0];
    out += seq;
    hasActiveFgColor = updateSgrColorState(seq, hasActiveFgColor);
    lastIndex = m.index + seq.length;
  }

  const tail = chunk.slice(lastIndex);
  if (tail) {
    out += hasActiveFgColor ? tail : highlightPlainSegment(tail, preset, customRegex);
  }
  return out;
}
