export interface MongoTranspileResult {
  ok: boolean;
  mode: 'json' | 'shell';
  commandName?: string;
  commandJson?: string;
  commandObj?: Record<string, unknown>;
  isWrite: boolean;
  isDDL: boolean;
  error?: string;
}

const READ_ONLY_COMMANDS = new Set([
  'find',
  'count',
  'distinct',
  'listcollections',
  'listdatabases',
  'listindexes',
  'collstats',
  'dbstats',
  'ping',
  'hello',
  'ismaster',
  'buildinfo',
  'serverstatus',
  'explain',
  'validate',
  'datasize',
  'connectionstatus',
  'usersinfo',
  'rolesinfo'
]);

const DDL_COMMANDS = new Set([
  'create',
  'drop',
  'dropdatabase',
  'renamecollection',
  'createindexes',
  'dropindexes',
  'collmod'
]);

export function classifyMongoCommandObject(obj: Record<string, unknown>): {
  commandName: string;
  isWrite: boolean;
  isDDL: boolean;
} {
  const keys = Object.keys(obj);
  const firstKey = keys[0] || '';
  const cmd = firstKey.toLowerCase();
  if (!cmd) return { commandName: '', isWrite: false, isDDL: false };
  if (READ_ONLY_COMMANDS.has(cmd)) {
    return { commandName: cmd, isWrite: false, isDDL: false };
  }
  if (cmd === 'aggregate') {
    const pipeline = Array.isArray(obj.pipeline) ? obj.pipeline : [];
    const mutates = pipeline.some((stage) => {
      if (!stage || typeof stage !== 'object') return false;
      const rec = stage as Record<string, unknown>;
      return '$out' in rec || '$merge' in rec;
    });
    return { commandName: 'aggregate', isWrite: mutates, isDDL: false };
  }
  if (DDL_COMMANDS.has(cmd)) {
    return { commandName: cmd, isWrite: true, isDDL: true };
  }
  return { commandName: cmd, isWrite: true, isDDL: false };
}

/**
 * Lightweight recursive-descent parser for JS-like MongoDB shell expressions:
 * supports unquoted object keys, single-quoted strings, trailing commas, regex
 * literals, ObjectId("..."), ISODate("..."), NumberLong("..."), and Date.
 */
class JsLikeParser {
  private readonly src: string;
  private pos = 0;

  constructor(input: string) {
    this.src = input;
  }

  skipWsAndComments(): void {
    while (this.pos < this.src.length) {
      const ch = this.src[this.pos];
      if (/\s/.test(ch)) {
        this.pos++;
        continue;
      }
      if (ch === '/' && this.src[this.pos + 1] === '/') {
        this.pos += 2;
        while (this.pos < this.src.length && this.src[this.pos] !== '\n') this.pos++;
        continue;
      }
      if (ch === '/' && this.src[this.pos + 1] === '*') {
        const end = this.src.indexOf('*/', this.pos + 2);
        this.pos = end >= 0 ? end + 2 : this.src.length;
        continue;
      }
      break;
    }
  }

  atEnd(): boolean {
    this.skipWsAndComments();
    return this.pos >= this.src.length;
  }

  parseValue(): unknown {
    this.skipWsAndComments();
    if (this.pos >= this.src.length) {
      throw new Error('表达式意外结束');
    }
    const ch = this.src[this.pos];
    if (ch === '{') return this.parseObject();
    if (ch === '[') return this.parseArray();
    if (ch === '"' || ch === "'") return this.parseString();
    if (ch === '/') return this.parseRegex();
    if (ch === '-' || (ch >= '0' && ch <= '9')) return this.parseNumber();

    const ident = this.parseIdentifier();
    if (ident === 'true') return true;
    if (ident === 'false') return false;
    if (ident === 'null') return null;
    if (ident === 'new') {
      this.skipWsAndComments();
      const ctor = this.parseIdentifier();
      return this.parseHelperCall(ctor);
    }
    this.skipWsAndComments();
    if (this.src[this.pos] === '(') {
      return this.parseHelperCall(ident);
    }
    throw new Error(`无法识别的符号 "${ident}"`);
  }

