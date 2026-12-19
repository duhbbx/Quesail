import type { QueryResultResponse } from '../../types/api';

export type MqProtocol = 'kafka' | 'rabbitmq' | 'rocketmq' | 'other';

export function detectMqProtocol(driverKey?: string): MqProtocol {
  const d = (driverKey || '').toLowerCase();
  if (d.includes('kafka')) return 'kafka';
  if (d.includes('rabbitmq')) return 'rabbitmq';
  if (d.includes('rocketmq')) return 'rocketmq';
  return 'other';
}

export function queryResultToRecords(res: QueryResultResponse | null): Array<Record<string, unknown>> {
  if (!res || !Array.isArray(res.rows)) return [];
  return res.rows.map((row, idx) => {
    const rec: Record<string, unknown> = { __rowIndex: idx };
    res.columns.forEach((col, cIdx) => {
      rec[col] = row[cIdx];
    });
    return rec;
  });
}

export function defaultCommandForProtocol(protocol: MqProtocol): string {
  switch (protocol) {
    case 'kafka':
      return JSON.stringify({ operation: 'topics' }, null, 2);
    case 'rabbitmq':
      return JSON.stringify({ resource: 'overview' }, null, 2);
    case 'rocketmq':
      return JSON.stringify({ operation: 'topics' }, null, 2);
    default:
      return JSON.stringify({ operation: 'status' }, null, 2);
  }
}
