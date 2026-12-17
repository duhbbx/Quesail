import { Alert, Button, Modal, Space, Tag, Typography, message } from 'antd';
import { CopyOutlined, EditOutlined, RobotOutlined, ToolOutlined } from '@ant-design/icons';
import type { AssetItem } from '../types/api';

const { Text } = Typography;

export type ErrorCategory =
  | 'missing_password'
  | 'auth'
  | 'driver'
  | 'decrypt'
  | 'network'
  | 'permission'
  | 'sql'
  | 'generic';

export interface ErrorDiagnosis {
  category: ErrorCategory;
  summary: string;
  hints: string[];
  driverKey?: string;
}

export interface ShowErrorModalOptions {
  key?: string;
  title: string;
  error: unknown;
  asset?: AssetItem | null;
  canManageAssets?: boolean;
  onEditAsset?: (asset: AssetItem) => void;
  onOpenDrivers?: (driverKey?: string) => void;
  onAskAiFix?: (rawError: string, asset?: AssetItem | null) => void;
}

const activeModalKeys = new Set<string>();

const LOCAL_FILE_DRIVERS = new Set(['sqlite', 'duckdb']);

export function extractErrorMessage(err: unknown): string {
  if (typeof err === 'string') {
    return err.trim() || '未知错误';
  }
  if (err instanceof Error) {
    return err.message.trim() || '未知错误';
  }
  if (err && typeof err === 'object') {
    const rec = err as Record<string, unknown>;
    if (typeof rec.message === 'string' && rec.message.trim()) {
      return rec.message.trim();
    }
    if (typeof rec.error === 'string' && rec.error.trim()) {
      return rec.error.trim();
    }
  }
  try {
    return JSON.stringify(err);
  } catch {
    return String(err || '未知错误');
  }
}

