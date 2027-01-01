cmake_minimum_required(VERSION 3.24)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" QATENTION_VERSION LIMIT_COUNT 1)
if(NOT QATENTION_VERSION MATCHES "^([0-9]+)[.]([0-9]+)[.]([0-9]+)(-[A-Za-z0-9][A-Za-z0-9.-]*)?$")
    message(FATAL_ERROR "Invalid VERSION")
endif()
set(QATENTION_NUMERIC_VERSION "${CMAKE_MATCH_1}.${CMAKE_MATCH_2}.${CMAKE_MATCH_3}")
project(qatention VERSION ${QATENTION_NUMERIC_VERSION} LANGUAGES CXX)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
option(QATENTION_NATIVE_TESTS_ONLY "Build native decoder tests without Qt (for MSan)" OFF)
include(cmake/Sanitizers.cmake)
include(CTest)
add_library(aspeed STATIC third_party/aspeed/decoder.cpp)
set_target_properties(aspeed PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(aspeed PUBLIC third_party)
if(BUILD_TESTING)
    add_executable(native_decoder_tests tests/native_decoder_tests.cpp)
    find_package(Threads REQUIRED)
    target_link_libraries(native_decoder_tests PRIVATE Threads::Threads)
    target_link_libraries(native_decoder_tests PRIVATE aspeed)
    add_test(NAME native_decoder COMMAND native_decoder_tests)
    set_tests_properties(native_decoder PROPERTIES TIMEOUT 60)
endif()
if(QATENTION_NATIVE_TESTS_ONLY)
    return()
endif()

option(QATENTION_MOBILE "Build the Qt Quick mobile interface (also available on desktop for testing)" OFF)
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
find_package(NSS REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(Qt6 6.8 REQUIRED COMPONENTS Concurrent WebSockets)
if(ANDROID OR QATENTION_MOBILE)
    find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Network Quick QuickControls2)
else()
    find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Network Widgets Test)
endif()
qt_standard_project_setup(REQUIRES 6.8)
include(GNUInstallDirs)

# The ASPEED codec is Qt-independent; the core adapts packets and QImage storage.
add_library(qatention_core STATIC
    src/core/decoder.cpp src/core/decoder.h
    src/core/protocol.cpp src/core/protocol.h
    src/core/session.cpp src/core/session.h
    src/core/supermicro.cpp src/core/openbmc.cpp
    src/core/megarac.cpp src/core/megarac.h
    src/core/profiles.cpp src/core/profiles.h
    src/core/certificatechain.cpp src/core/certificatechain.h
    src/core/nsshttp.cpp src/core/nsshttp.h src/core/nssheaders.h
    src/core/debuglog.cpp src/core/debuglog.h
    src/core/clientidentity.cpp src/core/clientidentity.h
    src/core/media.cpp src/core/media.h src/core/megaracmedia.cpp
    src/core/mediaprotocol.cpp src/core/mediaprotocol.h
    src/core/scsi.cpp src/core/scsi.h
    src/core/videotrace.cpp src/core/videotrace.h)
target_include_directories(qatention_core PUBLIC src)
target_compile_definitions(qatention_core PUBLIC QATENTION_VERSION="${QATENTION_VERSION}")
target_link_libraries(qatention_core PUBLIC Qt6::Core Qt6::Gui Qt6::Network
    PRIVATE aspeed Qt6::Concurrent Qt6::WebSockets NSS::NSS spdlog::spdlog)
if(WIN32)
    target_link_libraries(qatention_core PRIVATE crypt32)
endif()
qt_add_resources(qatention_core vendor_certificate PREFIX / FILES
    resources/client.pfx resources/client-cert.pem resources/client-key.pem
    resources/client-2016-cert.pem resources/client-2016-key.pem)

