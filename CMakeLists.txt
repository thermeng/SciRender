cmake_minimum_required(VERSION 3.19)
project(SciRender LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Generate a header embedding the Qt-free overlay shaders (kept as separate
# files under src/shaders) so RenderLib stays Qt-free while still shipping
# them as string literals.
find_package(Python3 COMPONENTS Interpreter REQUIRED)
set(SCIRENDER_GENERATED_DIR "${CMAKE_BINARY_DIR}/generated")
execute_process(
    COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/tools/gen_embedded_shaders.py"
            "${CMAKE_CURRENT_SOURCE_DIR}" "${SCIRENDER_GENERATED_DIR}/embedded_shaders.h"
    RESULT_VARIABLE _gen_result
)
if(NOT _gen_result EQUAL 0)
    message(FATAL_ERROR "Failed to generate embedded_shaders.h")
endif()

# ---------------------------------------------------------------------------
# 0. Build switches
#
#    SCIRENDER_BUILD_APP   - the Qt/OpenGL application (and the release package)
#    SCIRENDER_BUILD_TESTS - the doctest regression suite (CPU-only, no Qt/GL)
#
#    A test-only configure (SCIRENDER_BUILD_APP=OFF) needs neither Qt nor
#    OpenGL: the whole suite is built from the Qt-free CoreLib/FvmCore/
#    CfdLib/RenderCore targets.
# ---------------------------------------------------------------------------
option(SCIRENDER_BUILD_APP   "Build the SciRender application"   ON)
option(SCIRENDER_BUILD_TESTS "Build the test suite"               ON)
option(SCIRENDER_BUILD_RENDERLIB "Build the Qt-free RenderLib"    ON)

# MinGW workaround for Qt exception handling
if(MINGW)
    # Add exception support globally to all C++ targets
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fexceptions>)

    # Disable NDEBUG in Debug mode (NDEBUG should NEVER be in Debug flags)
    string(REPLACE "-DNDEBUG" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # LTO is intentionally left OFF for the shared Qt-free libraries: combined
    # with WINDOWS_EXPORT_ALL_SYMBOLS it triggers MinGW "symbol wrong type"
    # errors on compiler-generated lambda symbols. Executables may still enable
    # LTO via CMAKE_INTERPROCEDURAL_OPTIMIZATION if desired.
    set(CMAKE_C_COMPILE_OPTIONS_IPO   "")
    set(CMAKE_CXX_COMPILE_OPTIONS_IPO "")
endif()

# ---------------------------------------------------------------------------
# 1. Locate System Dependencies
# ---------------------------------------------------------------------------
find_package(OpenMP REQUIRED)


# ---------------------------------------------------------------------------
# 1c. Optional CGNS â€” .cgns mesh import for CFD
#
#     Vendored at vendor/cgns (4.5.2) + vendor/hdf5 (1.14.6). Build the static
#     stack once with `python tools/build_vendored_deps.py`; it installs into
#     build-vendored-lib/install. All presets add that prefix, so CGNS is
#     enabled whenever the stack has been built; without it the reader
#     compiles out (SCIRENDER_HAVE_CGNS undefined) and cfd::loadMesh reports a
#     clear diagnostic for .cgns files.
# ---------------------------------------------------------------------------
# CGNS mesh import is a core feature: require the vendored CGNS/HDF5/ZLIB stack.
# Build it once with `python tools/build_vendored_deps.py` (installs into
# build-vendored-lib/install, which every preset adds to CMAKE_PREFIX_PATH).
find_package(ZLIB REQUIRED)
find_package(HDF5 NAMES hdf5 REQUIRED COMPONENTS C static)
find_package(CGNS REQUIRED)
if(NOT TARGET CGNS::cgns_static OR NOT TARGET hdf5-static OR NOT TARGET ZLIB::ZLIB)
    message(FATAL_ERROR "SciRender: CGNS/HDF5/ZLIB targets missing - run tools/build_vendored_deps.py")
endif()
set(SCIRENDER_HAVE_CGNS ON)
message(STATUS "SciRender: CGNS mesh import ENABLED")

if(SCIRENDER_BUILD_APP OR SCIRENDER_BUILD_RENDERLIB)
    find_package(OpenGL REQUIRED)
endif()

if(SCIRENDER_BUILD_APP)
    set(CMAKE_AUTOMOC ON)
    set(CMAKE_AUTORCC ON)
    set(CMAKE_AUTOUIC ON)
    set(CMAKE_AUTOUIC_SEARCH_PATHS "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/forms")

    find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets OpenGLWidgets Svg Concurrent)
endif()

if(SCIRENDER_BUILD_APP OR SCIRENDER_BUILD_TESTS OR SCIRENDER_BUILD_RENDERLIB)
    # -----------------------------------------------------------------------
    # 2. Vendor Libraries
    # -----------------------------------------------------------------------
    add_library(glad SHARED "vendor/glad/src/gl.c")
    set_target_properties(glad PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON INTERPROCEDURAL_OPTIMIZATION OFF)
target_compile_options(glad PRIVATE $<$<CONFIG:Release>:-Os -fno-lto>)
target_link_options(glad PRIVATE $<$<CONFIG:Release>:-fno-lto>)
    target_include_directories(glad PUBLIC "vendor/glad/include")
    if(SCIRENDER_BUILD_TESTS)
        add_custom_command(TARGET glad POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/tests"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:glad>"
                    "${CMAKE_BINARY_DIR}/tests/"
            COMMENT "Copying glad shared library next to test executables"
        )
    endif()

    add_library(glm INTERFACE)
    target_include_directories(glm INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/vendor")

    add_library(pugixml STATIC "vendor/pugixml/pugixml.cpp")
    target_include_directories(pugixml PUBLIC "vendor/pugixml")

    add_library(lz4 STATIC "vendor/lz4/lz4.c")
    target_include_directories(lz4 PUBLIC "vendor/lz4")

    add_library(lzma STATIC
        "vendor/lzma/LzmaDec.c"
        "vendor/lzma/7zAlloc.c"
        )
    target_include_directories(lzma PUBLIC "vendor/lzma")

    add_library(zlib STATIC
        "vendor/zlib/adler32.c"
        "vendor/zlib/compress.c"
        "vendor/zlib/crc32.c"
        "vendor/zlib/deflate.c"
        "vendor/zlib/gzclose.c"
        "vendor/zlib/gzlib.c"
        "vendor/zlib/gzread.c"
        "vendor/zlib/gzwrite.c"
        "vendor/zlib/infback.c"
        "vendor/zlib/inffast.c"
        "vendor/zlib/inflate.c"
        "vendor/zlib/inftrees.c"
        "vendor/zlib/trees.c"
        "vendor/zlib/uncompr.c"
        "vendor/zlib/zutil.c"
        )
    target_include_directories(zlib PUBLIC "vendor/zlib")

    # -----------------------------------------------------------------------
    # 3. CoreLib â€” parser, mesh, camera, colormaps   (Qt-free)
    # -----------------------------------------------------------------------
    set(_scirender_corelib_sources
        src/core/Camera.cpp
        src/core/camera_math.cpp
        src/io/mesh_loader.cpp
        src/core/mesh_quality.cpp
        src/core/FieldStore.cpp
        src/core/post_fields.cpp
        src/core/gradient_estimator.cpp
        src/core/isosurface.cpp
        src/core/cell_topology.cpp
        src/core/unstructured_volume.cpp
        src/core/plane_section.cpp
        src/core/plane_manipulator_math.h
        src/core/plane_manipulator_math.cpp
        src/core/plane_manipulator_model.h
        src/core/plane_manipulator_model.cpp
        src/io/mesh_utils.cpp
        src/io/vtk_parser.cpp
        src/io/vtk_common.cpp
        src/io/stl_parser.cpp
        src/io/stl_writer.cpp
        src/io/stl_writer.h
        src/io/obj_parser.cpp
        src/io/vtk_xml_parser.cpp
        src/io/pvd_parser.cpp
        src/io/pvd_writer.h
    )
    add_library(CoreLib SHARED ${_scirender_corelib_sources})
    set_target_properties(CoreLib PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON INTERPROCEDURAL_OPTIMIZATION OFF)
target_compile_options(CoreLib PRIVATE $<$<CONFIG:Release>:-Os -fno-lto>)
target_link_options(CoreLib PRIVATE $<$<CONFIG:Release>:-fno-lto>)
    target_include_directories(CoreLib PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(CoreLib PUBLIC glm pugixml zlib lz4 lzma)
    if(SCIRENDER_BUILD_TESTS)
        add_custom_command(TARGET CoreLib POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/tests"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:CoreLib>"
                    "${CMAKE_BINARY_DIR}/tests/"
            COMMENT "Copying CoreLib shared library next to test executables"
        )
    endif()

    # -----------------------------------------------------------------------
    # 3b. FvmCore â€” absorbed FVM solver (fvm_core) + CfdLib glue   (Qt-free)
    # -----------------------------------------------------------------------
    set(_scirender_fvmcore_sources
        src/mesh/Mesh.cpp
        src/mesh/BoundaryUtils.cpp
        src/field/Field.cpp
        src/field/VectorField.cpp
        src/fvm/Poisson.cpp
        src/fvm/Gradient.cpp
        src/fvm/SlopeLimiter.cpp
        src/fvm/Convection.cpp
        src/fvm/Momentum.cpp
        src/fvm/SSTModel.cpp
        src/fvm/ScalarTransport.cpp
        src/fvm/EnergyModel.cpp
        src/fvm/SIMPLE.cpp
        src/fvm/TransientDriver.cpp
        src/fvm/CFDSolver.cpp
        src/fvm/LinearSolverDispatcher.cpp
        src/fvm/BoundaryConditions.cpp
        src/fvm/PressureCorrection.cpp
        src/fvm/AMG.cpp
        src/io/VTKXMLWriter.cpp
        src/io/ANSYSMeshReader.cpp
        src/io/GmshReader.cpp
        src/cfd/stopping_criteria.cpp
        src/cfd/convergence_policy.cpp
    )
    add_library(FvmCore SHARED ${_scirender_fvmcore_sources})
    set_target_properties(FvmCore PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON INTERPROCEDURAL_OPTIMIZATION OFF)
target_compile_options(FvmCore PRIVATE $<$<CONFIG:Release>:-Os -fno-lto>)
target_link_options(FvmCore PRIVATE $<$<CONFIG:Release>:-fno-lto>)
    target_include_directories(FvmCore SYSTEM PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/vendor/eigen-3.4.0"
        "${CMAKE_CURRENT_SOURCE_DIR}/vendor/json"
    )
    target_compile_features(FvmCore PUBLIC cxx_std_20)
    target_link_libraries(FvmCore PUBLIC CoreLib OpenMP::OpenMP_CXX)
    if(SCIRENDER_BUILD_TESTS)
        add_custom_command(TARGET FvmCore POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/tests"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:FvmCore>"
                    "${CMAKE_BINARY_DIR}/tests/"
            COMMENT "Copying FvmCore shared library next to test executables"
        )
    endif()
    if(WIN32)
        # residentSetMiB() in SIMPLE.cpp uses GetProcessMemoryInfo.
        target_link_libraries(FvmCore PUBLIC psapi)
    endif()
    target_compile_definitions(FvmCore PUBLIC
        EIGEN_PARALLELIZE_OPENMP
        FVM_ALIGNMENT=64
        FVM_CACHE_LINE_SIZE=64
        AMGCL_NO_BOOST
    )
    target_sources(FvmCore PRIVATE src/io/CGNSReader.cpp)
    target_compile_definitions(FvmCore PUBLIC SCIRENDER_HAVE_CGNS=1)
    target_link_libraries(FvmCore PUBLIC CGNS::cgns_static)
    # NOTE: no -ffast-math / /fp:fast here.
    #
    # "Fast math" implies -ffinite-math-only (GCC) / /fp:fast (MSVC), i.e. the
    # compiler is allowed to assume that no value is ever NaN or infinite. Every
    # NaN/Inf guard in the solver (SIMPLE.cpp, Momentum.cpp, PressureCorrection.cpp)
    # is then compiled to `false` and the divergence detection is dead code: a
    # blown-up run silently propagates NaN into the velocity and pressure fields
    # instead of aborting. It also allows the reassociation of floating point
    # expressions, which breaks the exact telescoping of the flux sums the
    # continuity residual is built from.
    #
    # -fno-math-errno keeps the speed of the transcendental functions without
    # any of that.
    target_compile_options(FvmCore PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:
            -fno-math-errno
            -funroll-loops
            -fomit-frame-pointer
    >
        $<$<CXX_COMPILER_ID:MSVC>:
            /fp:precise
    >
    )

    set(_scirender_cfdlib_sources
        src/cfd/cfd_types.h
        src/cfd/case_codec.h
        src/cfd/material.h
        src/cfd/convergence_policy.h
        src/cfd/reports.h
        src/cfd/reports.cpp
        src/cfd/field_utils.h
        src/cfd/mesh_build_policy.h
        src/cfd/mesh_quality.h
        src/cfd/mesh_quality.cpp
        src/cfd/cfd_mesh_adapter.h
        src/cfd/cfd_mesh_adapter.cpp
        src/cfd/mesher_service.h
        src/cfd/mesher_service.cpp
        src/cfd/cgns_writer.h
        src/cfd/cgns_writer.cpp
        src/cfd/cfd_result_builder.h
        src/cfd/cfd_result_builder.cpp
        src/cfd/solution_state.h
        src/cfd/cfd_session.h
        src/cfd/cfd_session.cpp
        src/cfd/stopping_criteria.h
    )
    add_library(CfdLib SHARED ${_scirender_cfdlib_sources})
    set_target_properties(CfdLib PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON INTERPROCEDURAL_OPTIMIZATION OFF)
target_compile_options(CfdLib PRIVATE $<$<CONFIG:Release>:-Os -fno-lto>)
target_link_options(CfdLib PRIVATE $<$<CONFIG:Release>:-fno-lto>)
    target_include_directories(CfdLib PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/src/core")
    target_link_libraries(CfdLib PUBLIC CoreLib FvmCore MeshGenLib)
    if(SCIRENDER_BUILD_TESTS)
        add_custom_command(TARGET CfdLib POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/tests"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:CfdLib>"
                    "${CMAKE_BINARY_DIR}/tests/"
            COMMENT "Copying CfdLib shared library next to test executables"
        )
    endif()

    # -----------------------------------------------------------------------
    # 3b. MeshGenLib â€” surface remesher (Qt-free)
    # -----------------------------------------------------------------------
    set(_scirender_meshgenlib_sources
        src/meshgen/size_field.cpp
        src/meshgen/surface_halfedge.cpp
        src/meshgen/classify3d.cpp
        src/meshgen/surface_remesh.cpp
        src/meshgen/thin_surface.cpp
        src/meshgen/curve_remesh.cpp
        src/meshgen/fix_edge_folds.cpp
        src/meshgen/surface_repair.cpp
        src/meshgen/solid_normalization.cpp
        src/meshgen/surface_remesh_staged.cpp
        src/meshgen/mesh_pipeline.cpp
        src/meshgen/volume_meshing.cpp
        src/meshgen/triangle_quality.cpp
        src/meshgen/octree.cpp
        src/meshgen/volume_mesh.cpp
        src/meshgen/layers.cpp
        src/meshgen/delaunay.cpp
        src/meshgen/prism_volume.cpp
        src/meshgen/front_recovery.cpp
    )
    add_library(MeshGenLib SHARED ${_scirender_meshgenlib_sources})
    set_target_properties(MeshGenLib PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON INTERPROCEDURAL_OPTIMIZATION OFF)
target_compile_options(MeshGenLib PRIVATE $<$<CONFIG:Release>:-Os -fno-lto>)
target_link_options(MeshGenLib PRIVATE $<$<CONFIG:Release>:-fno-lto>)
    target_include_directories(MeshGenLib PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(MeshGenLib PUBLIC CoreLib FvmCore)
    target_compile_features(MeshGenLib PUBLIC cxx_std_20)
    if(SCIRENDER_BUILD_TESTS)
        add_custom_command(TARGET MeshGenLib POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/tests"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:MeshGenLib>"
                    "${CMAKE_BINARY_DIR}/tests/"
            COMMENT "Copying MeshGenLib shared library next to test executables"
        )
    endif()

    # -----------------------------------------------------------------------
    # 3c. RenderCore â€” the CPU-side of the render layer   (Qt-free)
    #
    #     Streamline/vector-glyph set construction and the GL RAII helpers
    #     carry no Qt dependency, so they can be linked (and tested) without
    #     pulling in Qt6 or a live GL context.
    #
    #     The LIC vector texture cache lives here too: the part that decides
    #     the resolution of the sampled velocity field is pure CPU work and is
    #     covered by the regression suite (tests/render/lic_vector_texture_test.cpp).
    # -----------------------------------------------------------------------
    set(_scirender_rendercore_sources
        src/render/streamlines/StreamlineSet.cpp
        src/render/streamlines/VectorGlyphSet.cpp
        src/render/streamlines/domain/FieldDomain.cpp
        src/render/streamlines/domain/Sampling.cpp
        src/render/streamlines/integrate/Integration.cpp
        src/render/streamlines/geometry/GeometryBuilder.cpp
        src/render/foundation/host_services.cpp
        src/render/foundation/colorbar_store.cpp
        src/render/foundation/gl_raii.cpp
        src/render/passes/VectorTextureCache.cpp
        src/render/overlays/AviMjpegWriter.cpp
        src/render/foundation/TextRaster.cpp
        src/render/foundation/stb_impl.cpp
        src/render/overlays/gizmo.cpp
        src/render/overlays/screenshot_capture.cpp
        src/render/settings/async_task.cpp
        src/render/settings/animation_controller.cpp
        src/render/settings/animation_exporter_core.cpp
    )
    add_library(RenderCore SHARED ${_scirender_rendercore_sources})
    set_target_properties(RenderCore PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON INTERPROCEDURAL_OPTIMIZATION OFF)
target_compile_options(RenderCore PRIVATE $<$<CONFIG:Release>:-Os -fno-lto>)
target_link_options(RenderCore PRIVATE $<$<CONFIG:Release>:-fno-lto>)
    target_include_directories(RenderCore PRIVATE ${SCIRENDER_GENERATED_DIR})
    target_link_libraries(RenderCore PUBLIC CoreLib glad)
    target_include_directories(RenderCore PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/vendor/stb")
    if(SCIRENDER_BUILD_TESTS)
        add_custom_command(TARGET RenderCore POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/tests"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:RenderCore>"
                    "${CMAKE_BINARY_DIR}/tests/"
            COMMENT "Copying RenderCore shared library next to test executables"
        )
    endif()
endif()

if(SCIRENDER_BUILD_APP OR SCIRENDER_BUILD_RENDERLIB)
    # -----------------------------------------------------------------------
    # 4. RenderLib â€” renderer, GL managers, streamlines, glyphs, overlays
    #    (Qt-free: links only CoreLib/RenderCore/glad/OpenGL)
    #
    #    All Qt-free libs are now built as shared libraries (DLLs on Windows).
    #    Because RenderLib carries no Qt dependency it is the only module that
    #    is sensible to ship as a DLL/shared object; the solver libs follow the
    #    same linkage for consistency.
    # -----------------------------------------------------------------------
    set(_scirender_renderlib_sources
        src/render/foundation/renderer.cpp
        src/render/settings/render_settings_core.cpp
        src/render/settings/isosurface_controller.cpp
        src/render/settings/plane_section_controller.cpp
        src/render/settings/derived_volume_controller.cpp

        src/render/foundation/LightingModel.cpp
        src/render/passes/ColormapManager.cpp
        src/render/passes/MeshGLManager.cpp
        src/render/passes/MeshPass.cpp
        src/render/passes/SurfaceLicPass.cpp
        src/render/passes/GlyphPass.cpp
        src/render/passes/ParticlePass.cpp
        src/render/passes/VolumePass.cpp
        src/render/passes/VolumeTextureCache.cpp
        src/render/overlays/VolumeSliceOverlay.cpp
        src/render/passes/WireframePass.cpp
        src/render/passes/DepthPeelPass.cpp
        src/render/passes/LodScheduler.cpp
        src/render/passes/PlotKernel.cpp
        src/render/overlays/light_markers.cpp
        src/render/overlays/colorbar_overlay.cpp
        src/render/overlays/BBoxOverlay.cpp
        src/render/overlays/PlaneManipulatorOverlay.cpp
        src/render/overlays/QualityOverlayRenderer.cpp
        src/render/overlays/LineProbeOverlay.cpp
        src/render/overlays/ProbeOverlay.cpp
        src/render/streamlines/StreamlineController.cpp
    )
    add_library(RenderLib SHARED ${_scirender_renderlib_sources})
    set_target_properties(RenderLib PROPERTIES
        WINDOWS_EXPORT_ALL_SYMBOLS ON
        INTERPROCEDURAL_OPTIMIZATION OFF
        AUTOMOC OFF)
target_compile_options(RenderLib PRIVATE $<$<CONFIG:Release>:-Os -fno-lto>)
target_link_options(RenderLib PRIVATE $<$<CONFIG:Release>:-fno-lto>)
    if(SCIRENDER_BUILD_TESTS)
        add_custom_command(TARGET RenderLib POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/tests"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:RenderLib>"
                    "${CMAKE_BINARY_DIR}/tests/"
            COMMENT "Copying RenderLib shared library next to test executables"
        )
    endif()
    target_include_directories(RenderLib PRIVATE ${SCIRENDER_GENERATED_DIR})
    target_link_libraries(RenderLib PUBLIC CoreLib RenderCore glad OpenGL::GL)

endif()

if(SCIRENDER_BUILD_APP)
    # -----------------------------------------------------------------------
    # 5. Main Application Target
    # -----------------------------------------------------------------------
    add_executable(SciRender
        src/app/main.cpp
        src/app/gpu_preference.cpp
        src/app/cli_options.cpp
        src/app/cli_options.h
        src/app/cli_runner.cpp
        src/app/cli_runner.h
        src/ui/viewport_widget.cpp
        src/ui/viewport_widget.h
        src/ui/render_settings.cpp
        src/ui/render_settings.h
        src/ui/render_settings_apply.cpp
        src/ui/animation_exporter.cpp
        src/ui/animation_exporter.h
        src/ui/colorbar_style_dialog.cpp
        src/ui/colorbar_style_dialog.h
        src/ui/uikit.cpp
        src/ui/uikit.h
        src/ui/cfd_bc_dialog.cpp
        src/ui/cfd_bc_dialog.h
        src/ui/cfd_material_library.cpp
        src/ui/cfd_material_library.h
        src/ui/cfd_advanced_dialog.cpp
        src/ui/cfd_advanced_dialog.h
        src/ui/cfd_initialize_dialog.cpp
        src/ui/cfd_initialize_dialog.h
        src/ui/widgets/colormap_combo.cpp
        src/ui/widgets/colormap_combo.h
        src/ui/widgets/scientific_spin_box.h
        src/ui/widgets/wheel_guard.h
        src/ui/widgets/stopping_criteria_dialog.cpp
        src/ui/widgets/stopping_criteria_dialog.h
        src/ui/widgets/stopping_criteria_model.cpp
        src/ui/widgets/stopping_criteria_model.h
        src/ui/widgets/range_editor.cpp
        src/ui/widgets/range_editor.h
        src/ui/widgets/plot_widget.cpp
        src/ui/widgets/plot_widget.h
         src/ui/widgets/line_plot_widget.cpp
         src/ui/widgets/line_plot_widget.h
         src/ui/widgets/monitor_plot_widget.cpp
         src/ui/widgets/monitor_plot_widget.h
         src/ui/widgets/monitor_panel.cpp
         src/ui/widgets/monitor_panel.h
        src/ui/widgets/plot_legend.cpp
        src/ui/widgets/plot_legend.h
        src/ui/widgets/plot_window.cpp
        src/ui/widgets/plot_window.h
        src/ui/widgets/transfer_function_widget.cpp
        src/ui/widgets/transfer_function_widget.h
        src/ui/animation_export_dialog.cpp
        src/ui/animation_export_dialog.h
        src/ui/main_window.cpp
        src/ui/main_window.h
        src/ui/sidebar_layout_sweep.cpp
        src/ui/solver_output_sink.cpp
        src/ui/solver_output_sink.h
        src/ui/forms/main_window.ui
        src/ui/forms/scalar_page.ui
        src/ui/forms/isosurface_page.ui
        src/ui/forms/plane_section_page.ui
        src/ui/forms/probe_page.ui
        src/ui/forms/lighting_page.ui
        src/ui/forms/clipping_page.ui
        src/ui/forms/vectors_page.ui
        src/ui/forms/volume_page.ui
        src/ui/forms/streamlines_page.ui
        src/ui/forms/screenshot_page.ui
        src/ui/forms/mesh_info_page.ui
        src/ui/forms/animation_page.ui
        src/ui/forms/postproc_page.ui
        src/ui/forms/cfd_case_page.ui
        src/ui/panel_helpers.h
        src/ui/panel_helpers.cpp
        src/ui/vector_input.h
        src/ui/vector_input.cpp
        src/ui/pages/sidebar_page.h
        src/ui/pages/sidebar_page.cpp
        src/ui/pages/lighting_page.h
        src/ui/pages/lighting_page.cpp
        src/ui/pages/clipping_page.h
        src/ui/pages/clipping_page.cpp
        src/ui/pages/scalar_page.h
        src/ui/pages/scalar_page.cpp
        src/ui/pages/vectors_page.h
        src/ui/pages/vectors_page.cpp
        src/ui/pages/streamlines_page.h
        src/ui/pages/streamlines_page.cpp
        src/ui/pages/plane_section_page.h
        src/ui/pages/plane_section_page.cpp
        src/ui/pages/volume_page.h
        src/ui/pages/volume_page.cpp
        src/ui/pages/isosurface_page.h
        src/ui/pages/isosurface_page.cpp
        src/ui/pages/probe_page.h
        src/ui/pages/probe_page.cpp
        src/ui/pages/mesh_info_page.h
        src/ui/pages/mesh_info_page.cpp
        src/ui/pages/screenshot_page.h
        src/ui/pages/screenshot_page.cpp
        src/ui/pages/animation_page.h
        src/ui/pages/animation_page.cpp
        src/ui/pages/plots_page.h
        src/ui/pages/plots_page.cpp
        src/ui/pages/cfd_case_page.h
        src/ui/pages/cfd_case_page.cpp
        src/ui/pages/meshing_page.h
        src/ui/pages/meshing_page.cpp
        src/ui/pages/reports_page.h
        src/ui/pages/reports_page.cpp
        src/ui/controllers/cfd_controller.h
        src/ui/controllers/cfd_controller.cpp
        src/ui/pages/postproc_page.h
        src/ui/pages/postproc_page.cpp
        assets/app_icon.rc
    )

    # Standardized path normalization for Windows Resource Compiler
    file(TO_CMAKE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/assets/app_icon.ico" APP_ICON_PATH)
    target_compile_definitions(SciRender PRIVATE
        APP_ICON_SRC="${APP_ICON_PATH}"
    )

    target_link_libraries(SciRender PRIVATE CoreLib RenderLib CfdLib
        Qt6::Core Qt6::Gui Qt6::Widgets Qt6::OpenGLWidgets Qt6::Concurrent Qt6::Svg)

    # Standard Qt6 Project Setup (Handles deployment dynamic copying)
    qt_standard_project_setup()

    # -----------------------------------------------------------------------
    # 6. Resources
    # -----------------------------------------------------------------------
    set(SHADER_FILES
        src/shaders/mesh.vert
        src/shaders/mesh.frag
        src/shaders/pbr_common.glsl
        src/shaders/mesh_clip.geo
        src/shaders/clip_cull.comp
        src/shaders/wire.vert
        src/shaders/wire.geo
        src/shaders/wire.frag
        src/shaders/wire_clip.vert
        src/shaders/wire_clip.geo
        src/shaders/glyph.vert
        src/shaders/glyph.frag
        src/shaders/bbox.vert
        src/shaders/bbox.frag
        src/shaders/bbox_text.vert
        src/shaders/bbox_text.frag
        src/shaders/streamline.vert
        src/shaders/streamline.frag
        src/shaders/seed.vert
        src/shaders/seed.frag
        src/shaders/particle.vert
        src/shaders/particle.frag
        src/shaders/volume.vert
        src/shaders/volume.frag
        src/shaders/volume_slice.vert
        src/shaders/volume_slice.frag
        src/shaders/plot_histogram.comp
        src/shaders/lod.comp
        src/shaders/lod_output.comp
        src/shaders/lod_tris.comp
        src/shaders/quality_overlay.vert
        src/shaders/quality_overlay.frag
        src/shaders/depth_peel.vert
        src/shaders/depth_peel.frag
        src/shaders/composite.vert
        src/shaders/peel_blit.frag
        src/shaders/surface_lic.frag
        src/shaders/lic_flow.frag
        src/shaders/lic_convolve.frag
    )
    qt_add_resources(SciRender "shaders"
        PREFIX "/"
        FILES ${SHADER_FILES}
    )

    qt_add_resources(SciRender "icons"
        PREFIX "/"
        FILES
            src/resources/icons/wireframe.svg
            src/resources/icons/surface.svg
            src/resources/icons/points.svg
            src/resources/icons/bounding_box.svg
            src/resources/icons/auto_rotate.svg
            src/resources/icons/parallel_view.svg
            src/resources/icons/volume.svg
            src/resources/icons/eye.svg
            src/resources/icons/eye-off.svg
            src/resources/icons/ortho_px.svg
            src/resources/icons/ortho_nx.svg
            src/resources/icons/ortho_py.svg
            src/resources/icons/ortho_ny.svg
            src/resources/icons/ortho_pz.svg
            src/resources/icons/ortho_nz.svg
            src/resources/icons/reset.svg
    )

    # Bundled font for the bbox SDF atlas (DejaVu Sans, OFL â€” see
    # src/resources/fonts/LICENSE-DejaVu.txt).
    qt_add_resources(SciRender "fonts"
        PREFIX "/"
        FILES
            src/resources/fonts/DejaVuSans.ttf
    )

    # -----------------------------------------------------------------------
    # 7. Post-Build Pipeline Automation (Shader Dynamic Sync)
    # -----------------------------------------------------------------------
    add_custom_command(TARGET SciRender POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:SciRender>/shaders"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
                "${CMAKE_CURRENT_SOURCE_DIR}/src/shaders"
                "$<TARGET_FILE_DIR:SciRender>/shaders"
        COMMENT "--- Synchronizing runtime GLSL shader files ---"
    )

    # -----------------------------------------------------------------------
    # 8. Install & Packaging (for windeployqt + Inno Setup portable ZIP)
    #    Used by CI: cmake --install build --prefix package
    # -----------------------------------------------------------------------
    install(TARGETS SciRender DESTINATION .)
    install(TARGETS CoreLib FvmCore MeshGenLib CfdLib RenderCore glad RenderLib
        RUNTIME DESTINATION .
        LIBRARY DESTINATION .
        ARCHIVE DESTINATION .)
    install(DIRECTORY src/shaders DESTINATION shaders)
    install(FILES README.md DESTINATION . OPTIONAL)
endif()

# ---------------------------------------------------------------------------
# 9. Test Suite â€” one CTest row per doctest test case
# ---------------------------------------------------------------------------
if(SCIRENDER_BUILD_TESTS)
    add_subdirectory(vendor/doctest)
    enable_testing()
    add_subdirectory(tests)
endif()








