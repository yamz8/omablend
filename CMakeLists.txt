cmake_minimum_required(VERSION 3.21)
project(omablend LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# A build that finds memory errors and undefined behaviour while the tests run
# (OMABLEND_SANITIZE=address,undefined), or data races (thread). Everything
# compiled here is built with it, ufbx too, as it reads files from strangers.
# Lightly optimised, or the tests that time themselves would take minutes; the
# debug info is only lines, as the whole of it takes more memory to link than
# a laptop has. tests/sanitize/run.sh runs the tests with what each needs.
set(OMABLEND_SANITIZE "" CACHE STRING "Sanitizers to build with: address,undefined or thread")
if(OMABLEND_SANITIZE)
  add_compile_options(-fsanitize=${OMABLEND_SANITIZE} -fno-sanitize-recover=undefined
    -fno-omit-frame-pointer -O1 -g1)
  add_link_options(-fsanitize=${OMABLEND_SANITIZE})
  # A number too large for the type it is turned into isn't among them, and an
  # index past the end of a list, but within what it has reserved, isn't seen
  # by any but the lists' own checks.
  if(OMABLEND_SANITIZE MATCHES undefined)
    add_compile_options(-fsanitize=float-cast-overflow -fno-sanitize-recover=float-cast-overflow)
  endif()
  add_compile_definitions(QT_FORCE_ASSERTS _GLIBCXX_ASSERTIONS)
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Network Qml Quick QuickControls2 Quick3D DBus Test)

