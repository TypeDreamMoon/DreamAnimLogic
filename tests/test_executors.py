"""Native extension points, portable fallbacks and permission checks."""
import unittest

import _bootstrap  # noqa: F401
import dal
from dal.cppbackend import CppOptions, generate_cpp
from dal.interp import Interpreter
from dal.mockhost import MockHost
from dal.pybackend import load_class


def logic(body):
    src = "logic Hooks; input Speed: float; state Rate: float; update(dt) {" + body + "}"
    return dal.check_source(src, "Hooks.dal").module


class ExecutorTests(unittest.TestCase):
    def test_fallback(self):
        m = logic("executor Nudge read(Speed) write(Rate); executor Pace read(Speed) write(Rate) replaceable { Rate += 2.0; }")
        py = load_class(m)(MockHost())
        ref = Interpreter(m, MockHost())
        for _ in range(3):
            py.update(0.01)
            ref.update(0.01)
        self.assertEqual(py.Rate, 6.)
        self.assertEqual(ref.values["Rate"], 6.)
        cpp = generate_cpp(m, CppOptions(module_api="GAME_API"))
        self.assertIn("class GAME_API UDalExecutor", cpp["DalExecutor.h"])
        self.assertIn('TEXT("Pace"), EDalOrder::Replace', cpp["Hooks.cpp"])
        self.assertNotIn('TEXT("Nudge"), EDalOrder::Replace', cpp["Hooks.cpp"])
        self.assertIn('TEXT("Nudge"), EDalOrder::After', cpp["Hooks.cpp"])

    def test_opt_in(self):
        m = logic("Rate = Speed;")
        self.assertNotIn("DalExecutor.h", generate_cpp(m))
        f = generate_cpp(m, CppOptions(executors=True))["Hooks.cpp"]
        self.assertLess(f.index('TEXT("BeforeSample")'), f.index('TEXT("AfterSample")'))
        self.assertLess(f.index('TEXT("BeforeUpdate")'), f.index("DalUpdate(DeltaSeconds);"))
        self.assertGreater(f.index('TEXT("AfterUpdate")'), f.index("DalUpdate(DeltaSeconds);"))

    def test_else_does_not_swallow_point(self):
        m = logic("if(Speed>0.0){Rate=1.0;}else{executor Low write(Rate) replaceable {Rate=0.2;}}")
        self.assertIn('TEXT("Low"), EDalOrder::Replace', generate_cpp(m)["Hooks.cpp"])

    def test_rejected(self):
        for invalid in ("executor A write(Speed);", "executor BeforeUpdate;", "executor A; executor a;",
                        "executor A read(Unknown);", "executor A read(Speed,Speed);",
                        "executor A replaceable { Rate=0.0; }", "executor A write(Rate) replaceable;",
                        "executor A write(Rate) replaceable {return;}",
                        "var tmp = 0.5; executor A write(Rate) replaceable {tmp=0.0;}"):
            with self.subTest(invalid=invalid), self.assertRaises(dal.DalError):
                logic(invalid)

    def test_actor_stages(self):
        m = dal.check_source("logic Motor : actor; update(dt) { host.jump(); }").module
        c = generate_cpp(m, CppOptions(executors=True))["Motor.cpp"]
        self.assertLess(c.index("DalExecutors.Prepare"), c.index('TEXT("BeforeSample")'))
        self.assertLess(c.index('TEXT("AfterUpdate")'), c.index('TEXT("BeforeFlush")'))
        self.assertLess(c.index('TEXT("BeforeFlush")'), c.index('DalFlushCommands();'))
