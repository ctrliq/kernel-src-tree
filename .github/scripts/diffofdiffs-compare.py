#!/usr/bin/env python3
"""Compare each backport in a pull request against its upstream commit.

Each PR commit whose message names an upstream commit is compared with
that commit by diffofdiffs in tree mode. The outcomes are written to
comparisons.json for the comment workflow, and the HTML reports of the
backports that differ are embedded in one page with a report selector.

A rolling-release rebase PR ("[RLC-X] Rebase Custom Changes") names the
previous branch it cherry-picks from. Its commits are additionally
paired with their sources on that branch by cherry-pick trailer or
subject. Each pair is compared the same way; commits without a counterpart on
the previous branch are compared with upstream only. Those outcomes are
written to comparisons.json under "rebase", and the differing pairs are
embedded in a second report page.
"""
from collections import Counter
from functools import cache
import json
import os
from pathlib import Path
import re
import subprocess
import sys

# GitHub's REST API lists at most this many commits for a pull request
MAX_COMMITS = 250
FETCH_SECONDS = 15 * 60
COMPARE_SECONDS = 2 * 60

REFERENCE = r"([0-9a-fA-F]{4,40})"
DECORATION = r"(?:HEAD -> |tag: )?[-A-Za-z0-9_./@+]+"
UPSTREAM_LINES = (
    re.compile(r"commit " + REFERENCE + r"(?: upstream\.| \(" + DECORATION +
               r"(?:, " + DECORATION + r")*\)| Author: [^\r\n]+)?[ \t]*"),
    re.compile(r"\[ Upstream commit " + REFERENCE + r" \][ \t]*"),
)
CHERRY_PICK_LINE = re.compile(
    r"[ \t]*\(cherry picked from commit " + REFERENCE + r"\)[ \t]*")
# The target line a git revert writes into the reverting commit's
# message, naming the commit it undid
REVERT_LINE = re.compile(
    r"This reverts commit " + REFERENCE + r"\.?[ \t]*")

# A rebase PR names the previous branch its changes were cherry-picked
# from: either with a marker the PR template carries on a line of its
# own, or with the prose line the rebase process already writes. Branch
# names keep the shape the workflow itself accepts.
BRANCH_NAME = r"[a-zA-Z0-9/_.{}-]{1,255}"
REBASE_MARKER = re.compile(
    r"^ {0,3}<!--[ \t]*diffofdiffs: previous-branch=(" + BRANCH_NAME + r")"
    r"[ \t]*-->[ \t]*$", re.MULTILINE)
# An own-line marker is still not necessarily filled in: the PR template
# leaves a bare placeholder behind when the author skips it
MARKER_PLACEHOLDERS = {"...", "\u2026", "X", "NAME", "BRANCH", "BRANCH_NAME",
                       "PREVIOUS_BRANCH", "{branch}", "{BRANCH}"}
REBASE_FENCE = re.compile(r" {0,3}(`{3,}|~{3,})(.*)")
REBASE_LEGACY = re.compile(
    r"Cherry-pick all code from previous branch `(" + BRANCH_NAME + r")`")
REBASE_TITLE = re.compile(r"^\[RLC-\d+\]\s+Rebase Custom Changes\b")
REBASE_TITLE_BRANCH = re.compile(r"^\[RLC-\d+\]\s+Rebase Custom Changes to (\S+)$")
# The custom changes of a rolling-release branch are the commits above
# its RHEL import tag, whose name is the branch's version-release with
# the rlc-N/ prefix replaced by resf_kernel-
IMPORT_TAG = re.compile(r"^rlc-\d+/(.+)$")
# When the import tag is unknown, match against a window of this many
# commits beyond the PR size instead of the exact custom-changes range
PREV_EXTRA_DEPTH = 100
# A counterpart that only added a .failed marker recorded a cherry-pick
# that failed because the fix had already arrived in the RHEL source drop
MARKER_PATH = re.compile(r"^ciq/ciq_backports/.*\.failed$")


class CompareError(Exception):
    pass