if(ANDROID OR QATENTION_MOBILE)
    qt_add_executable(qatention src/mobile/main.cpp src/mobile/mobile.cpp src/mobile/mobile.h)
    target_link_libraries(qatention PRIVATE qatention_core Qt6::Quick Qt6::QuickControls2)
    qt_add_resources(qatention mobile_licenses PREFIX /licenses FILES LICENSE THIRD_PARTY.md)
    qt_add_qml_module(qatention URI QatentionMobile VERSION 1.0 QML_FILES src/mobile/Main.qml src/mobile/AnsiKeys.js)
    if(ANDROID)
        if(NOT EXISTS "${ANDROID_OPENSSL_DIR}/libssl_3.so")
            message(FATAL_ERROR "Set ANDROID_OPENSSL_DIR to the ARM64 OpenSSL library directory")
        endif()
        file(GLOB android_license_files "${ANDROID_OPENSSL_DIR}/*.txt")
        qt_add_resources(qatention android_licenses PREFIX /licenses BASE "${ANDROID_OPENSSL_DIR}" FILES ${android_license_files})
        target_link_options(qatention PRIVATE "-Wl,-z,max-page-size=16384")
        set(QATENTION_ANDROID_VERSION_CODE 2 CACHE STRING "Android update version")
        set_target_properties(qatention PROPERTIES
            QT_ANDROID_PACKAGE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/android"
            QT_ANDROID_PACKAGE_NAME org.libc6.qatention
            QT_ANDROID_APP_NAME QATENtion
            QT_ANDROID_MIN_SDK_VERSION 28
            QT_ANDROID_TARGET_SDK_VERSION 35
            QT_ANDROID_VERSION_CODE ${QATENTION_ANDROID_VERSION_CODE}
            QT_ANDROID_VERSION_NAME "${QATENTION_VERSION}"
            QT_ANDROID_EXTRA_LIBS "${ANDROID_OPENSSL_DIR}/libcrypto_3.so;${ANDROID_OPENSSL_DIR}/libssl_3.so")
    endif()
    include(cmake/DeployDependencies.cmake)
    if(NOT ANDROID)
        find_package(Qt6 6.8 REQUIRED COMPONENTS Test)
        enable_testing()
        qt_add_executable(mobile_tests tests/mobile_tests.cpp src/mobile/mobile.cpp src/mobile/mobile.h)
        target_link_libraries(mobile_tests PRIVATE qatention_core Qt6::Quick Qt6::QuickControls2 Qt6::Test)
        qt_add_qml_module(mobile_tests URI MobileTest QML_FILES src/mobile/Main.qml src/mobile/AnsiKeys.js)
        add_test(NAME mobile_view COMMAND mobile_tests)
        set_tests_properties(mobile_view PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software;QT_SCALE_FACTOR=1.5")
    endif()
    return()
endif()

target_sources(qatention_core PRIVATE src/core/ocr.cpp src/core/ocr.h src/core/keyboard.cpp src/core/keyboard.h)
set(QATENTION_OCR_BUNDLE "" CACHE PATH "Native Tesseract bundle produced by scripts/build_ocr.sh")
if(QATENTION_OCR_BUNDLE)
    set(ocr_engine "tesseract${CMAKE_EXECUTABLE_SUFFIX}")
    configure_file("${QATENTION_OCR_BUNDLE}/${ocr_engine}" "${CMAKE_BINARY_DIR}/${ocr_engine}" COPYONLY)
    foreach(lang eng deu fra ita nld pol rus spa ukr)
        configure_file("${QATENTION_OCR_BUNDLE}/tessdata/${lang}.traineddata"
            "${CMAKE_BINARY_DIR}/tessdata/${lang}.traineddata" COPYONLY)
    endforeach()
    if(APPLE)
        set(ocr_bin qatention.app/Contents/MacOS)
        set(ocr_data qatention.app/Contents/Resources/tessdata)
    else()
        set(ocr_bin "${CMAKE_INSTALL_BINDIR}")
        set(ocr_data "${CMAKE_INSTALL_BINDIR}/tessdata")
    endif()
    install(PROGRAMS "${QATENTION_OCR_BUNDLE}/${ocr_engine}" DESTINATION "${ocr_bin}")
    install(DIRECTORY "${QATENTION_OCR_BUNDLE}/tessdata/" DESTINATION "${ocr_data}" FILES_MATCHING PATTERN "*.traineddata")
    install(DIRECTORY "${QATENTION_OCR_BUNDLE}/licenses/" DESTINATION licenses)
endif()
qt_add_executable(qatention-cli src/capture.cpp src/captureagent.cpp src/captureagent.h)
target_link_libraries(qatention-cli PRIVATE qatention_core Qt6::Concurrent)
install(TARGETS qatention-cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

set(desktop_sources
    src/ui/console.cpp src/ui/console.h
    src/ui/launchoptions.cpp src/ui/launchoptions.h
    src/ui/mainwindow.cpp src/ui/mainwindow.h
    src/ui/textoverlay.cpp src/ui/textoverlay.h
    src/ui/clientselector.cpp src/ui/clientselector.h)
qt_add_executable(qatention src/main.cpp ${desktop_sources})
target_link_libraries(qatention PRIVATE qatention_core Qt6::Widgets)
set_target_properties(qatention PROPERTIES
    WIN32_EXECUTABLE TRUE MACOSX_BUNDLE TRUE
    MACOSX_BUNDLE_GUI_IDENTIFIER org.libc6.qatention
    MACOSX_BUNDLE_BUNDLE_NAME QATENtion
    MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
    MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION})
if(APPLE)
    set_target_properties(qatention qatention-cli PROPERTIES INSTALL_RPATH "@executable_path/../Frameworks")
elseif(UNIX)
    set_target_properties(qatention qatention-cli PROPERTIES INSTALL_RPATH "$ORIGIN/../lib")
endif()
include(cmake/DeployDependencies.cmake)
install(TARGETS qatention BUNDLE DESTINATION . RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
# Retain the headless platform so installed packages can run the same UI/TLS smoke test.
if(APPLE)
    set(headless_plugin_dir qatention.app/Contents/PlugIns/platforms)
elseif(WIN32)
    set(headless_plugin_dir ${CMAKE_INSTALL_BINDIR}/platforms)
else()
    set(headless_plugin_dir plugins/platforms)
endif()
install(FILES $<TARGET_FILE:Qt6::QOffscreenIntegrationPlugin> DESTINATION ${headless_plugin_dir})
if(NOT CMAKE_CROSSCOMPILING)
    qt_generate_deploy_app_script(TARGET qatention OUTPUT_SCRIPT deploy_script)
    install(SCRIPT ${deploy_script})
endif()
install(FILES LICENSE README.md THIRD_PARTY.md DESTINATION ${CMAKE_INSTALL_DATADIR}/qatention)
install(FILES cmake/patches/qtwebsockets/qt-6.8.3-security.patch
    DESTINATION ${CMAKE_INSTALL_DATADIR}/qatention/source)
install(DIRECTORY third_party/aspeed DESTINATION ${CMAKE_INSTALL_DATADIR}/qatention/source)

include(CTest)
if(BUILD_TESTING)
    qt_add_executable(certificatechain_tests tests/certificatechain_tests.cpp
        src/core/certificatechain.cpp src/core/nsshttp.cpp)
    target_include_directories(certificatechain_tests PRIVATE src)
    target_link_libraries(certificatechain_tests PRIVATE Qt6::Network Qt6::Test Qt6::Concurrent NSS::NSS)
    qt_add_resources(certificatechain_tests test_certificates PREFIX /tls FILES
        tests/certificates/root.pem tests/certificates/issuer.pem tests/certificates/leaf.pem tests/certificates/leaf.key
        tests/certificates/purpose-root.pem tests/certificates/purpose-server.pem
        tests/certificates/purpose-client.pem tests/certificates/purpose-bad-usage.pem)
    add_test(NAME certificatechain COMMAND certificatechain_tests)
    set_tests_properties(certificatechain PROPERTIES TIMEOUT 30 RESOURCE_LOCK aia_test_port)
    qt_add_executable(input_tests tests/input_tests.cpp src/ui/console.cpp src/ui/console.h)
    target_link_libraries(input_tests PRIVATE qatention_core Qt6::Widgets Qt6::Test)
    add_test(NAME input COMMAND input_tests)
    set_tests_properties(input PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
    qt_add_executable(ui_tests tests/ui_tests.cpp ${desktop_sources})
    target_link_libraries(ui_tests PRIVATE qatention_core Qt6::Widgets Qt6::Test)
    add_test(NAME ui COMMAND ui_tests)
    set_tests_properties(ui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 20)
    qt_add_executable(core_tests tests/core_tests.cpp)
    add_dependencies(core_tests qatention-cli)
    target_link_libraries(core_tests PRIVATE qatention_core Qt6::Test Qt6::WebSockets)
    qt_add_resources(core_tests core_test_certificates PREFIX /tls FILES
        tests/certificates/root.pem tests/certificates/issuer.pem tests/certificates/leaf.pem tests/certificates/leaf.key)
    add_test(NAME core COMMAND core_tests)
    add_test(NAME decoder_concurrency COMMAND core_tests parallelDecoderContexts)
    set_tests_properties(decoder_concurrency PROPERTIES TIMEOUT 30)
    set_tests_properties(core PROPERTIES RESOURCE_LOCK aia_test_port ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 90)
    if(NOT CMAKE_CROSSCOMPILING)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        # Only the loopback fixture runs by default. Live BMCs require explicit credentials.
        qt_add_executable(qatention-hardware-check tests/hardware_check.cpp
            ${desktop_sources})
        target_link_libraries(qatention-hardware-check PRIVATE qatention_core Qt6::Widgets Qt6::Test)
        add_test(NAME hardware_fixture COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/hardware_fixture.py $<TARGET_FILE:qatention-hardware-check>)
        set_tests_properties(hardware_fixture PROPERTIES TIMEOUT 45)
        option(QATENTION_QEMU_TEST "Run the local QEMU IPMI and console integration test" OFF)
        if(QATENTION_QEMU_TEST)
            find_program(QEMU_SYSTEM_X86_64 qemu-system-x86_64 REQUIRED)
            find_program(NASM nasm REQUIRED)
            add_dependencies(qatention-hardware-check qatention-cli)
            add_test(NAME qemu_console COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/qemu_console.py $<TARGET_FILE:qatention-hardware-check>
                ${QEMU_SYSTEM_X86_64} ${NASM} $<TARGET_FILE:qatention-cli>)
            set_tests_properties(qemu_console PROPERTIES TIMEOUT 45)
        endif()
        add_test(NAME capture_shutdown COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/capture_shutdown_test.py $<TARGET_FILE:qatention-cli>)
        set_tests_properties(capture_shutdown PROPERTIES TIMEOUT 30)
    endif()
    add_test(NAME decoder_cli COMMAND qatention-cli --check-native-decoder)
    add_test(NAME app_smoke COMMAND qatention --smoke-test)
    set_tests_properties(app_smoke PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_BACKEND=software" TIMEOUT 15)
endif()
