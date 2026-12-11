# The paint-name table and its unit test, included by
# CMakeLists.txt once FM4_BIN_DIR is set. FM4ever's own list of maker paint names, no game data:
# scripts\data\paint_names.py builds fm4/shipped/paint-names.tsv from scripts\data\paint_names\<make>.json.
# Shipped since 0.7.5: the table, its lists, its builder, its test and this file are
# in the public source; the lists of the ported cars not released yet stay out.

# The unit test of the table (src/game/paint_names.h) against fm4/shipped/paint-names.tsv; built only when asked for:
# cmake --build out\fm4 --target fm4_paint_names_test, then out\fm4\fm4_paint_names_test.exe.
add_executable(fm4_paint_names_test EXCLUDE_FROM_ALL src/game/paint_names_test.cpp)
target_include_directories(fm4_paint_names_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_definitions(fm4_paint_names_test PRIVATE
    FM4_PAINT_NAMES_TABLE="${CMAKE_CURRENT_SOURCE_DIR}/shipped/paint-names.tsv")

# The table in bin\, where the colour screen's line reads it (src/game/paint_name.cpp), in both builds.
# The ported cars not released yet have a table of their own, shipped/ (paint_names.py):
# only a tree with the unreleased features gets it in bin\ (the exe reads it there only then, after the main table).
# No package lists it (scripts\build\ReleaseFiles.ps1).
set(_fm4_paint_names_unreleased)




add_custom_target(fm4_paint_names ALL
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_CURRENT_SOURCE_DIR}/shipped/paint-names.tsv ${FM4_BIN_DIR}
    ${_fm4_paint_names_unreleased}
    VERBATIM)