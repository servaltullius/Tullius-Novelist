cmake_minimum_required(VERSION 3.28)
project(TulliusNovelist VERSION 0.0.13 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(TN_BUILD_ROOT "G:/skyrim-build/TulliusNovelist" CACHE PATH "External build artifact root")
set(TN_PACKAGE_DIR "${TN_BUILD_ROOT}/package" CACHE PATH "Package output directory")

# CommonLibSSE-NG (alandtse) v9 submodule: one DLL for SE 1.5.97 and AE 1.6.x.
set(TN_COMMONLIB_DIR "${PROJECT_SOURCE_DIR}/external/CommonLibSSE-NG" CACHE PATH "CommonLibSSE-NG source directory")
if(NOT EXISTS "${TN_COMMONLIB_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "CommonLibSSE-NG is missing. Run: git submodule update --init")
endif()
set(ENABLE_SKYRIM_SE ON CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_AE ON CACHE BOOL "" FORCE)
set(ENABLE_SKYRIM_VR OFF CACHE BOOL "" FORCE)
set(BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(REX_OPTION_INI OFF CACHE BOOL "" FORCE)
set(REX_OPTION_JSON OFF CACHE BOOL "" FORCE)
set(REX_OPTION_TOML OFF CACHE BOOL "" FORCE)
set(SKSE_SUPPORT_XBYAK OFF CACHE BOOL "" FORCE)
add_subdirectory("${TN_COMMONLIB_DIR}" external/CommonLibSSE-NG EXCLUDE_FROM_ALL)
include("${TN_COMMONLIB_DIR}/cmake/CommonLibSSE.cmake")

# Stage 0 instrumentation plugin (docs/design-draft.md 12장 0단계). Not the mod itself.
add_commonlibsse_plugin(TulliusNovelistProbe
    NAME "TulliusNovelistProbe"
    AUTHOR "serval"
    VERSION "${PROJECT_VERSION}"
    USE_ADDRESS_LIBRARY
    SOURCES
        probe/src/main.cpp
)
target_sources(TulliusNovelistProbe PRIVATE
    probe/src/Out.cpp
    probe/src/Forms.cpp
    probe/src/Events.cpp
    probe/src/DamageHook.cpp
    probe/src/Poller.cpp
    probe/src/World.cpp
    probe/src/CoSave.cpp
    probe/src/Session.cpp
    probe/src/Text.cpp
    probe/src/Records.cpp
)
target_precompile_headers(TulliusNovelistProbe PRIVATE probe/src/PCH.h)
# CommonLib v9 pulls in <Windows.h>; keep its min/max macros away from std::min/std::max.
# The probe version comes only from project(VERSION ...) above.
target_compile_definitions(TulliusNovelistProbe PRIVATE NOMINMAX TN_PROBE_VERSION="${PROJECT_VERSION}")
target_include_directories(TulliusNovelistProbe PRIVATE probe/src)

# Game-independent parts (text handling, clean-up of record files), tested on their own.
# package_probe runs the tests first and stops if a check fails.
add_executable(probe_text_test EXCLUDE_FROM_ALL probe/tests/TextTest.cpp probe/src/Text.cpp)
target_include_directories(probe_text_test PRIVATE probe/src)
target_compile_definitions(probe_text_test PRIVATE NOMINMAX)
target_compile_options(probe_text_test PRIVATE /utf-8 /W4 /permissive-)
add_executable(probe_records_test EXCLUDE_FROM_ALL probe/tests/RecordsTest.cpp probe/src/Records.cpp)
target_include_directories(probe_records_test PRIVATE probe/src)
target_compile_definitions(probe_records_test PRIVATE NOMINMAX)
target_compile_options(probe_records_test PRIVATE /utf-8 /W4 /permissive-)

set(TN_PROBE_ZIP "${TN_BUILD_ROOT}/TulliusNovelistProbe-${PROJECT_VERSION}.zip")
file(MAKE_DIRECTORY "${TN_PACKAGE_DIR}/probe")
add_custom_target(package_probe
    COMMAND ${CMAKE_COMMAND} -E rm -f "${TN_PROBE_ZIP}"
    COMMAND "$<TARGET_FILE:probe_text_test>"
    COMMAND "$<TARGET_FILE:probe_records_test>"
    COMMAND ${CMAKE_COMMAND} -E rm -rf "${TN_PACKAGE_DIR}/probe/SKSE"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${TN_PACKAGE_DIR}/probe/SKSE/Plugins"
    COMMAND ${CMAKE_COMMAND} -E copy
        "$<TARGET_FILE:TulliusNovelistProbe>"
        "${TN_PACKAGE_DIR}/probe/SKSE/Plugins/TulliusNovelistProbe.dll"
    COMMAND ${CMAKE_COMMAND} -E tar cf "${TN_PROBE_ZIP}" --format=zip SKSE
    COMMAND ${CMAKE_COMMAND} -E echo "MO2 zip: ${TN_PROBE_ZIP}"
    WORKING_DIRECTORY "${TN_PACKAGE_DIR}/probe"
    DEPENDS TulliusNovelistProbe probe_text_test probe_records_test
)

set(TN_RECORDER_VERSION "0.3.0")
add_library(recorder_core STATIC
    recorder/core/AnimState.cpp
    recorder/core/CombatRules.cpp
    recorder/core/Adapters.cpp
    recorder/core/DamageState.cpp
    recorder/core/External.cpp
    recorder/core/Format.cpp
    recorder/core/LifeRules.cpp
    recorder/core/Recorder.cpp
    recorder/core/Settings.cpp
    recorder/core/Store.cpp
    probe/src/Text.cpp
)
target_include_directories(recorder_core PUBLIC recorder/core PRIVATE probe/src)
target_link_libraries(recorder_core PRIVATE bcrypt)
target_compile_definitions(recorder_core PUBLIC TN_RECORDER_VERSION="${TN_RECORDER_VERSION}" PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(recorder_core PRIVATE /utf-8 /W4 /permissive-)

add_executable(recorder_replay EXCLUDE_FROM_ALL recorder/tests/Replay.cpp)
target_link_libraries(recorder_replay PRIVATE recorder_core)
target_compile_options(recorder_replay PRIVATE /utf-8 /W4 /permissive-)

add_executable(recorder_core_test EXCLUDE_FROM_ALL
    recorder/tests/AnimTest.cpp
    recorder/tests/CoreTest.cpp
    recorder/tests/DamageTest.cpp
    recorder/tests/CombatTest.cpp
    recorder/tests/LifeTest.cpp
)
target_link_libraries(recorder_core_test PRIVATE recorder_core)
target_compile_definitions(recorder_core_test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(recorder_core_test PRIVATE /utf-8 /W4 /permissive-)

option(TN_MENU_TRACE "Collect recorder call timings and frame markers" OFF)
option(TN_QUEST_TRACE "Collect extra quest journal lookup diagnostics" OFF)
add_commonlibsse_plugin(TulliusNovelist
    NAME "TulliusNovelist"
    AUTHOR "serval"
    VERSION "${TN_RECORDER_VERSION}"
    USE_ADDRESS_LIBRARY
    SOURCES
        recorder/src/main.cpp
        recorder/src/Anim.cpp
        recorder/src/DamageHook.cpp
        recorder/src/Events.cpp
        recorder/src/GameData.cpp
        recorder/src/QuestText.cpp
        recorder/src/World.cpp
)
target_precompile_headers(TulliusNovelist PRIVATE recorder/src/Plugin.h)
target_link_libraries(TulliusNovelist PRIVATE recorder_core)
target_include_directories(TulliusNovelist PRIVATE recorder/src probe/src)
target_compile_definitions(TulliusNovelist PRIVATE NOMINMAX)
target_compile_options(TulliusNovelist PRIVATE /utf-8 /W4 /permissive-)
if(TN_MENU_TRACE)
    target_compile_definitions(recorder_core PUBLIC TN_MENU_TRACE=1)
    target_sources(recorder_core PRIVATE recorder/core/Trace.cpp)
    target_sources(TulliusNovelist PRIVATE recorder/src/MenuTrace.cpp)
endif()
if(TN_QUEST_TRACE)
    target_compile_definitions(TulliusNovelist PRIVATE TN_QUEST_TRACE=1)
endif()

if(NOT TN_MENU_TRACE AND NOT TN_QUEST_TRACE)
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(NOT Python3_EXECUTABLE)
        set(Python3_EXECUTABLE python)
    endif()
    set(TN_RECORDER_ZIP "${TN_BUILD_ROOT}/TulliusNovelist-${TN_RECORDER_VERSION}.zip")
    set(TN_RECORDER_STAGE "${TN_PACKAGE_DIR}/recorder")
    set(TN_RECORDER_LANG "SKSE/Plugins/TulliusNovelist/lang")
    file(MAKE_DIRECTORY "${TN_RECORDER_STAGE}" "${TN_BUILD_ROOT}/tmp")

    add_custom_target(clean_recorder_package
        COMMAND ${CMAKE_COMMAND} -E rm -f "${TN_RECORDER_ZIP}" "${TN_RECORDER_ZIP}.tmp"
        VERBATIM
    )
    add_custom_target(package_recorder
        COMMAND ${CMAKE_COMMAND} -E rm -f "${TN_RECORDER_ZIP}" "${TN_RECORDER_ZIP}.tmp"
        COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/recorder/tests/verify.py"
            "$<TARGET_FILE:recorder_core_test>" "$<TARGET_FILE:recorder_replay>" "${TN_BUILD_ROOT}/recorder-tests"
        COMMAND ${CMAKE_COMMAND} -E env "TEMP=${TN_BUILD_ROOT}/tmp" "TMP=${TN_BUILD_ROOT}/tmp"
            "$<TARGET_FILE:probe_text_test>"
        COMMAND ${CMAKE_COMMAND} -E env "TEMP=${TN_BUILD_ROOT}/tmp" "TMP=${TN_BUILD_ROOT}/tmp"
            "$<TARGET_FILE:probe_records_test>"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${TN_RECORDER_STAGE}/${TN_RECORDER_LANG}"
        COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:TulliusNovelist>" "SKSE/Plugins/TulliusNovelist.dll"
        COMMAND ${CMAKE_COMMAND} -E copy "${PROJECT_SOURCE_DIR}/recorder/src/TulliusNovelist.ini"
            "SKSE/Plugins/TulliusNovelist.ini"
        COMMAND ${CMAKE_COMMAND} -E copy "${PROJECT_SOURCE_DIR}/recorder/src/lang/en.txt"
            "${TN_RECORDER_LANG}/en.txt"
        COMMAND ${CMAKE_COMMAND} -E copy "${PROJECT_SOURCE_DIR}/recorder/src/lang/ko.txt"
            "${TN_RECORDER_LANG}/ko.txt"
        COMMAND ${CMAKE_COMMAND} -E tar cf "${TN_RECORDER_ZIP}.tmp" --format=zip
            "SKSE/Plugins/TulliusNovelist.dll" "SKSE/Plugins/TulliusNovelist.ini"
            "${TN_RECORDER_LANG}/en.txt" "${TN_RECORDER_LANG}/ko.txt"
        COMMAND ${CMAKE_COMMAND} -E rename "${TN_RECORDER_ZIP}.tmp" "${TN_RECORDER_ZIP}"
        COMMAND ${CMAKE_COMMAND} -E echo "MO2 zip: ${TN_RECORDER_ZIP}"
        WORKING_DIRECTORY "${TN_RECORDER_STAGE}"
        DEPENDS TulliusNovelist recorder_core_test recorder_replay probe_text_test probe_records_test
        USES_TERMINAL
        VERBATIM
    )
endif()

set(TN_AUTOTEST_VERSION "0.1.0")
add_commonlibsse_plugin(TulliusNovelistAutoTest
    NAME "TulliusNovelistAutoTest"
    AUTHOR "serval"
    VERSION "${TN_AUTOTEST_VERSION}"
    USE_ADDRESS_LIBRARY
    SOURCES autotest/src/AutoTest.cpp
)
target_precompile_headers(TulliusNovelistAutoTest PRIVATE autotest/src/PCH.h)
target_compile_definitions(TulliusNovelistAutoTest PRIVATE NOMINMAX)
target_compile_options(TulliusNovelistAutoTest PRIVATE /utf-8 /W4 /permissive-)

set(TN_AUTOTEST_ASSETS "${PROJECT_SOURCE_DIR}/tools/test-sender")
set(TN_AUTOTEST_STAGE "${TN_PACKAGE_DIR}/autotest")
set(TN_AUTOTEST_ZIP "${TN_BUILD_ROOT}/TulliusNovelistTest-${TN_AUTOTEST_VERSION}.zip")
file(MAKE_DIRECTORY "${TN_AUTOTEST_STAGE}")
add_custom_target(package_autotest
    COMMAND ${CMAKE_COMMAND} -E rm -f "${TN_AUTOTEST_ZIP}" "${TN_AUTOTEST_ZIP}.tmp"
    COMMAND ${CMAKE_COMMAND} -E make_directory Scripts SKSE/Plugins
    COMMAND ${CMAKE_COMMAND} -E copy "${TN_AUTOTEST_ASSETS}/TulliusNovelistTest.esp" .
    COMMAND ${CMAKE_COMMAND} -E copy "${TN_AUTOTEST_ASSETS}/Scripts/TNAutoTest.pex"
        "${TN_AUTOTEST_ASSETS}/Scripts/TNTestSenderEffectScript.pex" Scripts
    COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:TulliusNovelistAutoTest>"
        SKSE/Plugins/TulliusNovelistAutoTest.dll
    COMMAND ${CMAKE_COMMAND} -E tar cf "${TN_AUTOTEST_ZIP}.tmp" --format=zip
        TulliusNovelistTest.esp Scripts/TNAutoTest.pex Scripts/TNTestSenderEffectScript.pex
        SKSE/Plugins/TulliusNovelistAutoTest.dll
    COMMAND ${CMAKE_COMMAND} -E rename "${TN_AUTOTEST_ZIP}.tmp" "${TN_AUTOTEST_ZIP}"
    COMMAND ${CMAKE_COMMAND} -E echo "MO2 zip: ${TN_AUTOTEST_ZIP}"
    WORKING_DIRECTORY "${TN_AUTOTEST_STAGE}"
    DEPENDS TulliusNovelistAutoTest
    VERBATIM
)
