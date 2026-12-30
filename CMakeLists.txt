cmake_minimum_required(VERSION 3.21)

option(GLADLLM_WITH_SECRETS "Build OS secret store backend" ON)
option(GLADLLM_WITH_GUI "Build Qt6::Gui-dependent helpers (LogDocumentSync, RuntimeLog, QDesktopServices)" ON)
option(GLADLLM_WITH_QML "Build optional Qt6::Qml foreign type registrations (GladLLM::qml)" OFF)

set(_gladllm_is_top_level FALSE)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(_gladllm_is_top_level TRUE)
endif()

option(GLADLLM_BUILD_TESTS "Build the unit tests of gladllm" ${_gladllm_is_top_level})
option(GLADLLM_INSTALL "Generate install targets for gladllm" ${_gladllm_is_top_level})

if(_gladllm_is_top_level)
    project(GladLLM VERSION 0.4.0 LANGUAGES CXX)

    if(MSVC)
        add_compile_options(/utf-8)
        # /W4 is MSVC's -Wall -Wextra; these four fire on every Qt header.
        add_compile_options(/W4 /wd4100 /wd4127 /wd4702 /wd4996)
    else()
        add_compile_options(-Wall -Wextra)
    endif()

    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)

    # Set before qt_standard_project_setup, which would default it elsewhere on Windows.
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")

    set(GLADLLM_QT_COMPONENTS Core Network Concurrent)
    if(GLADLLM_WITH_GUI)
        list(APPEND GLADLLM_QT_COMPONENTS Gui)
    endif()
    if(GLADLLM_WITH_QML)
        list(APPEND GLADLLM_QT_COMPONENTS Qml)
    endif()
    if(GLADLLM_BUILD_TESTS)
        list(APPEND GLADLLM_QT_COMPONENTS Test Qml)
    endif()
    find_package(Qt6 6.10 REQUIRED COMPONENTS ${GLADLLM_QT_COMPONENTS})
    find_package(Qt6 6.10 QUIET COMPONENTS LinguistTools)
    find_package(ZLIB REQUIRED)
    # After find_package(Qt6): it reads the Qt version the find has set.
    qt_standard_project_setup(REQUIRES 6.10)
endif()

if(APPLE)
    enable_language(OBJCXX)
endif()

if(NOT TARGET Qt6::Core)
    find_package(Qt6 6.10 REQUIRED COMPONENTS Core Network Concurrent)
endif()
if(GLADLLM_WITH_GUI AND NOT TARGET Qt6::Gui)
    find_package(Qt6 6.10 REQUIRED COMPONENTS Gui)
endif()
if(NOT TARGET ZLIB::ZLIB)
    find_package(ZLIB REQUIRED)
endif()
if(NOT TARGET Qt6::lrelease)
    find_package(Qt6 6.10 QUIET COMPONENTS LinguistTools)
endif()

set(GLADLLM_PUBLIC_HEADERS
    gladllm/ArchiveExtractor.h
    gladllm/ByteSize.h
    gladllm/ChatExchange.h
    gladllm/CheckFailure.h
    gladllm/ConnectionConfig.h
    gladllm/ConnectionMode.h
    gladllm/ConnectionProbe.h
    gladllm/DownloadGroup.h
    gladllm/DownloadManager.h
    gladllm/DownloadTask.h
    gladllm/ExternalEndpointResolver.h
    gladllm/FileDigest.h
    gladllm/HardwareInfo.h
    gladllm/HostInfo.h
    gladllm/HttpClient.h
    gladllm/InstallLockGuard.h
    gladllm/InstallTransaction.h
    gladllm/InstalledBuildsModel.h
    gladllm/InstalledFilesModel.h
    gladllm/InstalledReconcile.h
    gladllm/InstalledState.h
    gladllm/KnownModels.h
    gladllm/LaunchParametersModel.h
    gladllm/LaunchProfile.h
    gladllm/LaunchProfileStore.h
    gladllm/LlamaClient.h
    gladllm/LlamaServerProcess.h
    gladllm/ManagedServerPool.h
    gladllm/MemoryEstimateReport.h
    gladllm/ModelCatalog.h
    gladllm/ModelDescriptor.h
    gladllm/ModelDescriptorJson.h
    gladllm/ModelInstaller.h
    gladllm/ModelInstallTransaction.h
    gladllm/ModelMemoryEstimator.h
    gladllm/ModelPreset.h
    gladllm/ModelPresetCatalog.h
    gladllm/ModelQuantModel.h
    gladllm/ModelRegistry.h
    gladllm/ModuleResources.h
    gladllm/OpenAiStream.h
    gladllm/ProcessGuard.h
    gladllm/ProfileStorage.h
    gladllm/ProfileStore.h
    gladllm/ReleaseAsset.h
    gladllm/ReleaseCatalog.h
    gladllm/RequestParametersModel.h
    gladllm/RequestProfile.h
    gladllm/RequestJournal.h
    gladllm/ResolvedConnection.h
    gladllm/RuntimeController.h
    gladllm/RuntimeError.h
    gladllm/RuntimeHost.h
    gladllm/RuntimeInstaller.h
    gladllm/RuntimeLocator.h
    gladllm/RuntimePaths.h
    gladllm/RuntimeSettings.h
    gladllm/RuntimeState.h
    gladllm/SecretProvider.h
    gladllm/SecretStore.h
    gladllm/ServerCapabilities.h
    gladllm/ServerDiagnostics.h
    gladllm/ServerLaunchConfig.h
    gladllm/ServerOwner.h
    gladllm/SingleInstanceGuard.h
    gladllm/StagedInstall.h
    gladllm/TaskRegistry.h
    gladllm/ThinkTagFilter.h
)

