# Static contract for responsive inspector pages.
# Run: cmake -DROOT=<repo> -P tests/render/sidebar_layout_contract.cmake
# Fails (message(FATAL_ERROR)) on violations outside the allowlist below.
# Layout sizing anti-patterns have no exceptions. Stylesheet exceptions are
# file-scoped semantic-status/scoped-theme uses, inventoried below.
# shortcut: stylesheet allowlist is file-wide (not per-call), upgrade when a
# new non-semantic stylesheet appears in an allowlisted file.
# shortcut: minimum-width rule matches digit-leading literals only, upgrade
# to expression-aware parsing if computed minimums reappear in pages.

if(NOT DEFINED ROOT OR ROOT STREQUAL "")
    message(FATAL_ERROR "sidebar_layout_contract: -DROOT=<repo> required")
endif()
get_filename_component(ROOT "${ROOT}" ABSOLUTE)

set(violations "")

# Match-count helper: appends "<file>: <pattern> xN" for each regex hit.
function(check_pattern file text pattern label)
    string(REGEX MATCHALL "${pattern}" hits "${text}")
    if(hits)
        list(LENGTH hits n)
        list(APPEND violations "${file}: ${label} x${n}")
        set(violations "${violations}" PARENT_SCOPE)
    endif()
endfunction()

# --- C++ page rules -------------------------------------------------------
file(GLOB page_sources "${ROOT}/src/ui/pages/*.cpp")
foreach(file IN LISTS page_sources)
    file(READ "${file}" text)
    check_pattern("${file}" "${text}" "setFixedWidth\\([^)]*\\)" "setFixedWidth")
    check_pattern("${file}" "${text}" "setFixedSize\\([^)]*\\)" "setFixedSize")
    check_pattern("${file}" "${text}" "setMinimumWidth\\([1-9][0-9]*\\)" "setMinimumWidth(nonzero)")
    string(REGEX MATCHALL "setMaximumWidth\\([^)]*\\)" maxhits "${text}")
    foreach(hit IN LISTS maxhits)
        if(NOT hit MATCHES "QWIDGETSIZE_MAX")
            list(APPEND violations "${file}: setMaximumWidth(bounded): ${hit}")
        endif()
    endforeach()
    check_pattern("${file}" "${text}" "kSidebarWidth" "kSidebarWidth")
    check_pattern("${file}" "${text}" "kNavWidthApprox" "kNavWidthApprox")
    check_pattern("${file}" "${text}" "DontWrapRows|FieldsStayAtSizeHint" "non-wrapping-form-policy")

    # True enforcement: raw layout/field construction is banned in pages.
    # Code-built pages must use sb::InspectorBuilder / sb:: kit rows, which
    # create layouts/widgets internally (panel_helpers). Legacy structural
    # files are inventoried exceptions below (shrink as migrated); any NEW
    # page file gets the full ban automatically.
    # shortcut: allowlist is per-file, not per-call; upgrade if new raw
    # construction appears in an allowlisted legacy file.
    set(layout_ban_exempt FALSE)
    if(file MATCHES "streamlines_page\\.cpp" OR
       file MATCHES "reports_page\\.cpp" OR
       file MATCHES "cfd_case_page\\.cpp" OR
       file MATCHES "plots_page\\.cpp" OR
       file MATCHES "sidebar_page\\.cpp")
        set(layout_ban_exempt TRUE)
    elseif(file MATCHES "plane_section_page\\.cpp" OR
           file MATCHES "vectors_page\\.cpp")
        # Inventoried single constructions with no kit equivalent today:
        # plane percent-slider composite; vectors color-mode combo swap.
        set(layout_ban_exempt TRUE)
    endif()
    if(NOT layout_ban_exempt)
        check_pattern("${file}" "${text}" "new QVBoxLayout" "raw-QVBoxLayout")
        check_pattern("${file}" "${text}" "new QHBoxLayout" "raw-QHBoxLayout")
        check_pattern("${file}" "${text}" "new QFormLayout" "raw-QFormLayout")
        check_pattern("${file}" "${text}" "new QComboBox" "raw-QComboBox")
        check_pattern("${file}" "${text}" "new QSpinBox" "raw-QSpinBox")
        check_pattern("${file}" "${text}" "new QDoubleSpinBox" "raw-QDoubleSpinBox")
        check_pattern("${file}" "${text}" "new QLineEdit" "raw-QLineEdit")
        check_pattern("${file}" "${text}" "new QSlider" "raw-QSlider")
    endif()

    # Stylesheets: banned by default; inventoried semantic/scoped exceptions:
    # plane_section_page (scoped list theme), streamlines_page (palette(mid)
    # banner), cfd_case_page (solveMonitor palette readout), mesh_info_page
    # (ok/fail status colors), animation_page (warning status + clear),
    # reports_page (palette(mid) status), postproc_page (palette(base) readout).
    if(file MATCHES "plane_section_page\\.cpp" OR
       file MATCHES "streamlines_page\\.cpp" OR
       file MATCHES "cfd_case_page\\.cpp" OR
       file MATCHES "mesh_info_page\\.cpp" OR
       file MATCHES "animation_page\\.cpp" OR
       file MATCHES "reports_page\\.cpp" OR
       file MATCHES "postproc_page\\.cpp")
        # allowed file; semantic/scoped uses only (see above)
    else()
        check_pattern("${file}" "${text}" "setStyleSheet\\(" "setStyleSheet")
    endif()
endforeach()

# --- Qt Designer form rules ----------------------------------------------
# Label-column width locks (72/56/64) and icon-button locks (28) are banned.
# 36px numeric readout fields remain allowed (runtime-normalized).
file(GLOB form_sources "${ROOT}/src/ui/forms/*.ui")
foreach(file IN LISTS form_sources)
    file(READ "${file}" text)
    check_pattern("${file}" "${text}" "<width>(72|56|64|28)</width>" "ui-width-lock")
    check_pattern("${file}" "${text}" "DontWrapRows|FieldsStayAtSizeHint" "non-wrapping-form-policy")
endforeach()

if(violations)
    list(LENGTH violations count)
    string(JOIN "\n" joined ${violations})
    message(FATAL_ERROR "sidebar_layout_contract: ${count} violation group(s):\n${joined}")
endif()

message(STATUS "sidebar_layout_contract: PASS")
