#include "fileio.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <limits>
#include <system_error>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <io.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace jp {

namespace {

#ifdef _WIN32
constexpr std::uint64_t kMaxFileOffset =
    static_cast<std::uint64_t>(std::numeric_limits<LONGLONG>::max());

std::string wide_to_utf8(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
                                           text.data(),
                                           static_cast<int>(text.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        throw Error("cannot convert a path to UTF-8");
    }
    std::string result(static_cast<std::size_t>(needed), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
                            static_cast<int>(text.size()), result.data(), needed,
                            nullptr, nullptr) <= 0) {
        throw Error("cannot convert a path to UTF-8");
    }
    return result;
}

std::string win32_error(DWORD code) {
    wchar_t* buffer = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
    std::string message;
    if (length > 0 && buffer != nullptr) {
        std::wstring text(buffer, length);
        if (buffer != nullptr) {
            LocalFree(buffer);
        }
        while (!text.empty() &&
               (text.back() == L'\r' || text.back() == L'\n' ||
                text.back() == L' ')) {
            text.pop_back();
        }
        try {
            message = wide_to_utf8(text);
        } catch (...) {
            message.clear();
        }
    }
    if (message.empty()) {
        message = "Windows error " + std::to_string(static_cast<unsigned long>(code));
    }
    return message;
}

std::wstring win_long_path(const std::filesystem::path& path) {
    std::wstring input = path.wstring();
    if (input.empty() || input.rfind(L"\\\\?\\", 0) == 0 ||
        input.rfind(L"\\\\.\\", 0) == 0) {
        return input;
    }

    const DWORD needed = GetFullPathNameW(input.c_str(), 0, nullptr, nullptr);
    if (needed == 0) {
        return input;
    }
    std::wstring full(needed, L'\0');
    const DWORD written = GetFullPathNameW(input.c_str(), needed, full.data(), nullptr);
    if (written == 0) {
        return input;
    }
    full.resize(written);
    if (full.rfind(L"\\\\", 0) == 0) {
        return L"\\\\?\\UNC\\" + full.substr(2);
    }
    if (full.size() >= 2 && full[1] == L':') {
        return L"\\\\?\\" + full;
    }
    return full;
}

[[noreturn]] void throw_win32(const std::string& action,
                              const std::filesystem::path& path,
                              DWORD code) {
    throw Error(action + " '" + path_to_utf8(path) + "': " + win32_error(code));
}
#else
constexpr std::uint64_t kMaxFileOffset =
    static_cast<std::uint64_t>(std::numeric_limits<off_t>::max());

[[noreturn]] void throw_errno(const std::string& action,
                              const std::filesystem::path& path, int code) {
    throw Error(action + " '" + path_to_utf8(path) + "': " + std::strerror(code));
}
#endif

std::filesystem::path make_temp_path(const std::filesystem::path& final_path) {
    static std::atomic<std::uint64_t> counter{0};
    const auto stamp = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
#ifdef _WIN32
    const unsigned long pid = GetCurrentProcessId();
#else
    const long pid = static_cast<long>(getpid());
#endif
    const std::string name = ".jpgpack-tmp-" + std::to_string(pid) + "-" +
                             std::to_string(stamp) + "-" +
                             std::to_string(++counter);
    return final_path.parent_path() / path_from_utf8(name);
}

}  // namespace

std::string path_to_utf8(const std::filesystem::path& path) {
#ifdef _WIN32
    return wide_to_utf8(path.wstring());
#else
    return path.string();
#endif
}

std::filesystem::path path_from_utf8(const std::string& text) {
#ifdef _WIN32
    return std::filesystem::u8path(text);
#else
    return std::filesystem::path(text);
#endif
}

bool path_exists(const std::filesystem::path& path) {
#ifdef _WIN32
    return GetFileAttributesW(win_long_path(path).c_str()) !=
           INVALID_FILE_ATTRIBUTES;
#else
    struct stat info {};
    return ::stat(path.c_str(), &info) == 0;
#endif
}

