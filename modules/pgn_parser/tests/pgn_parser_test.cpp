#include "pgn_parser/pgn_parser.hpp"
#include "nn/move_to_idx.hpp"
#include "nn/encoder.hpp"
#include "test_utils.hpp"
#include <string>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>


static void pgn_parser_eval_comment_test();
static void pgn_parser_game_string_test();
static void pgn_parser_constraints_and_rollback_test();
static void pgn_parser_shards_test();
static void assert_sample_matches(const TrainingSample& actual, const std::string& expected_fen, Move expected_move,
                                  int8_t white_result, int16_t expected_eval, const std::string& test_name,
                                  const std::string& shard_sample);

void pgn_parser_test()
{

    std::cout << "---------pgn_parser test---------\n\n";

    pgn_parser_eval_comment_test();
    pgn_parser_game_string_test();
    pgn_parser_constraints_and_rollback_test();
    pgn_parser_shards_test();
}

static void pgn_parser_eval_comment_test()
{

    const std::string test_name = "pgn_parser_eval_comment_test";

    // Valid CCRL evaluations
    if (PgnParser::parse_eval_comment("+1.40/26 14.25s") != 140) {
        PRINT_TEST_FAILED(test_name, "Failed to parse '+1.40/26 14.25s'");
    }

    if (PgnParser::parse_eval_comment("-0.15/25 36.17s") != -15) {
        PRINT_TEST_FAILED(test_name, "Failed to parse '-0.15/25 36.17s'");
    }

    if (PgnParser::parse_eval_comment("-5.56/19 12.33s white wins by adjudication") != -556) {
        PRINT_TEST_FAILED(test_name, "Failed to parse '-5.56/19 12.33s white wins by adjudication'");
    }

    // Comment with '(...)' inside
    if (PgnParser::parse_eval_comment("(tablebase) +0.01/46 6.29s draw by adjudication") != 1) {
        PRINT_TEST_FAILED(test_name, "Failed to parse '(tablebase) +0.01/46 6.29s draw by adjudication'");
    }

    // Check
    if (PgnParser::parse_eval_comment("+M1/27 48.25s") != TrainingSample::MATE_SCORE - 1) {
        PRINT_TEST_FAILED(test_name, "Failed to parse '+M1/27 48.25s'");
    }

    if (PgnParser::parse_eval_comment("-M12/22 12.82s white wins by adjudication") !=
        -(TrainingSample::MATE_SCORE - 12)) {
        PRINT_TEST_FAILED(test_name, "Failed to parse '-M12/22 12.82s white wins by adjudication'");
    }

    if (PgnParser::parse_eval_comment("#3") != TrainingSample::MATE_SCORE - 3) {
        PRINT_TEST_FAILED(test_name, "Failed to parse '#3'");
    }

    if (PgnParser::parse_eval_comment("[%eval 0.25]") != 25) {
        PRINT_TEST_FAILED(test_name, "Failed to parse '[%eval 0.25]'");
    }

    if (PgnParser::parse_eval_comment("(gxf5) [%clk 0:04:58] [%eval #17,41] 8s") != TrainingSample::MATE_SCORE - 17) {
        PRINT_TEST_FAILED(test_name, "Failed to parse '(gxf5) [%clk 0:04:58] [%eval #17,41] 8s'");
    }

    // Book moves / non-evaluated moves
    if (PgnParser::parse_eval_comment("book") != TrainingSample::NO_EVAL) {
        PRINT_TEST_FAILED(test_name, "'book' should return NO_EVAL");
    }

    if (PgnParser::parse_eval_comment("book 0s") != TrainingSample::NO_EVAL) {
        PRINT_TEST_FAILED(test_name, "'book 0s' should return NO_EVAL");
    }

    if (PgnParser::parse_eval_comment("0s") != TrainingSample::NO_EVAL) {
        PRINT_TEST_FAILED(test_name, "'0s' should return NO_EVAL");
    }

    if (PgnParser::parse_eval_comment("+0.00/1 0s") != TrainingSample::NO_EVAL) {
        PRINT_TEST_FAILED(test_name, "'+0.00/1 0s' should return NO_EVAL");
    }

    if (PgnParser::parse_eval_comment("") != TrainingSample::NO_EVAL) {
        PRINT_TEST_FAILED(test_name, "Empty comment should return NO_EVAL");
    }

    // Tolerance to overflows
    if (PgnParser::parse_eval_comment("+400.00/20 1s") != TrainingSample::MATE_SCORE) {
        PRINT_TEST_FAILED(test_name, "Large positive eval should return MATE_SCORE");
    }

    if (PgnParser::parse_eval_comment("-400.00/20 1s") != -TrainingSample::MATE_SCORE) {
        PRINT_TEST_FAILED(test_name, "Large negative eval should return -MATE_SCORE");
    }
}

