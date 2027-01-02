cmake_minimum_required(VERSION 3.20)

project(Throne VERSION 0.1)

set(CMAKE_INCLUDE_CURRENT_DIR ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    # The release builds are RelWithDebInfo, for which CMake inlines less (/Ob1) than for Release.
    foreach (lang C CXX)
        string(REPLACE "/Zi" "/Z7" CMAKE_${lang}_FLAGS_RELWITHDEBINFO "${CMAKE_${lang}_FLAGS_RELWITHDEBINFO}")
        string(REPLACE "/Ob1" "/Ob2" CMAKE_${lang}_FLAGS_RELWITHDEBINFO "${CMAKE_${lang}_FLAGS_RELWITHDEBINFO}")
    endforeach ()
endif()

#### Dead code stripping ####
# link.exe disables /OPT:REF and /OPT:ICF whenever /DEBUG is passed.
if (MSVC)
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/Zc:inline>)
    add_link_options(
            $<$<NOT:$<CONFIG:Debug>>:/INCREMENTAL:NO>
            $<$<NOT:$<CONFIG:Debug>>:/OPT:REF>
            $<$<NOT:$<CONFIG:Debug>>:/OPT:ICF>
    )
else ()
    add_compile_options(-ffunction-sections -fdata-sections)
    if (APPLE)
        add_link_options(-Wl,-dead_strip)
    else ()
        add_link_options(-Wl,--gc-sections)
    endif ()
endif ()

if (UNIX AND NOT APPLE)
    set(QT_DBUS_COMPONENT DBus)
    set(QT_DBUS_LIBRARY Qt6::DBus)
endif ()

find_package(Qt6 REQUIRED COMPONENTS Widgets Network LinguistTools ${QT_DBUS_COMPONENT})

include("cmake/nkr.cmake")

#### Platform Variables ####
if (APPLE)
    include("cmake/macos/macos.cmake")
elseif (WIN32)
    include("cmake/windows/windows.cmake")
else ()
    include("cmake/linux/linux.cmake")
endif ()

#### For Dumps ####
if (NOT MSVC)
    add_compile_options(-fno-omit-frame-pointer)
endif()

# Qt drops file/line from QMessageLogContext in non-debug builds without this.
add_compile_definitions(QT_MESSAGELOGCONTEXT)

#### default prefix path ####

message("[CMAKE_PREFIX_PATH] ${CMAKE_PREFIX_PATH}")

# for some cross toolchain
list(APPEND CMAKE_FIND_ROOT_PATH ${CMAKE_PREFIX_PATH})
message("[CMAKE_FIND_ROOT_PATH] ${CMAKE_FIND_ROOT_PATH}")

# Must precede every add_subdirectory/add_library below.
set(BUILD_SHARED_LIBS OFF)

include("cmake/print.cmake")

find_package(Threads)

if (NKR_PACKAGE OR NKR_PACKAGE_MACOS)
    nkr_add_compile_definitions(NKR_CPP_USE_APPDATA)
endif ()

# Distro packaging hooks: a core reached through a PATH wrapper, and prefixes the app cannot chmod itself.
if (NKR_CORE_IN_PATH)
    nkr_add_compile_definitions(NKR_CORE_IN_PATH)
endif ()
if (NKR_ELEVATION_HINT)
    nkr_add_compile_definitions(NKR_ELEVATION_HINT="${NKR_ELEVATION_HINT}")
endif ()
if (NKR_DESKTOP_EXEC)
    nkr_add_compile_definitions(NKR_DESKTOP_EXEC="${NKR_DESKTOP_EXEC}")
endif ()

include("cmake/myproto.cmake")
list(APPEND NKR_EXTERNAL_TARGETS myproto)

