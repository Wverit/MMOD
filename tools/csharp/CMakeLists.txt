# MMOD-CSharp.exe (C# source for Unity Mono games, see Program.cs) and, for the tests, a sample
# "game" assembly. Both need the .NET SDK; without it MMOD builds as usual and C# source isn't
# available (MMOD says so). The helper is published framework-dependent: it runs on the installed
# .NET runtime (8 or newer).
find_program(MMOD_DOTNET dotnet)
if(NOT MMOD_DOTNET)
    message(STATUS "The .NET SDK wasn't found: MMOD-CSharp (C# source for Unity Mono games) won't be built.")
    return()
endif()

set(_out ${CMAKE_BINARY_DIR}/bin/csharp)
set(_obj ${CMAKE_BINARY_DIR}/dotnet)
add_custom_command(
    OUTPUT ${_out}/MMOD-CSharp.exe
    COMMAND ${MMOD_DOTNET} publish ${CMAKE_CURRENT_SOURCE_DIR}/MMOD.CSharp.csproj -c Release -o ${_out} --nologo -v q
            -p:BaseIntermediateOutputPath=${_obj}/csharp/obj/ -p:OutputPath=${_obj}/csharp/bin/
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Program.cs ${CMAKE_CURRENT_SOURCE_DIR}/MMOD.CSharp.csproj
    COMMENT "Building MMOD-CSharp (.NET)"
    VERBATIM
)
add_custom_target(mmod_csharp ALL DEPENDS ${_out}/MMOD-CSharp.exe)

set(_sample ${PROJECT_SOURCE_DIR}/tools/csharp_sample)
add_custom_command(
    OUTPUT ${CMAKE_BINARY_DIR}/bin/fake_mono/Assembly-CSharp.dll
    COMMAND ${MMOD_DOTNET} build ${_sample}/Assembly-CSharp.csproj -c Release -o ${_obj}/sample/out --nologo -v q
            -p:BaseIntermediateOutputPath=${_obj}/sample/obj/
    COMMAND ${CMAKE_COMMAND} -E copy ${_obj}/sample/out/Assembly-CSharp.dll ${CMAKE_BINARY_DIR}/bin/fake_mono/Assembly-CSharp.dll
    DEPENDS ${_sample}/Game.cs ${_sample}/Assembly-CSharp.csproj
    COMMENT "Building the sample game assembly (.NET)"
    VERBATIM
)
add_custom_target(mmod_csharp_sample ALL DEPENDS ${CMAKE_BINARY_DIR}/bin/fake_mono/Assembly-CSharp.dll)
set(MMOD_HAVE_CSHARP ON PARENT_SCOPE)
