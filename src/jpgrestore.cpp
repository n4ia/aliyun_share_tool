#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <new>
#include <optional>
#include <string>
#include <vector>

#include "batch.hpp"
#include "common.hpp"
#include "fileio.hpp"

namespace {

using jp::Error;
using jp::UsageError;

namespace fs = std::filesystem;

struct Options {
    bool force = false;
    bool no_verify = false;
    bool quiet = false;
    bool help = false;
    bool version = false;
    enum class ProgressMode { Auto, On, Off };
    ProgressMode progress = ProgressMode::Auto;
    std::size_t jobs = 0;
    std::optional<fs::path> output;
    std::vector<fs::path> positionals;
};

std::string usage() {
    return std::string("JPGRESTORE ") + jp::kToolVersion +
           " - restore a file packed by jpgpack\n"
           "\n"
           "Usage:\n"
           "  jpgrestore [options] <packed.jpg> [output]\n"
           "  jpgrestore [options] -o <output> <packed.jpg>\n"
           "  jpgrestore [options] -o <output-dir> <packed.jpg>...\n"
           "  jpgrestore [options] <packed.jpg>...\n"
           "\n"
           "A packed input may be a file or a directory. Directories are scanned\n"
           "recursively for .jpg/.jpeg files and every container inside is\n"
           "restored separately. With no -o, files are written under the current\n"
           "directory using the stored file names, mirroring the input directory\n"
           "layout. With -o <dir>, they are written under that directory instead.\n"
           "With exactly two plain file arguments and no -o, the second is the\n"
           "output path; use -o <dir> to restore two files in batch mode. Batch\n"
           "inputs run in parallel and share one progress line; a failed file\n"
           "does not stop the others and failures are listed at the end.\n"
           "\n"
           "The stored file name is used when no output path is given. Output is\n"
           "written to a temporary file and moved into place only after the whole\n"
           "payload has been copied and its SHA-256 verified.\n"
           "\n"
           "Options:\n"
           "  -o, --output <path>  Output file, or output directory in batch mode\n"
           "                       (default: stored file name in the current dir)\n"
           "  -f, --force          Replace an existing output file\n"
           "  -j, --jobs <n>       Process up to <n> files at once (default: CPU\n"
           "                       cores; use 1 to run serially)\n"
           "      --no-verify      Skip SHA-256 verification (may extract damaged data)\n"
           "      --progress       Show progress even when stderr is not a terminal\n"
           "      --no-progress    Do not show progress\n"
           "  -q, --quiet          Suppress progress and the success summary\n"
           "  -h, --help           Show this help\n"
           "  -V, --version        Show the version\n"
           "\n"
           "The packed file must be the exact file produced by jpgpack. A service\n"
           "that re-encodes the image and discards bytes after the JPEG EOI marker\n"
           "will destroy the payload.\n";
}

std::string version_text() {
    return std::string("jpgrestore ") + jp::kToolVersion +
           " (container format " + std::to_string(jp::kFormatVersion) + ")\n";
}

void assign_output(Options& options, const fs::path& path) {
    if (options.output.has_value()) {
        throw UsageError("output was specified more than once");
    }
    if (path.empty()) {
        throw UsageError("output path is empty");
    }
    options.output = path;
}

std::size_t parse_jobs(const std::string& text) {
    constexpr std::size_t kMaxJobs = 256;
    if (text.empty()) {
        throw UsageError("--jobs requires a positive integer");
    }
    std::size_t value = 0;
    for (char ch : text) {
        if (ch < '0' || ch > '9') {
            throw UsageError("invalid value for --jobs: '" + text + "'");
        }
        const std::size_t digit = static_cast<std::size_t>(ch - '0');
        if (value > (kMaxJobs - digit) / 10) {
            throw UsageError("--jobs is too large (maximum " +
                             std::to_string(kMaxJobs) + ")");
        }
        value = value * 10 + digit;
    }
    if (value == 0) {
        throw UsageError("--jobs must be at least 1");
    }
    return value;
}

Options parse_arguments(const std::vector<std::string>& arguments) {
    Options options;
    bool parse_options = true;
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        const std::string& argument = arguments[i];
        if (parse_options && argument == "--") {
            parse_options = false;
            continue;
        }
        if (parse_options && argument.size() > 1 && argument[0] == '-') {
            if (argument == "-h" || argument == "--help") {
                options.help = true;
            } else if (argument == "-V" || argument == "--version") {
                options.version = true;
            } else if (argument == "-f" || argument == "--force") {
                options.force = true;
            } else if (argument == "--no-verify") {
                options.no_verify = true;
            } else if (argument == "-q" || argument == "--quiet") {
                options.quiet = true;
            } else if (argument == "--progress") {
                options.progress = Options::ProgressMode::On;
            } else if (argument == "--no-progress") {
                options.progress = Options::ProgressMode::Off;
            } else if (argument == "-j" || argument == "--jobs") {
                if (i + 1 >= arguments.size() || arguments[i + 1].empty()) {
                    throw UsageError(argument + " requires a number");
                }
                options.jobs = parse_jobs(arguments[++i]);
            } else if (argument.rfind("--jobs=", 0) == 0) {
                options.jobs = parse_jobs(argument.substr(7));
            } else if (argument == "-o" || argument == "--output") {
                if (i + 1 >= arguments.size() || arguments[i + 1].empty()) {
                    throw UsageError(argument + " requires a path");
                }
                assign_output(options, jp::path_from_utf8(arguments[++i]));
            } else if (argument.rfind("--output=", 0) == 0) {
                assign_output(options, jp::path_from_utf8(argument.substr(9)));
            } else if (argument == "-") {
                throw UsageError("standard input is not supported; pass a file path");
            } else {
                throw UsageError("unknown option '" + argument + "'");
            }
            continue;
        }
        options.positionals.push_back(jp::path_from_utf8(argument));
    }
    return options;
}

