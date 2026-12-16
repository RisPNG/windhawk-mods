# Windhawk Mods

The official collection of Windhawk mods. The mods can be viewed on the [online mods catalog](https://windhawk.net/mods), and can be viewed and installed with [Windhawk](https://windhawk.net/).

## Testing local updates on Canary

This fork follows the source file in each author's development repository. A change can precede a version bump or a catalogue update. Use the latest commit that changed the file, retain the author's metadata and licence, and keep any compatibility fixes on the mod's contribution branch.

Run the following commands from Canary on x64 Windows with portable Windhawk, its compiler and an authenticated GitHub CLI. Set `$wh` to the Windhawk directory, `$stage` to a fresh private directory and `$id` to the installed mod ID without the `local@` prefix.

```powershell
mise exec -- python -B scripts/sync_mods.py scan --windhawk "$wh" --stage "$stage"
mise exec -- python -B scripts/test_sync.py
```

The scan saves each author's file under `$stage/author` and prints its commit URL. Compare it with the installed source and the copy in `mods/`. A `patched` result means the last change to the file cites that revision. Review the differences, including compiler options, process filters and settings. Apply the reviewed changes to `mods/<id>.wh.cpp` before building. The build uses that working copy.

```powershell
mise exec -- python -B scripts/sync_mods.py build $id --windhawk "$wh" --stage "$stage"
mise exec -- python -B scripts/install_mod.py trial $id --windhawk "$wh" --stage "$stage"
mise exec -- pwsh -NoProfile -File scripts/test_installed.ps1 -Windhawk "$wh" -Mods "local@$id" -WatchSeconds 120
```

Stop at the first unsuccessful command. A trial backs up the affected files under `AppData/ModTrials/<id>`, retains the existing settings and disables the remote copy. Installation and inspection of protected Windhawk workers may require Windows elevation. A change to the settings definition requires a migration review before a trial.

The checks use live process and library information, disposable windows, visible shell controls and isolated tests for actions that would affect the desktop. Omit `-Mods` to check every enabled mod. Exit code 1 indicates failure and 2 indicates an inconclusive result. Open the relevant menu during the observation period for checks that depend on it. Verify any changed behaviour outside the scope of these tests separately.

After verification, run `mise exec -- python -B scripts/install_mod.py accept $id --windhawk "$wh"` to keep the local copy. If verification fails or remains incomplete, run `mise exec -- python -B scripts/install_mod.py restore $id --windhawk "$wh"`. These commands also work after an interruption. If a file changed during the trial, reconcile the edits with the backup before retrying. Keep settings, trial files, symbols and binaries out of Git.

## Discussing Mods

You're welcome to participate in [GitHub Discussions](https://github.com/ramensoftware/windhawk-mods/discussions) or join [the Discord channel](https://discord.com/servers/windhawk-923944342991818753) for a live discussion.

## Creating a New Mod

Please refer to the corresponding wiki page: [Creating a New Mod](https://github.com/ramensoftware/windhawk/wiki/creating-a-new-mod).

## Submitting a New Mod

Submit a new mod by creating a pull request in this repository. The pull request must consist of a single file, `mods/<mod-id>.wh.cpp`, where `<mod-id>` is the mod id as specified in the mod file.

The mod's `github` metadata value must be specified, and must match the pull request author's GitHub profile.

If the mod's `twitter` metadata value is specified, the mod author must be the owner of the Twitter profile and must be able to verify it.

Mods which don't specify a license are submitted under [the MIT license](https://opensource.org/licenses/MIT). It's the author's responsibility to specify the appropriate license for third-party code.

## Submitting a Mod Update

Submit a mod update by creating a pull request in this repository. The pull request must consist of changes to a single file, `mods/<mod-id>.wh.cpp`, where `<mod-id>` is the mod id.

The mod's `version` metadata value must be changed to a newer version.

The mod's `github` metadata value must match the pull request author's GitHub profile. This means that you can only submit an update for a mod that you originally submitted. If you'd like to update a mod that you didn't submit, you can either submit the changes to the mod author, or submit a new mod instead.

The commit message should include information about the new version. The information will be shown in the mod's changelog.
