// SPDX-License-Identifier: GPL-3.0-or-later

// Ad-hoc Mach-O code signing for arm64 binaries installed from unsigned IPAs.
//
// ikernel accepts any code signature (F_ADDFILESIGS_RETURN succeeds without checking),
// but iOS's dyld refuses to load Mach-O binaries that lack an LC_CODE_SIGNATURE command.
// This header appends a minimal ad-hoc LC_CODE_SIGNATURE (CodeDirectory v0x20400 with
// CS_ADHOC and 16 KiB SHA-256 page hashes) to unsigned arm64 thin or fat Mach-O files,
// leaving already-signed binaries and non-Mach-O files untouched.
//
// Interface references (constants and wire/file record layouts only, no copied code):
// - Mach-O 64-bit / fat headers, CPU types, file types, load commands, and segment/section
//   layouts: Apple XNU EXTERNAL_HEADERS/mach-o/loader.h, EXTERNAL_HEADERS/mach-o/fat.h,
//   and osfmk/mach/machine.h.
// - Embedded signature SuperBlob, BlobIndex, and CodeDirectory (v0x20400) magic values,
//   slot types, flags, and record layouts: Apple XNU osfmk/kern/cs_blobs.h.
// - SHA-256 algorithm and constants: NIST FIPS 180-4.
#ifndef IDROID_ADHOC_SIGN_H
#define IDROID_ADHOC_SIGN_H

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

enum AdhocSignResult {
  ADHOC_SIGN_ERROR = -1,
  ADHOC_SIGN_SKIPPED = 0,
  ADHOC_SIGN_SIGNED = 1,
};

// Mach-O header/load-command constants (XNU EXTERNAL_HEADERS/mach-o/{loader,fat}.h,
// osfmk/mach/machine.h).
#define ADHOC_MH_MAGIC_64 0xFEEDFACFu
#define ADHOC_FAT_MAGIC_BE 0xCAFEBABEu
#define ADHOC_CPU_TYPE_ARM64 0x0100000Cu

#define ADHOC_MH_EXECUTE 2u
#define ADHOC_MH_DYLIB 6u
#define ADHOC_MH_DYLINKER 7u
#define ADHOC_MH_BUNDLE 8u

#define ADHOC_LC_SYMTAB 0x02u
#define ADHOC_LC_DYSYMTAB 0x0Bu
#define ADHOC_LC_SEGMENT_64 0x19u
#define ADHOC_LC_SEGMENT_SPLIT_INFO 0x1Eu
#define ADHOC_LC_CODE_SIGNATURE 0x1Du
#define ADHOC_LC_DYLD_INFO 0x22u
#define ADHOC_LC_DYLD_INFO_ONLY 0x80000022u
#define ADHOC_LC_FUNCTION_STARTS 0x26u
#define ADHOC_LC_DATA_IN_CODE 0x29u
#define ADHOC_LC_DYLIB_CODE_SIGN_DRS 0x2Bu
#define ADHOC_LC_LINKER_OPTIMIZATION_HINT 0x2Eu
#define ADHOC_LC_ATOM_INFO 0x36u
#define ADHOC_LC_DYLD_EXPORTS_TRIE 0x80000033u
#define ADHOC_LC_DYLD_CHAINED_FIXUPS 0x80000034u

// Code-signature SuperBlob / CodeDirectory constants (XNU osfmk/kern/cs_blobs.h).
#define ADHOC_CSMAGIC_EMBEDDED_SIGNATURE 0xFADE0CC0u
#define ADHOC_CSMAGIC_CODEDIRECTORY 0xFADE0C02u
#define ADHOC_CSMAGIC_EMBEDDED_ENTITLEMENTS 0xFADE7171u
#define ADHOC_CSSLOT_CODEDIRECTORY 0u
#define ADHOC_CSSLOT_ENTITLEMENTS 5u
#define ADHOC_CSSLOT_ALTERNATE_CODEDIRECTORIES 0x1000u
#define ADHOC_CSSLOT_ALTERNATE_CODEDIRECTORIES_LIMIT 0x1005u
#define ADHOC_CS_MAX_ENTITLEMENTS_LEN (1024u * 1024u)
#define ADHOC_CS_VERSION 0x20400u
#define ADHOC_CS_ADHOC 0x2u
#define ADHOC_CS_HASHTYPE_SHA256 2u
#define ADHOC_CS_HASH_SIZE 32u
#define ADHOC_PAGE_LOG2 14u
#define ADHOC_PAGE_SIZE 16384u
#define ADHOC_CD_HEADER_SIZE 88u
#define ADHOC_SB_HEADER_SIZE 20u
#define ADHOC_CS_EXECSEG_MAIN_BINARY 1ULL

