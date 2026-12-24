# Release checklist

Features and fixes are committed locally as they are finished. Firmware is
published on GitHub at each major version (4.0.0, 5.0.0, ...). Documentation
fixes can be pushed at any time.

The release notes and publish script are in `firmware/release/github/`. That
folder is ignored by git and exists only on the maintainer's PC.

## 1. Prepare the version

- [ ] Set `FW_VERSION` and `FW_CHANNEL` in `firmware/CMakeLists.txt`.
- [ ] Add the version to `firmware/CHANGELOG.md`, including what was tested on the board.
- [ ] Update `README.md`, `firmware/README.md` and the file names in `firmware/BUILDING.md`.
- [ ] If screens changed, run `firmware/tools/ui_sim/run.sh` and update the
      pictures in `Documentation/Firmware/Renders/`.
- [ ] Build it, run `firmware/tools/host_test/run.sh` and test it on the board.
- [ ] Put the `.bin`, `.hex` and `_bundle.bin` in `firmware/release/`.

## 2. Prepare the release notes and publish script

- [ ] Write `firmware/release/github/vX.0.0.md` with these sections:
      Added, Changed, Fixed, Removed, Known issues, Test status, Install.
      Leave out empty ones.
- [ ] Add a line for the version to `$list` in
      `firmware/release/github/publish_releases.ps1`: tag, title and files.
- [ ] Commit the changes, then create the tag:

```
git add -A
git commit -m "Firmware X.0.0: short summary"
git tag -a vX.0.0 -m "Firmware X.0.0: short summary"
```

Use a suffix such as `vX.0.0-beta` for a beta.

## 3. Publish

Run these in PowerShell from the project folder:

```
git pull --ff-only
git push origin main --follow-tags
powershell -ExecutionPolicy Bypass -File firmware\release\github\publish_releases.ps1
```

If GitHub asks for a sign-in, run `gh auth login` first. The script creates
missing releases and updates the notes of existing ones from the `.md` files.
Edits made to release notes on the website are overwritten.

Do not use `git push --all` or `git push --mirror`. They would also upload the
local `archive/all-versions` branch.

## 4. Check

- [ ] The new release is on the Releases page with all of its files.
- [ ] The README on the front page looks right.
- [ ] The firmware build on the Actions page passed.