bool path_is_directory(const std::filesystem::path& path) {
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(win_long_path(path).c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    struct stat info {};
    return ::stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
#endif
}

bool paths_are_same_existing_file(const std::filesystem::path& first,
                                  const std::filesystem::path& second) {
    if (!path_exists(second)) {
        return false;
    }
    std::error_code ec;
    const bool equivalent = std::filesystem::equivalent(first, second, ec);
    if (!ec) {
        return equivalent;
    }
#ifdef _WIN32
    const std::wstring left = win_long_path(first);
    const std::wstring right = win_long_path(second);
    return _wcsicmp(left.c_str(), right.c_str()) == 0;
#else
    std::error_code abs_error;
    const auto left = std::filesystem::absolute(first, abs_error).lexically_normal();
    if (abs_error) {
        return false;
    }
    const auto right = std::filesystem::absolute(second, abs_error).lexically_normal();
    return !abs_error && left == right;
#endif
}

void initialize_console() {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif
}

bool stderr_is_terminal() {
#ifdef _WIN32
    return _isatty(_fileno(stderr)) != 0;
#else
    return ::isatty(STDERR_FILENO) != 0;
#endif
}

// ---------------------------------------------------------------------------
// FileReader
// ---------------------------------------------------------------------------

FileReader::FileReader(const std::filesystem::path& path) : path_(path) {
#ifdef _WIN32
    const std::wstring native = win_long_path(path_);
    HANDLE handle = CreateFileW(
        native.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        throw_win32("cannot open input", path_, GetLastError());
    }
    handle_ = handle;

    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info)) {
        const DWORD code = GetLastError();
        CloseHandle(handle);
        handle_ = nullptr;
        throw_win32("cannot inspect input", path_, code);
    }
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        CloseHandle(handle);
        handle_ = nullptr;
        throw Error("input is a directory: '" + path_to_utf8(path_) + "'");
    }
    LARGE_INTEGER file_size{};
    if (!GetFileSizeEx(handle, &file_size)) {
        const DWORD code = GetLastError();
        CloseHandle(handle);
        handle_ = nullptr;
        throw_win32("cannot determine input size", path_, code);
    }
    size_ = static_cast<std::uint64_t>(file_size.QuadPart);
#else
    int flags = O_RDONLY;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    const int fd = ::open(path_.c_str(), flags);
    if (fd < 0) {
        throw_errno("cannot open input", path_, errno);
    }
    fd_ = fd;

    struct stat info {};
    if (::fstat(fd_, &info) != 0) {
        const int code = errno;
        ::close(fd_);
        fd_ = -1;
        throw_errno("cannot inspect input", path_, code);
    }
    if (S_ISDIR(info.st_mode)) {
        ::close(fd_);
        fd_ = -1;
        throw Error("input is a directory: '" + path_to_utf8(path_) + "'");
    }
    size_ = static_cast<std::uint64_t>(info.st_size);
#endif
}

