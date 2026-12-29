export interface DecodedCellResult {
  format: string;
  summary: string;
  detail: string;
  prettyJson?: string;
}

function tryBase64ToBytes(raw: string): Uint8Array | null {
  const clean = raw.trim().replace(/\s+/g, '');
  if (clean.length < 4 || !/^[A-Za-z0-9+/=_-]+$/.test(clean)) return null;
  const std = clean.replace(/-/g, '+').replace(/_/g, '/');
  const padded = std + '='.repeat((4 - (std.length % 4)) % 4);
  try {
    const bin = atob(padded);
    const bytes = new Uint8Array(bin.length);
    for (let i = 0; i < bin.length; i += 1) bytes[i] = bin.charCodeAt(i);
    return bytes;
  } catch {
    return null;
  }
}

function tryHexToBytes(raw: string): Uint8Array | null {
  const clean = raw.trim().replace(/^0x/i, '').replace(/\s+/g, '');
  if (clean.length < 2 || clean.length % 2 !== 0 || !/^[0-9a-fA-F]+$/.test(clean)) return null;
  const bytes = new Uint8Array(clean.length / 2);
  for (let i = 0; i < bytes.length; i += 1) {
    bytes[i] = parseInt(clean.slice(i * 2, i * 2 + 2), 16);
  }
  return bytes;
}

function formatHexDump(bytes: Uint8Array, limit = 256): string {
  const len = Math.min(bytes.length, limit);
  const lines: string[] = [];
  for (let i = 0; i < len; i += 16) {
    const chunk = bytes.slice(i, Math.min(i + 16, len));
    const offset = i.toString(16).padStart(8, '0');
    const hex = Array.from(chunk).map((b) => b.toString(16).padStart(2, '0')).join(' ').padEnd(47, ' ');
    const ascii = Array.from(chunk).map((b) => (b >= 32 && b <= 126 ? String.fromCharCode(b) : '.')).join('');
    lines.push(`${offset}  ${hex}  |${ascii}|`);
  }
  if (bytes.length > limit) lines.push(`... (${bytes.length - limit} more bytes truncated)`);
  return lines.join('\n');
}

function decodeProtobufWire(bytes: Uint8Array): string | null {
  const fields: string[] = [];
  let pos = 0;
  let steps = 0;
  while (pos < bytes.length && steps < 64) {
    steps += 1;
    let key = 0;
    let shift = 0;
    while (pos < bytes.length && shift < 35) {
      const b = bytes[pos++];
      key |= (b & 0x7f) << shift;
      if ((b & 0x80) === 0) break;
      shift += 7;
    }
    const fieldNo = key >>> 3;
    const wire = key & 0x07;
    if (fieldNo === 0) return null;
    if (wire === 0) {
      let val = 0n;
      let s = 0n;
      while (pos < bytes.length && s < 70n) {
        const b = bytes[pos++];
        val |= BigInt(b & 0x7f) << s;
        if ((b & 0x80) === 0) break;
        s += 7n;
      }
      fields.push(`field #${fieldNo} (varint) = ${val.toString()}`);
    } else if (wire === 2) {
      let len = 0;
      let s = 0;
      while (pos < bytes.length && s < 28) {
        const b = bytes[pos++];
        len |= (b & 0x7f) << s;
        if ((b & 0x80) === 0) break;
        s += 7;
      }
      if (len < 0 || pos + len > bytes.length) return null;
      const slice = bytes.slice(pos, pos + len);
      pos += len;
      const text = new TextDecoder('utf-8', { fatal: false }).decode(slice);
      const printable = /^[\x20-\x7e\u4e00-\u9fa5\s]*$/.test(text);
      fields.push(printable ? `field #${fieldNo} (string, ${len}B) = ${JSON.stringify(text)}` : `field #${fieldNo} (bytes, ${len}B)`);
    } else if (wire === 5 && pos + 4 <= bytes.length) {
      const dv = new DataView(bytes.buffer, bytes.byteOffset + pos, 4);
      fields.push(`field #${fieldNo} (fixed32) = ${dv.getUint32(0, true)}`);
      pos += 4;
    } else if (wire === 1 && pos + 8 <= bytes.length) {
      const dv = new DataView(bytes.buffer, bytes.byteOffset + pos, 8);
      fields.push(`field #${fieldNo} (fixed64) = ${dv.getBigUint64(0, true).toString()}`);
      pos += 8;
    } else {
      return null;
    }
  }
  return fields.length > 0 && pos === bytes.length ? fields.join('\n') : null;
}

