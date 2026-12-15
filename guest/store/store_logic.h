// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * store_logic.h -- Pure-C helpers for inject_store26.m (shared with host unit tests).
 *
 * Kept strictly C99/C++20-compatible with zero Objective-C or UIKit dependencies so
 * host tests can compile and sanitize every decision helper with ASan/UBSan.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline bool
rw_ams_reg_should_arm_cooldown(bool is_amsacct_reg, long http_st, long ams_http_st)
{
	return is_amsacct_reg && (http_st >= 500L || ams_http_st >= 500L);
}

static inline bool
rw_storefront_is_valid(const char *sf)
{
	if (sf == NULL || sf[0] == '\0') {
		return false;
	}
	size_t digits = 0u;
	size_t len = 0u;
	bool in_prefix = true;
	for (; sf[len] != '\0'; len++) {
		unsigned char c = (unsigned char)sf[len];
		if (len >= 63u || c <= 0x20u || c >= 0x7fu) {
			return false;
		}
		if (in_prefix) {
			if (c >= '0' && c <= '9') {
				digits++;
			} else if (c == '-' || c == ',') {
				in_prefix = false;
			} else {
				return false;
			}
		}
	}
	return digits >= 5u && digits <= 10u;
}

static inline uint64_t
rw_storefront_extract_country_id(const char *sf)
{
	if (!rw_storefront_is_valid(sf)) {
		return 0ULL;
	}
	uint64_t val = 0ULL;
	for (size_t i = 0u; sf[i] != '\0'; i++) {
		unsigned char c = (unsigned char)sf[i];
		if (c >= '0' && c <= '9') {
			val = val * 10ULL + (uint64_t)(c - '0');
		} else {
			break;
		}
	}
	return val;
}

static inline bool
rw_storefront_country_differs(const char *a, const char *b)
{
	uint64_t ca = rw_storefront_extract_country_id(a);
	uint64_t cb = rw_storefront_extract_country_id(b);
	return ca != 0ULL && cb != 0ULL && ca != cb;
}

static inline bool
rw_storefront_should_override(const char *candidate, const char *synced, bool has_synced)
{
	if (!rw_storefront_is_valid(candidate)) {
		return rw_storefront_is_valid(synced);
	}
	if (has_synced && rw_storefront_is_valid(synced) &&
	    rw_storefront_country_differs(candidate, synced)) {
		return true;
	}
	return false;
}

static inline bool
rw_is_account_change_notif_name(const char *name)
{
	if (name == NULL || name[0] == '\0') {
		return false;
	}
	if (strcmp(name, "ACAccountStoreDidChangeNotification") == 0 ||
	    strcmp(name, "ACDAccountStoreDidChangeNotification") == 0 ||
	    strcmp(name, "AMSAccountStoreDidChangeNotification") == 0 ||
	    strcmp(name, "AMSActiveiTunesAccountDidChangeNotification") == 0) {
		return true;
	}
	return strncmp(name, "ACAccountStoreDidChange", 23u) == 0 ||
	       (strstr(name, "Account") != NULL && strstr(name, "DidChange") != NULL &&
	        (strncmp(name, "AC", 2u) == 0 || strncmp(name, "AMS", 3u) == 0));
}

typedef struct {
	char name[96];
	char type_id[64];
	char acct_id[64];
	char storefront[64];
	uint64_t dsid;
	int64_t last_ms;
} rw_acct_notif_dedup_state_t;

static inline void
rw_store_copy_cstr(char *dst, size_t cap, const char *src)
{
	if (dst == NULL || cap == 0u) {
		return;
	}
	if (src == NULL) {
		dst[0] = '\0';
		return;
	}
	size_t i = 0u;
	for (; i + 1u < cap && src[i] != '\0'; i++) {
		dst[i] = src[i];
	}
	dst[i] = '\0';
}

static inline bool
rw_acct_notif_should_drop(
    rw_acct_notif_dedup_state_t *st,
    bool is_appstore,
    const char *name,
    const char *type_id,
    const char *acct_id,
    uint64_t dsid,
    const char *storefront,
    int64_t now_ms,
    int64_t window_ms)
{
	if (st == NULL || !is_appstore || !rw_is_account_change_notif_name(name)) {
		return false;
	}
	const char *eff_type = (type_id != NULL && type_id[0] != '\0') ? type_id : "*";
	const char *eff_acct = (acct_id != NULL && acct_id[0] != '\0') ? acct_id : "*";
	const char *eff_sf = (storefront != NULL && storefront[0] != '\0') ? storefront : "*";

	if (window_ms > 0LL && st->last_ms > 0LL && now_ms >= st->last_ms &&
	    (now_ms - st->last_ms) < window_ms &&
	    st->dsid == dsid &&
	    strncmp(st->name, name, sizeof(st->name)) == 0 &&
	    strncmp(st->type_id, eff_type, sizeof(st->type_id)) == 0 &&
	    strncmp(st->acct_id, eff_acct, sizeof(st->acct_id)) == 0 &&
	    strncmp(st->storefront, eff_sf, sizeof(st->storefront)) == 0) {
		return true;
	}
	rw_store_copy_cstr(st->name, sizeof(st->name), name);
	rw_store_copy_cstr(st->type_id, sizeof(st->type_id), eff_type);
	rw_store_copy_cstr(st->acct_id, sizeof(st->acct_id), eff_acct);
	rw_store_copy_cstr(st->storefront, sizeof(st->storefront), eff_sf);
	st->dsid = dsid;
	st->last_ms = now_ms;
	return false;
}

static inline bool
rw_class_name_is_commerce_dialog_handler(const char *cls_name)
{
	return cls_name != NULL && strstr(cls_name, "CommerceDialogHandler") != NULL;
}

static inline bool
rw_is_vc_not_in_window_err(const char *domain, long code)
{
	if (domain == NULL || code != 1L) {
		return false;
	}
	return strstr(domain, "ViewControllerNotInWindowHierarchyError") != NULL;
}

static inline bool
rw_proc_wants_store_image_rehook(const char *base)
{
	if (base == NULL || base[0] == '\0') {
		return false;
	}
	return strcmp(base, "AppStoreKit") == 0 ||
	       strcmp(base, "AppStoreKitInternal") == 0 ||
	       strcmp(base, "AppStoreComponents") == 0 ||
	       strcmp(base, "StoreKit") == 0 ||
	       strcmp(base, "FamilyCircle") == 0 ||
	       strcmp(base, "JetEngine") == 0;
}

static inline bool
rw_storefront_should_sync(const char *prev, const char *next, bool already_synced)
{
	if (!rw_storefront_is_valid(next)) {
		return false;
	}
	if (!already_synced) {
		return true;
	}
	return rw_storefront_country_differs(prev, next);
}

static inline bool
rw_auth_native_should_arm_429_cooldown(
    bool is_accountsd,
    bool is_auth_native,
    long http_st,
    long ams_http_st)
{
	return is_accountsd && is_auth_native && (http_st == 429L || ams_http_st == 429L);
}

static inline bool
rw_auth_native_should_skip_silent(
    bool is_accountsd,
    bool is_auth_native,
    bool is_silent,
    int64_t now_ms,
    int64_t cooldown_until_ms)
{
	if (!is_accountsd || !is_auth_native || !is_silent) {
		return false;
	}
	return cooldown_until_ms > 0LL && now_ms < cooldown_until_ms;
}

#ifdef __cplusplus
}
#endif
