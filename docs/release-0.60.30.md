# Quesail 0.60.30 Release Notes

## Sanitizer Test Stability

- Raised the `quesail-federate` subprocess wait timeouts (`5000` -> `15000` ms) in `tests/core_test.cpp` (`CoreTest::federatedCommandReadsOnlyRegisteredSqliteTables`) and increased `quesail-core` CTest `TIMEOUT` from `30` to `90` seconds in `CMakeLists.txt` so ASan + UBSan builds complete reliably without subprocess or teardown timeouts.
