cmake_minimum_required(VERSION 3.24)
project(s3cmd VERSION 1.3.0 LANGUAGES C CXX)

# The next release version. Clear the suffix on release branches.
set(S3CMD_VERSION_SUFFIX "-dev")
set(S3CMD_VERSION "${CMAKE_PROJECT_VERSION}${S3CMD_VERSION_SUFFIX}")

if(WIN32)
    enable_language(RC)
endif()

set(CMAKE_MODULE_PATH "${s3cmd_SOURCE_DIR}/cmake;${CMAKE_MODULE_PATH}")
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

if(S3CMD_USING_CONAN)
    # Sadly, conan package uses different naming scheme
    # Also, Conan aws-sdk-cpp package have inter-components dependencies so we
    # don't really need to find the core component that s3 and oids depend on
    find_package(AWSSDK CONFIG REQUIRED
        COMPONENTS
            aws-sdk-cpp-s3
            aws-sdk-cpp-sso-oidc
            aws-sdk-cpp-sts
    )
else()
    find_package(AWSSDK CONFIG REQUIRED
        COMPONENTS
            core
            s3
            sso-oidc
            sts
    )
endif()

find_package(tomlplusplus CONFIG REQUIRED)
find_package(httplib CONFIG REQUIRED)
find_package(fmt CONFIG REQUIRED)

add_library(s3cmd-core STATIC
    src/fsplugin.h
    src/prereq.hpp
    src/platform.hpp
    src/properties.hpp             src/properties.cpp
    src/aws_session.hpp            src/aws_session.cpp
    src/bucket_creation.hpp        src/bucket_creation.cpp
    src/config.hpp                 src/config.cpp
    src/core.hpp                   src/core.cpp
    src/creds.hpp                  src/creds.cpp
    src/listing.hpp                src/listing.cpp
    src/log.cpp                    src/log.hpp
    src/resume.cpp                 src/resume.hpp
    src/s3.cpp                     src/s3.hpp
    src/sso.cpp                    src/sso.hpp
    src/toml.cpp                   src/toml.hpp
    src/transfer.cpp
    src/utils.hpp                  src/utils.cpp
)
target_compile_features(s3cmd-core PUBLIC cxx_std_20)
target_include_directories(s3cmd-core PUBLIC "${s3cmd_SOURCE_DIR}/src")
target_link_libraries(s3cmd-core
    PRIVATE
        httplib::httplib
        tomlplusplus::tomlplusplus
    PUBLIC
        fmt::fmt
)

if(TARGET AWS::aws-sdk-cpp-s3)
    target_link_libraries(s3cmd-core PUBLIC
        AWS::aws-sdk-cpp-s3
        AWS::aws-sdk-cpp-sso-oidc
        AWS::aws-sdk-cpp-sts
    )
else()
    target_link_libraries(s3cmd-core PUBLIC
        aws-cpp-sdk-core
        aws-cpp-sdk-s3
        aws-cpp-sdk-sso-oidc
        aws-cpp-sdk-sts
    )
endif()

