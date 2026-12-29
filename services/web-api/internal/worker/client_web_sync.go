package worker

import "context"

func (c *UDSClient) ExportDictionary(ctx context.Context, p ExportDictionaryParams) (ExportDictionaryResult, error) {
	var res ExportDictionaryResult
	err := c.call(ctx, "worker.export_dictionary", p, &res, "")
	return res, err
}

func (c *UDSClient) FullTextSearch(ctx context.Context, p FullTextSearchParams) (FullTextSearchResult, error) {
	var res FullTextSearchResult
	err := c.call(ctx, "worker.fulltext_search", p, &res, "")
	return res, err
}

func (c *UDSClient) RenameNamespacePlan(ctx context.Context, p RenameNamespaceParams) (RenameNamespacePlanResult, error) {
	var res RenameNamespacePlanResult
	err := c.call(ctx, "worker.rename_namespace_plan", p, &res, "")
	return res, err
}

func (c *UDSClient) RenameNamespaceExecute(ctx context.Context, p RenameNamespaceParams) (RenameNamespaceExecuteResult, error) {
	var res RenameNamespaceExecuteResult
	err := c.call(ctx, "worker.rename_namespace_execute", p, &res, "")
	return res, err
}

func (c *UDSClient) ColumnImpact(ctx context.Context, p ColumnImpactParams) (ColumnImpactResult, error) {
	var res ColumnImpactResult
	err := c.call(ctx, "worker.column_impact", p, &res, "")
	return res, err
}

func (c *UDSClient) ChangeExpiredPassword(ctx context.Context, p ChangeExpiredPasswordParams) (ChangeExpiredPasswordResult, error) {
	var res ChangeExpiredPasswordResult
	err := c.call(ctx, "worker.change_expired_password", p, &res, "")
	return res, err
}

func (c *UDSClient) BatchObjectSQL(ctx context.Context, p BatchObjectSQLParams) (BatchObjectSQLResult, error) {
	var res BatchObjectSQLResult
	err := c.call(ctx, "worker.batch_object_sql", p, &res, "")
	return res, err
}

func (c *UDSClient) ProfileResult(ctx context.Context, p ProfileResultParams) (ProfileResultResponse, error) {
	var res ProfileResultResponse
	err := c.call(ctx, "worker.profile_result", p, &res, "")
	return res, err
}

func (c *UDSClient) ConvertProcedural(ctx context.Context, p ConvertProceduralParams) (ConvertProceduralResult, error) {
	var res ConvertProceduralResult
	err := c.call(ctx, "worker.convert_procedural", p, &res, "")
	return res, err
}

func (c *UDSClient) ScanPII(ctx context.Context, p ScanPIIParams) (ScanPIIResult, error) {
	var res ScanPIIResult
	err := c.call(ctx, "worker.scan_pii", p, &res, "")
	return res, err
}

func (c *UDSClient) ObjectStorageOp(ctx context.Context, p ObjectStorageOpParams) (ObjectStorageOpResult, error) {
	var res ObjectStorageOpResult
	err := c.call(ctx, "worker.object_storage_op", p, &res, "")
	return res, err
}

func (c *UDSClient) VectorOp(ctx context.Context, p VectorOpParams) (VectorOpResult, error) {
	var res VectorOpResult
	err := c.call(ctx, "worker.vector_op", p, &res, "")
	return res, err
}
