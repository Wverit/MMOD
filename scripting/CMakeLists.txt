# mmod_scripting: Lua 5.4 scripting over the core API (no Qt), used by the Scripts tab and agents.

# Lua 5.4 (MIT licence), from lua.org. It's compiled as C++ so that Lua errors are C++ exceptions:
# a script error raised inside one of MMOD's functions then unwinds it properly (destructors run).
include(FetchContent)
FetchContent_Declare(lua
    URL https://www.lua.org/ftp/lua-5.4.7.tar.gz
    URL_HASH SHA256=9fbf5e28ef86c69858f6d3d34eccc32e911c1a28b4120ff3e84aaa70cfbf1e30
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(lua)

set(_lua_names lapi lcode lctype ldebug ldo ldump lfunc lgc llex lmem lobject lopcodes lparser lstate
               lstring ltable ltm lundump lvm lzio lauxlib lbaselib lcorolib ldblib liolib lmathlib
               loadlib loslib lstrlib ltablib lutf8lib linit)
set(_lua_sources)
foreach(_name IN LISTS _lua_names)
    list(APPEND _lua_sources "${lua_SOURCE_DIR}/src/${_name}.c")
endforeach()
set_source_files_properties(${_lua_sources} PROPERTIES LANGUAGE CXX)
add_library(mmod_lua STATIC ${_lua_sources})
target_include_directories(mmod_lua PUBLIC "${lua_SOURCE_DIR}/src")
# Its own options (not /W4: it's third-party code).
set_property(TARGET mmod_lua PROPERTY COMPILE_OPTIONS /TP /W0 /utf-8)

add_library(mmod_scripting STATIC
    src/gamepad.cpp
    src/lua_engine.cpp
)
add_library(mmod::scripting ALIAS mmod_scripting)
target_include_directories(mmod_scripting PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(mmod_scripting PUBLIC mmod::core PRIVATE mmod_lua)