FileReader::~FileReader() {
#ifdef _WIN32
    if (handle_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
#else
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
#endif
}

void FileReader::seek(std::uint64_t offset) {
    if (offset > kMaxFileOffset) {
        throw Error("file offset is too large for this platform");
    }
#ifdef _WIN32
    LARGE_INTEGER position{};
    position.QuadPart = static_cast<LONGLONG>(offset);
    if (!SetFilePointerEx(static_cast<HANDLE>(handle_), position, nullptr,
                          FILE_BEGIN)) {
        throw_win32("cannot seek in", path_, GetLastError());
    }
#else
    if (::lseek(fd_, static_cast<off_t>(offset), SEEK_SET) ==
        static_cast<off_t>(-1)) {
        throw_errno("cannot seek in", path_, errno);
    }
#endif
}

std::size_t FileReader::read_up_to(void* buffer, std::size_t size) {
    auto* destination = static_cast<std::uint8_t*>(buffer);
    std::size_t total = 0;
#ifdef _WIN32
    while (total < size) {
        const std::size_t remaining = size - total;
        const DWORD request = static_cast<DWORD>(
            std::min<std::size_t>(remaining, 0x7FFFFFFFU));
        DWORD received = 0;
        if (!ReadFile(static_cast<HANDLE>(handle_), destination + total, request,
                      &received, nullptr)) {
            throw_win32("cannot read", path_, GetLastError());
        }
        if (received == 0) {
            break;
        }
        total += static_cast<std::size_t>(received);
    }
#else
    while (total < size) {
        const ssize_t received =
            ::read(fd_, destination + total, size - total);
        if (received < 0) {
            if (errno == EINTR) {
                continue;
            }
            throw_errno("cannot read", path_, errno);
        }
        if (received == 0) {
            break;
        }
        total += static_cast<std::size_t>(received);
    }
#endif
    return total;
}

void FileReader::read_exact(void* buffer, std::size_t size) {
    if (read_up_to(buffer, size) != size) {
        throw Error("unexpected end of file while reading '" + path_to_utf8(path_) +
                    "'");
    }
}

void FileReader::read_at(std::uint64_t offset, void* buffer, std::size_t size) {
    seek(offset);
    read_exact(buffer, size);
}

// ---------------------------------------------------------------------------
// FileWriter
// ---------------------------------------------------------------------------

FileWriter::FileWriter(const std::filesystem::path& path) : path_(path) {
#ifdef _WIN32
    const std::wstring native = win_long_path(path_);
    HANDLE handle =
        CreateFileW(native.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        throw_win32("cannot create output", path_, GetLastError());
    }
    handle_ = handle;
#else
    int flags = O_WRONLY | O_CREAT | O_EXCL;
#ifdef O_CLOEXEC
    flags |= O_CLOEXEC;
#endif
    const int fd = ::open(path_.c_str(), flags, 0666);
    if (fd < 0) {
        throw_errno("cannot create output", path_, errno);
    }
    fd_ = fd;
#endif
}

FileWriter::~FileWriter() {
    if (!closed_) {
        try {
            close();
        } catch (...) {
        }
    }
}

void FileWriter::write(const void* buffer, std::size_t size) {
    if (closed_) {
        throw Error("attempted to write to a closed file");
    }
    const auto* source = static_cast<const std::uint8_t*>(buffer);
    std::size_t total = 0;
#ifdef _WIN32
    while (total < size) {
        const DWORD request = static_cast<DWORD>(
            std::min<std::size_t>(size - total, 0x7FFFFFFFU));
        DWORD written = 0;
        if (!WriteFile(static_cast<HANDLE>(handle_), source + total, request,
                       &written, nullptr)) {
            throw_win32("cannot write", path_, GetLastError());
        }
        if (written == 0) {
            throw Error("cannot write '" + path_to_utf8(path_) +
                        "': the system wrote zero bytes");
        }
        total += static_cast<std::size_t>(written);
    }
#else
    while (total < size) {
        const ssize_t written = ::write(fd_, source + total, size - total);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            throw_errno("cannot write", path_, errno);
        }
        if (written == 0) {
            throw Error("cannot write '" + path_to_utf8(path_) +
                        "': the system wrote zero bytes");
        }
        total += static_cast<std::size_t>(written);
    }
#endif
}

void FileWriter::close() {
    if (closed_) {
        return;
    }
    closed_ = true;
#ifdef _WIN32
    HANDLE handle = static_cast<HANDLE>(handle_);
    handle_ = nullptr;
    const BOOL flushed = FlushFileBuffers(handle);
    const DWORD flush_error = flushed ? 0 : GetLastError();
    const BOOL closed = CloseHandle(handle);
    const DWORD close_error = closed ? 0 : GetLastError();
    if (!flushed) {
        throw_win32("cannot flush", path_, flush_error);
    }
    if (!closed) {
        throw_win32("cannot close", path_, close_error);
    }
#else
    const int fd = fd_;
    fd_ = -1;
    int sync_error = 0;
    while (::fsync(fd) != 0) {
        if (errno == EINTR) {
            continue;
        }
        sync_error = errno;
        break;
    }
    const int close_result = ::close(fd);
    const int close_error = close_result != 0 ? errno : 0;
    if (sync_error != 0) {
        throw_errno("cannot flush", path_, sync_error);
    }
    if (close_result != 0) {
        throw_errno("cannot close", path_, close_error);
    }
#endif
}