static void pgn_parser_game_string_test()
{

    const std::string test_name = "pgn_parser_game_string_test";
    {
        // Standard starting position
        const std::string pgn = R"pgn(
[Event "CCRL 40/15"]
[Site "CCRL"]
[Date "2026.11.01"]
[Round "1082.3.82"]
[White "Erebus 2.2.7 64-bit"]
[Black "Cheng 4.49 64-bit"]
[Result "1-0"]
[ECO "E15"]
[Opening "Queen's Indian"]
[Variation "Nimzovich variation (exaggerated fianchetto)"]
[PlyCount "116"]
[WhiteElo "3455"]
[BlackElo "3383"]

1. e4 {book} e5 {+0.00/1 0s}
2. Nf3 $1 {+0.33/31 30s} (2. Nc3 Nf6) Nc6 {(Bb5) -0.25/28 15s}
3. Bb5 {+0.45/29 20s} 1-0
)pgn";

        std::vector<TrainingSample> samples;
        if (!PgnParser::parse_game_string(pgn, samples)) {
            PRINT_TEST_FAILED(test_name, "parse_game_string returned false on valid game");
        }
        else if (samples.size() != 3) {   // Book moves are ruled out. There must be 3 samples
            PRINT_TEST_FAILED(test_name, "Expected 3 evaluated samples, got " + std::to_string(samples.size()));
        }
        else {
            // First sample: "2. Nf3 $1 {+0.33/31 30s}":
            //    - White's turn
            //    - game_result = 1
            //    - Move: Nf3
            //    - stm_eval_cp = +33
            const uint16_t expected_nf3 =
                static_cast<uint16_t>(MoveToIdx::move_to_idx(Move(Square::G1, Square::F3), false));
            if (samples[0].best_move_idx != expected_nf3 || samples[0].game_result != 1 ||
                samples[0].stm_eval_cp != 33) {
                PRINT_TEST_FAILED(test_name, "Failed to parse first sample '2. Nf3 $1 {+0.33/31 30s}'");
            }

            // Second sample: "(2. Nc3 Nf6) Nc6 {(Bb5) -0.25/28 15s}"
            //    - Black's turn
            //    - game_result = -1
            //    - Move: Nc6
            //    - stm_eval_cp = -25
            const uint16_t expected_nc6 =
                static_cast<uint16_t>(MoveToIdx::move_to_idx(Move(Square::B8, Square::C6), true));
            if (samples[1].best_move_idx != expected_nc6 || samples[1].game_result != -1 ||
                samples[1].stm_eval_cp != -25) {
                PRINT_TEST_FAILED(test_name, "Failed to parse second sample '(2. Nc3 Nf6) Nc6 {(Bb5) -0.25/28 15s}'");
            }

            // Third sample: "3. Bb5 {+0.45/29 20s} 1-0"
            //    - White's turn
            //    - game_result = 1
            //    - Move: Bb5
            //    - stm_eval_cp = +45
            const uint16_t expected_bb5 =
                static_cast<uint16_t>(MoveToIdx::move_to_idx(Move(Square::F1, Square::B5), false));
            if (samples[2].best_move_idx != expected_bb5 || samples[2].game_result != 1 ||
                samples[2].stm_eval_cp != 45) {
                PRINT_TEST_FAILED(test_name, "Failed to parse third sample '3. Bb5 {+0.45/29 20s} 1-0'");
            }
        }
    }

    {
        // FEN starting after 1. e4 e5 2. Nf3, with Black to move
        const std::string fen_game = R"fen(
[Event "Custom FEN Game"]
[Result "0-1"]
[WhiteElo "3200"]
[BlackElo "3200"]
[Variant "From Position"]
[SetUp "1"]
[FEN "rnbqkbnr/pppp1ppp/8/4p3/4P3/5N2/PPPP1PPP/RNBQKB1R b KQkq - 1 2"]

2... Nc6 {-0.25/28 15s} 3. Bb5 {+0.45/29 20s} 0-1
)fen";

        std::vector<TrainingSample> samples;
        if (!PgnParser::parse_game_string(fen_game, samples)) {
            PRINT_TEST_FAILED(test_name, "parse_game_string returned false on valid FEN game");
        }
        else if (samples.size() != 2) {
            PRINT_TEST_FAILED(test_name, "Expected 2 samples from FEN game, got " + std::to_string(samples.size()));
        }
        else {
            // First sample: "2... Nc6 {-0.25/28 15s}":
            //    - Black's turn
            //    - game_result = 1
            //    - Move: Nc6
            //    - stm_eval_cp = -25
            const uint16_t expected_nc6 =
                static_cast<uint16_t>(MoveToIdx::move_to_idx(Move(Square::B8, Square::C6), true));
            if (samples[0].best_move_idx != expected_nc6 || samples[0].game_result != 1 ||
                samples[0].stm_eval_cp != -25) {
                PRINT_TEST_FAILED(test_name, "Failed to parse first sample '2... Nc6 {-0.25/28 15s}'");
            }

            // Second sample: "3. Bb5 {+0.45/29 20s}"
            //    - White's turn
            //    - game_result = -1
            //    - Move: Bb5
            //    - stm_eval_cp = +45
            const uint16_t expected_bb5 =
                static_cast<uint16_t>(MoveToIdx::move_to_idx(Move(Square::F1, Square::B5), false));
            if (samples[1].best_move_idx != expected_bb5 || samples[1].game_result != -1 ||
                samples[1].stm_eval_cp != 45) {
                PRINT_TEST_FAILED(test_name, "Failed to parse second sample '3. Bb5 {+0.45/29 20s}'");
            }
        }
    }

    {
        const std::string zero_castling = R"(
[Event "Zero Castling"]
[Result "1-0"]
[WhiteElo "3200"]
[BlackElo "3200"]
[Variant "From Position"]
[SetUp "1"]
[FEN "r3k3/8/8/8/8/8/8/4K2R w Kq - 0 1"]

1. 0-0 {+0.50/20 5s} 0-0-0?! {-0.20/20 5s} 1-0
)";

        const std::string standard_castling = R"(
