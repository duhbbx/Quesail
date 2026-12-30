// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/optimizer/colored_egraph.hpp"
#include "quesail/sql/optimizer/deep_semantic_lint.hpp"
#include "quesail/sql/optimizer/migration_safety_prover.hpp"
#include "quesail/sql/optimizer/smt_arithmetic_solver.hpp"
#include "quesail/sql/optimizer/usemiring_equivalence.hpp"
#include <cstdint>
#include <QtTest>

class SqlOptimizerCoverageTest final : public QObject {
    Q_OBJECT
private slots:
    void smtArithmeticSolverHandlesEquivalenceAndUnsat() {
        using namespace quesail::sql::optimizer;
        const std::vector<SmtVarDecl> vars{
            {"x", SmtDomainKind::Integer, false},
            {"y", SmtDomainKind::Integer, false},
            {"z", SmtDomainKind::Integer, true}};

        const auto eq = checkPredicateEquivalenceSmt("x >= 1 AND x <= 10", "x BETWEEN 1 AND 10", vars);
        QVERIFY(eq.status == SmtStatus::ProvenEquivalent);

        const auto neq = checkPredicateEquivalenceSmt("x > 5", "x >= 5", vars);
        QVERIFY(neq.status == SmtStatus::ProvenNotEquivalent);
        QVERIFY(!neq.witnessAssignment.empty());
        QVERIFY(neq.lhsEvalTrue != neq.rhsEvalTrue);

        QVERIFY(isPredicateUnsatisfiableSmt("x > 10 AND x < 5", vars));
        QVERIFY(!isPredicateUnsatisfiableSmt("x >= 10 AND x <= 10", vars));
        QVERIFY(!isPredicateUnsatisfiableSmt("z IS NULL", vars));
    }

    void uSemiringVerifiesSpjAndDistinctDifferences() {
        using namespace quesail::sql::optimizer;
        using quesail::sql::compiler::ModelSelect;
        using quesail::sql::compiler::ModelTable;
        LogicalPlan lhs, rhs;
        ModelTable tblA;
        tblA.name = {"orders"};
        ModelSelect qA;
        qA.tables.push_back(tblA);
        lhs.program.queries.push_back(qA);
        rhs.program.queries.push_back(qA);

        RelNode reserved;
        RelNode scan;
        scan.kind = RelKind::Scan;
        scan.query = 1;
        scan.table = 0;
        lhs.nodes = {reserved, scan};
        rhs.nodes = {reserved, scan};
        lhs.root = 1;
        rhs.root = 1;
        const auto same = verifyUSemiringEquivalence(lhs, rhs);
        QVERIFY(same.provenEquivalent());
        QCOMPARE(QString::fromLatin1(uSemiringStatusName(same.status)), QStringLiteral("proven_equivalent"));

        RelNode projL, projR;
        projL.kind = RelKind::Project;
        projL.inputs = {1};
        projR.kind = RelKind::Project;
        projR.inputs = {1};
        projR.distinct = true;
        lhs.nodes.push_back(projL);
        rhs.nodes.push_back(projR);
        lhs.root = 2;
        rhs.root = 2;
        const auto bagVsSet = verifyUSemiringEquivalence(lhs, rhs);
        QVERIFY(!bagVsSet.provenEquivalent());

        LogicalPlan other;
        ModelTable tblB;
        tblB.name = {"customers"};
        ModelSelect qB;
        qB.tables.push_back(tblB);
        other.program.queries.push_back(qB);
        other.nodes = {reserved, scan};
        other.root = 1;
        LogicalPlan base;
        base.program.queries.push_back(qA);
        base.nodes = {reserved, scan};
        base.root = 1;
        QVERIFY(verifyUSemiringEquivalence(base, other).provenNotEquivalent());
    }

    void coloredEGraphIsolatesPerColorMerges() {
        using namespace quesail::sql::optimizer;
        ColoredRelEGraph cg;
        const ColorId c1 = cg.registerColor("pg_mode", ColorKind::TargetDialect);
        const ColorId c2 = cg.registerColor("mysql_mode", ColorKind::TargetDialect);
        QCOMPARE(cg.colors().size(), std::size_t(2));

        RelENode n1, n2;
        n1.kind = RelKind::Scan;
        n1.tableKey = "t1";
        n2.kind = RelKind::Scan;
        n2.tableKey = "t2";
        const EClassId id1 = cg.addNode(n1);
        const EClassId id2 = cg.addNode(n2);
        QVERIFY(!cg.areEquivalentBase(id1, id2));
        cg.mergeInColor(id1, id2, c1);
        QVERIFY(cg.areEquivalentInColor(id1, id2, c1));
        QVERIFY(!cg.areEquivalentInColor(id1, id2, c2));
        QVERIFY(!cg.areEquivalentBase(id1, id2));
        cg.mergeBase(id1, id2);
        QVERIFY(cg.areEquivalentBase(id1, id2));
    }

    void deepSemanticLintAndMigrationSafetyProver() {
        using namespace quesail::sql::compiler;
        using namespace quesail::sql::optimizer;
        DialectProfile mysql;
        mysql.dialect = Dialect::MySQL;
        const auto diags = runDeepSemanticLint(
            mysql,
            "SELECT COUNT(*) FROM orders WHERE YEAR(created_at) = 2026;");
        bool sawNonSargable = false;
        for (const auto &d : diags) {
            if (d.ruleId == "V16_LINT_NONSARGABLE_RANGE") sawNonSargable = true;
        }
        QVERIFY(sawNonSargable || !diags.empty());

        const auto safeReport = proveMigrationSafety(
            mysql,
            "CREATE TABLE t_safe (id BIGINT PRIMARY KEY, name VARCHAR(64));");
        QCOMPARE(safeReport.statementsAnalyzed, std::size_t(1));
        QVERIFY(!safeReport.downMigrationStatements.empty());

        const auto dropReport = proveMigrationSafety(
            mysql,
            "DROP TABLE legacy_orders;");
        QVERIFY(!dropReport.zeroDowntimeSafe || !dropReport.reversible || !dropReport.hazards.empty());
    }
};

QTEST_MAIN(SqlOptimizerCoverageTest)
#include "sql_optimizer_coverage_test.moc"
