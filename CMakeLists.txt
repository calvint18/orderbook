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
# The programs that use the network are only tested on Linux.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(network_default ON)
else()
  set(network_default OFF)
endif()
option(ORDERBOOK_NETWORK "Build the server, the trader and their tests" ${network_default})
add_compile_options(-Wall -Wextra -Wpedantic -Wshadow -Wconversion)
# Simulated days must come out the same on every machine, so never fuse a
# multiplication and an addition into one rounding.
add_compile_options(-ffp-contract=off)
if(ORDERBOOK_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all)
  add_link_options(-fsanitize=address,undefined)
endif()

add_library(orderbook
  src/backtest.cpp src/exchange_sim.cpp src/fast_path.cpp src/order_session.cpp src/market_sim.cpp src/trading_day.cpp src/exchange.cpp src/itch.cpp src/itch_auction.cpp src/itch_match.cpp src/journal.cpp src/pair_arbitrage.cpp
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

add_executable(arena src/arena_main.cpp)
target_link_libraries(arena PRIVATE orderbook)

add_executable(itch_stats src/itch_stats_main.cpp)
target_link_libraries(itch_stats PRIVATE orderbook)

add_executable(signal_export src/signal_export_main.cpp)
target_link_libraries(signal_export PRIVATE orderbook)

add_executable(signal_backtest src/signal_backtest_main.cpp)
target_link_libraries(signal_backtest PRIVATE orderbook)

add_executable(queue_backtest src/queue_backtest_main.cpp)
target_link_libraries(queue_backtest PRIVATE orderbook)

add_executable(pair_arbitrage src/pair_arbitrage_main.cpp)
target_link_libraries(pair_arbitrage PRIVATE orderbook)

add_executable(itch_filter src/itch_filter_main.cpp)
target_link_libraries(itch_filter PRIVATE orderbook)

if(ORDERBOOK_NETWORK)
  add_executable(orderbook_server src/server.cpp)
  target_link_libraries(orderbook_server PRIVATE orderbook)

  add_executable(practice_exchange src/practice_exchange_main.cpp)
  target_link_libraries(practice_exchange PRIVATE orderbook)

  add_executable(trader src/trader_main.cpp)
  target_link_libraries(trader PRIVATE orderbook)

  add_executable(server_bench bench/server_bench.cpp)
endif()

add_executable(flow_bench bench/flow_bench.cpp)
target_link_libraries(flow_bench PRIVATE orderbook)

add_executable(tick_bench bench/tick_bench.cpp)
target_link_libraries(tick_bench PRIVATE orderbook)

add_executable(orderbook_bench bench/bench.cpp)
target_link_libraries(orderbook_bench PRIVATE orderbook)

enable_testing()
add_executable(unit_tests tests/unit_tests.cpp)
target_link_libraries(unit_tests PRIVATE orderbook)
add_test(NAME unit COMMAND unit_tests)

add_executable(id_map_test tests/id_map_test.cpp)
target_link_libraries(id_map_test PRIVATE orderbook)
add_test(NAME id_map COMMAND id_map_test)

foreach(name feed_book risk fast_path queue_backtest pair_arbitrage)
  add_executable(${name}_test tests/${name}_test.cpp)
  target_link_libraries(${name}_test PRIVATE orderbook)
  add_test(NAME ${name} COMMAND ${name}_test)
endforeach()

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

add_executable(trading_day_test tests/trading_day_test.cpp)
target_link_libraries(trading_day_test PRIVATE orderbook)
add_test(NAME trading_day COMMAND trading_day_test)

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

# The hardware design, on a made-up day, if Verilator is installed.
find_program(VERILATOR verilator)
if(VERILATOR)
  add_executable(hardware_day tests/hardware_day.cpp)
  target_link_libraries(hardware_day PRIVATE orderbook)
  # A small table, which gets crowded, and one that is larger than the price levels.
  foreach(sets 8 14)
    add_test(NAME hardware_${sets} COMMAND sh -c "$<TARGET_FILE:hardware_day> hardware${sets}.itch && \
      ${CMAKE_SOURCE_DIR}/hardware/build.sh ${CMAKE_BINARY_DIR}/hardware${sets} ${sets} 2 && \
      ./hardware${sets}/hardware_test hardware${sets}.itch TEST")
  endforeach()
  # The version for a real board, with every bit on its serial line.
  add_test(NAME board COMMAND sh -c "$<TARGET_FILE:hardware_day> board.itch 20000 34260 && \
    ${CMAKE_SOURCE_DIR}/hardware/board_test.sh ${CMAKE_BINARY_DIR}/board board.itch TEST")
else()
  message(STATUS "Not run here: hardware_8, hardware_14, board (they need Verilator)")
endif()

# The exchange and the trader as two programs, over a network that loses packets.
if(ORDERBOOK_NETWORK)
  add_test(NAME live COMMAND ${CMAKE_SOURCE_DIR}/tests/live_test.sh $<TARGET_FILE_DIR:trader>)
else()
  message(STATUS "Not run here: live, server (the network programs are only tested on Linux)")
endif()

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  if(ORDERBOOK_NETWORK)
    add_test(NAME server COMMAND Python3::Interpreter
      ${CMAKE_SOURCE_DIR}/tests/server_test.py $<TARGET_FILE:orderbook_server>)
  endif()
  add_test(NAME tournament COMMAND Python3::Interpreter
    ${CMAKE_SOURCE_DIR}/tests/tournament_test.py $<TARGET_FILE:arena>)
  add_test(NAME power COMMAND Python3::Interpreter
    ${CMAKE_SOURCE_DIR}/tests/power_test.py $<TARGET_FILE:orderbook_cli>)
  set_tests_properties(power PROPERTIES SKIP_RETURN_CODE 77)
else()
  message(STATUS "Not run here: tournament, power, and on Linux server (they need Python 3)")
endif()

add_test(NAME cli COMMAND ${CMAKE_COMMAND}
  -DCLI=$<TARGET_FILE:orderbook_cli> -DDIR=${CMAKE_SOURCE_DIR}/tests
  -P ${CMAKE_SOURCE_DIR}/tests/cli_test.cmake)

set(number 0)
foreach(bad "nan;A/B" "1x;A/B" "1;AB" "1;A/A")
  math(EXPR number "${number} + 1")
  add_test(NAME pair_arbitrage_refuses_${number} COMMAND pair_arbitrage - ${bad})
  set_tests_properties(pair_arbitrage_refuses_${number} PROPERTIES
    PASS_REGULAR_EXPRESSION "usage: pair_arbitrage|not a pair")
endforeach()
