import React, { useEffect, useState } from 'react';
import { Button, Card, Drawer, Input, Select, Space, Switch, Table, Tag, Typography, message } from 'antd';
import { CloudDownloadOutlined, CloudUploadOutlined, DiffOutlined, GithubOutlined, SaveOutlined } from '@ant-design/icons';
import { enterpriseApi, type QueryGitConfig, type QueryGitDiffItem } from '../../api/enterpriseSuiteClient';
import { showErrorModal } from '../ErrorDialog';

interface QueryGitSyncDrawerProps {
  open: boolean;
  onClose: () => void;
  onSynced?: () => void;
}

export const QueryGitSyncDrawer: React.FC<QueryGitSyncDrawerProps> = ({ open, onClose, onSynced }) => {
  const [cfg, setCfg] = useState<QueryGitConfig>({
    enabled: false,
    provider: 'github',
    repo: '',
    branch: 'main',
    pathPrefix: 'queries'
  });
  const [token, setToken] = useState('');
  const [commitMsg, setCommitMsg] = useState('chore(queries): sync from Quesail web library');
  const [diffs, setDiffs] = useState<QueryGitDiffItem[]>([]);
  const [loading, setLoading] = useState(false);

  useEffect(() => {
    if (!open) return;
    void enterpriseApi
      .getQueryGitConfig()
      .then((res) => setCfg(res))
      .catch(() => undefined);
  }, [open]);

  const handleSave = async () => {
    setLoading(true);
    try {
      const saved = await enterpriseApi.saveQueryGitConfig({ ...cfg, token: token || undefined });
      setCfg(saved);
      setToken('');
      message.success('Git 同步配置已保存');
    } catch (err) {
      showErrorModal({ key: 'git-cfg-save', title: '保存 Git 配置失败', error: err });
    } finally {
      setLoading(false);
    }
  };

  const handleSync = async (action: 'diff' | 'pull' | 'push') => {
    setLoading(true);
    try {
      const res = await enterpriseApi.syncQueryGit({ action, branch: cfg.branch, commitMessage: commitMsg });
      if (res.diffs) setDiffs(res.diffs);
      if (action === 'pull') {
        message.success(`已拉取 ${res.pulled?.length ?? 0} 个 SQL 文件`);
        onSynced?.();
      } else if (action === 'push') {
        message.success(`已推送 ${res.pushed?.length ?? 0} 个 SQL 文件到 ${res.branch}`);
      } else {
        message.success(`已完成差异对比（共 ${res.diffs?.length ?? 0} 项）`);
      }
    } catch (err) {
      showErrorModal({ key: 'git-sync-err', title: 'Git 同步失败', error: err });
    } finally {
      setLoading(false);
    }
  };

  return (
    <Drawer
      open={open}
      onClose={onClose}
      width={680}
      title={
        <Space size={8}>
          <GithubOutlined />
          <span>团队查询库 Git 双向同步</span>
        </Space>
      }
    >
      <Space direction="vertical" size={12} style={{ width: '100%' }}>
        <Card size="small" title="仓库配置">
          <Space direction="vertical" size={8} style={{ width: '100%' }}>
            <Space wrap>
              <Select
                size="small"
                style={{ width: 120 }}
                value={cfg.provider}
                onChange={(v: 'github' | 'gitlab') => setCfg((p) => ({ ...p, provider: v }))}
                options={[{ value: 'github', label: 'GitHub' }, { value: 'gitlab', label: 'GitLab' }]}
              />
              <Input
                size="small"
                style={{ width: 240 }}
                placeholder="owner/repo"
                value={cfg.repo}
                onChange={(e) => setCfg((p) => ({ ...p, repo: e.target.value }))}
              />
              <Input
                size="small"
                style={{ width: 110 }}
                placeholder="分支"
                value={cfg.branch}
                onChange={(e) => setCfg((p) => ({ ...p, branch: e.target.value }))}
              />
              <Input
                size="small"
                style={{ width: 120 }}
                placeholder="目录前缀"
                value={cfg.pathPrefix}
                onChange={(e) => setCfg((p) => ({ ...p, pathPrefix: e.target.value }))}
              />
            </Space>
            <Space wrap>
              <Input.Password
                size="small"
                style={{ width: 280 }}
                placeholder={cfg.hasToken ? '已加密保存 Token（留空保持不变）' : '访问令牌 (PAT)'}
                value={token}
                onChange={(e) => setToken(e.target.value)}
              />
              <Space size={4}>
                <Typography.Text style={{ fontSize: 12 }}>启用</Typography.Text>
                <Switch size="small" checked={cfg.enabled} onChange={(v) => setCfg((p) => ({ ...p, enabled: v }))} />
              </Space>
              <Button size="small" type="primary" icon={<SaveOutlined />} loading={loading} onClick={() => void handleSave()}>
                保存配置
              </Button>
            </Space>
          </Space>
        </Card>

        <Card size="small" title="双向同步与 Diff">
          <Space direction="vertical" size={8} style={{ width: '100%' }}>
            <Input
              size="small"
              addonBefore="Commit"
              value={commitMsg}
              onChange={(e) => setCommitMsg(e.target.value)}
            />
            <Space wrap>
              <Button size="small" icon={<DiffOutlined />} loading={loading} onClick={() => void handleSync('diff')}>
                对比差异
              </Button>
              <Button size="small" icon={<CloudDownloadOutlined />} loading={loading} onClick={() => void handleSync('pull')}>
                从 Git 拉取到本地
              </Button>
              <Button size="small" type="primary" icon={<CloudUploadOutlined />} loading={loading} onClick={() => void handleSync('push')}>
                推送到 Git
              </Button>
            </Space>
            <Table<QueryGitDiffItem>
              size="small"
              rowKey="fileName"
              pagination={{ pageSize: 8, hideOnSinglePage: true }}
              dataSource={diffs}
              columns={[
                { title: 'SQL 文件', dataIndex: 'fileName', render: (v: string) => <span className="qs-mono">{v}</span> },
                {
                  title: '状态',
                  dataIndex: 'status',
                  width: 110,
                  render: (st: QueryGitDiffItem['status']) => (
                    <Tag color={st === 'added' ? 'green' : st === 'modified' ? 'orange' : st === 'deleted' ? 'red' : 'default'}>
                      {st}
                    </Tag>
                  )
                }
              ]}
            />
          </Space>
        </Card>
      </Space>
    </Drawer>
  );
};
