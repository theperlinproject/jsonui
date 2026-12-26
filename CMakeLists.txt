cmake_minimum_required(VERSION 3.28)
project(jsonui VERSION 0.1.0 LANGUAGES CXX)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
option(JSONUI_BUILD_TESTS "Build native jsonui regression tests" ${PROJECT_IS_TOP_LEVEL})
option(JSONUI_BUILD_TOOLS "Build pack inspection tool" ${PROJECT_IS_TOP_LEVEL})
option(JSONUI_BUILD_WEB_PREVIEW "Build the WebAssembly editor (requires Emscripten)" OFF)
include(cmake/Dependencies.cmake)

add_library(jsonui STATIC
    src/json/Value.cpp
    src/api/Context.cpp
    src/api/Platform.cpp
    src/compiler/Controls.cpp
    src/expressions/Expression.cpp
    src/assets/Library.cpp
    src/assets/Assets.cpp
    src/runtime/Evaluate.cpp
    src/runtime/Incremental.cpp
    src/runtime/Input.cpp
    src/runtime/Focus.cpp
    src/runtime/WidgetState.cpp
    src/render/Sprite.cpp
    src/render/Image.cpp
    src/render/Raster.cpp
    src/render/CustomRenderers.cpp
    ${qrcodegen_SOURCE_DIR}/cpp/qrcodegen.cpp
    src/text/Fonts.cpp
    src/text/Localization.cpp
    src/layout/Animations.cpp
    src/layout/BindingOrder.cpp
    src/layout/Bindings.cpp
    src/layout/Dimensions.cpp
    src/layout/Measurement.cpp
    src/layout/Placement.cpp
    src/layout/WidgetVisuals.cpp
    src/layout/Sliders.cpp)
# STB implementation macros must stay in their own translation units even when
# an embedding project enables unity builds.
set_source_files_properties(src/render/Image.cpp src/text/Fonts.cpp
    PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON)
