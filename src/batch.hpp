#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace jp {

// One file selected for processing. `path` is the file to read; `relative` is
// its path inside the argument that produced it. For a directory argument that
// is the path relative to that directory (e.g. "sub/file.txt"); for a plain
// file argument it is just the file name.
struct InputFile {
    std::filesystem::path path;
    std::filesystem::path relative;
};

enum class InputFilter {
    AllFiles,    // jpgpack: every regular file
    JpegFiles,   // jpgrestore: only .jpg / .jpeg files inside directories
};

struct CollectResult {
    std::vector<InputFile> files;
    // Per-argument problems (missing path, unreadable directory, ...). They are
    // reported instead of aborting so that the remaining inputs still run.
    std::vector<std::string> errors;
};

// Expands command-line inputs. A plain file is taken as-is; a directory is
// scanned recursively. `relative` lets callers mirror the directory layout
// when writing outputs.
//
// Files reachable more than once (for example a directory and a file inside
// it, or overlapping directories) are kept only the first time and a warning
// is printed. When `skip_containers` is true, files found by scanning a
// directory that already carry a valid JPGPACK footer are skipped, so running
// a batch pack twice does not pack last run's .jpg outputs. Explicit file
// arguments are never skipped.
CollectResult collect_inputs(const std::vector<std::filesystem::path>& inputs,
                             InputFilter filter, bool skip_containers);

// Number of workers to use. `requested == 0` picks the CPU count (capped at
// 32); otherwise the requested value is used. The result is clamped to
// [1, item_count], or 0 when there is nothing to do.
std::size_t worker_count(std::size_t requested, std::size_t item_count);

// Runs `task(index)` for every index in [0, item_count), using up to
// `workers` threads. If a task throws, the exception is remembered and
// rethrown after all tasks have finished; the remaining tasks still run.
void parallel_for(std::size_t item_count, std::size_t workers,
                  const std::function<void(std::size_t)>& task);

}  // namespace jp