bool output_names_directory(const std::optional<fs::path>& output) {
    if (!output.has_value()) {
        return false;
    }
    if (jp::path_is_directory(*output)) {
        return true;
    }
    // A trailing separator such as "out/" names a directory even if it does
    // not exist yet.
    return !output->empty() && output->filename().empty();
}

bool any_input_is_directory(const std::vector<fs::path>& inputs) {
    for (const fs::path& input : inputs) {
        if (!input.empty() && jp::path_is_directory(input)) {
            return true;
        }
    }
    return false;
}

bool is_batch_mode(const Options& options) {
    if (options.positionals.size() > 2) {
        return true;
    }
    if (any_input_is_directory(options.positionals)) {
        return true;
    }
    if (options.output.has_value() && options.positionals.size() > 1) {
        return true;
    }
    return output_names_directory(options.output);
}

bool show_progress(const Options& options) {
    if (options.quiet) {
        return false;
    }
    if (options.progress == Options::ProgressMode::On) {
        return true;
    }
    if (options.progress == Options::ProgressMode::Off) {
        return false;
    }
    return jp::stderr_is_terminal();
}

fs::path resolve_batch_output_directory(
    const std::optional<fs::path>& output) {
    if (!output.has_value()) {
        return {};
    }
    const fs::path& directory = *output;
    if (jp::path_exists(directory) && !jp::path_is_directory(directory)) {
        throw Error("output must be a directory when restoring multiple inputs: '" +
                    jp::path_to_utf8(directory) + "'");
    }
    std::error_code ec;
    fs::create_directories(directory, ec);
    if (ec && !jp::path_is_directory(directory)) {
        throw Error("cannot create output directory '" +
                    jp::path_to_utf8(directory) + "': " + ec.message());
    }
    return directory;
}

// Reads only the footer to learn how many payload bytes a container holds.
// Used to compute the batch progress total before work starts.
std::uint64_t container_payload_size(const fs::path& input) {
    jp::FileReader reader(input);
    if (reader.size() < jp::kFooterSize) {
        throw Error("not a JPGPACK file: '" + jp::path_to_utf8(input) +
                    "' is too small to contain a footer");
    }
    std::array<std::uint8_t, jp::kFooterSize> footer_bytes{};
    reader.read_at(reader.size() - jp::kFooterSize, footer_bytes.data(),
                   footer_bytes.size());
    jp::Footer footer;
    std::string footer_error;
    if (!jp::decode_footer(footer_bytes.data(), footer_bytes.size(), footer,
                           footer_error)) {
        throw Error(footer_error + ": '" + jp::path_to_utf8(input) + "'");
    }
    return footer.payload_size;
}