def run(argv, timeout):
    """Run a command and turn its failure into a CompareError with its stderr"""
    try:
        return subprocess.run(argv, capture_output=True, text=True, errors="replace",
                              check=True, timeout=timeout).stdout
    except subprocess.CalledProcessError as error:
        raise CompareError(f"{argv[0]} failed (exit {error.returncode}):\n"
                           f"{error.stderr.strip()}") from None
    except subprocess.TimeoutExpired:
        raise CompareError(f"{argv[0]} exceeded its {timeout} second limit") from None


def gh_api(path, *args):
    return run(["gh", "api", path, *args], 60)


def upstream_reference(message):
    """Return the upstream commit named by a backport's message, or "" """
    # A backport can name its upstream commit and also carry cherry-pick
    # trailers from intermediate branches. Those trailers only count when
    # the message has no explicit upstream reference.
    lines = [line.rstrip("\r") for line in message.split("\n")]
    references = {match[1].lower() for line in lines for pattern in UPSTREAM_LINES
                  if (match := pattern.fullmatch(line))}
    if not references:
        references = {match[1].lower() for line in lines
                      if (match := CHERRY_PICK_LINE.fullmatch(line))}

    # Abbreviated and full forms of the same commit are one reference
    reference = max(references, key=len, default="")
    if any(not reference.startswith(other) for other in references):
        raise CompareError("The commit message names more than one upstream commit")
    return reference


def previous_branch(title, body):
    """Return the previous branch named by a rebase PR, or "" """
    body = "\n".join(_description_lines(body or ""))
    patterns = [REBASE_MARKER]
    if REBASE_TITLE.match(title or ""):
        patterns.append(REBASE_LEGACY)
    for pattern in patterns:
        for match in pattern.finditer(body):
            branch = match[1]
            if pattern is REBASE_MARKER and branch_placeholder(branch):
                print(f"Previous-branch warning: the marker names the placeholder "
                      f"{branch!r}; ignoring it")
                continue
            try:
                run(["git", "check-ref-format", "--branch", branch], 60)
            except CompareError:
                print(f"Previous-branch warning: {branch!r} is not a valid "
                      "branch name; ignoring it")
                continue
            return branch
    return ""


def _description_lines(body):
    """Yield description lines outside Markdown examples."""
    fence = ""
    for line in body.splitlines():
        match = REBASE_FENCE.fullmatch(line)
        if fence:
            # A shorter fence or a different delimiter is part of the example
            if match and match[1].startswith(fence) and not match[2].strip():
                fence = ""
        elif match and (match[1][0] == "~" or "`" not in match[2]):
            fence = match[1]
        elif not line.expandtabs(4).startswith("    ") and not line.lstrip().startswith(">"):
            yield line


def branch_placeholder(value):
    """Whether a marker value is a template placeholder rather than a name"""
    # Names carry at least one letter or digit; placeholders like ... do
    # not, and the common template words are listed outright
    return (not re.search(r"[0-9A-Za-z]", value)
            or value in MARKER_PLACEHOLDERS)


