#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

// OpenSSL EVP 实现的 SHA-256（支持增量 update）。
// 用法：
//   Sha256 h;
//   h.update(chunk0, n0);
//   h.update(chunk1, n1);
//   std::string hex = h.final_hex();   // 64 位小写十六进制
//
// 说明：
//   - 底层走 EVP_sha256()，由 OpenSSL 选择最优实现（x86 SHA 扩展 / ARMv8
//     crypto 扩展等），不再维护手写压缩函数。
//   - final_hex() 幂等：重复调用返回同一结果；调用后对象不可再 update，
//     需要重算请先 reset()。
//   - 失败（EVP 初始化/更新/收尾出错）时 final_hex() 返回空串，调用方需把
//     空串当作「哈希计算失败」而不是「内容不匹配」处理。
//   - 内部持有 EVP_MD_CTX，禁止拷贝（避免同一 ctx 被 double free）；
//     允许移动（UploadCtx 等载体需要放进容器/转移所有权）。
class Sha256 {
public:
    Sha256();
    ~Sha256();

    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;

    // 移动后源对象不再持有 ctx，且不再接受 update/final_hex。
    Sha256(Sha256&& other) noexcept;
    Sha256& operator=(Sha256&& other) noexcept;

    void reset();
    void update(const uint8_t* data, std::size_t len);
    void update(const char* data, std::size_t len);
    std::string final_hex();

private:
    // OpenSSL 的 EVP_MD_CTX 在 evp.h 中定义为
    //   typedef struct evp_md_ctx_st EVP_MD_CTX;
    // 这里只前置声明该结构体，避免把 OpenSSL 头文件传染给所有包含者。
    struct evp_md_ctx_st* ctx_ = nullptr;
    bool         usable_   = false;   // ctx 可用且已初始化
    bool         finished_ = false;   // 已经计算过摘要
    std::string  hex_;                // final_hex() 的结果缓存
};
