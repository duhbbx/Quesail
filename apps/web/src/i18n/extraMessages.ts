export type WebLocale = 'zh-CN' | 'en-US' | 'zh-TW' | 'ja-JP';

export const EXTRA_I18N_MESSAGES: Record<WebLocale, Record<string, string>> = {
  'zh-CN': {
    'tool.sql_notebook': 'SQL 笔记本',
    'tool.local_file_analytics': '本地文件 SQL 分析',
    'tool.datalake_browser': 'S3 数据湖查询',
    'tool.olap_ops': 'OLAP 运维面板',
    'tool.bi_reports': '轻报表与 BI 看板',
    'tool.online_ddl': '无锁 DDL 变更',
    'security.rls': '行级权限控制 (RLS)',
    'security.ueba': 'UEBA 异常监测',
    'security.compliance': '合规举证报告',
    'ai.runbook': '排障剧本 (Runbook)',
    'editor.keymap': '编辑器快捷键方案',
    'editor.split_ref': '分屏对照',
    'editor.kernel_check': '内核检查',
    'grid.column_profile': '列数据画像'
  },
  'en-US': {
    'tool.sql_notebook': 'SQL Notebook',
    'tool.local_file_analytics': 'Local File SQL Analytics',
    'tool.datalake_browser': 'S3 Data Lake Query',
    'tool.olap_ops': 'OLAP Ops Console',
    'tool.bi_reports': 'Mini BI & Dashboards',
    'tool.online_ddl': 'Online DDL Changes',
    'security.rls': 'Row-Level Security (RLS)',
    'security.ueba': 'UEBA Anomaly Detection',
    'security.compliance': 'Compliance Reports',
    'ai.runbook': 'Diagnostic Runbooks',
    'editor.keymap': 'Editor Keymap Preset',
    'editor.split_ref': 'Side-by-Side Split',
    'editor.kernel_check': 'Kernel Check',
    'grid.column_profile': 'Column Profile'
  },
  'zh-TW': {
    'tool.sql_notebook': 'SQL 筆記本',
    'tool.local_file_analytics': '本機檔案 SQL 分析',
    'tool.datalake_browser': 'S3 資料湖查詢',
    'tool.olap_ops': 'OLAP 維運面板',
    'tool.bi_reports': '輕報表與 BI 看板',
    'tool.online_ddl': '無鎖 DDL 變更',
    'security.rls': '列級權限控制 (RLS)',
    'security.ueba': 'UEBA 異常監測',
    'security.compliance': '合規舉證報告',
    'ai.runbook': '排障劇本 (Runbook)',
    'editor.keymap': '編輯器快捷鍵方案',
    'editor.split_ref': '分割對照',
    'editor.kernel_check': '核心檢查',
    'grid.column_profile': '欄位資料畫像'
  },
  'ja-JP': {
    'tool.sql_notebook': 'SQL ノートブック',
    'tool.local_file_analytics': 'ローカルファイル SQL 分析',
    'tool.datalake_browser': 'S3 データレイク検索',
    'tool.olap_ops': 'OLAP 運用パネル',
    'tool.bi_reports': 'BI ダッシュボード',
    'tool.online_ddl': 'オンライン DDL 変更',
    'security.rls': '行レベル権限 (RLS)',
    'security.ueba': 'UEBA 異常検知',
    'security.compliance': 'コンプライアンスレポート',
    'ai.runbook': '診断ランブック',
    'editor.keymap': 'キーマッププリセット',
    'editor.split_ref': '左右比較表示',
    'editor.kernel_check': 'カーネル検証',
    'grid.column_profile': '列プロファイル'
  }
};
