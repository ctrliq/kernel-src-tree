import importlib.util
from pathlib import Path
import subprocess
import tempfile
import unittest


def load_script(name):
    path = Path(__file__).resolve().parents[1] / f"diffofdiffs-{name}.py"
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


compare = load_script("compare")


class PreviousBranchTest(unittest.TestCase):
    title = "[RLC-10] Rebase Custom Changes"
    legacy = "Cherry-pick all code from previous branch `rlc-10/old`"
    marker = "<!-- diffofdiffs: previous-branch=rlc-10/other -->"

    def test_marker_precedes_legacy(self):
        body = self.legacy + "\r\n" + self.marker
        self.assertEqual(compare.previous_branch(self.title, body), "rlc-10/other")
        self.assertFalse(compare.previous_branch("Ordinary PR", self.legacy))

    def test_legacy_branch_is_not_a_marker_placeholder(self):
        body = (self.marker.replace("rlc-10/other", "BRANCH") + "\n"
                + self.legacy.replace("rlc-10/old", "X"))
        self.assertEqual(compare.previous_branch(self.title, body), "X")

    def test_examples_do_not_override_legacy(self):
        for example in (f"~~~~md\n```\n{self.marker}\n~~~~",
                        f"````\n```\n{self.marker}\n````",
                        f"    {self.marker}", f"> {self.marker}"):
            with self.subTest(example=example):
                body = example + "\r\n" + self.legacy
                self.assertEqual(compare.previous_branch(self.title, body), "rlc-10/old")

    def test_invalid_marker_does_not_hide_valid_source(self):
        for name in ("a//b", "a/.hidden/b", "a/x.lock/b", "..", "BRANCH"):
            with self.subTest(name=name):
                body = self.marker.replace("rlc-10/other", name) + "\n" + self.legacy
                self.assertEqual(compare.previous_branch(self.title, body), "rlc-10/old")


class ImportBoundaryTest(unittest.TestCase):
    def test_tip_at_import_has_no_custom_history(self):
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "source"
            dest = Path(tmp) / "comparison.git"
            branch = "rlc-10/test"

            def git(*args):
                return subprocess.check_output(["git", "-c", "user.name=Fixture", "-c",
                                                "user.email=fixture@example.invalid",
                                                "-c", "commit.gpgSign=false", *args],
                                               text=True).strip()

            git("init", "-q", "-b", branch, source)
            git("-C", source, "commit", "--allow-empty", "-qm", "Vendor import")
            git("-C", source, "tag", "--no-sign", "-a", "resf_kernel-test", "-m", "Import")
            sha = git("-C", source, "rev-parse", "HEAD")
            git("init", "-q", "--bare", dest)
            self.assertEqual(compare.fetch_previous_branch(dest, source.as_uri(), branch, 1),
                             (sha, sha, False))
            self.assertEqual(git("-C", dest, "rev-list", f"{sha}..refs/prevbranch"), "")
