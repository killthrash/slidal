set_target_properties(slidal PROPERTIES INSTALL_RPATH "$ORIGIN/../lib/slidal")
install(TARGETS slidal RUNTIME DESTINATION bin COMPONENT SlidalRuntime)
install(FILES "$<TARGET_FILE:slint_cpp-shared>" DESTINATION lib/slidal COMPONENT SlidalRuntime)
install(FILES "${CMAKE_CURRENT_LIST_DIR}/io.github.szaaamerik.slidal.desktop"
        DESTINATION share/applications COMPONENT SlidalRuntime)
install(FILES "${CMAKE_CURRENT_LIST_DIR}/io.github.szaaamerik.slidal.metainfo.xml"
        DESTINATION share/metainfo COMPONENT SlidalRuntime)
install(FILES "${CMAKE_CURRENT_LIST_DIR}/io.github.szaaamerik.slidal.png"
        DESTINATION share/icons/hicolor/256x256/apps
        COMPONENT SlidalRuntime)
install(FILES "${PROJECT_SOURCE_DIR}/LICENSES/GPL-3.0-or-later.txt" DESTINATION share/doc/slidal RENAME copyright
        COMPONENT SlidalRuntime)
install(FILES "${PROJECT_SOURCE_DIR}/LICENSES/Apache-2.0.txt"
        DESTINATION share/doc/slidal COMPONENT SlidalRuntime)

set(CPACK_GENERATOR DEB)
set(CPACK_PACKAGE_NAME slidal)
set(CPACK_PACKAGE_VERSION 0.0.0)
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Native desktop client for TIDAL")
set(CPACK_PACKAGE_CONTACT "Slidal maintainers")
set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://github.com/szaaamerik/slidal")
set(CPACK_PACKAGING_INSTALL_PREFIX /usr)
set(CPACK_INSTALL_CMAKE_PROJECTS "${CMAKE_BINARY_DIR};slidal;SlidalRuntime;/")
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_DEBIAN_PACKAGE_SECTION sound)
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
set(CPACK_DEBIAN_PACKAGE_DEPENDS "ca-certificates, gstreamer1.0-plugins-bad")
set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "gnome-keyring")
if (SLIDAL_GSTREAMER_FOUND)
    string(APPEND CPACK_DEBIAN_PACKAGE_DEPENDS ", gstreamer1.0-plugins-base, gstreamer1.0-plugins-good, gstreamer1.0-libav")
endif()
include(CPack)
