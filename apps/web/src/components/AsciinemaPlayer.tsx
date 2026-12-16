import React, { useEffect, useMemo, useRef, useState } from 'react';
import { Terminal } from '@xterm/xterm';
import { FitAddon } from '@xterm/addon-fit';
import '@xterm/xterm/css/xterm.css';
import { Button, Input, Select, Slider, Space, Tag, Typography } from 'antd';
import {
  CaretRightOutlined,
  PauseOutlined,
  ReloadOutlined,
  SearchOutlined
} from '@ant-design/icons';

interface CastEvent {
  timeSec: number;
  type: 'o' | 'i';
  data: string;
}

interface ParsedCast {
  width: number;
  height: number;
  title?: string;
  durationSec: number;
  events: CastEvent[];
}

function parseAsciicastV2(raw: string): ParsedCast {
  const lines = raw
    .split(/\r?\n/)
    .map((l) => l.trim())
    .filter(Boolean);
  let width = 100;
  let height = 28;
  let title: string | undefined;
  const events: CastEvent[] = [];

  lines.forEach((line, idx) => {
    try {
      const parsed = JSON.parse(line);
      if (idx === 0 && !Array.isArray(parsed) && typeof parsed === 'object') {
        width = Number(parsed.width) || 100;
        height = Number(parsed.height) || 28;
        title = parsed.title;
      } else if (Array.isArray(parsed) && parsed.length >= 3) {
        // Enforce stdout-only safety on playback too
        if (parsed[1] === 'o') {
          events.push({ timeSec: Number(parsed[0]) || 0, type: 'o', data: String(parsed[2]) });
        }
      }
    } catch {
      // skip malformed line
    }
  });

  const durationSec = events.length > 0 ? Math.max(1, events[events.length - 1].timeSec) : 1;
  return { width, height, title, durationSec, events };
}

interface AsciinemaPlayerProps {
  castText: string;
}

export const AsciinemaPlayer: React.FC<AsciinemaPlayerProps> = ({ castText }) => {
  const parsed = useMemo(() => parseAsciicastV2(castText), [castText]);
  const containerRef = useRef<HTMLDivElement>(null);
  const termRef = useRef<Terminal | null>(null);
  const fitRef = useRef<FitAddon | null>(null);

  const [playing, setPlaying] = useState(false);
  const [speed, setSpeed] = useState(1);
  const [currentTime, setCurrentTime] = useState(0);
  const [keyword, setKeyword] = useState('');

  useEffect(() => {
    if (!containerRef.current) return;
    const term = new Terminal({
      cols: parsed.width,
      rows: parsed.height,
      disableStdin: true,
      cursorBlink: false,
      fontSize: 13,
      fontFamily: "'JetBrains Mono', 'Fira Code', Menlo, monospace",
      theme: {
        background: '#111b2e',
        foreground: '#e2e8f0',
        cursor: '#60a5fa'
      }
    });
    const fit = new FitAddon();
    term.loadAddon(fit);
    term.open(containerRef.current);
    fit.fit();
    termRef.current = term;
    fitRef.current = fit;

    return () => {
      term.dispose();
      termRef.current = null;
      fitRef.current = null;
    };
  }, [parsed.width, parsed.height]);

  const renderUpTo = (targetSec: number) => {
    const term = termRef.current;
    if (!term) return;
    term.reset();
    for (const ev of parsed.events) {
      if (ev.timeSec <= targetSec) {
        term.write(ev.data);
      } else {
        break;
      }
    }
  };

  useEffect(() => {
    renderUpTo(currentTime);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [parsed]);

  useEffect(() => {
    if (!playing) return;
    let raf = 0;
    let lastTs = performance.now();

    const tick = (now: number) => {
      const dtSec = ((now - lastTs) / 1000) * speed;
      lastTs = now;
      setCurrentTime((prev) => {
        const next = Math.min(parsed.durationSec, prev + dtSec);
        renderUpTo(next);
        if (next >= parsed.durationSec) {
          setPlaying(false);
        }
        return next;
      });
      raf = requestAnimationFrame(tick);
    };

    raf = requestAnimationFrame(tick);
    return () => cancelAnimationFrame(raf);
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [playing, speed, parsed]);

  const handleJumpKeyword = () => {
    const kw = keyword.trim().toLowerCase();
    if (!kw) return;
    const found = parsed.events.find(
      (ev) => ev.timeSec > currentTime + 0.05 && ev.data.toLowerCase().includes(kw)
    ) || parsed.events.find((ev) => ev.data.toLowerCase().includes(kw));
    if (found) {
      setPlaying(false);
      setCurrentTime(found.timeSec);
      renderUpTo(found.timeSec);
    }
  };

  return (
    <Space direction="vertical" style={{ width: '100%' }} size={10}>
      <Space wrap style={{ width: '100%', justifyContent: 'space-between' }}>
        <Space>
          <Button
            type="primary"
            icon={playing ? <PauseOutlined /> : <CaretRightOutlined />}
            onClick={() => {
              if (!playing && currentTime >= parsed.durationSec) {
                setCurrentTime(0);
                renderUpTo(0);
              }
              setPlaying((p) => !p);
            }}
          >
            {playing ? '暂停' : '播放'}
          </Button>
          <Button
            icon={<ReloadOutlined />}
            onClick={() => {
              setPlaying(false);
              setCurrentTime(0);
              renderUpTo(0);
            }}
          >
            重播
          </Button>
          <Select
            value={speed}
            onChange={setSpeed}
            style={{ width: 88 }}
            options={[
              { value: 0.5, label: '0.5x' },
              { value: 1, label: '1.0x' },
              { value: 2, label: '2.0x' },
              { value: 4, label: '4.0x' }
            ]}
          />
          <Tag color="green">asciinema v2 · stdout-only</Tag>
        </Space>

        <Space>
          <Input
            size="small"
            prefix={<SearchOutlined />}
            placeholder="定位关键字 (如 WARN, worker)"
            value={keyword}
            onChange={(e) => setKeyword(e.target.value)}
            onPressEnter={handleJumpKeyword}
            style={{ width: 220 }}
          />
          <Button size="small" onClick={handleJumpKeyword}>
            跳转
          </Button>
        </Space>
      </Space>

      <div
        ref={containerRef}
        className="qs-xterm-host"
        style={{ height: 360, background: '#111b2e' }}
      />

      <div style={{ display: 'flex', alignItems: 'center', gap: 12 }}>
        <Typography.Text className="qs-mono" style={{ minWidth: 96, fontSize: 12 }}>
          {currentTime.toFixed(1)}s / {parsed.durationSec.toFixed(1)}s
        </Typography.Text>
        <Slider
          min={0}
          max={parsed.durationSec}
          step={0.1}
          value={currentTime}
          onChange={(val) => {
            setPlaying(false);
            setCurrentTime(val);
            renderUpTo(val);
          }}
          style={{ flex: 1 }}
        />
      </div>
    </Space>
  );
};
