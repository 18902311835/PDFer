cmake_minimum_required(VERSION 3.21)
if(CMAKE_HOST_APPLE AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "13.0" CACHE STRING "Minimum macOS version")
endif()
project(PDFer VERSION 1.0.0 LANGUAGES C CXX)
include(cmake/pdfer-platform.cmake)
pdfer_check_target_architecture()
set(PDFER_SOURCE_URL "https://github.com/18902311835/PDFer/releases" CACHE STRING "Verified public source URL for this release")
set(PDFER_RELEASE_VERSION "${PROJECT_VERSION}" CACHE STRING "PDFer release identifier")
if(NOT PDFER_RELEASE_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+(-rc[0-9]+)?$")
    message(FATAL_ERROR "PDFER_RELEASE_VERSION must be X.Y.Z or X.Y.Z-rcN")
endif()
string(REGEX REPLACE "-rc[0-9]+$" "" PDFER_RELEASE_BASE_VERSION "${PDFER_RELEASE_VERSION}")
if(WIN32 AND MSVC)
    set(PDFER_MANIFEST_VERSION "${PDFER_RELEASE_BASE_VERSION}.0")
    set(PDFER_WINDOWS_MANIFEST "${CMAKE_CURRENT_BINARY_DIR}/pdfer.manifest")
    configure_file(resources/windows/pdfer.manifest.in "${PDFER_WINDOWS_MANIFEST}" @ONLY)
endif()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/pdfer-version.txt" "${PDFER_RELEASE_VERSION}\n")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/pdfer-source-info.txt"
    "PDFer ${PDFER_RELEASE_VERSION}\nCorresponding project source: PDFer-${PDFER_RELEASE_VERSION}-source.zip\nSource URL: ${PDFER_SOURCE_URL}\nLicense: AGPL v3 (LICENSE.txt and licenses/)\n对应源码：同版本项目及依赖源码见发布页。\n上游来源及静态重建说明见 THIRD_PARTY.md 和 docs/RELEASE.md。\n")

# ============================================================
# PDFer：跨平台 PDF 阅读、OCR、Markdown 导出与原生页面/批注编辑。
#
# 目录约定：
#   READER/  阅读器、工作区与桌面集成
#   OCR/     Tesseract OCR 与 PDF -> Markdown 转换
#   EDIT/    页面管理与批注会话
# ============================================================

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

option(PDFER_BUILD_TESTS "Build the Qt smoke tests" ON)
option(PDFER_PACKAGE_DEB "Configure Debian packaging with CPack" OFF)
if(PDFER_PACKAGE_DEB AND NOT (UNIX AND NOT APPLE))
    message(FATAL_ERROR "PDFER_PACKAGE_DEB is only supported on Linux")
endif()
option(PDFER_WITH_MUPDF "Enable MuPDF-backed printing, review, editing and export"
    ON)

# OCR 使用 MuPDF 源码树内置的 Tesseract 5 / Leptonica：Linux / 麒麟用
# tools/build-mupdf-ocr-linux.sh 构建的共享库，Windows / MSVC 由 CMake 直接
# 静态编译 libtesseract.vcxproj / libleptonica.vcxproj。两者默认开启；
# -DPDFER_ENABLE_OCR=OFF 可得到不含 OCR 的精简构建。
set(_pdfer_ocr_default OFF)
if(UNIX OR (WIN32 AND MSVC))
    set(_pdfer_ocr_default ON)
endif()
option(PDFER_ENABLE_OCR "Enable Tesseract OCR in PDF -> Markdown export"
    ${_pdfer_ocr_default})

# 这些宏只用于本工程自己的源码。MuPDF 的 time.c 依赖 windows.h 带进来的
# winsock.h（timeval），不能被 WIN32_LEAN_AND_MEAN 屏蔽，因此不能做成全局定义。
set(PDFER_PLATFORM_DEFINITIONS "")
if(WIN32)
    set(PDFER_PLATFORM_DEFINITIONS NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
endif()

if(MSVC)
    add_compile_options(/utf-8)
else()
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

# === Qt 探测 ===
if(NOT CMAKE_PREFIX_PATH)
    if(WIN32 AND EXISTS "E:/QT/6.11.1/msvc2022_64-static")
        set(CMAKE_PREFIX_PATH "E:/QT/6.11.1/msvc2022_64-static"
            CACHE PATH "Qt installation prefix")
    endif()
endif()

include(cmake/pdfer-qt-plugin-discovery.cmake)
find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Widgets Network Pdf PdfWidgets LinguistTools)
if(PDFER_BUILD_TESTS)
    find_package(Qt6 6.8 REQUIRED COMPONENTS Test)
