/*
 * Checking an Ed25519 signature (RFC 8032), and SHA-512.
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace ppj {

/* True if `signature` is `public_key`'s signature of the message. */
bool ed25519_verify(const uint8_t signature[64], const uint8_t* message, size_t length,
                    const uint8_t public_key[32]);

void sha512(const uint8_t* data, size_t length, uint8_t out[64]);

}  // namespace ppj
