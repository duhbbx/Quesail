import React, { useEffect, useMemo, useState } from 'react';
import { CloudServerOutlined, DatabaseOutlined } from '@ant-design/icons';
import { useApp } from '../contexts/AppContext';

export interface DbDriverIconProps {
  driverKey?: string;
  assetKind?: string;
  size?: number;
  style?: React.CSSProperties;
}

const DRIVER_ICON_MAP: Record<string, string> = {
  // MySQL family
  mysql: 'mysql.svg',
  custom_mysql: 'mysql.svg',
  mariadb: 'mariadb.svg',
  tidb: 'tidb.svg',
  polardb: 'polardb.webp',
  polardb_mysql: 'polardb.webp',
  polardb_postgres: 'polardb.webp',
  polardb_x: 'polardb.webp',
  polardb_x_standard: 'polardb.webp',
  greatsql: 'greatsql.webp',
  goldendb: 'goldendb.png',
  tdsql: 'tdsql.svg',
  dolt: 'dolt.svg',
  doltgres: 'dolt.svg',

  // PostgreSQL family
  postgresql: 'postgres.svg',
  postgres: 'postgres.svg',
  pg: 'postgres.svg',
  custom_postgres: 'postgres.svg',
  ivorysql: 'postgres.svg',
  opengauss: 'opengauss.svg',
  mogdb: 'mogdb.svg',
  gaussdb: 'gaussdb.svg',
  kingbase: 'kingbase.svg',
  kingbasees: 'kingbase.svg',
  highgo: 'highgo.png',
  vastbase: 'vastbase.svg',
  uxdb: 'uxdb.svg',
  cockroachdb: 'cockroachdb.svg',
  cockroach: 'cockroachdb.svg',
  yugabytedb: 'yugabytedb-logomark.svg',
  yugabyte: 'yugabytedb-logomark.svg',
  hologres: 'hologres.svg',
  greenplum: 'postgres.svg',
  cloudberry: 'cloudberry.svg',
  timescaledb: 'timescaledb.svg',
  risingwave: 'risingwave.svg',
  materialize: 'materialize.svg',
  opentenbase: 'opentenbase.svg',
  spanner: 'spanner.svg',
  spanner_postgres: 'spanner.svg',

  // Oracle & commercial / domestic relational
  oracle: 'oracle.svg',
  dameng: 'dm.svg',
  dm: 'dm.svg',
  oceanbase: 'oceanbase.svg',
  oceanbase_oracle: 'oceanbase.svg',
  oscar: 'oscar.svg',
  sundb: 'sundb.svg',
  db2: 'db2.svg',
  mssql: 'sqlserver.svg',
  sqlserver: 'sqlserver.svg',
  sql_server: 'sqlserver.svg',
  saphana: 'saphana.svg',
  hana: 'saphana.svg',
  sap_hana: 'saphana.svg',
  informix: 'informix.svg',
  teradata: 'teradata.svg',
  gbase: 'gbase.webp',
  gbase8a: 'gbase.webp',
  gbase8s: 'gbase.webp',
  gbase8c: 'gbase.webp',
  xugu: 'xugu.png',
  xugudb: 'xugu.png',
  yashandb: 'yashandb.png',
  yashan: 'yashandb.png',

  // Embedded & file / lightweight SQL
  sqlite: 'sqlite.svg',
  sqlite3: 'sqlite.svg',
  duckdb: 'duckdb.svg',
  firebird: 'firebird.svg',
  h2: 'h2.svg',
  h2_legacy: 'h2.svg',
  access: 'access.png',
  rqlite: 'rqlite.png',
  turso: 'turso.png',
  cloudflare_d1: 'cloudflare-d1.svg',
  iris: 'iris.svg',
  cache: 'iris.svg',
  jdbcx: 'jdbcx.svg',
  custom_jdbc: 'jdbcx.svg',
  hsqldb: 'jdbcx.svg',
  derby: 'jdbcx.svg',

  // Analytical / OLAP / Lakehouse / Big Data
  clickhouse: 'clickhouse.svg',
  doris: 'doris.svg',
  starrocks: 'starrocks.svg',
  selectdb: 'selectdb.svg',
  databend: 'databend.svg',
  databricks: 'databricks.svg',
  databricks_sql: 'databricks.svg',
  snowflake: 'snowflake.svg',
  bigquery: 'bigquery.svg',
  redshift: 'redshift.svg',
  trino: 'trino.svg',
  presto: 'presto.svg',
  prestosql: 'presto.svg',
  hive: 'hive.svg',
  argodb: 'hive.svg',
  impala: 'impala.svg',
  spark: 'spark-logo.png',
  spark_sql: 'spark-logo.png',
  kyuubi: 'kyuubi.png',
  phoenix: 'phoenix.svg',
  dremio: 'dremio.svg',
  exasol: 'exasol.svg',
  vertica: 'vertica.webp',
  singlestore: 'singlestore.svg',
  apache_kylin: 'apache_kylin.svg',
  kylin: 'apache_kylin.svg',
  inceptor: 'transwarp-inceptor.png',
  transwarp_inceptor: 'transwarp-inceptor.png',

  // KV / Document / Wide-column / Graph / Vector / Search
  redis: 'redis.svg',
  valkey: 'valkey.svg',
  mongodb: 'mongodb.svg',
  mongo: 'mongodb.svg',
  cassandra: 'cassandra.svg',
  scylladb: 'scylladb.svg',
  scylla: 'scylladb.svg',
  hbase: 'hbase.svg',
  dynamodb: 'dynamodb.svg',
  cosmosdb: 'cosmosdb.svg',
  couchbase: 'couchbase.svg',
  couchdb: 'couchdb.svg',
  documentdb: 'documentdb.svg',
  firestore: 'firestore.svg',
  ravendb: 'ravendb.svg',
  elasticsearch: 'elasticsearch.svg',
  elastic: 'elasticsearch.svg',
  es: 'elasticsearch.svg',
  opensearch: 'opensearch.svg',
  easysearch: 'easysearch.svg',
  solr: 'solr.svg',
  manticoresearch: 'manticoresearch.png',
  manticore: 'manticoresearch.png',
  meilisearch: 'meilisearch.svg',
  milvus: 'milvus.png',
  qdrant: 'qdrant.svg',
  chromadb: 'chromadb.svg',
  weaviate: 'weaviate.svg',
  neo4j: 'neo4j.svg',
  nebula: 'nebula.png',
  nebulagraph: 'nebula.png',
  apache_ignite: 'apache_ignite.svg',
  ignite2: 'apache_ignite.svg',
  ignite3: 'apache_ignite.svg',

  // Time-series
  influxdb: 'influxdb.svg',
  influxdb3: 'influxdb.svg',
  iotdb: 'iotdb.svg',
  tdengine: 'tdengine.svg',
  questdb: 'questdb.svg',
  kwdb: 'kwdb.svg',
  cnosdb: 'cnosdb.svg',
  victoriametrics: 'victoriametrics.png',

  // MQ / Registry / Config / Infra / Storage
  apollo: 'apollo.png',
  nacos: 'nacos.png',
  consul: 'consul.svg',
  etcd: 'etcd.svg',
  etcd_v2: 'etcd.svg',
  zookeeper: 'zookeeper.svg',
  kafka: 'kafka.svg',
  rabbitmq: 'rabbitmq.svg',
  rocketmq: 'rocketmq.svg',
  pulsar: 'pulsar.svg',
  mqtt: 'mqtt.svg',
  nats: 'nats.svg',
  artemis: 'artemis.svg',
  pubsub: 'pubsub.svg',
  sqs: 'sqs.svg',
  service_bus: 'service-bus.svg',
  k8s: 'kubernetes.svg',
  kubernetes: 'kubernetes.svg',
  ldap: 'ldap.svg',
  s3: 'amazon_s3.svg',
  amazon_s3: 'amazon_s3.svg',
  oss: 'aliyun_oss.svg',
  aliyun_oss: 'aliyun_oss.svg',
  tair: 'aliyun_tair.svg',
  aliyun_tair: 'aliyun_tair.svg',
  cos: 'tencent_cos.svg',
  tencent_cos: 'tencent_cos.svg',
  qiniu_kodo: 'qiniu_kodo.svg',
  salesforce: 'salesforce.svg',
  ssh: 'ssh.svg',
  telnet: 'telnet.svg',
  tcp_socket: 'tcp_socket.svg',
  serial_port: 'serial_port.svg',

  // Object storage, lakehouse, warehouse, observability, embedded KV & protocols
  minio: 'minio.svg',
  rustfs: 'rustfs.svg',
  ceph_rgw: 'ceph_rgw.svg',
  huawei_obs: 'huawei_obs.svg',
  cloudflare_r2: 'cloudflare_r2.svg',
  custom_s3: 'custom_s3.svg',
  webdav: 'webdav.svg',
  azure_blob: 'azure_blob.svg',
  gcs: 'gcs.svg',
  webhdfs: 'webhdfs.svg',
  ftp: 'ftp.svg',
  data_files: 'data_files.svg',
  athena: 'athena.svg',
  synapse: 'synapse.svg',
  fabric_warehouse: 'fabric-warehouse.svg',
  druid: 'druid.svg',
  pinot: 'pinot.svg',
  sap_ase: 'sap-ase.svg',
  sap_iq: 'sap-iq.svg',
  timesten: 'timesten.svg',
  netezza: 'netezza.svg',
  cratedb: 'cratedb.svg',
  monetdb: 'monetdb.svg',
  firebolt: 'firebolt.svg',
  maxcompute: 'maxcompute.svg',
  bytehouse: 'bytehouse.svg',
  dolphindb: 'dolphindb.svg',
  prometheus: 'prometheus.svg',
  loki: 'loki.svg',
  victorialogs: 'victorialogs.svg',
  flink_sql: 'flink-sql.svg',
  ksqldb: 'ksqldb.svg',
  iceberg_rest: 'iceberg-rest.svg',
  surrealdb: 'surrealdb.svg',
  pinecone: 'pinecone.svg',
  typesense: 'typesense.svg',
  arangodb: 'arangodb.svg',
  hugegraph: 'hugegraph.svg',
  vault: 'vault.svg',
  docker: 'docker.svg',
  memcached: 'memcached.svg',
  http_api: 'http_api.svg',
  websocket: 'websocket.svg',
  grpc: 'grpc.svg',
  rocksdb: 'rocksdb.svg',
  leveldb: 'leveldb.svg',
  boltdb: 'boltdb.svg',
  badgerdb: 'badgerdb.svg',
  lmdb: 'lmdb.svg',
  rdp: 'rdp.svg',
  vnc: 'vnc.svg'
};

