cmake_minimum_required(VERSION 3.21)
project(CustomModelsConverterTests LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()

add_library(vivify_converter STATIC
    ../src/vivify/VivifyBundleConvert.cpp
    ../src/vivify/VivifyDxbc.cpp
    ../src/vivify/VivifySerializedFile.cpp
    ../src/vivify/VivifyTextureDecode.cpp
    ../src/vivify/VivifyTriangleTessellation.cpp
)
target_include_directories(vivify_converter PUBLIC ../include/vivify)
target_compile_options(vivify_converter PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wpedantic>
)

add_executable(vivify_converter_tests converter_tests.cpp)
target_link_libraries(vivify_converter_tests PRIVATE vivify_converter)
add_test(NAME vivify_converter_unit COMMAND vivify_converter_tests)

add_executable(vivify_asset_smoke asset_smoke.cpp)
target_link_libraries(vivify_asset_smoke PRIVATE vivify_converter)

# Original-mod compatibility pass and ReeSabers preset model
add_library(cm_compat STATIC ../src/compat/QuestCompat.cpp)
target_include_directories(cm_compat PUBLIC ../include)
target_link_libraries(cm_compat PUBLIC vivify_converter)

add_executable(compat_cli ../tools/compat_cli.cpp)
target_link_libraries(compat_cli PRIVATE cm_compat)

add_executable(convert_bundle ../tools/convert_bundle.cpp)
target_link_libraries(convert_bundle PRIVATE vivify_converter)

# ReeSaber model needs rapidjson; point RAPIDJSON_ROOT at a folder holding
# beatsaber-hook/shared/rapidjson (the mod's extern/includes does).
set(RAPIDJSON_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../extern/includes" CACHE PATH "folder containing beatsaber-hook/shared/rapidjson")
if(EXISTS "${RAPIDJSON_ROOT}/beatsaber-hook/shared/rapidjson/include/rapidjson/document.h")
    add_executable(ree_tests ree_tests.cpp ../src/ree/ReeModel.cpp)
    target_include_directories(ree_tests PRIVATE ../include ${RAPIDJSON_ROOT})
    add_test(NAME ree_model COMMAND ree_tests)
else()
    message(STATUS "rapidjson not found at RAPIDJSON_ROOT; skipping ree_tests")
endif()

# Desktop PC -> Quest model converter (needs libzip)
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(LIBZIP QUIET libzip)
endif()
if(LIBZIP_FOUND)
    add_executable(pc2quest ../tools/pc2quest.cpp)
    target_include_directories(pc2quest PRIVATE ${LIBZIP_INCLUDE_DIRS})
    target_link_libraries(pc2quest PRIVATE cm_compat ${LIBZIP_LINK_LIBRARIES})
else()
    message(STATUS "libzip not found; skipping the pc2quest tool")
endif()
