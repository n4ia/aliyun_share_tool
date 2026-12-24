#include "common.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <limits>

namespace jp {

namespace {

std::uint16_t load_u16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>(p[0]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

std::uint32_t load_u32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t load_u64(const std::uint8_t* p) {
    return static_cast<std::uint64_t>(load_u32(p)) |
           (static_cast<std::uint64_t>(load_u32(p + 4)) << 32);
}

void store_u16(std::uint8_t* p, std::uint16_t value) {
    p[0] = static_cast<std::uint8_t>(value & 0xFF);
    p[1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
}

void store_u32(std::uint8_t* p, std::uint32_t value) {
    p[0] = static_cast<std::uint8_t>(value & 0xFF);
    p[1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    p[2] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
    p[3] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
}

void store_u64(std::uint8_t* p, std::uint64_t value) {
    store_u32(p, static_cast<std::uint32_t>(value & 0xFFFFFFFFULL));
    store_u32(p + 4, static_cast<std::uint32_t>(value >> 32));
}

inline std::uint32_t rotr(std::uint32_t value, unsigned shift) {
    return (value >> shift) | (value << (32 - shift));
}

inline std::uint32_t choose(std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    return (x & y) ^ (~x & z);
}

inline std::uint32_t majority(std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    return (x & y) ^ (x & z) ^ (y & z);
}

inline std::uint32_t big_sigma0(std::uint32_t x) {
    return rotr(x, 2) ^ rotr(x, 13) ^ rotr(x, 22);
}

inline std::uint32_t big_sigma1(std::uint32_t x) {
    return rotr(x, 6) ^ rotr(x, 11) ^ rotr(x, 25);
}

inline std::uint32_t small_sigma0(std::uint32_t x) {
    return rotr(x, 7) ^ rotr(x, 18) ^ (x >> 3);
}

inline std::uint32_t small_sigma1(std::uint32_t x) {
    return rotr(x, 17) ^ rotr(x, 19) ^ (x >> 10);
}

inline bool is_continuation(std::uint8_t b) {
    return (b & 0xC0) == 0x80;
}

std::string ascii_upper(std::string value) {
    for (char& c : value) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return value;
}

}  // namespace

// ---------------------------------------------------------------------------
// Footer
// ---------------------------------------------------------------------------

std::array<std::uint8_t, kFooterSize> encode_footer(const Footer& footer) {
    std::array<std::uint8_t, kFooterSize> bytes{};
    std::memcpy(bytes.data(), kFooterMagic.data(), kFooterMagic.size());
    store_u16(bytes.data() + 16, footer.version);
    store_u16(bytes.data() + 18, footer.flags);
    store_u32(bytes.data() + 20, footer.name_len);
    store_u64(bytes.data() + 24, footer.payload_size);
    store_u64(bytes.data() + 32, footer.payload_offset);
    std::memcpy(bytes.data() + 40, footer.sha256.data(), footer.sha256.size());

    const std::uint32_t checksum = crc32(bytes.data(), kFooterCrcOffset);
    store_u32(bytes.data() + kFooterCrcOffset, checksum);
    return bytes;
}

bool decode_footer(const std::uint8_t* bytes, std::size_t size, Footer& out,
                   std::string& error) {
    if (size != kFooterSize) {
        error = "footer size mismatch";
        return false;
    }
    if (std::memcmp(bytes, kFooterMagic.data(), kFooterMagic.size()) != 0) {
        error = "not a JPGPACK file (footer magic not found)";
        return false;
    }

    const std::uint32_t expected_crc = load_u32(bytes + kFooterCrcOffset);
    const std::uint32_t actual_crc = crc32(bytes, kFooterCrcOffset);
    if (expected_crc != actual_crc) {
        error = "footer checksum mismatch (container is damaged)";
        return false;
    }

    Footer footer;
    footer.version = load_u16(bytes + 16);
    footer.flags = load_u16(bytes + 18);
    footer.name_len = load_u32(bytes + 20);
    footer.payload_size = load_u64(bytes + 24);
    footer.payload_offset = load_u64(bytes + 32);
    std::memcpy(footer.sha256.data(), bytes + 40, footer.sha256.size());

    if (footer.version != kFormatVersion) {
        error = "unsupported container version " + std::to_string(footer.version);
        return false;
    }
    const std::uint16_t known_flags = kFlagSha256;
    if ((footer.flags & ~known_flags) != 0) {
        error = "container uses unsupported feature flags";
        return false;
    }
    if (footer.name_len > kMaxNameBytes) {
        error = "stored file name is too long";
        return false;
    }
    for (std::size_t i = 76; i < kFooterSize; ++i) {
        if (bytes[i] != 0) {
            error = "reserved footer bytes are not zero";
            return false;
        }
    }

    out = footer;
    error.clear();
    return true;
}

// ---------------------------------------------------------------------------
// SHA-256
// ---------------------------------------------------------------------------

Sha256::Sha256()
    : state_{0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
             0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U} {}

void Sha256::transform(const std::uint8_t block[64]) {
    static constexpr std::uint32_t kRoundConstants[64] = {
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
        0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
        0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
        0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
        0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
        0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
        0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
        0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
        0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
        0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
        0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
        0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
        0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
        0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
        0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
        0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
    };

    std::uint32_t w[64]{};
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
               (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
               (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
               static_cast<std::uint32_t>(block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        w[i] = small_sigma1(w[i - 2]) + w[i - 7] + small_sigma0(w[i - 15]) +
               w[i - 16];
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (int i = 0; i < 64; ++i) {
        const std::uint32_t temp1 =
            h + big_sigma1(e) + choose(e, f, g) + kRoundConstants[i] + w[i];
        const std::uint32_t temp2 = big_sigma0(a) + majority(a, b, c);
        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
}

void Sha256::update(const void* data, std::size_t size) {
    if (finished_) {
        throw std::logic_error("Sha256::update called after finish");
    }

    const auto* input = static_cast<const std::uint8_t*>(data);
    bit_length_ += static_cast<std::uint64_t>(size) * 8U;

    if (buffer_len_ > 0) {
        const std::size_t needed = 64 - buffer_len_;
        if (size < needed) {
            std::memcpy(buffer_.data() + buffer_len_, input, size);
            buffer_len_ += size;
            return;
        }
        std::memcpy(buffer_.data() + buffer_len_, input, needed);
        transform(buffer_.data());
        input += needed;
        size -= needed;
        buffer_len_ = 0;
    }

    while (size >= 64) {
        transform(input);
        input += 64;
        size -= 64;
    }
    if (size > 0) {
        std::memcpy(buffer_.data(), input, size);
        buffer_len_ = size;
    }
}

std::array<std::uint8_t, 32> Sha256::finish() {
    if (finished_) {
        return digest_;
    }

    const std::uint64_t bits = bit_length_;
    buffer_[buffer_len_++] = 0x80;

    if (buffer_len_ > 56) {
        while (buffer_len_ < 64) {
            buffer_[buffer_len_++] = 0;
        }
        transform(buffer_.data());
        buffer_len_ = 0;
    }
    while (buffer_len_ < 56) {
        buffer_[buffer_len_++] = 0;
    }
    for (int i = 7; i >= 0; --i) {
        buffer_[buffer_len_++] =
            static_cast<std::uint8_t>((bits >> (i * 8)) & 0xFF);
    }
    transform(buffer_.data());

    for (std::size_t i = 0; i < state_.size(); ++i) {
        digest_[i * 4] = static_cast<std::uint8_t>(state_[i] >> 24);
        digest_[i * 4 + 1] = static_cast<std::uint8_t>(state_[i] >> 16);
        digest_[i * 4 + 2] = static_cast<std::uint8_t>(state_[i] >> 8);
        digest_[i * 4 + 3] = static_cast<std::uint8_t>(state_[i]);
    }
    finished_ = true;
    return digest_;
}

std::array<std::uint8_t, 32> Sha256::digest(const void* data, std::size_t size) {
    Sha256 hasher;
    hasher.update(data, size);
    return hasher.finish();
}

// ---------------------------------------------------------------------------
// CRC-32 (IEEE)
// ---------------------------------------------------------------------------

std::uint32_t crc32(const std::uint8_t* data, std::size_t size) {
    std::uint32_t crc = 0xFFFFFFFFU;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xEDB88320U & (0U - (crc & 1U)));
        }
    }
    return crc ^ 0xFFFFFFFFU;
}

// ---------------------------------------------------------------------------
// Formatting and validation helpers
// ---------------------------------------------------------------------------

std::string hex_encode(const std::uint8_t* data, std::size_t size) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string result;
    result.resize(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        result[i * 2] = kHex[data[i] >> 4];
        result[i * 2 + 1] = kHex[data[i] & 0x0F];
    }
    return result;
}

std::string format_bytes(std::uint64_t bytes) {
    static constexpr const char* kUnits[] = {"B", "KiB", "MiB", "GiB",
                                             "TiB", "PiB", "EiB"};
    if (bytes < 1024) {
        return std::to_string(bytes) + " B";
    }
    double value = static_cast<double>(bytes);
    std::size_t unit = 0;
    while (value >= 1024.0 && unit + 1 < sizeof(kUnits) / sizeof(kUnits[0])) {
        value /= 1024.0;
        ++unit;
    }
    char buffer[64]{};
    std::snprintf(buffer, sizeof(buffer), "%.2f %s", value, kUnits[unit]);
    return buffer;
}

std::string format_rate(double bytes_per_second) {
    if (!(bytes_per_second > 0.0)) {
        return "0 B/s";
    }
    return format_bytes(static_cast<std::uint64_t>(bytes_per_second)) + "/s";
}

bool is_valid_utf8(std::string_view text) {
    std::size_t i = 0;
    const std::size_t n = text.size();
    while (i < n) {
        const auto c = static_cast<std::uint8_t>(text[i]);
        if (c < 0x80) {
            i += 1;
            continue;
        }
        std::size_t extra = 0;
        std::uint32_t value = 0;
        std::uint32_t minimum = 0;
        if (c >= 0xC2 && c <= 0xDF) {
            extra = 1;
            value = c & 0x1F;
            minimum = 0x80;
        } else if (c >= 0xE0 && c <= 0xEF) {
            extra = 2;
            value = c & 0x0F;
            minimum = 0x800;
        } else if (c >= 0xF0 && c <= 0xF4) {
            extra = 3;
            value = c & 0x07;
            minimum = 0x10000;
        } else {
            return false;
        }
        if (n - i <= extra) {
            return false;
        }
        for (std::size_t k = 1; k <= extra; ++k) {
            const auto next = static_cast<std::uint8_t>(text[i + k]);
            if (!is_continuation(next)) {
                return false;
            }
            value = (value << 6) | (next & 0x3F);
        }
        if (value < minimum || value > 0x10FFFF ||
            (value >= 0xD800 && value <= 0xDFFF)) {
            return false;
        }
        i += extra + 1;
    }
    return true;
}

bool is_safe_leaf_name(const std::string& utf8_name) {
    if (utf8_name.empty() || utf8_name.size() > kMaxNameBytes ||
        !is_valid_utf8(utf8_name)) {
        return false;
    }
    if (utf8_name == "." || utf8_name == "..") {
        return false;
    }

    for (unsigned char ch : utf8_name) {
        if (ch < 0x20 || ch == 0x7F) {
            return false;
        }
        if (ch == '/' || ch == '\\') {
            return false;
        }
    }

#ifdef _WIN32
    static constexpr char kForbidden[] = "<>:\"|?*";
    for (unsigned char ch : utf8_name) {
        if (std::strchr(kForbidden, static_cast<int>(ch)) != nullptr) {
            return false;
        }
    }

    const char last = utf8_name.back();
    if (last == ' ' || last == '.') {
        return false;
    }

    const std::size_t dot = utf8_name.find('.');
    std::string base = utf8_name.substr(0, dot);
    while (!base.empty() && base.back() == ' ') {
        base.pop_back();
    }
    base = ascii_upper(base);

    if (base == "CON" || base == "PRN" || base == "AUX" || base == "NUL" ||
        base == "CONIN$" || base == "CONOUT$") {
        return false;
    }
    if (base.size() == 4 &&
        (base.compare(0, 3, "COM") == 0 || base.compare(0, 3, "LPT") == 0) &&
        base[3] >= '1' && base[3] <= '9') {
        return false;
    }
#endif

    return true;
}

}  // namespace jp