function resolveDriverIconFile(driverKey?: string, assetKind?: string): string | null {
  const raw = (driverKey || '').trim().toLowerCase().replace(/-/g, '_');
  if (raw && DRIVER_ICON_MAP[raw]) {
    return DRIVER_ICON_MAP[raw];
  }
  if (raw) {
    // Substring fallback for prefixed/suffixed driver keys (e.g., postgresql_16, mysql_8)
    for (const [key, file] of Object.entries(DRIVER_ICON_MAP)) {
      if (raw.startsWith(key) || raw.includes(key)) {
        return file;
      }
    }
  }
  const kind = (assetKind || '').trim().toLowerCase();
  if (kind === 'ssh') return 'ssh.svg';
  if (kind === 'k8s') return 'kubernetes.svg';
  return null;
}

export const DbDriverIcon: React.FC<DbDriverIconProps> = ({
  driverKey,
  assetKind,
  size = 16,
  style
}) => {
  const { themeSpec } = useApp();
  const iconFile = useMemo(() => resolveDriverIconFile(driverKey, assetKind), [driverKey, assetKind]);
  const src = iconFile ? `/db-icons/${iconFile}` : null;
  const [imgFailed, setImgFailed] = useState(false);

  useEffect(() => {
    setImgFailed(false);
  }, [src]);

  if (!src || imgFailed) {
    const isSsh = (assetKind || '').toLowerCase() === 'ssh' || (driverKey || '').toLowerCase().includes('ssh');
    return isSsh ? (
      <CloudServerOutlined
        style={{
          fontSize: size,
          color: themeSpec.colors.warning,
          flexShrink: 0,
          ...style
        }}
      />
    ) : (
      <DatabaseOutlined
        style={{
          fontSize: size,
          color: themeSpec.colors.accent,
          flexShrink: 0,
          ...style
        }}
      />
    );
  }

  return (
    <img
      src={src}
      alt={driverKey || assetKind || 'database'}
      width={size}
      height={size}
      onError={() => setImgFailed(true)}
      style={{
        width: size,
        height: size,
        objectFit: 'contain',
        display: 'inline-block',
        verticalAlign: 'middle',
        flexShrink: 0,
        ...style
      }}
    />
  );
};
