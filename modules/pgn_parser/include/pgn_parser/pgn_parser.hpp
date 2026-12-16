#pragma once

#include "chess/board.hpp"
#include "nn/training_sample.hpp"
#include <string_view>
#include <vector>
#include <string>
#include <cstdint>

class PgnParser
{
public:
    // Min elo that players of a game must have to consider it for training
    static constexpr std::size_t DEFAULT_MIN_ELO = 3000;

    // Max number of samples per shard
    static constexpr std::size_t DEFAULT_MAX_SAMPLES_PER_SHARD = 1'000'000;

    // If moves do not have eval, skip the first specified plies
    static constexpr std::size_t DEFAULT_PLIES_TO_SKIP_IF_NO_EVAL = 8;

    PgnParser() = delete;

    /**
     * Parses a PGN file (supporting CCRL evaluation comments) and writes all
     * TrainingSamples into fragmented binary files (shards):
     * <output_dir>/<data_src>_000.bin, <output_dir>/<data_src>_001.bin, etc
     * Returns the number of shards
     */
    static std::size_t parse_file_to_shards(const std::string& pgn_path, const std::string& output_dir,
                                            const std::string& data_src = "data",
                                            std::size_t max_samples_per_shard = DEFAULT_MAX_SAMPLES_PER_SHARD,
                                            std::size_t min_elo = DEFAULT_MIN_ELO, bool require_eval = true,
                                            std::size_t plies_to_skip = DEFAULT_PLIES_TO_SKIP_IF_NO_EVAL);

    /**
     * Parses a single PGN game and returns its encoded boards in out_samples.
     * Return true if the game was parsed successfully, false otherwise.
     */
    static bool parse_game_string(std::string_view pgn_text, std::vector<TrainingSample>& out_samples,
                                  std::size_t min_elo = DEFAULT_MIN_ELO, bool require_eval = true,
                                  std::size_t plies_to_skip = DEFAULT_PLIES_TO_SKIP_IF_NO_EVAL);

    /**
     * Parses a PGN evaluation comment without enclosing braces (e.g. "+1.40/26 14.25s", "(gxf5) [%eval #17,41] 8s")
     * and returns the signed evaluation in centipawns as written,
     * or TrainingSample::NO_EVAL if the comment does not contain a valid evaluation.
     */
    static int16_t parse_eval_comment(std::string_view comment);
};
