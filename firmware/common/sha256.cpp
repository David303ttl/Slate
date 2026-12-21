/* SPDX-FileCopyrightText: 2026 Pawel Marczak
 * SPDX-License-Identifier: GPL-3.0-only
 */
#include "sha256.h"
#include "byte_order.h"
#include "word_size.h"
#include <limits.h>
namespace slate {
namespace {
// Original implementation of FIPS 180-4 sections 4.2.2, 5.1.1 and 6.2.

constexpr uint32_t schedule_words = 64;
constexpr uint32_t input_words = sha256_block_bytes / word_bytes;
constexpr uint32_t length_bytes = sizeof(uint64_t);
constexpr uint32_t length_offset = sha256_block_bytes - length_bytes;
constexpr uint8_t padding_marker = 0x80;
constexpr uint32_t sigma0_a = 2, sigma0_b = 13, sigma0_c = 22;
constexpr uint32_t sigma1_a = 6, sigma1_b = 11, sigma1_c = 25;
constexpr uint32_t small0_a = 7, small0_b = 18, small0_c = 3;
constexpr uint32_t small1_a = 17, small1_b = 19, small1_c = 10;
constexpr uint32_t schedule_near = 2, schedule_mid = 7, schedule_far = 15;
constexpr uint32_t state_a = 0, state_b = 1, state_c = 2, state_d = 3;
constexpr uint32_t state_e = 4, state_f = 5, state_g = 6, state_h = 7;
constexpr uint32_t initial_hash[sha256_word_count] = {
 0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
constexpr uint32_t round_constants[schedule_words] = {
 0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
 0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
 0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
 0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
 0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
 0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
 0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
 0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
uint32_t rotate(uint32_t value, uint32_t bits) { return (value >> bits) | (value << (word_bits-bits)); }
void compress(Sha256& c) {
 uint32_t w[schedule_words];
 for (uint32_t i=0;i<input_words;++i) w[i]=slate::be32(c.block+i*word_bytes);
 for (uint32_t i=input_words;i<schedule_words;++i) {
  const uint32_t x=w[i-schedule_far], y=w[i-schedule_near];
  w[i]=(rotate(x,small0_a)^rotate(x,small0_b)^(x>>small0_c))+w[i-input_words]+w[i-schedule_mid]+(rotate(y,small1_a)^rotate(y,small1_b)^(y>>small1_c));
 }
 uint32_t a=c.state[state_a],b=c.state[state_b],d=c.state[state_d],e=c.state[state_e];
 uint32_t f=c.state[state_f],g=c.state[state_g],h=c.state[state_h],cc=c.state[state_c];
 for (uint32_t i=0;i<schedule_words;++i) {
  const uint32_t t=h+(rotate(e,sigma1_a)^rotate(e,sigma1_b)^rotate(e,sigma1_c))+((e&f)^(~e&g))+round_constants[i]+w[i];
  const uint32_t u=(rotate(a,sigma0_a)^rotate(a,sigma0_b)^rotate(a,sigma0_c))+((a&b)^(a&cc)^(b&cc));
  h=g;g=f;f=e;e=d+t;d=cc;cc=b;b=a;a=t+u;
 }
 c.state[state_a]+=a;c.state[state_b]+=b;c.state[state_c]+=cc;c.state[state_d]+=d;
 c.state[state_e]+=e;c.state[state_f]+=f;c.state[state_g]+=g;c.state[state_h]+=h;
}
}
void sha256_init(Sha256& c) {
 for (uint32_t i=0;i<sha256_word_count;++i) c.state[i]=initial_hash[i];
 c.bytes=0;c.used=0;
}
void sha256_update(Sha256& c,const uint8_t* input,uint32_t bytes) {
 c.bytes+=bytes;
 for (uint32_t i=0;i<bytes;++i) {
  c.block[c.used++]=input[i];
  if (c.used==sha256_block_bytes) { compress(c);c.used=0; }
 }
}
void sha256_finish(Sha256& c,uint8_t* digest) {
 const uint64_t bits=c.bytes*CHAR_BIT;
 c.block[c.used++]=padding_marker;
 if (c.used>length_offset) {
  while(c.used<sha256_block_bytes) c.block[c.used++]=0;
  compress(c);c.used=0;
 }
 while(c.used<length_offset) c.block[c.used++]=0;
 for(uint32_t i=0;i<length_bytes;++i) c.block[length_offset+i]=static_cast<uint8_t>(bits>>((length_bytes-1-i)*CHAR_BIT));
 compress(c);
 for(uint32_t i=0;i<sha256_digest_bytes/word_bytes;++i) slate::store_be32(digest+i*word_bytes,c.state[i]);
 c.used=0;
}
}