if(WIN32)
    target_sources(s3cmd-core PRIVATE
        src/win32/bucket_creation_dialog.hpp
        src/win32/bucket_creation_dialog.cpp
        src/win32/properties_dialog.hpp
        src/win32/properties_dialog.cpp
    )
    target_compile_definitions(s3cmd-core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(s3cmd-core PUBLIC shell32 comctl32)
else()
    include(EmbedDialog)
    s3cmd_embed_dialog(bucket_creation "${CMAKE_CURRENT_BINARY_DIR}/generated/bucket_creation_lfm.hpp")
    s3cmd_embed_dialog(properties "${CMAKE_CURRENT_BINARY_DIR}/generated/properties_lfm.hpp")
    target_sources(s3cmd-core PRIVATE
        src/doublecmd/extension.hpp
        src/doublecmd/extension.cpp
        src/doublecmd/bucket_creation_dialog.hpp
        src/doublecmd/bucket_creation_dialog.cpp
        src/doublecmd/bucket_creation.lfm
        src/doublecmd/properties_dialog.hpp
        src/doublecmd/properties_dialog.cpp
        src/doublecmd/properties.lfm
    )
    target_include_directories(s3cmd-core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
endif()

add_library(s3cmd MODULE
    src/main.cpp
    src/icons.cpp src/icons.hpp
)
if(WIN32)
    target_sources(s3cmd PRIVATE
        src/win32/s3cmd.rc
        src/win32/bucket_creation_dialog.rc
        src/win32/properties_dialog.rc
    )
else()
    include(EmbedIcons)
    s3cmd_embed_icons("${CMAKE_CURRENT_BINARY_DIR}/generated/icons_data.hpp")
    target_include_directories(s3cmd PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
endif()

target_compile_features(s3cmd PRIVATE cxx_std_20)
target_compile_definitions(s3cmd PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(s3cmd PRIVATE s3cmd-core)
math(EXPR S3CMD_BITS "${CMAKE_SIZEOF_VOID_P} * 8")
if(NOT WIN32)
    set(S3CMD_PLUGIN_SUFFIX ".wfx")
elseif(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(S3CMD_PLUGIN_SUFFIX ".wfx64")
else()
    set(S3CMD_PLUGIN_SUFFIX ".wfx")
endif()
set_target_properties(s3cmd PROPERTIES
    PREFIX ""
    SUFFIX "${S3CMD_PLUGIN_SUFFIX}"
)
if(WIN32)
    target_sources(s3cmd PRIVATE src/win32/s3cmd.def)

    include(VersionInfo)
    # Kinda useless since these embedded information are not displayed for files
    # with extensions other than .dll - but let's still embed them
    generate_version_info(s3cmd
        PRODUCT_NAME "s3cmd"
        COMPANY_NAME "k0zmo"
        FILE_DESCRIPTION "S3 file-system plugin for Total Commander"
        VERSION "${CMAKE_PROJECT_VERSION}"
        VERSION_SUFFIX "${S3CMD_VERSION_SUFFIX}"
    )
endif()

include(CTest)
if(BUILD_TESTING)
    find_package(Catch2 CONFIG REQUIRED)

    add_executable(s3cmd-test
        tests/bucket_creation_test.cpp
        tests/core_test.cpp
        tests/test_helpers.hpp
        tests/aws_test.cpp
    )

    if(WIN32)
        target_sources(s3cmd-test PRIVATE
            tests/win32_test.cpp
            src/win32/bucket_creation_dialog.rc
            src/win32/properties_dialog.rc
        )
    else()
        target_sources(s3cmd-test PRIVATE tests/doublecmd_test.cpp)
    endif()

    target_link_libraries(s3cmd-test PRIVATE
        s3cmd-core
        Catch2::Catch2WithMain
        httplib::httplib
    )

    add_test(NAME s3cmd-unit COMMAND s3cmd-test "[unit]")
    set_tests_properties(s3cmd-unit PROPERTIES LABELS unit)

    add_test(NAME s3cmd-aws COMMAND s3cmd-test "[integration]")
    set_tests_properties(s3cmd-aws PROPERTIES
        LABELS integration
        SKIP_RETURN_CODE 4
    )
endif()

if(WIN32)
    configure_file(pluginst.inf.in pluginst.inf @ONLY)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/pluginst.inf" DESTINATION .)
endif()

install(TARGETS s3cmd
    LIBRARY DESTINATION .
    RUNTIME DESTINATION .
)
install(FILES README.md DESTINATION .)
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/icons/README.md"
    RENAME ICONS-LICENSES.md
    DESTINATION .
)

set(CPACK_GENERATOR ZIP)
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY OFF)
set(CPACK_PACKAGE_VERSION "${S3CMD_VERSION}")
if(WIN32)
    set(CPACK_SYSTEM_NAME "win${S3CMD_BITS}")
else()
    set(CPACK_SYSTEM_NAME "linux${S3CMD_BITS}")
endif()
set(CPACK_PROJECT_CONFIG_FILE "${s3cmd_SOURCE_DIR}/cmake/PackageVersion.cmake")
include(CPack)