struct RestoreTarget {
    bool explicit_file = false;
    fs::path explicit_path;
    // Used when explicit_file is false. An empty base_directory means the
    // current directory. relative_dir mirrors the input directory layout.
    fs::path base_directory;
    fs::path relative_dir;
};

void restore_one(const fs::path& input, const RestoreTarget& target,
                 const Options& options, jp::AggregateProgress* batch_progress,
                 std::vector<std::string>* warnings) {
    const auto warn = [&](const std::string& message) {
        if (warnings != nullptr) {
            warnings->push_back(jp::path_to_utf8(input) + ": " + message);
        } else {
            std::cerr << "warning: " << message << "\n";
        }
    };

    jp::FileReader reader(input);
    const std::uint64_t file_size = reader.size();
    if (file_size < jp::kFooterSize) {
        throw Error("not a JPGPACK file: '" + jp::path_to_utf8(input) +
                    "' is too small to contain a footer");
    }

    const std::uint64_t footer_offset = file_size - jp::kFooterSize;
    std::array<std::uint8_t, jp::kFooterSize> footer_bytes{};
    reader.read_at(footer_offset, footer_bytes.data(), footer_bytes.size());

    jp::Footer footer;
    std::string footer_error;
    if (!jp::decode_footer(footer_bytes.data(), footer_bytes.size(), footer,
                           footer_error)) {
        throw Error(footer_error + ": '" + jp::path_to_utf8(input) + "'");
    }

    if (footer.name_len > footer_offset) {
        throw Error("container layout is inconsistent (name length exceeds file)");
    }
    const std::uint64_t name_offset =
        footer_offset - static_cast<std::uint64_t>(footer.name_len);
    if (footer.payload_offset > name_offset ||
        footer.payload_size != name_offset - footer.payload_offset) {
        throw Error("container layout is inconsistent (file is truncated or "
                    "modified)");
    }
    if (footer.payload_offset < 4 || footer.payload_offset > name_offset) {
        throw Error("container has an invalid JPEG header length");
    }

    std::string stored_name(footer.name_len, '\0');
    if (!stored_name.empty()) {
        reader.read_at(name_offset, stored_name.data(), stored_name.size());
    }

    std::array<std::uint8_t, 2> marker{};
    reader.read_at(0, marker.data(), marker.size());
    if (marker[0] != 0xFF || marker[1] != 0xD8) {
        throw Error("container does not start with a JPEG SOI marker");
    }
    reader.read_at(footer.payload_offset - 2, marker.data(), marker.size());
    if (marker[0] != 0xFF || marker[1] != 0xD9) {
        throw Error("cover JPEG does not end with an EOI marker at the payload "
                    "boundary");
    }

    const bool has_hash = (footer.flags & jp::kFlagSha256) != 0;
    if (!has_hash) {
        warn("this container has no SHA-256; integrity cannot be verified");
    } else if (options.no_verify) {
        warn("SHA-256 verification is disabled (--no-verify)");
    }

    const bool stored_name_usable = jp::is_safe_leaf_name(stored_name);
    fs::path output;
    if (target.explicit_file) {
        output = target.explicit_path;
    } else {
        fs::path leaf;
        if (stored_name_usable) {
            leaf = jp::path_from_utf8(stored_name);
        } else {
            std::string fallback = jp::path_to_utf8(input.filename());
            if (!jp::is_safe_leaf_name(fallback)) {
                fallback = "restored";
            }
            fallback += ".restored";
            leaf = jp::path_from_utf8(fallback);
            warn("stored file name is missing or unsafe; using '" +
                 jp::path_to_utf8(leaf) + "'");
        }
        output = target.base_directory / target.relative_dir / leaf;
        const fs::path parent = output.parent_path();
        if (!parent.empty()) {
            std::error_code ec;
            fs::create_directories(parent, ec);
            if (ec) {
                throw Error("cannot create output directory '" +
                            jp::path_to_utf8(parent) + "': " + ec.message());
            }
        }
    }

    if (output.empty() || output.filename().empty()) {
        throw Error("output path does not name a file: '" +
                    jp::path_to_utf8(output) + "'");
    }
    if (jp::paths_are_same_existing_file(input, output)) {
        throw Error("packed file and output are the same file: '" +
                    jp::path_to_utf8(input) + "'");
    }

    jp::AtomicFileWriter writer(output, options.force);

    jp::Progress progress(
        "restore", footer.payload_size,
        batch_progress == nullptr && show_progress(options));
    std::uint64_t reported = 0;
    const auto report_bytes = [&](std::uint64_t bytes) {
        if (batch_progress != nullptr) {
            batch_progress->add(bytes);
        } else {
            reported += bytes;
            progress.update(reported);
        }
    };

    const bool verify = has_hash && !options.no_verify;
    jp::Sha256 sha;
    std::vector<std::uint8_t> buffer(jp::kCopyChunkSize);
    reader.seek(footer.payload_offset);

    std::uint64_t copied = 0;
    while (copied < footer.payload_size) {
        const std::size_t want = static_cast<std::size_t>(
            std::min<std::uint64_t>(footer.payload_size - copied, buffer.size()));
        const std::size_t got = reader.read_up_to(buffer.data(), want);
        if (got != want) {
            throw Error("packed file is truncated or changed while restoring");
        }
        writer.stream().write(buffer.data(), got);
        if (verify) {
            sha.update(buffer.data(), got);
        }
        copied += static_cast<std::uint64_t>(got);
        report_bytes(got);
    }

    std::array<std::uint8_t, 32> digest{};
    if (verify) {
        digest = sha.finish();
    }
    progress.finish();

    if (verify && digest != footer.sha256) {
        throw Error("SHA-256 mismatch: the packed file is damaged or was "
                    "modified; output was not written (use --no-verify to "
                    "extract anyway)");
    }

    writer.commit();

    if (!options.quiet && batch_progress == nullptr) {
        std::cout << "Restored successfully.\n";
        std::cout << "  packed : " << jp::path_to_utf8(input) << "\n";
        std::cout << "  output : " << jp::path_to_utf8(output) << "\n";
        if (stored_name_usable) {
            std::cout << "  name   : " << stored_name << "\n";
        } else {
            std::cout << "  name   : (missing or unsafe; fallback used)\n";
        }
        std::cout << "  size   : " << footer.payload_size << " bytes ("
                  << jp::format_bytes(footer.payload_size) << ")\n";
        if (has_hash) {
            std::cout << "  sha256 : "
                      << jp::hex_encode(footer.sha256.data(), footer.sha256.size())
                      << "\n";
            std::cout << "  verify : "
                      << (options.no_verify ? "not checked (--no-verify)"
                                            : "verified")
                      << "\n";
        } else {
            std::cout << "  verify : not available (no hash in container)\n";
        }
    }
}

