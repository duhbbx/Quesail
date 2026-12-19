import importlib.util
import pathlib
import unittest

SCRIPT = pathlib.Path(__file__).resolve().parent.parent / "scripts" / "check-runtime-budget.py"
SPEC = importlib.util.spec_from_file_location("check_runtime_budget", SCRIPT)
MOD = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MOD)


class RuntimeBudgetTest(unittest.TestCase):
    def test_parses_startup_log(self):
        text = (
            "Quesail 0.62.0 | 2026-12-19T03:00:00.000Z\n"
            "stage\telapsed_ms\ttotal_ms\n"
            "workspace_path_and_lock\t12.34\t12.34\n"
            "window_show_returned\t450.00\t812.50\n"
        )
        stages = MOD.parse_startup_log(text)
        self.assertEqual(stages["window_show_returned"], 812.5)

    def test_parses_macos_footprint_and_heap(self):
        fp = (
            "quesail [1234]: 64-bit    Footprint: 178 MB (16384 bytes per page)\n"
            "  90 MB        0 B          0 B          6    IOSurface\n"
            "    phys_footprint: 178 MB\n"
        )
        parsed = MOD.parse_macos_footprint(fp)
        self.assertEqual(parsed["phys_footprint_mb"], 178.0)
        self.assertEqual(parsed["iosurface_mb"], 90.0)
        self.assertEqual(parsed["iosurface_regions"], 6)

        hp = (
            "       1        640     640.0   NSKVONotifying_QNSWindow   ObjC    libqcocoa.dylib\n"
            "       2        640     320.0   QCocoaWindow               C++     libqcocoa.dylib\n"
        )
        wins = MOD.parse_macos_heap_windows(hp)
        self.assertEqual(wins, {"qcocoa_windows": 2, "qns_windows": 1})

    def test_parses_linux_proc_status_and_evaluates_budget(self):
        status = "Name:\tquesail\nVmHWM:\t  196608 kB\nVmRSS:\t  184320 kB\n"
        parsed = MOD.parse_linux_proc_status(status)
        self.assertEqual(parsed["rss_mb"], 180.0)
        self.assertEqual(parsed["hwm_mb"], 192.0)

        budget = {
            "macos": {
                "max_startup_ms": 3000,
                "max_phys_footprint_mb": 200,
                "max_iosurface_mb": 100,
                "max_iosurface_regions": 20,
                "max_native_windows": 2,
            },
            "package_max_mb": {"macos_app": 400},
        }
        self.assertEqual(
            MOD.evaluate_runtime_budget(
                {"startup_ms": 900, "phys_footprint_mb": 178, "iosurface_mb": 90, "iosurface_regions": 6, "native_windows": 1},
                budget,
                "macos",
            ),
            [],
        )
        errs = MOD.evaluate_runtime_budget({"phys_footprint_mb": 657, "native_windows": 48}, budget, "macos")
        self.assertEqual(len(errs), 2)

        total_mb, pkg_errs = MOD.evaluate_package_budget({"total_bytes": 450 * 1024 * 1024}, budget, "macos_app")
        self.assertEqual(total_mb, 450.0)
        self.assertEqual(len(pkg_errs), 1)


if __name__ == "__main__":
    unittest.main()
