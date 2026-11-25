include(FetchContent)
FetchContent_Declare(Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG v3.7.1
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(Catch2)

add_executable(mmod_core_tests
    test_process.cpp
)
target_link_libraries(mmod_core_tests PRIVATE mmod::core Catch2::Catch2WithMain)
# With _UNICODE defined (see the top-level CMakeLists), Catch2's main is wmain().
target_link_options(mmod_core_tests PRIVATE /ENTRY:wmainCRTStartup)

include(Catch)
catch_discover_tests(mmod_core_tests)