function tryDecodeMsgPack(bytes: Uint8Array): unknown {
  let pos = 0;
  const read = (): unknown => {
    if (pos >= bytes.length) throw new Error('eof');
    const b = bytes[pos++];
    if (b <= 0x7f) return b;
    if (b >= 0xe0) return b - 256;
    if (b >= 0xa0 && b <= 0xbf) {
      const len = b & 0x1f;
      const s = new TextDecoder().decode(bytes.slice(pos, pos + len));
      pos += len;
      return s;
    }
    if (b >= 0x90 && b <= 0x9f) {
      const len = b & 0x0f;
      return Array.from({ length: len }, () => read());
    }
    if (b >= 0x80 && b <= 0x8f) {
      const len = b & 0x0f;
      const obj: Record<string, unknown> = {};
      for (let i = 0; i < len; i += 1) obj[String(read())] = read();
      return obj;
    }
    if (b === 0xc0) return null;
    if (b === 0xc2) return false;
    if (b === 0xc3) return true;
    if (b === 0xcc) return bytes[pos++];
    if (b === 0xcd) { const v = (bytes[pos] << 8) | bytes[pos + 1]; pos += 2; return v; }
    if (b === 0xd9) {
      const len = bytes[pos++];
      const s = new TextDecoder().decode(bytes.slice(pos, pos + len));
      pos += len;
      return s;
    }
    throw new Error('unsupported');
  };
  const val = read();
  if (pos !== bytes.length) throw new Error('trailing');
  return val;
}

export function decodeCellSmart(raw: string): DecodedCellResult[] {
  const results: DecodedCellResult[] = [];
  const trimmed = raw.trim();
  if (!trimmed) return results;

  // 1. Unix Timestamp (s / ms / us / ns)
  if (/^\d{10,19}$/.test(trimmed)) {
    const n = Number(trimmed);
    let ms = NaN;
    let unit = '';
    if (trimmed.length === 10) { ms = n * 1000; unit = '秒 (s)'; }
    else if (trimmed.length === 13) { ms = n; unit = '毫秒 (ms)'; }
    else if (trimmed.length === 16) { ms = n / 1000; unit = '微秒 (μs)'; }
    else if (trimmed.length === 19) { ms = n / 1e6; unit = '纳秒 (ns)'; }
    if (Number.isFinite(ms)) {
      const d = new Date(ms);
      if (d.getUTCFullYear() >= 1970 && d.getUTCFullYear() <= 2200) {
        results.push({
          format: 'Unix 时间戳',
          summary: `${unit} → ${d.toISOString()}`,
          detail: `UTC: ${d.toISOString()}\n本地时间: ${d.toLocaleString()}\n原始单位: ${unit}`
        });
      }
    }
  }

  // 2. JWT
  const jwtParts = trimmed.split('.');
  if (jwtParts.length === 3 && jwtParts.every((p) => p.length > 0)) {
    const hBytes = tryBase64ToBytes(jwtParts[0]);
    const pBytes = tryBase64ToBytes(jwtParts[1]);
    if (hBytes && pBytes) {
      try {
        const header = JSON.parse(new TextDecoder().decode(hBytes));
        const payload = JSON.parse(new TextDecoder().decode(pBytes));
        const pretty = JSON.stringify({ header, payload }, null, 2);
        results.push({
          format: 'JWT Token',
          summary: `alg=${header.alg || '?'} · sub=${payload.sub || '-'}`,
          detail: pretty,
          prettyJson: pretty
        });
      } catch {
        // not JWT JSON
      }
    }
  }

  // 3. Base64 + Hex / Protobuf / MessagePack
  const isExplicitHex = /^0x[0-9a-fA-F]+$/i.test(trimmed);
  const hexBytes = tryHexToBytes(trimmed);
  const b64Bytes = isExplicitHex ? null : tryBase64ToBytes(trimmed);
  const binBytes = isExplicitHex ? hexBytes : b64Bytes || hexBytes;
  if (isExplicitHex && hexBytes) {
    results.push({
      format: 'Hex Dump',
      summary: `${hexBytes.length} 字节`,
      detail: formatHexDump(hexBytes)
    });
  } else if (b64Bytes) {
    const decodedText = new TextDecoder('utf-8', { fatal: false }).decode(b64Bytes);
    results.push({
      format: 'Base64 解码',
      summary: `${b64Bytes.length} 字节`,
      detail: `${decodedText}\n\n${formatHexDump(b64Bytes)}`
    });
  } else if (hexBytes) {
    results.push({
      format: 'Hex Dump',
      summary: `${hexBytes.length} 字节`,
      detail: formatHexDump(hexBytes)
    });
  }

  if (binBytes && binBytes.length >= 2) {
    const pb = decodeProtobufWire(binBytes);
    if (pb) {
      results.push({
        format: 'Protobuf Raw Wire',
        summary: `解析出 ${pb.split('\n').length} 个字段`,
        detail: pb
      });
    }
    try {
      const mp = tryDecodeMsgPack(binBytes);
      const mpJson = JSON.stringify(mp, null, 2);
      results.push({
        format: 'MessagePack',
        summary: typeof mp === 'object' ? '对象/数组' : String(mp),
        detail: mpJson,
        prettyJson: mpJson
      });
    } catch {
      // not msgpack
    }
  }

  return results;
}
