cmake_minimum_required(VERSION 3.16)
project(orderbook CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(ORDERBOOK_SANITIZE "Build with ASan and UBSan" OFF)
option(ORDERBOOK_WERROR "Treat warnings as errors" OFF)
if(ORDERBOOK_WERROR)
  add_compile_options(-Werror)
endif()
add_compile_options(-Wall -Wextra -Wpedantic -Wshadow -Wconversion)
if(ORDERBOOK_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all)
  add_link_options(-fsanitize=address,undefined)
endif()

add_library(orderbook
  src/backtest.cpp src/market_sim.cpp src/exchange.cpp src/itch.cpp src/itch_auction.cpp src/itch_match.cpp src/journal.cpp
  src/order_book.cpp)
target_include_directories(orderbook PUBLIC include)

add_executable(orderbook_cli src/main.cpp)
target_link_libraries(orderbook_cli PRIVATE orderbook)

add_executable(itch_replay src/itch_main.cpp)
target_link_libraries(itch_replay PRIVATE orderbook)

add_executable(itch_match src/itch_match_main.cpp)
target_link_libraries(itch_match PRIVATE orderbook)

add_executable(itch_auction src/itch_auction_main.cpp)
target_link_libraries(itch_auction PRIVATE orderbook)

add_executable(itch_backtest src/backtest_main.cpp)
target_link_libraries(itch_backtest PRIVATE orderbook)

add_executable(itch_filter src/itch_filter_main.cpp)
target_link_libraries(itch_filter PRIVATE orderbook)

add_executable(orderbook_server src/server.cpp)
target_link_libraries(orderbook_server PRIVATE orderbook)

add_executable(flow_bench bench/flow_bench.cpp)
target_link_libraries(flow_bench PRIVATE orderbook)

add_executable(orderbook_bench bench/bench.cpp)
target_link_libraries(orderbook_bench PRIVATE orderbook)

add_executable(server_bench bench/server_bench.cpp)

enable_testing()
add_executable(unit_tests tests/unit_tests.cpp)
target_link_libraries(unit_tests PRIVATE orderbook)
add_test(NAME unit COMMAND unit_tests)

add_executable(id_map_test tests/id_map_test.cpp)
target_link_libraries(id_map_test PRIVATE orderbook)
add_test(NAME id_map COMMAND id_map_test)

add_executable(ladder_test tests/ladder_test.cpp)
target_link_libraries(ladder_test PRIVATE orderbook)
add_test(NAME ladder COMMAND ladder_test)

add_executable(itch_test tests/itch_test.cpp)
target_link_libraries(itch_test PRIVATE orderbook)
add_test(NAME itch COMMAND itch_test)

add_executable(market_test tests/market_test.cpp)
target_link_libraries(market_test PRIVATE orderbook)
add_test(NAME market COMMAND market_test)

add_executable(market_sim_test tests/market_sim_test.cpp)
target_link_libraries(market_sim_test PRIVATE orderbook)
add_test(NAME market_sim COMMAND market_sim_test)

add_executable(journal_test tests/journal_test.cpp)
target_link_libraries(journal_test PRIVATE orderbook)
add_test(NAME journal COMMAND journal_test)

add_executable(fuzz_test tests/fuzz_test.cpp)
target_link_libraries(fuzz_test PRIVATE orderbook)
# Independent seed ranges, so that `ctest -j` can run them side by side.
foreach(shard RANGE 3)
  math(EXPR first "${shard} * 25")
  add_test(NAME fuzz_${shard} COMMAND fuzz_test 25 ${first})
endforeach()

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  add_test(NAME server COMMAND Python3::Interpreter
    ${CMAKE_SOURCE_DIR}/tests/server_test.py $<TARGET_FILE:orderbook_server>)
  add_test(NAME power COMMAND Python3::Interpreter
    ${CMAKE_SOURCE_DIR}/tests/power_test.py $<TARGET_FILE:orderbook_cli>)
  set_tests_properties(power PROPERTIES SKIP_RETURN_CODE 77)
endif()

add_test(NAME cli COMMAND ${CMAKE_COMMAND}
  -DCLI=$<TARGET_FILE:orderbook_cli> -DDIR=${CMAKE_SOURCE_DIR}/tests
  -P ${CMAKE_SOURCE_DIR}/tests/cli_test.cmake)