# Sources
set(PROJECT_SOURCES
        ${PLATFORM_SOURCES}

        src/main.cpp
        src/global/Configs.cpp
        src/global/Utils.cpp
        include/global/LogBuffer.hpp
        src/global/LogBuffer.cpp
        include/global/Validation.hpp
        src/global/Validation.cpp
        include/global/Logger.hpp
        src/global/Logger.cpp
        include/global/BuildStamp.hpp
        src/global/BuildStamp.cpp
        include/global/PeriodicRunner.hpp
        src/global/PeriodicRunner.cpp
        src/global/HTTPRequestHelper.cpp
        src/global/DeviceDetailsHelper.cpp
        src/global/CountryHelper.cpp
        include/global/ExitLookup.hpp
        src/global/ExitLookup.cpp
        include/global/LocalNetwork.hpp
        src/global/LocalNetwork.cpp
        include/global/OTP.hpp
        src/global/OTP.cpp
        include/global/OtpPlaceholder.hpp
        src/global/OtpPlaceholder.cpp
        include/global/VpnCredentialOverride.hpp
        src/global/VpnCredentialOverride.cpp
        include/global/RunningProfiles.hpp
        src/global/RunningProfiles.cpp
        include/global/Notice.hpp
        src/global/Notice.cpp

        3rdparty/qrcodegen.cpp
        3rdparty/QtExtKeySequenceEdit.cpp
        3rdparty/QrDecoder.cpp

        3rdparty/qv2ray/v2/ui/LogHighlighter.cpp
        3rdparty/qv2ray/v2/ui/QvAutoCompleteTextEdit.cpp

        3rdparty/quirc/decode.c
        3rdparty/quirc/identify.c
        3rdparty/quirc/quirc.c
        3rdparty/quirc/version_db.c

        3rdparty/monocypher/monocypher.c
        3rdparty/monocypher/monocypher.h

        3rdparty/SQLiteCpp/src/Backup.cpp
        3rdparty/SQLiteCpp/src/Column.cpp
        3rdparty/SQLiteCpp/src/Database.cpp
        3rdparty/SQLiteCpp/src/Exception.cpp
        3rdparty/SQLiteCpp/src/Savepoint.cpp
        3rdparty/SQLiteCpp/src/sqlite3.c
        3rdparty/SQLiteCpp/src/Statement.cpp
        3rdparty/SQLiteCpp/src/Transaction.cpp

        src/api/RPC.cpp
        include/api/DataStream.h
        src/api/DataStream.cpp
        include/api/remote/Protocol.hpp
        src/api/remote/Protocol.cpp
        include/api/remote/Message.hpp
        src/api/remote/Message.cpp
        include/api/remote/Server.hpp
        src/api/remote/Server.cpp
        src/api/remote/Config.cpp
        include/api/remote/Overlay.hpp
        include/api/remote/Router.hpp
        src/api/remote/Router.cpp
        src/api/remote/RouterTests.cpp
        src/api/remote/RouterManage.cpp
        src/api/remote/RouterBackup.cpp
        src/api/remote/RouterFeeds.cpp
        src/api/remote/RouterProfileConfig.cpp
        src/api/remote/RouterRoutes.cpp
        src/api/remote/RouterConnections.cpp
        src/api/remote/RouterWarp.cpp

        src/stats/traffic/TrafficLooper.cpp
        include/stats/traffic/TrafficLine.hpp
        include/stats/StatsSink.hpp
        include/stats/traffic/TrafficStatsManager.hpp
        src/stats/traffic/TrafficStatsManager.cpp

        include/configs/sub/GroupUpdater.hpp
        src/configs/sub/GroupUpdater.cpp
        include/configs/sub/SubscriptionScan.hpp
        include/configs/sub/SubscriptionParser.hpp
        src/configs/sub/SubscriptionParser.cpp
        include/configs/sub/ImportReport.hpp
        src/configs/sub/ImportReport.cpp
        include/configs/ParseDiagnostics.h
        src/configs/ParseDiagnostics.cpp
        include/configs/ProcessRules.h
        src/configs/ProcessRules.cpp
        include/configs/sub/SubscriptionReconcile.hpp
        src/configs/sub/SubscriptionReconcile.cpp
        include/configs/sub/SubscriptionFilter.hpp
        src/configs/sub/SubscriptionFilter.cpp
        include/configs/sub/RouteUpdater.hpp
        src/configs/sub/RouteUpdater.cpp
        src/configs/sub/clash.cpp
        include/configs/sub/vpnFileImport.hpp
        src/configs/sub/vpnFileImport.cpp

        include/sys/Process.hpp
        src/sys/Process.cpp

        include/sys/KillSwitch.hpp
        src/sys/KillSwitch.cpp

        include/sys/ProcessMetrics.hpp
        src/sys/ProcessMetrics.cpp

        include/sys/CoreDiagnostics.hpp
        src/sys/CoreDiagnostics.cpp

        include/sys/UrlScheme.hpp
        src/sys/UrlScheme.cpp

        include/sys/SystemProxy.hpp

        include/sys/GlobalHotkeys.hpp
        include/sys/GlobalHotkeyBackend.hpp
        src/sys/GlobalHotkeys.cpp

        include/ui/setting/ThemeManager.hpp
        src/ui/setting/ThemeManager.cpp
        include/ui/setting/ThroneLook.hpp
        src/ui/setting/ThroneLook.cpp
        include/ui/setting/ThroneMenuChrome.hpp
        src/ui/setting/ThroneMenuChrome.cpp
        include/ui/setting/ThroneStyle.hpp
        src/ui/setting/ThroneStyle.cpp
        src/ui/setting/Icon.cpp

        src/ui/mainWindow/mainwindow_setup.cpp
        src/ui/mainWindow/mainwindow_events.cpp
        src/ui/mainWindow/mainwindow_groups.cpp
        src/ui/mainWindow/mainwindow_view.cpp
        src/ui/mainWindow/mainwindow_connections.cpp
        src/ui/mainWindow/mainwindow_profiles.cpp
        src/ui/mainWindow/mainwindow_deeplink.cpp
        src/ui/mainWindow/mainwindow_system.cpp
        src/ui/mainWindow/mainwindow_log.cpp
        src/ui/mainWindow/mainwindow_icons.cpp
        src/ui/mainWindow/mainwindow_menus.cpp
        src/ui/mainWindow/mainwindow_hotkeys.cpp
        src/ui/mainWindow/mainwindow_palette.cpp
        src/ui/mainWindow/mainwindow_profile_lifecycle.cpp
        src/ui/mainWindow/mainwindow_scanner.cpp
        src/ui/mainWindow/mainwindow_engine_control.cpp
        src/ui/mainWindow/mainwindow_policy.cpp
        include/ui/mainWindow/MainWindowInternal.h
        include/ui/mainwindow.h
        include/ui/mainwindow.ui
        include/ui/widget/StartStopButton.hpp
        src/ui/widget/StartStopButton.cpp
        include/ui/widget/TrayIcon.hpp
        src/ui/widget/TrayIcon.cpp
        include/ui/widget/TrayPopupFrame.hpp
        src/ui/widget/TrayPopupFrame.cpp
        include/ui/widget/TrayProfileSelector.hpp
        src/ui/widget/TrayProfileSelector.cpp
        include/ui/widget/TrayOtpCodes.hpp
        src/ui/widget/TrayOtpCodes.cpp
        include/ui/widget/SubscriptionInfoCard.hpp
        src/ui/widget/SubscriptionInfoCard.cpp
        include/ui/widget/SeriesBuffer.h
        src/ui/widget/SeriesBuffer.cpp
        include/ui/widget/LiveChart.h
        src/ui/widget/LiveChart.cpp
        include/ui/widget/MuxSettingsWidget.h
        src/ui/widget/MuxSettingsWidget.cpp
        include/ui/widget/ResolverSourceWidget.h
        src/ui/widget/ResolverSourceWidget.cpp
        include/ui/widget/DisclosureButton.hpp
        src/ui/widget/DisclosureButton.cpp
        include/ui/widget/ElidingLabel.hpp
        src/ui/widget/ElidingLabel.cpp
        include/ui/widget/DataView.hpp
        src/ui/widget/DataView.cpp
        include/ui/widget/BusySpinner.hpp
        src/ui/widget/BusySpinner.cpp
        include/ui/widget/DnsAddressCompleter.h
        src/ui/widget/DnsAddressCompleter.cpp
        include/ui/widget/DnsServerListEdit.h
        src/ui/widget/DnsServerListEdit.cpp
        include/ui/widget/json/JsonTree.h
        src/ui/widget/json/JsonTree.cpp
        include/ui/widget/json/JsonValidator.h
        include/ui/widget/json/JsonSchemaValidator.h
        src/ui/widget/json/JsonSchemaValidator.cpp
        include/ui/widget/json/SchemaStore.h
        src/ui/widget/json/SchemaStore.cpp
        include/ui/widget/json/JsonCodeEdit.h
        src/ui/widget/json/JsonCodeEdit.cpp
        include/ui/widget/json/JsonIssueList.h
        src/ui/widget/json/JsonIssueList.cpp
        include/ui/widget/json/JsonEditorDialog.h
        src/ui/widget/json/JsonEditorDialog.cpp
        include/ui/utils/DataViewContent.h
        include/ui/utils/DataViewGenerator.h
        src/ui/utils/DataViewGenerator.cpp
        include/ui/utils/LatencyGrade.h
        include/ui/utils/ProfilesTableModel.h
        src/ui/utils/ProfilesTableModel.cpp
        include/ui/utils/ProfilesFilterProxyModel.h
        src/ui/utils/ProfilesFilterProxyModel.cpp
        include/ui/utils/ProfilesTableView.h
        src/ui/utils/ProfilesTableView.cpp
        include/ui/utils/ProfilesTableVerticalHeader.h
        src/ui/utils/ProfilesTableVerticalHeader.cpp
        include/ui/utils/ProfilesTableMotion.h
        src/ui/utils/ProfilesTableMotion.cpp
        include/ui/utils/MotionPrefs.h
        src/ui/utils/MotionPrefs.cpp
        include/ui/utils/ServiceCheckHtml.h
        src/ui/utils/ServiceCheckHtml.cpp
        include/ui/utils/ServiceIcons.h
        src/ui/utils/ServiceIcons.cpp
        include/ui/setting/ServiceCheckSelector.h
        src/ui/setting/ServiceCheckSelector.cpp
        include/ui/utils/ProfilesTableFilterHeader.h
        include/ui/utils/ConnectionsFilterHeader.h
        include/ui/utils/HeaderSortArrow.h
        include/ui/utils/ItemViewFit.h
        include/ui/utils/ConnectionCloseDelegate.h
        src/ui/utils/ConnectionCloseDelegate.cpp
        include/ui/utils/ConnectionsTreeModel.h
        src/ui/utils/ConnectionsTreeModel.cpp
        include/ui/utils/ProcessIcon.h
        src/ui/utils/ProcessIcon.cpp
        include/ui/utils/ConnectionsTreeFilterProxyModel.h
        src/ui/utils/ConnectionsTreeFilterProxyModel.cpp
        include/ui/utils/ScreenQrScanner.h
        src/ui/utils/ScreenQrScanner.cpp
        include/ui/utils/NoWheelComboBox.h
        include/ui/utils/MenuStayOpen.h
        include/ui/utils/MyPlainTextEdit.h
        include/ui/utils/GuiUtils.hpp
        src/ui/utils/GuiUtils.cpp
        include/ui/utils/SearchListPopup.h
        src/ui/utils/SearchListPopup.cpp
        include/ui/utils/PemDialog.h
        src/ui/utils/PemDialog.cpp
        include/ui/utils/Disclosure.hpp
        include/ui/utils/ValidationForm.h
        src/ui/utils/ValidationForm.cpp
        include/ui/utils/CommandPalette.h
        src/ui/utils/CommandPalette.cpp
        include/ui/utils/SettingsIndex.h
        src/ui/utils/SettingsIndex.cpp
        include/ui/utils/ThemedIcon.hpp
        src/ui/utils/ThemedIcon.cpp

        include/ui/profile/dialog_edit_profile.h
        src/ui/profile/dialog_edit_profile.cpp
        src/ui/profile/dialog_edit_profile_singbox.cpp
        src/ui/profile/dialog_edit_profile_xray.cpp
        src/ui/profile/dialog_edit_profile_xhttp.cpp
        src/ui/profile/dialog_edit_profile_xdrive.cpp
        src/ui/profile/dialog_edit_profile_kcp.cpp
        include/ui/profile/dialog_edit_profile.ui
        include/ui/group/dialog_edit_group.h
        src/ui/group/dialog_edit_group.cpp
        include/ui/group/dialog_edit_group.ui
        include/ui/group/dialog_edit_group_advanced.h
        src/ui/group/dialog_edit_group_advanced.cpp
        include/ui/group/dialog_edit_group_advanced.ui

        include/ui/profile/edit_chain.h
        src/ui/profile/edit_chain.cpp
        include/ui/profile/edit_chain.ui
        include/ui/profile/edit_autoselector.h
        src/ui/profile/edit_autoselector.cpp
        include/ui/profile/edit_autoselector.ui
        include/ui/profile/edit_shadowsocks.h
        src/ui/profile/edit_shadowsocks.cpp
        include/ui/profile/edit_shadowsocks.ui
        include/ui/profile/edit_vmess.h
        src/ui/profile/edit_vmess.cpp
        include/ui/profile/edit_vmess.ui
        include/ui/profile/edit_vless.h
        src/ui/profile/edit_vless.cpp
        include/ui/profile/edit_vless.ui
        include/ui/profile/edit_anytls.h
        src/ui/profile/edit_anytls.cpp
        include/ui/profile/edit_anytls.ui
        include/ui/profile/edit_mieru.h
        src/ui/profile/edit_mieru.cpp
        include/ui/profile/edit_mieru.ui
        include/ui/profile/edit_snell.h
        src/ui/profile/edit_snell.cpp
        include/ui/profile/edit_snell.ui
        include/ui/profile/edit_sudoku.h
        src/ui/profile/edit_sudoku.cpp
        include/ui/profile/edit_sudoku.ui
        include/ui/profile/edit_netbird.h
        src/ui/profile/edit_netbird.cpp
        include/ui/profile/edit_netbird.ui
        include/ui/profile/edit_tailscale.h
        src/ui/profile/edit_tailscale.cpp
        include/ui/profile/edit_tailscale.ui
        include/ui/profile/edit_trojan.h
        src/ui/profile/edit_trojan.cpp
        include/ui/profile/edit_trojan.ui
        include/ui/profile/edit_http.h
        src/ui/profile/edit_http.cpp
        include/ui/profile/edit_http.ui
        include/ui/profile/edit_socks.h
        src/ui/profile/edit_socks.cpp
        include/ui/profile/edit_socks.ui
        include/ui/profile/edit_hysteria.h
        src/ui/profile/edit_hysteria.cpp
        include/ui/profile/edit_hysteria.ui
        include/ui/profile/edit_hysteria_realm.h
        src/ui/profile/edit_hysteria_realm.cpp
        include/ui/profile/edit_hysteria_realm.ui
        include/ui/profile/edit_tuic.h
        src/ui/profile/edit_tuic.cpp
        include/ui/profile/edit_tuic.ui
        include/ui/profile/edit_trusttunnel.h
        src/ui/profile/edit_trusttunnel.cpp
        include/ui/profile/edit_trusttunnel.ui
        include/ui/profile/edit_shadowtls.h
        src/ui/profile/edit_shadowtls.cpp
        include/ui/profile/edit_shadowtls.ui
        include/ui/profile/edit_naive.h
        src/ui/profile/edit_naive.cpp
        include/ui/profile/edit_naive.ui

        include/ui/profile/edit_custom.h
        src/ui/profile/edit_custom.cpp
        include/ui/profile/edit_custom.ui

        include/ui/profile/edit_extra_core.h
        src/ui/profile/edit_extra_core.cpp
        include/ui/profile/edit_extra_core.ui

        include/ui/profile/edit_wireguard.h
        src/ui/profile/edit_wireguard.cpp
        include/ui/profile/edit_wireguard.ui

        include/ui/profile/edit_wireguard_amnezia.h
        src/ui/profile/edit_wireguard_amnezia.cpp
        include/ui/profile/edit_wireguard_amnezia.ui

        include/ui/profile/HandshakePicker.h
        src/ui/profile/HandshakePicker.cpp

        include/ui/profile/edit_masque.h
        src/ui/profile/edit_masque.cpp
        include/ui/profile/edit_masque.ui

        include/ui/profile/edit_masque_client.h
        src/ui/profile/edit_masque_client.cpp
        include/ui/profile/edit_masque_client.ui

        include/ui/profile/editor_table_utils.h

        include/ui/profile/edit_openvpn.h
        src/ui/profile/edit_openvpn.cpp
        include/ui/profile/edit_openvpn.ui

        include/ui/profile/edit_openconnect.h
        src/ui/profile/edit_openconnect.cpp
        include/ui/profile/edit_openconnect.ui

        include/ui/profile/edit_openconnect_advanced.h
        src/ui/profile/edit_openconnect_advanced.cpp
        include/ui/profile/edit_openconnect_advanced.ui

        include/ui/profile/edit_ikev2.h
        src/ui/profile/edit_ikev2.cpp
        include/ui/profile/edit_ikev2.ui

        include/ui/profile/edit_ikev2_advanced.h
        src/ui/profile/edit_ikev2_advanced.cpp
        include/ui/profile/edit_ikev2_advanced.ui

        include/ui/profile/edit_sstp.h
        src/ui/profile/edit_sstp.cpp
        include/ui/profile/edit_sstp.ui

        include/ui/profile/edit_sstp_advanced.h
        src/ui/profile/edit_sstp_advanced.cpp
        include/ui/profile/edit_sstp_advanced.ui

        include/ui/profile/dialog_vpn_auth.h
        src/ui/profile/dialog_vpn_auth.cpp
        include/ui/profile/dialog_vpn_auth.ui

        src/ui/setting/dialog_basic_settings.cpp
        include/ui/setting/dialog_basic_settings.h
        include/ui/setting/dialog_basic_settings.ui

        src/ui/setting/DiagnosticsTab.cpp
        include/ui/setting/DiagnosticsTab.h
        include/ui/setting/DiagnosticsTab.ui

        src/ui/group/dialog_manage_groups.cpp
        include/ui/group/dialog_manage_groups.h
        include/ui/group/dialog_manage_groups.ui

        src/ui/setting/dialog_manage_routes.cpp
        include/ui/setting/dialog_manage_routes.h
        include/ui/setting/dialog_manage_routes.ui

        src/ui/setting/dialog_vpn_settings.cpp
        include/ui/setting/dialog_vpn_settings.h
        include/ui/setting/dialog_vpn_settings.ui

        src/ui/setting/dialog_preset_settings.cpp
        include/ui/setting/dialog_preset_settings.h
        include/ui/setting/dialog_preset_settings.ui

        src/ui/setting/dialog_otp_manager.cpp
        include/ui/setting/dialog_otp_manager.h
        include/ui/setting/dialog_otp_manager.ui

        src/ui/setting/dialog_edit_otp.cpp
        include/ui/setting/dialog_edit_otp.h
        include/ui/setting/dialog_edit_otp.ui

        src/ui/setting/OtpItem.cpp
        include/ui/setting/OtpItem.h
        include/ui/setting/OtpItem.ui

        include/ui/utils/ReorderListWidget.h
        src/ui/utils/ReorderListWidget.cpp

        src/ui/scanner/ScannerUi.cpp
        include/ui/scanner/ScannerUi.h
        src/ui/scanner/dialog_scan_instance.cpp
        include/ui/scanner/dialog_scan_instance.h
        include/ui/scanner/dialog_scan_instance.ui
        src/ui/scanner/IpEntriesModel.cpp
        include/ui/scanner/IpEntriesModel.h
        src/ui/scanner/dialog_ip_lists.cpp
        include/ui/scanner/dialog_ip_lists.h
        include/ui/scanner/dialog_ip_lists.ui
        src/ui/scanner/IpListItem.cpp
        include/ui/scanner/IpListItem.h
        src/ui/scanner/dialog_edit_ip_list.cpp
        include/ui/scanner/dialog_edit_ip_list.h
        include/ui/scanner/dialog_edit_ip_list.ui
        src/ui/scanner/dialog_warp_finder.cpp
        include/ui/scanner/dialog_warp_finder.h

        include/scanner/IpListParse.h
        src/scanner/IpListParse.cpp
        include/scanner/WarpPresets.h
        include/scanner/DefaultIpLists.h
        src/scanner/DefaultIpLists.cpp
        include/scanner/ScanProfiles.h
        src/scanner/ScanProfiles.cpp
        include/scanner/IpListUpdater.h
        src/scanner/IpListUpdater.cpp
        include/scanner/ScanManager.h
        src/scanner/ScanManager.cpp
        include/scanner/ScanWorker.h
        src/scanner/ScanWorker.cpp
        include/scanner/WarpWorker.h
        src/scanner/WarpWorker.cpp

        src/ui/stats/dialog_traffic_stats.cpp
        include/ui/stats/dialog_traffic_stats.h
        include/ui/stats/dialog_traffic_stats.ui
        src/ui/stats/TrafficChartWidget.cpp
        include/ui/stats/TrafficChartWidget.h

        src/ui/stats/RuntimeStatsWidget.cpp
        include/ui/stats/RuntimeStatsWidget.h
        include/ui/stats/RuntimeStatsWidget.ui
        src/ui/stats/dialog_endpoint_details.cpp
        include/ui/stats/dialog_endpoint_details.h
        include/ui/stats/dialog_endpoint_details.ui

        src/ui/setting/dialog_integration.cpp
        include/ui/setting/dialog_integration.h
        include/ui/setting/dialog_integration.ui

        src/ui/profile/ProxyItem.cpp
        include/ui/profile/ProxyItem.h
        include/ui/profile/ProxyItem.ui
        src/ui/group/GroupItem.cpp
        include/ui/group/GroupItem.h
        include/ui/group/GroupItem.ui
        src/ui/setting/RouteItem.cpp
        include/ui/setting/RouteItem.h
        include/ui/setting/RouteItem.ui
        src/ui/setting/route/RouteEditorCommon.cpp
        include/ui/setting/route/RouteEditorCommon.h
        src/ui/setting/route/RouteEditorWidgets.cpp
        include/ui/setting/route/RouteEditorWidgets.h
        src/ui/setting/route/RouteRulesPage.cpp
        include/ui/setting/route/RouteRulesPage.h
        src/ui/setting/route/RouteRuleList.cpp
        include/ui/setting/route/RouteRuleList.h
        src/ui/setting/route/RouteRuleEditor.cpp
        include/ui/setting/route/RouteRuleEditor.h
        src/ui/setting/route/RouteThenPicker.cpp
        include/ui/setting/route/RouteThenPicker.h
        src/ui/setting/route/RouteQuickLists.cpp
        include/ui/setting/route/RouteQuickLists.h
        src/ui/setting/route/RouteQuickListsPage.cpp
        include/ui/setting/route/RouteQuickListsPage.h
        src/ui/setting/route/RouteEndpointPanel.cpp
        include/ui/setting/route/RouteEndpointPanel.h

        src/ui/setting/RawRouteItem.cpp
        include/ui/setting/RawRouteItem.h
        src/ui/setting/RouteDnsEditor.cpp
        include/ui/setting/RouteDnsEditor.h
        src/ui/setting/ProcessPicker.cpp
        include/ui/setting/ProcessPicker.h
        src/ui/setting/dialog_rule_tester.cpp
        include/ui/setting/dialog_rule_tester.h
        src/ui/setting/dialog_compound_test.cpp
        include/ui/setting/dialog_compound_test.h

        res/Throne.qrc
        ${QV2RAY_RC}
        res/darkstyle.qrc
        res/theme/feiyangqingyun/qss.qrc
        src/ui/profile/edit_ssh.cpp
        include/ui/profile/edit_ssh.h
        include/ui/profile/edit_ssh.ui
        src/ui/profile/edit_dnstt.cpp
        include/ui/profile/edit_dnstt.h
        include/ui/profile/edit_dnstt.ui
        src/ui/profile/edit_masterdns.cpp
        include/ui/profile/edit_masterdns.h
        include/ui/profile/edit_masterdns.ui
        include/stats/connections/connectionLister.hpp
        src/stats/connectionLister/connectionLister.cpp
        include/sys/windows/eventHandler.h
        include/configs/baseConfig.h
        include/configs/common/DialFields.h
        include/configs/common/QUICFields.h
        include/configs/common/TLS.h
        include/configs/common/multiplex.h
        include/configs/common/transport.h
        include/configs/common/Outbound.h
        include/configs/common/OutboundFactory.h
        include/configs/common/Protocols.h

        # common impl
        src/configs/common/DialFields.cpp
        src/configs/common/QUICFields.cpp
        src/configs/common/TLS.cpp
        src/configs/common/multiplex.cpp
        src/configs/common/transport.cpp
        src/configs/common/Outbound.cpp
        src/configs/common/Protocols.cpp
        include/configs/common/ResolverSource.h
        src/configs/common/ResolverSource.cpp
        include/configs/common/DnsTunnel.h
        src/configs/common/DnsTunnel.cpp
        include/configs/common/Pem.h
        src/configs/common/Pem.cpp
        include/configs/outbounds/socks.h
        include/configs/outbounds/http.h
        include/configs/outbounds/shadowsocks.h
        include/configs/outbounds/vmess.h
        include/configs/outbounds/trojan.h
        include/configs/outbounds/hysteria.h
        include/configs/outbounds/vless.h
        include/configs/outbounds/tuic.h
        include/configs/outbounds/trusttunnel.h
        include/configs/outbounds/naive.h
        include/configs/outbounds/shadowtls.h
        include/configs/outbounds/anyTLS.h
        include/configs/outbounds/mieru.h
        include/configs/outbounds/snell.h
        include/configs/outbounds/sudoku.h
        include/configs/outbounds/ssh.h
        
        # outbounds impl
        src/configs/outbounds/anyTLS.cpp
        src/configs/outbounds/mieru.cpp
        src/configs/outbounds/snell.cpp
        src/configs/outbounds/sudoku.cpp
        src/configs/outbounds/http.cpp
        src/configs/outbounds/hysteria.cpp
        src/configs/outbounds/shadowsocks.cpp
        src/configs/outbounds/socks.cpp
        src/configs/outbounds/ssh.cpp
        src/configs/outbounds/tailscale.cpp
        src/configs/outbounds/trojan.cpp
        src/configs/outbounds/tuic.cpp
        src/configs/outbounds/trusttunnel.cpp
        src/configs/outbounds/naive.cpp
        src/configs/outbounds/shadowtls.cpp
        src/configs/outbounds/vless.cpp
        src/configs/outbounds/vmess.cpp
        src/configs/outbounds/wireguard.cpp
        include/configs/outbounds/masque.h
        src/configs/outbounds/masque.cpp
        include/configs/outbounds/masqueClient.h
        src/configs/outbounds/masqueClient.cpp
        include/configs/outbounds/openvpn.h
        src/configs/outbounds/openvpn.cpp
        include/configs/outbounds/openconnect.h
        src/configs/outbounds/openconnect.cpp
        include/configs/outbounds/ikev2.h
        src/configs/outbounds/ikev2.cpp
        include/configs/outbounds/sstp.h
        src/configs/outbounds/sstp.cpp
        include/configs/outbounds/netbird.h
        src/configs/outbounds/netbird.cpp
        include/configs/common/NodeState.h
        src/configs/common/NodeState.cpp
        include/configs/outbounds/dnstt.h
        src/configs/outbounds/dnstt.cpp
        include/configs/outbounds/masterdns.h
        src/configs/outbounds/masterdns.cpp
        src/configs/outbounds/custom.cpp
        include/configs/generate.h
        include/configs/ConfigBuild.h
        include/configs/DnsAddress.h
        include/configs/EndpointOverride.h
        include/configs/RuleSetMirror.h
        include/configs/Warp.h
        include/configs/generate_internal.h
        src/configs/generate.cpp
        src/configs/generate_profiles.cpp
        src/configs/generate_plan.cpp
        src/configs/generate_dns.cpp
        src/configs/generate_chain.cpp
        src/configs/generate_outbounds.cpp
        src/configs/generate_route.cpp
        src/configs/generate_xray.cpp
        src/configs/generate_test.cpp
        include/configs/common/utils.h
        src/configs/common/utils.cpp
        include/configs/outbounds/custom.h
        include/configs/outbounds/chain.h
        include/configs/outbounds/autoselector.h
        src/configs/outbounds/autoselector.cpp
        include/configs/AutoSelectorPlan.h
        src/configs/AutoSelectorPlan.cpp
        include/configs/HopPath.h
        src/configs/HopPath.cpp
        include/stats/autoselector/AutoSelectorMonitor.hpp
        src/stats/autoselector/AutoSelectorMonitor.cpp
        include/ui/stats/dialog_auto_selector.h
        src/ui/stats/dialog_auto_selector.cpp
        include/configs/outbounds/extracore.h
        include/ui/profile/edit_advanced.h
        src/ui/profile/edit_advanced.cpp
        include/ui/profile/edit_advanced.ui
        include/configs/common/xrayStreamSetting.h
        include/configs/outbounds/xrayVless.h
        include/configs/common/xrayMultiplex.h
        src/configs/common/xrayMultiplex.cpp
        src/configs/common/xrayStreamSetting.cpp
        src/configs/outbounds/xrayVless.cpp
        include/ui/profile/edit_xrayvless.h
        src/ui/profile/edit_xrayvless.cpp
        include/ui/profile/edit_xrayvless.ui
        include/ui/profile/edit_direct.h
        include/ui/profile/edit_direct.ui
        src/ui/profile/edit_direct.cpp

        include/database/Database.h
        include/database/EntityTable.h
        src/database/Database.cpp
        include/database/ProfilesRepo.h
        include/database/GroupsRepo.h
        include/database/RoutesRepo.h
        include/database/OtpProfilesRepo.h
        include/database/IpListsRepo.h
        include/database/IpScansRepo.h
        include/database/SettingsRepo.h
        include/database/TrafficStatsRepo.h
        include/database/MarkersRepo.h

        include/database/entities/Profile.h
        include/database/entities/Group.h
        include/database/entities/GroupSort.h
        include/database/entities/RouteProfile.h
        include/database/entities/RouteRule.h
        include/database/entities/OtpProfile.h
        include/database/entities/IpList.h
        include/database/entities/IpScan.h
        include/database/entities/EndpointSource.h

        src/database/entities/Profile.cpp
        src/database/entities/Group.cpp
        src/database/entities/RouteProfile.cpp
        src/database/entities/RouteRule.cpp
        src/database/entities/OtpProfile.cpp
        src/database/entities/IpScan.cpp
        src/database/entities/EndpointSource.cpp

        src/database/ProfilesRepo.cpp
        src/database/GroupsRepo.cpp
        src/database/RoutesRepo.cpp
        src/database/OtpProfilesRepo.cpp
        src/database/IpListsRepo.cpp
        src/database/IpScansRepo.cpp
        src/database/TrafficStatsRepo.cpp
        src/database/MarkersRepo.cpp

        include/database/DatabaseManager.h
        src/database/DatabaseManager.cpp

        include/database/SettingsValues.h
        include/database/SettingsSchema.h
        src/database/SettingsSchema.cpp
        include/database/SettingsRepo.h
        src/database/SettingsRepo.cpp
        include/configs/sub/warp.h
        src/configs/sub/warp.cpp
        include/global/Common.h
        src/global/Common.cpp
        include/ui/app/GuiStartup.h
        src/ui/app/GuiStartup.cpp
        include/ui/app/dialog_about.h
        src/ui/app/dialog_about.cpp
        include/ui/app/dialog_update.h
        src/ui/app/dialog_update.cpp
)