  private parseHelperCall(name: string): unknown {
    this.expect('(');
    const args: unknown[] = [];
    this.skipWsAndComments();
    if (this.src[this.pos] !== ')') {
      while (true) {
        args.push(this.parseValue());
        this.skipWsAndComments();
        if (this.src[this.pos] === ',') {
          this.pos++;
          this.skipWsAndComments();
          if (this.src[this.pos] === ')') break;
          continue;
        }
        break;
      }
    }
    this.expect(')');

    const lower = name.toLowerCase();
    if (lower === 'objectid') {
      return { $oid: String(args[0] ?? '') };
    }
    if (lower === 'isodate' || lower === 'date') {
      return { $date: String(args[0] ?? new Date().toISOString()) };
    }
    if (lower === 'numberlong') {
      return { $numberLong: String(args[0] ?? '0') };
    }
    if (lower === 'numberint') {
      return Number(args[0] ?? 0);
    }
    if (lower === 'numberdecimal') {
      return { $numberDecimal: String(args[0] ?? '0') };
    }
    if (lower === 'uuid') {
      return String(args[0] ?? '');
    }
    throw new Error(`不支持的 Shell 构造器: ${name}()`);
  }

  private parseObject(): Record<string, unknown> {
    this.expect('{');
    const obj: Record<string, unknown> = {};
    this.skipWsAndComments();
    while (this.pos < this.src.length && this.src[this.pos] !== '}') {
      this.skipWsAndComments();
      const ch = this.src[this.pos];
      let key: string;
      if (ch === '"' || ch === "'") {
        key = this.parseString();
      } else {
        key = this.parseIdentifier();
      }
      this.skipWsAndComments();
      this.expect(':');
      obj[key] = this.parseValue();
      this.skipWsAndComments();
      if (this.src[this.pos] === ',') {
        this.pos++;
        this.skipWsAndComments();
        if (this.src[this.pos] === '}') break;
      } else if (this.src[this.pos] === '}') {
        break;
      } else {
        throw new Error(`对象键 "${key}" 后缺少逗号或右括号`);
      }
    }
    this.expect('}');
    return obj;
  }

  private parseArray(): unknown[] {
    this.expect('[');
    const arr: unknown[] = [];
    this.skipWsAndComments();
    while (this.pos < this.src.length && this.src[this.pos] !== ']') {
      arr.push(this.parseValue());
      this.skipWsAndComments();
      if (this.src[this.pos] === ',') {
        this.pos++;
        this.skipWsAndComments();
        if (this.src[this.pos] === ']') break;
      } else if (this.src[this.pos] === ']') {
        break;
      } else {
        throw new Error('数组元素后缺少逗号或右中括号');
      }
    }
    this.expect(']');
    return arr;
  }

  private parseString(): string {
    const quote = this.src[this.pos++];
    let out = '';
    while (this.pos < this.src.length) {
      const ch = this.src[this.pos++];
      if (ch === quote) return out;
      if (ch === '\\') {
        const esc = this.src[this.pos++];
        if (esc === 'n') out += '\n';
        else if (esc === 't') out += '\t';
        else if (esc === 'r') out += '\r';
        else if (esc === 'u') {
          const hex = this.src.slice(this.pos, this.pos + 4);
          if (/^[0-9a-fA-F]{4}$/.test(hex)) {
            out += String.fromCharCode(parseInt(hex, 16));
            this.pos += 4;
          } else {
            out += '\\u';
          }
        } else {
          out += esc ?? '';
        }
      } else {
        out += ch;
      }
    }
    throw new Error('字符串缺少闭合引号');
  }

  private parseRegex(): Record<string, string> {
    this.expect('/');
    let pattern = '';
    while (this.pos < this.src.length) {
      const ch = this.src[this.pos++];
      if (ch === '\\') {
        const nxt = this.src[this.pos++] || '';
        pattern += nxt === '/' ? '/' : `\\${nxt}`;
        continue;
      }
      if (ch === '/') break;
      pattern += ch;
    }
    let flags = '';
    while (this.pos < this.src.length && /[imsx]/.test(this.src[this.pos])) {
      flags += this.src[this.pos++];
    }
    return flags ? { $regex: pattern, $options: flags } : { $regex: pattern };
  }

