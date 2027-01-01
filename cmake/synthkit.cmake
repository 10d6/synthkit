# synthkit_add_synth(<name> SOURCES <files...> [DIR <synth dir>] [PACK <file>])
#
# Builds a synth on synthkit. DIR (default: the current source dir) must
# contain synth.json and may contain presets/**/*.json and tests/*.json.
# PACK is the synth's sample pack (API.md §5c), a file of any format, relative
# to the current source dir; it may be made by the build.
# Creates:
#   <name>_synth   static library: the synth + embedded synth.json/presets
#   <name>_render  offline render + check tool (see API.md §10)
#   a CTest test   "<name>_check" running every test scenario + generic checks
# With the browser toolchain (cmake/wasm32-wasi.cmake) it instead creates:
#   <name>_web     web/<name>.html: the whole synth in one self-contained page
#                  (and web/<name>-pack/: its sample pack, in parts)
# With -DSYNTHKIT_PLUGIN=ON it also creates (see cmake/plugin.cmake):
#   <name>_plugin  VST3, AU (macOS) and Standalone builds, via JUCE

set(SYNTHKIT_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." CACHE INTERNAL "")
# The page's sample pack comes in parts of this many bytes: a file on GitHub
# can't be over 100 MB, and parts show progress. (A part is 4/3 of this on disk.)
set(SYNTHKIT_PACK_PART_BYTES 12000000 CACHE STRING "Bytes of a sample pack in each of the page's parts")
mark_as_advanced(SYNTHKIT_PACK_PART_BYTES)

function(synthkit_add_synth name)
  cmake_parse_arguments(SK "" "DIR;PACK" "SOURCES" ${ARGN})
  if(NOT SK_DIR)
    set(SK_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
  endif()
  get_filename_component(SK_DIR "${SK_DIR}" ABSOLUTE)
  if(NOT EXISTS "${SK_DIR}/synth.json")
    message(FATAL_ERROR "synthkit_add_synth(${name}): ${SK_DIR}/synth.json not found")
  endif()

  file(GLOB_RECURSE _presets CONFIGURE_DEPENDS "${SK_DIR}/presets/*.json" "${SK_DIR}/multis/*.json")
  set(_embedded "${CMAKE_CURRENT_BINARY_DIR}/${name}_embedded.cpp")
  set(_pack "")
  set(_pack_mode none)
  set(_pack_object "")
  if(SK_PACK)
    get_filename_component(_pack "${SK_PACK}" ABSOLUTE)
    get_source_file_property(_pack_made "${_pack}" GENERATED)
    if(NOT EXISTS "${_pack}" AND NOT _pack_made)
      message(FATAL_ERROR "synthkit_add_synth(${name}): PACK ${_pack} not found")
    endif()
    if(MSVC)
      find_package(Python3 REQUIRED COMPONENTS Interpreter)
      set(_pack_mode object)
      set(_pack_object "${CMAKE_CURRENT_BINARY_DIR}/${name}_pack.obj")
      add_custom_command(
        OUTPUT "${_pack_object}"
        COMMAND "${Python3_EXECUTABLE}" "${SYNTHKIT_ROOT}/cmake/pack-coff.py" "${_pack}" "${_pack_object}" "${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}"
        DEPENDS "${_pack}" "${SYNTHKIT_ROOT}/cmake/pack-coff.py"
        COMMENT "Embedding ${name}'s sample pack"
        VERBATIM)
      set_source_files_properties("${_pack_object}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
    else()
      set(_pack_mode incbin)
    endif()
  endif()
  if(SYNTHKIT_WASM)
    set(_pack_mode page)
  endif()
  add_custom_command(
    OUTPUT "${_embedded}"
    COMMAND "${CMAKE_COMMAND}" -DSYNTH_DIR=${SK_DIR} -DOUT=${_embedded} -DPACK=${_pack} -DPACK_MODE=${_pack_mode} -P "${SYNTHKIT_ROOT}/cmake/embed.cmake"
    DEPENDS "${SK_DIR}/synth.json" ${_presets} ${_pack} "${SYNTHKIT_ROOT}/cmake/embed.cmake"
    COMMENT "Embedding ${name} synth.json and presets"
    VERBATIM)

  add_library(${name}_synth STATIC ${SK_SOURCES} "${_embedded}" ${_pack_object} "${SYNTHKIT_ROOT}/core/src/make_engine.cpp")
  target_link_libraries(${name}_synth PUBLIC synthkit_core)

  if(SYNTHKIT_WASM)
    _synthkit_add_web(${name} "${SK_DIR}" "${_pack}")
    return()
  endif()

  add_executable(${name}_render "${SYNTHKIT_ROOT}/tools/render/main.cpp" "${SYNTHKIT_ROOT}/tools/render/wav.cpp")
  target_link_libraries(${name}_render PRIVATE ${name}_synth)
  target_include_directories(${name}_render PRIVATE "${SYNTHKIT_ROOT}/tools/render")

  if(BUILD_TESTING)
    add_test(NAME ${name}_check COMMAND ${name}_render --check "${SK_DIR}")
  endif()

  if(SYNTHKIT_PLUGIN)
    _synthkit_add_plugin(${name} "${SK_DIR}")
  endif()
endfunction()

function(_synthkit_add_web name dir pack)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_executable(${name}_wasm "${SYNTHKIT_ROOT}/web/wasm/api.cpp" "${SYNTHKIT_ROOT}/web/wasm/noexcept.cpp")
  target_link_libraries(${name}_wasm PRIVATE ${name}_synth)
  set_target_properties(${name}_wasm PROPERTIES SUFFIX ".wasm")
  target_link_options(${name}_wasm PRIVATE -mexec-model=reactor -Wl,--strip-all -Wl,-z,stack-size=1048576)

  file(GLOB_RECURSE _shell CONFIGURE_DEPENDS "${SYNTHKIT_ROOT}/web/shell/*")
  file(GLOB_RECURSE _ui CONFIGURE_DEPENDS "${dir}/ui/*")
  set(_out "${CMAKE_BINARY_DIR}/web/${name}.html")
  set(_pack_args "")
  if(pack)
    set(_pack_args --pack "${pack}" --pack-part-bytes "${SYNTHKIT_PACK_PART_BYTES}")
  endif()
  add_custom_command(
    OUTPUT "${_out}"
    COMMAND "${Python3_EXECUTABLE}" "${SYNTHKIT_ROOT}/web/pack.py"
            --wasm "$<TARGET_FILE:${name}_wasm>" --synth-dir "${dir}" --out "${_out}" ${_pack_args}
    DEPENDS ${name}_wasm ${_shell} ${_ui} ${pack} "${SYNTHKIT_ROOT}/web/pack.py"
    COMMENT "Packing ${name}.html"
    VERBATIM)
  add_custom_target(${name}_web ALL DEPENDS "${_out}")
endfunction()