def fetch_previous_branch(repo, url, branch, commits):
    """Fetch a rebase PR's previous branch and return its tip, the commit
    of its RHEL import tag ("" when unknown) and whether the fetch had to
    fall back to a bounded window of recent commits"""
    tag = IMPORT_TAG.match(branch)
    boundary = ""
    if tag and _remote_ref_exists(url, f"refs/tags/resf_kernel-{tag[1]}"):
        try:
            # The tag names the import commit that bounds the branch's
            # custom changes; fetching it shallowly resolves the boundary
            # without pulling the vendor history below it
            _fetch_tag(repo, url, tag[1], 1)
            boundary = _tag_commit(repo, tag[1])
            # A branch whose tip is its own import commit carries no
            # custom changes: there is nothing above the tag to compare,
            # and a window fetch would index the vendor history below it
            if _branch_tip(url, branch) == boundary:
                run(["git", "-C", repo, "update-ref", "refs/prevbranch",
                     boundary], 60)
                return boundary, boundary, False
            # History above the import tag is exactly the branch's custom
            # changes. The exclusion takes the tag by name: the fetch
            # negotiation rejects a tag object ID here
            run(["git", "-C", repo, "fetch", "--no-tags",
                 f"--shallow-exclude=resf_kernel-{tag[1]}", url,
                 f"refs/heads/{branch}:refs/prevbranch"], FETCH_SECONDS)
            # Deepen the branch side rather than the tag: the import
            # commit is the first parent of the oldest custom change, and
            # reconnecting the shallow graft from the branch keeps
            # diff-tree able to read what that first custom commit added
            run(["git", "-C", repo, "fetch", "--no-tags", "--deepen=1", url,
                 f"refs/heads/{branch}:refs/prevbranch"], FETCH_SECONDS)
            # The shallow negotiation does not reject an import tag the
            # branch's history does not carry: it would fetch history the
            # tag does not bound, and the range below would count vendor
            # commits as custom changes. Verify the boundary is an
            # ancestor of the fetched branch; a tag that is not falls
            # back to the window, whose listing is bounded by depth
            if not _is_ancestor(repo, boundary, "refs/prevbranch"):
                raise CompareError(
                    f"the import tag resf_kernel-{tag[1]} does not bound "
                    f"the previous branch {branch}")
            return _previous_tip(repo), boundary, False
        except CompareError:
            pass  # the tag does not bound the branch; fall back to the window
    # The window reaches one generation beyond the commits the subject
    # listing indexes, so the oldest windowed commit's first parent, which
    # tree mode reads, is present
    run(["git", "-C", repo, "fetch", "--no-tags",
         f"--depth={commits + PREV_EXTRA_DEPTH + 1}", url,
         f"refs/heads/{branch}:refs/prevbranch"], FETCH_SECONDS)
    # The window's subject listing is bounded by depth, not by a commit:
    # a boundary resolved from the tag path the fetch fell back from
    # does not bound this window — the import can lie outside it, and
    # the range it bounds would index the window's shallow deepest
    # commit, whose parent is unavailable. The caller must use the
    # capped listing, so the boundary reports none
    return _previous_tip(repo), "", True


def _fetch_tag(repo, url, tag, depth):
    run(["git", "-C", repo, "fetch", "--no-tags", f"--depth={depth}", url,
         f"refs/tags/resf_kernel-{tag}:refs/tags/resf_kernel-{tag}"],
        FETCH_SECONDS)


def _tag_commit(repo, tag):
    return run(["git", "-C", repo, "rev-parse",
                f"refs/tags/resf_kernel-{tag}^{{commit}}"], 60).strip()


def _branch_tip(url, branch):
    """A branch's tip on the remote, or "" when it does not exist"""
    listing = run(["git", "ls-remote", url, f"refs/heads/{branch}"], 60)
    tips = dict(reversed(line.split("\t")) for line in listing.splitlines())
    return tips.get(f"refs/heads/{branch}", "")


def _is_ancestor(repo, ancestor, descendant):
    """Whether one commit is an ancestor of another in the comparison
    repository"""
    try:
        run(["git", "-C", repo, "merge-base", "--is-ancestor", ancestor,
             descendant], 60)
        return True
    except CompareError:
        return False


def _remote_ref_exists(url, ref):
    """Whether a ref exists on the remote"""
    try:
        return bool(run(["git", "ls-remote", url, ref], 60).split())
    except CompareError:
        return False


def _previous_tip(repo):
    return run(["git", "-C", repo, "rev-parse", "refs/prevbranch"], 60).strip()


def marker_commit(repo, sha):
    """Whether a previous-branch commit only added .failed rebuild markers"""
    # A counterpart counts as marker-only when every changed path is a
    # marker addition: a commit that also changed code, removed a stale
    # marker or renamed one is a real change
    listing = run(["git", "-C", repo, "diff-tree", "--no-commit-id",
                   "--name-status", "-r", sha], 60)
    changes = [line.split("\t") for line in listing.splitlines()]
    return bool(changes) and all(len(change) == 2 and change[0] == "A"
                                 and MARKER_PATH.match(change[1])
                                 for change in changes)


def fetch(repo, url, commits, depth):
    """Fetch commits with just enough history for diffofdiffs to diff each one"""
    run(["git", "-C", repo, "fetch", "--no-tags", f"--depth={depth}", url,
         *(f"{sha}:refs/comparisons/{sha}" for sha in sorted(set(commits)))],
        FETCH_SECONDS)


