# Patched fork: signing, updates and upstream sync

This fork (`GXR-SX/iDroid`) contains the iCloud / App Store / FairPlay port on top of
`tiann/iDroid`. It keeps upstream's package name `dev.idroid.panel` and uses its own
long-lived signing key, so installing the first ported build requires removing the
officially signed app once. Every later fork build is signed with the same key and can
be installed over the previous fork build; Android keeps the app's data and the guest
firmware does not need to be downloaded again.

## Signing key

`scripts/build-apk.sh` expects `build/debug.keystore` with alias `debug`, store password
`android` and key password `android`; it generates that same debug identity only when
the file is missing. The `APK` workflow decodes `secrets.ANDROID_KEYSTORE` (base64 of
the PKCS#12 keystore) into that path before building. The private copy for this fork is
kept outside the repository in the operator's workspace and must be backed up. Losing
the keystore makes future APKs unable to update an installed build. Never commit the
keystore or its base64 form.

## In-app updates

`UpdateSite.REPO` points at `GXR-SX/iDroid`. The normal update check therefore reads
this fork's latest non-prerelease release, and its download button opens the APK asset
from that release. Android installs it over the existing app because all releases use
the same signing key.

Port releases use four numeric version components: `v<upstream-version>.<port-revision>`
(`v0.11.0.1`, `v0.11.0.2`, ...). `UpdateCheck.compare` already compares any number of
numeric components, so these compare newer than upstream's `0.11.0` and each revision
is newer than the previous one. Leave upstream's `beta` switch alone unless beta builds
are wanted; the stable release channel is the intended update path.

## Syncing upstream

`.github/workflows/sync-upstream.yml` runs daily and can be started by hand from the
Actions tab. It merges `upstream/main` into `main`; when that merges cleanly it creates
the next `v<upstream-version>.<port-revision>` tag and explicitly dispatches `apk.yml`
on that tag. The build is signed with the fork secret and the existing release job
publishes it. The in-app checker then offers that release to installed fork builds.

If upstream changes overlap the port, the merge is aborted and the workflow fails
without pushing a partial tree. Resolve the conflict locally with normal Git tools,
push the merge, then run the sync workflow again or create the next tag by hand.
Keep the updater repository identity, signing workflow and any changes to files also
modified by upstream in separate, reviewed commits to make those conflicts rare.

The first sync attempt after the initial `v0.11.0.1` release found conflicts in the
GPU series, kernel filesystem/Darwin/IPC/process files and fwprep launchd tests.
That merge was kept on a separate experimental branch and not published: the
workflow's fail-closed behaviour is intentional, and upstream is not considered
merged until those conflicts have been reviewed and tested on a build.

## Release history

- `v0.11.0.1` — first signed patched port; installed fresh over the upstream key.
- `v0.11.0.2` — documentation-only revision used to verify an in-place signed update
  and preservation of the downloaded guest firmware and data. The app code is the
  same as `v0.11.0.1`; only the version and release notes differ.
- `v0.11.0.3` — integrates the author's updated `dgscyg/iDroid` port branch, including
  the later App Store purchase/session, Anisette/iCloud identity, and graphics fixes,
  while keeping this fork's stable signing key and in-app update channel.
