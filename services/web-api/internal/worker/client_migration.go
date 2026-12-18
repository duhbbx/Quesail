package worker

import (
	"context"
	"time"
)

func withLongMigrationTimeout(ctx context.Context, d time.Duration) (context.Context, context.CancelFunc) {
	if _, hasDeadline := ctx.Deadline(); hasDeadline {
		return ctx, func() {}
	}
	return context.WithTimeout(ctx, d)
}

func (c *UDSClient) SQLBatchAssess(ctx context.Context, p SQLBatchAssessParams) (SQLBatchAssessResult, error) {
	callCtx, cancel := withLongMigrationTimeout(ctx, 2*time.Minute)
	defer cancel()
	var res SQLBatchAssessResult
	err := c.call(callCtx, "worker.sql_batch_assess", p, &res, "")
	return res, err
}

func (c *UDSClient) MigrationSchemas(ctx context.Context, p MigrationSchemasParams) (MigrationSchemasResult, error) {
	var res MigrationSchemasResult
	err := c.call(ctx, "worker.migration_schemas", p, &res, "")
	return res, err
}

func (c *UDSClient) MigrationAssess(ctx context.Context, p MigrationAssessParams) (MigrationAssessResult, error) {
	callCtx, cancel := withLongMigrationTimeout(ctx, 5*time.Minute)
	defer cancel()
	var res MigrationAssessResult
	err := c.call(callCtx, "worker.migration_assess", p, &res, "")
	return res, err
}

func (c *UDSClient) MigrationPlan(ctx context.Context, p MigrationPlanParams) (MigrationPlanResult, error) {
	callCtx, cancel := withLongMigrationTimeout(ctx, 5*time.Minute)
	defer cancel()
	var res MigrationPlanResult
	err := c.call(callCtx, "worker.migration_plan", p, &res, "")
	return res, err
}

func (c *UDSClient) MigrationExecute(ctx context.Context, p MigrationExecuteParams) (MigrationExecuteResult, error) {
	callCtx, cancel := withLongMigrationTimeout(ctx, 10*time.Minute)
	defer cancel()
	var res MigrationExecuteResult
	err := c.call(callCtx, "worker.migration_execute", p, &res, "")
	return res, err
}