def fail(result, error):
    result["status"] = "failed"
    result["error"] = str(error)[:4000]


def claim_counterparts(repo, binary, results, prev_index):
    """Claim each PR commit's previous-branch counterpart, or record why
    none could be identified. Returns ({backport: counterpart},
    {backport: reason})"""
    all_prev = [sha for shas in prev_index.values() for sha in shas]
    if not all_prev:
        return {}, {}

    @cache
    def old_reference(sha):
        return _prev_reference(repo, sha)

    # Git lists the old commits newest first. Walk the new commits in the
    # same order so a reapply takes the newer of two identical old patches.
    direct, referenced, by_subject = {}, {}, {}
    for result in reversed(results):
        backport = result["backport"]
        trailers = tuple(_cherry_pick_trailers(repo, backport))
        if trailers:
            named = [sha for sha in all_prev if sha.startswith(trailers)]
            if len(named) == 1:
                direct[backport] = named
                continue

        candidates = prev_index.get(result["subject"], [])
        reference = result.get("reference")
        same = [sha for sha in candidates if reference and
                _reference_matches(old_reference(sha), reference, result.get("upstream"))]
        if same:
            referenced[backport] = same
        elif candidates:
            by_subject[backport] = candidates

    claims, pending = {}, {}
    available = set(all_prev)
    for group in (direct, referenced, by_subject):
        # Two ports of the same upstream commit can carry different patches.
        # Even a single old commit needs a patch comparison when several PR
        # commits could claim it. Only an uncontested one-to-one pair can
        # dispense with the probe.
        owners = Counter(sha for candidates in group.values() for sha in candidates)
        for backport, candidates in group.items():
            remaining = [sha for sha in candidates if sha in available]
            if not remaining:
                continue
            if len(candidates) == 1 and owners[remaining[0]] == 1:
                counterpart = remaining[0]
            else:
                counterpart = _first_reproduced(repo, binary, backport, remaining)
            if counterpart:
                claims[backport] = counterpart
                available.remove(counterpart)

        for backport, candidates in group.items():
            if backport not in claims:
                pending[backport] = candidates
                # Two claims on a specific old commit block a weaker guess.
                # A shared source with several possible old commits names
                # none specifically; a later exact patch can still claim one.
                if len(candidates) == 1:
                    available.discard(candidates[0])

    paired = set(claims.values())
    unresolved = {}
    for backport, candidates in pending.items():
        unpaired = [sha for sha in candidates if sha not in paired]
        if unpaired or backport in direct:
            names = ", ".join(sha[:12] for sha in unpaired or candidates)
            unresolved[backport] = (
                "Could not identify a unique previous-branch counterpart "
                f"for this backport (candidates: {names}).")
    return claims, unresolved


def _first_reproduced(repo, binary, backport, candidates):
    """Return the newest candidate whose patch the backport reproduces."""
    report = Path(repo).with_name("report.html")
    for sha in candidates:
        report.unlink(missing_ok=True)
        try:
            run([binary, "--html", f"--git-tree={repo}", "-o", str(report),
                 backport, sha], COMPARE_SECONDS)
        except CompareError:
            continue  # a probe failure leaves the other candidates to decide
        if not report.exists() or not report.stat().st_size:
            return sha
    return None


def _revert_targets(repo, results, prev_shas):
    """The previous-branch commits the PR's reverts name as what they
    undid, by the target line a git revert writes"""
    prev_shas = list(prev_shas)
    targets = set()
    for result in results:
        try:
            message = run(["git", "-C", repo, "log", "-1", "--format=%B",
                           result["backport"]], 60)
        except CompareError:
            continue
        for line in message.split("\n"):
            match = REVERT_LINE.fullmatch(line.rstrip("\r"))
            if match:
                named = match[1].lower()
                candidates = [sha for sha in prev_shas if sha.startswith(named)]
                if len(candidates) == 1:
                    targets.add(candidates[0])
    return targets


