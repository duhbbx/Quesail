// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

namespace quesail::sql::compiler {

enum class ModelExprKind {
  Name,
  Number,
  String,
  Null,
  Boolean,
  Parameter,
  Star,
  Unary,
  Binary,
  Call,
  NamedArgument,
  OutputArgument,
  BinaryLiteral,
  Cast,
  Between,
  In,
  IsNull,
  Case,
  Subquery,
  Exists,
  Default,
  Row,
  Quantified,
  Variable,
  Window,
  AggregateFilter, // operands: [aggregate call, boolean predicate].
  TypedLiteral, // Structured source type plus decoded literal, no raw SQL.
  Interval,
  Extract,
  TruthTest,
  ArrayConstructor,
  Subscript,
  MergeAction,
  LikeEscape, // operands: [value, pattern, explicit escape expression].
  Convert, // SQL Server CONVERT/TRY_CONVERT/TRY_CAST; value + optional style, castType owns the target.
  HierarchyValue, // Oracle LEVEL, CONNECT_BY_ISLEAF, and CONNECT_BY_ISCYCLE.
  OracleCursorAttribute,
  OracleSequenceValue, // Bound only after checking whether a column or PL/SQL symbol shadows it.
  PostgresMultiUnnest, // A FROM invocation with an output member for each array.
  PostgresSubstring,
  Collate, // one scalar operand and the name of the explicitly selected collation.
  DuckDbLambda,
  PostgresJsonPredicate,
  Db2SpecialRegister,
  SqlTrim, // source, optional trim character/set. Value is BOTH, LEADING or TRAILING.
  PostgresCompositeField, // one composite operand and an unqualified field name
  PostgresCompositeWildcard, // one composite operand expanded by the source server
  SqlServerTypeMethod, // :: includes the type name; . takes a receiver as its first operand.
  SequenceValue,
  AtTimeZone, // Value and written zone, or just value for AT LOCAL.
  MySqlUserVariableAssignment, // Canonical @variable in value and one scalar right-hand operand.
  OracleAssociativeChoice, // Key and value operands in a PL/SQL qualified expression.
  OracleExceptionStatus, // SQLCODE or SQLERRM bound to the implicit STANDARD package.
  OracleRecordField, // One record operand and the selected member name.
  OracleNestedCollectionElement, // A collection-valued expression and one parenthesized index.
  OracleReturningColumn, // One SQL column with an explicit OLD or NEW row version.
  MariaDbTriggerPredicate, // Native INSERTING, UPDATING or DELETING in a trigger body.
  OracleAssociativeIterator,
  OracleIteratorQuery,
  OracleIteratorDynamicQuery, // SQL text followed by positional input binds.
  CouchbaseMissing,
  CouchbaseObject, // Alternating key and value expressions in source order.
  CouchbaseField, // The first operand is the receiver and name is the field.
  CouchbaseSlice, // Receiver and written bounds. The value records which bounds are present.
  CouchbasePresenceTest,
  OracleIteratorCursor,
  VitessOffset,
  VitessSequenceValue,
  Db2iRelativeRecordNumber,
  TrinoRowField, TrinoRowWildcard, TrinoRelationOrRowWildcard,
  HsqlDbPeriodPredicate, // Four bounds, or two bounds and a point for CONTAINS.
  HsqlDbRowOverlaps, // SQL row form also permits an interval as the second value.
  CubridCollection, // Kind in value, plus scalar elements or a query whose cells become elements.
  CubridCollectionPredicate, // Native membership and set comparisons, with two operands.
  CrateObject, // The written keys are names, in the same order as the value operands.
  SqlServerPartitionValue, // [database.]$PARTITION.function(value).
  DatePart, // A validated unit keyword. Not a column reference or string literal.
  OracleRemoteCall, // Never bind a remote routine to a same-named local builtin, package or collection.
  Db2OrderOf, // Table designator in a sort list. rowBinding points to the ordered source, not a value.
  TypeAnnotation, // CockroachDB ::: or ANNOTATE_TYPE. One operand constrained by castType, no conversion.
  ClickHouseMap, // Alternating keys and values in source order. Duplicate keys are significant.
  ClickHouseTupleElement, // Receiver, ordinal/name and optional fallback. Value distinguishes dot from call.
  ClickHouseArrayElementOrNull, // Unlike bracket access, out-of-range scalar reads return NULL.
  ClickHouseMapFromArrays, // Two collections, unlike alternating keys and values in map(...).
  ClickHouseMapProjection, // mapKeys / mapValues, preserving duplicate entries and input order.
  Error, // Syntax-error recovery placeholder produced when recovery keeps parsing.
};
using ExprKind = ModelExprKind;

} // namespace quesail::sql::compiler