qt_add_library(gladllm STATIC
    ${GLADLLM_PUBLIC_HEADERS}
    gladllm/ArchiveExtractor.cpp
    gladllm/ByteSize.cpp
    gladllm/ConnectionProbe.cpp
    gladllm/DownloadGroup.cpp
    gladllm/DownloadManager.cpp
    gladllm/DownloadTask.cpp
    gladllm/ExternalEndpointResolver.cpp
    gladllm/FileDigest.cpp
    gladllm/HardwareInfo.cpp
    gladllm/HostInfo.cpp
    gladllm/HttpClient.cpp
    gladllm/InstallLockGuard.cpp
    gladllm/InstallTransaction.cpp
    gladllm/InstalledBuildsModel.cpp
    gladllm/InstalledFilesModel.cpp
    gladllm/InstalledReconcile.cpp
    gladllm/InstalledState.cpp
    gladllm/KnownModels.cpp
    gladllm/LaunchParametersModel.cpp
    gladllm/LaunchProfile.cpp
    gladllm/LaunchProfileStore.cpp
    gladllm/LlamaClient.cpp
    gladllm/LlamaServerProcess.cpp
    gladllm/ManagedServerPool.cpp
    gladllm/MemoryEstimateReport.cpp
    gladllm/ModelCatalog.cpp
    gladllm/ModelDescriptorJson.cpp
    gladllm/ModelInstaller.cpp
    gladllm/ModelInstallTransaction.cpp
    gladllm/ModelMemoryEstimator.cpp
    gladllm/ModelPreset.cpp
    gladllm/ModelPresetCatalog.cpp
    gladllm/ModelQuantModel.cpp
    gladllm/ModelRegistry.cpp
    gladllm/ModuleResources.cpp
    gladllm/OpenAiStream.cpp
    gladllm/ProfileStorage.cpp
    gladllm/ReleaseCatalog.cpp
    gladllm/RequestParametersModel.cpp
    gladllm/RequestProfile.cpp
    gladllm/RequestJournal.cpp
    gladllm/RuntimeController.cpp
    gladllm/RuntimeHost.cpp
    gladllm/RuntimeInstaller.cpp
    gladllm/RuntimeLocator.cpp
    gladllm/RuntimePaths.cpp
    gladllm/ServerCapabilities.cpp
    gladllm/ServerDiagnostics.cpp
    gladllm/ServerLaunchConfig.cpp
    gladllm/ServerOwner.cpp
    gladllm/SecretStore.cpp
    gladllm/SingleInstanceGuard.cpp
    gladllm/StagedInstall.cpp
    gladllm/TaskRegistry.cpp
    gladllm/ThinkTagFilter.cpp
)
add_library(GladLLM::gladllm ALIAS gladllm)
set_target_properties(gladllm PROPERTIES AUTOMOC ON)
target_compile_features(gladllm PUBLIC cxx_std_20)

if(GLADLLM_WITH_GUI)
    list(APPEND GLADLLM_PUBLIC_HEADERS
        gladllm/LogDocumentSync.h
        gladllm/RuntimeLog.h
    )
    target_sources(gladllm PRIVATE
        gladllm/LogDocumentSync.h
        gladllm/LogDocumentSync.cpp
        gladllm/RuntimeLog.h
        gladllm/RuntimeLog.cpp
    )
    target_link_libraries(gladllm PUBLIC Qt6::Gui)
    target_compile_definitions(gladllm PUBLIC GLADLLM_HAVE_GUI)
endif()

if(WIN32)
    target_sources(gladllm PRIVATE
        gladllm/ProcessGuard_win.cpp
        gladllm/HardwareInfo_win.cpp
    )
    if(GLADLLM_WITH_SECRETS)
        target_sources(gladllm PRIVATE gladllm/SecretStore_win.cpp)
        target_link_libraries(gladllm PRIVATE advapi32)
    else()
        target_sources(gladllm PRIVATE gladllm/SecretStore_stub.cpp)
    endif()
