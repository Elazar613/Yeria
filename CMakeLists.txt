cmake_minimum_required(VERSION 3.21)
project(Yeria VERSION 0.2.0 DESCRIPTION "Yeria - open source PDF editor" LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_INSTALL_BINDIR ".")
set(CMAKE_INSTALL_LIBDIR ".")

set(YERIA_THIRD_PARTY "${CMAKE_SOURCE_DIR}/third_party" CACHE PATH "Third party binaries folder")
set(PDFIUM_DIR "${YERIA_THIRD_PARTY}/pdfium" CACHE PATH "PDFium binary distribution (bblanchon/pdfium-binaries)")
set(QPDF_DIR "${YERIA_THIRD_PARTY}/qpdf" CACHE PATH "qpdf binary distribution")

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets Svg PrintSupport Concurrent Network LinguistTools)
# the parts of Qt we use from inside it (zip files, display scale) are components of their own since 6.10
if(Qt6_VERSION VERSION_GREATER_EQUAL 6.10)
    set(QT_NO_PRIVATE_MODULE_WARNING ON)
    find_package(Qt6 REQUIRED COMPONENTS CorePrivate GuiPrivate)
endif()
qt_standard_project_setup(I18N_SOURCE_LANGUAGE en I18N_TRANSLATED_LANGUAGES he ru)

# ---------------------------------------------------------------- PDFium
add_library(pdfium SHARED IMPORTED)
set_target_properties(pdfium PROPERTIES
    IMPORTED_LOCATION "${PDFIUM_DIR}/bin/pdfium.dll"
    IMPORTED_IMPLIB "${PDFIUM_DIR}/lib/pdfium.dll.lib"
    INTERFACE_INCLUDE_DIRECTORIES "${PDFIUM_DIR}/include")

# ---------------------------------------------------------------- qpdf
add_library(qpdf SHARED IMPORTED)
set_target_properties(qpdf PROPERTIES
    IMPORTED_LOCATION "${QPDF_DIR}/bin/qpdf30.dll"
    IMPORTED_IMPLIB "${QPDF_DIR}/lib/qpdf.lib"
    INTERFACE_INCLUDE_DIRECTORIES "${QPDF_DIR}/include")

if(MSVC)
    add_compile_options(/utf-8 /permissive- /Zc:__cplusplus /W3 /EHsc)
    add_compile_options(/guard:cf)  # Control Flow Guard (ASLR, DEP and /GS are on by default)
    add_link_options(/guard:cf)
    add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()

# ---------------------------------------------------------------- Tesseract OCR (optional, bundled)
# Built with: third_partycpkgcpkg install tesseract:x64-windows-static-md
set(YERIA_TESSERACT_PREFIX "${YERIA_THIRD_PARTY}/vcpkg/installed/x64-windows-static-md" CACHE PATH "vcpkg prefix with Tesseract")
set(YERIA_TESSDATA_DIR "${YERIA_THIRD_PARTY}/tessdata" CACHE PATH "Tesseract language files")
option(YERIA_WITH_TESSERACT "Bundle the Tesseract OCR engine" ON)
if(YERIA_WITH_TESSERACT AND EXISTS "${YERIA_TESSERACT_PREFIX}/share/tesseract")
    list(APPEND CMAKE_PREFIX_PATH "${YERIA_TESSERACT_PREFIX}")
    find_package(Tesseract CONFIG)
endif()