def _cherry_pick_trailers(repo, sha):
    """The SHAs a commit's cherry-pick trailers name"""
    try:
        message = run(["git", "-C", repo, "log", "-1", "--format=%B", sha], 60)
    except CompareError:
        return []
    return [match[1].lower() for line in message.split("\n")
            if (match := CHERRY_PICK_LINE.fullmatch(line.rstrip("\r")))]


def _prev_reference(repo, sha):
    """The upstream commit a previous-branch commit names, or "" """
    try:
        return upstream_reference(
            run(["git", "-C", repo, "log", "-1", "--format=%B", sha], 60))
    except CompareError:
        return ""


def _reference_matches(candidate, reference, upstream):
    """Whether a previous-branch commit's upstream reference names the
    same commit as the backport's"""
    # An unreferenced candidate matches nothing: the empty reference is
    # a prefix of every SHA
    if not candidate:
        return False
    if upstream:
        # The backport's reference resolved to the full SHA: both
        # references abbreviate it, at possibly different lengths
        return upstream.startswith(candidate)
    # The upstream commit could not be resolved: compare the references
    # exactly as the backport named them
    return candidate == reference


def compare(repository, pr_number, pr_commits, head_url, head_sha, repo, binary, reports,
            title="", body="", base_ref=""):
    """Compare every backport, and for a rebase PR each previous-branch
    counterpart; return the upstream results, the rebase summary (None
    for a PR that names no previous branch) and the previous-branch
    report entries"""
    commits = gh_api(f"repos/{repository}/pulls/{pr_number}/commits",
                     "--paginate", "--jq", ".[].sha").split()
    if len(commits) != pr_commits:
        raise CompareError(f"The PR has {pr_commits} commits, but GitHub lists "
                          f"{len(commits)} of them (the limit is {MAX_COMMITS})")
    run(["git", "init", "-q", "--bare", repo], 60)
    fetch(repo, head_url, [head_sha], len(commits) + 1)

    # A rebase PR names the previous branch its changes were cherry-picked
    # from. Fetching that branch gives its custom changes, which each PR
    # commit's subject is matched against below.
    rebase = None
    prev_index = {}
    previous = previous_branch(title, body)
    if previous:
        rebase = {"previous_branch": previous}
        # The title and the base should name the same new branch
        titled = REBASE_TITLE_BRANCH.match(title or "")
        if titled and base_ref and titled[1] != base_ref:
            print(f"Previous-branch warning: the PR title names {titled[1]} "
                  f"but the PR base is {base_ref}")
        try:
            rebase["previous_sha"], boundary, rebase["partial"] = \
                fetch_previous_branch(repo, f"https://github.com/{repository}.git",
                                      previous, pr_commits)
            if boundary:
                # Exactly the branch's custom changes, bounded by the import
                listing = run(["git", "-C", repo, "log", "--format=%H|%s",
                               f"{boundary}..refs/prevbranch"], 60)
            else:
                # The fallback window: the fetch reaches one generation
                # beyond it, so the listing keeps to the window and the
                # shallow boundary commit stays out of the index while
                # every windowed commit keeps a readable first parent
                listing = run(["git", "-C", repo, "log", "--format=%H|%s",
                               "-n", str(pr_commits + PREV_EXTRA_DEPTH),
                               "refs/prevbranch"], 60)
            for line in listing.splitlines():
                sha, _, subject = line.partition("|")
                # The listing is newest first; every commit with a
                # duplicated subject stays a candidate below
                prev_index.setdefault(subject, []).append(sha)
        except CompareError as error:
            rebase["error"] = str(error)[:4000]

    results = []
    for sha in commits:
        result = {"backport": sha, "subject": "", "status": "no_reference"}
        results.append(result)
        try:
            # %s folds a wrapped subject into one line the way the
            # previous-branch index keys do; %B keeps the raw message for
            # the upstream-reference lookup, and the NUL separates them
            subject, _, message = run(
                ["git", "-C", repo, "log", "-1", "--format=%s%x00%B", sha],
                60).partition("\0")
            # The full subject matches the previous-branch index below;
            # the comment workflow truncates it for display
            result["subject"] = subject
            reference = upstream_reference(message)
            if not reference:
                continue
            result["reference"] = reference

            # Resolve abbreviated references and confirm the commit exists
            # before fetching, since one missing commit fails the whole fetch
            try:
                commit = json.loads(gh_api(f"repos/{repository}/commits/{reference}"))
            except CompareError as error:
                raise CompareError(f"Cannot find upstream commit {reference} in "
                                   f"{repository}: {error}") from None
            result["upstream"] = commit["sha"]
            result["status"] = "pending"
        except CompareError as error:
            fail(result, error)

    # Backports commonly share upstream commits and source trees, so one
    # fetch of every upstream commit avoids repeated negotiation and downloads
    pending = [result for result in results if result["status"] == "pending"]
    try:
        fetch(repo, f"https://github.com/{repository}.git",
              [result["upstream"] for result in pending], 2)
    except CompareError as error:
        for result in pending:
            fail(result, error)
        pending = []

    upstream_reports = {}
    for result in pending:
        report = Path(repo).with_name("report.html")
        report.unlink(missing_ok=True)
        try:
            run([binary, "--html", "--backport-labels", f"--git-tree={repo}",
                 "-o", str(report), result["backport"], result["upstream"]],
                COMPARE_SECONDS)
        except CompareError as error:
            fail(result, error)
            continue

        # diffofdiffs writes nothing when the backport matches its upstream
        size = report.stat().st_size if report.exists() else 0
        result["status"] = "differs" if size else "matches"
        if size:
            entry = {"backport": result["backport"], "subject": result["subject"],
                     "side": "Upstream", "counterpart": result["upstream"],
                     "html": report.read_text(encoding="utf-8")}
            reports.append(entry)
            upstream_reports[result["backport"]] = entry

    prev_reports = []
    if rebase is not None and "error" not in rebase:
        claims, unresolved = claim_counterparts(repo, binary, results,
                                                prev_index)
        carried = set(claims.values())
        entries = []
        fallback = []
        for result in results:
            counterpart = claims.get(result["backport"])
            if counterpart is None:
                reason = unresolved.get(result["backport"])
                if reason:
                    # Saying nothing would overstate the result: the pair
                    # could not even be identified, let alone compared
                    entries.append({"backport": result["backport"],
                                    "subject": result["subject"],
                                    "status": "failed", "error": reason})
                else:
                    fallback.append({"backport": result["backport"],
                                     "subject": result["subject"]})
                continue
            entry = {"backport": result["backport"], "subject": result["subject"]}
            entries.append(entry)
            entry["counterpart"] = counterpart
            report = Path(repo).with_name("report.html")
            report.unlink(missing_ok=True)
            try:
                # A probe failure is this pair's failure, not a reason to
                # discard the completed results of the whole comparison
                entry["marker"] = marker_commit(repo, counterpart)
                # No backport labels here: the second operand is the
                # previous branch's commit, and the binary's plain
                # Commit 1 / Commit 2 captions do not call it upstream
                run([binary, "--html", f"--git-tree={repo}",
                     "-o", str(report), result["backport"], counterpart],
                    COMPARE_SECONDS)
            except CompareError as error:
                entry["status"] = "failed"
                entry["error"] = str(error)[:4000]
                continue
            size = report.stat().st_size if report.exists() else 0
            entry["status"] = "differs" if size else "matches"
            if size:
                # The report keeps the binary's default operand captions:
                # editing the finished HTML could rewrite source text that
                # happens to begin with a label, and its previous-branch
                # reports are generated without the backport labels, so
                # the operands read as plain commits rather than one of
                # them being called upstream. The side beside the picker
                # entry keeps the two comparison kinds apart
                prev_reports.append({"backport": result["backport"],
                                      "subject": result["subject"],
                                      "side": "Previous branch", "counterpart": counterpart,
                                      "html": report.read_text(encoding="utf-8")})
        rebase["matches"] = entries
        rebase["fallback"] = fallback
        # Fallback backports that differ from upstream belong in the
        # previous-branch report too, so one artifact serves both tables;
        # their comparisons are against upstream and keep that label
        for entry in fallback:
            report = upstream_reports.get(entry["backport"])
            if report:
                prev_reports.append(report)

        skipped = []
        # The window can include vendor history. Only an exact range tells us
        # which unpaired commits belong to the previous branch's custom stack.
        if not rebase["partial"] and prev_index:
            revert_targets = _revert_targets(
                repo, results, (sha for shas in prev_index.values() for sha in shas))
            for subject, shas in prev_index.items():
                for sha in shas:
                    if sha in carried:
                        continue
                    kind = ("revert-carried" if sha in revert_targets
                            else "no-match")
                    skipped.append({"sha": sha, "subject": subject, "kind": kind})
        rebase["skipped"] = skipped
    return results, rebase, prev_reports


