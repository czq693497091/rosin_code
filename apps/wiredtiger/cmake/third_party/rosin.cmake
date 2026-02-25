if(NOT HAVE_LIBROSIN)
    # We can't construct a rosin library target.
    return()
endif()

if (NOT ENABLE_ROSIN)
  # We don't want to construct a rosin library target.
  return()
endif()

if(TARGET wt::rosin)
    # Avoid redefining the imported library.
    return()
endif()

# Define the imported rosin library target that can be subsequently linked across the build system.
# We use the double colons (::) as a convention to tell CMake that the target name is associated
# with an IMPORTED target (which allows CMake to issue a diagnostic message if the library wasn't found).
add_library(wt::rosin SHARED IMPORTED GLOBAL)
set_target_properties(wt::rosin PROPERTIES
    IMPORTED_LOCATION ${HAVE_LIBROSIN}
)
if (HAVE_LIBROSIN_INCLUDES)
    set_target_properties(wt::rosin PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES ${HAVE_LIBROSIN_INCLUDES}
    )
endif()

target_link_libraries(wt::rosin INTERFACE "-lstdc++ -lrt -ldl -pthread")