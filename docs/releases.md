# Making a release

Nothing is published until the maintainer merges a release pull request. The changelog and the release notes come from the commit messages, written by [git-cliff](https://git-cliff.org) ([how to write them](../CONTRIBUTING.md#commit-messages)).

1. On GitHub, run **Actions > Prepare release > Run workflow**. An empty version takes the next one: a `feat` or a breaking change raises the second number, everything else the third. From 1.0, a breaking change raises the first. The first release takes the version in the files.
2. It opens the pull request `chore: release VERSION` with the version in every file that has it and the new section of `CHANGELOG.md`. Press **Approve workflows to run**, so that its checks start, and read the text. Run the workflow again to take in later commits. That overwrites the branch, so correct a wording there last, just before you merge.
3. Merge it. `Release` builds the module for the distributions' kernels from the merged commit. The checks run again, too. Only when that and the packages pass does it ask for your approval: open the run and press **Review deployments** within 3 days, before the built packages are deleted. Then it makes the tag and the GitHub release with the packages, the source archive and `SHA256SUMS`. A change that was merged after the last run of **Prepare release** is in the release and stands in its notes under "Also in this release", but not in `CHANGELOG.md`. Its number does not change any more, so after a new feature run **Prepare release** again first.

If a build fails, nothing is published. Re-run the failed jobs (after 3 days all jobs, as the packages are deleted then), or merge a fix: each push to `main` tries again until the version has its tag. If GitHub refuses to make the release because a workflow changed, a new push to `main` helps, a re-run does not.

**The first release** also has the text under `## Unreleased` in `CHANGELOG.md`, written by hand for everything before `cliff.toml` was added. Do not add to it: later changes come from the commits. After the first release, `scripts/release.py check` refuses text by hand. Correct old notes on the GitHub release page.

`scripts/release.py changes` shows what the changelog would say about the commits so far. Without the workflow, `scripts/release.py prepare` on a new branch does the same as step 1 (it needs Node.js); open the pull request yourself with that title. This also works where the setting below is off, and the checks start on their own.

| To change | Where |
| --- | --- |
| Which files are published | `publish` in `scripts/release.toml`. If its package no longer builds, also remove its line in `.github/workflows/package.yml`: every job there has to pass |
| Files with the version, also those of the DKMS configuration and each package recipe | `[[version]]` in `scripts/release.toml`; `scripts/release.py check` fails when they differ |
| What the changelog shows, and how | `cliff.toml`, the same in all four repositories |

**Set up once:** repository Settings > Actions > General > Workflow permissions: turn on **Allow GitHub Actions to create and approve pull requests**. Under Settings > Environments, make `release` with yourself as required reviewer and only the branch `main`. Without it GitHub makes an environment that asks nobody. No access token or secret is needed for the release itself. After it, Fedora COPR and the openSUSE Build Service fetch the new version; [Package registries](https://github.com/ruxone-dev/ruxone-us/blob/main/packaging/README.md#package-registries) of ruxone-us says how that works and what to do when it fails.

Before the first release, also turn on Settings > General > Releases > **Enable release immutability**. GitHub then locks the tag and the files of each release and signs a record of them, which `gh release verify vVERSION` checks. Nothing can be added to such a release later. The packages themselves are not signed.

## Packages

A release has the source archive, the Arch package `ruxone-c-dkms`, one `ruxone-c-dkms` package for Debian and Ubuntu and one for Fedora, with its source package for COPR. `Package` on GitHub builds them with `packaging/ci-build.sh` for a release, when started by hand and for a pull request that changes packaging files, and stops when a file of Microsoft's firmware is in one. The packages hold the module's source; DKMS builds it on the user's machine. The `-git` recipe is not built here. Before you merge a change to packaging files, run `ruxone-tools/ci/run-local.py ruxone-c package` in the directory above: it does the same on your own machine.

To add a recipe: its build to `packaging/ci-build.sh` and to `.github/workflows/package.yml`, the name of its download to `publish` and its files with the version to `[[version]]` in `scripts/release.toml`.
