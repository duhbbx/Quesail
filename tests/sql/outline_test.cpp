#include "quesail/sql/compiler/outline.hpp"

#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace sc = quesail::sql::compiler;

namespace {

void require(bool condition, const std::string &message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

const sc::SqlOutlineNode *findNode(const std::vector<sc::SqlOutlineNode> &nodes,
                                   std::string_view needle) {
  for (const auto &node : nodes) {
    if (node.label.find(needle) != std::string::npos) {
      return &node;
    }
    if (const auto *nested = findNode(node.children, needle)) {
      return nested;
    }
  }
  return nullptr;
}

const sc::SqlOutlineNode *findDirectChild(const std::vector<sc::SqlOutlineNode> &nodes,
                                          std::string_view needle) {
  for (const auto &node : nodes) {
    if (node.label.find(needle) != std::string::npos) {
      return &node;
    }
  }
  return nullptr;
}

void dumpTree(const std::vector<sc::SqlOutlineNode> &nodes, std::string &out, int depth = 0) {
  for (const auto &node : nodes) {
    out.append(static_cast<std::size_t>(depth * 2), ' ');
    out += node.label;
    out += '\n';
    dumpTree(node.children, out, depth + 1);
  }
}

std::string formatTree(const sc::SqlOutline &outline) {
  std::string out;
  dumpTree(outline.roots, out);
  return out;
}

bool containsLabel(const std::vector<sc::SqlOutlineNode> &nodes, std::string_view needle) {
  return findNode(nodes, needle) != nullptr;
}

void testEmpReportProcedure(sc::Dialect dialect, sc::SqlExtension extension,
                            const std::string &label) {
  const std::string sql =
      "CREATE OR REPLACE PROCEDURE proc_emp_report(p_dept_id IN NUMBER, p_mode IN VARCHAR2) IS\n"
      "  CURSOR c_emp IS SELECT emp_id, salary FROM employees WHERE dept_id = p_dept_id;\n"
      "  v_emp_id employees.emp_id%TYPE;\n"
      "  v_salary employees.salary%TYPE;\n"
      "  v_emp_count NUMBER := 0;\n"
      "  v_total_sal NUMBER := 0;\n"
      "  v_avg_sal NUMBER := 0;\n"
      "  v_dynamic_sql VARCHAR2(1000);\n"
      "  v_dynamic_cnt NUMBER := 0;\n"
      "  v_summary VARCHAR2(4000) := '';\n"
      "  e_no_employees EXCEPTION;\n"
      "BEGIN\n"
      "  OPEN c_emp;\n"
      "  LOOP\n"
      "    FETCH c_emp INTO v_emp_id, v_salary;\n"
      "    EXIT WHEN c_emp%NOTFOUND;\n"
      "    v_emp_count := v_emp_count + 1;\n"
      "    v_total_sal := v_total_sal + v_salary;\n"
      "  END LOOP;\n"
      "  CLOSE c_emp;\n"
      "  IF v_emp_count = 0 THEN RAISE e_no_employees;\n"
      "  END IF;\n"
      "  v_avg_sal := v_total_sal / v_emp_count;\n"
      "  IF p_mode IN ('DYN', 'ALL') THEN\n"
      "    v_dynamic_sql := 'SELECT COUNT(*) FROM employees WHERE dept_id = :1 AND salary > :2';\n"
      "    EXECUTE IMMEDIATE v_dynamic_sql INTO v_dynamic_cnt USING p_dept_id, v_avg_sal;\n"
      "    v_summary := v_summary || '[高于均薪人数:' || v_dynamic_cnt || ']';\n"
      "  END IF;\n"
      "  UPDATE employees SET salary = v_avg_sal WHERE dept_id = p_dept_id;\n"
      "  IF SQL%ROWCOUNT = 0 THEN\n"
      "    NULL;\n"
      "  END IF;\n"
      "END;\n";

  sc::LanguageOptions options;
  options.extension = extension;
  const auto outline = sc::outlineSql(dialect, sql, options);
  const auto dumped = formatTree(outline);

  require(outline.roots.size() == 1,
          label + ": expected 1 root, got " + std::to_string(outline.roots.size()) + "\n" + dumped);
  require(!containsLabel(outline.roots, "END IF"),
          label + ": stray END IF node found\n" + dumped);
  require(!containsLabel(outline.roots, "END LOOP"),
          label + ": stray END LOOP node found\n" + dumped);

  const auto *body = findNode(outline.roots[0].children, "BEGIN");
  require(body != nullptr, label + ": missing BEGIN block\n" + dumped);

  const auto *loop = findDirectChild(body->children, "LOOP");
  require(loop != nullptr, label + ": LOOP must be direct child of BEGIN\n" + dumped);
  require(findNode(loop->children, "FETCH c_emp") != nullptr,
          label + ": FETCH must be nested inside LOOP\n" + dumped);
  require(findNode(loop->children, "EXIT WHEN c_emp%NOTFOUND") != nullptr,
          label + ": EXIT WHEN must be nested inside LOOP\n" + dumped);

  const auto *closeNode = findDirectChild(body->children, "CLOSE c_emp");
  require(closeNode != nullptr, label + ": CLOSE c_emp must be direct child of BEGIN\n" + dumped);

  const auto *ifNoEmp = findDirectChild(body->children, "IF v_emp_count = 0");
  require(ifNoEmp != nullptr, label + ": IF v_emp_count = 0 must be direct child of BEGIN\n" + dumped);
  require(ifNoEmp->label.find("RAISE") == std::string::npos,
          label + ": RAISE must not be merged into IF header\n" + dumped);
  require(findNode(ifNoEmp->children, "RAISE e_no_employees") != nullptr,
          label + ": RAISE must be nested inside IF v_emp_count = 0\n" + dumped);
  require(findDirectChild(body->children, "RAISE e_no_employees") == nullptr,
          label + ": RAISE must not be a sibling of IF\n" + dumped);

  const auto *ifDyn = findDirectChild(body->children, "IF p_mode IN ('DYN', 'ALL')");
  require(ifDyn != nullptr, label + ": IF p_mode must be direct child of BEGIN\n" + dumped);
  require(ifDyn->label.find("v_dynamic_sql") == std::string::npos,
          label + ": first statement after THEN must not be merged into IF header\n" + dumped);
  require(findNode(ifDyn->children, "v_dynamic_sql :=") != nullptr,
          label + ": v_dynamic_sql assignment must be nested inside IF p_mode\n" + dumped);
  require(findNode(ifDyn->children, "EXECUTE IMMEDIATE v_dynamic_sql") != nullptr,
          label + ": EXECUTE IMMEDIATE must be nested inside IF p_mode\n" + dumped);
  require(findNode(ifDyn->children, "v_summary :=") != nullptr,
          label + ": v_summary assignment must be nested inside IF p_mode\n" + dumped);
  require(findDirectChild(body->children, "EXECUTE IMMEDIATE") == nullptr,
          label + ": EXECUTE IMMEDIATE must not be a sibling of IF\n" + dumped);
  require(findDirectChild(body->children, "v_summary :=") == nullptr,
          label + ": v_summary assignment must not be a sibling of IF\n" + dumped);

  require(findDirectChild(body->children, "UPDATE employees") != nullptr,
          label + ": UPDATE employees must be direct child of BEGIN\n" + dumped);
}

void testBranchesMergeContinueAndLabeledLoop() {
  const std::string sql =
      "CREATE OR REPLACE PROCEDURE proc_complex(p_x IN NUMBER) IS\n"
      "  v_res NUMBER := 0;\n"
      "BEGIN\n"
      "  <<outer_loop>>\n"
      "  FOR i IN 1..5 LOOP\n"
      "    CONTINUE WHEN i = 2;\n"
      "    IF p_x > 10 THEN\n"
      "      IF i > 3 THEN\n"
      "        v_res := v_res + i;\n"
      "      END IF;\n"
      "      MERGE INTO tgt t USING src s ON (t.id = s.id)\n"
      "        WHEN MATCHED THEN UPDATE SET t.val = s.val;\n"
      "    ELSIF p_x > 0 THEN\n"
      "      v_res := 1;\n"
      "    ELSE\n"
      "      v_res := -1;\n"
      "    END IF;\n"
      "  END LOOP outer_loop;\n"
      "END;\n";

  for (const auto ext : {sc::SqlExtension::None, sc::SqlExtension::Dameng}) {
    sc::LanguageOptions options;
    options.extension = ext;
    const auto outline = sc::outlineSql(sc::Dialect::Oracle, sql, options);
    const auto dumped = formatTree(outline);

    require(outline.roots.size() == 1, "complex: expected 1 root\n" + dumped);
    require(!containsLabel(outline.roots, "END IF"), "complex: stray END IF\n" + dumped);
    require(!containsLabel(outline.roots, "END LOOP"), "complex: stray END LOOP\n" + dumped);

    const auto *body = findNode(outline.roots[0].children, "BEGIN");
    require(body != nullptr, "complex: missing BEGIN\n" + dumped);
    const auto *outerLoop = findNode(body->children, "FOR i IN 1..5");
    require(outerLoop != nullptr, "complex: missing FOR loop\n" + dumped);
    require(findNode(outerLoop->children, "CONTINUE WHEN i = 2") != nullptr,
            "complex: CONTINUE WHEN must be nested inside FOR loop\n" + dumped);
    const auto *outerIf = findNode(outerLoop->children, "IF p_x > 10");
    require(outerIf != nullptr, "complex: IF p_x > 10 must be nested inside FOR loop\n" + dumped);
    const auto *innerIf = findNode(outerIf->children, "IF i > 3");
    require(innerIf != nullptr, "complex: inner IF must be nested inside outer IF\n" + dumped);
    require(findNode(innerIf->children, "v_res := v_res + i") != nullptr,
            "complex: v_res := v_res + i must be nested inside inner IF\n" + dumped);
    require(findNode(outerIf->children, "MERGE INTO tgt") != nullptr,
            "complex: MERGE must be nested inside outer IF\n" + dumped);
    const auto *elsif = findNode(outerIf->children, "ELSIF p_x > 0");
    require(elsif != nullptr && findNode(elsif->children, "v_res := 1") != nullptr,
            "complex: ELSIF branch must nest v_res := 1\n" + dumped);
    const auto *elseBranch = findNode(outerIf->children, "ELSE");
    require(elseBranch != nullptr && findNode(elseBranch->children, "v_res := -1") != nullptr,
            "complex: ELSE branch must nest v_res := -1\n" + dumped);
  }
}

void testDamengDeclareWithoutAs() {
  const std::string sql =
      "CREATE OR REPLACE PROCEDURE dm_proc(p_id INT)\n"
      "DECLARE\n"
      "  v_cnt INT := 0;\n"
      "BEGIN\n"
      "  IF p_id > 0 THEN\n"
      "    v_cnt := p_id;\n"
      "    UPDATE employees SET salary = v_cnt WHERE id = p_id;\n"
      "  END IF;\n"
      "END;\n";

  sc::LanguageOptions options;
  options.extension = sc::SqlExtension::Dameng;
  const auto outline = sc::outlineSql(sc::Dialect::Oracle, sql, options);
  const auto dumped = formatTree(outline);

  require(outline.roots.size() == 1, "dameng-declare: expected 1 root\n" + dumped);
  require(!containsLabel(outline.roots, "END IF"), "dameng-declare: stray END IF\n" + dumped);
  const auto *ifNode = findNode(outline.roots[0].children, "IF p_id > 0");
  require(ifNode != nullptr, "dameng-declare: missing IF node\n" + dumped);
  require(findNode(ifNode->children, "v_cnt := p_id") != nullptr,
          "dameng-declare: v_cnt must be nested inside IF\n" + dumped);
  require(findNode(ifNode->children, "UPDATE employees") != nullptr,
          "dameng-declare: UPDATE must be nested inside IF\n" + dumped);
}

void testStandaloneProceduralSnippet() {
  const std::string sql =
      "CLOSE c_emp;\n"
      "IF v_emp_count = 0 THEN RAISE e_no_employees;\n"
      "END IF;\n"
      "IF p_mode IN ('DYN', 'ALL') THEN v_dynamic_sql := 'SELECT 1';\n"
      "  EXECUTE IMMEDIATE v_dynamic_sql;\n"
      "END IF;\n"
      "UPDATE employees SET sal = 1;\n";

  for (const auto dialect : {sc::Dialect::Oracle, sc::Dialect::PostgreSQL}) {
    const auto outline = sc::outlineSql(dialect, sql);
    const auto dumped = formatTree(outline);

    require(outline.roots.size() == 4,
            "standalone: expected 4 roots, got " + std::to_string(outline.roots.size()) + "\n" + dumped);
    require(!containsLabel(outline.roots, "END IF"), "standalone: stray END IF\n" + dumped);
    const auto *firstIf = findDirectChild(outline.roots, "IF v_emp_count = 0");
    require(firstIf != nullptr && findNode(firstIf->children, "RAISE e_no_employees") != nullptr,
            "standalone: RAISE must be nested inside first IF\n" + dumped);
    const auto *secondIf = findDirectChild(outline.roots, "IF p_mode IN ('DYN', 'ALL')");
    require(secondIf != nullptr &&
                findNode(secondIf->children, "v_dynamic_sql :=") != nullptr &&
                findNode(secondIf->children, "EXECUTE IMMEDIATE v_dynamic_sql") != nullptr,
            "standalone: inner statements must be nested inside second IF\n" + dumped);
  }
}

void testPostgresNonProceduralStatementsUnchanged() {
  const std::string sql =
      "BEGIN;\n"
      "DECLARE c CURSOR FOR SELECT id FROM orders;\n"
      "FETCH 10 FROM c;\n"
      "COMMIT;\n";
  const auto outline = sc::outlineSql(sc::Dialect::PostgreSQL, sql);
  const auto dumped = formatTree(outline);
  require(outline.roots.size() == 4,
          "pg-tx: expected 4 top-level statements, got " + std::to_string(outline.roots.size()) + "\n" + dumped);
  require(!containsLabel(outline.roots, "PL/SQL BLOCK"),
          "pg-tx: transaction/cursor must not be treated as anonymous block\n" + dumped);
}

void testSimpleQueryAndDmlCstFastPath() {
  const std::string sql =
      "WITH active_u AS (SELECT id FROM users WHERE active = TRUE)\n"
      "SELECT u.id, o.total FROM active_u u INNER JOIN orders o ON u.id = o.user_id;\n"
      "INSERT INTO users (id, name) VALUES (1, 'alice');\n"
      "UPDATE users SET name = 'bob' WHERE id = 1;\n"
      "DELETE FROM users WHERE id = 1 RETURNING id;\n";
  const auto outline = sc::outlineSql(sc::Dialect::PostgreSQL, sql);
  const auto dumped = formatTree(outline);
  require(outline.roots.size() == 4,
          "fastpath: expected 4 roots, got " + std::to_string(outline.roots.size()) + "\n" + dumped);
  require(!outline.partial, "fastpath: expected non-partial outline\n" + dumped);
  require(outline.roots[0].label == "WITH", "fastpath: root 0 label mismatch\n" + dumped);
  const auto *cte = findDirectChild(outline.roots[0].children, "CTE active_u");
  require(cte != nullptr && findDirectChild(cte->children, "FROM users") != nullptr,
          "fastpath: CTE active_u missing FROM users child\n" + dumped);
  require(findDirectChild(outline.roots[0].children, "FROM active_u") != nullptr,
          "fastpath: missing FROM active_u\n" + dumped);
  require(findDirectChild(outline.roots[0].children, "JOIN orders") != nullptr,
          "fastpath: missing JOIN orders\n" + dumped);
  require(outline.roots[1].label == "INSERT users",
          "fastpath: root 1 label mismatch\n" + dumped);
  require(outline.roots[2].label == "UPDATE users",
          "fastpath: root 2 label mismatch\n" + dumped);
  require(outline.roots[3].label == "DELETE users",
          "fastpath: root 3 label mismatch\n" + dumped);
  require(findDirectChild(outline.roots[3].children, "RETURNING") != nullptr,
          "fastpath: DELETE missing RETURNING child\n" + dumped);
  for (const auto &r : outline.roots) {
    require(r.range.end > r.range.begin, "fastpath: invalid root range");
  }
}

} // namespace

int main() {
  try {
    testEmpReportProcedure(sc::Dialect::Oracle, sc::SqlExtension::None, "oracle");
    testEmpReportProcedure(sc::Dialect::Oracle, sc::SqlExtension::Dameng, "dameng");
    testEmpReportProcedure(sc::Dialect::PostgreSQL, sc::SqlExtension::None, "postgres");
    testEmpReportProcedure(sc::Dialect::PostgreSQL, sc::SqlExtension::OpenGauss, "opengauss");
    testEmpReportProcedure(sc::Dialect::PostgreSQL, sc::SqlExtension::HighGo, "highgo");
    testBranchesMergeContinueAndLabeledLoop();
    testDamengDeclareWithoutAs();
    testStandaloneProceduralSnippet();
    testPostgresNonProceduralStatementsUnchanged();
    testSimpleQueryAndDmlCstFastPath();
    std::cout << "PASS outline_test\n";
    return 0;
  } catch (const std::exception &ex) {
    std::cerr << "FAIL outline_test: " << ex.what() << "\n";
    return 1;
  }
}