[Event "Standard Castling"]
[Result "1-0"]
[WhiteElo "3200"]
[BlackElo "3200"]
[Variant "From Position"]
[SetUp "1"]
[FEN "r3k3/8/8/8/8/8/8/4K2R w Kq - 0 1"]

1. O-O {+0.50/20 5s} O-O-O?! {-0.20/20 5s} 1-0
)";

        std::vector<TrainingSample> zero_samples;
        std::vector<TrainingSample> standard_samples;
        if (!PgnParser::parse_game_string(zero_castling, zero_samples) ||
            !PgnParser::parse_game_string(standard_castling, standard_samples)) {
            PRINT_TEST_FAILED(test_name, "parse_game_string returned false on castling game");
        }
        else if (zero_samples.size() != 2 || standard_samples.size() != 2 ||
                 zero_samples[0].best_move_idx != standard_samples[0].best_move_idx ||
                 zero_samples[1].best_move_idx != standard_samples[1].best_move_idx ||
                 zero_samples[0].game_result != 1 || standard_samples[0].game_result != 1 ||
                 zero_samples[1].game_result != -1 || standard_samples[1].game_result != -1 ||
                 zero_samples[0].stm_eval_cp != 50 || standard_samples[0].stm_eval_cp != 50 ||
                 zero_samples[1].stm_eval_cp != -20 || standard_samples[1].stm_eval_cp != -20) {
            PRINT_TEST_FAILED(test_name, "Zero castling and standard castling returned unexpected results");
        }
    }

    {
        const std::string white_perspective_eval = R"(
[Event "White Perspective Evaluation Game"]
[Result "1-0"]

1. e4 {[%eval +0.25]} e5 { [%eval 0.40] }
2. Nf3 { [%eval #12]} Nc6 {  [%eval #-11]  }
3. Bb5 a6 1-0
)";

        std::vector<TrainingSample> samples;
        if (!PgnParser::parse_game_string(white_perspective_eval, samples, 0, false, 0, EvalPerspective::WHITE)) {
            PRINT_TEST_FAILED(test_name, "No sample was extracted from white_perspective_eval valid game");
        }
        else if (samples.size() != 6) {
            PRINT_TEST_FAILED(
                test_name,
                "expected 6 samples from white_perspective_eval game, got " + std::to_string(samples.size()));
        }
        else if (samples[0].stm_eval_cp != 25 || samples[1].stm_eval_cp != -40 ||
                 samples[2].stm_eval_cp != TrainingSample::MATE_SCORE - 12 ||
                 samples[3].stm_eval_cp != TrainingSample::MATE_SCORE - 11 ||
                 samples[4].stm_eval_cp != TrainingSample::NO_EVAL ||
                 samples[5].stm_eval_cp != TrainingSample::NO_EVAL) {
            PRINT_TEST_FAILED(test_name, "Failed to convert White's perspective eval into stm");
        }
    }
}