endif()
if(PDFER_WITH_MUPDF)
    find_package(Qt6 6.8 REQUIRED COMPONENTS PrintSupport)
endif()

# Set from the linked engine capability, independently of the requested option.
set(PDFER_MUPDF_HAS_OCR FALSE)
get_target_property(_pdfer_qt_core_type Qt6::Core TYPE)
if(_pdfer_qt_core_type STREQUAL "STATIC_LIBRARY")
    set(PDFER_QT_IS_STATIC TRUE)
    add_compile_definitions(QT_STATICPLUGIN)
    message(STATUS ">>> PDFer: static Qt detected")
else()
    set(PDFER_QT_IS_STATIC FALSE)
    message(STATUS ">>> PDFer: shared Qt")
endif()

# 部分预编译静态 Qt 把 QtPdf 使用的 libjpeg 拆成独立的 Qt6::BundledLibjpeg，
# 且没有通过 Qt6::Pdf 的接口自动传递，导致 jpeg_* 符号未解析。
set(PDFER_QT_PDF_JPEG_TARGET "")
if(PDFER_QT_IS_STATIC AND TARGET Qt6::Pdf)
    if(NOT TARGET Qt6::BundledLibjpeg)
        find_package(Qt6BundledLibjpeg CONFIG QUIET)
    endif()
    if(TARGET Qt6::BundledLibjpeg)
        set(PDFER_QT_PDF_JPEG_TARGET Qt6::BundledLibjpeg)
    endif()
endif()

function(pdfer_link_qt_pdf_jpeg target)
    if(PDFER_QT_PDF_JPEG_TARGET)
        target_link_libraries(${target} PRIVATE ${PDFER_QT_PDF_JPEG_TARGET})
    endif()
endfunction()

