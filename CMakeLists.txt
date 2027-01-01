# hdPunkRay: Hydra render delegate for pbrt-v4.
#
# Two USD flavors (choose with -DPUNKRAY_FLAVOR=houdini|blender):
#   houdini: headers and libs from a Houdini install (-DHFS=/opt/hfs22.0.508)
#   blender: Blender's monolithic libusd_ms.so (-DBLENDER_LIB=<blender>/lib),
#            with headers from the matching OpenUSD source tree
#            (-DUSD_SOURCE=..., -DUSD_GENERATED=<dir with pxr/pxr.h>),
#            oneTBB headers (-DTBB_INCLUDE=...) and Python 3.13 headers
#            (-DPYTHON_INCLUDE=...).
cmake_minimum_required(VERSION 3.16)
project(hdPunkRay CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Before the rename the option was HDPBRT_FLAVOR: still accepted for one release.
if(DEFINED HDPBRT_FLAVOR AND NOT DEFINED PUNKRAY_FLAVOR)
  message(DEPRECATION "HDPBRT_FLAVOR is deprecated; use -DPUNKRAY_FLAVOR=${HDPBRT_FLAVOR}")
  set(PUNKRAY_FLAVOR "${HDPBRT_FLAVOR}" CACHE STRING "houdini or blender")
endif()
set(PUNKRAY_FLAVOR "houdini" CACHE STRING "houdini or blender")

add_library(hdPunkRay SHARED
  hdPunkRay/session.cpp
  hdPunkRay/renderBuffer.cpp
  hdPunkRay/renderDelegate.cpp
  hdPunkRay/renderPass.cpp
  hdPunkRay/bake.cpp
  hdPunkRay/rendererPlugin.cpp
  hdPunkRay/geom.cpp
  hdPunkRay/mesh.cpp
  hdPunkRay/curves.cpp
  hdPunkRay/points.cpp
  hdPunkRay/implicit.cpp
  hdPunkRay/procedural.cpp
  hdPunkRay/splats.cpp
  hdPunkRay/subdiv.cpp
  hdPunkRay/volume.cpp
  hdPunkRay/camera.cpp
  hdPunkRay/ies.cpp
  third_party/cycles_ies/ies.cpp
  hdPunkRay/material.cpp
  hdPunkRay/mtlxGraph.cpp
  hdPunkRay/light.cpp
  hdPunkRay/instancer.cpp
  hdPunkRay/sceneIndexPlugin.cpp)
set_target_properties(hdPunkRay PROPERTIES PREFIX "")
# punkray_version.h: git describe + pbrt patch count, refreshed every build.
add_custom_target(punkray_version
  COMMAND ${CMAKE_COMMAND} -DSRC=${CMAKE_CURRENT_SOURCE_DIR}
          -DOUT=${CMAKE_CURRENT_BINARY_DIR}/punkray_version.h
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/punkray_version.cmake
  BYPRODUCTS ${CMAKE_CURRENT_BINARY_DIR}/punkray_version.h)
add_dependencies(hdPunkRay punkray_version)
target_include_directories(hdPunkRay PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_compile_definitions(hdPunkRay PRIVATE TBB_SUPPRESS_DEPRECATED_MESSAGES=1 NDEBUG)
target_compile_options(hdPunkRay PRIVATE -Wno-deprecated -Wno-deprecated-declarations)

if(PUNKRAY_FLAVOR STREQUAL "houdini")
  set(HFS "/opt/hfs22.0.508" CACHE PATH "Houdini install")
  # The HDK's VERSION define (houdiniImage.cpp): from the install's sys header.
  file(STRINGS ${HFS}/toolkit/include/SYS/SYS_Version.h _hv REGEX "define SYS_VERSION_FULL ")
  string(REGEX REPLACE ".*\"(.*)\".*" "\\1" PUNKRAY_HOUDINI_VERSION "${_hv}")
  target_link_options(hdPunkRay PRIVATE -Wl,--no-undefined)
  target_compile_definitions(hdPunkRay PRIVATE PUNKRAY_HOUDINI=1)
  target_include_directories(hdPunkRay SYSTEM PRIVATE
    ${HFS}/toolkit/include ${HFS}/python/include/python3.13)
  set(_libs hdsi hd hf geomUtil pxOsd cameraUtil sdf ar plug trace work vt gf tf arch js python)
  foreach(l ${_libs})
    target_link_libraries(hdPunkRay PRIVATE ${HFS}/dsolib/libpxr_${l}.so)
  endforeach()
  target_link_libraries(hdPunkRay PRIVATE ${HFS}/dsolib/libtbb.so ${HFS}/python/lib/libpython3.13.so
    ${HFS}/dsolib/libosdCPU.so)
  set_target_properties(hdPunkRay PROPERTIES INSTALL_RPATH "${HFS}/dsolib" BUILD_RPATH "${HFS}/dsolib")
  # op: images (COP nodes) through the HDK's TIL_CopResolver. Only this file
  # sees the HDK's defines (from `hcustom -c`); it includes no USD headers.
  # Point files for Karma's Point Read (kma_pcread) through GU_Detail, the
  # same way (houdiniPoints.cpp).
  target_sources(hdPunkRay PRIVATE hdPunkRay/houdiniImage.cpp hdPunkRay/houdiniPoints.cpp)
  set_source_files_properties(hdPunkRay/houdiniImage.cpp hdPunkRay/houdiniPoints.cpp PROPERTIES COMPILE_DEFINITIONS
    "VERSION=\"${PUNKRAY_HOUDINI_VERSION}\";_GNU_SOURCE;LINUX;AMD64;SIZEOF_VOID_P=8;SESI_LITTLE_ENDIAN;HBOOST_ASIO_USE_TS_EXECUTOR_AS_DEFAULT=1;HBOOST_BIND_GLOBAL_PLACEHOLDERS=1;ENABLE_THREADS;USE_PTHREADS;_REENTRANT;_FILE_OFFSET_BITS=64;OPENCL_ENABLED=1;OPENVDB_ENABLED=1"
    COMPILE_OPTIONS "-faligned-new")
  target_link_libraries(hdPunkRay PRIVATE ${HFS}/dsolib/libHoudiniUT.so ${HFS}/dsolib/libHoudiniGEO.so)
elseif(PUNKRAY_FLAVOR STREQUAL "blender")
  set(BLENDER_LIB "/opt/blender-5.3.0-linux-x64/lib" CACHE PATH "Blender lib dir")
  set(USD_SOURCE "" CACHE PATH "OpenUSD source tree matching Blender's USD")
  set(USD_GENERATED "" CACHE PATH "Directory containing the generated pxr/pxr.h")
  set(TBB_INCLUDE "" CACHE PATH "oneTBB include directory")
  set(PYTHON_INCLUDE "" CACHE PATH "Python 3.13 include directory")
  # OpenSubdiv headers matching Blender's libosdCPU (3.7): a directory that
  # contains opensubdiv/ (e.g. a link to Houdini's toolkit/include/opensubdiv).
  set(OSD_INCLUDE "" CACHE PATH "Directory containing opensubdiv/far/...")
  target_include_directories(hdPunkRay SYSTEM BEFORE PRIVATE
    ${USD_GENERATED} ${USD_SOURCE} ${TBB_INCLUDE} ${PYTHON_INCLUDE} ${OSD_INCLUDE})
  target_link_libraries(hdPunkRay PRIVATE ${BLENDER_LIB}/libusd_ms.so ${BLENDER_LIB}/libtbb.so
    ${BLENDER_LIB}/libosdCPU.so)
  # Python symbols come from the Blender executable at run time.
else()
  message(FATAL_ERROR "PUNKRAY_FLAVOR must be houdini or blender")
endif()

# The scene API's client (SCENEAPI.md step 4b): pbrt's punkrayclient.cpp and
# punkraybuilder.cpp need no pbrt code, so they are built into the delegate
# from -DPBRT_SOURCE. Without it the delegate writes scene files only.
set(PBRT_SOURCE "" CACHE PATH "pbrt-v4 source tree (NanoVDB headers, scene API client)")
if(PBRT_SOURCE AND EXISTS ${PBRT_SOURCE}/src/pbrt/punkraybuilder.cpp)
  target_sources(hdPunkRay PRIVATE ${PBRT_SOURCE}/src/pbrt/punkrayclient.cpp
                                   ${PBRT_SOURCE}/src/pbrt/punkraybuilder.cpp)
  # Only pbrt/punkray*.h are included; the directory holds pbrt's other headers too.
  target_include_directories(hdPunkRay PRIVATE ${PBRT_SOURCE}/src)
  target_compile_definitions(hdPunkRay PRIVATE PUNKRAY_SCENE_API=1)
  # Does a material fit pbrt's closure limits: pbrt's own compiler answers (hdPunkRay/closureCheck.cpp).
  if(EXISTS ${PBRT_SOURCE}/src/pbrt/util/punkrayclosure.cpp)
    target_sources(hdPunkRay PRIVATE hdPunkRay/closureCheck.cpp)
    set_source_files_properties(hdPunkRay/closureCheck.cpp PROPERTIES
      INCLUDE_DIRECTORIES "${PBRT_SOURCE}/src/ext;${PBRT_SOURCE}/src/ext/double-conversion"
      OBJECT_DEPENDS "${PBRT_SOURCE}/src/pbrt/util/punkrayclosure.cpp;${PBRT_SOURCE}/src/pbrt/util/punkraylpe.cpp")
    target_compile_definitions(hdPunkRay PRIVATE PUNKRAY_CLOSURE_CHECK=1)
  endif()
else()
  message(STATUS "hdPunkRay: no PBRT_SOURCE with the scene API client: scene files only")
endif()

# Deferred Punk Post procedurals (PERFPLAN P12, Houdini flavor): with
# -DPUNKPOST_SOURCE=<Punk Post tree> the delegate reads PunkGraph procedurals
# itself (Punk Post's pgHydra, built against the same USD) and pbrt cooks them.
# The punkray it runs needs PBRT_PUNKPOST_PATH too.
set(PUNKPOST_SOURCE "" CACHE PATH "Punk Post source tree (deferred procedurals)")
if(PUNKPOST_SOURCE AND PUNKRAY_FLAVOR STREQUAL "houdini")
  set(PUNKGRAPH_BUILD_PYTHON OFF CACHE BOOL "" FORCE)
  add_subdirectory(${PUNKPOST_SOURCE} punkpost EXCLUDE_FROM_ALL)
  target_link_libraries(hdPunkRay PRIVATE punkGraphHydra punkGraphUsd)
  target_compile_definitions(hdPunkRay PRIVATE PUNKRAY_HAS_PUNKGRAPH=1)
  # Its scene index plugin's plugInfo.json entry: only when the code is built in,
  # else USD reports a plugin without a TfType registration.
  set(PUNKRAY_PROCEDURAL_PLUGIN [=[
                    "HdPunkRay_ProceduralSceneIndexPlugin": {
                        "bases": ["HdSceneIndexPlugin"],
                        "loadWithRenderer": "Punk Ray",
                        "priority": 0,
                        "displayName": "Deferred Punk Post procedurals for Punk Ray"
                    },
]=])
else()
  set(PUNKRAY_PROCEDURAL_PLUGIN "")
endif()

# punkray_vdb2nvdb: OpenVDB -> NanoVDB for volumes (Houdini flavor; it's a
# standalone tool, so the Blender flavor can use the same binary). Built with
# pbrt's own NanoVDB headers (-DPBRT_SOURCE=<pbrt-v4 source>) so the file
# version matches pbrt's reader; pbrt's OpenToNanoVDB.h predates OpenVDB 11's
# 64-bit nodeCount(), so a fixed copy is generated.
if(PUNKRAY_FLAVOR STREQUAL "houdini" AND PBRT_SOURCE AND EXISTS ${HFS}/dsolib/libopenvdb_sesi.so)
  set(_nano ${PBRT_SOURCE}/src/ext/openvdb/nanovdb)
  file(READ ${_nano}/nanovdb/util/OpenToNanoVDB.h _o2n)
  string(REPLACE "std::vector<uint32_t> nodeCount = openTree.nodeCount();"
                 "auto nodeCount = openTree.nodeCount();" _o2n "${_o2n}")
  string(REGEX REPLACE "#include \"([A-Za-z]+\\.h)\"" "#include <nanovdb/util/\\1>" _o2n "${_o2n}")
  file(WRITE ${CMAKE_BINARY_DIR}/nanovdb-compat/nanovdb/util/OpenToNanoVDB.h "${_o2n}")
  add_executable(punkray_vdb2nvdb tools/vdb2nvdb.cpp)
  target_include_directories(punkray_vdb2nvdb SYSTEM BEFORE PRIVATE
    ${CMAKE_BINARY_DIR}/nanovdb-compat ${_nano} ${HFS}/toolkit/include)
  target_compile_options(punkray_vdb2nvdb PRIVATE -Wno-deprecated -Wno-deprecated-declarations)
  target_link_libraries(punkray_vdb2nvdb PRIVATE ${HFS}/dsolib/libopenvdb_sesi.so ${HFS}/dsolib/libtbb.so)
  set_target_properties(punkray_vdb2nvdb PROPERTIES INSTALL_RPATH "${HFS}/dsolib" BUILD_RPATH "${HFS}/dsolib")
  install(TARGETS punkray_vdb2nvdb DESTINATION .)
  # CLOSUREPLAN V7: volumes from Houdini's memory (loaded by the plugin, in Houdini).
  add_library(punkray_houvdb MODULE tools/houvdb.cpp)
  target_include_directories(punkray_houvdb SYSTEM BEFORE PRIVATE ${HFS}/toolkit/include)
  target_compile_options(punkray_houvdb PRIVATE -Wno-deprecated -Wno-deprecated-declarations)
  get_source_file_property(_hdk hdPunkRay/houdiniPoints.cpp COMPILE_DEFINITIONS)
  set_source_files_properties(tools/houvdb.cpp PROPERTIES COMPILE_DEFINITIONS "${_hdk}" COMPILE_OPTIONS "-faligned-new")
  target_link_libraries(punkray_houvdb PRIVATE ${HFS}/dsolib/libHoudiniUT.so ${HFS}/dsolib/libHoudiniGEO.so
    ${HFS}/dsolib/libopenvdb_sesi.so ${HFS}/dsolib/libtbb.so)
  set_target_properties(punkray_houvdb PROPERTIES PREFIX "" INSTALL_RPATH "${HFS}/dsolib" BUILD_RPATH "${HFS}/dsolib")
  install(TARGETS punkray_houvdb DESTINATION .)
endif()

configure_file(plugInfo.json.in ${CMAKE_BINARY_DIR}/plugInfo.json @ONLY)

install(TARGETS hdPunkRay LIBRARY DESTINATION .)
install(FILES ${CMAKE_BINARY_DIR}/plugInfo.json DESTINATION .)
install(DIRECTORY data/film DESTINATION data)  # GPUPLAN L7: film stocks
# Licence texts (RENAMEPLAN R5): a zipped install is a complete binary distribution.
install(FILES LICENSE NOTICE DESTINATION .)
install(DIRECTORY third_party/ DESTINATION third_party
        FILES_MATCHING PATTERN "LICENSE*" PATTERN "THIRD_PARTY.md" PATTERN "README.md")
if(PUNKRAY_FLAVOR STREQUAL "houdini")
  # Render properties on LOP nodes and the viewport's display options
  # (generated by tools/make_houdini_ds.py), pbrt parameters on material shader
  # nodes (scripts/); put the install dir on HOUDINI_PATH.
  install(FILES houdini/UsdRenderers.json DESTINATION .)
  install(DIRECTORY houdini/soho DESTINATION .)
  install(DIRECTORY houdini/scripts DESTINATION .)
  install(DIRECTORY houdini/toolbar DESTINATION .)
  # Punk Ray's own MaterialX nodes as VOPs (tools/make_punkray_vops.py), GPUPLAN L12.1.
  install(DIRECTORY houdini/otls DESTINATION .)
  install(DIRECTORY houdini/python3.13libs DESTINATION .)  # husk verbose callback (L11.1)
endif()
