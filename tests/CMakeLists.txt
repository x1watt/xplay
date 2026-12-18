set(FIXTURE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/fixtures")

add_executable(xplay_tests test_main.cpp)
target_link_libraries(xplay_tests PRIVATE xplay_core)
target_compile_definitions(xplay_tests PRIVATE FIXTURE_DIR="${FIXTURE_DIR}")

add_test(NAME decoder_tests COMMAND xplay_tests)
add_test(NAME cli_version COMMAND xplay --version)
add_test(NAME cli_help COMMAND xplay --help)
add_test(NAME cli_info_ogg COMMAND xplay --info ${FIXTURE_DIR}/test.ogg)
add_test(NAME cli_play_null COMMAND xplay --null --no-tui --volume 50 ${FIXTURE_DIR}/test.wav)