# Everything but main.cpp, shared by the app and the tests, so each source
# compiles once and a new file in src/ needs no line here.
file(GLOB omablend_sources CONFIGURE_DEPENDS src/*.cpp src/*.h)
list(REMOVE_ITEM omablend_sources ${CMAKE_SOURCE_DIR}/src/main.cpp)
add_library(omablend_core STATIC ${omablend_sources})
target_include_directories(omablend_core PUBLIC src)
target_link_libraries(omablend_core PUBLIC
  Qt6::Core Qt6::Gui Qt6::Network Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Quick3D Qt6::DBus)

# ufbx reads FBX files (see third_party/ufbx/VERSION.txt). It is another's
# code, kept as it came, so it is built without this app's warnings, and
# without the parts of it that aren't used: it opens no files of its own.
add_library(ufbx STATIC third_party/ufbx/ufbx.c)
target_include_directories(ufbx SYSTEM PUBLIC third_party/ufbx)
target_compile_definitions(ufbx PRIVATE UFBX_NO_STDIO UFBX_NO_SUBDIVISION UFBX_NO_TESSELLATION
  UFBX_NO_GEOMETRY_CACHE UFBX_NO_SKINNING_EVALUATION UFBX_NO_ANIMATION_BAKING
  UFBX_NO_TRIANGULATION UFBX_NO_INDEX_GENERATION UFBX_NO_FORMAT_OBJ UFBX_NO_ERROR_STACK)
set_target_properties(ufbx PROPERTIES AUTOMOC OFF AUTORCC OFF)
if(UNIX)
  target_link_libraries(ufbx PRIVATE m)
endif()
target_link_libraries(omablend_core PRIVATE ufbx)

# Qt's headers are most of what each file takes to compile. Read once, a build
# from nothing is much shorter; what a file includes still has to be right, as
# the checks build without this.
option(OMABLEND_PCH "Precompile Qt's headers for shorter builds" OFF)
if(OMABLEND_PCH)
  target_precompile_headers(omablend_core PRIVATE
    <QtCore/QtCore> <QtGui/QtGui> <QtQuick/QtQuick> <algorithm> <cmath> <functional> <memory> <optional> <vector>)
endif()
# A new kind of something has to be seen to wherever kinds are told apart.
target_compile_options(omablend_core PUBLIC -Wall -Wextra -Werror=switch)
# Traced renders (pathtrace.h): Embree finds what a ray meets and Open Image
# Denoise cleans the grain. Without them the app builds and says so.
find_package(embree 4 CONFIG QUIET)
if(embree_FOUND)
  target_link_libraries(omablend_core PRIVATE embree)
  target_compile_definitions(omablend_core PRIVATE OMABLEND_EMBREE)
  find_package(OpenImageDenoise 2 CONFIG QUIET)
  if(OpenImageDenoise_FOUND)
    target_link_libraries(omablend_core PRIVATE OpenImageDenoise)
    target_compile_definitions(omablend_core PRIVATE OMABLEND_OIDN)
  endif()
endif()
message(STATUS "Traced renders: ${embree_FOUND}, denoised: ${OpenImageDenoise_FOUND}")
# The studio image, baked already prefiltered (tools/bake-studio-probe.py):
# 4 MB, so it is compiled once here rather than into every binary that
# carries resources.qrc.
qt_add_resources(omablend_core studio_probe PREFIX / BASE src FILES src/studio.ktx)
# The font a text object has when it names none, so that it is the same everywhere.
qt_add_resources(omablend_core text_fonts PREFIX / BASE src
  FILES src/fonts/LiberationSans-Regular.ttf src/fonts/LiberationSans-Bold.ttf)
# The shaders of a surface that varies by itself (see vary.h), one for each of
# the things that cost whatever has them: a coat, glass, holes, and many copies.
# Qt Quick 3D goes by the words in a shader's text, whether or not they are ever
# run, so what one hasn't isn't in it at all.
set(vary_sources src/vary.vert src/vary.copies src/vary.frag)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${vary_sources})
set(vary_folder ${CMAKE_BINARY_DIR}/shaders)
function(write_shader name text)
  set(before "")
  if(EXISTS ${vary_folder}/${name})
    file(READ ${vary_folder}/${name} before)
  endif()
  if(NOT before STREQUAL text)
    file(WRITE ${vary_folder}/${name} "${text}")
  endif()
endfunction()
file(READ src/vary.vert vary_vertex)
file(READ src/vary.copies vary_copies)
file(READ src/vary.frag vary_fragment)
string(REPLACE "@COPIES@\n" "" vary_text "${vary_vertex}")
write_shader(vary.vert "${vary_text}")
string(REPLACE "@COPIES@\n" "${vary_copies}" vary_text "${vary_vertex}")
write_shader(varycopies.vert "${vary_text}")
set(vary_files ${vary_folder}/vary.vert ${vary_folder}/varycopies.vert)
foreach(holes "" cut soft)
  foreach(coat "" coat)
    foreach(glass "" glass)
      set(vary_holes "")
      if(holes)
        set(vary_holes "    base.a = image.a;\n")
      endif()
      if(holes STREQUAL "cut")
        string(APPEND vary_holes "    if (base.a < cutoff)\n        discard;\n    base.a = 1.0;\n")
      endif()
      set(vary_coat "")
      if(coat)
        set(vary_coat "    CLEARCOAT_AMOUNT = coat;\n    CLEARCOAT_ROUGHNESS = coatRough;\n    CLEARCOAT_FRESNEL_POWER = 0.14;\n    CLEARCOAT_FRESNEL_SCALE = 2.3;\n    CLEARCOAT_FRESNEL_BIAS = -0.2;\n")
      endif()
      set(vary_glass "    IOR = bends;\n")
      if(glass)
        string(PREPEND vary_glass "    TRANSMISSION_FACTOR = glass;\n")
      endif()
      string(REPLACE "@HOLES@\n" "${vary_holes}" vary_text "${vary_fragment}")
      string(REPLACE "@COAT@\n" "${vary_coat}" vary_text "${vary_text}")
      string(REPLACE "@GLASS@\n" "${vary_glass}" vary_text "${vary_text}")
      write_shader(vary${holes}${coat}${glass}.frag "${vary_text}")
      list(APPEND vary_files ${vary_folder}/vary${holes}${coat}${glass}.frag)
    endforeach()
  endforeach()
endforeach()
qt_add_resources(omablend_core vary_shaders PREFIX / BASE ${vary_folder} FILES ${vary_files})

# The recipes Omablend comes with (see builtinrecipes.h).
file(GLOB omablend_recipes RELATIVE ${CMAKE_SOURCE_DIR} CONFIGURE_DEPENDS src/recipes/*.json)
qt_add_resources(omablend_core builtin_recipes PREFIX / BASE src FILES ${omablend_recipes})

# cli.qrc carries the agent skill, which only the command line prints.
add_executable(omablend src/main.cpp src/resources.qrc src/cli.qrc)
target_link_libraries(omablend PRIVATE omablend_core)

# One test binary per part of the app: the window with the theme, the
# translator and the catalogs; the scene; the viewport; and the flows that
# cross all three. Each loads the real QML, so each carries the resources.
enable_testing()
foreach(test omablend_tests scene_tests viewport_tests flow_tests stage_tests)
  add_executable(${test} tests/${test}.cpp src/resources.qrc)
  target_link_libraries(${test} PRIVATE omablend_core Qt6::Test)
  add_test(NAME ${test} COMMAND ${test})
  set_tests_properties(${test} PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
endforeach()

# The window as it is drawn: the viewport's own picture beside a render's, the
# recipe board while others edit, and very large scenes and recipes.
add_executable(window_tests tests/window_tests.cpp src/resources.qrc)
target_link_libraries(window_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME window_tests COMMAND window_tests)
set_tests_properties(window_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
add_executable(brushes_tests tests/brushes_tests.cpp src/resources.qrc)
target_link_libraries(brushes_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME brushes_tests COMMAND brushes_tests)
set_tests_properties(brushes_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# The environment: its field, the probes baked for a sky or an image and
# their cache, and the field through edit, describe and the window.
add_executable(environment_tests tests/environment_tests.cpp src/resources.qrc)
target_link_libraries(environment_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME environment_tests COMMAND environment_tests)
set_tests_properties(environment_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# A scene's file, its meshes written and read straight from memory.
add_executable(scenefile_tests tests/scenefile_tests.cpp)
target_link_libraries(scenefile_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME scenefile_tests COMMAND scenefile_tests)
set_tests_properties(scenefile_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Formulas: what they come to, and what is said of one that can't be read.
add_executable(formula_tests tests/formula_tests.cpp)
target_link_libraries(formula_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME formula_tests COMMAND formula_tests)
set_tests_properties(formula_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Materials that vary by formulas: the steps against the formulas, and the quick
# render against the traced one.
add_executable(vary_tests tests/vary_tests.cpp)
target_link_libraries(vary_tests PRIVATE omablend_core Qt6::Test)
target_compile_definitions(vary_tests PRIVATE OMABLEND="$<TARGET_FILE:omablend>")
add_dependencies(vary_tests omablend)
add_test(NAME vary_tests COMMAND vary_tests)
set_tests_properties(vary_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Recipes: every kind of node, what is said of a wrong one, and the limits.
add_executable(recipe_tests tests/recipe_tests.cpp)
target_link_libraries(recipe_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME recipe_tests COMMAND recipe_tests)
set_tests_properties(recipe_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Curves: the path through their points, the mesh made along it, and both
# through the file and edits.
add_executable(curve_tests tests/curve_tests.cpp)
target_link_libraries(curve_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME curve_tests COMMAND curve_tests)
set_tests_properties(curve_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Text: words made solid.
add_executable(text_tests tests/text_tests.cpp)
target_link_libraries(text_tests PRIVATE omablend_core Qt6::Test)
add_dependencies(text_tests omablend)
add_test(NAME text_tests COMMAND text_tests)
set_tests_properties(text_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;OMABLEND=$<TARGET_FILE:omablend>")

# Blends: parts that flow into one another, and the command that makes them.
add_executable(blend_tests tests/blend_tests.cpp)
target_link_libraries(blend_tests PRIVATE omablend_core Qt6::Test)
add_dependencies(blend_tests omablend)
add_test(NAME blend_tests COMMAND blend_tests)
set_tests_properties(blend_tests PROPERTIES ENVIRONMENT
  "QT_QPA_PLATFORM=offscreen;OMABLEND=$<TARGET_FILE:omablend>")

# Edit mode: the mesh operations, and the window driven in edit mode.
add_executable(edit_tests tests/edit_tests.cpp src/resources.qrc)
target_link_libraries(edit_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME edit_tests COMMAND edit_tests)
set_tests_properties(edit_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Attributes, through every operation that makes a mesh from another.
add_executable(attribute_tests tests/attribute_tests.cpp)
target_link_libraries(attribute_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME attribute_tests COMMAND attribute_tests)
set_tests_properties(attribute_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Lasting ids, and meshes and materials that objects share.
add_executable(sharing_tests tests/sharing_tests.cpp)
target_link_libraries(sharing_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME sharing_tests COMMAND sharing_tests)
set_tests_properties(sharing_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# The forms a mesh can take, and how much of each shows.
add_executable(shape_tests tests/shape_tests.cpp)
target_link_libraries(shape_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME shape_tests COMMAND shape_tests)
set_tests_properties(shape_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Particles: how they move, their file and operation, and both renders.
add_executable(particles_tests tests/particles_tests.cpp)
target_link_libraries(particles_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME particles_tests COMMAND particles_tests)
set_tests_properties(particles_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;OMABLEND=$<TARGET_FILE:omablend>")

# Hair, fur and grass: the strands, their file and operation, and both renders.
add_executable(hair_tests tests/hair_tests.cpp)
target_link_libraries(hair_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME hair_tests COMMAND hair_tests)
set_tests_properties(hair_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;OMABLEND=$<TARGET_FILE:omablend>")

# What the window draws together, and more simply from afar.
add_executable(groups_tests tests/groups_tests.cpp)
target_link_libraries(groups_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME groups_tests COMMAND groups_tests)
set_tests_properties(groups_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Recipes as objects wear them, and those Omablend comes with.
add_executable(physics_tests tests/physics_tests.cpp)
target_link_libraries(physics_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME physics_tests COMMAND physics_tests)
set_tests_properties(physics_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

add_executable(bones_tests tests/bones_tests.cpp)
target_link_libraries(bones_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME bones_tests COMMAND bones_tests)
set_tests_properties(bones_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
add_executable(rig_tests tests/rig_tests.cpp)
target_link_libraries(rig_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME rig_tests COMMAND rig_tests)
set_tests_properties(rig_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
add_executable(edgemodifier_tests tests/edgemodifier_tests.cpp)
target_link_libraries(edgemodifier_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME edgemodifier_tests COMMAND edgemodifier_tests)
set_tests_properties(edgemodifier_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

add_executable(sculpt_tests tests/sculpt_tests.cpp)
target_link_libraries(sculpt_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME sculpt_tests COMMAND sculpt_tests)
set_tests_properties(sculpt_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
add_executable(materials_tests tests/materials_tests.cpp)
target_link_libraries(materials_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME materials_tests COMMAND materials_tests)
set_tests_properties(materials_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
# Motion blur in traced renders, against the mean of many stills.
add_executable(motionblur_tests tests/motionblur_tests.cpp)
target_link_libraries(motionblur_tests PRIVATE omablend_core Qt6::Test)
add_dependencies(motionblur_tests omablend)
add_test(NAME motionblur_tests COMMAND motionblur_tests)
set_tests_properties(motionblur_tests PROPERTIES ENVIRONMENT
  "QT_QPA_PLATFORM=offscreen;OMABLEND=$<TARGET_FILE:omablend>")
add_executable(partexport_tests tests/partexport_tests.cpp)
target_link_libraries(partexport_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME partexport_tests COMMAND partexport_tests)
set_tests_properties(partexport_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
add_executable(wornrecipe_tests tests/wornrecipe_tests.cpp)
target_link_libraries(wornrecipe_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME wornrecipe_tests COMMAND wornrecipe_tests)
set_tests_properties(wornrecipe_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Booleans that stay editable: objects cut by, or joined with, others.
add_executable(cuts_tests tests/cuts_tests.cpp)
target_link_libraries(cuts_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME cuts_tests COMMAND cuts_tests)
set_tests_properties(cuts_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# The promises a scene keeps.
add_executable(rules_tests tests/rules_tests.cpp)
target_link_libraries(rules_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME rules_tests COMMAND rules_tests)
set_tests_properties(rules_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# What of a large scene is told first.
add_executable(reading_tests tests/reading_tests.cpp)
target_link_libraries(reading_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME reading_tests COMMAND reading_tests)
set_tests_properties(reading_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# What touches what, measured on hollow and bent shapes.
add_executable(contact_tests tests/contact_tests.cpp)
target_link_libraries(contact_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME contact_tests COMMAND contact_tests)
set_tests_properties(contact_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Placing, copying and naming with operations.
add_executable(placing_tests tests/placing_tests.cpp)
target_link_libraries(placing_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME placing_tests COMMAND placing_tests)
set_tests_properties(placing_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# What hangs from what in a glTF file, and an STL's scale.
add_executable(gltfnest_tests tests/gltfnest_tests.cpp)
target_link_libraries(gltfnest_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME gltfnest_tests COMMAND gltfnest_tests)
set_tests_properties(gltfnest_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# What is different between two scenes.
add_executable(diff_tests tests/diff_tests.cpp)
target_link_libraries(diff_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME diff_tests COMMAND diff_tests)
set_tests_properties(diff_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Collections: the file, undo, hiding, and the operations on them.
add_executable(collections_tests tests/collections_tests.cpp)
target_link_libraries(collections_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME collections_tests COMMAND collections_tests)
set_tests_properties(collections_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Edges marked sharp: what draws by them, sets them and reads them from files.
add_executable(smoothing_tests tests/smoothing_tests.cpp)
target_link_libraries(smoothing_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME smoothing_tests COMMAND smoothing_tests)
set_tests_properties(smoothing_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Unwrapping: many shapes, each laid flat and looked over.
add_executable(unwrap_tests tests/unwrap_tests.cpp)
target_link_libraries(unwrap_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME unwrap_tests COMMAND unwrap_tests)
set_tests_properties(unwrap_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Skinning: weights found from bones, and points moved by them.
add_executable(skinning_tests tests/skinning_tests.cpp)
target_link_libraries(skinning_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME skinning_tests COMMAND skinning_tests)
set_tests_properties(skinning_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Interchange: OBJ import, glTF and STL export, and the window's keys for them.
add_executable(interchange_tests tests/interchange_tests.cpp src/resources.qrc)
target_link_libraries(interchange_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME interchange_tests COMMAND interchange_tests)
set_tests_properties(interchange_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# glTF import: every way an accessor can hold a shape, the node tree, and
# malformed files, each written by the test itself.
add_executable(gltfimport_tests tests/gltfimport_tests.cpp)
target_link_libraries(gltfimport_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME gltfimport_tests COMMAND gltfimport_tests)
set_tests_properties(gltfimport_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# FBX import: files as the exporters write them, made by the test itself, and
# broken ones.
add_executable(fbximport_tests tests/fbximport_tests.cpp)
target_link_libraries(fbximport_tests PRIVATE omablend_core Qt6::Test)
add_dependencies(fbximport_tests omablend)
add_test(NAME fbximport_tests COMMAND fbximport_tests)
set_tests_properties(fbximport_tests PROPERTIES ENVIRONMENT
  "QT_QPA_PLATFORM=offscreen;OMABLEND=$<TARGET_FILE:omablend>")

# USD import: text, crate and package, made by the test itself, what Omablend
# exports read back, and broken ones.
add_executable(usdimport_tests tests/usdimport_tests.cpp)
target_link_libraries(usdimport_tests PRIVATE omablend_core Qt6::Test)
add_dependencies(usdimport_tests omablend)
add_test(NAME usdimport_tests COMMAND usdimport_tests)
set_tests_properties(usdimport_tests PROPERTIES ENVIRONMENT
  "QT_QPA_PLATFORM=offscreen;OMABLEND=$<TARGET_FILE:omablend>")

# Every kind of file there is to read, damaged at random.
add_executable(badinput_tests tests/badinput_tests.cpp)
target_link_libraries(badinput_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME badinput_tests COMMAND badinput_tests)
set_tests_properties(badinput_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# The images an imported model brings: out of a glTF in every way one can
# hold them, held until the scene is saved, and put beside it then.
add_executable(importimages_tests tests/importimages_tests.cpp)
target_link_libraries(importimages_tests PRIVATE omablend_core Qt6::Test)
add_dependencies(importimages_tests omablend)
add_test(NAME importimages_tests COMMAND importimages_tests)
set_tests_properties(importimages_tests PROPERTIES ENVIRONMENT
  "QT_QPA_PLATFORM=offscreen;OMABLEND=$<TARGET_FILE:omablend>")

# USD export, read back by the test itself and, where they are installed, by
# OpenUSD's usdchecker and by Blender.
add_executable(usdexport_tests tests/usdexport_tests.cpp)
target_link_libraries(usdexport_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME usdexport_tests COMMAND usdexport_tests)
set_tests_properties(usdexport_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Image textures: the field, image paths, texture coordinates, builtins,
# edit and describe, and the exports.
add_executable(texture_tests tests/texture_tests.cpp)
target_link_libraries(texture_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME texture_tests COMMAND texture_tests)
set_tests_properties(texture_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# The other pictures of a texture: metal, glow, occlusion and what is clear, in
# both renders, picking, match, and out to other formats and back.
add_executable(maps_tests tests/maps_tests.cpp)
target_link_libraries(maps_tests PRIVATE omablend_core Qt6::Test)
add_dependencies(maps_tests omablend)
add_test(NAME maps_tests COMMAND maps_tests)
set_tests_properties(maps_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;OMABLEND=$<TARGET_FILE:omablend>")

# Baking: what is true of a surface put in pictures, from itself and from a more
# detailed one, and the command that does it.
add_executable(bake_tests tests/bake_tests.cpp)
target_link_libraries(bake_tests PRIVATE omablend_core Qt6::Test)
add_dependencies(bake_tests omablend)
add_test(NAME bake_tests COMMAND bake_tests)
set_tests_properties(bake_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;OMABLEND=$<TARGET_FILE:omablend>")

# Subdivision: Catmull-Clark on its own, with no window and no QML.
add_executable(subdivision_tests tests/subdivision_tests.cpp)
target_link_libraries(subdivision_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME subdivision_tests COMMAND subdivision_tests)
set_tests_properties(subdivision_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# The modelling operations: insets, bevels, loop cuts, lathes, extruded
# outlines, sweeps, and solids cut by one another, checked for closing up and
# for the volume they hold over many sizes, turns and seeds. No window.
add_executable(meshshape_tests tests/meshshape_tests.cpp)
target_link_libraries(meshshape_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME meshshape_tests COMMAND meshshape_tests)
set_tests_properties(meshshape_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Animation: tracks and keys on their own; the timeline strip against a fake
# model; rendering a frame sequence and encoding it; glTF animation; and
# keyframes in the scene, its edits and its file; and rendering the animation
# to a sequence or a video, with fake frames.
foreach(test animation_tests timeline_tests sequence_tests gltfanim_tests keyframe_tests animationrender_tests)
  add_executable(${test} tests/${test}.cpp src/resources.qrc)
  target_link_libraries(${test} PRIVATE omablend_core Qt6::Test)
  add_test(NAME ${test} COMMAND ${test})
  set_tests_properties(${test} PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)
endforeach()

# Depth of field: the camera's focus and blur, the circle of confusion, and
# the lens's points and averaging on made-up images.
add_executable(dof_tests tests/dof_tests.cpp src/resources.qrc)
target_link_libraries(dof_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME dof_tests COMMAND dof_tests)
set_tests_properties(dof_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Motion blur in the plain render, and the halo in the traced one.
add_executable(shutter_tests tests/shutter_tests.cpp src/resources.qrc)
target_link_libraries(shutter_tests PRIVATE omablend_core Qt6::Test)
add_test(NAME shutter_tests COMMAND shutter_tests)
set_tests_properties(shutter_tests PROPERTIES ENVIRONMENT QT_QPA_PLATFORM=offscreen)

# Two versions of a scene brought together, and the variants that need it.
add_executable(variants_tests tests/variants_tests.cpp)
target_link_libraries(variants_tests PRIVATE omablend_core Qt6::Test)
add_dependencies(variants_tests omablend)
add_test(NAME variants_tests COMMAND variants_tests)
set_tests_properties(variants_tests PROPERTIES ENVIRONMENT
  "QT_QPA_PLATFORM=offscreen;OMABLEND=$<TARGET_FILE:omablend>")

# The command line as an agent uses it: the built binary, run with no display
# and a desktop that asks Qt for Wayland, so it has to pick offscreen itself.
add_executable(cli_tests tests/cli_tests.cpp)
target_link_libraries(cli_tests PRIVATE omablend_core Qt6::Test)
add_dependencies(cli_tests omablend)
add_test(NAME cli_tests COMMAND cli_tests)
# The agent's commands, each tested against the built binary and its own
# functions: edit, describe, look and the traced render.
foreach(test agentedit_tests describe_tests look_tests looks_tests pathtrace_tests layers_tests passes_tests livetrace_tests motion_tests motioncheck_tests ground_tests match_tests parallel_tests)
  add_executable(${test} tests/${test}.cpp)
  target_link_libraries(${test} PRIVATE omablend_core Qt6::Test)
  add_dependencies(${test} omablend)
  add_test(NAME ${test} COMMAND ${test})
  set_tests_properties(${test} PROPERTIES ENVIRONMENT
    "QT_QPA_PLATFORM=offscreen;OMABLEND=$<TARGET_FILE:omablend>")
endforeach()
set_tests_properties(cli_tests PROPERTIES ENVIRONMENT
  "QT_QPA_PLATFORM=offscreen;OMABLEND=$<TARGET_FILE:omablend>")
# The scene's file shared by several programs: the lock, the window that
# follows its file, and the session the command line edits it through.
add_executable(livesession_tests tests/livesession_tests.cpp src/resources.qrc)
target_link_libraries(livesession_tests PRIVATE omablend_core Qt6::Test)
add_dependencies(livesession_tests omablend)
add_test(NAME livesession_tests COMMAND livesession_tests)
set_tests_properties(livesession_tests PROPERTIES ENVIRONMENT
  "QT_QPA_PLATFORM=offscreen;OMABLEND=$<TARGET_FILE:omablend>")
# The agent benchmark's scorer (bench/), tested on saved describe output and
# on the reference scenes through today's check and export, never through
# the commands still being built.
# Python is needed only to run this test, so it is not looked for at configure.
add_test(NAME bench_tests COMMAND python3 -m unittest discover -s bench/tests
  WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(bench_tests PROPERTIES ENVIRONMENT
  "QT_QPA_PLATFORM=offscreen;OMABLEND=$<TARGET_FILE:omablend>")

# `cmake --install build --prefix ~/.local` puts the app in the launcher
# before it is packaged; a package installs the same files under /usr.
include(GNUInstallDirs)
install(TARGETS omablend RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES share/omablend.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES share/omablend.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES share/omablend.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/mime/packages)
# What is compiled in from others asks for its licence to go along with it.
set(omablend_licenses ${CMAKE_INSTALL_DATADIR}/licenses/omablend)
install(FILES LICENSE DESTINATION ${omablend_licenses})
install(FILES third_party/ufbx/LICENSE DESTINATION ${omablend_licenses} RENAME LICENSE.ufbx)
install(FILES third_party/pbrt/LICENSE DESTINATION ${omablend_licenses} RENAME LICENSE.pbrt)
install(FILES src/fonts/LICENSE DESTINATION ${omablend_licenses} RENAME LICENSE.LiberationSans)
