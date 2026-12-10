#include "sha256.h"

#include <openssl/evp.h>

#include <iostream>
#include <utility>

namespace {
constexpr char kHexDigits[] = "0123456789abcdef";
} // namespace

Sha256::Sha256() : ctx_(EVP_MD_CTX_new()) {
    reset();
}

Sha256::~Sha256() {
    if (ctx_ != nullptr) {
        EVP_MD_CTX_free(ctx_);
        ctx_ = nullptr;
    }
}

Sha256::Sha256(Sha256&& other) noexcept
    : ctx_(other.ctx_),
      usable_(other.usable_),
      finished_(other.finished_),
      hex_(std::move(other.hex_)) {
    other.ctx_      = nullptr;   // 所有权已转移，源对象析构时不能再 free
    other.usable_   = false;
    other.finished_ = true;      // 源对象自此不接受 update
}

Sha256& Sha256::operator=(Sha256&& other) noexcept {
    if (this != &other) {
        if (ctx_ != nullptr) {
            EVP_MD_CTX_free(ctx_);
        }
        ctx_      = other.ctx_;
        usable_   = other.usable_;
        finished_ = other.finished_;
        hex_      = std::move(other.hex_);

        other.ctx_      = nullptr;
        other.usable_   = false;
        other.finished_ = true;
    }
    return *this;
}

void Sha256::reset() {
    finished_ = false;
    hex_.clear();
    // EVP_DigestInit_ex 可重复调用，内部会重置到初始状态。
    usable_ = (ctx_ != nullptr) &&
              (EVP_DigestInit_ex(ctx_, EVP_sha256(), nullptr) == 1);
    if (!usable_) {
        std::cerr << "[sha256] OpenSSL digest init failed" << std::endl;
    }
}

void Sha256::update(const uint8_t* data, std::size_t len) {
    if (len == 0) {
        return;
    }
    if (!usable_ || finished_) {
        return;
    }
    if (EVP_DigestUpdate(ctx_, data, len) != 1) {
        usable_ = false;
        std::cerr << "[sha256] OpenSSL digest update failed" << std::endl;
    }
}

void Sha256::update(const char* data, std::size_t len) {
    update(reinterpret_cast<const uint8_t*>(data), len);
}

std::string Sha256::final_hex() {
    if (finished_) {
        return hex_;
    }
    if (!usable_) {
        return {};
    }

    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digest_len = 0;
    if (EVP_DigestFinal_ex(ctx_, digest, &digest_len) != 1) {
        usable_ = false;
        std::cerr << "[sha256] OpenSSL digest final failed" << std::endl;
        return {};
    }

    hex_.resize(static_cast<std::size_t>(digest_len) * 2);
    for (unsigned int i = 0; i < digest_len; ++i) {
        hex_[2 * i]     = kHexDigits[(digest[i] >> 4) & 0x0F];
        hex_[2 * i + 1] = kHexDigits[digest[i] & 0x0F];
    }
    finished_ = true;
    return hex_;
}
