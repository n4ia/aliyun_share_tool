#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>

#include "common.hpp"

namespace jp {

// Paths are exchanged as UTF-8 across the program. On Windows the executable
// uses wmain, so non-ASCII command-line arguments and file names survive.
std::string path_to_utf8(const std::filesystem::path& path);
std::filesystem::path path_from_utf8(const std::string& text);

bool path_exists(const std::filesystem::path& path);
bool path_is_directory(const std::filesystem::path& path);
bool paths_are_same_existing_file(const std::filesystem::path& first,
                                  const std::filesystem::path& second);

void initialize_console();
bool stderr_is_terminal();

// Streaming, 64-bit-offset reader. Never maps or buffers the whole file.
class FileReader {
public:
    explicit FileReader(const std::filesystem::path& path);
    ~FileReader();

    FileReader(const FileReader&) = delete;
    FileReader& operator=(const FileReader&) = delete;

    std::uint64_t size() const { return size_; }
    void seek(std::uint64_t offset);
    std::size_t read_up_to(void* buffer, std::size_t size);
    void read_exact(void* buffer, std::size_t size);
    void read_at(std::uint64_t offset, void* buffer, std::size_t size);

private:
    std::filesystem::path path_;
    void* handle_ = nullptr;  // HANDLE on Windows
#ifndef _WIN32
    int fd_ = -1;
#endif
    std::uint64_t size_ = 0;
};

// Creates a new file exclusively. Used for temporary outputs so an existing
// file is never truncated while a pack/restore is still in progress.
class FileWriter {
public:
    explicit FileWriter(const std::filesystem::path& path);
    ~FileWriter();

    FileWriter(const FileWriter&) = delete;
    FileWriter& operator=(const FileWriter&) = delete;

    void write(const void* buffer, std::size_t size);
    void close();

private:
    std::filesystem::path path_;
    void* handle_ = nullptr;  // HANDLE on Windows
#ifndef _WIN32
    int fd_ = -1;
#endif
    bool closed_ = false;
};

// Writes to a temporary file next to the final destination and atomically
// renames it into place on success. On failure the destination is untouched
// and the temporary file is removed.
class AtomicFileWriter {
public:
    AtomicFileWriter(const std::filesystem::path& final_path, bool overwrite);
    ~AtomicFileWriter();

    AtomicFileWriter(const AtomicFileWriter&) = delete;
    AtomicFileWriter& operator=(const AtomicFileWriter&) = delete;

    FileWriter& stream() { return *file_; }
    void commit();

private:
    std::filesystem::path final_path_;
    std::filesystem::path temp_path_;
    std::unique_ptr<FileWriter> file_;
    bool overwrite_ = false;
    bool committed_ = false;
};

class Progress {
public:
    Progress(std::string label, std::uint64_t total, bool enabled);
    ~Progress();
    void update(std::uint64_t done);
    void finish();

private:
    void show(std::uint64_t done);

    std::string label_;
    std::uint64_t total_ = 0;
    bool enabled_ = false;
    bool shown_ = false;
    bool finished_ = false;
    std::chrono::steady_clock::time_point started_{};
    std::chrono::steady_clock::time_point last_shown_{};
    std::uint64_t last_done_ = 0;
};

// Progress for a whole batch, shared by several worker threads. It renders a
// single line covering all files and is safe to call from multiple threads.
class AggregateProgress {
public:
    AggregateProgress(std::string label, std::uint64_t total_bytes,
                      std::size_t total_files, bool enabled);
    ~AggregateProgress();

    AggregateProgress(const AggregateProgress&) = delete;
    AggregateProgress& operator=(const AggregateProgress&) = delete;

    // Report bytes copied for the file currently being processed.
    void add(std::uint64_t bytes);
    // Mark one file as finished, successfully or not.
    void file_finished(bool success);
    void finish();

private:
    void show_locked(const std::chrono::steady_clock::time_point& now);

    std::string label_;
    std::uint64_t total_bytes_ = 0;
    std::size_t total_files_ = 0;
    bool enabled_ = false;
    bool shown_ = false;
    bool finished_ = false;
    std::mutex mutex_;
    std::uint64_t done_ = 0;
    std::size_t files_done_ = 0;
    std::size_t files_failed_ = 0;
    std::chrono::steady_clock::time_point started_{};
    std::chrono::steady_clock::time_point last_shown_{};
    std::size_t last_width_ = 0;
};

}  // namespace jp
