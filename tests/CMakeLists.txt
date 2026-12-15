numsim_dependency(nlohmann_json
    TARGET nlohmann_json::nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG        v3.11.3
    FIND_PACKAGE_ARGS 3.11 CONFIG
    OPTIONS JSON_BuildTests=OFF JSON_Install=OFF)

macro(add_numsim_core_test TARGET_NAME)
    numsim_add_test(${TARGET_NAME} SOURCES ${ARGN} LINK numsim-core::numsim-core)
endmacro()

# Iterate over all example subdirectories
file(GLOB TEST_DIRS RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/*)

foreach(TEST_DIRS ${TEST_DIRS})
    if(IS_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/${TEST_DIRS})
        add_subdirectory(${TEST_DIRS})
    endif()
endforeach()
