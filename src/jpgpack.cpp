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
#include "jpeg_stub.hpp"

namespace {

using jp::Error;
using jp::UsageError;

namespace fs = std::filesystem;

struct Options {
    bool force = false;
    bool no_hash = false;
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
    return std::string("JPGPACK ") + jp::kToolVersion +
           " - wrap any file in a valid .jpg container\n"
           "\n"
           "Usage:\n"
           "  jpgpack [options] <source> [output.jpg]\n"
           "  jpgpack [options] -o <output.jpg> <source>\n"
           "  jpgpack [options] -o <output-dir> <source>...\n"
           "  jpgpack [options] <source>...\n"
           "\n"
           "A source may be a file or a directory. Directories are scanned\n"
           "recursively and every file inside is packed separately. When more\n"
           "than one source is given, or a source is a directory, outputs are\n"
           "written next to each source, or into the directory given with -o\n"
           "(created if needed, mirroring subdirectories). With exactly two\n"
           "plain file arguments and no -o, the second is the output path; use\n"
           "-o <dir> to pack two files in batch mode. Batch inputs run in\n"
           "parallel and share one progress line; a failed file does not stop\n"
           "the others and failures are listed at the end.\n"
           "\n"
           "The source is copied byte-for-byte after a small, valid cover JPEG.\n"
           "The packed file can be restored with jpgrestore. Files of any size\n"
           "are streamed in 4 MiB chunks with 64-bit offsets (no size limit below\n"
           "the platform's file-size limit and no whole-file memory buffer).\n"
           "\n"
           "Options:\n"
           "  -o, --output <path>  Output file, or output directory in batch mode\n"
           "                       (default: <source>.jpg next to the source)\n"
           "  -f, --force          Replace an existing output file\n"
           "  -j, --jobs <n>       Process up to <n> files at once (default: CPU\n"
           "                       cores; use 1 to run serially)\n"
           "      --no-hash        Do not embed a SHA-256 checksum (faster)\n"
           "      --progress       Show progress even when stderr is not a terminal\n"
           "      --no-progress    Do not show progress\n"
           "  -q, --quiet          Suppress progress and the success summary\n"
           "  -h, --help           Show this help\n"
           "  -V, --version        Show the version\n"
           "\n"
           "By default the SHA-256 of the source is embedded in the container\n"
           "and checked again by jpgrestore.\n";
}

std::string version_text() {
    return std::string("jpgpack ") + jp::kToolVersion +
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
            } else if (argument == "--no-hash") {
                options.no_hash = true;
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

std::string ascii_lower(std::string text) {
    for (char& ch : text) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return text;
}

bool has_jpeg_extension(const fs::path& path) {
    const std::string extension = ascii_lower(jp::path_to_utf8(path.extension()));
    return extension == ".jpg" || extension == ".jpeg";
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
        throw Error("output must be a directory when packing multiple inputs: '" +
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

void pack_one(const fs::path& source, const fs::path& output,
              const Options& options, jp::AggregateProgress* batch_progress) {
    if (!has_jpeg_extension(output)) {
        std::cerr << "warning: output does not end in .jpg or .jpeg; "
                     "Aliyun Drive may not recognise it as an image\n";
    }

    jp::FileReader reader(source);
    if (jp::paths_are_same_existing_file(source, output)) {
        throw Error("source and output are the same file: '" +
                    jp::path_to_utf8(source) + "'");
    }

    const std::string stored_name = jp::path_to_utf8(source.filename());
    if (stored_name.empty()) {
        throw Error("source path has no file name: '" + jp::path_to_utf8(source) +
                    "'");
    }
    if (stored_name.size() > jp::kMaxNameBytes) {
        throw Error("source file name is too long to store (limit " +
                    std::to_string(jp::kMaxNameBytes) + " UTF-8 bytes)");
    }
    if (!jp::is_valid_utf8(stored_name)) {
        throw Error("source file name is not valid UTF-8");
    }

    const bool embed_hash = !options.no_hash;
    const std::uint64_t payload_size = reader.size();
    const std::uint64_t payload_offset =
        static_cast<std::uint64_t>(jp::kJpegHeaderSize);

    if (jp::kJpegHeaderSize < 4 || jp::kJpegHeader[0] != 0xFF ||
        jp::kJpegHeader[1] != 0xD8 ||
        jp::kJpegHeader[jp::kJpegHeaderSize - 2] != 0xFF ||
        jp::kJpegHeader[jp::kJpegHeaderSize - 1] != 0xD9) {
        throw Error("internal error: embedded cover JPEG is invalid");
    }

    jp::AtomicFileWriter writer(output, options.force);

    jp::Progress progress(
        "pack", payload_size,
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

    writer.stream().write(jp::kJpegHeader, jp::kJpegHeaderSize);

    jp::Sha256 sha;
    std::vector<std::uint8_t> buffer(jp::kCopyChunkSize);
    std::uint64_t copied = 0;
    while (copied < payload_size) {
        const std::size_t want = static_cast<std::size_t>(
            std::min<std::uint64_t>(payload_size - copied, buffer.size()));
        const std::size_t got = reader.read_up_to(buffer.data(), want);
        if (got == 0) {
            throw Error("source ended early while packing (was it modified?)");
        }
        writer.stream().write(buffer.data(), got);
        if (embed_hash) {
            sha.update(buffer.data(), got);
        }
        copied += static_cast<std::uint64_t>(got);
        report_bytes(got);
    }

    // Detect a file that grew while it was being read. A file that shrank was
    // already caught by the short read above.
    std::uint8_t extra = 0;
    if (reader.read_up_to(&extra, 1) != 0) {
        throw Error("source changed while packing (it grew); no output written");
    }

    std::array<std::uint8_t, 32> digest{};
    if (embed_hash) {
        digest = sha.finish();
    }

    jp::Footer footer;
    footer.version = jp::kFormatVersion;
    footer.flags = embed_hash ? jp::kFlagSha256 : 0;
    footer.name_len = static_cast<std::uint32_t>(stored_name.size());
    footer.payload_size = payload_size;
    footer.payload_offset = payload_offset;
    footer.sha256 = digest;

    const auto footer_bytes = jp::encode_footer(footer);
    writer.stream().write(stored_name.data(), stored_name.size());
    writer.stream().write(footer_bytes.data(), footer_bytes.size());

    progress.finish();
    writer.commit();

    if (!options.quiet && batch_progress == nullptr) {
        std::cout << "Packed successfully.\n";
        std::cout << "  source : " << jp::path_to_utf8(source) << "\n";
        std::cout << "  output : " << jp::path_to_utf8(output) << "\n";
        std::cout << "  name   : " << stored_name << "\n";
        std::cout << "  size   : " << payload_size << " bytes ("
                  << jp::format_bytes(payload_size) << ")\n";
        if (embed_hash) {
            std::cout << "  sha256 : "
                      << jp::hex_encode(digest.data(), digest.size()) << "\n";
        } else {
            std::cout << "  sha256 : (not embedded)\n";
        }
        std::cout << "  cover  : " << jp::kJpegHeaderSize
                  << "-byte JPEG; footer: " << jp::kFooterSize << " bytes\n";
    }
}

int run_single(const Options& options) {
    const fs::path source = options.positionals[0];
    if (source.empty()) {
        throw UsageError("source path is empty");
    }

    fs::path output;
    if (options.output.has_value()) {
        output = *options.output;
    } else if (options.positionals.size() == 2) {
        output = options.positionals[1];
    } else {
        output = source;
        output += ".jpg";
    }
    if (output.empty() || output.filename().empty()) {
        throw Error("output path does not name a file: '" +
                    jp::path_to_utf8(output) + "'");
    }

    pack_one(source, output, options, nullptr);
    return 0;
}

int run_batch(const Options& options) {
    const fs::path output_directory =
        resolve_batch_output_directory(options.output);
    const jp::CollectResult collected = jp::collect_inputs(
        options.positionals, jp::InputFilter::AllFiles, true);
    const std::vector<jp::InputFile>& items = collected.files;
    if (items.empty()) {
        for (const std::string& error : collected.errors) {
            std::cerr << "error: " << error << "\n";
        }
        if (collected.errors.empty()) {
            throw Error("no files to pack were found");
        }
        return 1;
    }

    std::vector<fs::path> outputs(items.size());
    std::vector<std::optional<std::string>> errors(items.size());
    std::vector<std::size_t> jobs;
    jobs.reserve(items.size());
    std::uint64_t total_bytes = 0;

    for (std::size_t i = 0; i < items.size(); ++i) {
        const jp::InputFile& item = items[i];
        try {
            fs::path output;
            if (!output_directory.empty()) {
                fs::path relative = item.relative;
                relative += ".jpg";
                output = output_directory / relative;
                const fs::path parent = output.parent_path();
                if (!parent.empty()) {
                    std::error_code ec;
                    fs::create_directories(parent, ec);
                    if (ec) {
                        throw Error("cannot create output directory '" +
                                    jp::path_to_utf8(parent) + "': " +
                                    ec.message());
                    }
                }
            } else {
                output = item.path;
                output += ".jpg";
            }
            outputs[i] = output;
            std::error_code size_error;
            const std::uint64_t size = fs::file_size(item.path, size_error);
            if (!size_error) {
                total_bytes += size;
            }
            jobs.push_back(i);
        } catch (const std::exception& error) {
            errors[i] = jp::path_to_utf8(item.path) + ": " + error.what();
        }
    }

    jp::AggregateProgress progress("pack", total_bytes, items.size(),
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
                pack_one(items[index].path, outputs[index], options, &progress);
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
        if (errors[i].has_value()) {
            ++failed_items;
            std::cerr << "error: " << *errors[i] << "\n";
        }
    }

    const std::size_t succeeded = items.size() - failed_items;
    const std::size_t total_failures = failed_items + collected.errors.size();
    if (!options.quiet) {
        std::cout << "Batch pack finished: " << succeeded << " succeeded, "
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
        throw UsageError("missing source file");
    }
    if (options.no_hash) {
        std::cerr << "warning: --no-hash used; the packed file will not carry "
                     "a checksum for verification\n";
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