static void pgn_parser_constraints_and_rollback_test()
{

    const std::string test_name = "pgn_parser_constraints_and_rollback_test";

    // Game with elo below the threshold
    const std::string low_elo_game = R"(
[Event "CCRL 40/15"]
[Site "CCRL"]
[Date "2026.11.03"]
[Round "1082.4.522"]
[White "Thom 1.1.0 64-bit"]
[Black "Ratsu 2.1.0 64-bit"]
[Result "1-0"]
[Opening "Sicilian"]
[WhiteElo "3116"]
[BlackElo "2868"]

1. e4 {+0.20/20} e5 {-0.20/20} 1-0
)";

    const std::size_t min_elo = 3000;
    std::vector<TrainingSample> samples;

    PgnParser::parse_game_string(low_elo_game, samples, min_elo);
    if (!samples.empty()) {
        PRINT_TEST_FAILED(test_name, "Low Elo game (< min_elo = 3000) should produce 0 samples");
    }

    // Game with a non-standard variant
    const std::string non_std_variation = R"nonstd(
[Event "F/S Return Match"] 
[Site "Belgrade, Serbia JUG"] 
[Date "1992.11.04"] 
[Round "29"] 
[White "Fischer, Robert J."]
[Black "Spassky, Boris V."] 
[Result "1/2-1/2"]
[Variant "Chess960"]

1. e4 {+0.20/20} e5 {-0.20/20} 1/2-1/2
)nonstd";

    PgnParser::parse_game_string(non_std_variation, samples, 0);
    if (!samples.empty()) {
        PRINT_TEST_FAILED(test_name, "Non-standard variation should produce 0 samples");
    }

    // Unknown result game
    const std::string unknown_result_game = R"(
[Event "Unfinished"] 
[Result "*"]
[WhiteElo "3200"]
[BlackElo "3200"]

1. e4 {+0.20/20} e5 {-0.20/20} *
)";

    PgnParser::parse_game_string(unknown_result_game, samples);
    if (!samples.empty()) {
        PRINT_TEST_FAILED(test_name, "Unknown result game should produce 0 samples");
    }

    // Invalid game followed by a valid one
    const std::string invalid_then_valid_game = R"(
[Event "Invalid Game"] 
[Result "1-0"]
[WhiteElo "3200"]
[BlackElo "3200"]

1. e4 {+0.20/20} e5 {-0.20/20} 2. Qz9 {+1.00/20} 1-0

[Event "Valid Game"] 
[Result "0-1"]
[WhiteElo "3200"]
[BlackElo "3200"]

1. d4 {+0.15/20} d5 {-0.10/20} 0-1
)";

    PgnParser::parse_game_string(invalid_then_valid_game, samples);
    if (samples.size() != 2) {
        PRINT_TEST_FAILED(test_name,
                          "Rollback failed: expected 2 samples from valid game, got " + std::to_string(samples.size()));
    }
    else if (samples[0].game_result != -1 || samples[0].stm_eval_cp != 15 || samples[1].game_result != 1 ||
             samples[1].stm_eval_cp != -10) {
        PRINT_TEST_FAILED(test_name, "Samples from second valid game do not match expected values");
    }

    const std::string no_eval_game = R"(
[Event "No Eval Game"] 
[Result "1-0"]
[WhiteElo "2550"]
[BlackElo "2520"]

