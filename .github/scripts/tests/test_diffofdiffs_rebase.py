import importlib.util
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch


def load_script(name):
    path = Path(__file__).resolve().parents[1] / f"diffofdiffs-{name}.py"
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


compare = load_script("compare")
comment = load_script("comment")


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


class CounterpartTest(unittest.TestCase):
    def claim(self, new, old, copies=(), reference="", unreferenced=()):
        results = [{"backport": sha, "subject": "Same title",
                    "reference": "" if sha in unreferenced else reference}
                   for sha in new]

        def reproduce(repo, binary, backport, candidates):
            return next((sha for sha in candidates if (backport, sha) in copies), None)

        with (patch.object(compare, "_cherry_pick_trailers", return_value=[]),
              patch.object(compare, "_prev_reference", return_value=reference),
              patch.object(compare, "_first_reproduced", side_effect=reproduce)):
            return compare.claim_counterparts(None, None, results, {"Same title": old})

    def test_new_patch_cannot_claim_a_copy_with_the_same_title(self):
        claims, unresolved = self.claim(["A'", "B'", "new"], ["B", "A"],
                                        {("A'", "A"), ("B'", "B")})
        self.assertEqual(claims, {"A'": "A", "B'": "B"})
        self.assertFalse(unresolved)

    def test_ports_of_the_same_upstream_commit_can_differ(self):
        claims, unresolved = self.claim(["A'"], ["B", "A"], {("A'", "A")}, reference="abcd")
        self.assertEqual(claims, {"A'": "A"})
        self.assertFalse(unresolved)

    def test_ambiguous_source_does_not_hide_an_exact_copy(self):
        claims, unresolved = self.claim(["A'", "edited"], ["B", "A"], {("A'", "A")},
                                        reference="abcd", unreferenced={"A'"})
        self.assertEqual(claims, {"A'": "A"})
        self.assertEqual(set(unresolved), {"edited"})

    def test_competing_edits_leave_the_old_commit_unclaimed(self):
        claims, unresolved = self.claim(["first", "second"], ["old"])
        self.assertFalse(claims)
        self.assertEqual(set(unresolved), {"first", "second"})

    def test_uncontested_edit_is_compared(self):
        claims, unresolved = self.claim(["edited"], ["old"])
        self.assertEqual(claims, {"edited": "old"})
        self.assertFalse(unresolved)

    def test_reapplied_copies_keep_their_order(self):
        copies = {(new, old) for new in ("first", "reapply") for old in ("A1", "A2")}
        claims, _ = self.claim(["first", "reapply"], ["A2", "A1"], copies)
        self.assertEqual(claims, {"first": "A1", "reapply": "A2"})

    def test_identical_reapplies_probe_only_the_newest_available_copy(self):
        new = [f"new-{i}" for i in range(6)]
        old = [f"old-{i}" for i in range(6)]
        results = [{"backport": sha, "subject": "Same title"} for sha in new]
        probes = []

        def run(argv, timeout):
            if argv[0] == "diffofdiffs":
                probes.append(tuple(argv[-2:]))
            return ""

        with tempfile.TemporaryDirectory() as tmp, patch.object(compare, "run", run):
            claims, unresolved = compare.claim_counterparts(
                Path(tmp) / "repo.git", "diffofdiffs", results, {"Same title": old[::-1]})
        self.assertEqual(probes, list(zip(reversed(new), reversed(old))))
        self.assertEqual(claims, dict(zip(new, old)))
        self.assertFalse(unresolved)

    def test_ambiguous_revert_target_names_neither_old_commit(self):
        old = ["abcd" + "1" * 36, "abcd" + "2" * 36]
        with patch.object(compare, "run", return_value="This reverts commit abcd."):
            self.assertEqual(compare._revert_targets(None, [{"backport": "revert"}], old), set())


class RebaseCommentTest(unittest.TestCase):
    def render(self, status, **entries):
        sha = "a" * 40
        results = [{"backport": sha, "status": status}]
        rebase = {"previous_branch": "rlc-10/old", **entries}
        links = {"run": "run", "pr": "pr", "repo": "repo"}
        return comment.rebase_comment_body({"head_sha": sha, "base_sha": sha}, rebase,
                                           results, links, None)[0]

    def test_unresolved_match_is_not_counted_as_paired(self):
        entry = {"backport": "a" * 40, "status": "failed", "subject": "A", "error": "ambiguous"}
        body = self.render("no_reference", matches=[entry])
        self.assertIn("Paired 0 of 1 backport", body)
        self.assertNotIn("Every backport was paired", body)

    def test_fallback_difference_is_in_the_heading(self):
        entry = {"backport": "a" * 40, "subject": "A"}
        body = self.render("differs", fallback=[entry])
        self.assertIn("1 unmatched commit differs from upstream", body.splitlines()[0])

    def test_no_pairs_and_no_reference_is_not_a_clean_comparison(self):
        entry = {"backport": "a" * 40, "subject": "A"}
        body = self.render("no_reference", fallback=[entry])
        self.assertNotIn("No differences were found", body)
        self.assertIn("No backports were compared with the previous branch", body)


