// SPDX-License-Identifier: GPL-3.0-or-later

// Host unit test of guest/store/store_logic.h helpers:
// verifies registerSuccess cooldown arming (including http=0 + ams_http=500),
// storefront parsing and CN/HK conflict resolution, AppStore account notification
// deduplication, and CommerceDialogHandler ViewControllerNotInWindowHierarchyError matching.
#include <cstdio>
#include <cstring>

#include "../../guest/store/store_logic.h"

static int failures;

static void check(bool ok, const char* what) {
  if (!ok) {
    fprintf(stderr, "FAIL %s\n", what);
    ++failures;
  } else {
    printf("ok %s\n", what);
  }
}

static void test_register_success_cooldown() {
  check(rw_ams_reg_should_arm_cooldown(true, 500L, 0L),
        "registerSuccess arms cooldown on http=500");
  check(rw_ams_reg_should_arm_cooldown(true, 503L, 503L),
        "registerSuccess arms cooldown on http=503");
  check(rw_ams_reg_should_arm_cooldown(true, 0L, 500L),
        "registerSuccess arms cooldown on http=0 + ams_http=500");
  check(rw_ams_reg_should_arm_cooldown(true, 0L, 502L),
        "registerSuccess arms cooldown on http=0 + ams_http=502");
  check(!rw_ams_reg_should_arm_cooldown(true, 200L, 0L),
        "registerSuccess does not arm cooldown on http=200");
  check(!rw_ams_reg_should_arm_cooldown(true, 401L, 401L),
        "registerSuccess does not arm cooldown on 401");
  check(!rw_ams_reg_should_arm_cooldown(false, 0L, 500L),
        "non-registerSuccess endpoint does not arm cooldown");
}

static void test_storefront_sync() {
  check(rw_storefront_is_valid("143465-19,29"), "CN storefront valid");
  check(rw_storefront_is_valid("143463-19,29"), "HK storefront valid");
  check(rw_storefront_is_valid("143441-1,29"), "US storefront valid");
  check(!rw_storefront_is_valid(nullptr), "null storefront invalid");
  check(!rw_storefront_is_valid(""), "empty storefront invalid");
  check(!rw_storefront_is_valid("143465\r\nEvil: 1"), "CRLF storefront invalid");
  check(!rw_storefront_is_valid("abc-19,29"), "non-numeric storefront invalid");

  check(rw_storefront_extract_country_id("143465-19,29") == 143465ULL, "extract CN 143465");
  check(rw_storefront_extract_country_id("143463-2,29") == 143463ULL, "extract HK 143463");
  check(rw_storefront_country_differs("143465-19,29", "143463-19,29"),
        "CN 143465 vs HK 143463 country differs");
  check(!rw_storefront_country_differs("143463-19,29", "143463-2,29"),
        "HK sub-params do not differ in country");

  check(rw_storefront_should_override("143465-19,29", "143463-19,29", true),
        "stale CN 143465 overridden by synced HK 143463");
  check(!rw_storefront_should_override("143463-2,29", "143463-19,29", true),
        "matching HK country not overridden");
  check(!rw_storefront_should_override("143463-19,29", "143465-19,29", false),
        "real HK storefront not overridden when not synced");
  check(rw_storefront_should_override(nullptr, "143465-19,29", false),
        "nil storefront falls back to default");

  check(rw_storefront_should_sync("143465-19,29", "143463-45,29", false),
        "initial sync accepts valid HK storefront");
  check(!rw_storefront_should_sync("143463-45,29", "143463-45,32", true),
        "same-country suffix change (,29 vs ,32) does not ping-pong");
  check(rw_storefront_should_sync("143463-45,29", "143465-19,29", true),
        "cross-country change triggers re-sync");
  check(!rw_storefront_should_sync("143463-45,29", "bad", true),
        "invalid storefront never triggers sync");
}

