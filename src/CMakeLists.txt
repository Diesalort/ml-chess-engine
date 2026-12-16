add_executable(main main.cpp)
add_executable(pgn_to_shards pgn_to_shards.cpp)

target_link_libraries(main PRIVATE
   chess
)

target_link_libraries(pgn_to_shards PRIVATE
   chess
   pgn_parser
)