// ---------------------------------------------------------------------------
// AtomicFileWriter
// ---------------------------------------------------------------------------

AtomicFileWriter::AtomicFileWriter(const std::filesystem::path& final_path,
                                   bool overwrite)
    : final_path_(final_path), overwrite_(overwrite) {
    if (final_path_.filename().empty()) {
        throw Error("output path does not name a file: '" +
                    path_to_utf8(final_path_) + "'");
    }
    if (path_is_directory(final_path_)) {
        throw Error("output path is a directory: '" + path_to_utf8(final_path_) +
                    "'");
    }
    if (!overwrite_ && path_exists(final_path_)) {
        throw Error("output already exists: '" + path_to_utf8(final_path_) +
                    "' (use --force to replace it)");
    }

    temp_path_ = make_temp_path(final_path_);
    file_ = std::make_unique<FileWriter>(temp_path_);
}

AtomicFileWriter::~AtomicFileWriter() {
    if (file_) {
        try {
            file_->close();
        } catch (...) {
        }
        file_.reset();
    }
    if (!committed_ && !temp_path_.empty()) {
#ifdef _WIN32
        DeleteFileW(win_long_path(temp_path_).c_str());
#else
        ::unlink(temp_path_.c_str());
#endif
    }
}

void AtomicFileWriter::commit() {
    if (committed_ || !file_) {
        throw Error("internal error: output was already finalized");
    }

    file_->close();
    file_.reset();

#ifdef _WIN32
    const std::wstring temp = win_long_path(temp_path_);
    const std::wstring target = win_long_path(final_path_);
    DWORD flags = MOVEFILE_WRITE_THROUGH;
    if (overwrite_) {
        flags |= MOVEFILE_REPLACE_EXISTING;
    }
    if (!MoveFileExW(temp.c_str(), target.c_str(), flags)) {
        const DWORD code = GetLastError();
        throw Error("cannot finalize output '" + path_to_utf8(final_path_) +
                    "': " + win32_error(code));
    }
#else
    if (!overwrite_ && path_exists(final_path_)) {
        throw Error("output appeared while writing: '" +
                    path_to_utf8(final_path_) + "'");
    }
    if (::rename(temp_path_.c_str(), final_path_.c_str()) != 0) {
        throw_errno("cannot finalize output", final_path_, errno);
    }
#endif

    committed_ = true;
    temp_path_.clear();
}

// ---------------------------------------------------------------------------
// Progress
// ---------------------------------------------------------------------------

Progress::Progress(std::string label, std::uint64_t total, bool enabled)
    : label_(std::move(label)),
      total_(total),
      enabled_(enabled),
      started_(std::chrono::steady_clock::now()),
      last_shown_(started_) {}

Progress::~Progress() {
    if (enabled_ && shown_ && !finished_) {
        // Leave the terminal on a fresh line if an exception aborts the copy.
        std::fputc('\n', stderr);
        std::fflush(stderr);
    }
}

void Progress::update(std::uint64_t done) {
    if (!enabled_) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (!shown_ || done >= total_ ||
        std::chrono::duration_cast<std::chrono::milliseconds>(now - last_shown_)
                .count() >= 250) {
        show(done);
    }
}

void Progress::show(std::uint64_t done) {
    const auto now = std::chrono::steady_clock::now();
    const double elapsed =
        std::chrono::duration<double>(now - started_).count();
    const double percent =
        total_ == 0
            ? 100.0
            : (static_cast<double>(done) * 100.0 /
               static_cast<double>(total_));
    const double rate =
        elapsed > 0.0 ? static_cast<double>(done) / elapsed : 0.0;
    const std::string done_text = format_bytes(done);
    const std::string total_text = format_bytes(total_);
    const std::string rate_text = format_rate(rate);
    std::fprintf(stderr, "\r  %-8s %s / %s  %5.1f%%  %s", label_.c_str(),
                 done_text.c_str(), total_text.c_str(), percent,
                 rate_text.c_str());
    std::fflush(stderr);
    last_done_ = done;
    last_shown_ = now;
    shown_ = true;
}