  private parseNumber(): number {
    const slice = this.src.slice(this.pos);
    const m = /^-?(?:0|[1-9]\d*)(?:\.\d+)?(?:[eE][+-]?\d+)?/.exec(slice);
    if (!m) {
      throw new Error(`数字格式无效: ${slice.slice(0, 12)}`);
    }
    this.pos += m[0].length;
    return Number(m[0]);
  }

  private parseIdentifier(): string {
    const start = this.pos;
    while (this.pos < this.src.length && /[a-zA-Z0-9_$]/.test(this.src[this.pos])) {
      this.pos++;
    }
    if (this.pos === start) {
      throw new Error(`在位置 ${this.pos} 处遇到意外字符 "${this.src[this.pos] || ''}"`);
    }
    return this.src.slice(start, this.pos);
  }

  private expect(ch: string): void {
    this.skipWsAndComments();
    if (this.src[this.pos] !== ch) {
      throw new Error(`期望 "${ch}"，实际遇到 "${this.src[this.pos] || 'EOF'}"`);
    }
    this.pos++;
  }
}

function splitTopLevelArgs(argSource: string): unknown[] {
  const trimmed = argSource.trim();
  if (!trimmed) return [];
  const p = new JsLikeParser(`[${trimmed}]`);
  const val = p.parseValue();
  if (!p.atEnd()) {
    throw new Error('方法参数解析未到达末尾');
  }
  return Array.isArray(val) ? val : [val];
}

function extractBalancedParen(src: string, openIdx: number): { inner: string; endIdx: number } {
  let depth = 0;
  let quote: string | null = null;
  for (let i = openIdx; i < src.length; i++) {
    const ch = src[i];
    if (quote) {
      if (ch === '\\') {
        i++;
        continue;
      }
      if (ch === quote) quote = null;
      continue;
    }
    if (ch === '"' || ch === "'") {
      quote = ch;
      continue;
    }
    if (ch === '(') depth++;
    else if (ch === ')') {
      depth--;
      if (depth === 0) {
        return { inner: src.slice(openIdx + 1, i), endIdx: i };
      }
    }
  }
  throw new Error('Shell 语法缺少闭合括号 ")"');
}

function asObject(v: unknown, label: string): Record<string, unknown> {
  if (!v || typeof v !== 'object' || Array.isArray(v)) {
    throw new Error(`${label} 必须是 JSON 对象`);
  }
  return v as Record<string, unknown>;
}

/**
 * Transpiles either a native MongoDB JSON command (`{"find": ...}`) or
 * a mongosh statement (`db.orders.find({...}).sort(...).limit(20)`) into
 * the standardized JSON command object expected by `quesail-mongo-worker`.
 */
