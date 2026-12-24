#include "batch.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <exception>
#include <iostream>
#include <mutex>
#include <set>
#include <string>
#include <thread>

#include "common.hpp"
#include "fileio.hpp"

namespace jp {
namespace {

namespace fs = std::filesystem;

bool has_jpeg_extension(const fs::path& path) {
    std::string extension = path_to_utf8(path.extension());
    for (char& ch : extension) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return extension == ".jpg" || extension == ".jpeg";
}

// True when the file ends with a structurally valid JPGPACK footer. Used only
// to keep directory scans idempotent; a full restore later validates the rest
// of the container.
bool looks_like_container(const fs::path& path) {
    try {
        FileReader reader(path);
        if (reader.size() < kFooterSize) {
            return false;
        }
        std::array<std::uint8_t, kFooterSize> bytes{};
        reader.read_at(reader.size() - kFooterSize, bytes.data(), bytes.size());
        Footer footer;
        std::string error;
        return decode_footer(bytes.data(), bytes.size(), footer, error);
    } catch (...) {
        return false;
    }
}

std::string identity_key(const fs::path& path) {
    std::error_code ec;
    fs::path absolute = fs::weakly_canonical(path, ec);
    if (ec) {
        absolute = fs::absolute(path, ec);
    }
    return path_to_utf8(absolute.lexically_normal());
}

}  // namespace

CollectResult collect_inputs(const std::vector<fs::path>& inputs,
                             InputFilter filter, bool skip_containers) {
    CollectResult result;
    std::set<std::string> seen;

    const auto add_file = [&](const fs::path& path, const fs::path& relative) {
        const std::string key = identity_key(path);
        if (!seen.insert(key).second) {
            std::cerr << "warning: skipping duplicate input '"
                      << path_to_utf8(path) << "'\n";
            return;
        }
        result.files.push_back({path, relative});
    };

    for (const fs::path& input : inputs) {
        if (input.empty()) {
            result.errors.push_back("input path is empty");
            continue;
        }
        if (!path_is_directory(input)) {
            if (!path_exists(input)) {
                result.errors.push_back("input not found: '" +
                                        path_to_utf8(input) + "'");
                continue;
            }
            std::error_code file_error;
            if (!fs::is_regular_file(input, file_error)) {
                result.errors.push_back("input is not a regular file: '" +
                                        path_to_utf8(input) + "'");
                continue;
            }
            add_file(input, input.filename());
            continue;
        }

        std::error_code ec;
        fs::recursive_directory_iterator iterator(
            input, fs::directory_options::skip_permission_denied, ec);
        if (ec) {
            result.errors.push_back("cannot read directory '" +
                                    path_to_utf8(input) + "': " + ec.message());
            continue;
        }
        const fs::recursive_directory_iterator end;
        std::vector<InputFile> found;
        for (; iterator != end; iterator.increment(ec)) {
            if (ec) {
                result.errors.push_back("cannot read directory '" +
                                        path_to_utf8(input) + "': " +
                                        ec.message());
                break;
            }

            std::error_code entry_error;
            if (iterator->is_directory(entry_error)) {
                continue;
            }
            if (!iterator->is_regular_file(entry_error)) {
                continue;
            }

            const fs::path path = iterator->path();
            if (filter == InputFilter::JpegFiles && !has_jpeg_extension(path)) {
                continue;
            }
            if (skip_containers && looks_like_container(path)) {
                continue;
            }

            fs::path relative = path.lexically_relative(input);
            if (relative.empty()) {
                relative = path.filename();
            }
            found.push_back({path, relative});
        }

        std::sort(found.begin(), found.end(),
                  [](const InputFile& left, const InputFile& right) {
                      return path_to_utf8(left.relative) <
                             path_to_utf8(right.relative);
                  });
        for (const InputFile& item : found) {
            add_file(item.path, item.relative);
        }
    }

    return result;
}

std::size_t worker_count(std::size_t requested, std::size_t item_count) {
    if (item_count == 0) {
        return 0;
    }
    std::size_t count = requested;
    if (count == 0) {
        const unsigned hardware = std::thread::hardware_concurrency();
        count = hardware == 0 ? 2 : static_cast<std::size_t>(hardware);
        if (count > 32) {
            count = 32;
        }
    }
    return std::max<std::size_t>(1, std::min(count, item_count));
}

void parallel_for(std::size_t item_count, std::size_t workers,
                  const std::function<void(std::size_t)>& task) {
    if (item_count == 0) {
        return;
    }
    if (workers <= 1) {
        for (std::size_t i = 0; i < item_count; ++i) {
            task(i);
        }
        return;
    }
    if (workers > item_count) {
        workers = item_count;
    }

    std::atomic<std::size_t> next{0};
    std::exception_ptr first_error;
    std::mutex error_mutex;
    const auto worker = [&]() {
        for (;;) {
            const std::size_t index =
                next.fetch_add(1, std::memory_order_relaxed);
            if (index >= item_count) {
                break;
            }
            try {
                task(index);
            } catch (...) {
                std::lock_guard<std::mutex> lock(error_mutex);
                if (!first_error) {
                    first_error = std::current_exception();
                }
            }
        }
    };

    std::vector<std::thread> threads;
    threads.reserve(workers);
    try {
        for (std::size_t i = 0; i < workers; ++i) {
            threads.emplace_back(worker);
        }
    } catch (...) {
        for (std::thread& thread : threads) {
            thread.join();
        }
        throw;
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    if (first_error) {
        std::rethrow_exception(first_error);
    }
}

}  // namespace jp