if (NOT APPLE AND Qt6_VERSION VERSION_GREATER_EQUAL 6.9.0)
    list(APPEND PROJECT_SOURCES res/EmojiFont.qrc)
    if (WIN32)
        list(APPEND PROJECT_SOURCES res/EmojiFontWin.qrc)
    endif ()
    # rcc's default threshold leaves these TTFs uncompressed.
    set_property(SOURCE res/EmojiFont.qrc res/EmojiFontWin.qrc
            PROPERTY AUTORCC_OPTIONS "--compress-algo;zlib;--compress;9;--threshold;5")
endif ()

file(GLOB_RECURSE DASHBOARD_FILES RELATIVE ${CMAKE_SOURCE_DIR}/res/dashboard ${CMAKE_SOURCE_DIR}/res/dashboard/*)
# Bracket syntax: in a quoted argument "\\." reaches the regex as ".", matching everything.
list(FILTER DASHBOARD_FILES EXCLUDE REGEX [[(^|/)\.]])
if (DASHBOARD_FILES)
    set(DASHBOARD_QRC_ENTRIES "")
    foreach (DASHBOARD_FILE ${DASHBOARD_FILES})
        string(APPEND DASHBOARD_QRC_ENTRIES
                "        <file alias=\"${DASHBOARD_FILE}\">${CMAKE_SOURCE_DIR}/res/dashboard/${DASHBOARD_FILE}</file>\n")
    endforeach ()
    file(WRITE ${CMAKE_BINARY_DIR}/dashboard.qrc
            "<RCC>\n    <qresource prefix=\"/dashboard\">\n${DASHBOARD_QRC_ENTRIES}    </qresource>\n</RCC>\n")
    list(APPEND PROJECT_SOURCES ${CMAKE_BINARY_DIR}/dashboard.qrc)
    set_property(SOURCE ${CMAKE_BINARY_DIR}/dashboard.qrc
            PROPERTY AUTORCC_OPTIONS "--compress-algo;zlib;--compress;9;--threshold;5")
endif ()

# Portable headless glue (sys layer, no <windows.h>), right before the engine block so it only regroups the trailing batches.
set(HEADLESS_SYS_SOURCES
        include/sys/ServiceManager.hpp
        src/sys/ServiceManager.cpp
        include/sys/HostPresence.hpp
        src/sys/HostPresence.cpp
        include/sys/HostTun.hpp
        src/sys/HostTun.cpp
)
list(APPEND PROJECT_SOURCES ${HEADLESS_SYS_SOURCES})

# Appended last so engine TUs form trailing MSVC unity batches: adding one never regroups the batches above.
set(ENGINE_SOURCES
        include/engine/EngineTypes.h
        include/engine/EngineControl.h
        include/engine/EnginePolicy.h
        include/engine/EngineTr.h
        include/engine/ThreadCheck.h
        include/engine/Lifecycle.h
        src/engine/Lifecycle.cpp
        include/engine/EngineEvents.h
        src/engine/EngineEvents.cpp
        include/engine/app/Bootstrap.h
        src/engine/app/Bootstrap.cpp
        include/engine/app/DataDirLock.h
        src/engine/app/DataDirLock.cpp
        include/engine/app/ConfigDump.h
        src/engine/app/ConfigDump.cpp
        include/engine/vpn/VpnAuth.h
        include/engine/vpn/VpnEndpoints.h
        src/engine/vpn/VpnEndpoints.cpp
        include/engine/headless/HeadlessPolicy.h
        src/engine/headless/HeadlessPolicy.cpp
        include/engine/EditLocks.h
        src/engine/EditLocks.cpp
        include/engine/services/ServiceTypes.h
        include/engine/services/ImportService.h
        src/engine/services/ImportService.cpp
        include/engine/services/GroupService.h
        src/engine/services/GroupService.cpp
        include/engine/services/ProfileService.h
        src/engine/services/ProfileService.cpp
        include/engine/services/SettingsRegistry.h
        src/engine/services/SettingsRegistry.cpp
        include/engine/services/SettingsService.h
        src/engine/services/SettingsService.cpp
        include/engine/services/BackupArchive.h
        src/engine/services/BackupArchive.cpp
        include/engine/services/WebDavBackup.h
        src/engine/services/WebDavBackup.cpp
        include/engine/services/AssetUpdates.h
        src/engine/services/AssetUpdates.cpp
        include/engine/services/StatsService.h
        src/engine/services/StatsService.cpp
        include/engine/services/RouteService.h
        src/engine/services/RouteService.cpp
        include/engine/services/WarpService.h
        src/engine/services/WarpService.cpp
        include/engine/tests/TestObserver.h
        include/engine/tests/TestRunner.h
        src/engine/tests/TestRunner.cpp
        include/engine/tests/ServiceChecks.h
        src/engine/tests/ServiceChecks.cpp
        include/engine/autoselector/AutoSelectorController.h
        src/engine/autoselector/AutoSelectorController.cpp
        include/engine/connection/ConnectionManager.h
        src/engine/connection/ConnectionManager.cpp
        src/engine/connection/ConnectionModes.cpp
        include/engine/connection/EngineState.h
        src/engine/connection/EngineState.cpp
        include/engine/connection/StartCoordinator.h
        src/engine/connection/StartCoordinator.cpp
        include/engine/vpn/VpnAuthController.h
        src/engine/vpn/VpnAuthController.cpp
        include/engine/services/Dashboard.h
        src/engine/services/Dashboard.cpp
        include/engine/app/InstanceServer.h
        src/engine/app/InstanceServer.cpp
        include/engine/app/ExitController.h
        src/engine/app/ExitController.cpp
        include/engine/EngineHost.h
        src/engine/EngineHost.cpp
        include/engine/RuntimeOptions.h
        include/engine/app/ExitCodes.h
        include/engine/headless/HeadlessCli.h
        src/engine/headless/HeadlessCli.cpp
        include/engine/headless/ResumeGuard.h
        src/engine/headless/ResumeGuard.cpp
        include/engine/headless/RuntimeStatus.h
        src/engine/headless/RuntimeStatus.cpp
        include/engine/headless/HeadlessApi.h
        src/engine/headless/HeadlessApi.cpp
        include/engine/headless/HeadlessInstance.h
        src/engine/headless/HeadlessInstance.cpp
        include/engine/headless/HeadlessRuntime.h
        src/engine/headless/HeadlessRuntime.cpp
        include/engine/headless/SupervisorLink.h
        src/engine/headless/SupervisorLink.cpp
        include/engine/headless/Preflight.h
        src/engine/headless/Preflight.cpp
        include/engine/headless/HeadlessMain.h
        src/engine/headless/HeadlessMain.cpp
        # Last: its <windows.h> macros must not reach a later TU of the same MSVC unity batch.
        include/engine/supervisor/CoreSupervisor.h
        src/engine/supervisor/CoreSupervisor.cpp
)
list(APPEND PROJECT_SOURCES ${ENGINE_SOURCES})
# Windows only (cmake/windows/windows.cmake); empty elsewhere.
list(APPEND PROJECT_SOURCES ${PLATFORM_HEADLESS_SOURCES})

# Qt exe
qt_add_executable(Throne
        MANUAL_FINALIZATION
        ${PROJECT_SOURCES}
)

option(THRONE_ENGINE_LINT "Check the engine/UI boundary on every build" ON)
if (THRONE_ENGINE_LINT)
    add_custom_target(engine_boundary
            COMMAND ${CMAKE_COMMAND} -DROOT=${CMAKE_SOURCE_DIR} -P ${CMAKE_SOURCE_DIR}/cmake/EngineBoundary.cmake
            COMMENT "Checking the engine/UI boundary"
            VERBATIM)
    add_dependencies(Throne engine_boundary)
endif ()

# Target

set_property(TARGET Throne PROPERTY AUTOUIC ON)
set_property(TARGET Throne PROPERTY AUTOMOC ON)
set_property(TARGET Throne PROPERTY AUTORCC ON)
# moc and uic read nothing the linked libraries generate, so they need not wait for the protobuf compiler to be built.
set_property(TARGET Throne PROPERTY AUTOGEN_ORIGIN_DEPENDS OFF)


# Target Source macOS

set(MACOSX_ICON ${CMAKE_SOURCE_DIR}/res/Throne.icns)
if (APPLE)
    target_sources(Throne PRIVATE ${MACOSX_ICON})
endif ()

set_target_properties(Throne PROPERTIES
        MACOSX_BUNDLE_ICON_FILE "Throne.icns"
        RESOURCE ${MACOSX_ICON}
        MACOSX_BUNDLE_INFO_PLIST ${CMAKE_SOURCE_DIR}/res/MacOSXBundleInfo.plist
        MACOSX_BUNDLE_GUI_IDENTIFIER moe.Throne.macosx
        MACOSX_BUNDLE TRUE
        WIN32_EXECUTABLE TRUE
)

if (WIN32 AND MSVC)
    set_target_properties(Throne PROPERTIES UNITY_BUILD ON)
endif ()
set_property(SOURCE "3rdparty/SQLiteCpp/src/sqlite3.c" PROPERTY SKIP_UNITY_BUILD_INCLUSION ON)
set_property(SOURCE "3rdparty/monocypher/monocypher.c" PROPERTY SKIP_UNITY_BUILD_INCLUSION ON)
set_property(SOURCE src/global/BuildStamp.cpp PROPERTY SKIP_UNITY_BUILD_INCLUSION ON)
# Listed mid-way, they would regroup every MSVC unity batch after them.
set_property(SOURCE src/ui/utils/ProfilesTableMotion.cpp src/ui/utils/MotionPrefs.cpp src/ui/widget/DataView.cpp src/ui/widget/BusySpinner.cpp
             src/ui/widget/DisclosureButton.cpp src/ui/widget/DnsAddressCompleter.cpp
             src/api/DataStream.cpp src/ui/utils/PemDialog.cpp src/configs/common/Pem.cpp
             src/configs/HopPath.cpp src/ui/utils/SearchListPopup.cpp src/ui/profile/HandshakePicker.cpp
             src/configs/outbounds/sudoku.cpp src/ui/profile/edit_sudoku.cpp
             src/configs/common/NodeState.cpp src/configs/outbounds/netbird.cpp src/ui/profile/edit_netbird.cpp
             src/ui/setting/ThroneLook.cpp src/ui/setting/ThroneMenuChrome.cpp src/ui/setting/ThroneStyle.cpp PROPERTY SKIP_UNITY_BUILD_INCLUSION ON)

# Verified to link. OMIT_VIRTUALTABLE/VIEW/ANALYZE/CTE/WINDOWFUNC/DECLTYPE all break this build.
target_compile_definitions(Throne PRIVATE
        SQLITE_DQS=0
        SQLITE_DEFAULT_MEMSTATUS=0
        SQLITE_DEFAULT_WAL_SYNCHRONOUS=1
        SQLITE_LIKE_DOESNT_MATCH_BLOBS
        SQLITE_MAX_EXPR_DEPTH=0
        SQLITE_UNTESTABLE
        SQLITE_OMIT_DEPRECATED
        SQLITE_OMIT_SHARED_CACHE
        SQLITE_OMIT_PROGRESS_CALLBACK
        SQLITE_OMIT_AUTHORIZATION
        SQLITE_OMIT_LOAD_EXTENSION
        SQLITE_OMIT_COMPLETE
        SQLITE_OMIT_GET_TABLE
        SQLITE_OMIT_TRACE
        SQLITE_OMIT_UTF16
        SQLITE_OMIT_INCRBLOB
        SQLITE_OMIT_DESERIALIZE
        SQLITE_OMIT_JSON
)

# Target Source Translations

set(TS_FILES
        res/translations/zh_CN.ts
        res/translations/fa_IR.ts
        res/translations/ru_RU.ts
        res/translations/ar_SA.ts
        res/translations/pt_BR.ts
)
set(LUPDATE_OPTIONS
        -locations none -no-obsolete
)
# lupdate sees only the target's include paths; without the repo root it cannot resolve EngineTr.h, and files the
# MainWindowTr::tr strings under a MainWindowTr context instead of MainWindow.
target_include_directories(Throne PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
qt_add_lupdate(Throne TS_FILES ${TS_FILES} OPTIONS ${LUPDATE_OPTIONS})
qt_add_lrelease(Throne TS_FILES ${TS_FILES} QM_FILES_OUTPUT_VARIABLE QM_FILES)

configure_file(res/translations/translations.qrc ${CMAKE_BINARY_DIR} COPYONLY)
target_sources(Throne PRIVATE ${CMAKE_BINARY_DIR}/translations.qrc)

# Target Link

target_link_libraries(Throne PRIVATE
        Qt6::Widgets Qt6::Network ${QT_DBUS_LIBRARY}
        Threads::Threads
        ${NKR_EXTERNAL_TARGETS}
        ${PLATFORM_LIBRARIES}
)

qt_finalize_executable(Throne)