# ---------------------------------------------------------------- core library
add_library(yeria_core STATIC
    src/core/Pdfium.cpp
    src/core/PdfDocument.cpp
    src/core/RenderWorker.cpp
    src/core/PageOps.cpp
    src/core/PageEdit.cpp
    src/core/Proof.cpp
    src/core/Drawing.cpp
    src/core/Compose.cpp
    src/core/ComposeTemplates.cpp
    src/core/ComposeReview.cpp
    src/core/ComposeMarks.cpp
    src/core/ComposeDoc.cpp
    src/core/PreSend.cpp
    src/core/Details.cpp
    src/core/Stamper.cpp
    src/core/TextEdit.cpp
    src/core/Layout.cpp
    src/core/Symbols.cpp
    src/core/FontRights.cpp
    src/core/FormDetect.cpp
    src/core/Convert.cpp
    src/core/Compare.cpp
    src/core/Accessibility.cpp
    src/core/PdfA.cpp
    src/core/Scanner.cpp
    src/core/TrueType.cpp
    src/core/FolderSearch.cpp
    src/core/WordAddin.cpp
    src/core/QpdfTools.cpp
    src/core/Signer.cpp
    src/core/Ocr.cpp
    src/core/Exporter.cpp
    src/core/Redactor.cpp
    src/core/McpServer.cpp
    src/core/Tools.cpp
    src/core/Translate.cpp
)
target_include_directories(yeria_core PUBLIC src)
target_link_libraries(yeria_core PUBLIC Qt6::Core Qt6::Gui Qt6::Concurrent Qt6::Network pdfium qpdf
    Qt6::CorePrivate
    crypt32 ncrypt bcrypt cryptui windowsapp ole32 oleaut32)
target_compile_definitions(yeria_core PUBLIC YERIA_VERSION="${PROJECT_VERSION}")
if(Tesseract_FOUND)
    message(STATUS "Tesseract OCR: bundled")
    target_link_libraries(yeria_core PRIVATE Tesseract::libtesseract)
    target_compile_definitions(yeria_core PRIVATE YERIA_HAVE_TESSERACT)
else()
    message(STATUS "Tesseract OCR: not found, only Windows OCR")
endif()

# ---------------------------------------------------------------- GUI app
qt_add_executable(yeria WIN32
    src/main.cpp
    src/app/Settings.cpp
    src/app/Icons.cpp
    src/app/ShownPath.h
    src/ui/MainWindow.cpp
    src/ui/Recovery.cpp
    src/ui/BatchDialog.cpp
    src/ui/StampDialog.cpp
    src/ui/ReportDialog.cpp
    src/app/SendMail.cpp
    src/app/Speech.cpp
    src/app/ShellIntegration.cpp
    src/app/SpellCheck.cpp
    src/app/Shortcuts.cpp
    src/app/Updater.cpp
    src/ui/ShortcutsDialog.cpp
    src/ui/WhatsNew.cpp
    src/ui/WriterWindow.cpp
    src/ui/WritingPage.cpp
    src/ui/SendCheckDialog.cpp
    src/ui/DetailsDialog.cpp
    src/ui/HomePage.cpp
    src/ui/ReaderView.cpp
    src/ui/TextBoxEditor.cpp
    src/ui/ParagraphEditor.cpp
    src/ui/AccessibilityDialog.cpp
    src/ui/CompareWindow.cpp
    src/ui/FolderSearchDialog.cpp
    src/ui/DocumentTab.cpp
    src/ui/PdfView.cpp
    src/ui/Panels.cpp
    src/ui/CommentsPanel.cpp
    src/ui/AiAssistant.cpp
    src/ui/Dialogs.cpp
    src/ui/SignDialog.cpp
    src/ui/PreferencesDialog.cpp
    src/ui/UiScript.cpp
    src/ui/Themes.cpp
    resources/yeria.qrc
    resources/yeria.rc
)
target_link_libraries(yeria PRIVATE yeria_core Qt6::Widgets Qt6::Svg Qt6::PrintSupport Qt6::Network Qt6::GuiPrivate)

# ---------------------------------------------------------------- CLI / MCP server
qt_add_executable(yeria-cli src/cli/main.cpp resources/yeria-cli.rc)
target_link_libraries(yeria-cli PRIVATE yeria_core)
set_target_properties(yeria-cli PROPERTIES WIN32_EXECUTABLE OFF)

# ---------------------------------------------------------------- self test
qt_add_executable(yeria-selftest tests/selftest.cpp)
target_link_libraries(yeria-selftest PRIVATE yeria_core Qt6::CorePrivate)
set_target_properties(yeria-selftest PROPERTIES WIN32_EXECUTABLE OFF)

# a test over a private folder of real PDFs (not run in CI)
qt_add_executable(yeria-corpustest EXCLUDE_FROM_ALL tests/corpustest.cpp)
target_link_libraries(yeria-corpustest PRIVATE yeria_core Qt6::CorePrivate)
set_target_properties(yeria-corpustest PROPERTIES WIN32_EXECUTABLE OFF)