class PublishTest(unittest.TestCase):
    head, base, old = ("a" * 40, "b" * 40, "c" * 40)

    def publish(self, conclusion, **fields):
        results = [{"backport": self.head, "upstream": self.base, "status": "matches"}]
        artifact = {"head_sha": self.head, "base_sha": self.base, "run_attempt": 1,
                    "results": results, **fields}
        run = {"head_sha": self.head, "html_url": "run",
               "pull_requests": [{"number": 1, "base": {"sha": self.base}}]}
        job = {"name": "compare-backports", "run_attempt": 1, "status": "completed",
               "conclusion": conclusion}
        pages = [run, [{"jobs": [job]}],
                 [{"artifacts": [{"name": "diffofdiffs-results-1", "expired": False}]}]]
        with (patch.dict(comment.os.environ, {"GITHUB_REPOSITORY": "test/repo", "RUN_ID": "1"}),
              patch.object(comment, "gh_api", side_effect=pages),
              patch.object(comment, "download_results", return_value=artifact),
              patch.object(comment, "post_comment") as post):
            status = comment.main()
        return status, [call.args[2] for call in post.call_args_list]

    def pair_failure(self):
        return {"previous_branch": "old", "previous_sha": self.old, "fallback": [], "skipped": [],
                "matches": [{"backport": self.head, "counterpart": self.old, "status": "failed",
                             "error": "pair failed"}]}

    def test_previous_only_failure_leaves_upstream_result_intact(self):
        for rebase, error in ((self.pair_failure(), "pair failed"),
                              ({"previous_branch": "old", "error": "fetch failed"}, "fetch failed")):
            with self.subTest(error=error):
                status, (upstream, previous) = self.publish("failure", rebase=rebase)
                self.assertEqual(status, 1)
                self.assertIn("No differences found", upstream.splitlines()[0])
                self.assertNotIn(error, upstream)
                self.assertIn(error, previous)

    def test_invalid_or_incomplete_rebase_cannot_explain_a_failed_job(self):
        bad_coverage = self.pair_failure()
        bad_coverage["matches"][0]["backport"] = self.old
        cases = [({"previous_branch": "old", "error": "  "}, "empty error message"),
                 ({"previous_branch": "old", "matches": [{"status": "failed"}]}, "malformed commit ID"),
                 (bad_coverage, "do not cover the pull request")]
        for rebase, error in cases:
            for conclusion in ("success", "failure"):
                with self.subTest(error=error, conclusion=conclusion):
                    status, (upstream, previous) = self.publish(conclusion, rebase=rebase)
                    self.assertEqual(status, 1)
                    if conclusion == "success":
                        self.assertIn("No differences found", upstream.splitlines()[0])
                    else:
                        self.assertIn("The comparison job ended with failure", upstream)
                    self.assertIn(error, previous)

    def test_pair_error_does_not_explain_a_cancellation_or_timeout(self):
        for conclusion in ("cancelled", "timed_out"):
            with self.subTest(conclusion=conclusion):
                status, (upstream, previous) = self.publish(conclusion, rebase=self.pair_failure())
                self.assertEqual(status, 1)
                self.assertIn(f"The comparison job ended with {conclusion}", upstream)
                self.assertIn("pair failed", previous)

    def test_wrong_head_or_attempt_cannot_supply_a_second_comment(self):
        for fields in ({"head_sha": self.old}, {"run_attempt": 2}):
            with self.subTest(fields=fields):
                status, (upstream,) = self.publish("failure", rebase=self.pair_failure(), **fields)
                self.assertEqual(status, 1)
                self.assertIn("don't belong to this", upstream)

    def test_ordinary_pr_stays_upstream_only(self):
        status, (upstream,) = self.publish("success")
        self.assertEqual(status, 0)
        self.assertIn("No differences found", upstream.splitlines()[0])
        status, (upstream,) = self.publish("failure")
        self.assertEqual(status, 1)
        self.assertIn("The comparison job ended with failure", upstream)
