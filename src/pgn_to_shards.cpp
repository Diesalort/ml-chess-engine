/**
 * @file pgn_to_shards.cpp
 * @brief CLI tool to transform a PGN file into binary shard files.
 * 
 * Parses command-line options and uses `PgnParser::parse_file_to_shards`
 * to generate the binary training shards.
 */

#include "pgn_parser/pgn_parser.hpp"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <exception>
#include <charconv>

void print_help(std::ostream& out, const char* dir_prog);
bool parse_uint(std::string_view arg, std::size_t& out_num);

int main(int argc, char* argv[])
{
    for (int i = 1; i < argc; i++) {
        const std::string_view arg(argv[i]);
        if (arg == "-h" || arg == "--help") {
            print_help(std::cout, argv[0]);
            return 0;
        }
    }

    if (argc < 3) {
        print_help(std::cerr, argv[0]);
        return 1;
    }

    try {
        const std::string pgn_path = argv[1];
        const std::string output_dir = argv[2];
        std::string data_src = "data";
        std::size_t max_samples = PgnParser::DEFAULT_MAX_SAMPLES_PER_SHARD;
        std::size_t min_elo = PgnParser::DEFAULT_MIN_ELO;
        bool require_eval = true;
        std::size_t plies_to_skip = PgnParser::DEFAULT_PLIES_TO_SKIP_IF_NO_EVAL;
        EvalPerspective eval_perspective = PgnParser::DEFAULT_EVAL_PERSPECTIVE;

        if (!std::filesystem::is_regular_file(pgn_path)) {
            std::cerr << "Error: The file " << pgn_path << " has not been found\n";
            return 1;
        }

        for (int i = 3; i < argc; i++) {
            const std::string_view arg(argv[i]);

            if (arg == "--prefix") {
                if (++i >= argc || std::string_view(argv[i]).empty()) {
                    std::cerr << "Error: " << arg << " requires a non-empty string\n";
                    return 1;
                }
                data_src = argv[i];
            }
            else if (arg == "--max-samples") {
                if (++i >= argc || !parse_uint(argv[i], max_samples) || max_samples == 0) {
                    std::cerr << "Error: " << arg << " requires a positive integer\n";
                    return 1;
                }
            }
            else if (arg == "--min-elo") {
                if (++i >= argc || !parse_uint(argv[i], min_elo)) {
                    std::cerr << "Error: " << arg << " requires a non-negative integer\n";
                    return 1;
                }
            }
            else if (arg == "--no-eval") {
                require_eval = false;
            }
            else if (arg == "--plies-to-skip") {
                if (++i >= argc || !parse_uint(argv[i], plies_to_skip)) {
                    std::cerr << "Error: " << arg << " requires a non-negative integer\n";
                    return 1;
                }
            }
            else if (arg == "--eval-perspective") {
                if (++i >= argc) {
                    std::cerr << "Error: " << arg << " requires \"stm\" or \"white\"\n";
                    return 1;
                }
                const std::string_view perspective_arg(argv[i]);
                if (perspective_arg == "stm") {
                    eval_perspective = EvalPerspective::SIDE_TO_MOVE;
                }
                else if (perspective_arg == "white") {
                    eval_perspective = EvalPerspective::WHITE;
                }
                else {
                    std::cerr << "Error: " << arg << " requires \"stm\" or \"white\"\n";
                    return 1;
                }
            }
            else {
                std::cerr << "Error: " << "Unknown option \"" << arg << "\"\n";
                return 1;
            }
        }

        std::filesystem::create_directories(output_dir);
        std::cout << "Parsing: " << pgn_path << " --> " << output_dir << "/ (" << data_src << "_*.bin)\n";

        auto start = std::chrono::steady_clock::now();
        const std::size_t shards = PgnParser::parse_file_to_shards(pgn_path, output_dir, data_src, max_samples, min_elo,
                                                                   require_eval, plies_to_skip, eval_perspective);
        auto end = std::chrono::steady_clock::now();

        double seconds = std::chrono::duration<double>(end - start).count();

        std::cout << "Parsing completed: " << shards << " shards generated in " << seconds
                  << " seconds (max_samples=" << max_samples << ", min_elo=" << min_elo
                  << ", require_eval=" << (require_eval ? "true" : "false")
                  << ", eval_perspective=" << eval_perspective;

        if (!require_eval) std::cout << ", plies_to_skip=" << plies_to_skip;

        std::cout << ")\n";
        return 0;

    } catch (const std::exception& e) {
        std::cerr << "Error: " << e.what() << '\n';
        return 1;
    }
}

void print_help(std::ostream& out, const char* dir_prog)
{
    out << "Usage: " << dir_prog << " <pgn_path> <output_dir> [options]\n\n"
        << "Options:\n"
        << "   --help, -h                        Show this help message and exit\n"
        << "   --prefix <string>                 Data prefix (default: \"data\")\n"
        << "   --max-samples <pos_int>           Max samples per shard, must be > 0 (default: "
        << PgnParser::DEFAULT_MAX_SAMPLES_PER_SHARD << ")\n"
        << "   --min-elo <uint>                  Minimum Elo for both players (default: " << PgnParser::DEFAULT_MIN_ELO
        << ")\n"
        << "   --no-eval                         Do not require eval comments\n"
        << "   --plies-to-skip <uint>            Initial plies to skip when --no-eval is set. Otherwise it is ignored "
           "(default: "
        << PgnParser::DEFAULT_PLIES_TO_SKIP_IF_NO_EVAL << ")\n"
        << "   --eval-perspective <stm|white>    Perspective for evaluation comments in the PGN: \"stm\" "
           "(side-to-move) or \"white\" (default: "
        << PgnParser::DEFAULT_EVAL_PERSPECTIVE << ")\n\n";
}

bool parse_uint(std::string_view arg, std::size_t& out_num)
{
    if (arg.empty()) return false;

    const char* end = arg.data() + arg.size();
    const auto res = std::from_chars(arg.data(), end, out_num);

    return res.ec == std::errc() && res.ptr == end;
}
