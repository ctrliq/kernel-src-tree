# PR #1818: previous-branch comparison review

[Reviewed PR revision: `0c113687b9b8`](https://github.com/ctrliq/kernel-src-tree/commit/0c113687b9b84e4da2eac1ac935f6dbad368c75e) · [Amended code and tests: `33e3cb16862c`](https://github.com/ctrliq/kernel-src-tree/commit/33e3cb16862ccd1c124e290af515b07409c23994)

The amended series fixes cases where [PR #1818](https://github.com/ctrliq/kernel-src-tree/pull/1818) compared a backport with the wrong old commit or reported a clean result without a valid comparison. It is a revision of Jonathan Maple’s six commits, with authorship and credits preserved. Use `33e3cb16862c` for code and tests alone; the next commit adds only this report.

## Two open review threads, reproduced and fixed

At the December 3 review snapshot, 17 of 19 threads were resolved. Both remaining findings reproduced on `0c113687b9b8`:

| Finding | Before | After |
| --- | --- | --- |
| [Branch marker inside a Markdown example](https://github.com/ctrliq/kernel-src-tree/pull/1818#discussion_r4791586408) | Three backticks inside a four-backtick fence exposed the example’s marker. It selected the wrong branch even when a real marker followed. | Only a bare fence of the same character and at least the opening length closes the example. Parsing also skips quoted or indented examples and invalid Git names such as `a/x.lock/b` before trying the next marker or the legacy rebase description. |
| [Redundant patch comparisons](https://github.com/ctrliq/kernel-src-tree/pull/1818#discussion_r4791586474) | Six identical same-subject reapplies without usable trailers took 21 probes to choose partners, before the final comparisons. | Stopping at the first exact patch in newest-first order took **6 probes**, with the same six pairs in the same order. |

## Other changes in the amended series

- **Same upstream SHA, different patches.** Old ports A and B had the same subject and upstream SHA. Carrying only A used to pair it with the newer B and report a difference. Now A pairs with A and B stays unpaired. An explicit old SHA still takes priority, and an uncontested pair can still be compared after edits. Two edits competing for one old commit stay unresolved rather than guessing by title. An ambiguous shared reference does not block an exact copy; an ambiguous revert ID no longer marks multiple old commits as reverted.
- **What the reviewer sees.** The comment counts assigned pairs, not unsuccessful attempts. With zero pairs it still calls out an upstream difference; with no upstream reference it says the commit was not compared. It names the tip fetched **at comparison time**, or the requested branch if the fetch failed. The HTML picker and frame title show both commit IDs and label the other side “Previous branch” or “Upstream,” without changing the embedded patch report.
- **When upstream can stay green.** Malformed previous-branch results could hide an unexplained job failure. After checking the artifact’s PR head and run attempt, the publisher now validates those results and their coverage of the PR before using them to explain a failure. A genuine previous-branch fetch or pair failure still leaves successful upstream results intact. A pair error cannot explain a cancellation or timeout. Ordinary PRs still get only the upstream comment.

## What already worked on Maple’s revision

Maple’s December 3 update fixed the [three-way same-subject case](https://github.com/ctrliq/kernel-src-tree/pull/1818#discussion_r4786394463): when two patches are carried and a third is new, the carried patches claim their exact partners before the new one can take either. The [#1819 AES backports](https://github.com/ctrliq/kernel-src-tree/pull/1819#issuecomment-6998965209) also paired correctly. Carrying only CFB left GCM listed as unpaired; an edited GCM was not mistaken for CFB.

A tip equal to its import tag already meant there were no custom commits. If the import boundary could not be verified, the comparison searched a bounded window without listing vendor history as dropped work. No workflow or action pin changed, and no annotations were added for [`.failed` files inherited from the import](https://github.com/ctrliq/kernel-src-tree/pull/1818#issuecomment-7292190821). [Saving the old SHA when a rebase starts](https://github.com/ctrliq/kernel-src-tree/pull/1818#issuecomment-7293000186) remains a separate change to the rolling-release generator, not the comparison CI.

## Verification and limits

- All **21** [committed unit tests](.github/scripts/tests/test_diffofdiffs_rebase.py) passed. A separate offline runner tested both revisions using real Git repositories, shallow fetches, and `diffofdiffs` built from the workflow’s 1.1.0 pin. All **44** scenarios met expectations on the amended code: **15** changed behavior or wording and **29** were unchanged. GitHub API calls, artifact downloads, and comment posting were mocked. Local libgit2 was 1.9.7; the workflow pins 1.9.1.
- The HTML picker test exercised navigation and frame titles, checked all three content security policy script hashes, and verified that the embedded reports matched the binary’s output byte for byte.
- The amended renderer preserved the linked rows and totals in [Maple’s offline examples](https://github.com/ctrliq/kernel-src-tree/pull/1818#issuecomment-7392824807): **#1819** had 5 of 92 differ from the previous branch and 87 identical; **#1842** had 82 paired matches and 1 unpaired commit differing from upstream. Unlisted identical rows used placeholders. The separate AES checks used archived #1819 file contents. Neither PR was rerun end to end; these are not live Actions results.

With both revisions available locally, inspect the amendments and run the tests from the amended checkout:

```sh
git diff 0c113687b9b8 33e3cb16862c
git range-diff 99bd4635356b 0c113687b9b8 33e3cb16862c
python3 -B -m unittest discover -s .github/scripts/tests -p test_diffofdiffs_rebase.py
```