static inline uint32_t adhoc_le32(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t adhoc_le64(const uint8_t* p) {
  return (uint64_t)adhoc_le32(p) | ((uint64_t)adhoc_le32(p + 4) << 32);
}

static inline uint32_t adhoc_be32(const uint8_t* p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void adhoc_put_le32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
  p[2] = (uint8_t)((v >> 16) & 0xFFu);
  p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline void adhoc_put_le64(uint8_t* p, uint64_t v) {
  adhoc_put_le32(p, (uint32_t)(v & 0xFFFFFFFFu));
  adhoc_put_le32(p + 4, (uint32_t)(v >> 32));
}

static inline void adhoc_put_be32(uint8_t* p, uint32_t v) {
  p[0] = (uint8_t)((v >> 24) & 0xFFu);
  p[1] = (uint8_t)((v >> 16) & 0xFFu);
  p[2] = (uint8_t)((v >> 8) & 0xFFu);
  p[3] = (uint8_t)(v & 0xFFu);
}

static inline void adhoc_put_be64(uint8_t* p, uint64_t v) {
  adhoc_put_be32(p, (uint32_t)(v >> 32));
  adhoc_put_be32(p + 4, (uint32_t)(v & 0xFFFFFFFFu));
}

static inline uint64_t adhoc_align_up(uint64_t v, uint64_t a) {
  return (v + (a - 1u)) & ~(a - 1u);
}

// ---- FIPS 180-4 SHA-256 --------------------------------------------------------------------

static inline uint32_t adhoc_rotr32(uint32_t x, unsigned n) {
  return (x >> n) | (x << (32u - n));
}

static inline void adhoc_sha256_block(uint32_t state[8], const uint8_t block[64]) {
  static const uint32_t k[64] = {
      0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
      0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
      0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
      0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
      0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
      0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
      0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
      0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
  };
  uint32_t w[64];
  for (unsigned i = 0; i < 16; ++i) w[i] = adhoc_be32(block + i * 4u);
  for (unsigned i = 16; i < 64; ++i) {
    uint32_t s0 = adhoc_rotr32(w[i - 15], 7) ^ adhoc_rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
    uint32_t s1 = adhoc_rotr32(w[i - 2], 17) ^ adhoc_rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
  uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
  for (unsigned i = 0; i < 64; ++i) {
    uint32_t S1 = adhoc_rotr32(e, 6) ^ adhoc_rotr32(e, 11) ^ adhoc_rotr32(e, 25);
    uint32_t ch = (e & f) ^ ((~e) & g);
    uint32_t temp1 = h + S1 + ch + k[i] + w[i];
    uint32_t S0 = adhoc_rotr32(a, 2) ^ adhoc_rotr32(a, 13) ^ adhoc_rotr32(a, 22);
    uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    uint32_t temp2 = S0 + maj;
    h = g;
    g = f;
    f = e;
    e = d + temp1;
    d = c;
    c = b;
    b = a;
    a = temp1 + temp2;
  }
  state[0] += a;
  state[1] += b;
  state[2] += c;
  state[3] += d;
  state[4] += e;
  state[5] += f;
  state[6] += g;
  state[7] += h;
}

static inline void adhoc_sha256(const uint8_t* data, size_t len, uint8_t out[32]) {
  uint32_t state[8] = {
      0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
      0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
  };
  size_t off = 0;
  while (len - off >= 64u) {
    adhoc_sha256_block(state, data + off);
    off += 64u;
  }
  uint8_t tail[128];
  memset(tail, 0, sizeof tail);
  size_t rem = len - off;
  if (rem > 0) memcpy(tail, data + off, rem);
  tail[rem] = 0x80u;
  size_t total_tail = rem < 56u ? 64u : 128u;
  adhoc_put_be64(tail + total_tail - 8u, (uint64_t)len * 8u);
  adhoc_sha256_block(state, tail);
  if (total_tail == 128u) adhoc_sha256_block(state, tail + 64u);
  for (unsigned i = 0; i < 8; ++i) adhoc_put_be32(out + i * 4u, state[i]);
}

// ---- Mach-O ad-hoc signing & resigning ------------------------------------------------------

static inline void adhoc_track_end(uint64_t* max_end, uint64_t off, uint64_t sz) {
  if (sz == 0 || off > UINT64_MAX - sz) return;
  if (off + sz > *max_end) *max_end = off + sz;
}

static inline void adhoc_extract_ent_team(const uint8_t* xml, size_t xml_len,
                                          char* team_out, size_t team_cap) {
  if (!xml || xml_len == 0 || !team_out || team_cap < 2u || team_out[0] != '\0') return;
  static const char key[] = "<key>com.apple.developer.team-identifier</key>";
  const size_t key_len = sizeof(key) - 1u;
  for (size_t pos = 0; pos + key_len <= xml_len; ++pos) {
    if (memcmp(xml + pos, key, key_len) != 0) continue;
    size_t cur = pos + key_len;
    while (cur < xml_len &&
           (xml[cur] == ' ' || xml[cur] == '\t' || xml[cur] == '\r' || xml[cur] == '\n')) {
      ++cur;
    }
    if (cur + 8u > xml_len || memcmp(xml + cur, "<string>", 8u) != 0) continue;
    size_t vstart = cur + 8u;
    size_t vend = vstart;
    while (vend + 9u <= xml_len) {
      if (memcmp(xml + vend, "</string>", 9u) == 0) {
        size_t vlen = vend - vstart;
        if (vlen > 0u && vlen < team_cap) {
          bool ok = true;
          for (size_t i = 0; i < vlen; ++i) {
            unsigned char c = xml[vstart + i];
            if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) {
              ok = false;
              break;
            }
          }
          if (ok) {
            memcpy(team_out, xml + vstart, vlen);
            team_out[vlen] = '\0';
            return;
          }
        }
        break;
      }
      if (xml[vend] == '<' || xml[vend] == '>' || xml[vend] == '\0') break;
      ++vend;
    }
  }
}

// Extracts identifier, TeamIdentifier, and XML entitlements (raw XML bytes without the 8-byte
// CSSLOT_ENTITLEMENTS header) from an existing LC_CODE_SIGNATURE SuperBlob inside a Mach-O slice.
// Returns true if the SuperBlob structure is valid; on success, *xml_ents_out (if non-NULL) is
// malloc'd and must be freed by the caller.
static inline bool adhoc_extract_sig_info(const uint8_t* slice, size_t slice_len,
                                          uint32_t dataoff, uint32_t datasize,
                                          char* ident_out, size_t ident_cap,
                                          char* team_out, size_t team_cap,
                                          uint8_t** xml_ents_out, size_t* xml_ents_len_out) {
  if (ident_out && ident_cap > 0u) ident_out[0] = '\0';
  if (team_out && team_cap > 0u) team_out[0] = '\0';
  if (xml_ents_out) *xml_ents_out = NULL;
  if (xml_ents_len_out) *xml_ents_len_out = 0u;

  if (!slice || datasize < 12u || (uint64_t)dataoff > slice_len ||
      (uint64_t)datasize > slice_len - dataoff) {
    return false;
  }
  const uint8_t* sb = slice + dataoff;
  uint32_t sb_magic = adhoc_be32(sb + 0);
  uint32_t sb_len = adhoc_be32(sb + 4);
  uint32_t sb_count = adhoc_be32(sb + 8);
  if (sb_magic != ADHOC_CSMAGIC_EMBEDDED_SIGNATURE || sb_len < 12u || sb_len > datasize ||
      sb_count == 0u || sb_count > 64u || 12u + (uint64_t)sb_count * 8u > sb_len) {
    return false;
  }

  uint32_t hdr_end = 12u + sb_count * 8u;
  uint8_t* ents = NULL;
  size_t ents_len = 0u;
  bool ents_from_slot5 = false;

  for (uint32_t k = 0; k < sb_count; ++k) {
    uint32_t type = adhoc_be32(sb + 12u + (size_t)k * 8u);
    uint32_t boff = adhoc_be32(sb + 16u + (size_t)k * 8u);
    if (boff < hdr_end || boff > sb_len || sb_len - boff < 8u) continue;
    const uint8_t* b = sb + boff;
    uint32_t magic = adhoc_be32(b + 0);
    uint32_t blen = adhoc_be32(b + 4);
    if (blen < 8u || blen > sb_len - boff) continue;

    if (magic == ADHOC_CSMAGIC_CODEDIRECTORY &&
        (type == ADHOC_CSSLOT_CODEDIRECTORY ||
         (type >= ADHOC_CSSLOT_ALTERNATE_CODEDIRECTORIES &&
          type < ADHOC_CSSLOT_ALTERNATE_CODEDIRECTORIES_LIMIT)) &&
        blen >= 52u) {
      uint32_t ver = adhoc_be32(b + 8);
      uint32_t ioff = adhoc_be32(b + 20);
      if (ident_out && ident_cap > 1u && (type == ADHOC_CSSLOT_CODEDIRECTORY || ident_out[0] == '\0') &&
          ioff >= 52u && ioff < blen) {
        size_t avail = blen - ioff;
        const void* nul = memchr(b + ioff, '\0', avail);
        if (nul) {
          size_t ilen = (size_t)((const uint8_t*)nul - (b + ioff));
          if (ilen > 0u && ilen < ident_cap) {
            memcpy(ident_out, b + ioff, ilen + 1u);
          }
        }
      }
      if (ver >= 0x20200u && team_out && team_cap > 1u &&
          (type == ADHOC_CSSLOT_CODEDIRECTORY || team_out[0] == '\0')) {
        uint32_t toff = adhoc_be32(b + 48);
        if (toff >= 52u && toff < blen) {
          size_t avail = blen - toff;
          const void* nul = memchr(b + toff, '\0', avail);
          if (nul) {
            size_t tlen = (size_t)((const uint8_t*)nul - (b + toff));
            if (tlen > 0u && tlen < team_cap) {
              memcpy(team_out, b + toff, tlen + 1u);
            }
          }
        }
      }
    } else if (magic == ADHOC_CSMAGIC_EMBEDDED_ENTITLEMENTS && blen > 8u &&
               blen - 8u <= ADHOC_CS_MAX_ENTITLEMENTS_LEN) {
      if (xml_ents_out && (!ents || (!ents_from_slot5 && type == ADHOC_CSSLOT_ENTITLEMENTS))) {
        uint8_t* copy = (uint8_t*)malloc(blen - 8u);
        if (!copy) {
          free(ents);
          return false;
        }
        memcpy(copy, b + 8u, blen - 8u);
        free(ents);
        ents = copy;
        ents_len = blen - 8u;
        ents_from_slot5 = (type == ADHOC_CSSLOT_ENTITLEMENTS);
      }
    }
  }

  if (team_out && team_cap > 1u && team_out[0] == '\0' && ents && ents_len > 0u) {
    adhoc_extract_ent_team(ents, ents_len, team_out, team_cap);
  }
  if (xml_ents_out) {
    *xml_ents_out = ents;
    if (xml_ents_len_out) *xml_ents_len_out = ents_len;
  } else {
    free(ents);
  }
  return true;
}

// Signs or resigns one thin 64-bit arm64 Mach-O slice. On ADHOC_SIGN_SIGNED, *out_buf is malloc'd.
static inline enum AdhocSignResult adhoc_sign_slice_ex(
    const uint8_t* slice, size_t slice_len, const char* ident_override,
    const char* team_override, const uint8_t* xml_ents_override, size_t xml_ents_override_len,
    bool allow_resign, uint8_t** out_buf, size_t* out_len) {
  *out_buf = NULL;
  *out_len = 0;
  if (slice_len < 32u) return ADHOC_SIGN_SKIPPED;

  uint32_t magic = adhoc_le32(slice);
  if (magic != ADHOC_MH_MAGIC_64) return ADHOC_SIGN_SKIPPED;

  uint32_t cputype = adhoc_le32(slice + 4);
  uint32_t filetype = adhoc_le32(slice + 12);
  uint32_t ncmds = adhoc_le32(slice + 16);
  uint32_t sizeofcmds = adhoc_le32(slice + 20);
  if (cputype != ADHOC_CPU_TYPE_ARM64) return ADHOC_SIGN_SKIPPED;
  if (filetype != ADHOC_MH_EXECUTE && filetype != ADHOC_MH_DYLIB &&
      filetype != ADHOC_MH_DYLINKER && filetype != ADHOC_MH_BUNDLE) {
    return ADHOC_SIGN_SKIPPED;
  }

  uint64_t cmds_end = 32u + (uint64_t)sizeofcmds;
  if (cmds_end > slice_len) return ADHOC_SIGN_ERROR;

  bool has_text = false, has_linkedit = false, has_signed_cs = false;
  uint64_t text_fileoff = 0, text_filesize = 0;
  uint64_t le_vmaddr = 0, le_vmsize = 0, le_fileoff = 0, le_filesize = 0;
  uint64_t le_cmd_off = 0;
  uint64_t max_vm_end_other = 0;
  uint64_t min_sect_off = UINT64_MAX;
  uint64_t max_le_end = 0;
  uint64_t empty_cs_off = 0;
  uint64_t signed_cs_cmd_off = 0;
  uint32_t old_sig_off = 0, old_sig_sz = 0;

  uint64_t off = 32u;
  for (uint32_t i = 0; i < ncmds; ++i) {
    if (off + 8u > cmds_end) return ADHOC_SIGN_ERROR;
    uint32_t cmd = adhoc_le32(slice + off);
    uint32_t cmdsize = adhoc_le32(slice + off + 4);
    if (cmdsize < 8u || (cmdsize & 3u) != 0 || off + cmdsize > cmds_end) return ADHOC_SIGN_ERROR;

    if (cmd == ADHOC_LC_CODE_SIGNATURE) {
      if (cmdsize < 16u) return ADHOC_SIGN_ERROR;
      uint32_t doff = adhoc_le32(slice + off + 8);
      uint32_t dsz = adhoc_le32(slice + off + 12);
      if (dsz > 0) {
        if (!allow_resign) return ADHOC_SIGN_SKIPPED;  // already signed
        if (has_signed_cs) return ADHOC_SIGN_ERROR;
        has_signed_cs = true;
        signed_cs_cmd_off = off;
        old_sig_off = doff;
        old_sig_sz = dsz;
      } else {
        empty_cs_off = off;
      }
    } else if (cmd == ADHOC_LC_SEGMENT_64) {
      if (cmdsize < 72u) return ADHOC_SIGN_ERROR;
      const char* segname = (const char*)(slice + off + 8);
      uint64_t vmaddr = adhoc_le64(slice + off + 24);
      uint64_t vmsize = adhoc_le64(slice + off + 32);
      uint64_t fileoff = adhoc_le64(slice + off + 40);
      uint64_t filesize = adhoc_le64(slice + off + 48);
      uint32_t nsects = adhoc_le32(slice + off + 64);
      if (72u + (uint64_t)nsects * 80u > cmdsize) return ADHOC_SIGN_ERROR;

      if (strncmp(segname, "__LINKEDIT", 16) == 0) {
        has_linkedit = true;
        le_cmd_off = off;
        le_vmaddr = vmaddr;
        le_vmsize = vmsize;
        le_fileoff = fileoff;
        le_filesize = filesize;
      } else {
        if (strncmp(segname, "__TEXT", 16) == 0) {
          has_text = true;
          text_fileoff = fileoff;
          text_filesize = filesize;
        }
        if (vmaddr > UINT64_MAX - vmsize) return ADHOC_SIGN_ERROR;
        if (vmaddr + vmsize > max_vm_end_other) max_vm_end_other = vmaddr + vmsize;
      }
      uint64_t soff = off + 72u;
      for (uint32_t s = 0; s < nsects; ++s) {
        uint32_t sect_off = adhoc_le32(slice + soff + 48);
        if (sect_off > 0 && sect_off < min_sect_off) min_sect_off = sect_off;
        soff += 80u;
      }
    } else if (cmd == ADHOC_LC_SYMTAB) {
      if (cmdsize < 24u) return ADHOC_SIGN_ERROR;
      adhoc_track_end(&max_le_end, adhoc_le32(slice + off + 8),
                      (uint64_t)adhoc_le32(slice + off + 12) * 16u);
      adhoc_track_end(&max_le_end, adhoc_le32(slice + off + 16), adhoc_le32(slice + off + 20));
    } else if (cmd == ADHOC_LC_DYSYMTAB) {
      if (cmdsize < 80u) return ADHOC_SIGN_ERROR;
      adhoc_track_end(&max_le_end, adhoc_le32(slice + off + 32), (uint64_t)adhoc_le32(slice + off + 36) * 8u);
      adhoc_track_end(&max_le_end, adhoc_le32(slice + off + 40), (uint64_t)adhoc_le32(slice + off + 44) * 56u);
      adhoc_track_end(&max_le_end, adhoc_le32(slice + off + 48), (uint64_t)adhoc_le32(slice + off + 52) * 4u);
      adhoc_track_end(&max_le_end, adhoc_le32(slice + off + 56), (uint64_t)adhoc_le32(slice + off + 60) * 4u);
      adhoc_track_end(&max_le_end, adhoc_le32(slice + off + 64), (uint64_t)adhoc_le32(slice + off + 68) * 8u);
      adhoc_track_end(&max_le_end, adhoc_le32(slice + off + 72), (uint64_t)adhoc_le32(slice + off + 76) * 8u);
    } else if (cmd == ADHOC_LC_DYLD_INFO || cmd == ADHOC_LC_DYLD_INFO_ONLY) {
      if (cmdsize < 48u) return ADHOC_SIGN_ERROR;
      for (unsigned k = 0; k < 5; ++k) {
        adhoc_track_end(&max_le_end, adhoc_le32(slice + off + 8 + k * 8u),
                        adhoc_le32(slice + off + 12 + k * 8u));
      }
    } else if (cmd == ADHOC_LC_SEGMENT_SPLIT_INFO || cmd == ADHOC_LC_FUNCTION_STARTS ||
               cmd == ADHOC_LC_DATA_IN_CODE || cmd == ADHOC_LC_DYLIB_CODE_SIGN_DRS ||
               cmd == ADHOC_LC_LINKER_OPTIMIZATION_HINT || cmd == ADHOC_LC_ATOM_INFO ||
               cmd == ADHOC_LC_DYLD_EXPORTS_TRIE || cmd == ADHOC_LC_DYLD_CHAINED_FIXUPS) {
      if (cmdsize < 16u) return ADHOC_SIGN_ERROR;
      adhoc_track_end(&max_le_end, adhoc_le32(slice + off + 8), adhoc_le32(slice + off + 12));
    }
    off += cmdsize;
  }
  if (off != cmds_end) return ADHOC_SIGN_ERROR;

  if (!has_text || !has_linkedit) return ADHOC_SIGN_ERROR;
  if (le_fileoff > slice_len || le_filesize > slice_len - le_fileoff ||
      le_fileoff + le_filesize != slice_len) {
    return ADHOC_SIGN_ERROR;
  }
  if (le_vmaddr < max_vm_end_other) return ADHOC_SIGN_ERROR;

  char extracted_ident[1024];
  char extracted_team[256];
  extracted_ident[0] = '\0';
  extracted_team[0] = '\0';
  uint8_t* extracted_ents = NULL;
  size_t extracted_ents_len = 0u;
  uint64_t stripped_len = slice_len;
  uint64_t reuse_cs_off = empty_cs_off;

  if (has_signed_cs) {
    if ((uint64_t)old_sig_off < le_fileoff || (uint64_t)old_sig_off < max_le_end ||
        (uint64_t)old_sig_off > slice_len || (uint64_t)old_sig_sz > slice_len - old_sig_off ||
        slice_len - ((uint64_t)old_sig_off + old_sig_sz) > 16u) {
      return ADHOC_SIGN_ERROR;
    }
    if (!adhoc_extract_sig_info(slice, slice_len, old_sig_off, old_sig_sz,
                                extracted_ident, sizeof(extracted_ident),
                                extracted_team, sizeof(extracted_team),
                                xml_ents_override ? NULL : &extracted_ents,
                                xml_ents_override ? NULL : &extracted_ents_len)) {
      free(extracted_ents);
      return ADHOC_SIGN_ERROR;
    }
    stripped_len = old_sig_off;
    reuse_cs_off = signed_cs_cmd_off;
  } else if (reuse_cs_off == 0) {
    if (cmds_end + 16u > slice_len || cmds_end + 16u > min_sect_off) return ADHOC_SIGN_ERROR;
    for (uint64_t i = 0; i < 16u; ++i) {
      if (slice[cmds_end + i] != 0) return ADHOC_SIGN_ERROR;
    }
  }

  enum AdhocSignResult ret = ADHOC_SIGN_ERROR;
  uint8_t* buf = NULL;

  uint64_t dataoff = adhoc_align_up(stripped_len, 16u);
  if (dataoff > UINT32_MAX || dataoff < max_le_end) goto out;

  {
    const char* ident = (ident_override && ident_override[0])
                            ? ident_override
                            : (extracted_ident[0] ? extracted_ident : "app");
    size_t ident_len = strlen(ident) + 1u;
    if (ident_len > 1024u) goto out;

    const char* team = (team_override && team_override[0])
                           ? team_override
                           : (extracted_team[0] ? extracted_team : NULL);
    size_t team_len = (team && team[0]) ? (strlen(team) + 1u) : 0u;
    if (team_len > 256u) goto out;

    const uint8_t* ents = (xml_ents_override && xml_ents_override_len > 0u)
                              ? xml_ents_override
                              : extracted_ents;
    size_t ents_len = (xml_ents_override && xml_ents_override_len > 0u)
                          ? xml_ents_override_len
                          : extracted_ents_len;
    if (ents_len > ADHOC_CS_MAX_ENTITLEMENTS_LEN) goto out;
    bool has_ents = (ents != NULL && ents_len > 0u);

    uint64_t n_code_slots_64 = (dataoff + ADHOC_PAGE_SIZE - 1u) / ADHOC_PAGE_SIZE;
    if (n_code_slots_64 > (UINT32_MAX / ADHOC_CS_HASH_SIZE)) goto out;
    uint32_t n_code_slots = (uint32_t)n_code_slots_64;

    uint32_t sb_count = has_ents ? 2u : 1u;
    uint32_t sb_hdr_size = 12u + sb_count * 8u;
    uint32_t n_special_slots = has_ents ? ADHOC_CSSLOT_ENTITLEMENTS : 0u;
    uint32_t team_offset = team_len ? (uint32_t)(ADHOC_CD_HEADER_SIZE + ident_len) : 0u;
    uint64_t spec_start = ADHOC_CD_HEADER_SIZE + ident_len + team_len;
    uint64_t cd_hash_offset_64 = spec_start + (uint64_t)n_special_slots * ADHOC_CS_HASH_SIZE;
    uint64_t cd_len_64 = cd_hash_offset_64 + (uint64_t)n_code_slots * ADHOC_CS_HASH_SIZE;
    uint64_t ent_blob_len_64 = has_ents ? (8u + (uint64_t)ents_len) : 0u;
    uint64_t sb_len_64 = (uint64_t)sb_hdr_size + cd_len_64 + ent_blob_len_64;
    uint64_t datasize_64 = adhoc_align_up(sb_len_64, 16u);
    if (datasize_64 > UINT32_MAX || dataoff > UINT64_MAX - datasize_64) goto out;

    uint32_t cd_hash_offset = (uint32_t)cd_hash_offset_64;
    uint32_t cd_len = (uint32_t)cd_len_64;
    uint32_t ent_blob_len = (uint32_t)ent_blob_len_64;
    uint32_t sb_len = (uint32_t)sb_len_64;
    uint32_t datasize = (uint32_t)datasize_64;
    uint64_t new_slice_len = dataoff + datasize;
    if (new_slice_len > SIZE_MAX) goto out;

    uint64_t new_le_filesize = new_slice_len - le_fileoff;
    uint64_t new_le_vmsize = adhoc_align_up(new_le_filesize, ADHOC_PAGE_SIZE);
    if (!allow_resign && new_le_vmsize < le_vmsize) new_le_vmsize = le_vmsize;

    buf = (uint8_t*)calloc(1, (size_t)new_slice_len);
    if (!buf) goto out;
    memcpy(buf, slice, (size_t)stripped_len);

    // Update Mach-O header, LC_CODE_SIGNATURE, and __LINKEDIT before hashing pages.
    if (reuse_cs_off != 0) {
      adhoc_put_le32(buf + reuse_cs_off + 8, (uint32_t)dataoff);
      adhoc_put_le32(buf + reuse_cs_off + 12, datasize);
    } else {
      adhoc_put_le32(buf + 16, ncmds + 1u);
      adhoc_put_le32(buf + 20, sizeofcmds + 16u);
      adhoc_put_le32(buf + cmds_end + 0, ADHOC_LC_CODE_SIGNATURE);
      adhoc_put_le32(buf + cmds_end + 4, 16u);
      adhoc_put_le32(buf + cmds_end + 8, (uint32_t)dataoff);
      adhoc_put_le32(buf + cmds_end + 12, datasize);
    }
    adhoc_put_le64(buf + le_cmd_off + 32, new_le_vmsize);
    adhoc_put_le64(buf + le_cmd_off + 48, new_le_filesize);

    // Write CS_SuperBlob + BlobIndex + CS_CodeDirectory + ident + optional team_id.
    uint8_t* sb = buf + dataoff;
    adhoc_put_be32(sb + 0, ADHOC_CSMAGIC_EMBEDDED_SIGNATURE);
    adhoc_put_be32(sb + 4, sb_len);
    adhoc_put_be32(sb + 8, sb_count);
    adhoc_put_be32(sb + 12, ADHOC_CSSLOT_CODEDIRECTORY);
    adhoc_put_be32(sb + 16, sb_hdr_size);
    if (has_ents) {
      adhoc_put_be32(sb + 20, ADHOC_CSSLOT_ENTITLEMENTS);
      adhoc_put_be32(sb + 24, sb_hdr_size + cd_len);
    }

    uint8_t* cd = sb + sb_hdr_size;
    adhoc_put_be32(cd + 0, ADHOC_CSMAGIC_CODEDIRECTORY);
    adhoc_put_be32(cd + 4, cd_len);
    adhoc_put_be32(cd + 8, ADHOC_CS_VERSION);
    adhoc_put_be32(cd + 12, ADHOC_CS_ADHOC);
    adhoc_put_be32(cd + 16, cd_hash_offset);
    adhoc_put_be32(cd + 20, ADHOC_CD_HEADER_SIZE);
    adhoc_put_be32(cd + 24, n_special_slots);
    adhoc_put_be32(cd + 28, n_code_slots);
    adhoc_put_be32(cd + 32, (uint32_t)dataoff);
    cd[36] = (uint8_t)ADHOC_CS_HASH_SIZE;
    cd[37] = (uint8_t)ADHOC_CS_HASHTYPE_SHA256;
    cd[38] = 0u;  // platform
    cd[39] = (uint8_t)ADHOC_PAGE_LOG2;
    adhoc_put_be32(cd + 40, 0u);           // spare2
    adhoc_put_be32(cd + 44, 0u);           // scatterOffset
    adhoc_put_be32(cd + 48, team_offset);  // teamOffset
    adhoc_put_be32(cd + 52, 0u);           // spare3
    adhoc_put_be64(cd + 56, 0u);           // codeLimit64
    adhoc_put_be64(cd + 64, text_fileoff);
    adhoc_put_be64(cd + 72, text_filesize);
    adhoc_put_be64(cd + 80, filetype == ADHOC_MH_EXECUTE ? ADHOC_CS_EXECSEG_MAIN_BINARY : 0u);

    memcpy(cd + ADHOC_CD_HEADER_SIZE, ident, ident_len);
    if (team_len > 0u) memcpy(cd + team_offset, team, team_len);

    if (has_ents) {
      uint8_t* eb = sb + sb_hdr_size + cd_len;
      adhoc_put_be32(eb + 0, ADHOC_CSMAGIC_EMBEDDED_ENTITLEMENTS);
      adhoc_put_be32(eb + 4, ent_blob_len);
      memcpy(eb + 8, ents, ents_len);
      // Special slot -5 (index cd_hash_offset - 5 * 32) hashes the entitlements blob including its 8B header.
      adhoc_sha256(eb, ent_blob_len, cd + cd_hash_offset - ADHOC_CSSLOT_ENTITLEMENTS * ADHOC_CS_HASH_SIZE);
    }

    // Hash each 16 KiB page of [0, dataoff).
    uint8_t* hash_dst = cd + cd_hash_offset;
    for (uint32_t i = 0; i < n_code_slots; ++i) {
      uint64_t start = (uint64_t)i * ADHOC_PAGE_SIZE;
      size_t chunk = (size_t)((dataoff - start) < ADHOC_PAGE_SIZE ? (dataoff - start) : ADHOC_PAGE_SIZE);
      adhoc_sha256(buf + start, chunk, hash_dst + (size_t)i * ADHOC_CS_HASH_SIZE);
    }

    *out_buf = buf;
    *out_len = (size_t)new_slice_len;
    buf = NULL;
    ret = ADHOC_SIGN_SIGNED;
  }

out:
  free(buf);
  free(extracted_ents);
  return ret;
}

// Signs one unsigned thin 64-bit arm64 Mach-O slice. On ADHOC_SIGN_SIGNED, *out_buf is malloc'd.
static inline enum AdhocSignResult adhoc_sign_slice(const uint8_t* slice, size_t slice_len,
                                                    const char* identifier, uint8_t** out_buf,
                                                    size_t* out_len) {
  return adhoc_sign_slice_ex(slice, slice_len, identifier, NULL, NULL, 0u, false, out_buf, out_len);
}

// Signs or resigns an in-memory thin or fat Mach-O buffer. On ADHOC_SIGN_SIGNED, *out_buf is malloc'd.
static inline enum AdhocSignResult adhoc_sign_buffer_ex(
    const uint8_t* data, size_t len, const char* ident_override, const char* team_override,
    const uint8_t* xml_ents_override, size_t xml_ents_override_len, bool allow_resign,
    uint8_t** out_buf, size_t* out_len) {
  *out_buf = NULL;
  *out_len = 0;
  if (len < 32u) return ADHOC_SIGN_SKIPPED;

  if (adhoc_le32(data) == ADHOC_MH_MAGIC_64) {
    return adhoc_sign_slice_ex(data, len, ident_override, team_override,
                               xml_ents_override, xml_ents_override_len, allow_resign,
                               out_buf, out_len);
  }
  if (adhoc_be32(data) != ADHOC_FAT_MAGIC_BE) return ADHOC_SIGN_SKIPPED;

  uint32_t nfat = adhoc_be32(data + 4);
  if (nfat == 0 || nfat > 32u) return ADHOC_SIGN_SKIPPED;  // also rejects Java .class files
  uint64_t hdr_end = 8u + (uint64_t)nfat * 20u;
  if (hdr_end > len) return ADHOC_SIGN_SKIPPED;

  struct {
    uint32_t cputype;
    uint32_t cpusubtype;
    uint32_t offset;
    uint32_t size;
    uint32_t align;
    uint8_t* signed_buf;
    size_t signed_len;
  } slices[32];
  memset(slices, 0, sizeof slices);

  bool any_signed = false;
  enum AdhocSignResult res = ADHOC_SIGN_SKIPPED;
  uint64_t cursor = hdr_end;
  uint32_t new_off[32];
  uint32_t new_sz[32];
  uint8_t* fat = NULL;

  for (uint32_t i = 0; i < nfat; ++i) {
    const uint8_t* a = data + 8u + (size_t)i * 20u;
    slices[i].cputype = adhoc_be32(a + 0);
    slices[i].cpusubtype = adhoc_be32(a + 4);
    slices[i].offset = adhoc_be32(a + 8);
    slices[i].size = adhoc_be32(a + 12);
    slices[i].align = adhoc_be32(a + 16);
    if (slices[i].align > 20u || slices[i].offset < hdr_end || slices[i].offset > len ||
        slices[i].size > len - slices[i].offset) {
      res = ADHOC_SIGN_SKIPPED;
      goto cleanup;
    }
  }

  for (uint32_t i = 0; i < nfat; ++i) {
    if (slices[i].cputype != ADHOC_CPU_TYPE_ARM64) continue;
    enum AdhocSignResult sr = adhoc_sign_slice_ex(
        data + slices[i].offset, slices[i].size, ident_override, team_override,
        xml_ents_override, xml_ents_override_len, allow_resign,
        &slices[i].signed_buf, &slices[i].signed_len);
    if (sr == ADHOC_SIGN_ERROR) {
      res = ADHOC_SIGN_ERROR;
      goto cleanup;
    }
    if (sr == ADHOC_SIGN_SIGNED) any_signed = true;
  }

  if (!any_signed) {
    res = ADHOC_SIGN_SKIPPED;
    goto cleanup;
  }

  for (uint32_t i = 0; i < nfat; ++i) {
    uint64_t al = 1ULL << slices[i].align;
    cursor = adhoc_align_up(cursor, al);
    size_t slen = slices[i].signed_buf ? slices[i].signed_len : (size_t)slices[i].size;
    if (cursor > UINT32_MAX || slen > UINT32_MAX || cursor + slen > UINT32_MAX) {
      res = ADHOC_SIGN_ERROR;
      goto cleanup;
    }
    new_off[i] = (uint32_t)cursor;
    new_sz[i] = (uint32_t)slen;
    cursor += slen;
  }

  if (cursor > SIZE_MAX) {
    res = ADHOC_SIGN_ERROR;
    goto cleanup;
  }
  fat = (uint8_t*)calloc(1, (size_t)cursor);
  if (!fat) {
    res = ADHOC_SIGN_ERROR;
    goto cleanup;
  }
  adhoc_put_be32(fat + 0, ADHOC_FAT_MAGIC_BE);
  adhoc_put_be32(fat + 4, nfat);
  for (uint32_t i = 0; i < nfat; ++i) {
    uint8_t* a = fat + 8u + (size_t)i * 20u;
    adhoc_put_be32(a + 0, slices[i].cputype);
    adhoc_put_be32(a + 4, slices[i].cpusubtype);
    adhoc_put_be32(a + 8, new_off[i]);
    adhoc_put_be32(a + 12, new_sz[i]);
    adhoc_put_be32(a + 16, slices[i].align);
    const uint8_t* src = slices[i].signed_buf ? slices[i].signed_buf : (data + slices[i].offset);
    memcpy(fat + new_off[i], src, new_sz[i]);
  }

  *out_buf = fat;
  *out_len = (size_t)cursor;
  res = ADHOC_SIGN_SIGNED;

cleanup:
  for (uint32_t i = 0; i < nfat; ++i) free(slices[i].signed_buf);
  return res;
}

// Signs an in-memory thin or fat Mach-O buffer. On ADHOC_SIGN_SIGNED, *out_buf is malloc'd.
static inline enum AdhocSignResult adhoc_sign_buffer(const uint8_t* data, size_t len,
                                                     const char* identifier, uint8_t** out_buf,
                                                     size_t* out_len) {
  return adhoc_sign_buffer_ex(data, len, identifier, NULL, NULL, 0u, false, out_buf, out_len);
}

static inline enum AdhocSignResult adhoc_resign_buffer(const uint8_t* data, size_t len,
                                                       const char* ident_override,
                                                       const char* team_override,
                                                       uint8_t** out_buf, size_t* out_len) {
  return adhoc_sign_buffer_ex(data, len, ident_override, team_override, NULL, 0u, true,
                              out_buf, out_len);
}

static inline bool adhoc_write_all(int fd, const uint8_t* buf, size_t len) {
  size_t done = 0;
  while (done < len) {
    ssize_t n = write(fd, buf + done, len - done);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (n == 0) return false;
    done += (size_t)n;
  }
  return true;
}

static inline bool adhoc_read_all(int fd, uint8_t* buf, size_t len) {
  size_t done = 0;
  while (done < len) {
    ssize_t n = read(fd, buf + done, len - done);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (n == 0) return false;
    done += (size_t)n;
  }
  return true;
}

static inline enum AdhocSignResult adhoc_sign_file_ex(
    const char* path, const char* ident_override, const char* team_override,
    const uint8_t* xml_ents_override, size_t xml_ents_override_len, bool allow_resign) {
  struct stat st;
  if (lstat(path, &st) != 0) return ADHOC_SIGN_ERROR;
  if (!S_ISREG(st.st_mode) || st.st_size < 32) return ADHOC_SIGN_SKIPPED;
  if ((uint64_t)st.st_size > (1ULL << 30)) return ADHOC_SIGN_SKIPPED;  // > 1 GiB

  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return ADHOC_SIGN_ERROR;

  uint8_t magic_bytes[4];
  if (!adhoc_read_all(fd, magic_bytes, 4u)) {
    close(fd);
    return ADHOC_SIGN_ERROR;
  }
  if (adhoc_le32(magic_bytes) != ADHOC_MH_MAGIC_64 &&
      adhoc_be32(magic_bytes) != ADHOC_FAT_MAGIC_BE) {
    close(fd);
    return ADHOC_SIGN_SKIPPED;
  }

  size_t fsize = (size_t)st.st_size;
  uint8_t* raw = (uint8_t*)malloc(fsize);
  if (!raw) {
    close(fd);
    return ADHOC_SIGN_ERROR;
  }
  memcpy(raw, magic_bytes, 4u);
  if (!adhoc_read_all(fd, raw + 4u, fsize - 4u)) {
    free(raw);
    close(fd);
    return ADHOC_SIGN_ERROR;
  }
  close(fd);

  uint8_t* out = NULL;
  size_t out_len = 0;
  enum AdhocSignResult res = adhoc_sign_buffer_ex(
      raw, fsize, ident_override, team_override, xml_ents_override, xml_ents_override_len,
      allow_resign, &out, &out_len);
  free(raw);
  if (res != ADHOC_SIGN_SIGNED) return res;

  const char* slash = strrchr(path, '/');
  size_t dir_len = slash ? (size_t)(slash - path + 1) : 0u;
  const char tmpl_name[] = ".idroid-sign.XXXXXX";
  char* tmp = (char*)malloc(dir_len + sizeof tmpl_name);
  if (!tmp) {
    free(out);
    return ADHOC_SIGN_ERROR;
  }
  if (dir_len > 0) memcpy(tmp, path, dir_len);
  memcpy(tmp + dir_len, tmpl_name, sizeof tmpl_name);

  mode_t mode = (st.st_mode & 07777u) ? (st.st_mode & 07777u) : 0755u;
  int wfd = mkstemp(tmp);
  if (wfd < 0) {
    free(out);
    free(tmp);
    return ADHOC_SIGN_ERROR;
  }
  (void)fcntl(wfd, F_SETFD, FD_CLOEXEC);
  bool ok = adhoc_write_all(wfd, out, out_len) && fchmod(wfd, mode) == 0;
  if (close(wfd) != 0) ok = false;
  free(out);

  if (ok && rename(tmp, path) != 0) ok = false;
  if (!ok) unlink(tmp);
  free(tmp);
  return ok ? ADHOC_SIGN_SIGNED : ADHOC_SIGN_ERROR;
}

// Ad-hoc signs `path` in place (via atomic temp file + rename) if it is an unsigned arm64
// thin or fat Mach-O regular file. Non-Mach-O files, symlinks, and already-signed binaries
// return ADHOC_SIGN_SKIPPED without modifying the file.
static inline enum AdhocSignResult adhoc_sign_file(const char* path, const char* identifier) {
  return adhoc_sign_file_ex(path, identifier, NULL, NULL, 0u, false);
}

// Strips any existing LC_CODE_SIGNATURE on an arm64 thin or fat Mach-O, extracts and preserves
// XML entitlements (CSSLOT_ENTITLEMENTS), identifier, and TeamIdentifier (unless overridden),
// and writes a fresh ad-hoc CodeDirectory v0x20400 signature in place.
static inline enum AdhocSignResult adhoc_resign_file(const char* path, const char* ident_override,
                                                     const char* team_override) {
  return adhoc_sign_file_ex(path, ident_override, team_override, NULL, 0u, true);
}

static inline enum AdhocSignResult adhoc_resign_with_entitlements(
    const char* path, const char* ident_override, const char* team_override,
    const uint8_t* xml_ents, size_t xml_ents_len) {
  return adhoc_sign_file_ex(path, ident_override, team_override, xml_ents, xml_ents_len, true);
}

#ifdef __cplusplus
}
#endif

#endif  // IDROID_ADHOC_SIGN_H