def write_page(reports, path):
    """Embed the reports in the selector page beside this script"""
    template = Path(__file__).with_name("diffofdiffs-report.html")

    # Escaping "<" keeps a report from closing the script element carrying it
    payload = json.dumps(reports, ensure_ascii=True).replace("<", "\\u003c")
    path.write_text(template.read_text(encoding="utf-8").replace("@@REPORTS@@", payload),
                    encoding="utf-8")


def main():
    repository = os.environ["GITHUB_REPOSITORY"]
    head_sha, base_sha = os.environ["HEAD_SHA"], os.environ["BASE_SHA"]
    head_url = os.environ["HEAD_CLONE_URL"]
    if not all(re.fullmatch(r"[0-9a-f]{40}", sha) for sha in (head_sha, base_sha)):
        sys.exit("The pull request commit IDs are malformed")
    if not head_url.startswith("https://github.com/"):
        sys.exit("The pull request repository must be on github.com")
    os.environ["GIT_TERMINAL_PROMPT"] = "0"

    output = Path(os.environ["OUTPUT_DIR"])
    output.mkdir(parents=True, exist_ok=True)
    attempt = int(os.environ["GITHUB_RUN_ATTEMPT"])
    summary = {"head_sha": head_sha, "base_sha": base_sha, "run_attempt": attempt,
               "results": []}
    reports = []
    prev_reports = []
    try:
        summary["results"], rebase, prev_reports = compare(
            repository, int(os.environ["PR_NUMBER"]), int(os.environ["PR_COMMITS"]),
            head_url, head_sha, str(output / "repo.git"), os.environ["DIFFOFDIFFS"],
            reports, title=os.environ.get("PR_TITLE", ""),
            body=os.environ.get("PR_BODY", ""),
            base_ref=os.environ.get("PR_BASE_REF", ""))
        if not summary["results"]:
            raise CompareError("No comparison results were produced for this pull request")
        if rebase is not None:
            summary["rebase"] = rebase
    except CompareError as error:
        summary["error"] = str(error)[:4000]
    if reports:
        write_page(reports, output / f"diffofdiffs-report-{attempt}.html")
    if prev_reports:
        write_page(prev_reports,
                   output / f"diffofdiffs-report-prevbranch-{attempt}.html")
    (output / "comparisons.json").write_text(json.dumps(summary, indent=1), encoding="utf-8")

    failed = "error" in summary
    for result in summary["results"]:
        print(f"{result['status']:>12}  {result['backport'][:12]}  {result['subject']}")
        if "error" in result:
            failed = True
            print("              " + result["error"].replace("\n", "\n              "))
    rebase = summary.get("rebase")
    if rebase is not None:
        if "error" in rebase:
            # A previous-branch comparison that could not run at all is
            # at least as much a failure as one that failed per commit
            failed = True
            print(f"previous-branch comparison error: {rebase['error']}")
        else:
            for entry in rebase["matches"]:
                print(f"{entry['status']:>12}  {entry['backport'][:12]}  "
                      f"(previous branch)  {entry['subject']}")
                if "error" in entry:
                    failed = True
                    print("              " + entry["error"].replace("\n", "\n              "))
            # The skipped list is only fully visible here: the comment
            # workflow truncates it and points the rest here
            for entry in rebase["skipped"]:
                print(f"{entry['kind']:>12}  {entry['sha'][:12]}  "
                      f"(previous branch)  {entry['subject']}")
    if "error" in summary:
        print(f"Comparison incomplete: {summary['error']}", file=sys.stderr)
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
