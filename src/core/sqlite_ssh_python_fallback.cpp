// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sqlite_ssh_python_fallback.hpp"
#include "../drivers/sqlite_ssh_protocol.hpp"

#include <QChar>

namespace quesail::sqlite_worker {
namespace {
QByteArray sanitizeWorkerPrefix(const QString &name) {
    QByteArray out;
    const QString lower = name.toLower();
    for (int i = 0; i < int(lower.size()); ++i) {
        const QChar ch = lower.at(i);
        const char c = ch.toLatin1();
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_') {
            out.append(c);
        }
    }
    return out;
}
} // namespace

QByteArray pythonStdioV1Script() {
    static const char kTemplate[] = R"PY(import base64,json,math,os,sqlite3,sys,threading,urllib.parse
MAX_REQ=@MAX_REQ@
MAX_REPLY=@MAX_REPLY@
MAX_RESULT=@MAX_RESULT@
MAX_COL=@MAX_COL@
class Channel:
 def __init__(self):
  self.lock=threading.Lock()
  self.cond=threading.Condition(self.lock)
  self.pending=None
  self.cancelled=0
  self.closed=False
 def read(self):
  try:
   while True:
    raw=sys.stdin.buffer.readline(MAX_REQ+1)
    if not raw:
     break
    if raw.endswith(b'\n'):
     raw=raw[:-1]
    elif len(raw)>MAX_REQ:
     break
    if len(raw)>MAX_REQ or not raw:
     break
    req=json.loads(raw.decode('utf-8'))
    if not isinstance(req,dict):
     break
    rid=req.get('id')
    if not isinstance(rid,int) or isinstance(rid,bool) or rid<1:
     break
    if req.get('operation')=='cancel':
     with self.lock:
      self.cancelled=rid
     continue
    with self.cond:
     if self.pending is not None:
      break
     self.pending=req
     self.cond.notify()
  except Exception:
   pass
  with self.cond:
   self.closed=True
   self.cond.notify()
 def next(self):
  with self.cond:
   while not self.closed and self.pending is None:
    self.cond.wait()
   if self.pending is None:
    return None
   req=self.pending
   self.pending=None
   return req
 def stopped(self,rid):
  return self.closed or self.cancelled==rid
def send(resp):
 data=json.dumps(resp,ensure_ascii=False,separators=(',',':')).encode('utf-8')+b'\n'
 if len(data)>MAX_REPLY:
  err={'id':resp.get('id'),'error':'SQLite worker 响应超过上限'}
  data=json.dumps(err,ensure_ascii=False,separators=(',',':')).encode('utf-8')+b'\n'
 try:
  sys.stdout.buffer.write(data)
  sys.stdout.buffer.flush()
 except OSError:
  os._exit(2)
def enc(v):
 if v is None:
  return None
 if isinstance(v,(bytes,bytearray,memoryview)):
  return {'bytes':base64.b64encode(bytes(v)).decode('ascii')}
 if isinstance(v,bool):
  return {'integer':'1' if v else '0'}
 if isinstance(v,int):
  return {'integer':str(v)}
 if isinstance(v,float):
  if math.isinf(v):
   return {'real':'inf' if v>0 else '-inf'}
  if math.isnan(v):
   return {'real':'nan'}
  return {'real':format(v,'.17g')}
 return str(v)
def dec(v):
 if v is None:
  return None
 if isinstance(v,str):
  return v
 if not isinstance(v,dict) or len(v)!=1:
  raise ValueError('SQLite worker 返回了无效数据类型')
 if 'bytes' in v:
  s=v['bytes']
  if not isinstance(s,str):
   raise ValueError('SQLite worker 二进制编码无效')
  b=base64.b64decode(s.encode('ascii'),validate=True)
  if base64.b64encode(b).decode('ascii')!=s:
   raise ValueError('SQLite worker 二进制编码无效')
  return b
 if 'integer' in v:
  s=v['integer']
  if not isinstance(s,str):
   raise ValueError('SQLite worker 数值编码无效')
  return int(s,10)
 if 'real' in v:
  s=v['real']
  if not isinstance(s,str):
   raise ValueError('SQLite worker 数值编码无效')
  if s=='inf':
   return float('inf')
  if s=='-inf':
   return float('-inf')
  return float(s)
 raise ValueError('SQLite worker 数值编码无效')
def open_db(req):
 path=req.get('path')
 if not isinstance(path,str) or not os.path.isabs(path) or '\x00' in path:
  raise ValueError('SQLite worker 需要远端绝对路径')
 if not os.path.isfile(path):
  raise ValueError('SQLite worker 数据库文件不存在')
 resolved=os.path.realpath(path)
 if not os.path.isfile(resolved):
  raise ValueError('SQLite worker 数据库文件不存在')
 root=os.environ.get('QUESAIL_SQLITE_ROOT','')
 if root:
  canon=os.path.realpath(root)
  if not canon or not os.path.isdir(canon):
   raise ValueError('SQLite worker 数据库位于配置目录之外')
  try:
   rel=os.path.relpath(resolved,canon)
  except ValueError:
   raise ValueError('SQLite worker 数据库位于配置目录之外')
  if rel=='..' or rel.startswith('..'+os.sep) or rel.startswith('../') or os.path.isabs(rel):
   raise ValueError('SQLite worker 数据库位于配置目录之外')
 ro=req['readOnly'] if isinstance(req.get('readOnly'),bool) else True
 if ro:
  uri='file:'+urllib.parse.quote(resolved,safe='/')+'?mode=ro'
  conn=sqlite3.connect(uri,uri=True,isolation_level=None,check_same_thread=False)
 else:
  conn=sqlite3.connect(resolved,isolation_level=None,check_same_thread=False)
 try:
  conn.execute('PRAGMA busy_timeout=1000')
  conn.execute('PRAGMA foreign_keys=ON')
  conn.set_authorizer(lambda a,p1,p2,dbn,src:sqlite3.SQLITE_DENY if a in (24,25) else sqlite3.SQLITE_OK)
 except Exception:
  conn.close()
  raise
 return conn
def run_query(db,req,ch):
 sql=req.get('sql')
 if not isinstance(sql,str) or '\x00' in sql:
  raise ValueError('SQLite worker SQL 含空字符')
 mr=req.get('maxRows')
 mb=req.get('maxBytes')
 mc=req.get('maxCell')
 if (not isinstance(mr,int) or isinstance(mr,bool) or mr<1 or mr>100000 or
     not isinstance(mb,int) or isinstance(mb,bool) or mb<128 or mb>MAX_RESULT or
     not isinstance(mc,int) or isinstance(mc,bool) or mc<1 or mc>1048576):
  raise ValueError('SQLite worker 查询缓存限制无效')
 raw_params=req.get('parameters',[])
 if not isinstance(raw_params,list):
  raise ValueError('SQLite worker 参数数量不匹配')
 bound=[dec(p) for p in raw_params]
 rid=req.get('id')
 db.set_progress_handler(lambda:1 if ch.stopped(rid) else 0,1000)
 cur=None
 try:
  baseline=db.total_changes
  cur=db.cursor()
  cur.execute(sql,bound)
  if ch.stopped(rid):
   return {'cancelled':True}
  desc=cur.description or ()
  ncol=len(desc)
  if ncol>MAX_COL:
   raise ValueError('SQLite worker 列数超过上限')
  cols=[str(d[0] or '')[:512] for d in desc]
  types=['']*ncol
  rows=[]
  rem=mb
  trunc=False
  clipped=False
  if ncol>0:
   while not ch.stopped(rid):
    rec=cur.fetchone()
    if rec is None:
     break
    if len(rows)>=mr or rem<64+ncol*48:
     trunc=True
     break
    rem-=64+ncol*48
    out=[]
    for v in rec:
     if isinstance(v,str):
      b=v.encode('utf-8','replace')
      av=len(b)
      sz=min(av,mc)
      if sz<av:
       clipped=True
      rem-=sz*2
      if rem<0:
       trunc=True
       break
      if sz<av:
       while sz>0 and (b[sz]&0xc0)==0x80:
        sz-=1
       v=b[:sz].decode('utf-8','replace')
     elif isinstance(v,bytes):
      av=len(v)
      sz=min(av,mc)
      if sz<av:
       clipped=True
      rem-=sz
      if rem<0:
       trunc=True
       break
      v=v[:sz]
     out.append(enc(v))
    if trunc:
     break
    rows.append(out)
  if ch.stopped(rid):
   return {'cancelled':True}
  return {'columns':cols,'types':types,'rows':rows,'truncated':trunc,'cellTruncated':clipped,'changed':str(db.total_changes-baseline)}
 except sqlite3.OperationalError as exc:
  if ch.stopped(rid) or 'interrupt' in str(exc).lower():
   return {'cancelled':True}
  raise
 finally:
  if cur is not None:
   try:
    cur.close()
   except Exception:
    pass
  try:
   db.set_progress_handler(None,0)
  except Exception:
   pass
def main():
 ch=Channel()
 reader=threading.Thread(target=ch.read,daemon=True)
 reader.start()
 db=None
 try:
  while not ch.closed:
   req=ch.next()
   if req is None:
    break
   resp={}
   op=req.get('operation')
   try:
    if op=='open' and db is None:
     db=open_db(req)
     resp['version']='SQLite '+sqlite3.sqlite_version+' (python3-fallback)'
    elif op=='query' and db is not None:
     resp=run_query(db,req,ch)
    elif op=='close':
     if db is not None:
      try:
       db.close()
      finally:
       db=None
    else:
     raise ValueError('SQLite worker 请求操作与会话状态不符')
   except Exception as err:
    resp['error']=str(err)
   resp['active']=bool(db is not None and db.in_transaction)
   resp['id']=req.get('id')
   if not ch.closed:
    send(resp)
 finally:
  if db is not None:
   try:
    db.close()
   except Exception:
    pass
main()
)PY";

    QByteArray script(kTemplate);
    script.replace("@MAX_REQ@", QByteArray::number(maxRequestBytes));
    script.replace("@MAX_REPLY@", QByteArray::number(maxReplyBytes));
    script.replace("@MAX_RESULT@", QByteArray::number(maxResultBytes));
    script.replace("@MAX_COL@", QByteArray::number(maxColumnCount));
    return script;
}

QByteArray buildRemoteLaunchCommand(const QString &legacyProductName) {
    QByteArray cmd;
    cmd += "if command -v quesail-sqlite-worker >/dev/null 2>&1; then exec ";
    cmd += command;
    cmd += "; ";
    const QByteArray legacyPrefix = sanitizeWorkerPrefix(legacyProductName);
    if (!legacyPrefix.isEmpty() && legacyPrefix != "quesail") {
        const QByteArray legacyBin = legacyPrefix + "-sqlite-worker";
        cmd += "elif command -v ";
        cmd += legacyBin;
        cmd += " >/dev/null 2>&1; then exec ";
        cmd += legacyBin;
        cmd += " --stdio-v1; ";
    }
    const QByteArray b64 = pythonStdioV1Script().toBase64();
    cmd += "elif command -v python3 >/dev/null 2>&1; then exec python3 -u -c \"import base64;exec(base64.b64decode('";
    cmd += b64;
    cmd += "').decode('utf-8'))\"; ";
    cmd += "else echo 'quesail-sqlite-worker and python3 are unavailable on remote host' >&2; exit 127; fi";
    return cmd;
}
} // namespace quesail::sqlite_worker
