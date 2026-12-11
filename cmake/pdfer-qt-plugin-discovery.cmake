# Restrict discovery before Qt Gui scans every installed plugin package.
# qt_import_plugins(NO_DEFAULT) alone runs too late to prevent that scan.
option(PDFER_LIMIT_QT_PLUGINS "Load only the Windows desktop Qt plugin packages" ON)
if(WIN32 AND PDFER_LIMIT_QT_PLUGINS)
    find_package(Qt6 6.8 REQUIRED COMPONENTS Core)
    get_target_property(_pdfer_core_type Qt6::Core TYPE)
    if(_pdfer_core_type STREQUAL "STATIC_LIBRARY")
        get_filename_component(_pdfer_qt_packages "${Qt6Core_DIR}" DIRECTORY)
        set(_pdfer_gui_plugins "${_pdfer_qt_packages}/Qt6Gui/Qt6GuiPlugins.cmake")
        if(EXISTS "${_pdfer_gui_plugins}")
            file(READ "${_pdfer_gui_plugins}" _pdfer_plugin_dispatch)
            if(_pdfer_plugin_dispatch MATCHES "QT_SKIP_AUTO_PLUGIN_INCLUSION")
                set(QT_SKIP_AUTO_PLUGIN_INCLUSION ON)
                set(PDFER_EXPLICIT_WINDOWS_PLUGINS TRUE)
            endif()
        endif()
        if(NOT PDFER_EXPLICIT_WINDOWS_PLUGINS)
            message(WARNING "Qt plugin discovery guard unavailable; using the existing plugin setup")
        endif()
    endif()
endif()

function(pdfer_import_windows_plugins target)
    # Qt plugin configs live beside their module's config. Search only this kit.
    set(_plugins "")
    foreach(_name QWindowsIntegrationPlugin QOffscreenIntegrationPlugin
            QMinimalIntegrationPlugin QModernWindowsStylePlugin QWindowsVistaStylePlugin
            QICOPlugin QJpegPlugin QGifPlugin QSvgPlugin QSvgIconPlugin
            QTiffPlugin QWebpPlugin QPdfPlugin QSchannelBackendPlugin)
        if(NOT TARGET Qt6::${_name})
            find_package(Qt6${_name} QUIET CONFIG
                PATHS "${Qt6Gui_DIR}" "${Qt6Widgets_DIR}" "${Qt6Network_DIR}"
                NO_DEFAULT_PATH)
        endif()
        if(TARGET Qt6::${_name})
            list(APPEND _plugins Qt6::${_name})
        elseif(_name MATCHES "^(QWindowsIntegrationPlugin|QICOPlugin|QJpegPlugin|QPdfPlugin)$")
            message(FATAL_ERROR "Required desktop Qt plugin missing: ${_name}")
        endif()
    endforeach()
    qt_import_plugins(${target} NO_DEFAULT INCLUDE ${_plugins})

    # 本套静态 Qt 的插件目标没有把 *_init（Q_IMPORT_PLUGIN）对象库传给使用方，
    # 只调用 qt_import_plugins 时平台插件不会被注册，QApplication 启动即中止。
    # 这里显式链接插件库及其初始化对象库。
    foreach(_plugin IN LISTS _plugins)
        target_link_libraries(${target} PRIVATE ${_plugin})
        if(TARGET ${_plugin}_init)
            target_link_libraries(${target} PRIVATE ${_plugin}_init)
        endif()
    endforeach()

    target_link_libraries(${target} PRIVATE dwmapi)
endfunction()
