set(HEPHAESTUS_FOUNDATION_FORBIDDEN_TARGETS
    HephaestusRuntime HephaestusEditorCore HephaestusAutomationCore HephaestusMcpCore HephaestusTextureBuild
    HephaestusBuildCore HephaestusInputCore HephaestusToolsCommon Jolt RecastDetour lightusd_static)
set(HEPHAESTUS_FOUNDATION_FORBIDDEN_LIBRARY_PATTERN "(^|[/\\\\])(lua[0-9]*|Jolt|Recast|Detour|Qt6[A-Za-z]*|mfplat|mfuuid)[^/\\\\]*$|^Qt6::|^Lua::")

function(_hephaestus_foundation_walk target chain)
    get_property(_visited GLOBAL PROPERTY _HEPHAESTUS_FOUNDATION_VISITED)
    if(target IN_LIST _visited)
        return()
    endif()
    set_property(GLOBAL APPEND PROPERTY _HEPHAESTUS_FOUNDATION_VISITED "${target}")
    get_target_property(_aliased ${target} ALIASED_TARGET)
    if(_aliased)
        set(target ${_aliased})
    endif()
    set(_items)
    foreach(_property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
        get_target_property(_values ${target} ${_property})
        if(_values)
            list(APPEND _items ${_values})
        endif()
    endforeach()
    foreach(_item IN LISTS _items)
        string(REGEX REPLACE "^\\$<LINK_ONLY:(.*)>$" "\\1" _item "${_item}")
        string(REGEX REPLACE "^::@\\([^)]*\\)" "" _item "${_item}")
        if(_item STREQUAL "" OR _item MATCHES "^\\$<")
            continue()
        endif()
        set(_next_chain "${chain} -> ${_item}")
        if(_item IN_LIST HEPHAESTUS_FOUNDATION_FORBIDDEN_TARGETS OR _item MATCHES "${HEPHAESTUS_FOUNDATION_FORBIDDEN_LIBRARY_PATTERN}")
            message(FATAL_ERROR "HephaestusFoundation must not depend on gameplay, editor or Qt libraries: ${_next_chain}")
        endif()
        if(TARGET ${_item})
            _hephaestus_foundation_walk(${_item} "${_next_chain}")
        endif()
    endforeach()
endfunction()

function(hephaestus_check_foundation_link_graph)
    set_property(GLOBAL PROPERTY _HEPHAESTUS_FOUNDATION_VISITED "")
    _hephaestus_foundation_walk(HephaestusFoundation "HephaestusFoundation")
endfunction()

hephaestus_check_foundation_link_graph()

if(HEPHAESTUS_BUILD_COMPAT_TESTS)
    add_executable(FoundationBoundaryTests engine/Tests/FoundationBoundaryTests.cpp)
    target_link_libraries(FoundationBoundaryTests PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,HephaestusFoundation>")
    add_test(NAME FoundationBoundaryLink COMMAND FoundationBoundaryTests)

    get_target_property(_foundation_sources HephaestusFoundation SOURCES)
    list(JOIN _foundation_sources "|" _foundation_sources)
    add_test(NAME FoundationBoundaryIncludes
        COMMAND ${CMAKE_COMMAND}
            "-DENGINE_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
            "-DSOURCES=${_foundation_sources}"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CheckFoundationIncludes.cmake")
endif()
