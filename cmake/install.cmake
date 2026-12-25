include(CMakePackageConfigHelpers)

set(picpp_config_dir "${CMAKE_INSTALL_LIBDIR}/cmake/picpp")
set(picpp_licenses "${CMAKE_INSTALL_DATADIR}/licenses/picpp")
set(picpp_vendor "${CMAKE_INSTALL_INCLUDEDIR}/picpp/vendor")

# JSON is part of the public ABI. Keep its pinned headers in a package-specific
# directory rather than replacing an existing system nlohmann installation.
target_include_directories(pi_ai INTERFACE "$<INSTALL_INTERFACE:${picpp_vendor}>")
install(DIRECTORY include/pi DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(FILES src/coding-agent/models.LICENSE DESTINATION "${picpp_licenses}" RENAME pi-models.txt)
install(DIRECTORY "${json_SOURCE_DIR}/include/nlohmann" DESTINATION "${picpp_vendor}")
install(FILES "${json_SOURCE_DIR}/LICENSE.MIT" DESTINATION "${picpp_licenses}" RENAME json.txt)

install(TARGETS pi_ai pi_agent pi_coding_agent EXPORT picppTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(TARGETS picpp RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")

# Export the actual static link graph, including platform TLS/system libraries.
# CPR stays behind LINK_ONLY, with no public dependency on its headers.
set_target_properties(cpr PROPERTIES EXPORT_NAME _cpr)
set(picpp_transport cpr)
if(NOT CPR_USE_SYSTEM_CURL)
    FetchContent_GetProperties(curl)
    set_target_properties(libcurl_static PROPERTIES EXPORT_NAME _curl)
    list(APPEND picpp_transport libcurl_static)
    install(FILES "${curl_SOURCE_DIR}/COPYING" DESTINATION "${picpp_licenses}" RENAME curl.txt)
endif()
install(TARGETS ${picpp_transport} EXPORT picppTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}/picpp/private")
install(FILES "${cpr_SOURCE_DIR}/LICENSE" DESTINATION "${picpp_licenses}" RENAME cpr.txt)

configure_package_config_file(cmake/picppConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/picppConfig.cmake" INSTALL_DESTINATION "${picpp_config_dir}")
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/picppConfigVersion.cmake"
    COMPATIBILITY SameMinorVersion)
install(EXPORT picppTargets NAMESPACE pi:: DESTINATION "${picpp_config_dir}")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/picppConfig.cmake"
              "${CMAKE_CURRENT_BINARY_DIR}/picppConfigVersion.cmake"
        DESTINATION "${picpp_config_dir}")
