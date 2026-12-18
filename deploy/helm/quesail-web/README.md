# Quesail Web Helm Chart (HA Multi-Replica)

High-availability Kubernetes deployment chart for Quesail Web Control Plane.

## Architecture Requirements
- **Shared Metadata Database**: PostgreSQL 16+ (`secrets.dbDSN` or `config.dbHost`)
- **Cross-Replica Real-Time Bus**: Redis 7+ (`redis.enabled=true`, `redis.addr`) for SSE / Ticket log / Notification fan-out across pods
- **Shared Audit & Bastion Recordings**: S3 / MinIO (`s3.enabled=true`, `s3.endpoint`, `s3.bucket`)
- **Pod Anti-Interruption & Scaling**: HPA (`autoscaling.enabled=true`) + PodDisruptionBudget (`pdb.minAvailable=1`)

## Quick Install
```bash
helm upgrade --install quesail ./deploy/helm/quesail-web \
  --namespace quesail --create-namespace \
  --set secrets.masterKey="your-32-byte-secret-master-key" \
  --set secrets.dbDSN="postgres://quesail:pass@pg-primary:5432/quesail?sslmode=disable" \
  --set redis.addr="redis-master:6379" \
  --set s3.endpoint="http://minio:9000" \
  --set s3.bucket="quesail-recordings"
```
