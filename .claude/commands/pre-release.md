---
description: Generate Change History and publish a PUBLIC GitHub pre-release via draft-release.sh --prerelease
argument-hint: [new-version e.g. 1.2.27]
---

Create a **public** GitHub pre-release with auto-generated Change History
notes. Unlike /draft-release, the result is immediately visible to users
(marked "Pre-release"): the git tag and the "Source code (zip/tar.gz)"
archives are created right away, and an unpushed HEAD (e.g. the version-bump
commit) is pushed by the script.

**Firmware set:** a pre-release ships only the universal images plus the
displays they do not cover — `build_all.sh UNI_TFT_TV`:
`UVp2-speccy-VGA-HDMI-*` and `UVp2w-speccy-VGA-HDMI-*` (4 MB and 16 MB each) and
the MURM/MURM2 TFT (`-ILI9341-`, `-ST7789-`) and `-TV-SOFT-` images (4 MB and
16 MB). UVp2 covers the Olimex RP2350pc too. No per-board VGA/HDMI, HSTX,
PIOUSB or PC2p2 images; /draft-release still builds the full per-board set.
The same target builds the PC (SDL2) emulator for Linux and Windows and ships it
as `pico-speccy-host-linux-x86_64-<ver>.tar.gz` and
`pico-speccy-host-win-x86_64-<ver>.zip` (`build_all.sh` HOST + HOST_WIN; the
Windows one is cross-built with mingw-w64, see `host/README.md`).

Last PUBLISHED release tag (changelog baseline): !`B=$(gh release list -R drewpo28/pico-speccy --json tagName,isDraft,isPrerelease --jq 'map(select(.isDraft==false and .isPrerelease==false)) | .[0].tagName' 2>/dev/null); [ -n "$B" ] || B=$(git tag --sort=-v:refname | grep '^v' | head -1); echo $B`
Newest tag (may be this version's own pre-release): !`git tag --sort=-v:refname | grep '^v' | head -1`
Current PORT_VERSION: !`grep -oP 'set \(PORT_VERSION "\K[0-9.]+' CMakeLists.txt`
Release for this version: !`VER=$(grep -oP 'set \(PORT_VERSION "\K[0-9.]+' CMakeLists.txt); gh release view "v$VER" -R drewpo28/pico-speccy --json name,isDraft,isPrerelease,targetCommitish,assets --template '{{.name}} draft={{.isDraft}} prerelease={{.isPrerelease}} target={{.targetCommitish}} assets={{len .assets}}' 2>&1 || true`
HEAD vs origin: !`git fetch origin --quiet; git rev-parse HEAD; git branch --show-current; git merge-base --is-ancestor HEAD origin/$(git branch --show-current) && echo "HEAD is pushed" || echo "HEAD is NOT pushed"`
Commits since the PUBLISHED baseline: !`B=$(gh release list -R drewpo28/pico-speccy --json tagName,isDraft,isPrerelease --jq 'map(select(.isDraft==false and .isPrerelease==false)) | .[0].tagName' 2>/dev/null); [ -n "$B" ] || B=$(git tag --sort=-v:refname | grep '^v' | head -1); git log --oneline $B..HEAD`

Steps:

0. **Check the "Release for this version" line above** — never assume state
   from an earlier run:
   - `release not found` → the script will create a fresh public pre-release;
   - existing with `draft=true` → the script updates its assets/notes and
     PROMOTES the draft to a public pre-release;
   - existing with `draft=false prerelease=true` → the script DELETES and
     RECREATES the pre-release (tag included) at HEAD, so the tag, the
     "Source code" archives and the release date all match the new build;
   - existing with `draft=false prerelease=false` → STOP: this version is
     already published as a full release; the user must bump PORT_VERSION
     (or pass a new version argument) first.

1. **Generate the Change History** for the commit range above — that range is
   `<last PUBLISHED release tag>..HEAD`, NOT `<newest tag>..HEAD`. A version
   that exists only as a pre-release has NOT been released: its notes must
   describe the whole version against the last full release, so re-releasing
   the same version always regenerates the COMPLETE list (the recreated page
   replaces the old one entirely — users never see the superseded notes).
   Follow the rules in `.claude/commands/getch.md` exactly (grouping, skip-list, entry
   format `- **Added/Fixed/Improved <Name>** — ...`). If there are no
   meaningful commits, stop and tell the user there is nothing to release.

2. **Write the notes** to `build-all/logs/release-notes-draft.md` — raw markdown
   WITHOUT the ```markdown code fence (the file goes verbatim into the GitHub
   release body). Start the file with this exact header, then the entries:

   ```
   ## Change History
   <br>

   ```

3. **Confirm before going public**: use AskUserQuestion with a summary
   (version, commit count, the firmware set — universal + TFT + SOFTTV + the PC builds for Linux and Windows, whether an existing draft will be promoted, and —
   if HEAD is NOT pushed — that the script will push the branch first) and
   options "Publish pre-release v<VERSION>" / "Cancel". Do NOT run the
   script without an explicit yes: unlike a draft, this is visible to users
   the moment it is created.

4. **Run the release script** (only after confirmation):
   - With a version argument: `./draft-release.sh $1 --prerelease --targets UNI_TFT_TV --notes build-all/logs/release-notes-draft.md`
     (this bumps PORT_VERSION, commits it, and the script pushes the branch
     so the tag can point at the bump commit).
   - Without: `./draft-release.sh --prerelease --targets UNI_TFT_TV --notes build-all/logs/release-notes-draft.md`.
   - Before confirming the result, check that the script's "Firmware files"
     list holds only `UVp2*`, `-ILI9341-`, `-ST7789-` and `-TV-SOFT-` images
     (16 files) plus the two `pico-speccy-host-*` archives (18 in all); anything
     else means the build ran the full set, and a missing archive means a PC
     build failed (`build-all/logs/HOST.log`, `HOST_WIN.log`).
   - The full build takes several minutes — use a 15-minute timeout or run in
     background and wait for completion.
   - If the working tree is dirty and a version bump was requested, the script
     refuses — report that to the user instead of committing anything yourself.

5. **Report the result**: show the generated Change History and the public
   pre-release URL, and remind that promoting it to a full release later is
   `gh release edit vX.Y.Z --prerelease=false --latest`.