export function transpileMongoInput(rawInput: string): MongoTranspileResult {
  const trimmed = rawInput.trim().replace(/;+\s*$/, '').trim();
  if (!trimmed) {
    return { ok: false, mode: 'json', isWrite: false, isDDL: false, error: '命令内容为空' };
  }

  // 1. Native JSON command path
  if (trimmed.startsWith('{')) {
    try {
      const parser = new JsLikeParser(trimmed);
      const parsed = asObject(parser.parseValue(), '命令');
      if (!parser.atEnd()) {
        throw new Error('命令 JSON 后包含多余内容');
      }
      const cls = classifyMongoCommandObject(parsed);
      return {
        ok: true,
        mode: 'json',
        commandName: cls.commandName,
        commandObj: parsed,
        commandJson: JSON.stringify(parsed, null, 2),
        isWrite: cls.isWrite,
        isDDL: cls.isDDL
      };
    } catch (err) {
      return {
        ok: false,
        mode: 'json',
        isWrite: true,
        isDDL: false,
        error: err instanceof Error ? err.message : 'JSON 命令解析失败'
      };
    }
  }

  // 2. Shell shortcuts: show dbs / show collections
  const normalized = trimmed.replace(/\s+/g, ' ').toLowerCase();
  if (normalized === 'show dbs' || normalized === 'show databases') {
    const cmd = { listDatabases: 1 };
    return {
      ok: true,
      mode: 'shell',
      commandName: 'listdatabases',
      commandObj: cmd,
      commandJson: JSON.stringify(cmd, null, 2),
      isWrite: false,
      isDDL: false
    };
  }
  if (normalized === 'show collections' || normalized === 'show tables') {
    const cmd = { listCollections: 1 };
    return {
      ok: true,
      mode: 'shell',
      commandName: 'listcollections',
      commandObj: cmd,
      commandJson: JSON.stringify(cmd, null, 2),
      isWrite: false,
      isDDL: false
    };
  }

  // 3. db.<method>(...) e.g. db.runCommand({...}), db.stats()
  try {
    const runCmdMatch = /^db\.([a-zA-Z0-9_$]+)\s*\(/.exec(trimmed);
    const getCollMatch = /^db\.getCollection\(\s*(['"])([^'"]+)\1\s*\)\s*\.([a-zA-Z0-9_$]+)\s*\(/.exec(trimmed);
    const collMethodMatch = !getCollMatch
      ? /^db\.([a-zA-Z0-9_$-]+)\.([a-zA-Z0-9_$]+)\s*\(/.exec(trimmed)
      : null;

    if (runCmdMatch && !collMethodMatch && !getCollMatch) {
      const mName = runCmdMatch[1];
      const openIdx = trimmed.indexOf('(');
      const { inner } = extractBalancedParen(trimmed, openIdx);
      const args = splitTopLevelArgs(inner);
      let cmdObj: Record<string, unknown>;
      if (mName === 'runCommand' || mName === 'adminCommand') {
        cmdObj = asObject(args[0], mName);
      } else if (mName === 'stats') {
        cmdObj = { dbStats: 1 };
      } else if (mName === 'getCollectionNames' || mName === 'getCollectionInfos') {
        cmdObj = { listCollections: 1 };
      } else {
        throw new Error(`暂不支持 db.${mName}()，请使用 db.runCommand({...}) 或 JSON 命令`);
      }
      const cls = classifyMongoCommandObject(cmdObj);
      return {
        ok: true,
        mode: 'shell',
        commandName: cls.commandName,
        commandObj: cmdObj,
        commandJson: JSON.stringify(cmdObj, null, 2),
        isWrite: cls.isWrite,
        isDDL: cls.isDDL
      };
    }

    let collection = '';
    let method = '';
    let openIdx = -1;
    if (getCollMatch) {
      collection = getCollMatch[2];
      method = getCollMatch[3];
      openIdx = trimmed.indexOf('(', getCollMatch[0].length - 1);
    } else if (collMethodMatch) {
      collection = collMethodMatch[1];
      method = collMethodMatch[2];
      openIdx = trimmed.indexOf('(', collMethodMatch[0].length - 1);
    } else {
      throw new Error('请输入有效的 MongoDB JSON 命令或 db.<collection>.<method>(...) Shell 语法');
    }

    const { inner, endIdx } = extractBalancedParen(trimmed, openIdx);
    const args = splitTopLevelArgs(inner);
    let tail = trimmed.slice(endIdx + 1).trim();

    let cmdObj: Record<string, unknown>;
    switch (method) {
      case 'find': {
        cmdObj = { find: collection };
        if (args[0] !== undefined) cmdObj.filter = asObject(args[0], 'filter');
        else cmdObj.filter = {};
        if (args[1] !== undefined) cmdObj.projection = asObject(args[1], 'projection');
        while (tail.length > 0) {
          const chainMatch = /^\.(sort|limit|skip|projection)\s*\(/.exec(tail);
          if (!chainMatch) {
            throw new Error(`不支持的链式方法: ${tail.slice(0, 24)}`);
          }
          const cOpen = tail.indexOf('(');
          const { inner: cInner, endIdx: cEnd } = extractBalancedParen(tail, cOpen);
          const cArgs = splitTopLevelArgs(cInner);
          if (chainMatch[1] === 'sort') cmdObj.sort = asObject(cArgs[0], 'sort');
          if (chainMatch[1] === 'projection') cmdObj.projection = asObject(cArgs[0], 'projection');
          if (chainMatch[1] === 'limit') cmdObj.limit = Number(cArgs[0] ?? 50);
          if (chainMatch[1] === 'skip') cmdObj.skip = Number(cArgs[0] ?? 0);
          tail = tail.slice(cEnd + 1).trim();
        }
        if (cmdObj.limit === undefined) cmdObj.limit = 100;
        break;
      }
      case 'findOne': {
        cmdObj = {
          find: collection,
          filter: args[0] !== undefined ? asObject(args[0], 'filter') : {},
          limit: 1
        };
        if (args[1] !== undefined) cmdObj.projection = asObject(args[1], 'projection');
        break;
      }
      case 'count':
      case 'countDocuments': {
        cmdObj = {
          count: collection,
          query: args[0] !== undefined ? asObject(args[0], 'query') : {}
        };
        break;
      }
      case 'distinct': {
        if (typeof args[0] !== 'string' || !args[0]) {
          throw new Error('distinct() 第一个参数必须为字段名字符串');
        }
        cmdObj = {
          distinct: collection,
          key: args[0],
          query: args[1] !== undefined ? asObject(args[1], 'query') : {}
        };
        break;
      }
      case 'aggregate': {
        const pipeline = Array.isArray(args[0]) ? args[0] : [];
        cmdObj = {
          aggregate: collection,
          pipeline,
          cursor: {}
        };
        break;
      }
      case 'insertOne': {
        cmdObj = {
          insert: collection,
          documents: [asObject(args[0], 'document')]
        };
        break;
      }
      case 'insertMany': {
        if (!Array.isArray(args[0])) {
          throw new Error('insertMany() 参数必须为文档数组');
        }
        cmdObj = {
          insert: collection,
          documents: args[0]
        };
        break;
      }
      case 'updateOne':
      case 'updateMany': {
        const filter = asObject(args[0], 'filter');
        const update = asObject(args[1], 'update');
        const opts = args[2] !== undefined ? asObject(args[2], 'options') : {};
        cmdObj = {
          update: collection,
          updates: [
            {
              q: filter,
              u: update,
              multi: method === 'updateMany',
              upsert: Boolean(opts.upsert)
            }
          ]
        };
        break;
      }
      case 'deleteOne':
      case 'deleteMany': {
        const filter = asObject(args[0], 'filter');
        cmdObj = {
          delete: collection,
          deletes: [
            {
              q: filter,
              limit: method === 'deleteOne' ? 1 : 0
            }
          ]
        };
        break;
      }
      case 'getIndexes': {
        cmdObj = { listIndexes: collection };
        break;
      }
      case 'createIndex': {
        const keySpec = asObject(args[0], 'keySpec');
        const opts = args[1] !== undefined ? asObject(args[1], 'options') : {};
        const autoName = Object.entries(keySpec)
          .map(([k, v]) => `${k}_${String(v)}`)
          .join('_');
        cmdObj = {
          createIndexes: collection,
          indexes: [
            {
              key: keySpec,
              name: typeof opts.name === 'string' && opts.name ? opts.name : autoName,
              ...(opts.unique !== undefined ? { unique: Boolean(opts.unique) } : {})
            }
          ]
        };
        break;
      }
      case 'dropIndex': {
        if (typeof args[0] !== 'string' && (!args[0] || typeof args[0] !== 'object')) {
          throw new Error('dropIndex() 参数需为索引名称或 Key 对象');
        }
        cmdObj = { dropIndexes: collection, index: args[0] };
        break;
      }
      case 'drop': {
        cmdObj = { drop: collection };
        break;
      }
      case 'stats': {
        cmdObj = { collStats: collection };
        break;
      }
      default:
        throw new Error(`暂不支持集合方法 .${method}()，请改用 JSON 命令`);
    }

    const cls = classifyMongoCommandObject(cmdObj);
    return {
      ok: true,
      mode: 'shell',
      commandName: cls.commandName,
      commandObj: cmdObj,
      commandJson: JSON.stringify(cmdObj, null, 2),
      isWrite: cls.isWrite,
      isDDL: cls.isDDL
    };
  } catch (err) {
    return {
      ok: false,
      mode: 'shell',
      isWrite: true,
      isDDL: false,
      error: err instanceof Error ? err.message : 'MongoDB Shell 转译失败'
    };
  }
}
