// SPDX-License-Identifier: MIT
// Shim for the OpenSSL EVP calls in Cemu's FetchShader.cpp. They only feed
// the Vulkan pipeline hash of a fetch shader, which the offline translator
// never uses, so this is a 64-bit FNV-1a spread over the digest — NOT SHA-1.
#pragma once
#include <openssl/sha.h>
struct EVP_MD_CTX { uint64 h; };
struct EVP_MD {};
inline EVP_MD_CTX* EVP_MD_CTX_new() { return new EVP_MD_CTX{0xcbf29ce484222325ull}; }
inline void EVP_MD_CTX_free(EVP_MD_CTX* c) { delete c; }
inline const EVP_MD* EVP_sha1() { static EVP_MD md; return &md; }
inline int EVP_DigestInit(EVP_MD_CTX* c, const EVP_MD*) { c->h = 0xcbf29ce484222325ull; return 1; }
inline int EVP_DigestUpdate(EVP_MD_CTX* c, const void* d, size_t n) {
    for (size_t i = 0; i < n; ++i) c->h = (c->h ^ static_cast<const uint8*>(d)[i]) * 0x100000001b3ull;
    return 1;
}
inline int EVP_DigestFinal_ex(EVP_MD_CTX* c, unsigned char* out, unsigned int*) {
    for (int i = 0; i < SHA_DIGEST_LENGTH; ++i) out[i] = uint8(c->h >> ((i % 8) * 8));
    return 1;
}