# ---------------------------------------------------------------- icon generator (not built by default)
qt_add_executable(yeria-mkico EXCLUDE_FROM_ALL tools/mkico.cpp)
target_link_libraries(yeria-mkico PRIVATE Qt6::Gui Qt6::Svg)
set_target_properties(yeria-mkico PROPERTIES WIN32_EXECUTABLE OFF)

qt_add_translations(TARGETS yeria yeria-cli
    TS_FILE_DIR translations
    TS_FILE_BASE yeria
    RESOURCE_PREFIX /i18n
    LUPDATE_OPTIONS -no-obsolete -locations none)

# Copy runtime DLLs next to the executables for development runs
foreach(t yeria yeria-cli yeria-selftest)
    add_custom_command(TARGET ${t} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PDFIUM_DIR}/bin/pdfium.dll" "$<TARGET_FILE_DIR:${t}>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${QPDF_DIR}/bin/qpdf30.dll" "$<TARGET_FILE_DIR:${t}>")
endforeach()

# ---------------------------------------------------------------- install / deploy
# ---------------------------------------------------------------- Word add-in (plain COM DLL, static runtime)
add_library(yeria-word-addin SHARED addins/word/YeriaWordAddin.cpp addins/word/YeriaWordAddin.def)
set_target_properties(yeria-word-addin PROPERTIES OUTPUT_NAME YeriaWordAddin64 MSVC_RUNTIME_LIBRARY MultiThreaded)
target_link_libraries(yeria-word-addin PRIVATE ole32 oleaut32 shell32 user32 advapi32)
add_dependencies(yeria yeria-word-addin)

install(TARGETS yeria yeria-cli RUNTIME DESTINATION .)
install(TARGETS yeria-word-addin RUNTIME DESTINATION .)
# 32-bit add-in for 32-bit Office, built by build.bat when the x86 compiler is installed
install(FILES "${CMAKE_BINARY_DIR}/YeriaWordAddin32.dll" DESTINATION . OPTIONAL)
install(FILES "${PDFIUM_DIR}/bin/pdfium.dll" "${QPDF_DIR}/bin/qpdf30.dll" DESTINATION .)
install(FILES LICENSE README.md DESTINATION .)
if(Tesseract_FOUND)
    install(DIRECTORY "${YERIA_TESSDATA_DIR}/" DESTINATION tessdata FILES_MATCHING PATTERN "*.traineddata")
    install(FILES "${YERIA_TESSDATA_DIR}/LICENSE" DESTINATION licenses/tessdata OPTIONAL)
    # the license of each library that is inside the programs
    foreach(part tesseract leptonica giflib openjpeg libjpeg-turbo libpng zlib tiff liblzma libwebp)
        install(FILES "${YERIA_TESSERACT_PREFIX}/share/${part}/copyright" DESTINATION licenses/${part} RENAME copyright.txt)
    endforeach()
endif()
install(FILES "${QT6_INSTALL_PREFIX}/translations/qtbase_he.qm" "${QT6_INSTALL_PREFIX}/translations/qtbase_ru.qm"
        DESTINATION translations OPTIONAL)
install(DIRECTORY "${PDFIUM_DIR}/licenses/" DESTINATION licenses/pdfium)
# licenses/THIRD-PARTY-NOTICES.txt lists all of them; the texts are brought by tools/get_licenses.py
install(DIRECTORY licenses/ DESTINATION licenses)
install(FILES resources/icons/LICENSE-tabler.txt DESTINATION licenses/tabler-icons)
qt_generate_deploy_app_script(TARGET yeria OUTPUT_SCRIPT deploy_script NO_UNSUPPORTED_PLATFORM_ERROR
    DEPLOY_TOOL_OPTIONS --no-translations --no-system-d3d-compiler --no-system-dxc-compiler --no-opengl-sw --no-compiler-runtime)
install(SCRIPT ${deploy_script})
# Visual C++ runtime next to the executables (no installer needed)
set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION ".")
set(CMAKE_INSTALL_UCRT_LIBRARIES OFF)
include(InstallRequiredSystemLibraries)