1. e4 e5 2. Nf3 Nc6 3. Bb5 a6 4. Ba4 Nf6 5. O-O Be7 6. Re1 1-0
)";

    PgnParser::parse_game_string(no_eval_game, samples, 2400, false);
    // 11 plies total - 8 skipped = 3 samples (5. O-O Be7 6. Re1)
    const std::size_t expected_samples =
        (PgnParser::DEFAULT_PLIES_TO_SKIP_IF_NO_EVAL <= 11) ? (11 - PgnParser::DEFAULT_PLIES_TO_SKIP_IF_NO_EVAL) : 0;

    if (samples.size() != expected_samples) {
        PRINT_TEST_FAILED(test_name,
                          "Expected " + std::to_string(expected_samples) + " samples when require_eval=false, got " +
                              std::to_string(samples.size()));
    }
    else if (samples.size() >= 2 &&
             (samples[0].game_result != 1 || samples[0].stm_eval_cp != TrainingSample::NO_EVAL ||
              samples[1].game_result != -1 || samples[1].stm_eval_cp != TrainingSample::NO_EVAL)) {
        PRINT_TEST_FAILED(test_name, "Samples from no_eval_game do not match expected values");
    }

    // Custom plies_to_skip
    PgnParser::parse_game_string(no_eval_game, samples, 2400, false, 0);
    if (samples.size() != 11) {
        PRINT_TEST_FAILED(test_name, "Expected 11 samples when plies_to_skip=0, got " + std::to_string(samples.size()));
    }

    PgnParser::parse_game_string(no_eval_game, samples, 2400, false, 11);
    if (!samples.empty()) {
        PRINT_TEST_FAILED(test_name, "Expected 0 samples when plies_to_skip=11, got " + std::to_string(samples.size()));
    }

    const std::string missing_result_game = R"(
[Event "Missing Result Game"] 
[WhiteElo "2550"]
[BlackElo "2520"]

1. e4 {+0.20/20} e5 {-0.20/20} 1-0
)";

    PgnParser::parse_game_string(missing_result_game, samples, 2400);
    if (!samples.empty()) {
        PRINT_TEST_FAILED(test_name, "Game without 'Result' header should produce 0 samples.");
    }

    const std::string malformed_then_valid_game = R"(
[Event "Malformed Game"
[Result "1-0"]
[WhiteElo "2550"]
[BlackElo "2520"]

1. e4 {+0.20/20} e5 {-0.20/20} 1-0

[Event "Valid Game"] 
[Result "0-1"]
[WhiteElo "3200"]
[BlackElo "3200"]

1. d4 {+0.15/20} d5 {-0.10/20} 0-1
)";

    PgnParser::parse_game_string(malformed_then_valid_game, samples, 2400);
    if (samples.size() != 2 || samples[0].stm_eval_cp != 15 || samples[1].stm_eval_cp != -10) {
        PRINT_TEST_FAILED(test_name, "Malformed header game should be discarded before continuing with the next game");
    }

    const std::string unknown_elo_game = R"(
[Event "Game"]
[Result "1-0"]

1. e4 {+0.20/20} e5 {-0.20/20} 1-0
)";

    PgnParser::parse_game_string(unknown_elo_game, samples, 0);
    if (samples.size() != 2 || samples[0].stm_eval_cp != 20 || samples[1].stm_eval_cp != -20 ||
        samples[0].game_result != 1 || samples[1].game_result != -1) {
        PRINT_TEST_FAILED(test_name, "Game without Elo headers should be parsed when min_elo is 0");
    }
}

