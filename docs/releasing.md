# Making a release

A **tag** is a permanent name for one commit. A **Release** is a page on GitHub attached to a tag, with
notes and downloads.

## Version numbers
Versions are `MAJOR.MINOR.PATCH`. Starting with 0 means "not stable yet".

- **PATCH** (0.1.0 → 0.1.1): bug fixes only
- **MINOR** (0.1.1 → 0.2.0): new features
- **MAJOR** (0.x → 1.0.0): first stable version; after that, changes that break existing setups

## Steps
1. Update the version in `src/version.h`. The plugin and the setup program both use it.
2. In `CHANGELOG.md`, rename *Unreleased* to the version and date, and add a new empty *Unreleased*.
3. Run `build.bat test`. Every check must pass.
4. Commit and push in GitHub Desktop.
5. On the repository's GitHub page, open **Releases** and choose **Draft a new release**.
6. Create a new tag such as `v0.1.0`, targeting `main`.
7. Paste the changelog entry as the notes, and attach `build\AutoCenterUpmixSetup.exe`.
   Add `build\AutoCenterUpmix.dll` too, for people who install by hand.
8. Tick **Set as a pre-release** while the version starts with 0, then publish.

Build from the same commit you tag, so the download matches the source.