export function diagnoseError(rawMsg: string, asset?: AssetItem | null): ErrorDiagnosis {
  const msg = rawMsg || '未知错误';
  const lower = msg.toLowerCase();
  const driverKey = asset?.driverKey || undefined;
  const isLocalFile = driverKey ? LOCAL_FILE_DRIVERS.has(driverKey.toLowerCase()) : false;

  const isAuthError =
    msg.includes('-2501') ||
    msg.includes('无效的用户名或密码') ||
    msg.includes('ORA-01017') ||
    msg.includes('ORA-28000') ||
    lower.includes('access denied for user') ||
    lower.includes('password authentication failed') ||
    lower.includes('login failed for user') ||
    lower.includes('invalid username/password') ||
    lower.includes('authentication failed') ||
    lower.includes('unable to authenticate') ||
    msg.includes('用户名或密码错误') ||
    msg.includes('SSH 私钥') ||
    msg.includes('parse ssh private key');

  if (
    msg.includes('尚未配置密码或私钥') ||
    lower.includes('no ssh password or private key')
  ) {
    return {
      category: 'missing_password',
      summary: '该 SSH 主机尚未配置登录密码或私钥凭据。',
      hints: [
        '请在「资产管理 → 编辑连接」中选择认证方式（密码 / 私钥 / 密码 + 私钥）。',
        '支持导入本地 id_ed25519 / id_rsa / .pem 私钥文件或直接粘贴 OpenSSH 私钥文本。',
      ],
      driverKey: driverKey || 'ssh',
    };
  }

  if (
    msg.includes('无法解密该连接的加密凭据') ||
    msg.includes('无法解密 SSH 凭据') ||
    msg.includes('主密钥已变更') ||
    lower.includes('decrypt asset credentials') ||
    lower.includes('decrypt ssh credentials')
  ) {
    return {
      category: 'decrypt',
      summary: '无法解密该连接保存的凭据（服务主密钥已变更或凭据密文无效）。',
      hints: [
        '请在「资产管理 → 编辑连接」中重新填写密码或导入 SSH 私钥并保存。',
        '容器部署场景请确认挂载卷中的 .master_key 已持久化，避免容器重建后密钥变化。',
      ],
      driverKey,
    };
  }

  if (
    msg.includes('SSH 私钥') ||
    lower.includes('parse ssh private key') ||
    (asset?.assetKind === 'ssh' && isAuthError)
  ) {
    return {
      category: 'auth',
      summary: 'SSH 私钥解析或身份认证未通过。',
      hints: [
        '请确认提供的是标准 OpenSSH / PEM 私钥，如受口令保护需同时填写 Passphrase（不支持 .ppk）。',
        '请核对 SSH 用户名（如 root / ubuntu）及目标主机 ~/.ssh/authorized_keys 是否包含对应公钥。',
      ],
      driverKey: driverKey || 'ssh',
    };
  }

  if (
    msg.includes('尚未保存数据库密码') ||
    (Boolean(asset) && asset?.hasSecret === false && !isLocalFile && isAuthError)
  ) {
    return {
      category: 'missing_password',
      summary: '该连接尚未保存数据库密码（常见于从桌面端导入或新建时未填写密码）。',
      hints: [
        '桌面端导出的连接不会自动携带明文密码，首次使用前需在 Web 端补充密码。',
        '请前往「资产管理 → 数据源 → 编辑」填写用户名和密码并保存后重试。',
      ],
      driverKey,
    };
  }

  if (msg.includes('-2501') || msg.includes('无效的用户名或密码')) {
    return {
      category: 'auth',
      summary: '达梦 DM8 登录认证失败（DMException -2501：用户名或密码错误）。',
      hints: [
        '请核对连接中填写的用户名（注意达梦默认区分大小写）与密码是否正确。',
        '若该连接从桌面端导入且未填密码，请在资产管理中编辑连接补充密码后重试。',
        '如确认密码正确，请检查对应用户账户是否已锁定、密码已过期或禁止远程登录。',
      ],
      driverKey: driverKey || 'dameng',
    };
  }

  if (msg.includes('-2502')) {
    return {
      category: 'auth',
      summary: '达梦 DM8 用户账户已被锁定或状态异常（DMException -2502）。',
      hints: ['请使用管理员（如 SYSDBA）登录达梦执行账户解锁（ALTER USER ... ACCOUNT UNLOCK），并检查密码策略。'],
      driverKey: driverKey || 'dameng',
    };
  }

  if (msg.includes('ORA-01017') || msg.includes('ORA-28000')) {
    return {
      category: 'auth',
      summary: msg.includes('ORA-28000')
        ? 'Oracle 账户已被锁定（ORA-28000）。'
        : 'Oracle 用户名或密码无效（ORA-01017）。',
      hints: [
        '请核对 Oracle 用户名、密码及大小写敏感设置，确认连接指向正确的 Service Name / PDB。',
        '若账户已锁定，请联系 DBA 解锁后再重试连接。',
      ],
      driverKey: driverKey || 'oracle',
    };
  }

  if (
    lower.includes('access denied for user') ||
    lower.includes('password authentication failed') ||
    lower.includes('login failed for user') ||
    isAuthError
  ) {
    return {
      category: 'auth',
      summary: '数据库身份验证失败，用户名、密码或来源主机白名单未通过。',
      hints: [
        '请核对数据源的用户名和密码是否准确（或是否尚未保存密码）。',
        '若密码确认无误，请检查目标数据库是否已授权当前 Web 服务所在网段/IP 登录。',
      ],
      driverKey,
    };
  }

  if (
    msg.includes('未检测到可用数据库驱动') ||
    msg.includes('独立驱动组件') ||
    msg.includes('ClassNotFoundException') ||
    msg.includes('No suitable driver') ||
    msg.includes('ODBC Driver') ||
    msg.includes('Java 运行时') ||
    lower.includes('driver') && (lower.includes('missing') || lower.includes('not found') || lower.includes('jar'))
  ) {
    return {
      category: 'driver',
      summary: '缺少对应数据库驱动（独立驱动组件 / JDBC JAR / ODBC）或运行时异常。',
      hints: [
        '请打开「驱动与运行时」确认对应数据库的驱动状态是否已就绪。',
        '如显示缺少 JAR，可上传官方 JDBC 驱动包；如缺少独立驱动组件，请确认运行镜像/工作目录已包含对应 Worker 可执行文件。',
      ],
      driverKey,
    };
  }

  if (
    lower.includes('connection refused') ||
    lower.includes('timed out') ||
    lower.includes('timeout') ||
    lower.includes('no route to host') ||
    lower.includes('connection reset') ||
    lower.includes('broken pipe') ||
    lower.includes('network') ||
    msg.includes('-70028') ||
    msg.includes('DNS') ||
    msg.includes('网络通信异常')
  ) {
    return {
      category: 'network',
      summary: '网络连接失败或目标数据库不可达（端口未开放、网络超时或地址解析异常）。',
      hints: [
        '请确认目标数据库服务已启动且监听地址和端口正确。',
        '若 Web 平台运行在 Docker 容器内，访问宿主机数据库请使用 host.docker.internal 而非 127.0.0.1。',
        '可在「资产管理 / 诊断中心」点击探活与测试连接排查 DNS 与 TCP 连通性。',
      ],
      driverKey,
    };
  }

  if (
    msg.includes('无权') ||
    msg.includes('禁止') ||
    msg.includes('只读') ||
    msg.includes('权限不足') ||
    msg.includes('工单') ||
    lower.includes('forbidden') ||
    lower.includes('read-only')
  ) {
    return {
      category: 'permission',
      summary: '当前操作受环境安全策略、库/Schema 授权范围或变更审批流程限制。',
      hints: [
        '如需更高权限或写入能力，请在「数据资产访问申请」中提交权限申请或通过变更工单审批执行。',
      ],
      driverKey,
    };
  }

  if (
    lower.includes('syntax') ||
    lower.includes('does not exist') ||
    lower.includes('unknown column') ||
    lower.includes("doesn't exist") ||
    msg.includes('语法错误')
  ) {
    return {
      category: 'sql',
      summary: 'SQL 语句执行或对象解析失败。',
      hints: ['请检查 SQL 语法、当前选中的数据库/Schema 上下文及目标表名、列名是否正确。'],
      driverKey,
    };
  }

  return {
    category: 'generic',
    summary: '操作未能完成，请查看下方详细错误信息与排查建议。',
    hints: ['可复制下方原始错误详情，检查数据源配置、驱动状态或联系平台管理员协助排查。'],
    driverKey,
  };
}