add_library(jsonui::jsonui ALIAS jsonui)
target_compile_features(jsonui PUBLIC cxx_std_23)
set_target_properties(jsonui PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(jsonui PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_include_directories(jsonui SYSTEM PRIVATE "${stb_SOURCE_DIR}" "${JSONUI_GENERATED_DIR}" "${qrcodegen_SOURCE_DIR}/cpp")
target_compile_definitions(jsonui PRIVATE "JSONUI_FALLBACK_FONT_DIR=\"${JSONUI_FONT_DIR}\"")
if(MSVC)
    target_compile_options(jsonui PRIVATE /utf-8 /bigobj)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
        target_compile_options(jsonui PRIVATE /Zc:preprocessor)
    endif()
endif()
if(JSONUI_BUILD_TOOLS)
    add_executable(jsonui-inspect tools/inspect/main.cpp)
    target_link_libraries(jsonui-inspect PRIVATE jsonui::jsonui)
    add_executable(jsonui-render tools/render/main.cpp)
    target_link_libraries(jsonui-render PRIVATE jsonui::jsonui)
    add_executable(jsonui-bench tools/bench/main.cpp)
    target_link_libraries(jsonui-bench PRIVATE jsonui::jsonui)
    add_executable(jsonui-formbench tools/formbench/main.cpp)
    target_link_libraries(jsonui-formbench PRIVATE jsonui::jsonui)
    add_executable(jsonui-verify tools/verify/main.cpp)
    target_link_libraries(jsonui-verify PRIVATE jsonui::jsonui)
    add_executable(jsonui-example examples/basic.cpp)
    target_link_libraries(jsonui-example PRIVATE jsonui::jsonui)
endif()

if(JSONUI_BUILD_TESTS AND NOT EMSCRIPTEN)
    enable_testing()
    add_executable(jsonui-image-host-link-test tests/ImageHostLink.cpp)
    target_link_libraries(jsonui-image-host-link-test PRIVATE jsonui::jsonui)
    target_include_directories(jsonui-image-host-link-test SYSTEM PRIVATE "${stb_SOURCE_DIR}")
    add_test(NAME jsonui-image-host-link COMMAND jsonui-image-host-link-test)
    add_executable(jsonui-expression-hot-path-test tests/ExpressionHotPath.cpp)
    target_link_libraries(jsonui-expression-hot-path-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-expression-hot-path COMMAND jsonui-expression-hot-path-test)
    add_executable(jsonui-font-performance-test tests/FontPerformance.cpp)
    target_link_libraries(jsonui-font-performance-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-font-performance COMMAND jsonui-font-performance-test)
    add_executable(jsonui-raster-fast-test tests/RasterFastPath.cpp)
    target_link_libraries(jsonui-raster-fast-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-raster-fast COMMAND jsonui-raster-fast-test)
    add_executable(jsonui-layout-presentation-test tests/LayoutPresentation.cpp)
    target_link_libraries(jsonui-layout-presentation-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-layout-presentation COMMAND jsonui-layout-presentation-test)
    add_executable(jsonui-pack-archive-test tests/PackArchive.cpp)
    target_link_libraries(jsonui-pack-archive-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-pack-archive COMMAND jsonui-pack-archive-test)
    add_executable(jsonui-assets-test tests/assets_test.cpp)
    target_link_libraries(jsonui-assets-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-assets COMMAND jsonui-assets-test)
    add_executable(jsonui-sprite-test tests/sprite_test.cpp)
    target_link_libraries(jsonui-sprite-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-sprite COMMAND jsonui-sprite-test)
    add_executable(jsonui-expression-test tests/expression_test.cpp)
    target_link_libraries(jsonui-expression-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-expression COMMAND jsonui-expression-test)
    add_executable(jsonui-animation-test tests/animation_test.cpp)
    target_link_libraries(jsonui-animation-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-animation COMMAND jsonui-animation-test)
    add_executable(jsonui-grid-layout-test tests/GridLayout.cpp)
    target_link_libraries(jsonui-grid-layout-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-grid-layout COMMAND jsonui-grid-layout-test)
    add_executable(jsonui-focus-test tests/focus_test.cpp)
    target_link_libraries(jsonui-focus-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-focus COMMAND jsonui-focus-test)
    add_executable(jsonui-merge-test tests/merge_test.cpp)
    target_link_libraries(jsonui-merge-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-merge COMMAND jsonui-merge-test)
    add_executable(jsonui-pack-templates-test tests/PackTemplates.cpp)
    target_link_libraries(jsonui-pack-templates-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-pack-templates COMMAND jsonui-pack-templates-test)
    add_executable(jsonui-factories-test tests/Factories.cpp)
    target_link_libraries(jsonui-factories-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-factories COMMAND jsonui-factories-test)
    add_executable(jsonui-binding-scopes-test tests/BindingScopes.cpp)
    target_link_libraries(jsonui-binding-scopes-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-binding-scopes COMMAND jsonui-binding-scopes-test)
    add_executable(jsonui-cycler-tooltip-test tests/CyclersAndTooltips.cpp)
    target_link_libraries(jsonui-cycler-tooltip-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-cycler-tooltip COMMAND jsonui-cycler-tooltip-test)
    add_executable(jsonui-selection-wheel-test tests/SelectionWheel.cpp)
    target_link_libraries(jsonui-selection-wheel-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-selection-wheel COMMAND jsonui-selection-wheel-test)
    add_executable(jsonui-screen-environment-test tests/ScreenEnvironment.cpp)
    target_link_libraries(jsonui-screen-environment-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-screen-environment COMMAND jsonui-screen-environment-test)
    add_executable(jsonui-scroll-test tests/ScrollLayout.cpp)
    target_link_libraries(jsonui-scroll-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-scroll COMMAND jsonui-scroll-test)
    add_executable(jsonui-touch-text-test tests/TouchAndText.cpp)
    target_link_libraries(jsonui-touch-text-test PRIVATE jsonui::jsonui)
    add_test(NAME jsonui-touch-text COMMAND jsonui-touch-text-test)
endif()

if(JSONUI_BUILD_WEB_PREVIEW)
    include(cmake/WebPreview.cmake)
endif()