static void test_account_notif_dedup() {
  rw_acct_notif_dedup_state_t st;
  memset(&st, 0, sizeof(st));

  check(rw_is_account_change_notif_name("ACAccountStoreDidChangeNotification"),
        "matches ACAccountStoreDidChangeNotification");
  check(rw_is_account_change_notif_name("ACDAccountStoreDidChangeNotification"),
        "matches ACDAccountStoreDidChangeNotification");
  check(!rw_is_account_change_notif_name("AMSBagChangedNotification"),
        "does not match AMSBagChangedNotification");

  check(!rw_acct_notif_should_drop(&st, true, "ACAccountStoreDidChangeNotification",
                                   "com.apple.itunesstore", "acct-1", 123456ULL,
                                   "143463-19,29", 1000LL, 5000LL),
        "first account notification passes");
  check(rw_acct_notif_should_drop(&st, true, "ACAccountStoreDidChangeNotification",
                                  "com.apple.itunesstore", "acct-1", 123456ULL,
                                  "143463-19,29", 1200LL, 5000LL),
        "identical notification within window dropped");
  check(!rw_acct_notif_should_drop(&st, true, "ACAccountStoreDidChangeNotification",
                                   "com.apple.itunesstore", "acct-1", 123456ULL,
                                   "143465-19,29", 1300LL, 5000LL),
        "storefront change passes immediately");
  check(!rw_acct_notif_should_drop(&st, true, "ACAccountStoreDidChangeNotification",
                                   "com.apple.itunesstore", "acct-2", 789012ULL,
                                   "143465-19,29", 1400LL, 5000LL),
        "account DSID change passes immediately");
  check(!rw_acct_notif_should_drop(&st, true, "ACAccountStoreDidChangeNotification",
                                   "com.apple.itunesstore", "acct-2", 789012ULL,
                                   "143465-19,29", 7000LL, 5000LL),
        "same notification after cooldown window passes");
  check(!rw_acct_notif_should_drop(&st, false, "ACAccountStoreDidChangeNotification",
                                   "com.apple.itunesstore", "acct-2", 789012ULL,
                                   "143465-19,29", 7100LL, 5000LL),
        "non-AppStore process never dropped");
}

static void test_commerce_dialog_helpers() {
  check(rw_class_name_is_commerce_dialog_handler("CommerceDialogHandler"),
        "matches plain CommerceDialogHandler");
  check(rw_class_name_is_commerce_dialog_handler("_TtC8AppStore21CommerceDialogHandler"),
        "matches Swift mangled CommerceDialogHandler");
  check(!rw_class_name_is_commerce_dialog_handler("AMSDialogRequest"),
        "does not match unrelated dialog class");

  check(rw_is_vc_not_in_window_err("AppStoreKit.ViewControllerNotInWindowHierarchyError", 1L),
        "matches ViewControllerNotInWindowHierarchyError:1");
  check(rw_is_vc_not_in_window_err("ViewControllerNotInWindowHierarchyError", 1L),
        "matches bare ViewControllerNotInWindowHierarchyError:1");
  check(!rw_is_vc_not_in_window_err("AppStoreKit.ViewControllerNotInWindowHierarchyError", 2L),
        "requires code 1");
  check(!rw_is_vc_not_in_window_err("AMSErrorDomain", 1L),
        "does not match AMSErrorDomain:1");

  check(rw_proc_wants_store_image_rehook("AppStoreKit"), "rehooks AppStoreKit");
  check(rw_proc_wants_store_image_rehook("FamilyCircle"), "rehooks FamilyCircle");
  check(!rw_proc_wants_store_image_rehook("UIKitCore"), "skips UIKitCore");
}

static void test_auth_native_429_cooldown() {
  check(rw_auth_native_should_arm_429_cooldown(true, true, 429L, 0L),
        "arms 429 cooldown on http=429");
  check(rw_auth_native_should_arm_429_cooldown(true, true, 0L, 429L),
        "arms 429 cooldown on http=0 + ams_http=429");
  check(!rw_auth_native_should_arm_429_cooldown(true, true, 200L, 0L),
        "does not arm 429 cooldown on 200");
  check(!rw_auth_native_should_arm_429_cooldown(false, true, 0L, 429L),
        "non-accountsd does not arm auth_native cooldown");

  check(rw_auth_native_should_skip_silent(true, true, true, 1000LL, 61000LL),
        "skips silent auth/v1/native during 429 cooldown");
  check(!rw_auth_native_should_skip_silent(true, true, false, 1000LL, 61000LL),
        "interactive auth/v1/native NEVER skipped during 429 cooldown");
  check(!rw_auth_native_should_skip_silent(true, true, true, 61000LL, 61000LL),
        "silent auth allowed once cooldown expires");
}

int main() {
  test_register_success_cooldown();
  test_storefront_sync();
  test_account_notif_dedup();
  test_commerce_dialog_helpers();
  test_auth_native_429_cooldown();
  if (failures) {
    fprintf(stderr, "storetest: %d failed\n", failures);
    return 1;
  }
  printf("storetest: all ok\n");
  return 0;
}
