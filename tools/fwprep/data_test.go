// SPDX-License-Identifier: GPL-3.0-or-later

package main

import (
	"os"
	"path/filepath"
	"reflect"
	"syscall"
	"testing"

	"github.com/blacktop/go-plist"
)

func TestStageSystemApps(t *testing.T) {
	root := t.TempDir()
	staged := filepath.Join(root, "private/var/staged_system_apps")
	if err := os.MkdirAll(filepath.Join(staged, "Calculator.app"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(staged, "Calculator.app/Info.plist"), []byte("calc"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.MkdirAll(filepath.Join(staged, "EmojiPoster.app"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(staged, ".DS_Store"), []byte("ignore"), 0o644); err != nil {
		t.Fatal(err)
	}
	// Pre-existing non-colliding app in /Applications must remain untouched; pre-existing
	// pruned poster proxy apps in /Applications must be moved aside into .pruned.
	if err := os.MkdirAll(filepath.Join(root, "Applications/Preferences.app"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.MkdirAll(filepath.Join(root, "Applications/PridePosterApp.app"), 0o755); err != nil {
		t.Fatal(err)
	}

	if err := stageSystemApps(root); err != nil {
		t.Fatalf("stageSystemApps: %v", err)
	}
	if b, err := os.ReadFile(filepath.Join(root, "Applications/Calculator.app/Info.plist")); err != nil || string(b) != "calc" {
		t.Fatalf("moved app missing or wrong: %q, %v", string(b), err)
	}
	if _, err := os.Stat(filepath.Join(staged, "Calculator.app")); !os.IsNotExist(err) {
		t.Fatalf("staged Calculator.app still exists: %v", err)
	}
	for _, poster := range []string{"EmojiPoster.app", "PridePosterApp.app"} {
		if _, err := os.Stat(filepath.Join(root, "Applications", poster)); !os.IsNotExist(err) {
			t.Fatalf("poster proxy %s should not be in /Applications", poster)
		}
		if _, err := os.Stat(filepath.Join(staged, ".pruned", poster)); err != nil {
			t.Fatalf("poster proxy %s missing from .pruned: %v", poster, err)
		}
	}
	if _, err := os.Stat(filepath.Join(staged, ".DS_Store")); err != nil {
		t.Fatalf("non-.app file should be left alone: %v", err)
	}
	if _, err := os.Stat(filepath.Join(root, "Applications/Preferences.app")); err != nil {
		t.Fatalf("existing /Applications app missing: %v", err)
	}

	// Second call must be a clean no-op.
	if err := stageSystemApps(root); err != nil {
		t.Fatalf("second stageSystemApps: %v", err)
	}

	// Re-staging over an existing /Applications/<App> replaces cleanly.
	if err := os.MkdirAll(filepath.Join(staged, "Calculator.app"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(staged, "Calculator.app/Info.plist"), []byte("calc2"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := stageSystemApps(root); err != nil {
		t.Fatalf("overwrite stageSystemApps: %v", err)
	}
	if b, err := os.ReadFile(filepath.Join(root, "Applications/Calculator.app/Info.plist")); err != nil || string(b) != "calc2" {
		t.Fatalf("overwritten app wrong: %q, %v", string(b), err)
	}
}

func TestMarkMigrated(t *testing.T) {
	root := t.TempDir()
	v := filepath.Join(root, "private/var")
	if err := os.MkdirAll(filepath.Join(v, "mobile/Library/Preferences"), 0o755); err != nil {
		t.Fatal(err)
	}
	sysDir := filepath.Join(root, "System/Library/CoreServices")
	if err := os.MkdirAll(sysDir, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := writePlist(filepath.Join(sysDir, "SystemVersion.plist"), map[string]any{
		"ProductBuildVersion": "24B156",
		"ProductVersion":      "27.2.1",
	}); err != nil {
		t.Fatal(err)
	}

	if err := markMigrated(root, v); err != nil {
		t.Fatalf("markMigrated: %v", err)
	}
	migPath := filepath.Join(v, "mobile/Library/Preferences/com.apple.migration.plist")
	b, err := os.ReadFile(migPath)
	if err != nil {
		t.Fatalf("read migration plist: %v", err)
	}
	var got map[string]any
	if _, err := plist.Unmarshal(b, &got); err != nil {
		t.Fatalf("unmarshal migration plist: %v", err)
	}
	if got["LastSystemVersion"] != "24B156" {
		t.Fatalf("LastSystemVersion = %v, want 24B156", got["LastSystemVersion"])
	}
	res, ok := got["DMLastMigrationResults"].(map[string]any)
	if !ok || res["buildVersion"] != "24B156" || res["success"] != true {
		t.Fatalf("DMLastMigrationResults = %#v", got["DMLastMigrationResults"])
	}

	// Existing migration plist must be preserved across subsequent runs.
	if err := writePlist(migPath, map[string]any{"LastSystemVersion": "CUSTOM"}); err != nil {
		t.Fatal(err)
	}
	if err := markMigrated(root, v); err != nil {
		t.Fatalf("second markMigrated: %v", err)
	}
	b, _ = os.ReadFile(migPath)
	got = nil
	plist.Unmarshal(b, &got)
	if got["LastSystemVersion"] != "CUSTOM" {
		t.Fatalf("existing migration plist overwritten: %#v", got)
	}
}

func TestPruneLaunchdCache(t *testing.T) {
	// Guard against accidental duplicates or overlap between core keep and disabled sets.
	seen := make(map[string]bool, len(launchdDisabledLabels))
	for _, lbl := range launchdDisabledLabels {
		if seen[lbl] {
			t.Fatalf("duplicate label %q in launchdDisabledLabels", lbl)
		}
		seen[lbl] = true
		if launchdCoreKeepLabels[lbl] {
			t.Fatalf("label %q is in both launchdDisabledLabels and launchdCoreKeepLabels", lbl)
		}
	}

	seenAx := make(map[string]bool, len(launchdDisabledAppExtensions))
	for _, ax := range launchdDisabledAppExtensions {
		if seenAx[ax] {
			t.Fatalf("duplicate appex %q in launchdDisabledAppExtensions", ax)
		}
		seenAx[ax] = true
	}

	root := t.TempDir()
	// Missing launchd.plist is a clean no-op.
	if err := pruneLaunchdCache(root); err != nil {
		t.Fatalf("pruneLaunchdCache (missing): %v", err)
	}

	xpcDir := filepath.Join(root, "System/Library/xpc")
	if err := os.MkdirAll(xpcDir, 0o755); err != nil {
		t.Fatal(err)
	}
	origDoc := map[string]any{
		"VersionNumber": uint64(42),
		"AppExtensions": map[string]any{
			"/System/Library/ExtensionKit/Extensions/MercuryPosterExtension.appex": map[string]any{"_executablePath": "mercury"},
			"/System/Library/ExtensionKit/Extensions/PhotosPosterProvider.appex":   map[string]any{"_executablePath": "photos"},
		},
		"LaunchDaemons": map[string]any{
			"/System/Library/LaunchDaemons/com.apple.SpringBoard.plist": map[string]any{
				"Label":        "com.apple.SpringBoard",
				"RunAtLoad":    true,
				"KeepAlive":    true,
				"MachServices": map[string]any{"com.apple.springboard.services": true},
			},
			"/System/Library/LaunchDaemons/com.apple.coreduetd.plist": map[string]any{
				"Label":        "com.apple.coreduetd",
				"RunAtLoad":    true,
				"LaunchEvents": map[string]any{"com.apple.notifyd.matching": map[string]any{}},
				"MachServices": map[string]any{"com.apple.coreduetd": true},
			},
			"/System/Library/LaunchDaemons/com.apple.mobile.installd.plist": map[string]any{
				"Label":        "com.apple.mobile.installd",
				"Program":      "/usr/libexec/installd",
				"RunAtLoad":    true,
				"KeepAlive":    map[string]any{"SuccessfulExit": false},
				"LaunchEvents": map[string]any{"com.apple.xpc.activity": map[string]any{}},
				"MachServices": map[string]any{"com.apple.mobile.installd": true},
			},
		},
	}
	cachePath := filepath.Join(xpcDir, "launchd.plist")
	if err := writePlist(cachePath, origDoc); err != nil {
		t.Fatal(err)
	}
	origBytes, err := os.ReadFile(cachePath)
	if err != nil {
		t.Fatal(err)
	}

	if err := pruneLaunchdCache(root); err != nil {
		t.Fatalf("pruneLaunchdCache: %v", err)
	}
	// Original backup preserved byte-for-byte.
	bakBytes, err := os.ReadFile(cachePath + ".orig")
	if err != nil || string(bakBytes) != string(origBytes) {
		t.Fatalf("launchd.plist.orig mismatch: err=%v", err)
	}

	b, err := os.ReadFile(cachePath)
	if err != nil {
		t.Fatal(err)
	}
	var got map[string]any
	if _, err := plist.Unmarshal(b, &got); err != nil {
		t.Fatalf("unmarshal pruned: %v", err)
	}
	appex, ok := got["AppExtensions"].(map[string]any)
	if !ok {
		t.Fatalf("top-level AppExtensions lost: %#v", got["AppExtensions"])
	}
	if _, ok := appex["/System/Library/ExtensionKit/Extensions/MercuryPosterExtension.appex"]; !ok {
		t.Fatalf("default MercuryPosterExtension was unexpectedly removed")
	}
	if _, ok := appex["/System/Library/ExtensionKit/Extensions/PhotosPosterProvider.appex"]; !ok {
		t.Fatalf("PhotosPosterProvider was removed from AppExtensions: a chosen poster needs its extension")
	}
	lds := got["LaunchDaemons"].(map[string]any)

	sb := lds["/System/Library/LaunchDaemons/com.apple.SpringBoard.plist"].(map[string]any)
	if sb["RunAtLoad"] != true || sb["KeepAlive"] != true {
		t.Fatalf("core SpringBoard modified: %#v", sb)
	}

	if _, ok := lds["/System/Library/LaunchDaemons/com.apple.coreduetd.plist"]; ok {
		t.Fatalf("coreduetd was not removed from LaunchDaemons")
	}

	inst := lds["/System/Library/LaunchDaemons/com.apple.mobile.installd.plist"].(map[string]any)
	if inst["Disabled"] == true {
		t.Fatalf("installd should stay enabled on-demand, got Disabled=true")
	}
	for _, k := range []string{"RunAtLoad", "KeepAlive", "LaunchEvents"} {
		if _, ok := inst[k]; ok {
			t.Fatalf("installd still has %s", k)
		}
	}
	if _, ok := inst["MachServices"].(map[string]any); !ok {
		t.Fatalf("installd MachServices lost: %#v", inst)
	}
	if inst["Program"] != "/usr/libexec/installd" {
		t.Fatalf("installd Program changed: %#v", inst["Program"])
	}

	// Second call with matching stamp is a clean no-op; removing stamp re-prunes from .orig.
	if err := pruneLaunchdCache(root); err != nil {
		t.Fatalf("second pruneLaunchdCache: %v", err)
	}
	os.Remove(filepath.Join(xpcDir, ".launchd.pruned"))
	if err := pruneLaunchdCache(root); err != nil {
		t.Fatalf("re-prune from .orig: %v", err)
	}
}

func TestStoreAndICloudDaemonsReenabled(t *testing.T) {
	reenabled := []string{
		"com.apple.akd",
		"com.apple.appleaccountd",
		"com.apple.appleidsetupd",
		"com.apple.apsd",
		"com.apple.appstored",
		"com.apple.itunesstored",
		"com.apple.cloudd",
		"com.apple.cdpd",
		"com.apple.ind",
		"com.apple.followupd",
		"com.apple.familycircled",
		"com.apple.amsaccountsd",
		"com.apple.amsengagementd",
		"com.apple.jetpackassetd",
		"com.apple.passd",
		"com.apple.adid",
		"com.apple.ctkd",
		"com.apple.identityservicesd",
		"com.apple.syncdefaultsd",
		"com.apple.findmy.findmylocated",
		"com.apple.icloud.findmydeviced",
		"com.apple.icloud.searchpartyd",
		"com.apple.fairplayd.H2",
		"com.apple.fairplayd.A2",
	}
	keptDisabled := []string{
		"com.apple.watchdogd",
		"com.apple.devicecheckd",
	}

	disabledSet := make(map[string]bool, len(launchdDisabledLabels))
	for _, lbl := range launchdDisabledLabels {
		disabledSet[lbl] = true
	}
	for _, lbl := range reenabled {
		if disabledSet[lbl] {
			t.Errorf("%s is still in launchdDisabledLabels", lbl)
		}
	}
	for _, lbl := range keptDisabled {
		if !disabledSet[lbl] {
			t.Errorf("%s should remain in launchdDisabledLabels", lbl)
		}
	}
	if !launchdCoreKeepLabels["com.apple.apsd"] {
		t.Error("com.apple.apsd missing from launchdCoreKeepLabels")
	}
	if !launchdCoreKeepLabels["com.redwood.anisetted"] {
		t.Error("com.redwood.anisetted missing from launchdCoreKeepLabels")
	}

	// Existing roots with the re-enabled daemons disabled in disabled.plist must have them re-enabled.
	db := filepath.Join(t.TempDir(), "com.apple.xpc.launchd")
	if err := os.MkdirAll(db, 0o755); err != nil {
		t.Fatal(err)
	}
	oldDisabled := map[string]any{}
	for _, lbl := range reenabled {
		oldDisabled[lbl] = true
	}
	oldBytes, err := plist.MarshalIndent(oldDisabled, plist.XMLFormat, "\t")
	if err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(db, "disabled.plist"), oldBytes, 0o644); err != nil {
		t.Fatal(err)
	}
	if err := disableDaemons(db, false); err != nil {
		t.Fatalf("disableDaemons: %v", err)
	}
	raw, err := os.ReadFile(filepath.Join(db, "disabled.plist"))
	if err != nil {
		t.Fatal(err)
	}
	var gotDisabled map[string]any
	if _, err := plist.Unmarshal(raw, &gotDisabled); err != nil {
		t.Fatal(err)
	}
	for _, lbl := range reenabled {
		if _, off := gotDisabled[lbl]; off {
			t.Errorf("%s still disabled in disabled.plist", lbl)
		}
	}
	for _, lbl := range keptDisabled {
		if gotDisabled[lbl] != true {
			t.Errorf("%s missing from disabled.plist", lbl)
		}
	}

	// Verify pruneLaunchdCache preserves eager apsd, strips eager keys from on-demand akd/appstored/fairplayd.H2,
	// and removes watchdogd.
	root := t.TempDir()
	xpcDir := filepath.Join(root, "System/Library/xpc")
	if err := os.MkdirAll(xpcDir, 0o755); err != nil {
		t.Fatal(err)
	}
	cachePath := filepath.Join(xpcDir, "launchd.plist")
	if err := writePlist(cachePath, map[string]any{
		"LaunchDaemons": map[string]any{
			"/System/Library/LaunchDaemons/com.apple.apsd.plist": map[string]any{
				"Label":        "com.apple.apsd",
				"RunAtLoad":    true,
				"KeepAlive":    true,
				"LaunchEvents": map[string]any{"com.apple.notifyd.matching": map[string]any{}},
				"MachServices": map[string]any{"com.apple.apsd": true},
			},
			"/System/Library/LaunchDaemons/com.apple.akd.plist": map[string]any{
				"Label":        "com.apple.akd",
				"RunAtLoad":    true,
				"KeepAlive":    true,
				"MachServices": map[string]any{"com.apple.ak.auth.xpc": true},
			},
			"/System/Library/LaunchDaemons/com.apple.appstored.plist": map[string]any{
				"Label":        "com.apple.appstored",
				"RunAtLoad":    true,
				"MachServices": map[string]any{"com.apple.appstored.xpc": true},
			},
			"/System/Library/LaunchDaemons/com.apple.fairplayd.H2.plist": map[string]any{
				"Label":        "com.apple.fairplayd.H2",
				"RunAtLoad":    true,
				"MachServices": map[string]any{"com.apple.fairplayd": true},
			},
			"/System/Library/LaunchDaemons/com.apple.watchdogd.plist": map[string]any{
				"Label":        "com.apple.watchdogd",
				"MachServices": map[string]any{"com.apple.watchdogd": true},
			},
		},
	}); err != nil {
		t.Fatal(err)
	}
	if err := pruneLaunchdCache(root); err != nil {
		t.Fatalf("pruneLaunchdCache: %v", err)
	}
	raw, err = os.ReadFile(cachePath)
	if err != nil {
		t.Fatal(err)
	}
	var doc map[string]any
	if _, err := plist.Unmarshal(raw, &doc); err != nil {
		t.Fatal(err)
	}
	lds := doc["LaunchDaemons"].(map[string]any)
	apsd, ok := lds["/System/Library/LaunchDaemons/com.apple.apsd.plist"].(map[string]any)
	if !ok || apsd["RunAtLoad"] != true || apsd["KeepAlive"] != true || apsd["LaunchEvents"] == nil {
		t.Fatalf("apsd did not stay eager: %#v", apsd)
	}
	for _, key := range []string{
		"/System/Library/LaunchDaemons/com.apple.akd.plist",
		"/System/Library/LaunchDaemons/com.apple.appstored.plist",
		"/System/Library/LaunchDaemons/com.apple.fairplayd.H2.plist",
	} {
		job, ok := lds[key].(map[string]any)
		if !ok {
			t.Fatalf("%s missing after prune", key)
		}
		for _, k := range []string{"RunAtLoad", "KeepAlive", "LaunchEvents"} {
			if _, exists := job[k]; exists {
				t.Errorf("%s still has %s", key, k)
			}
		}
		if _, hasMach := job["MachServices"].(map[string]any); !hasMach {
			t.Errorf("%s lost MachServices: %#v", key, job)
		}
	}
	if _, ok := lds["/System/Library/LaunchDaemons/com.apple.watchdogd.plist"]; ok {
		t.Error("com.apple.watchdogd was not removed")
	}
}

func TestAnisettedJob(t *testing.T) {
	root := t.TempDir()
	cache := filepath.Join(root, "System/Library/xpc/launchd.plist")
	daemon := filepath.Join(root, "usr/libexec/redwood_anisetted")
	if err := os.MkdirAll(filepath.Dir(cache), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := writePlist(cache, map[string]any{"LaunchDaemons": map[string]any{}}); err != nil {
		t.Fatal(err)
	}

	// Absent binary -> job is not registered.
	if err := ensureOwnJobs(root); err != nil {
		t.Fatalf("ensureOwnJobs (absent): %v", err)
	}
	readJobs := func() map[string]any {
		raw, err := os.ReadFile(cache)
		if err != nil {
			t.Fatal(err)
		}
		var doc map[string]any
		if _, err := plist.Unmarshal(raw, &doc); err != nil {
			t.Fatal(err)
		}
		return doc["LaunchDaemons"].(map[string]any)
	}
	if got := readJobs()[anisettedJobKey]; got != nil {
		t.Fatalf("anisetted registered despite absent binary: %#v", got)
	}

	// Present binary -> job is registered with expected attributes.
	if err := os.MkdirAll(filepath.Dir(daemon), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(daemon, []byte("stub"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := ensureOwnJobs(root); err != nil {
		t.Fatalf("ensureOwnJobs (present): %v", err)
	}
	jobs := readJobs()
	if !reflect.DeepEqual(jobs[anisettedJobKey], anisettedJob()) {
		t.Fatalf("anisetted job = %#v, want %#v", jobs[anisettedJobKey], anisettedJob())
	}
	job := jobs[anisettedJobKey].(map[string]any)
	if job["UserName"] != "root" || job["RunAtLoad"] != true || job["KeepAlive"] != true {
		t.Fatalf("unexpected anisetted job flags: %#v", job)
	}

	// Idempotent second call leaves file intact.
	if err := ensureOwnJobs(root); err != nil {
		t.Fatalf("ensureOwnJobs (idempotent): %v", err)
	}
	if !reflect.DeepEqual(readJobs()[anisettedJobKey], anisettedJob()) {
		t.Fatalf("anisetted job changed on second run")
	}

	// Removing binary removes job on next run.
	if err := os.Remove(daemon); err != nil {
		t.Fatal(err)
	}
	if err := ensureOwnJobs(root); err != nil {
		t.Fatalf("ensureOwnJobs (removed): %v", err)
	}
	if got := readJobs()[anisettedJobKey]; got != nil {
		t.Fatalf("anisetted job remained after binary removal: %#v", got)
	}
}

func TestPrepareDataStoreAndAPNsPaths(t *testing.T) {
	base := t.TempDir()
	root := filepath.Join(base, "root")
	if err := os.MkdirAll(filepath.Join(root, "System/Library/CoreServices"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := writePlist(filepath.Join(root, "System/Library/CoreServices/SystemVersion.plist"), map[string]any{
		"ProductBuildVersion": "24B156",
		"ProductVersion":      "27.2.1",
		"ProductName":         "iPhone OS",
	}); err != nil {
		t.Fatal(err)
	}
	// Pre-populate non-empty disks/disk0s1 so makeDisk skips invoking ikernel/newfs_apfs.
	if err := os.MkdirAll(filepath.Join(base, "disks"), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(base, "disks/disk0s1"), []byte("NXSB"), 0o644); err != nil {
		t.Fatal(err)
	}

	// Simulate Android Zygote's umask 0077.
	oldMask := syscall.Umask(0o077)
	defer syscall.Umask(oldMask)

	if err := prepareData(root, "", false); err != nil {
		t.Fatalf("prepareData: %v", err)
	}

	v := filepath.Join(root, "private/var")
	for _, check := range []struct {
		rel  string
		want os.FileMode
	}{
		{"hakios_sapd/adi", 0o755},
		{"hakios/fairplay", 0o700},
		{"mobile/Library/ApplePushService", 0o755},
	} {
		st, err := os.Stat(filepath.Join(v, check.rel))
		if err != nil {
			t.Fatalf("stat %s: %v", check.rel, err)
		}
		if !st.IsDir() {
			t.Errorf("%s is not a directory", check.rel)
		}
		if st.Mode().Perm() != check.want {
			t.Errorf("%s mode = %#o, want %#o", check.rel, st.Mode().Perm(), check.want)
		}
	}

	aniURLPath := filepath.Join(v, "hakios_sapd/anisette_url.txt")
	cdpdPath := filepath.Join(v, "hakios_sapd/cdpd_guard.txt")
	if b, err := os.ReadFile(aniURLPath); err != nil || string(b) != "http://127.0.0.1:6969\n" {
		t.Fatalf("anisette_url.txt = %q (%v), want default", string(b), err)
	}
	if b, err := os.ReadFile(cdpdPath); err != nil || string(b) != "1\n" {
		t.Fatalf("cdpd_guard.txt = %q (%v), want default", string(b), err)
	}

	// Existing user configs must not be overwritten on subsequent prepareData runs.
	if err := os.WriteFile(aniURLPath, []byte("http://10.0.0.2:6969\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(cdpdPath, []byte("0\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := prepareData(root, "", false); err != nil {
		t.Fatalf("second prepareData: %v", err)
	}
	if b, err := os.ReadFile(aniURLPath); err != nil || string(b) != "http://10.0.0.2:6969\n" {
		t.Fatalf("anisette_url.txt overwritten: %q (%v)", string(b), err)
	}
	if b, err := os.ReadFile(cdpdPath); err != nil || string(b) != "0\n" {
		t.Fatalf("cdpd_guard.txt overwritten: %q (%v)", string(b), err)
	}
}