static void pgn_parser_shards_test()
{

    const std::string test_name = "pgn_parser_shards_test";

    const std::filesystem::path temp_dir = std::filesystem::temp_directory_path() / "pgn_parser_shards_test";
    std::filesystem::remove_all(temp_dir);
    std::filesystem::create_directories(temp_dir);

    const std::filesystem::path pgn_file = temp_dir / "sample.pgn";
    const std::filesystem::path out_dir = temp_dir / "shards";

    {
        std::ofstream out(pgn_file);

        out << R"(    
[Event "Game 1"] 
[Result "1-0"]
[WhiteElo "3200"]
[BlackElo "3200"]

1. e4 {+0.20/20} e5 {-0.20/20} 2. Nf3 {+0.30/22} 1-0

[Event "Game 2"] 
[Result "1/2-1/2"]
[WhiteElo "3100"]
[BlackElo "3100"]

1. d4 {+0.15/20} d5 {-0.10/20} 2. c4 {+0.05/21} 1/2-1/2
)";
    }

    std::size_t max_samples_per_shard = 4;
    // In the pgn above, there are 6 samples to encode, so they must be distributed
    // across two shards (4 in 000.bin and 2 in 001.bin)
    const std::size_t num_shards =
        PgnParser::parse_file_to_shards(pgn_file.string(), out_dir.string(), "ccrl", max_samples_per_shard);

    if (num_shards != 2) {
        PRINT_TEST_FAILED(test_name, "Expected 2 shards, got " + std::to_string(num_shards));
        std::filesystem::remove_all(temp_dir);
        return;
    }

    const std::filesystem::path shard0 = out_dir / "ccrl_000.bin";
    const std::filesystem::path shard1 = out_dir / "ccrl_001.bin";

    if (!std::filesystem::exists(shard0) || !std::filesystem::exists(shard1)) {
        PRINT_TEST_FAILED(test_name, "Expected shard files 'ccrl_000.bin' and 'ccrl_001.bin' do not exist");
        std::filesystem::remove_all(temp_dir);
        return;
    }

    if (std::filesystem::file_size(shard0) != 4 * sizeof(TrainingSample) ||
        std::filesystem::file_size(shard1) != 2 * sizeof(TrainingSample)) {
        PRINT_TEST_FAILED(test_name, "Shard binary files do not have expected sizes");
        std::filesystem::remove_all(temp_dir);
        return;
    }

    // Check if we can get back the samples from shards
    std::vector<TrainingSample> from_shard0(4);
    {
        std::ifstream in(shard0, std::ios::binary);
        in.read(reinterpret_cast<char*>(from_shard0.data()), static_cast<std::streamsize>(4 * sizeof(TrainingSample)));
    }

    std::vector<TrainingSample> from_shard1(2);
    {
        std::ifstream in(shard1, std::ios::binary);
        in.read(reinterpret_cast<char*>(from_shard1.data()), static_cast<std::streamsize>(2 * sizeof(TrainingSample)));
    }

    // First sample (from_shard0[0]): Starting position, white moves 1. e4 {+0.20/20}, game result 1-0
    assert_sample_matches(from_shard0[0], "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
                          Move(Square::E2, Square::E4), 1, 20, test_name, "shard0[0]");

    // Second sample (from_shard0[1]): After 1. e4, black moves 1. e5 {-0.20/20}, game result 1-0
    assert_sample_matches(from_shard0[1], "rnbqkbnr/pppppppp/8/8/4P3/8/PPPP1PPP/RNBQKBNR b KQkq - 0 1",
                          Move(Square::E7, Square::E5), 1, -20, test_name, "shard0[1]");

    // Third sample (from_shard0[2]): After 1. e4 e5, white moves 2. Nf3 {+0.30/22}, game result 1-0
    assert_sample_matches(from_shard0[2], "rnbqkbnr/pppp1ppp/8/4p3/4P3/8/PPPP1PPP/RNBQKBNR w KQkq - 0 2",
                          Move(Square::G1, Square::F3), 1, 30, test_name, "shard0[2]");

    // Fourth sample (from_shard0[3]): Starting position, white moves 1. d4 {+0.15/20}, game result 1/2-1/2
    assert_sample_matches(from_shard0[3], "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1",
                          Move(Square::D2, Square::D4), 0, 15, test_name, "shard0[3]");

    // Fifth sample (from_shard1[0]): After 1. d4, black moves 1. d5 {-0.10/20}, game result 1/2-1/2
    assert_sample_matches(from_shard1[0], "rnbqkbnr/pppppppp/8/8/3P4/8/PPP1PPPP/RNBQKBNR b KQkq - 0 1",
                          Move(Square::D7, Square::D5), 0, -10, test_name, "shard1[0]");

    // Sixth sample (from_shard1[1]): After 1. d4 d5, white moves 2. c4 {+0.05/21}, game result 1/2-1/2
    assert_sample_matches(from_shard1[1], "rnbqkbnr/ppp1pppp/8/3p4/3P4/8/PPP1PPPP/RNBQKBNR w KQkq - 0 2",
                          Move(Square::C2, Square::C4), 0, 5, test_name, "shard1[1]");

    std::filesystem::remove_all(temp_dir);
}

static void assert_sample_matches(const TrainingSample& actual, const std::string& expected_fen, Move expected_move,
                                  int8_t white_result, int16_t expected_eval, const std::string& test_name,
                                  const std::string& shard_sample)
{

    Board expected_board;
    expected_board.load_fen(expected_fen);
    const TrainingSample expected = Encoder::encode_board(expected_board, expected_move, white_result, expected_eval);

    for (int i = 0; i < 12; i++) {
        if (actual.bitboards[i] != expected.bitboards[i]) {
            PRINT_TEST_FAILED(test_name, shard_sample + ": mismatch in bitboard[" + std::to_string(i) + "]");
            return;
        }
    }

    if (actual.castling != expected.castling || actual.en_passant_square != expected.en_passant_square ||
        actual.rule50 != expected.rule50 || actual.game_result != expected.game_result ||
        actual.best_move_idx != expected.best_move_idx || actual.stm_eval_cp != expected.stm_eval_cp) {
        PRINT_TEST_FAILED(test_name, shard_sample + ": data mismatch");
    }
}