int run_single(const Options& options) {
    const fs::path input = options.positionals[0];
    if (input.empty()) {
        throw UsageError("packed file path is empty");
    }

    RestoreTarget target;
    if (options.output.has_value()) {
        target.explicit_file = true;
        target.explicit_path = *options.output;
    } else if (options.positionals.size() == 2) {
        target.explicit_file = true;
        target.explicit_path = options.positionals[1];
    }

    restore_one(input, target, options, nullptr, nullptr);
    return 0;
}

int run_batch(const Options& options) {
    const fs::path output_directory =
        resolve_batch_output_directory(options.output);
    const jp::CollectResult collected = jp::collect_inputs(
        options.positionals, jp::InputFilter::JpegFiles, false);
    const std::vector<jp::InputFile>& items = collected.files;
    if (items.empty()) {
        for (const std::string& error : collected.errors) {
            std::cerr << "error: " << error << "\n";
        }
        if (collected.errors.empty()) {
            throw Error("no .jpg or .jpeg files to restore were found");
        }
        return 1;
    }

    std::vector<std::size_t> jobs;
    jobs.reserve(items.size());
    std::vector<std::optional<std::string>> errors(items.size());
    std::vector<std::vector<std::string>> warnings(items.size());
    std::uint64_t total_bytes = 0;

    for (std::size_t i = 0; i < items.size(); ++i) {
        try {
            total_bytes += container_payload_size(items[i].path);
            jobs.push_back(i);
        } catch (const std::exception& error) {
            errors[i] = jp::path_to_utf8(items[i].path) + ": " + error.what();
        }
    }

    jp::AggregateProgress progress("restore", total_bytes, items.size(),
                                   show_progress(options));
    for (std::size_t pre_failed = items.size() - jobs.size(); pre_failed > 0;
         --pre_failed) {
        progress.file_finished(false);
    }

    jp::parallel_for(
        jobs.size(), jp::worker_count(options.jobs, jobs.size()),
        [&](std::size_t job_index) {
            const std::size_t index = jobs[job_index];
            try {
                RestoreTarget target;
                target.base_directory = output_directory;
                target.relative_dir = items[index].relative.parent_path();
                restore_one(items[index].path, target, options, &progress,
                            &warnings[index]);
                progress.file_finished(true);
            } catch (const std::exception& error) {
                errors[index] =
                    jp::path_to_utf8(items[index].path) + ": " + error.what();
                progress.file_finished(false);
            } catch (...) {
                errors[index] =
                    jp::path_to_utf8(items[index].path) + ": unexpected failure";
                progress.file_finished(false);
            }
        });
    progress.finish();

    for (const std::string& error : collected.errors) {
        std::cerr << "error: " << error << "\n";
    }
    std::size_t failed_items = 0;
    for (std::size_t i = 0; i < items.size(); ++i) {
        for (const std::string& warning : warnings[i]) {
            std::cerr << "warning: " << warning << "\n";
        }
        if (errors[i].has_value()) {
            ++failed_items;
            std::cerr << "error: " << *errors[i] << "\n";
        }
    }

    const std::size_t succeeded = items.size() - failed_items;
    const std::size_t total_failures = failed_items + collected.errors.size();
    if (!options.quiet) {
        std::cout << "Batch restore finished: " << succeeded << " succeeded, "
                  << total_failures << " failed.\n";
    }
    return total_failures == 0 ? 0 : 1;
}

