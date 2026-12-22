#pragma once

/**
 * @file pgn_parser.hpp
 * @brief PGN parser services.
 * 
 * Portable Game Notation (PGN) parser declarations for extracting TrainingSamples from PGN games and files.
 * 
 */

#include "nn/training_sample.hpp"
#include <string_view>
#include <vector>
#include <string>
#include <cstdint>
#include <cstddef>
#include <ostream>

/**
 * @brief EvalPerspective
 * 
 * Perspective used in the evaluation comments of a PGN.
 *    - `SIDE_TO_MOVE`: Side-to-move perspective. Positive means an advantage for the side-to-move (negative otherwise).
 *    - `WHITE`: White's perspective. Positive always means an advantage for White (negative otherwise).
 */
enum class EvalPerspective
{
    SIDE_TO_MOVE,
    WHITE
};

/**
 * @brief EvalPerspective operator<<
 * 
 * Overloads the `<<` operator to print an `EvalPerspective` value.
 * 
 * @param[out] os The output stream.
 * @param[in] eval_perspective The perspective to print.
 */
inline std::ostream& operator<<(std::ostream& os, EvalPerspective eval_perspective)
{
    switch (eval_perspective) {
    case EvalPerspective::SIDE_TO_MOVE: os << "stm"; break;
    case EvalPerspective::WHITE: os << "white"; break;
    }

    return os;
}

/**
 * @brief PgnParser
 * 
 * Utility class for converting Portable Game Notation (PGN) games and evaluation comments into TrainingSamples.
 * 
 * @note Non-instantiable utility class (all methods are static).
 * 
 */
class PgnParser
{
public:
    /**
     * @brief Minimum elo that players of a game must have to consider it for training.
     */
    static constexpr std::size_t DEFAULT_MIN_ELO = 0;

    /**
     * @brief Maximum number of samples stored in each shard.
     */
    static constexpr std::size_t DEFAULT_MAX_SAMPLES_PER_SHARD = 1'000'000;

    /**
     * @brief Initial plies skipped per game when move evaluations are not required. 
     */
    static constexpr std::size_t DEFAULT_PLIES_TO_SKIP_IF_NO_EVAL = 8;

    /**
     * @brief Default perspective for PGN evaluation comments.
     */
    static constexpr EvalPerspective DEFAULT_EVAL_PERSPECTIVE = EvalPerspective::SIDE_TO_MOVE;

    PgnParser() = delete;

    /**
     * @brief parse_file_to_shards
     * 
     * Parses a PGN file and writes all the resulting TrainingSamples into fragmented binary files (shards):
     * `<output_dir>/<data_src>_000.bin`, `<output_dir>/<data_src>_001.bin`, etc.
     * 
     * @note Supports CCRL evaluation comments and the `[%eval` format. 
     * `plies_to_skip` is ignored if `require_eval` is `true`.
     * 
     * @param[in] pgn_path Path where the PGN file is located.
     * @param[in] output_dir Path where the shard will be located. Used in the final shard filename.
     * @param[in] data_src Origin of the data. Used in the final shard filename. 
     * @param[in] max_samples_per_shard Maximum number of samples stored in each shard. Default = `DEFAULT_MAX_SAMPLES_PER_SHARD`.
     * @param[in] min_elo Minimum elo that players of a game must have to consider it. Default = `DEFAULT_MIN_ELO`.
     * @param[in] require_eval If `true`, only the moves with a valid evaluation comment are stored. Default = `true`.
     * @param[in] plies_to_skip Number of initial plies to skip if `require_eval` is `false` (otherwise it is ignored). Default = `DEFAULT_PLIES_TO_SKIP_IF_NO_EVAL`.
     * @param[in] eval_perspective Perspective of the evaluation comments in the PGN. Default = `DEFAULT_EVAL_PERSPECTIVE`.
     * 
     * @return Number of shard files written (0 if `max_samples_per_shard` is 0, the file cannot be opened or is not found).
     */
    static std::size_t parse_file_to_shards(const std::string& pgn_path, const std::string& output_dir,
                                            const std::string& data_src = "data",
                                            std::size_t max_samples_per_shard = DEFAULT_MAX_SAMPLES_PER_SHARD,
                                            std::size_t min_elo = DEFAULT_MIN_ELO, bool require_eval = true,
                                            std::size_t plies_to_skip = DEFAULT_PLIES_TO_SKIP_IF_NO_EVAL,
                                            EvalPerspective eval_perspective = DEFAULT_EVAL_PERSPECTIVE);

    /**
     * @brief parse_game_string
     *  
     * Parses one or more PGN games from a string and stores their encoded boards in `out_samples`.
     * 
     * @note Clears `out_samples` before parsing. `plies_to_skip` is ignored if `require_eval` is `true`.
     * 
     * @param[in] pgn_text PGN string with one or more games.
     * @param[out] out_samples Output vector that will contain the encoded samples.
     * @param[in] min_elo Minimum elo that players of a game must have to consider it. Default = `DEFAULT_MIN_ELO`.
     * @param[in] require_eval If `true`, only the moves with a valid evaluation comment are stored. Default = `true`.
     * @param[in] plies_to_skip Number of initial plies to skip if `require_eval` is `false` (otherwise it is ignored). Default = `DEFAULT_PLIES_TO_SKIP_IF_NO_EVAL`.
     * @param[in] eval_perspective Perspective of the evaluation comments in the PGN. Default = `DEFAULT_EVAL_PERSPECTIVE`.
     * 
     * @return bool
     * @retval true if at least one valid sample was extracted.
     * @retval false otherwise.
     */
    static bool parse_game_string(std::string_view pgn_text, std::vector<TrainingSample>& out_samples,
                                  std::size_t min_elo = DEFAULT_MIN_ELO, bool require_eval = true,
                                  std::size_t plies_to_skip = DEFAULT_PLIES_TO_SKIP_IF_NO_EVAL,
                                  EvalPerspective eval_perspective = DEFAULT_EVAL_PERSPECTIVE);

    /**
     * @brief parse_eval_comment
     * 
     * Parses a PGN evaluation comment and returns the signed evaluation in centipawns as written.
     * 
     * @note Expects `comment` without enclosing braces.
     * Supports CCRL evaluation comments (e.g. `+1.40/26 14.25s`) and 
     * the standard with `[%eval` (e.g. `(gxf5) [%eval #17,41] 8s`).
     * Evaluations with book move indication or depth <= 1 return `TrainingSample::NO_EVAL`.
     * 
     * @param[in] comment Evaluation comment without enclosing braces.
     * 
     * @return Signed evaluation in centipawns, or `TrainingSample::NO_EVAL` if there is no valid evaluation.
     */
    static int16_t parse_eval_comment(std::string_view comment);
};
