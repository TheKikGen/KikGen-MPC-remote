# The viewer application: framework-free UI (own software canvas, own text
# rendering from an embedded TrueType font, X11/Win32 window, ALSA/WASAPI audio).
add_executable(kikgen-mpc-remote
  main.cpp
  viewer_app.cpp
  canvas.cpp
  ui_font_data.c
)
target_link_libraries(kikgen-mpc-remote PRIVATE mpc_core)
target_include_directories(kikgen-mpc-remote PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
target_compile_definitions(kikgen-mpc-remote PRIVATE MPC_APP_VERSION="${PROJECT_VERSION}")

if(WIN32)
  set_target_properties(kikgen-mpc-remote PROPERTIES WIN32_EXECUTABLE TRUE)
endif()

if(APPLE)
  # A real .app bundle: the window server and the menu bar expect one.
  set_target_properties(kikgen-mpc-remote PROPERTIES
    MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_BUNDLE_NAME "kikgen-mpc-remote"
    MACOSX_BUNDLE_GUI_IDENTIFIER "labs.kikgen.mpc-remote"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    MACOSX_BUNDLE_COPYRIGHT "The KikGen Labs")
endif()

install(TARGETS kikgen-mpc-remote RUNTIME DESTINATION bin)
