cmake_minimum_required(VERSION 3.24...3.31)

project(streamroster VERSION 0.1.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)

option(BUILD_TESTS "Build unit tests for catalog loading, validation, and sync" ON)
set(STREAMROSTER_CATALOG_URL
  "https://raw.githubusercontent.com/streamroster/streamroster/main/data/catalog.json"
  CACHE STRING "Prebaked HTTPS URL for official catalog.json updates"
)

if(APPLE)
  enable_language(OBJCXX)
  set(CMAKE_OBJCXX_STANDARD 20)
  set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
  set(CMAKE_OBJCXX_EXTENSIONS OFF)
endif()

if(WIN32 OR APPLE)
  find_package(Qt6 REQUIRED COMPONENTS Core Widgets)
else()
  find_package(Qt6 REQUIRED COMPONENTS Core Network Widgets)
endif()
find_package(libobs REQUIRED)
find_package(obs-frontend-api REQUIRED)

set(STREAMROSTER_CORE_SOURCES
  src/config.hpp
  src/config.cpp
  src/catalog.hpp
  src/catalog.cpp
  src/http_fetch.hpp
  src/catalog_updater.hpp
  src/catalog_updater.cpp
)

if(WIN32)
  list(APPEND STREAMROSTER_CORE_SOURCES src/http_fetch_win.cpp)
elseif(APPLE)
  list(APPEND STREAMROSTER_CORE_SOURCES src/http_fetch_apple.mm)
  set_source_files_properties(src/http_fetch_apple.mm PROPERTIES
    COMPILE_OPTIONS "-fobjc-arc"
  )
else()
  list(APPEND STREAMROSTER_CORE_SOURCES src/http_fetch_qt.cpp)
endif()

add_library(streamroster-core STATIC ${STREAMROSTER_CORE_SOURCES})
set_target_properties(streamroster-core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(streamroster-core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(streamroster-core PUBLIC
  STREAMROSTER_VERSION="${PROJECT_VERSION}"
  STREAMROSTER_CATALOG_URL="${STREAMROSTER_CATALOG_URL}"
)
target_link_libraries(streamroster-core PUBLIC Qt6::Core)
if(WIN32)
  target_link_libraries(streamroster-core PRIVATE winhttp)
elseif(APPLE)
  target_link_libraries(streamroster-core PRIVATE "-framework Foundation")
else()
  target_link_libraries(streamroster-core PUBLIC Qt6::Network)
endif()

add_library(${PROJECT_NAME} MODULE
  src/plugin_main.cpp
  src/catalog_dialog.hpp
  src/catalog_dialog.cpp
  src/second_audio.hpp
  src/second_audio.cpp
)

target_link_libraries(${PROJECT_NAME} PRIVATE
  streamroster-core
  OBS::libobs
  OBS::obs-frontend-api
  Qt6::Widgets
)

if(MSVC)
  target_compile_options(streamroster-core PRIVATE /W4 /permissive-)
  target_compile_options(${PROJECT_NAME} PRIVATE /W4 /permissive-)
else()
  target_compile_options(streamroster-core PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic>
    $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CXX_COMPILER_ID:Clang,AppleClang>>:-Wno-quoted-include-in-framework-header>
    $<$<COMPILE_LANGUAGE:OBJCXX>:-Wall;-Wextra;-Wno-quoted-include-in-framework-header>
  )
  target_compile_options(${PROJECT_NAME} PRIVATE -Wall -Wextra -Wpedantic
    $<$<CXX_COMPILER_ID:Clang,AppleClang>:-Wno-quoted-include-in-framework-header>
  )
endif()

if(APPLE)
  set_target_properties(${PROJECT_NAME} PROPERTIES
    BUNDLE TRUE
    BUNDLE_EXTENSION "plugin"
    PREFIX ""
    MACOSX_BUNDLE_BUNDLE_NAME "StreamRoster"
    MACOSX_BUNDLE_GUI_IDENTIFIER "org.streamroster.plugin"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
  )
  install(TARGETS ${PROJECT_NAME}
    LIBRARY DESTINATION "."
  )
  install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/data/"
    DESTINATION "${PROJECT_NAME}.plugin/Contents/Resources"
  )
elseif(WIN32)
  # Windows OBS 33+ layout: C:\ProgramData\obs-studio\plugins\streamroster\
  set_target_properties(${PROJECT_NAME} PROPERTIES PREFIX "")
  install(TARGETS ${PROJECT_NAME}
    RUNTIME DESTINATION "${PROJECT_NAME}"
    LIBRARY DESTINATION "${PROJECT_NAME}"
  )
  install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/data/"
    DESTINATION "${PROJECT_NAME}/data"
  )
else()
  # Linux OBS 33+ layout: ~/.local/share/obs-studio/plugins/streamroster/
  set_target_properties(${PROJECT_NAME} PROPERTIES PREFIX "")
  install(TARGETS ${PROJECT_NAME}
    LIBRARY DESTINATION "${PROJECT_NAME}"
    PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE
  )
  install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/data/"
    DESTINATION "${PROJECT_NAME}/data"
  )
endif()

if(BUILD_TESTS)
  enable_testing()
  add_executable(streamroster-tests tests/catalog_sync_test.cpp)
  target_link_libraries(streamroster-tests PRIVATE streamroster-core Qt6::Core)
  target_compile_definitions(streamroster-tests PRIVATE
    STREAMROSTER_BUNDLED_CATALOG="${CMAKE_CURRENT_SOURCE_DIR}/data/catalog.json"
  )
  if(MSVC)
    target_compile_options(streamroster-tests PRIVATE /W4 /permissive-)
  else()
    target_compile_options(streamroster-tests PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME catalog_sync_tests COMMAND streamroster-tests)
endif()
