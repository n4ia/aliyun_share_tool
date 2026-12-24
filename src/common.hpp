#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace jp {

inline constexpr char kToolVersion[] = "1.0.0";

// ---------------------------------------------------------------------------
// On-disk container constants
// ---------------------------------------------------------------------------
//
// A packed file is laid out as:
//
//   [valid cover JPEG, ending in FFD9][raw source bytes][stored file name][footer]
//
// All integers in the footer are little-endian. The footer is fixed-size so a
// reader can find it by seeking to (file_size - 96). `payload_offset` is the
// absolute offset of the raw source bytes. Keeping the footer fixed-size and
// storing the name immediately before it means arbitrarily long file names do
// not complicate locating the footer.
//
// Footer (96 bytes):
//   0  16  magic "ALIJPACK\r\n\x1A\n" + zero padding
//   16  2  format version (1)
//   18  2  flags (bit 0: SHA-256 present)
//   20  4  name length in bytes (UTF-8)
//   24  8  payload length in bytes
//   32  8  payload offset in bytes
//   40 32  SHA-256 of the payload (all zero when absent)
//   72  4  CRC-32 of footer bytes [0, 72)
//   76 20  reserved, zero

inline constexpr std::uint16_t kFormatVersion = 1;
inline constexpr std::uint16_t kFlagSha256 = 0x0001;
inline constexpr std::size_t kFooterSize = 96;
inline constexpr std::size_t kFooterCrcOffset = 72;
inline constexpr std::uint32_t kMaxNameBytes = 32 * 1024;
inline constexpr std::size_t kCopyChunkSize = 4 * 1024 * 1024;

inline constexpr std::array<std::uint8_t, 16> kFooterMagic = {
    'A', 'L', 'I', 'J', 'P', 'A', 'C', 'K',
    '\r', '\n', 0x1A, '\n', 0x00, 0x00, 0x00, 0x00,
};

struct Footer {
    std::uint16_t version = kFormatVersion;
    std::uint16_t flags = 0;
    std::uint32_t name_len = 0;
    std::uint64_t payload_size = 0;
    std::uint64_t payload_offset = 0;
    std::array<std::uint8_t, 32> sha256{};
};

// Thrown for expected, user-facing failures.
class Error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class UsageError : public Error {
public:
    using Error::Error;
};

// Serialize/parse the fixed footer. `decode_footer` checks the magic, version,
// reserved bytes, size limit and the footer CRC.
std::array<std::uint8_t, kFooterSize> encode_footer(const Footer& footer);
bool decode_footer(const std::uint8_t* bytes, std::size_t size, Footer& out,
                   std::string& error);

// SHA-256 over the source payload. Streaming and stateless apart from the
// object's state, so memory use is constant for files of any size.
class Sha256 {
public:
    Sha256();
    void update(const void* data, std::size_t size);
    std::array<std::uint8_t, 32> finish();
    static std::array<std::uint8_t, 32> digest(const void* data, std::size_t size);

private:
    void transform(const std::uint8_t block[64]);
    std::array<std::uint32_t, 8> state_{};
    std::uint64_t bit_length_ = 0;
    std::array<std::uint8_t, 64> buffer_{};
    std::array<std::uint8_t, 32> digest_{};
    std::size_t buffer_len_ = 0;
    bool finished_ = false;
};

std::uint32_t crc32(const std::uint8_t* data, std::size_t size);

std::string hex_encode(const std::uint8_t* data, std::size_t size);
std::string format_bytes(std::uint64_t bytes);
std::string format_rate(double bytes_per_second);

// File-name helpers for restoring an untrusted stored name. A name accepted
// here must be a single, safe path component on both Windows and POSIX.
bool is_valid_utf8(std::string_view text);
bool is_safe_leaf_name(const std::string& utf8_name);

}  // namespace jp