export function showErrorModal(opts: ShowErrorModalOptions): void {
  const modalKey = opts.key || `${opts.title}:${extractErrorMessage(opts.error).slice(0, 120)}`;
  if (activeModalKeys.has(modalKey)) {
    return;
  }
  activeModalKeys.add(modalKey);

  const rawMsg = extractErrorMessage(opts.error);
  const diag = diagnoseError(rawMsg, opts.asset);

  const clearKey = () => {
    activeModalKeys.delete(modalKey);
  };

  let modalRef: { destroy: () => void } | null = null;

  const handleCopy = async () => {
    try {
      await navigator.clipboard.writeText(rawMsg);
      message.success('已复制错误详情');
    } catch {
      message.warning('剪贴板写入受限，请手动选中文本复制');
    }
  };

  const canShowEditAsset =
    Boolean(opts.asset) &&
    Boolean(opts.onEditAsset) &&
    (diag.category === 'missing_password' ||
      diag.category === 'auth' ||
      diag.category === 'decrypt' ||
      diag.category === 'network');

  const canShowDrivers = diag.category === 'driver' && Boolean(opts.onOpenDrivers);

  const canShowAskAi =
    Boolean(opts.onAskAiFix) &&
    diag.category !== 'missing_password' &&
    diag.category !== 'driver' &&
    diag.category !== 'decrypt';

  modalRef = Modal.error({
    title: opts.title,
    width: 580,
    maskClosable: true,
    okText: '关闭',
    onOk: clearKey,
    onCancel: clearKey,
    afterClose: clearKey,
    content: (
      <Space direction="vertical" size={12} style={{ width: '100%', marginTop: 8 }}>
        {opts.asset && (
          <Space wrap size={6}>
            <Tag>{opts.asset.assetName}</Tag>
            <Tag>{opts.asset.driverKey}</Tag>
            {opts.asset.hasSecret === false &&
              !LOCAL_FILE_DRIVERS.has((opts.asset.driverKey || '').toLowerCase()) && (
                <Tag color="warning">未设密码</Tag>
              )}
          </Space>
        )}

        <Alert
          type={diag.category === 'permission' ? 'warning' : 'error'}
          showIcon
          message={diag.summary}
          description={
            diag.hints.length > 0 ? (
              <ul style={{ margin: '6px 0 0 18px', padding: 0 }}>
                {diag.hints.map((hint, idx) => (
                  <li key={idx} style={{ marginBottom: 2 }}>
                    {hint}
                  </li>
                ))}
              </ul>
            ) : undefined
          }
        />

        <div>
          <div
            style={{
              display: 'flex',
              alignItems: 'center',
              justifyContent: 'space-between',
              marginBottom: 4,
            }}
          >
            <Text type="secondary" style={{ fontSize: 12 }}>
              原始错误详情
            </Text>
            <Button size="small" type="link" icon={<CopyOutlined />} onClick={() => void handleCopy()}>
              复制错误详情
            </Button>
          </div>
          <pre
            style={{
              margin: 0,
              padding: '8px 10px',
              maxHeight: 168,
              overflowY: 'auto',
              whiteSpace: 'pre-wrap',
              wordBreak: 'break-word',
              fontSize: 12,
              lineHeight: 1.5,
              borderRadius: 6,
              background: 'var(--qs-bgCanvas)',
              border: '1px solid var(--qs-borderSubtle)',
              color: 'var(--qs-textPrimary)',
            }}
          >
            {rawMsg}
          </pre>
        </div>

        {(canShowEditAsset || canShowDrivers || canShowAskAi) && (
          <Space wrap>
            {canShowAskAi && opts.onAskAiFix && (
              <Button
                type="primary"
                size="small"
                icon={<RobotOutlined />}
                onClick={() => {
                  const handler = opts.onAskAiFix;
                  const targetAsset = opts.asset;
                  modalRef?.destroy();
                  clearKey();
                  handler?.(rawMsg, targetAsset);
                }}
              >
                AI 诊断并修复
              </Button>
            )}
            {canShowEditAsset && opts.asset && opts.onEditAsset && (
              <Button
                type="primary"
                size="small"
                icon={<EditOutlined />}
                onClick={() => {
                  const target = opts.asset!;
                  modalRef?.destroy();
                  clearKey();
                  opts.onEditAsset?.(target);
                }}
              >
                编辑连接 / 填写密码
              </Button>
            )}
            {canShowDrivers && opts.onOpenDrivers && (
              <Button
                size="small"
                icon={<ToolOutlined />}
                onClick={() => {
                  modalRef?.destroy();
                  clearKey();
                  opts.onOpenDrivers?.(diag.driverKey);
                }}
              >
                打开驱动与运行时
              </Button>
            )}
          </Space>
        )}
      </Space>
    ),
  });
}