int run(const std::vector<std::string>& arguments) {
    const Options options = parse_arguments(arguments);

    if (options.help) {
        std::cout << usage();
        return 0;
    }
    if (options.version) {
        std::cout << version_text();
        return 0;
    }
    if (options.positionals.empty()) {
        throw UsageError("missing packed file");
    }

    if (is_batch_mode(options)) {
        return run_batch(options);
    }
    return run_single(options);
}

int entry(const std::vector<std::string>& arguments) {
    jp::initialize_console();
    try {
        return run(arguments);
    } catch (const UsageError& error) {
        std::cerr << "error: " << error.what() << "\n\n" << usage();
        return 2;
    } catch (const Error& error) {
        std::cerr << "error: " << error.what() << "\n";
        return 1;
    } catch (const std::bad_alloc&) {
        std::cerr << "error: out of memory\n";
        return 1;
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << "\n";
        return 1;
    } catch (...) {
        std::cerr << "error: unexpected failure\n";
        return 1;
    }
}

}  // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> arguments;
    arguments.reserve(static_cast<std::size_t>(argc));
    try {
        for (int i = 1; i < argc; ++i) {
            arguments.push_back(
                jp::path_to_utf8(fs::path(argv[i] == nullptr ? L"" : argv[i])));
        }
    } catch (const std::exception& error) {
        std::cerr << "error: cannot read command line: " << error.what() << "\n";
        return 1;
    }
    return entry(arguments);
}
#else
int main(int argc, char** argv) {
    std::vector<std::string> arguments;
    arguments.reserve(static_cast<std::size_t>(argc));
    for (int i = 1; i < argc; ++i) {
        arguments.emplace_back(argv[i] == nullptr ? "" : argv[i]);
    }
    return entry(arguments);
}
#endif
