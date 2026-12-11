# ---------------------------------------------------------------------------
# Test suite.
#
# A subdirectory of the root project: the tests link the real CoreLib /
# FvmCore / CfdLib / RenderCore targets, so there is exactly one copy of the
# production sources in the build graph and the suite can never drift from
# the application.
#
# Every test binary is discovered by CTest with one row per doctest test case
# (see cmake/DiscoverDoctestTests.cmake).
# ---------------------------------------------------------------------------

include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/DiscoverDoctestTests.cmake")

file(TO_CMAKE_PATH "${PROJECT_SOURCE_DIR}/samples" SCIRENDER_SAMPLES_DIR)

set(SCIRENDER_TEST_SUPPORT_SOURCES
    support/doctest_main.cpp
    support/test_support.cpp
    support/mesh_fixtures.cpp)

# The fvm fixtures need the solver's Mesh, so they only go into the suites
# that link FvmCore.
set(SCIRENDER_FVM_TEST_SUPPORT_SOURCES
    support/fvm_fixtures.cpp)

# scirender_add_test_suite(<target> SOURCES <files...> LIBRARIES <libs...>
#                          [REGISTRIES <files...>])
#
# Adds a test executable, wires up the shared support code, points it at the
# repository's sample fixtures and registers every test case with CTest.
# REGISTRIES lists known-failure files: the listed test cases are registered
# with WILL_FAIL TRUE so they pass while the defect is open (see
# cmake/DiscoverDoctestTests.cmake).
function(scirender_add_test_suite target)
    cmake_parse_arguments(ARG "" "" "SOURCES;LIBRARIES;REGISTRIES" "" ${ARGN})

    add_executable(${target}
        ${ARG_SOURCES}
        ${SCIRENDER_TEST_SUPPORT_SOURCES})

    target_link_libraries(${target} PRIVATE ${ARG_LIBRARIES} doctest::doctest)

    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")

    target_compile_features(${target} PRIVATE cxx_std_20)

    target_compile_definitions(${target} PRIVATE
        SCIRENDER_SAMPLES_DIR="${SCIRENDER_SAMPLES_DIR}"
        SCIRENDER_TEST_TMP_DIR="${CMAKE_CURRENT_BINARY_DIR}/tmp")

    scirender_discover_tests(${target} REGISTRIES ${ARG_REGISTRIES})
endfunction()

# ---------------------------------------------------------------------------
# core — parsers, field store, post-processing, isosurface, camera math
# ---------------------------------------------------------------------------
set(scirender_core_sources
    core/parse_test.cpp
    core/isosurface_test.cpp
    core/cell_topology_test.cpp
    core/unstructured_volume_test.cpp
    core/pvd_test.cpp
    core/field_names_test.cpp
    core/anim_range_test.cpp
    core/post_fields_test.cpp
    core/post_fields_visualization_test.cpp
    core/plane_section_test.cpp
    core/camera_math_test.cpp
    core/plane_manipulator_math_test.cpp
    core/plane_manipulator_model_test.cpp
    core/plane_geometry_test.cpp
    core/plot_axes_math_test.cpp
)
set(scirender_core_libs CoreLib)
# renderer.h pulls in Qt (+glad) headers, only available when the app is built;
# keep the Qt-free test-only preset able to configure.
if(SCIRENDER_BUILD_APP)
    list(APPEND scirender_core_sources core/plane_section_model_test.cpp)
    list(APPEND scirender_core_sources core/render_settings_plane_sections_test.cpp)
    list(APPEND scirender_core_libs Qt6::Core Qt6::OpenGLWidgets glad RenderLib)
endif()
scirender_add_test_suite(scirender_core_tests
    SOURCES ${scirender_core_sources}
    LIBRARIES ${scirender_core_libs})

# ---------------------------------------------------------------------------
# fvm — steady solver benchmarks: Ghia cavity and skewed tetrahedral channel.
#
# The Ghia cavity case is named "slow.*" so that it carries the "slow" CTest
# label and can be excluded with `ctest -LE slow`.
# ---------------------------------------------------------------------------
scirender_add_test_suite(scirender_fvm_tests
    SOURCES
        fvm/cavity_msh_test.cpp
        fvm/energy_solve_test.cpp
        fvm/skewed_tet_solve_test.cpp
        fvm/buoyancy_test.cpp
        fvm/thermal_cavity_test.cpp
    LIBRARIES
        FvmCore
        CfdLib
        CoreLib)