if(MSVC AND NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
    if(PDFER_QT_IS_STATIC)
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    else()
        set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
    endif()
endif()

# 静态 Qt 的插件不会被自动链接，必须显式列出。
function(pdfer_link_static_plugins target)
    if(WIN32 AND PDFER_EXPLICIT_WINDOWS_PLUGINS)
        pdfer_import_windows_plugins(${target})
        return()
    endif()
    if(APPLE)
        if(PDFER_QT_IS_STATIC)
            qt_import_plugins(${target}
                INCLUDE
                    Qt6::QCocoaIntegrationPlugin
                    Qt6::QOffscreenIntegrationPlugin
                    Qt6::QICOPlugin
                    Qt6::QICNSPlugin
                    Qt6::QJpegPlugin
                    Qt6::QGifPlugin
                    Qt6::QSvgPlugin
                    Qt6::QSvgIconPlugin
                    Qt6::QPdfPlugin)
        endif()
        return()
    endif()

    if(NOT (WIN32 AND PDFER_QT_IS_STATIC))
        return()
    endif()

    set(_plugin_dir "${QT6_INSTALL_PREFIX}/plugins")

    foreach(_plugin
        platforms/qwindows
        styles/qmodernwindowsstyle
        imageformats/qico
        imageformats/qjpeg
        imageformats/qgif
        imageformats/qsvg
        imageformats/qtiff
        imageformats/qwebp
        imageformats/qpdf
        iconengines/qsvgicon)
        if(EXISTS "${_plugin_dir}/${_plugin}.lib")
            target_link_libraries(${target} PRIVATE "${_plugin_dir}/${_plugin}.lib")
        else()
            message(STATUS ">>> Optional Qt plugin not found: ${_plugin}.lib")
        endif()
    endforeach()

    target_link_libraries(${target} PRIVATE dwmapi)
endfunction()

# === MuPDF：打印、批注、页面编辑、文本复制与导出 ===
if(PDFER_WITH_MUPDF)
    include(cmake/mupdf.cmake)
    pdfer_add_mupdf()
endif()

# === 源文件分组 ===
set(PDFER_READER_CORE_SOURCES
    READER/ui/PdfMainWindow.cpp
    READER/ui/PdfMainWindow.h
    READER/ui/PdfCompareDialog.cpp
    READER/ui/PdfCompareDialog.h
    READER/io/PdfComparison.cpp
    READER/io/PdfComparison.h
    READER/ui/PdfWorkspace.cpp
    READER/ui/PdfWorkspace.h
    READER/ui/SelectablePdfView.cpp
    READER/ui/SelectablePdfView.h
    resources/help.qrc
    READER/ui/ReaderNavigation.cpp
    READER/ui/ReaderNavigation.h
    READER/io/SafeFileCopy.cpp
    READER/io/SafeFileCopy.h)

set(PDFER_SHELL_SOURCES
    READER/app/FileAssociation.cpp
    READER/app/FileAssociation.h
    READER/ui/AboutDialog.cpp
    READER/ui/AboutDialog.h)

set(PDFER_OPERATIONS_SOURCES
    READER/io/PdfDocumentOperations.cpp
    READER/io/PdfDocumentOperations.h
    READER/ui/PdfDocumentDialogs.cpp
    READER/ui/PdfDocumentDialogs.h)

set(PDFER_OCR_SOURCES
    OCR/convert/PdfToMarkdown.cpp
    OCR/convert/PdfToMarkdown.h
    OCR/convert/PdfOcrPage.cpp
    OCR/convert/PdfOcrPage.h
    OCR/convert/PdfTableGrid.cpp
    OCR/convert/PdfTableGrid.h
    OCR/OcrOptions.h)

file(GLOB PDFER_EDIT_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/EDIT/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/EDIT/*.h")

set(PDFER_APP_SOURCES
    READER/app/main.cpp
    READER/app/LocalOpenRelay.cpp
    READER/app/LocalOpenRelay.h
    resources/app.qrc
    ${PDFER_READER_CORE_SOURCES}
    ${PDFER_SHELL_SOURCES})
if(PDFER_WITH_MUPDF)
    list(APPEND PDFER_APP_SOURCES
        ${PDFER_OCR_SOURCES}
        ${PDFER_OPERATIONS_SOURCES}
        ${PDFER_EDIT_SOURCES})
endif()

# === Windows 资源 ===
if(WIN32)
    set(PDFER_APP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/resources/app.ico")
    string(REPLACE "." ";" _pdfer_version_parts "${PDFER_RELEASE_BASE_VERSION}")
    list(GET _pdfer_version_parts 0 _pdfer_version_major)
    list(GET _pdfer_version_parts 1 _pdfer_version_minor)
    list(GET _pdfer_version_parts 2 _pdfer_version_patch)
    set(PDFER_RC_VERSION
        "${_pdfer_version_major},${_pdfer_version_minor},${_pdfer_version_patch},0")
    set(PDFER_RC_FLAGS 0)
    if(NOT PDFER_RELEASE_VERSION STREQUAL PDFER_RELEASE_BASE_VERSION)
        set(PDFER_RC_FLAGS VS_FF_PRERELEASE)
    endif()
    configure_file(cmake/pdfer-app.rc.in
        "${CMAKE_CURRENT_BINARY_DIR}/pdfer-app.rc" @ONLY)
    list(APPEND PDFER_APP_SOURCES "${CMAKE_CURRENT_BINARY_DIR}/pdfer-app.rc")
endif()

if(APPLE)
    set_source_files_properties(
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/macos/pdfer.icns"
        PROPERTIES MACOSX_PACKAGE_LOCATION "Resources")
    list(APPEND PDFER_APP_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/macos/pdfer.icns")

    add_executable(PDFer MACOSX_BUNDLE ${PDFER_APP_SOURCES})

    set_target_properties(PDFer PROPERTIES
        MACOSX_BUNDLE_BUNDLE_NAME "PDFer"
        MACOSX_BUNDLE_GUI_IDENTIFIER "cn.madeyou.pdfer"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PDFER_RELEASE_BASE_VERSION}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PDFER_RELEASE_BASE_VERSION}"
        MACOSX_BUNDLE_ICON_FILE "pdfer.icns"
        MACOSX_BUNDLE_INFO_PLIST
            "${CMAKE_CURRENT_SOURCE_DIR}/cmake/pdfer-info.plist.in"
        BUILD_RPATH "${PDFER_MUPDF_BUILD_DIR}"
        LINK_OPTIONS "-Wl,-rpath,@executable_path/../Frameworks")
else()
    add_executable(PDFer WIN32 ${PDFER_APP_SOURCES})
endif()

if(UNIX AND NOT APPLE)
    set_target_properties(PDFer PROPERTIES
        OUTPUT_NAME pdfer
        INSTALL_RPATH "$ORIGIN/../lib/pdfer")
endif()

target_include_directories(PDFer PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/READER/app
    ${CMAKE_CURRENT_SOURCE_DIR}/READER/ui
    ${CMAKE_CURRENT_SOURCE_DIR}/READER/io
    ${CMAKE_CURRENT_SOURCE_DIR}/OCR
    ${CMAKE_CURRENT_SOURCE_DIR}/OCR/convert
    ${CMAKE_CURRENT_SOURCE_DIR}/EDIT)

target_compile_definitions(PDFer PRIVATE
    ${PDFER_PLATFORM_DEFINITIONS}
    PDFER_APP_VERSION="${PDFER_RELEASE_VERSION}"
    PDFER_SOURCE_URL="${PDFER_SOURCE_URL}")

if(WIN32)
    add_custom_command(TARGET PDFer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/resources/pdf.ico"
            "$<TARGET_FILE_DIR:PDFer>/pdf.ico"
        COMMENT "Copying pdf.ico next to PDFer.exe")
endif()

target_link_libraries(PDFer PRIVATE
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Network
    Qt6::Pdf
    Qt6::PdfWidgets)
pdfer_link_qt_pdf_jpeg(PDFer)

if(PDFER_WITH_MUPDF)
    add_executable(pdfer_pdf2md OCR/convert/PdfToMarkdownCli.cpp resources/document-tools.qrc ${PDFER_OCR_SOURCES})
    target_include_directories(pdfer_pdf2md PRIVATE OCR)
    target_compile_definitions(pdfer_pdf2md PRIVATE
        ${PDFER_PLATFORM_DEFINITIONS} PDFER_APP_VERSION="${PDFER_RELEASE_VERSION}")
    if(UNIX AND NOT APPLE)
        set_target_properties(pdfer_pdf2md PROPERTIES INSTALL_RPATH "$ORIGIN/../lib/pdfer")
    elseif(APPLE)
        set_target_properties(pdfer_pdf2md PROPERTIES INSTALL_RPATH "@executable_path/PDFer.app/Contents/Frameworks")
    endif()
    target_link_libraries(pdfer_pdf2md PRIVATE Qt6::Core)
    pdfer_link_mupdf(pdfer_pdf2md)

    target_compile_definitions(PDFer PRIVATE PDFER_WITH_MUPDF=1)
    target_link_libraries(PDFer PRIVATE Qt6::PrintSupport)
    pdfer_link_mupdf(PDFer)

    if(PDFER_ENABLE_OCR)
        pdfer_mupdf_check_ocr(PDFER_MUPDF_HAS_OCR)
        if(PDFER_MUPDF_HAS_OCR)
            target_compile_definitions(PDFer PRIVATE PDFER_HAVE_MUPDF_OCR=1)
            target_compile_definitions(pdfer_pdf2md PRIVATE PDFER_HAVE_MUPDF_OCR=1)
        else()
            message(FATAL_ERROR
                "PDFER_ENABLE_OCR is ON but the MuPDF library has no OCR support. "
                "On Linux build it with tools/build-mupdf-ocr-linux.sh. "
                "Or explicitly configure PDFER_ENABLE_OCR=OFF.")
        endif()
    endif()
endif()

if(APPLE)
    target_link_libraries(PDFer PRIVATE "-framework CoreServices")
endif()

pdfer_link_static_plugins(PDFer)

# === 随包 / 开发树用的 Tesseract 语言数据 ===
set(PDFER_TESSDATA_DIR "${CMAKE_CURRENT_SOURCE_DIR}/resources/tessdata")
if(EXISTS "${PDFER_TESSDATA_DIR}")
    target_compile_definitions(PDFer PRIVATE
        PDFER_DEFAULT_TESSDATA_DIR="${PDFER_TESSDATA_DIR}")
endif()

file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/pdfer-features.txt"
    "mupdf=${PDFER_WITH_MUPDF}\nocr=${PDFER_MUPDF_HAS_OCR}\nqt_static=${PDFER_QT_IS_STATIC}\nplatform=${CMAKE_SYSTEM_NAME}\narch=${PDFER_TARGET_ARCH}\nqt_version=${Qt6Core_VERSION}\n")

if(APPLE)
    add_custom_command(TARGET PDFer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/licenses"
            "$<TARGET_BUNDLE_DIR:PDFer>/Contents/Resources/licenses"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE.txt"
            "$<TARGET_BUNDLE_DIR:PDFer>/Contents/Resources/"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${CMAKE_CURRENT_BINARY_DIR}/pdfer-source-info.txt"
            "$<TARGET_BUNDLE_DIR:PDFer>/Contents/Resources/SOURCE-INFO.txt"
        COMMENT "Bundling PDFer license and source information")
endif()

if(APPLE AND PDFER_MUPDF_HAS_OCR)
    add_custom_command(TARGET PDFer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${PDFER_TESSDATA_DIR}"
            "$<TARGET_BUNDLE_DIR:PDFer>/Contents/Resources/tessdata"
        COMMENT "Bundling PDFer OCR language models")
endif()

if(APPLE AND PDFER_WITH_MUPDF AND EXISTS "${PDFER_MUPDF_BUILD_DIR}/libmupdf.dylib")
    add_custom_command(TARGET PDFer POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            "-DAPP_BUNDLE=$<TARGET_BUNDLE_DIR:PDFer>"
            "-DMUPDF_DYLIB=${PDFER_MUPDF_BUILD_DIR}/libmupdf.dylib"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/pdfer-bundle-mupdf.cmake"
        COMMENT "Bundling libmupdf.dylib into PDFer.app")
endif()

# === 测试 ===
if(PDFER_BUILD_TESTS)
    enable_testing()
    add_executable(pdfer_reader_tests
        tests/reader_smoke.cpp
        ${PDFER_READER_CORE_SOURCES}
        ${PDFER_SHELL_SOURCES})

    target_include_directories(pdfer_reader_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/READER/app
        ${CMAKE_CURRENT_SOURCE_DIR}/READER/ui
        ${CMAKE_CURRENT_SOURCE_DIR}/READER/io
        ${CMAKE_CURRENT_SOURCE_DIR}/OCR
        ${CMAKE_CURRENT_SOURCE_DIR}/OCR/convert
        ${CMAKE_CURRENT_SOURCE_DIR}/EDIT)

    target_compile_definitions(pdfer_reader_tests PRIVATE
        ${PDFER_PLATFORM_DEFINITIONS}
        PDFER_APP_VERSION="${PDFER_RELEASE_VERSION}"
        PDFER_SOURCE_URL="${PDFER_SOURCE_URL}"
        PDFER_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")

    target_link_libraries(pdfer_reader_tests PRIVATE
        Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network
        Qt6::Pdf Qt6::PdfWidgets Qt6::Test)
    pdfer_link_qt_pdf_jpeg(pdfer_reader_tests)

    if(PDFER_WITH_MUPDF)
        target_sources(pdfer_reader_tests PRIVATE
            ${PDFER_OCR_SOURCES}
            ${PDFER_OPERATIONS_SOURCES}
            ${PDFER_EDIT_SOURCES})
        target_compile_definitions(pdfer_reader_tests PRIVATE PDFER_WITH_MUPDF=1)
        target_link_libraries(pdfer_reader_tests PRIVATE Qt6::PrintSupport)
        pdfer_link_mupdf(pdfer_reader_tests)
        if(PDFER_ENABLE_OCR AND PDFER_MUPDF_HAS_OCR)
            target_compile_definitions(pdfer_reader_tests PRIVATE PDFER_HAVE_MUPDF_OCR=1)
        endif()
    endif()

    if(APPLE)
        target_link_libraries(pdfer_reader_tests PRIVATE "-framework CoreServices")
        set_target_properties(pdfer_reader_tests PROPERTIES
            BUILD_RPATH "${PDFER_MUPDF_BUILD_DIR}")
    endif()

    pdfer_link_static_plugins(pdfer_reader_tests)

    add_test(NAME PDFer.ReaderSmoke COMMAND pdfer_reader_tests)
    set_tests_properties(PDFer.ReaderSmoke PROPERTIES TIMEOUT 90)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_test(NAME PDFer.PortableInstall
            COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/tests/portable_install.sh"
                         "${CMAKE_CURRENT_SOURCE_DIR}/resources/linux/install-user.sh")
        set_tests_properties(PDFer.PortableInstall PROPERTIES TIMEOUT 30)
    endif()

    # EDIT 的 GUI 验收：驱动真实的窗口 / 页面管理对话框 / 文件对话框。
    if(PDFER_WITH_MUPDF AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/edit_gui_tests.cpp")
        add_executable(pdfer_edit_gui_tests
            tests/edit_gui_tests.cpp
            ${PDFER_READER_CORE_SOURCES}
            ${PDFER_SHELL_SOURCES}
            ${PDFER_OCR_SOURCES}
            ${PDFER_OPERATIONS_SOURCES}
            ${PDFER_EDIT_SOURCES})

        target_include_directories(pdfer_edit_gui_tests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/READER/app
            ${CMAKE_CURRENT_SOURCE_DIR}/READER/ui
            ${CMAKE_CURRENT_SOURCE_DIR}/READER/io
            ${CMAKE_CURRENT_SOURCE_DIR}/OCR
            ${CMAKE_CURRENT_SOURCE_DIR}/OCR/convert
            ${CMAKE_CURRENT_SOURCE_DIR}/EDIT)

        target_compile_definitions(pdfer_edit_gui_tests PRIVATE
            ${PDFER_PLATFORM_DEFINITIONS}
            PDFER_WITH_MUPDF=1
            PDFER_APP_VERSION="${PDFER_RELEASE_VERSION}"
            PDFER_SOURCE_URL="${PDFER_SOURCE_URL}"
            PDFER_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")

        target_link_libraries(pdfer_edit_gui_tests PRIVATE
            Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network
            Qt6::Pdf Qt6::PdfWidgets Qt6::Test Qt6::PrintSupport)
        pdfer_link_qt_pdf_jpeg(pdfer_edit_gui_tests)
        pdfer_link_mupdf(pdfer_edit_gui_tests)
        if(PDFER_ENABLE_OCR AND PDFER_MUPDF_HAS_OCR)
            target_compile_definitions(pdfer_edit_gui_tests PRIVATE PDFER_HAVE_MUPDF_OCR=1)
        endif()
        if(APPLE)
            set_target_properties(pdfer_edit_gui_tests PROPERTIES
                BUILD_RPATH "${PDFER_MUPDF_BUILD_DIR}")
        endif()
        pdfer_link_static_plugins(pdfer_edit_gui_tests)

        add_test(NAME PDFer.EditGui COMMAND pdfer_edit_gui_tests)
        set_tests_properties(PDFer.EditGui PROPERTIES TIMEOUT 180)
    endif()

    if(PDFER_WITH_MUPDF)
        add_executable(pdfer_markdown_tests
            tests/markdown_export.cpp
            ${PDFER_OCR_SOURCES})

        target_include_directories(pdfer_markdown_tests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/OCR
            ${CMAKE_CURRENT_SOURCE_DIR}/OCR/convert)

        target_compile_definitions(pdfer_markdown_tests PRIVATE
            ${PDFER_PLATFORM_DEFINITIONS}
            PDFER_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")

        target_link_libraries(pdfer_markdown_tests PRIVATE
            Qt6::Core Qt6::Gui Qt6::Pdf Qt6::Test)
        pdfer_link_qt_pdf_jpeg(pdfer_markdown_tests)

        pdfer_link_mupdf(pdfer_markdown_tests)
        if(PDFER_ENABLE_OCR AND PDFER_MUPDF_HAS_OCR)
            target_compile_definitions(pdfer_markdown_tests PRIVATE PDFER_HAVE_MUPDF_OCR=1)
        endif()
        if(APPLE)
            set_target_properties(pdfer_markdown_tests PROPERTIES
                BUILD_RPATH "${PDFER_MUPDF_BUILD_DIR}")
        endif()
        pdfer_link_static_plugins(pdfer_markdown_tests)

        add_test(NAME PDFer.MarkdownExport COMMAND pdfer_markdown_tests)
        set_tests_properties(PDFer.MarkdownExport PROPERTIES TIMEOUT 120)

        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/ocr_export.cpp")
            add_executable(pdfer_ocr_tests
                tests/ocr_export.cpp
                ${PDFER_OCR_SOURCES})
            target_include_directories(pdfer_ocr_tests PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/OCR
                ${CMAKE_CURRENT_SOURCE_DIR}/OCR/convert)
            target_compile_definitions(pdfer_ocr_tests PRIVATE
                ${PDFER_PLATFORM_DEFINITIONS}
                PDFER_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
                PDFER_TEST_TESSDATA_DIR="${PDFER_TESSDATA_DIR}")
            target_link_libraries(pdfer_ocr_tests PRIVATE
                Qt6::Core Qt6::Test)
            pdfer_link_mupdf(pdfer_ocr_tests)
            if(PDFER_ENABLE_OCR AND PDFER_MUPDF_HAS_OCR)
                target_compile_definitions(pdfer_ocr_tests PRIVATE PDFER_HAVE_MUPDF_OCR=1)
            endif()
            if(APPLE)
                set_target_properties(pdfer_ocr_tests PROPERTIES
                    BUILD_RPATH "${PDFER_MUPDF_BUILD_DIR}")
            endif()
            add_test(NAME PDFer.OcrExport COMMAND pdfer_ocr_tests)
            set_tests_properties(PDFer.OcrExport PROPERTIES TIMEOUT 300)
        endif()

        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/pdf_edit_tests.cpp")
            add_executable(pdfer_edit_tests
                tests/pdf_edit_tests.cpp
                ${PDFER_EDIT_SOURCES})
            target_include_directories(pdfer_edit_tests PRIVATE
                ${CMAKE_CURRENT_SOURCE_DIR}/EDIT
                ${CMAKE_CURRENT_SOURCE_DIR}/READER/io
                ${CMAKE_CURRENT_SOURCE_DIR}/READER/ui)
            target_compile_definitions(pdfer_edit_tests PRIVATE
                ${PDFER_PLATFORM_DEFINITIONS}
                PDFER_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
            target_link_libraries(pdfer_edit_tests PRIVATE
                Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Pdf Qt6::Test)
            pdfer_link_qt_pdf_jpeg(pdfer_edit_tests)
            pdfer_link_mupdf(pdfer_edit_tests)
            if(APPLE)
                set_target_properties(pdfer_edit_tests PROPERTIES
                    BUILD_RPATH "${PDFER_MUPDF_BUILD_DIR}")
            endif()
            pdfer_link_static_plugins(pdfer_edit_tests)
            add_test(NAME PDFer.PdfEdit COMMAND pdfer_edit_tests)
            set_tests_properties(PDFer.PdfEdit PROPERTIES TIMEOUT 180)
        endif()
    endif()
endif()

# Generate both catalogs from the source archive. Qt supplies the English
# widget text in code, so only its Simplified Chinese catalog is embedded.
qt_add_lrelease(TS_FILES
    resources/i18n/pdfer_en.ts
    resources/i18n/qtbase_zh_CN.ts
    QM_FILES_OUTPUT_VARIABLE _pdfer_catalogs)
foreach(_pdfer_i18n_target PDFer pdfer_pdf2md pdfer_edit_gui_tests)
    if(TARGET ${_pdfer_i18n_target})
        qt_add_resources(${_pdfer_i18n_target} "catalogs"
            PREFIX "/i18n" BASE "${CMAKE_CURRENT_BINARY_DIR}" FILES ${_pdfer_catalogs})
    endif()
endforeach()

# Set /W4 only on first-party targets, after all application/test targets exist.
include(cmake/pdfer-project-warnings.cmake)
include(cmake/pdfer-source-fingerprint.cmake)
pdfer_guard_source_replacement()

# === 安装 ===
set(_pdfer_release_notices
    README.md README.en.md CHANGELOG.md
    RELEASE-VALIDATION.md RELEASE-VALIDATION.en.md PROFESSIONAL_REVIEW.md
    THIRD_PARTY.md THIRD_PARTY.en.md LICENSE.txt COPYRIGHT.md COPYRIGHT.en.md
    CONTRIBUTING.md CONTRIBUTING.en.md SECURITY.md SECURITY.en.md)

if(UNIX AND NOT APPLE)
    install(TARGETS PDFer RUNTIME DESTINATION bin)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/pdfer-version.txt"
                  "${CMAKE_CURRENT_BINARY_DIR}/pdfer-features.txt"
                  "${CMAKE_CURRENT_BINARY_DIR}/pdfer-source-sha256.txt"
        DESTINATION share/pdfer)
    if(TARGET pdfer_pdf2md)
        install(TARGETS pdfer_pdf2md RUNTIME DESTINATION bin)
        install(FILES tools/pdf_roundtrip.py tools/verify_fidelity.py tools/pdfer_document.py DESTINATION share/pdfer/tools)
    endif()
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/resources/linux/pdfer.desktop"
        DESTINATION share/applications)
    foreach(_pdfer_icon_size 16 24 32 48 64 128 256)
        install(FILES
            "${CMAKE_CURRENT_SOURCE_DIR}/resources/linux/icons/pdfer-${_pdfer_icon_size}.png"
            DESTINATION "share/icons/hicolor/${_pdfer_icon_size}x${_pdfer_icon_size}/apps"
            RENAME pdfer.png)
    endforeach()
    install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/resources/help/user-guide.zh_CN.html"
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/help/user-guide.en.html"
        DESTINATION share/doc/pdfer)
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/licenses/"
        DESTINATION share/doc/pdfer/licenses)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/pdfer-source-info.txt"
        DESTINATION share/doc/pdfer RENAME SOURCE-INFO.txt)
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/docs/" DESTINATION share/doc/pdfer/docs)
    foreach(_pdfer_notice IN LISTS _pdfer_release_notices)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_pdfer_notice}")
            install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/${_pdfer_notice}"
                DESTINATION share/doc/pdfer)
        endif()
    endforeach()
    if(PDFER_MUPDF_HAS_OCR)
        install(DIRECTORY "${PDFER_TESSDATA_DIR}/"
            DESTINATION share/pdfer/tessdata)
    endif()
    if(PDFER_WITH_MUPDF)
        get_target_property(_pdfer_mupdf_library pdfer_mupdf_external IMPORTED_LOCATION)
        # The linker consumes one MuPDF library. Only install its symlink chain,
        # including the unversioned target on builds with an unversioned SONAME.
        install(CODE "
            file(INSTALL DESTINATION \"\${CMAKE_INSTALL_PREFIX}/lib/pdfer\"
                 TYPE SHARED_LIBRARY FOLLOW_SYMLINK_CHAIN FILES \"${_pdfer_mupdf_library}\")
        ")
    endif()
else()
    install(TARGETS PDFer RUNTIME DESTINATION . BUNDLE DESTINATION .)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/pdfer-version.txt"
                  "${CMAKE_CURRENT_BINARY_DIR}/pdfer-features.txt"
                  "${CMAKE_CURRENT_BINARY_DIR}/pdfer-source-sha256.txt"
        DESTINATION .)
    if(TARGET pdfer_pdf2md)
        install(TARGETS pdfer_pdf2md RUNTIME DESTINATION .)
        install(FILES tools/pdf_roundtrip.py tools/verify_fidelity.py tools/pdfer_document.py DESTINATION tools)
    endif()
    install(FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/pdf.ico"
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/help/user-guide.zh_CN.html"
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/help/user-guide.en.html"
        DESTINATION .)
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/licenses/" DESTINATION licenses)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/pdfer-source-info.txt"
        DESTINATION . RENAME SOURCE-INFO.txt)
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/docs/" DESTINATION docs)
    foreach(_pdfer_notice IN LISTS _pdfer_release_notices)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${_pdfer_notice}")
            install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/${_pdfer_notice}" DESTINATION .)
        endif()
    endforeach()
    if(PDFER_MUPDF_HAS_OCR AND NOT APPLE)
        install(DIRECTORY "${PDFER_TESSDATA_DIR}/" DESTINATION tessdata)
    endif()
    if(APPLE AND PDFER_WITH_MUPDF)
        install(FILES "${PDFER_MUPDF_BUILD_DIR}/libmupdf.dylib"
            DESTINATION "PDFer.app/Contents/Frameworks")
    endif()
endif()

if(PDFER_PACKAGE_DEB)
    set(CPACK_GENERATOR DEB)
    set(CPACK_PACKAGE_NAME pdfer)
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "PDF reader, page editor, and Markdown exporter")
    set(CPACK_PACKAGE_CONTACT "PDFer <1751515413@qq.com>")
    if(PDFER_SOURCE_URL)
        set(CPACK_PACKAGE_HOMEPAGE_URL "${PDFER_SOURCE_URL}")
    endif()
    set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
    string(REPLACE "-rc" "~rc" CPACK_DEBIAN_PACKAGE_VERSION "${PDFER_RELEASE_VERSION}")
    set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
    set(CPACK_DEBIAN_PACKAGE_SECTION graphics)
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    set(CPACK_DEBIAN_PACKAGE_DEPENDS "fonts-wqy-microhei | fonts-noto-cjk")
    if(NOT PDFER_QT_IS_STATIC)
        string(APPEND CPACK_DEBIAN_PACKAGE_DEPENDS ", qt6-qpa-plugins")
        set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "qt6-wayland")
    endif()
    set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/deb/postinst;${CMAKE_CURRENT_SOURCE_DIR}/tools/deb/postrm")
    include(CPack)
endif()
