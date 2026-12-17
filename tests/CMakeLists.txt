# Host tests: the library sources compiled against a mock citro3d (tests/mock), with ASan/UBSan.
cmake_minimum_required(VERSION 3.13)
project(PssrHostTests CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)
set(PSSR_SOURCES ${ROOT}/src/config.cpp ${ROOT}/src/drs.cpp ${ROOT}/src/pass.cpp ${ROOT}/src/target.cpp
    ${ROOT}/src/pssr.cpp)
set(SANITIZE -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)

function(pssr_test name)
    add_executable(${name} ${ARGN} ${PSSR_SOURCES})
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/mock ${ROOT}/include ${ROOT}/src
        ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(${name} PRIVATE -Wall -Wextra -O1 -g ${SANITIZE} -fno-exceptions -fno-rtti)
    target_link_options(${name} PRIVATE ${SANITIZE})
endfunction()

pssr_test(pssr_tests test_core.cpp)
pssr_test(pssr_api_tests test_api.cpp)

# Synthetic image/metrics generator behind docs/BENCHMARK.md (not part of `make test`).
add_executable(pssr_synthetic synthetic.cpp ${PSSR_SOURCES})
target_include_directories(pssr_synthetic PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/mock ${ROOT}/include ${ROOT}/src
    ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(pssr_synthetic PRIVATE -Wall -Wextra -O2)

enable_testing()
add_test(NAME pssr_tests COMMAND pssr_tests)
add_test(NAME pssr_api_tests COMMAND pssr_api_tests)
