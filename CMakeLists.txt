cmake_minimum_required(VERSION 3.24)

# Dependencies pulled via FetchContent (doctest/glfw) still declare
# compatibility with CMake < 3.5, which CMake 4 rejects. Allow them.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5 CACHE STRING "" FORCE)

project(mxr VERSION 0.1.2 LANGUAGES C CXX)

# The VST3 hosting shim (module_mac.mm) is Objective-C++; enable the language
# up front so its compile rules are available when we add that source.
if(APPLE)
  enable_language(OBJC OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

option(MXR_BUILD_UI "Build the RmlUi/GLFW application" ON)
option(MXR_BUILD_TESTS "Build the test suite" ON)
option(MXR_BUILD_PLUGINS "Build plugin hosting (VST3)" ON)

include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

find_package(Threads REQUIRED)

add_library(mxr_core
  src/core/ParameterStore.cpp
  src/core/UndoStack.cpp
  src/core/Project.cpp
  src/engine/AudioAsset.cpp
  src/engine/AudioInput.cpp
  src/engine/Engine.cpp
  src/engine/ExportAudio.cpp
  src/engine/ProjectIO.cpp
)
target_include_directories(mxr_core PUBLIC src third_party)
target_link_libraries(mxr_core PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
if(UNIX)
  target_link_libraries(mxr_core PUBLIC m)
endif()

if(APPLE)
  target_sources(mxr_core PRIVATE src/engine/MidiInputMac.cpp)
  target_link_libraries(mxr_core PUBLIC "-framework CoreMIDI" "-framework CoreFoundation")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_sources(mxr_core PRIVATE src/engine/MidiInputLinux.cpp)
else()
  target_sources(mxr_core PRIVATE src/engine/MidiInputStub.cpp)
endif()

if(MXR_BUILD_TESTS)
  enable_testing()

  FetchContent_Declare(
    doctest
    URL https://github.com/doctest/doctest/archive/refs/tags/v2.4.11.tar.gz
  )
  FetchContent_MakeAvailable(doctest)

  add_subdirectory(tests)
endif()

if(MXR_BUILD_PLUGINS)
  # The VST3 SDK refuses to configure without a full Xcode install: it runs
  # `xcodebuild -version` and aborts if the result is below Xcode 9. A Ninja
  # build only needs the command-line tools, so when `xcodebuild` is
  # unavailable we satisfy the check by setting the env var it looks for
  # (which skips its detection) and the CMake variable it actually reads.
  if(APPLE)
    execute_process(COMMAND xcodebuild -version RESULT_VARIABLE _mxr_xcode
                    OUTPUT_QUIET ERROR_QUIET)
    if(NOT _mxr_xcode EQUAL 0)
      set(ENV{XCODE_VERSION} "16.0")
      set(XCODE_VERSION "16.0")
    endif()
  endif()

  set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(SMTG_ENABLE_VSTGUI_SUPPORT OFF CACHE BOOL "" FORCE)
  set(SMTG_ADD_VST3_UTILITIES OFF CACHE BOOL "" FORCE)
  set(SMTG_ENABLE_WAYLAND_SUPPORT OFF CACHE BOOL "" FORCE)

  FetchContent_Declare(
    vst3sdk
    GIT_REPOSITORY https://github.com/steinbergmedia/vst3sdk.git
    GIT_TAG v3.8.1_build_84
    GIT_SUBMODULES "base;cmake;pluginterfaces;public.sdk"
    GIT_SUBMODULES_RECURSE FALSE
    GIT_SHALLOW TRUE
  )
  FetchContent_MakeAvailable(vst3sdk)

  # Only the SDK libraries we link should build as part of `all`; not its
  # hosting/utility example binaries.
  foreach(_sdk_example sdk validator moduleinfotool editorhost audiohost inspectorapp)
    if(TARGET ${_sdk_example})
      set_target_properties(${_sdk_example} PROPERTIES EXCLUDE_FROM_ALL TRUE)
    endif()
  endforeach()

  if(WIN32)
    set(_vst3_module_src ${vst3sdk_SOURCE_DIR}/public.sdk/source/vst/hosting/module_win32.cpp)
  elseif(APPLE)
    set(_vst3_module_src ${vst3sdk_SOURCE_DIR}/public.sdk/source/vst/hosting/module_mac.mm)
    # module_mac.mm requires automatic reference counting.
    set_source_files_properties(${_vst3_module_src} PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  else()
    set(_vst3_module_src ${vst3sdk_SOURCE_DIR}/public.sdk/source/vst/hosting/module_linux.cpp)
  endif()

  # Plugin editor hosting is implemented for macOS (Cocoa) and Linux (X11);
  # other platforms fall back to a no-op stub.
  if(APPLE)
    set(_vst3_editor_src src/plugins/vst3/Vst3EditorMac.mm)
  elseif(UNIX)
    set(_vst3_editor_src src/plugins/vst3/Vst3EditorLinux.cpp)
  else()
    set(_vst3_editor_src src/plugins/vst3/Vst3EditorStub.cpp)
  endif()

  add_library(mxr_vst3 STATIC
    src/plugins/vst3/Vst3PluginHost.cpp
    src/plugins/vst3/Vst3PluginInstance.cpp
    ${_vst3_editor_src}
    ${_vst3_module_src}
  )
  target_link_libraries(mxr_vst3 PUBLIC mxr_core PRIVATE sdk_hosting)
  if(APPLE)
    target_link_libraries(mxr_vst3 PUBLIC "-framework Cocoa" "-framework CoreFoundation")
  elseif(UNIX)
    find_package(X11 REQUIRED)
    target_link_libraries(mxr_vst3 PRIVATE X11::X11)
  endif()

  # CLAP hosting. The API is a header-only C ABI, so there is nothing to build
  # beyond our own backend.
  FetchContent_Declare(
    clap
    GIT_REPOSITORY https://github.com/free-audio/clap.git
    GIT_TAG 1.2.10
    GIT_SHALLOW TRUE
  )
  FetchContent_MakeAvailable(clap)

  if(APPLE)
    set(_clap_editor_src src/plugins/clap/ClapEditorStub.cpp)
  elseif(UNIX)
    set(_clap_editor_src src/plugins/clap/ClapEditorLinux.cpp)
  else()
    set(_clap_editor_src src/plugins/clap/ClapEditorStub.cpp)
  endif()

  add_library(mxr_clap STATIC
    src/plugins/clap/ClapModule.cpp
    src/plugins/clap/ClapPluginHost.cpp
    src/plugins/clap/ClapPluginInstance.cpp
    ${_clap_editor_src}
  )
  target_link_libraries(mxr_clap PUBLIC mxr_core PRIVATE clap ${CMAKE_DL_LIBS})
  if(UNIX AND NOT APPLE)
    find_package(X11 REQUIRED)
    target_link_libraries(mxr_clap PRIVATE X11::X11)
  endif()
endif()

if(MXR_BUILD_UI)
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

  set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_WAYLAND OFF CACHE BOOL "" FORCE)
  set(GLFW_BUILD_X11 ON CACHE BOOL "" FORCE)

  FetchContent_Declare(
    glfw
    URL https://github.com/glfw/glfw/archive/refs/tags/3.4.tar.gz
  )
  FetchContent_MakeAvailable(glfw)

  find_package(Freetype QUIET)
  if(NOT TARGET Freetype::Freetype)
    set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
    set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
    FetchContent_Declare(
      freetype
      URL https://github.com/freetype/freetype/archive/refs/tags/VER-2-13-3.tar.gz
    )
    FetchContent_MakeAvailable(freetype)
  else()
    # A system FreeType installed as a static archive still needs its codec
    # dependencies linked, but FindFreetype does not surface them. Without
    # this, linking fails with unresolved png_*/inflate* symbols.
    find_package(ZLIB QUIET)
    find_package(PNG QUIET)
    find_package(BZip2 QUIET)
    set(_ft_codecs "")
    if(TARGET ZLIB::ZLIB)
      list(APPEND _ft_codecs ZLIB::ZLIB)
    endif()
    if(TARGET PNG::PNG)
      list(APPEND _ft_codecs PNG::PNG)
    endif()
    if(TARGET BZip2::BZip2)
      list(APPEND _ft_codecs BZip2::BZip2)
    endif()
    if(_ft_codecs)
      set_property(TARGET Freetype::Freetype APPEND PROPERTY
                   INTERFACE_LINK_LIBRARIES ${_ft_codecs})
    endif()
  endif()

  if(TARGET freetype-interface AND NOT TARGET Freetype::Freetype)
    add_library(Freetype::Freetype ALIAS freetype-interface)
  endif()

  set(RMLUI_SAMPLES OFF CACHE BOOL "" FORCE)
  set(RMLUI_FONT_ENGINE "freetype" CACHE STRING "" FORCE)
  set(RMLUI_PRECOMPILED_HEADERS OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(
    RmlUi
    URL https://github.com/mikke89/RmlUi/archive/refs/tags/6.3.tar.gz
  )
  FetchContent_MakeAvailable(RmlUi)

  add_executable(mxr
    src/main.cpp
    src/ui/App.cpp
    src/ui/AssetPaths.cpp
    ${rmlui_SOURCE_DIR}/Backends/RmlUi_Platform_GLFW.cpp
    ${rmlui_SOURCE_DIR}/Backends/RmlUi_Renderer_GL3.cpp
    ${rmlui_SOURCE_DIR}/Backends/RmlUi_Backend_GLFW_GL3.cpp
  )
  target_include_directories(mxr PRIVATE ${rmlui_SOURCE_DIR}/Backends)

  if(APPLE)
    target_sources(mxr PRIVATE src/ui/FileDialogMac.mm src/ui/PinchGestureMac.mm)
    set_source_files_properties(src/ui/PinchGestureMac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_libraries(mxr PRIVATE "-framework Cocoa")
  elseif(UNIX)
    target_sources(mxr PRIVATE src/ui/FileDialogLinux.cpp)
  else()
    target_sources(mxr PRIVATE src/ui/FileDialogStub.cpp)
  endif()
  target_compile_definitions(mxr PRIVATE
    MXR_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/ui/assets"
    MXR_FONT_DIR="${rmlui_SOURCE_DIR}/Samples/assets"
  )
  target_link_libraries(mxr PRIVATE mxr_core RmlUi::RmlUi glfw ${CMAKE_DL_LIBS})

  if(MXR_BUILD_PLUGINS)
    target_compile_definitions(mxr PRIVATE MXR_HAVE_VST3=1 MXR_HAVE_CLAP=1)
    target_link_libraries(mxr PRIVATE mxr_vst3 mxr_clap)
  endif()

  # --- Install rules and packaging -------------------------------------------
  include(GNUInstallDirs)

  set(_mxr_assets
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ui/assets/main.rml
    ${CMAKE_CURRENT_SOURCE_DIR}/src/ui/assets/main.rcss
    ${rmlui_SOURCE_DIR}/Samples/assets/LatoLatin-Regular.ttf
    ${rmlui_SOURCE_DIR}/Samples/assets/LatoLatin-Bold.ttf
  )

  if(APPLE)
    # A real .app bundle so the DMG drops a double-clickable application.
    set_target_properties(mxr PROPERTIES
      MACOSX_BUNDLE TRUE
      MACOSX_BUNDLE_BUNDLE_NAME "mxr"
      MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.wbf22.mxr"
      MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
      MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
      MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/packaging/Info.plist.in"
    )
    # Keep `build/mxr` as the dev entry point on every platform.
    add_custom_command(TARGET mxr POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E create_symlink
              "$<TARGET_FILE:mxr>" "${CMAKE_CURRENT_BINARY_DIR}/mxr")
    install(TARGETS mxr BUNDLE DESTINATION . RUNTIME DESTINATION .)
    set(_mxr_asset_dir "mxr.app/Contents/Resources")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/packaging/mxr.icns")
      install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/packaging/mxr.icns
              DESTINATION "mxr.app/Contents/Resources")
    endif()
  else()
    install(TARGETS mxr RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    set(_mxr_asset_dir "${CMAKE_INSTALL_DATADIR}/mxr")
  endif()

  install(FILES ${_mxr_assets} DESTINATION ${_mxr_asset_dir})
  install(FILES ${rmlui_SOURCE_DIR}/Samples/assets/LICENSE.txt
          DESTINATION ${_mxr_asset_dir} RENAME Lato-LICENSE.txt)

  if(UNIX AND NOT APPLE)
    install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/packaging/mxr.desktop
            DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
    install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/packaging/mxr.svg
            DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
  endif()

  set(CPACK_PACKAGE_NAME "mxr")
  set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Open source digital audio workstation")
  set(CPACK_PACKAGE_VENDOR "mxr")
  set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/wbf22/mxr")
  set(CPACK_PACKAGE_CONTACT "wbf22 <wbf22@users.noreply.github.com>")
  set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
  set(CPACK_PACKAGE_INSTALL_DIRECTORY "mxr")

  if(APPLE)
    set(CPACK_GENERATOR "DragNDrop")
    set(CPACK_DMG_VOLUME_NAME "mxr")
    set(CPACK_DMG_FORMAT "UDZO")
  elseif(UNIX)
    set(CPACK_GENERATOR "DEB")
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER "wbf22 <wbf22@users.noreply.github.com>")
    set(CPACK_DEBIAN_PACKAGE_SECTION "sound")
    set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://github.com/wbf22/mxr")
    set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
    # GLFW dlopens these at runtime, so dpkg-shlibdeps can't see them; shlibdeps
    # still contributes the directly-linked libraries (libc, libX11, ...).
    set(CPACK_DEBIAN_PACKAGE_DEPENDS
        "libx11-6, libxrandr2, libxi6, libxcursor1, libxinerama1, libxxf86vm1, libxrender1, libxext6, libx11-xcb1, libgl1")
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
  endif()

  include(CPack)
endif()
