// The Secret Service's session: dh-ietf1024-sha256-aes128-cbc-pkcs7.
#pragma once
#include "base/base.h"
void dh_power(u8 out[128], const u8 base[128], const u8 exponent[128]); // big-endian
void dh_start(u8 secret[128], u8 public[128]);
bool dh_finish(u8 key[16], const u8 secret[128], const u8 *peer, size_t n); // false: a public key that must be refused
void cbc_seal(const u8 key[16], const u8 iv[16], const void *text, size_t n, Buf *out);
bool cbc_open(const u8 key[16], const u8 iv[16], const u8 *p, size_t n, Buf *out);