elseif(APPLE)
    target_sources(gladllm PRIVATE
        gladllm/ProcessGuard_mac.cpp
        gladllm/HardwareInfo_mac.mm
    )
    find_library(METAL_FRAMEWORK Metal REQUIRED)
    target_link_libraries(gladllm PRIVATE ${METAL_FRAMEWORK})
    if(GLADLLM_WITH_SECRETS)
        target_sources(gladllm PRIVATE gladllm/SecretStore_mac.cpp)
        find_library(SECURITY_FRAMEWORK Security REQUIRED)
        target_link_libraries(gladllm PRIVATE ${SECURITY_FRAMEWORK})
    else()
        target_sources(gladllm PRIVATE gladllm/SecretStore_stub.cpp)
    endif()
else()
    target_sources(gladllm PRIVATE
        gladllm/ProcessGuard_linux.cpp
        gladllm/HardwareInfo_linux.cpp
    )
    if(GLADLLM_WITH_SECRETS)
        if(NOT TARGET Qt6::DBus)
            find_package(Qt6 6.10 QUIET COMPONENTS DBus)
        endif()
        if(TARGET Qt6::DBus)
            target_sources(gladllm PRIVATE gladllm/SecretStore_linux.cpp)
            target_link_libraries(gladllm PRIVATE Qt6::DBus)
        else()
            target_sources(gladllm PRIVATE gladllm/SecretStore_stub.cpp)
        endif()
    else()
        target_sources(gladllm PRIVATE gladllm/SecretStore_stub.cpp)
    endif()
endif()

target_include_directories(gladllm PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(gladllm
    PUBLIC Qt6::Core Qt6::Network Qt6::Concurrent
    PRIVATE ZLIB::ZLIB
)

set(_gladllm_resource_targets "")
qt_add_resources(gladllm "gladllm_launch"
    PREFIX "/gladllm"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/resources"
    FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/serverLaunch.json"
    OUTPUT_TARGETS _gladllm_launch_targets
)
list(APPEND _gladllm_resource_targets ${_gladllm_launch_targets})

if(TARGET Qt6::lrelease)
    qt_add_lrelease(gladllm
        TS_FILES
            "${CMAKE_CURRENT_SOURCE_DIR}/i18n/gladllm_ru.ts"
        QM_FILES_OUTPUT_VARIABLE _gladllm_qm_files
    )
    qt_add_resources(gladllm "gladllm_translations"
        PREFIX "/gladllm/i18n"
        BASE "${CMAKE_CURRENT_BINARY_DIR}"
        FILES ${_gladllm_qm_files}
        OUTPUT_TARGETS _gladllm_translation_targets
    )
    list(APPEND _gladllm_resource_targets ${_gladllm_translation_targets})
    target_compile_definitions(gladllm PRIVATE GLADLLM_HAVE_TRANSLATIONS)
endif()

if(GLADLLM_WITH_QML)
    if(NOT TARGET Qt6::Qml)
        find_package(Qt6 6.10 REQUIRED COMPONENTS Qml)
    endif()
    qt_add_qml_module(gladllm_qml
        URI GladLLM.Qml
        VERSION 1.0
        STATIC
        OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/GladLLM/Qml"
        OUTPUT_TARGETS _gladllm_qml_resource_targets
        SOURCES
            gladllm/qml/GladLlmQmlTypes.h
    )
    add_library(GladLLM::qml ALIAS gladllm_qml)
    target_include_directories(gladllm_qml PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/gladllm/qml")
    target_link_libraries(gladllm_qml PUBLIC gladllm Qt6::Qml)
    set_target_properties(gladllm_qml PROPERTIES AUTOMOC ON)
endif()

if(GLADLLM_INSTALL)
    include(GNUInstallDirs)
    include(CMakePackageConfigHelpers)

    install(TARGETS gladllm ${_gladllm_resource_targets}
        EXPORT GladLLMTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        OBJECTS DESTINATION ${CMAKE_INSTALL_LIBDIR}/objects
    )
    if(GLADLLM_WITH_QML)
        install(TARGETS gladllm_qml gladllm_qmlplugin ${_gladllm_qml_resource_targets}
            EXPORT GladLLMTargets
            ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
            LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
            OBJECTS DESTINATION ${CMAKE_INSTALL_LIBDIR}/objects
        )
        install(FILES gladllm/qml/GladLlmQmlTypes.h
            DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/gladllm/qml
        )
    endif()
    install(FILES ${GLADLLM_PUBLIC_HEADERS}
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/gladllm
    )
    install(EXPORT GladLLMTargets
        FILE GladLLMTargets.cmake
        NAMESPACE GladLLM::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/GladLLM
    )
    configure_package_config_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/GladLLMConfig.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/GladLLMConfig.cmake"
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/GladLLM
    )
    write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/GladLLMConfigVersion.cmake"
        VERSION "${PROJECT_VERSION}"
        COMPATIBILITY SameMinorVersion
    )
    install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/GladLLMConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/GladLLMConfigVersion.cmake"
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/GladLLM
    )
endif()

if(GLADLLM_BUILD_TESTS)
    if(_gladllm_is_top_level)
        enable_testing()
    endif()
    add_subdirectory(tests)
endif()