void Progress::finish() {
    if (!enabled_) {
        return;
    }
    finished_ = true;
    if (!shown_ || last_done_ != total_) {
        show(total_);
    }
    std::fputc('\n', stderr);
    std::fflush(stderr);
}

// ---------------------------------------------------------------------------
// AggregateProgress
// ---------------------------------------------------------------------------

AggregateProgress::AggregateProgress(std::string label,
                                     std::uint64_t total_bytes,
                                     std::size_t total_files, bool enabled)
    : label_(std::move(label)),
      total_bytes_(total_bytes),
      total_files_(total_files),
      enabled_(enabled),
      started_(std::chrono::steady_clock::now()),
      last_shown_(started_) {}

AggregateProgress::~AggregateProgress() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (enabled_ && shown_ && !finished_) {
        std::fputc('\n', stderr);
        std::fflush(stderr);
    }
}

void AggregateProgress::add(std::uint64_t bytes) {
    if (!enabled_) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (finished_) {
        return;
    }
    done_ += bytes;
    const auto now = std::chrono::steady_clock::now();
    if (!shown_ ||
        std::chrono::duration_cast<std::chrono::milliseconds>(now - last_shown_)
                .count() >= 200) {
        show_locked(now);
    }
}

void AggregateProgress::file_finished(bool success) {
    if (!enabled_) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (finished_) {
        return;
    }
    ++files_done_;
    if (!success) {
        ++files_failed_;
    }
    const auto now = std::chrono::steady_clock::now();
    if (files_done_ >= total_files_ ||
        std::chrono::duration_cast<std::chrono::milliseconds>(now - last_shown_)
                .count() >= 200) {
        show_locked(now);
    }
}

void AggregateProgress::finish() {
    if (!enabled_) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (finished_) {
        return;
    }
    finished_ = true;
    show_locked(std::chrono::steady_clock::now());
    std::fputc('\n', stderr);
    std::fflush(stderr);
}

void AggregateProgress::show_locked(
    const std::chrono::steady_clock::time_point& now) {
    const double elapsed =
        std::chrono::duration<double>(now - started_).count();
    double percent = 100.0;
    if (total_bytes_ != 0) {
        percent = static_cast<double>(done_) * 100.0 /
                  static_cast<double>(total_bytes_);
    } else if (total_files_ != 0) {
        percent = static_cast<double>(files_done_) * 100.0 /
                  static_cast<double>(total_files_);
    }
    if (percent > 100.0) {
        percent = 100.0;
    }
    const double rate =
        elapsed > 0.0 ? static_cast<double>(done_) / elapsed : 0.0;

    std::string text = "  " + label_ + "  " + std::to_string(files_done_) +
                       "/" + std::to_string(total_files_) + " files  ";
    char percent_text[32];
    std::snprintf(percent_text, sizeof(percent_text), "%5.1f%%", percent);
    text += percent_text;
    text += "  " + format_bytes(done_) + " / " + format_bytes(total_bytes_) +
            "  " + format_rate(rate);
    if (files_failed_ != 0) {
        text += "  failed: " + std::to_string(files_failed_);
    }

    std::fprintf(stderr, "\r%s", text.c_str());
    if (shown_ && text.size() < last_width_) {
        std::fprintf(stderr, "%*s",
                     static_cast<int>(last_width_ - text.size()), "");
    }
    std::fflush(stderr);
    if (shown_) {
        last_width_ = std::max(last_width_, text.size());
    } else {
        last_width_ = text.size();
    }
    shown_ = true;
    last_shown_ = now;
}

}  // namespace jp