# ---------------------------------------------------------------------------
# render — CPU-side render helpers (no GL context required)
# ---------------------------------------------------------------------------
scirender_add_test_suite(scirender_render_tests
    SOURCES
        render/streamline_legacy_test.cpp
        render/streamline_pipeline_test.cpp
        render/lic_vector_texture_test.cpp
    LIBRARIES
        RenderCore
        CoreLib
        glad)

# ---------------------------------------------------------------------------
# cfd — the CFD fundamentals suite
#
# One test case per operator behaviour. The cases that encode a contract the
# solver does not yet honour are listed in cfd/known_failures.txt: they are
# registered with WILL_FAIL TRUE, so the suite stays green while the defects
# are open, and each one turns red as soon as the solver is fixed.
#
#   ctest --test-dir build-tests -L known-broken --output-on-failure
#
# lists the outstanding work with the real diagnostic of every defect.
# ---------------------------------------------------------------------------
scirender_add_test_suite(scirender_cfd_tests
    SOURCES
        cfd/mesh_geometry_test.cpp
        cfd/gradient_test.cpp
        cfd/slope_limiter_test.cpp
        cfd/poisson_test.cpp
        cfd/nonorthogonal_correction_test.cpp
        cfd/convection_test.cpp
        cfd/momentum_convection_test.cpp
        cfd/pressure_correction_test.cpp
        cfd/velocity_correction_test.cpp
        cfd/session_continue_test.cpp
        cfd/energy_session_test.cpp
        cfd/boundary_conditions_test.cpp
        cfd/convergence_policy_test.cpp
        cfd/case_codec_transient_test.cpp
        cfd/mesh_quality_test.cpp
        cfd/amg_settings_test.cpp
        cfd/amg_hierarchy_test.cpp
        cfd/face_pressure_correction_test.cpp
        cfd/nonorthogonal_pressure_solve_test.cpp
        cfd/residual_test.cpp
        cfd/mesh_adapter_test.cpp
        cfd/cgns_adapter_test.cpp
        cfd/material_test.cpp
        cfd/reports_test.cpp
        ${SCIRENDER_FVM_TEST_SUPPORT_SOURCES}
    LIBRARIES
        FvmCore
        CfdLib
        CoreLib
    REGISTRIES
        "${CMAKE_CURRENT_SOURCE_DIR}/cfd/known_failures.txt")
# Case codec is Qt-dependent; link QtCore when available (app builds).
# The codec test case is __has_include-guarded so the Qt-free tests
# preset still builds (case excluded there).
if(TARGET Qt6::Core)
    target_link_libraries(scirender_cfd_tests PRIVATE Qt6::Core)
endif()

# ---------------------------------------------------------------------------
# responsive inspector layout scaffolding (Qt Widgets app-enabled checks)
# ---------------------------------------------------------------------------
if(SCIRENDER_BUILD_APP)
    # One rendered app sweep over every registered page. Internal check names
    # are namespaced render.sidebar_shell.*, render.sidebar_page.*,
    # render.sidebar_full_width.*, render.sidebar_registration.*, and
    # render.sidebar_layout.*; they are not separate CTest rows.
    add_test(NAME render.sidebar_layout COMMAND SciRender)
    set_tests_properties(render.sidebar_layout PROPERTIES
        ENVIRONMENT "SCIRENDER_UI_LAYOUT_TEST=1;QT_QPA_PLATFORM=offscreen"
        WORKING_DIRECTORY "$<TARGET_FILE_DIR:SciRender>")

    # Real independent checks for reusable SidebarPage scaffolding, not a
    # placeholder and not a duplicate of the all-page app sweep.
    add_executable(scirender_sidebar_layout_tests
        render/sidebar_layout_test.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/panel_helpers.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/pages/sidebar_page.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/uikit.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/range_editor.cpp
        ${PROJECT_SOURCE_DIR}/src/ui/widgets/wheel_guard.h)
    target_include_directories(scirender_sidebar_layout_tests PRIVATE
        "${PROJECT_SOURCE_DIR}/src"
        "${PROJECT_SOURCE_DIR}/src/ui")
    target_compile_features(scirender_sidebar_layout_tests PRIVATE cxx_std_20)
    target_link_libraries(scirender_sidebar_layout_tests PRIVATE
        Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Svg RenderLib)
    add_test(NAME render.sidebar_page COMMAND scirender_sidebar_layout_tests)
    set_tests_properties(render.sidebar_page PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

    # Static source contract (no Qt runtime needed).
    add_test(NAME render.sidebar_layout.static
        COMMAND ${CMAKE_COMMAND}
            -DROOT=${PROJECT_SOURCE_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/render/sidebar_layout_contract.cmake)
endif()
