cmake_minimum_required(VERSION 3.16)

project(yubi_challenge VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra -Wpedantic)
elseif(MSVC)
    add_compile_options(/W4)
endif()

add_library(yubi_core STATIC
    src/core/config.cpp
)

target_include_directories(yubi_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

add_library(yubi_order_book STATIC
    src/order_book/order_book.cpp
    src/order_book/matching_engine.cpp
)

target_link_libraries(yubi_order_book PUBLIC yubi_core)

add_library(yubi_execution STATIC
    src/execution/ledger.cpp
)

target_link_libraries(yubi_execution PUBLIC yubi_core)

add_library(yubi_risk STATIC
    src/risk/risk_guard.cpp
)

target_link_libraries(yubi_risk PUBLIC yubi_core)

add_library(yubi_simulator STATIC
    src/simulator/trader_agents.cpp
    src/simulator/market_simulator.cpp
)

target_link_libraries(yubi_simulator PUBLIC
    yubi_core
    yubi_order_book
    yubi_execution
    yubi_risk
)

add_library(yubi_signals STATIC
    src/signals/market_features.cpp
    src/signals/toxicity.cpp
)

target_link_libraries(yubi_signals PUBLIC
    yubi_core
    yubi_order_book
    yubi_simulator
)

add_library(yubi_strategy STATIC
    src/strategy/market_maker.cpp
    src/strategy/avellaneda_stoikov.cpp
    src/strategy/adversarial_market_maker.cpp
)

target_link_libraries(yubi_strategy PUBLIC
    yubi_core
    yubi_order_book
    yubi_execution
    yubi_risk
    yubi_simulator
    yubi_signals
)

add_library(yubi_evaluation STATIC
    src/evaluation/metrics.cpp
    src/evaluation/benchmark.cpp
    src/evaluation/pnl_attribution.cpp
)

target_link_libraries(yubi_evaluation PUBLIC
    yubi_core
    yubi_order_book
    yubi_execution
    yubi_risk
    yubi_simulator
    yubi_signals
    yubi_strategy
)

add_executable(yubi_mm
    src/main.cpp
)

target_link_libraries(yubi_mm PRIVATE yubi_evaluation)

enable_testing()

add_executable(core_tests
    tests/core_tests.cpp
)

target_link_libraries(core_tests PRIVATE yubi_core)
target_compile_definitions(core_tests PRIVATE
    YUBI_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(NAME core_tests COMMAND core_tests)

add_executable(order_book_tests
    tests/order_book_tests.cpp
)

target_link_libraries(order_book_tests PRIVATE yubi_order_book)

add_test(NAME order_book_tests COMMAND order_book_tests)

add_executable(matching_engine_tests
    tests/matching_engine_tests.cpp
)

target_link_libraries(matching_engine_tests PRIVATE yubi_order_book)

add_test(NAME matching_engine_tests COMMAND matching_engine_tests)

add_executable(accounting_tests
    tests/accounting_tests.cpp
)

target_link_libraries(accounting_tests PRIVATE yubi_execution yubi_order_book)

add_test(NAME accounting_tests COMMAND accounting_tests)

add_executable(risk_guard_tests
    tests/risk_guard_tests.cpp
)

target_link_libraries(risk_guard_tests PRIVATE yubi_risk)

add_test(NAME risk_guard_tests COMMAND risk_guard_tests)

add_executable(simulator_tests
    tests/simulator_tests.cpp
)

target_link_libraries(simulator_tests PRIVATE yubi_simulator)
target_compile_definitions(simulator_tests PRIVATE
    YUBI_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(NAME simulator_tests COMMAND simulator_tests)

add_executable(market_maker_tests
    tests/market_maker_tests.cpp
)

target_link_libraries(market_maker_tests PRIVATE yubi_strategy)
target_compile_definitions(market_maker_tests PRIVATE
    YUBI_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(NAME market_maker_tests COMMAND market_maker_tests)

add_executable(avellaneda_stoikov_tests
    tests/avellaneda_stoikov_tests.cpp
)

target_link_libraries(avellaneda_stoikov_tests PRIVATE yubi_strategy)
target_compile_definitions(avellaneda_stoikov_tests PRIVATE
    YUBI_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(NAME avellaneda_stoikov_tests COMMAND avellaneda_stoikov_tests)

add_executable(market_features_tests
    tests/market_features_tests.cpp
)

target_link_libraries(market_features_tests PRIVATE yubi_signals)

add_test(NAME market_features_tests COMMAND market_features_tests)

add_executable(toxicity_tests
    tests/toxicity_tests.cpp
)

target_link_libraries(toxicity_tests PRIVATE yubi_signals)

add_test(NAME toxicity_tests COMMAND toxicity_tests)

add_executable(adversarial_market_maker_tests
    tests/adversarial_market_maker_tests.cpp
)

target_link_libraries(adversarial_market_maker_tests PRIVATE yubi_strategy)
target_compile_definitions(adversarial_market_maker_tests PRIVATE
    YUBI_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(NAME adversarial_market_maker_tests COMMAND adversarial_market_maker_tests)

add_executable(evaluation_metrics_tests
    tests/evaluation_metrics_tests.cpp
)

target_link_libraries(evaluation_metrics_tests PRIVATE yubi_evaluation)
target_compile_definitions(evaluation_metrics_tests PRIVATE
    YUBI_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(NAME evaluation_metrics_tests COMMAND evaluation_metrics_tests)
