---
name: quesail
description: Inspect and manage database, NoSQL, command/service, and SSH connections shared through Quesail. Use when querying, inspecting, modifying, reviewing, or explaining SQL and service operations against a Quesail connection.
---

# Quesail

1. Discover authorized targets with `quesail_connections`, which reports each connection's `driver`, `category` (`sql`, `redis`, `mongo`, `command`, `ssh`), `permission`, `reads`, `capabilities`, and database scopes. In an embedded Quesail conversation it returns only the bound target; omit bound scope arguments from tool calls.
2. Use `quesail_server_info` for version/banner/capabilities and `quesail_catalog` to browse any database or service catalog tree (`databases`, `schemas`, `tables`, `views`, `collections`, `buckets`, `topics`, `queues`, `indexes`, `keys`, etc.).
3. On SQL connections: use `quesail_schemas`, `quesail_objects`, `quesail_context`, `quesail_describe`, `quesail_table_objects`, `quesail_ddl`, `quesail_dependencies`, and `quesail_search` for schema discovery. For data reads, use `quesail_select`, `quesail_sample`, `quesail_explain`, or `quesail_query`. Under `Data Write` or `Full Access`, `quesail_execute` executes SQL directly (with `transactional: true` supported).
4. On Redis/Valkey and MongoDB/DocumentDB: use `quesail_redis_scan`, `quesail_redis_read`, `quesail_redis_info`, `quesail_redis_write`, `quesail_mongo_collections`, `quesail_mongo_find`, `quesail_mongo_aggregate`, and `quesail_mongo_write` (plus `quesail_command_read` / `quesail_command_execute` for arbitrary native commands).
5. On other command/service connections (Elasticsearch, OpenSearch, Solr, Meilisearch, Qdrant, Milvus, Weaviate, ChromaDB, Neo4j, NebulaGraph, InfluxDB, VictoriaMetrics, Kafka, RabbitMQ, RocketMQ, Pulsar, MQTT, NATS, Artemis, SQS, ServiceBus, Pub/Sub, etcd, ZooKeeper, Nacos, Consul, DynamoDB, CouchDB, Couchbase, Firestore, CosmosDB, RavenDB, HBase, Salesforce): use `quesail_catalog`, `quesail_search`, `quesail_command_read` (read-only), and `quesail_command_execute` (`Data Write` / `Full Access`).
6. On SSH connections: use `quesail_ssh_ls` (`Schema`+), `quesail_ssh_read_file` and `quesail_ssh_inspect` (`ReadOnly`+), `quesail_ssh_write_file` and `quesail_ssh_manage_path` (`DataWrite` / `FullAccess`), and `quesail_ssh_exec` (`FullAccess`).
7. Keep SQL changes as reviewable drafts via `quesail_propose_sql` when human review is requested, and verify outcomes with `quesail_review_status`.

If MCP is unavailable, use `quesail-cli doctor`, `quesail-cli capabilities`, `quesail-cli server-info --connection ID`, `quesail-cli catalog --connection ID`, `quesail-cli schemas --connection ID`, or `quesail-cli context --connection ID`. SQL and command payloads can be read from stdin or `--file`. For a custom workspace, pass `--data-dir`. Use `quesail-cli agent status` to check the bundled Skill.
